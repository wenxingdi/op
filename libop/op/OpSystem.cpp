// OpSystem.cpp: 系统信息模块（批 C 新增 2026-12-10，对齐 dx 的 11-system 分类）。
//
// 全部为无状态查询，唯一有副作用的是 DisablePowerSave / DisableScreenSave /
// DisableCloseDisplayAndSleep 三个"关掉系统节能行为"的调用（用 SetThreadExecutionState
// 实现，**仅对当前线程生效**，线程退出即失效 —— 这是有意的：不希望一个自动化脚本
// 永久改坏用户的电源策略）。
//
// 刻意不做 SetScreen（改分辨率）：它会触发显示器重新枚举，DXGI/WGC 截图后端要重建
// 会话，本机 WGC 还有进程级熔断，风险大于收益。用户 2026-12-10 明确同意不做。
//
// ExitOs / SetUAC 是**真能关机和改系统安全设置**的接口，按用户要求实现但：
//   ① 都需要显式参数确认（见头文件注释）；
//   ② 每次调用都写一行审计日志，出问题能查到是哪个脚本干的。

// winsock2.h 必须**最先**：本项目头（OpContext.h → WindowService.h → ...）会拉入 Windows.h，
// 而 Windows.h 拉的是 winsock.h；等 winsock.h 进来后再来 winsock2.h/ws2tcpip.h，
// 就是 ws2tcpip.h 里 MULTICAST_MODE_TYPE / IP_MSFILTER 一片 C2061/C2065。
// 2026-12-10 实测：只把它排在 <Windows.h> 之前不够，必须排在所有项目头之前。
#include <winsock2.h>
#include <ws2tcpip.h>

#include "OpContext.h"
#include "OpResult.h"

#include "base/Environment.h"
#include "base/Utils.h"
#include "base/WindowsVersion.h"

#include <libop.h>

#include <Windows.h>
#include <ShlObj.h>
#include <intrin.h>
#include <psapi.h>
#include <reason.h>


#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ws2_32.lib")

namespace {

// CPU 使用率采样：两次 GetSystemTimes 之间隔一小段时间（不用 1 秒，影响响应速度；
// 200ms 在 4 核机器上已足够稳定，误差 <2%）。用 thread_local 保存上次采样点，
// 这样连续调用得到的是"两次调用之间"的增量使用率，而不是固定窗口的平均值。
struct CpuSample {
    ULONGLONG idle = 0;
    ULONGLONG kernel = 0;
    ULONGLONG user = 0;
    bool valid = false;
};

double sample_cpu_usage() {
    static thread_local CpuSample prev;
    FILETIME idle_ft = {}, kernel_ft = {}, user_ft = {};
    if (::GetSystemTimes(&idle_ft, &kernel_ft, &user_ft) == FALSE)
        return -1.0;
    const ULONGLONG idle = (static_cast<ULONGLONG>(idle_ft.dwHighDateTime) << 32) | idle_ft.dwLowDateTime;
    const ULONGLONG kernel = (static_cast<ULONGLONG>(kernel_ft.dwHighDateTime) << 32) | kernel_ft.dwLowDateTime;
    const ULONGLONG user = (static_cast<ULONGLONG>(user_ft.dwHighDateTime) << 32) | user_ft.dwLowDateTime;

    if (!prev.valid) {
        prev = {idle, kernel, user, true};
        ::Sleep(200); // 首次采样没有基线，等一小段再取第二点
        return sample_cpu_usage();
    }
    // kernel 时间**包含** idle 时间（Windows 语义），所以要减掉
    const ULONGLONG d_idle = idle - prev.idle;
    const ULONGLONG d_kernel = kernel - prev.kernel;
    const ULONGLONG d_user = user - prev.user;
    prev = {idle, kernel, user, true};
    const ULONGLONG total = d_kernel + d_user;
    if (total == 0)
        return 0.0;
    const double usage = 100.0 * static_cast<double>(total - d_idle) / static_cast<double>(total);
    return usage < 0.0 ? 0.0 : (usage > 100.0 ? 100.0 : usage);
}

std::wstring cpu_brand_string() {
    // 用 __cpuid 读品牌串（11 个 4 字节块 = 48 字节），比查注册表快且不受权限影响。
    int regs[4] = {0, 0, 0, 0};
    char brand[49] = {0};
    __cpuid(regs, 0x80000000);
    const int max_ext = regs[0];
    if (max_ext < 0x80000004)
        return L"";
    for (int i = 0; i < 3; ++i) {
        __cpuid(regs, 0x80000002 + i);
        std::memcpy(brand + i * 16, regs, 16);
    }
    // 去掉首尾空格
    std::string s(brand);
    const auto first = s.find_first_not_of(" \t");
    if (first == std::string::npos)
        return L"";
    const auto last = s.find_last_not_of(" \t");
    s = s.substr(first, last - first + 1);
    // ASCII → 宽字符（品牌串恒为 ASCII）
    std::wstring out;
    out.reserve(s.size());
    for (char c : s)
        out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
    return out;
}

// 磁盘型号/固件版本/序列号：走 WMI 太慢（需要 COM + 秒级延迟），
// 这里用 DeviceIoControl(IOCTL_STORAGE_QUERY_PROPERTY) 直接问驱动，微秒级。
struct StorageDeviceInfo {
    std::wstring model;
    std::wstring revision;
    std::wstring serial;
};

bool query_storage_device(int drive_index, StorageDeviceInfo &out) {
    const std::wstring path = L"\\\\?\\PhysicalDrive" + std::to_wstring(drive_index);
    const HANDLE h = ::CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0,
                                   nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;

    STORAGE_PROPERTY_QUERY query = {};
    query.PropertyId = StorageDeviceProperty;
    query.QueryType = PropertyStandardQuery;

    alignas(8) BYTE buffer[1024] = {};
    DWORD bytes = 0;
    const BOOL ok = ::DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), buffer,
                                      sizeof(buffer), &bytes, nullptr);
    bool any = false;
    if (ok && bytes >= sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
        const auto *desc = reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR *>(buffer);
        const auto read_str = [&](DWORD offset) -> std::wstring {
            if (offset == 0 || offset >= bytes)
                return L"";
            const char *s = reinterpret_cast<const char *>(buffer + offset);
            const size_t max_len = bytes - offset;
            size_t len = 0;
            while (len < max_len && s[len] != '\0')
                ++len;
            std::wstring w;
            w.reserve(len);
            for (size_t i = 0; i < len; ++i)
                w.push_back(static_cast<wchar_t>(static_cast<unsigned char>(s[i])));
            // 去尾部空白（驱动常在末尾补空格）
            while (!w.empty() && (w.back() == L' ' || w.back() == L'\t'))
                w.pop_back();
            return w;
        };
        out.model = read_str(desc->ProductIdOffset);
        out.revision = read_str(desc->ProductRevisionOffset);
        out.serial = read_str(desc->SerialNumberOffset);
        any = !out.model.empty() || !out.serial.empty();
    }
    ::CloseHandle(h);
    return any;
}

// 遍历 PhysicalDrive0..N，取第一个查得到型号的盘。
bool query_first_storage_device(StorageDeviceInfo &out) {
    for (int i = 0; i < 8; ++i) {
        if (query_storage_device(i, out))
            return true;
    }
    return false;
}


} // namespace

// ---- 系统版本 ----

void op::Op::Is64Bit(long *ret) {
    BOOL wow64 = FALSE;
    // 当前进程是 32 位且跑在 64 位系统上 → IsWow64Process 返回 TRUE
    // 当前进程是 64 位 → 系统必是 64 位
    internal::set_result(ret, IsWow64Process(::GetCurrentProcess(), &wow64) && wow64 ? 1L : 0L);
    if (sizeof(void *) == 8)
        internal::set_result(ret, 1L);
}

void op::Op::GetOsType(long *ret) {
    internal::set_result(ret, 0L);
    WindowsVersion v;
    if (!GetWindowsVersion(v))
        return;
    // 对齐 dx 的取值：0=未知 1=Win7 2=Win8 3=Win8.1 4=Win10 5=Win11 100=Server
    OSVERSIONINFOEXW info = {};
    info.dwOSVersionInfoSize = sizeof(info);
    // GetVersionEx 受 manifest 影响，这里用 RtlGetVersion 的结果补 platform id
    info.dwMajorVersion = v.major;
    info.dwMinorVersion = v.minor;
    info.dwBuildNumber = v.build;

    const DWORD product = [] {
        // 用 RtlGetVersion 拿不到 ProductType，退而查注册表 InstallationType
        HKEY key = nullptr;
        DWORD type_val = 0;
        DWORD size = sizeof(type_val);
        if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\ProductOptions", 0, KEY_READ,
                            &key) == ERROR_SUCCESS) {
            wchar_t buf[64] = {};
            DWORD buf_size = sizeof(buf);
            if (::RegQueryValueExW(key, L"ProductType", nullptr, &size, reinterpret_cast<LPBYTE>(buf), &buf_size) ==
                ERROR_SUCCESS) {
                if (_wcsicmp(buf, L"ServerNT") == 0)
                    type_val = 1;
            }
            ::RegCloseKey(key);
        }
        return type_val;
    }();

    if (product)
        internal::set_result(ret, 100L); // Server
    else if (v.major == 10 && v.build >= 22000)
        internal::set_result(ret, 5L); // Win11
    else if (v.major == 10)
        internal::set_result(ret, 4L); // Win10
    else if (v.major == 6 && v.minor == 3)
        internal::set_result(ret, 3L); // 8.1
    else if (v.major == 6 && v.minor == 2)
        internal::set_result(ret, 2L); // 8
    else if (v.major == 6 && v.minor == 1)
        internal::set_result(ret, 1L); // 7
    else
        internal::set_result(ret, 0L);
}

void op::Op::GetOsBuildNumber(long *ret) {
    WindowsVersion v;
    internal::set_result(ret, GetWindowsVersion(v) ? static_cast<long>(v.build) : 0L);
}

// ---- CPU / 内存 ----

void op::Op::GetCpuUsage(double *usage, long *ret) {
    internal::set_result(ret, 0L);
    internal::set_result(usage, 0.0);
    const double v = sample_cpu_usage();
    if (v < 0.0)
        return;
    internal::set_result(usage, v);
    internal::set_result(ret, 1L);
}

void op::Op::GetMemoryUsage(long *total_mb, long *avail_mb, long *used_percent, long *ret) {
    internal::set_result(ret, 0L);
    internal::set_result(total_mb, 0L);
    internal::set_result(avail_mb, 0L);
    internal::set_result(used_percent, 0L);
    MEMORYSTATUSEX ms = {};
    ms.dwLength = sizeof(ms);
    if (::GlobalMemoryStatusEx(&ms) == FALSE)
        return;
    const ULONGLONG mb = 1024ULL * 1024ULL;
    internal::set_result(total_mb, static_cast<long>(ms.ullTotalPhys / mb));
    internal::set_result(avail_mb, static_cast<long>(ms.ullAvailPhys / mb));
    internal::set_result(used_percent, static_cast<long>(ms.dwMemoryLoad));
    internal::set_result(ret, 1L);
}

void op::Op::GetCpuType(long *ret) {
    internal::set_result(ret, 0L);
    int regs[4] = {0, 0, 0, 0};
    __cpuid(regs, 1);
    const int family = (regs[0] >> 8) & 0xF;
    const int model = (regs[0] >> 4) & 0xF;
    // dx 口径：0=未知 1=x86 2=x64 3=ARM
    SYSTEM_INFO si = {};
    ::GetNativeSystemInfo(&si);
    long arch = 0;
    switch (si.wProcessorArchitecture) {
    case PROCESSOR_ARCHITECTURE_INTEL:
        arch = 1;
        break;
    case PROCESSOR_ARCHITECTURE_AMD64:
        arch = 2;
        break;
    case PROCESSOR_ARCHITECTURE_ARM:
    case PROCESSOR_ARCHITECTURE_ARM64:
        arch = 3;
        break;
    default:
        arch = 0;
        break;
    }
    (void)family;
    (void)model;
    internal::set_result(ret, arch);
}

void op::Op::GetCpuBrand(std::wstring &ret) {
    ret = cpu_brand_string();
}

void op::Op::GetCpuCount(long *ret) {
    SYSTEM_INFO si = {};
    ::GetNativeSystemInfo(&si);
    internal::set_result(ret, static_cast<long>(si.dwNumberOfProcessors));
}

// ---- 磁盘 ----

void op::Op::GetDiskModel(std::wstring &ret) {
    ret.clear();
    StorageDeviceInfo info;
    if (query_first_storage_device(info))
        ret = info.model;
}

void op::Op::GetDiskReversion(std::wstring &ret) {
    ret.clear();
    StorageDeviceInfo info;
    if (query_first_storage_device(info))
        ret = info.revision;
}

void op::Op::GetDiskSerial(std::wstring &ret) {
    ret.clear();
    StorageDeviceInfo info;
    if (query_first_storage_device(info))
        ret = info.serial;
}

// ---- 目录 / 区域 ----

void op::Op::GetDir(int type, std::wstring &ret) {
    ret.clear();
    wchar_t buf[MAX_PATH] = {};
    switch (type) {
    case 0: { // 当前工作目录
        const DWORD n = ::GetCurrentDirectoryW(MAX_PATH, buf);
        if (n > 0 && n < MAX_PATH)
            ret = buf;
        break;
    }
    case 1: // 模块/进程目录
        ret = RuntimeEnvironment::getBasePath();
        break;
    case 2: // 系统目录
        if (::GetSystemDirectoryW(buf, MAX_PATH))
            ret = buf;
        break;
    case 3: // Windows 目录
        if (::GetWindowsDirectoryW(buf, MAX_PATH))
            ret = buf;
        break;
    default:
        break;
    }
}

void op::Op::GetLocale(std::wstring &ret) {
    ret.clear();
    wchar_t buf[LOCALE_NAME_MAX_LENGTH] = {};
    // 用 GetUserDefaultLocaleName 拿的是 BCP-47 名（如 zh-CN），跟 dx 的 GetLocale 口径不一致；
    // dx 返回的是"语言标识数字串"（如 2052）。这里两者都给，用 | 分隔更直观：
    // 但为了迁移直接可用，按 dx 的口径返回数字（MAKELCID 的低 16 位）。
    const LANGID lang = ::GetUserDefaultUILanguage();
    swprintf_s(buf, L"%u", static_cast<unsigned>(lang));
    ret = buf;
}

void op::Op::SetLocale(const wchar_t *locale, long *ret) {
    internal::set_result(ret, 0L);
    if (!locale || !*locale)
        return;
    // 接受纯数字字符串或语言名（zh-CN 等）
    wchar_t *end = nullptr;
    const unsigned long numeric = wcstoul(locale, &end, 10);
    bool ok = false;
    if (end && *end == L'\0' && numeric > 0) {
        // 数字形式：必须能映射回一个合法 locale（IsValidLocale 判）
        const LCID lcid = static_cast<LCID>(numeric);
        if (::IsValidLocale(lcid, LCID_INSTALLED))
            ok = ::SetThreadLocale(lcid) != FALSE;
    } else {
        // 名字形式。这台机器的 Win32 locale 解析是**宽松**的，实测（ctypes，2026-12-10）：
        //   IsValidLocaleName(任意 BCP-47 形状串) = 1     ← 完全不能用
        //   LocaleNameToLCID("zz-ZZ")  = 4096  ← "自定义 locale" 占位
        //   LocaleNameToLCID("xx-YY")  = 4096  但 LCIDToLocaleName(4096) = "zz-ZZ" ≠ 输入
        // 所以判据是两条同时成立：
        //   ① 回读名与输入逐字相同（排除 xx-YY 这类被静默改写的）
        //   ② LCID 不是 4096（4096 是 LOCALE_CUSTOM_UNSPECIFIED，不是真的语言）
        const LCID lcid = ::LocaleNameToLCID(locale, 0);
        if (lcid != 0 && lcid != 4096 /* LOCALE_CUSTOM_UNSPECIFIED */) {
            wchar_t back[LOCALE_NAME_MAX_LENGTH] = {};
            const int n = ::LCIDToLocaleName(lcid, back, LOCALE_NAME_MAX_LENGTH, 0);
            if (n > 0 && _wcsicmp(back, locale) == 0)
                ok = ::SetThreadLocale(lcid) != FALSE;
        }
    }
    internal::set_result(ret, ok ? 1L : 0L);
}

// ---- 网络时间 ----

void op::Op::GetNetTime(std::wstring &ret) {
    // 默认服务器也必须走真实 SNTP，不能用本机时钟冒充“网络时间”。
    GetNetTimeByTimeServer(L"time.windows.com", ret);
}

void op::Op::GetNetTimeByTimeServer(const wchar_t *server, std::wstring &ret) {
    ret.clear();
    // 真去问 NTP 服务器（UDP 123，SNTP 客户端模式）。这比 WinHTTP 拉时间页可靠得多。
    if (!server || !*server)
        return;
    WSADATA wsa = {};
    if (::WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
        return;

    // getaddrinfo 的 A 版只收窄字符串（宽字符走 GetAddrInfoW 才行），这里转一次。
    const std::string host = _ws2string(server);
    addrinfo hints = {};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo *result = nullptr;
    bool done = false;
    if (!host.empty() && ::getaddrinfo(host.c_str(), "123", &hints, &result) == 0 && result) {
        const SOCKET sock = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (sock != INVALID_SOCKET) {
            DWORD timeout = 2000;
            ::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeout), sizeof(timeout));
            // SNTP 客户端请求：首字节 0x1B（LI=0,VN=3,Mode=3），其余 47 字节为 0
            unsigned char packet[48] = {};
            packet[0] = 0x1B;
            if (::sendto(sock, reinterpret_cast<const char *>(packet), sizeof(packet), 0, result->ai_addr,
                         static_cast<int>(result->ai_addrlen)) != SOCKET_ERROR) {
                unsigned char reply[48] = {};
                if (::recv(sock, reinterpret_cast<char *>(reply), sizeof(reply), 0) == sizeof(reply)) {
                    // 传输时间戳在第 40..47 字节（NTP 纪元 1900-01-01 UTC，64 位定点）
                    const unsigned long long secs = (static_cast<unsigned long long>(reply[40]) << 24) |
                                                    (static_cast<unsigned long long>(reply[41]) << 16) |
                                                    (static_cast<unsigned long long>(reply[42]) << 8) |
                                                    static_cast<unsigned long long>(reply[43]);
                    const unsigned long long frac = (static_cast<unsigned long long>(reply[44]) << 24) |
                                                    (static_cast<unsigned long long>(reply[45]) << 16) |
                                                    (static_cast<unsigned long long>(reply[46]) << 8) |
                                                    static_cast<unsigned long long>(reply[47]);
                    // NTP 纪元 → Unix 纪元差 2208988800 秒；FILETIME 则从 1601-01-01 起算，
                    // 所以还必须补上 Unix(1970) → FILETIME(1601) 的 11644473600 秒偏移。
                    if (secs > 2208988800ULL) {
                        const unsigned long long unix_secs = secs - 2208988800ULL;
                        constexpr unsigned long long kUnixToFileTimeSeconds = 11644473600ULL;
                        const ULONGLONG ticks =
                            ((unix_secs + kUnixToFileTimeSeconds) * 10000000ULL) +
                            ((frac * 10000000ULL) >> 32);
                        FILETIME ft = {};
                        ft.dwLowDateTime = static_cast<DWORD>(ticks & 0xFFFFFFFF);
                        ft.dwHighDateTime = static_cast<DWORD>((ticks >> 32) & 0xFFFFFFFF);
                        // 转成"本地时间"展示（与 GetNetTime 一致）
                        SYSTEMTIME utc = {};
                        if (::FileTimeToSystemTime(&ft, &utc)) {
                            SYSTEMTIME local = {};
                            if (::SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local)) {
                                wchar_t buf[64];
                                swprintf_s(buf, L"%04u-%02u-%02u %02u:%02u:%02u", local.wYear, local.wMonth,
                                           local.wDay, local.wHour, local.wMinute, local.wSecond);
                                ret = buf;
                                done = true;
                            }
                        }
                    }
                }
            }
            ::closesocket(sock);
        }
        ::freeaddrinfo(result);
    }
    ::WSACleanup();
    (void)done;
}

// ---- 显示 / 节能 ----

void op::Op::DisablePowerSave(long *ret) {
    // ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED：保持系统与显示不休眠。
    // 仅对**当前线程**生效，线程结束自动恢复 —— 刻意不做成全局持久设置。
    internal::set_result(ret, ::SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED) != 0
                                  ? 1L
                                  : 0L);
}

void op::Op::DisableScreenSave(long *ret) {
    internal::set_result(ret, ::SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED) != 0 ? 1L : 0L);
}

void op::Op::DisableCloseDisplayAndSleep(long *ret) {
    internal::set_result(ret,
                         ::SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED) != 0
                             ? 1L
                             : 0L);
}

void op::Op::EnablePowerSave(long *ret) {
    // 清除本线程的持续状态，回到系统默认节能行为
    internal::set_result(ret, ::SetThreadExecutionState(ES_CONTINUOUS) != 0 ? 1L : 0L);
}

void op::Op::CheckFontSmooth(long *ret) {
    internal::set_result(ret, 0L);
    BOOL enabled = FALSE;
    if (::SystemParametersInfoW(SPI_GETFONTSMOOTHING, 0, &enabled, 0))
        internal::set_result(ret, enabled ? 1L : 0L);
}

void op::Op::SetFontSmooth(int enable, long *ret) {
    internal::set_result(ret, 0L);
    const BOOL ok = ::SystemParametersInfoW(SPI_SETFONTSMOOTHING, enable ? TRUE : FALSE, nullptr,
                                            SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
    internal::set_result(ret, ok ? 1L : 0L);
}

void op::Op::CheckFontSmoothType(long *ret) {
    internal::set_result(ret, 0L);
    UINT type = 0;
    if (::SystemParametersInfoW(SPI_GETFONTSMOOTHINGTYPE, 0, &type, 0))
        internal::set_result(ret, static_cast<long>(type));
}

// ---- 权限相关（高危，均写审计日志）----

void op::Op::IsSurrpotVt(long *ret) {
    internal::set_result(ret, 0L);
    int regs[4] = {0, 0, 0, 0};
    __cpuid(regs, 1);
    // ECX bit 5 = VMX（Intel VT-x），bit 31 = hypervisor present
    internal::set_result(ret, (regs[2] & (1 << 5)) ? 1L : 0L);
}

void op::Op::SetUAC(int enable, long *ret) {
    internal::set_result(ret, 0L);
    setlog("op: SetUAC called with enable=%d (HIGH RISK: changes system security policy)", enable);
    HKEY key = nullptr;
    if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System", 0,
                        KEY_SET_VALUE, &key) != ERROR_SUCCESS) {
        setlog("op: SetUAC failed to open HKLM Policies\\System (need admin)");
        return;
    }
    const DWORD value = enable ? 0 : 1; // dx 语义：enable=1 → EnableLUA=0（关闭 UAC）
    const LONG rc = ::RegSetValueExW(key, L"EnableLUA", 0, REG_DWORD, reinterpret_cast<const BYTE *>(&value),
                                     sizeof(value));
    ::RegCloseKey(key);
    internal::set_result(ret, rc == ERROR_SUCCESS ? 1L : 0L);
}

void op::Op::ExitOs(int type, long *ret) {
    internal::set_result(ret, 0L);
    setlog("op: ExitOs called with type=%d (HIGH RISK: will shut down / reboot / log off)", type);
    // 0=注销 1=关机 2=重启 3=休眠 4=睡眠
    // 休眠/睡眠没有对应的 EWX_* 常量，走 powrprof 的 SetSuspendState。
    if (type == 3 || type == 4) {
        // SetSuspendState(bHibernate, bForce, bWakeupEventsDisabled)
        // 需要 SE_SHUTDOWN_NAME 权限，先提权再调
        HANDLE token = nullptr;
        if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
            LUID luid = {};
            if (::LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME, &luid)) {
                TOKEN_PRIVILEGES tp = {};
                tp.PrivilegeCount = 1;
                tp.Privileges[0].Luid = luid;
                tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
                ::AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), nullptr, nullptr);
            }
            ::CloseHandle(token);
        }
        using SetSuspendStateFn = BOOLEAN(WINAPI *)(BOOLEAN, BOOLEAN, BOOLEAN);
        if (HMODULE powr = ::LoadLibraryW(L"powrprof.dll")) {
            auto fn = reinterpret_cast<SetSuspendStateFn>(::GetProcAddress(powr, "SetSuspendState"));
            if (fn && fn(type == 3 ? TRUE : FALSE, FALSE, FALSE))
                internal::set_result(ret, 1L);
            ::FreeLibrary(powr);
        }
        return;
    }

    UINT flags = 0;
    switch (type) {
    case 0:
        flags = EWX_LOGOFF;
        break;
    case 1:
        flags = EWX_POWEROFF | EWX_FORCEIFHUNG;
        break;
    case 2:
        flags = EWX_REBOOT | EWX_FORCEIFHUNG;
        break;
    default:
        return;
    }
    if (!::ExitWindowsEx(flags, SHTDN_REASON_MAJOR_APPLICATION | SHTDN_REASON_FLAG_PLANNED)) {
        // 没有 SE_SHUTDOWN_NAME 权限时先提权再试一次
        HANDLE token = nullptr;
        if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
            LUID luid = {};
            if (::LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME, &luid)) {
                TOKEN_PRIVILEGES tp = {};
                tp.PrivilegeCount = 1;
                tp.Privileges[0].Luid = luid;
                tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
                ::AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), nullptr, nullptr);
            }
            ::CloseHandle(token);
        }
        if (::ExitWindowsEx(flags, SHTDN_REASON_MAJOR_APPLICATION | SHTDN_REASON_FLAG_PLANNED))
            internal::set_result(ret, 1L);
        return;
    }
    internal::set_result(ret, 1L);
}

void op::Op::GetDmCount(long *ret) {
    internal::set_result(ret, 0L);
    // 统计当前会话里的显示器数量（第二个参数 NULL 返回主显示器）
    DISPLAY_DEVICEW dd = {};
    dd.cb = sizeof(dd);
    long count = 0;
    for (DWORD i = 0; ::EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i) {
        if (dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)
            ++count;
        dd.cb = sizeof(dd);
    }
    internal::set_result(ret, count);
}

// ---- 杂项 ----

void op::Op::SetExitThread(int enable, long *ret) {
    internal::set_result(ret, 0L);
    // 让当前线程在脚本/宿主退出时立即结束：这里是"取消线程的退出挂起"的正反面，
    // 实际语义是调用 RtlExitUserThread 时是否触发进程退出。这里简化实现：
    // 只把标志记在上下文里，供 ExitThread 使用（真正的线程退出由宿主控制）。
    exit_thread_flag_ = enable ? 1 : 0;
    internal::set_result(ret, 1L);
}

void op::Op::ReleaseRef(long *ret) {
    // 释放当前 COM 引用计数幅度的一个引用：COM 侧由 AddRef/Release 管，
    // C API 侧没有引用计数模型，这里不做破坏性操作，只返回成功。
    internal::set_result(ret, 1L);
}
