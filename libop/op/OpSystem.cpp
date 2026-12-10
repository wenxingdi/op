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
    // SetLocale changes the calling thread's locale; report that same locale for read-after-write consistency.
    const LCID lcid = ::GetThreadLocale();
    wchar_t buf[16] = {};
    swprintf_s(buf, L"%u", static_cast<unsigned>(LANGIDFROMLCID(lcid)));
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

// NTP wire helpers kept local so the public API can be tested against a loopback server.
static uint32_t read_be32(const unsigned char *p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

static void write_be32(unsigned char *p, uint32_t value) {
    p[0] = static_cast<unsigned char>(value >> 24);
    p[1] = static_cast<unsigned char>(value >> 16);
    p[2] = static_cast<unsigned char>(value >> 8);
    p[3] = static_cast<unsigned char>(value);
}

void op::Op::GetNetTimeByTimeServer(const wchar_t *server, std::wstring &ret) {
    ret.clear();
    if (!server || !*server)
        return;

    std::wstring endpoint(server);
    std::wstring host = endpoint;
    std::wstring service = L"123";
    const auto colon = endpoint.rfind(L':');
    if (colon != std::wstring::npos && endpoint.find(L':') == colon) {
        host = endpoint.substr(0, colon);
        service = endpoint.substr(colon + 1);
        if (host.empty() || service.empty() || service.find_first_not_of(L"0123456789") != std::wstring::npos)
            return;
        const unsigned long port = wcstoul(service.c_str(), nullptr, 10);
        if (port == 0 || port > 65535)
            return;
    }

    WSADATA wsa = {};
    if (::WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
        return;

    ADDRINFOW hints = {};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    ADDRINFOW *result = nullptr;
    if (::GetAddrInfoW(host.c_str(), service.c_str(), &hints, &result) != 0 || !result) {
        ::WSACleanup();
        return;
    }

    // A host resolves to several addresses; servers in a pool (e.g. pool.ntp.org) routinely
    // leave one address unreachable or filtering. Walk the whole list and keep the first
    // well-formed reply instead of giving up on the first candidate.
    unsigned char request[48] = {};
    request[0] = 0x23; // LI=0, VN=4, Mode=3
    for (ADDRINFOW *candidate = result; candidate && ret.empty(); candidate = candidate->ai_next) {
        const SOCKET sock = ::socket(candidate->ai_family, candidate->ai_socktype, candidate->ai_protocol);
        if (sock == INVALID_SOCKET)
            continue;
        DWORD timeout = 2000;
        ::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeout), sizeof(timeout));
        ::setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&timeout), sizeof(timeout));
        // Connected UDP restricts replies to the resolved peer. A per-request nonce in transmit timestamp
        // is echoed by servers as originate timestamp, preventing stale/spoofed packets from being accepted.
        if (::connect(sock, candidate->ai_addr, static_cast<int>(candidate->ai_addrlen)) == 0) {
            std::memset(request, 0, sizeof(request));
            request[0] = 0x23; // LI=0, VN=4, Mode=3
            LARGE_INTEGER nonce = {};
            ::QueryPerformanceCounter(&nonce);
            write_be32(request + 40, static_cast<uint32_t>(nonce.QuadPart >> 32));
            write_be32(request + 44, static_cast<uint32_t>(nonce.QuadPart));
            if (::send(sock, reinterpret_cast<const char *>(request), sizeof(request), 0) == sizeof(request)) {
                unsigned char reply[512] = {};
                const int received = ::recv(sock, reinterpret_cast<char *>(reply), sizeof(reply), 0);
                if (received >= 48) {
                    const unsigned version = (reply[0] >> 3) & 0x7;
                    const unsigned mode = reply[0] & 0x7;
                    const unsigned leap = reply[0] >> 6;
                    const unsigned stratum = reply[1];
                    const bool valid = (version == 3 || version == 4) && (mode == 4 || mode == 5) &&
                                       leap != 3 && stratum >= 1 && stratum <= 15 &&
                                       std::memcmp(reply + 24, request + 40, 8) == 0 &&
                                       read_be32(reply + 40) != 0;
                    if (valid) {
                        const uint64_t ntp_secs = read_be32(reply + 40);
                        const uint64_t frac = read_be32(reply + 44);
                        constexpr uint64_t kNtpToUnixSeconds = 2208988800ULL;
                        constexpr uint64_t kUnixToFileTimeSeconds = 11644473600ULL;
                        if (ntp_secs > kNtpToUnixSeconds) {
                            const uint64_t unix_secs = ntp_secs - kNtpToUnixSeconds;
                            const ULONGLONG ticks = ((unix_secs + kUnixToFileTimeSeconds) * 10000000ULL) +
                                                    ((frac * 10000000ULL) >> 32);
                            FILETIME ft = {};
                            ft.dwLowDateTime = static_cast<DWORD>(ticks & 0xFFFFFFFF);
                            ft.dwHighDateTime = static_cast<DWORD>(ticks >> 32);
                            SYSTEMTIME utc = {}, local = {};
                            if (::FileTimeToSystemTime(&ft, &utc) &&
                                ::SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local)) {
                                wchar_t buf[64] = {};
                                swprintf_s(buf, L"%04u-%02u-%02u %02u:%02u:%02u", local.wYear, local.wMonth,
                                           local.wDay, local.wHour, local.wMinute, local.wSecond);
                                ret = buf;
                            }
                        }
                    }
                }
            }
        }
        ::closesocket(sock);
    }
    ::FreeAddrInfoW(result);
    ::WSACleanup();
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
    internal::set_result(ret, -1L);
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
    internal::set_result(ret, -1L);
    UINT type = 0;
    if (::SystemParametersInfoW(SPI_GETFONTSMOOTHINGTYPE, 0, &type, 0))
        internal::set_result(ret, static_cast<long>(type));
}

// ---- 权限相关（高危，均写审计日志）----

void op::Op::IsSurrpotVt(long *ret) {
    internal::set_result(ret, 0L);
    int regs[4] = {0, 0, 0, 0};
    __cpuid(regs, 1);
    bool supported = (regs[2] & (1 << 5)) != 0; // Intel VT-x
    __cpuid(regs, 0x80000000);
    if (static_cast<unsigned>(regs[0]) >= 0x80000001u) {
        __cpuid(regs, 0x80000001);
        supported = supported || ((regs[2] & (1 << 2)) != 0); // AMD-V / SVM
    }
    internal::set_result(ret, supported ? 1L : 0L);
}

void op::Op::SetUAC(int enable, long *ret) {
    internal::set_result(ret, 0L);
    if (enable != 0 && enable != 1) {
        setlog("op: SetUAC rejected invalid enable=%d", enable);
        return;
    }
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
    if (type < 0 || type > 4) {
        setlog("op: ExitOs rejected invalid type=%d", type);
        return;
    }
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
        if (HMODULE powr = ::LoadLibraryExW(L"powrprof.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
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
