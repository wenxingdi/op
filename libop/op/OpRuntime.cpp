#include "OpContext.h"
#include "OpResult.h"

#include "base/Environment.h"
#include "base/Utils.h"

#include <libop.h>
#include <Shlwapi.h>
#include <tchar.h>

#include <cstdio>
#include <cwctype>
#include <mutex>
#include <random>
#include <string>
#include <vector>

namespace {
// 线程级随机引擎: thread_local 首次调用播种，与 Utils::thread_rng 同口径。
// 公开随机 API（GetRandomNumber/GetRandomDouble/GaiLu）会被宿主的多个 worker
// 线程并发调用，进程级共享 mt19937 有数据竞争；内部轨迹随机已是 thread_local。
std::mt19937 &Rng() {
    static thread_local std::mt19937 rng{std::random_device{}()};
    return rng;
}
// 2026-12-11 opt2：SetPath/GetPath 对 m_context->curr_path 是**非原子的 std::wstring 赋值**，
// 两个线程对同一个 handle 并发调用会交错 realloc/free → 进程级堆损坏
// （实测 ConcurrencyBatchTest.SameInstanceReentryIsObservable 用 --gtest_repeat 跑到第 4~6 次
//  必崩 0xC0000374；round-1 DLL 同样崩，属**既有缺陷**而非本轮回归）。
// 这里用一把文件级锁兜住：SetPath 属低频配置调用，串行化无性能影响，且不动 ABI/头文件。
namespace {
std::mutex g_path_mtx;
}
} // namespace

std::wstring op::Op::Ver() {
    return _T(OP_VERSION);
}

void op::Op::SetPath(const wchar_t *path, long *ret) {
    std::lock_guard<std::mutex> lk(g_path_mtx);
    std::wstring fpath = path;
    replacew(fpath, L"/", L"\\");
    if (fpath.find(L'\\') != std::wstring::npos && ::PathFileExistsW(fpath.data())) {
        m_context->curr_path = fpath;
        m_context->image_proc._curr_path = m_context->curr_path;
        m_context->bkproc._curr_path = m_context->curr_path;
        internal::set_result(ret, 1L);
    } else {

        if (!fpath.empty() && fpath[0] != L'\\')
            fpath = m_context->curr_path + L'\\' + fpath;
        else
            fpath = m_context->curr_path + fpath;
        if (::PathFileExistsW(fpath.data())) {
            // 必须写 fpath（curr_path + 子目录拼接后的完整路径），不能写 path（原始入参）：
            // 首分支写的就是规范化后的 fpath，这里写原始串会让后续相对解析基于错误基准。
            m_context->curr_path = fpath;
            m_context->image_proc._curr_path = m_context->curr_path;
            m_context->bkproc._curr_path = m_context->curr_path;
            internal::set_result(ret, 1L);
        } else {
            setlog("path '%s' not exists", fpath.data());
            internal::set_result(ret, 0L);
        }
    }
}

void op::Op::GetPath(std::wstring &path) {
    path = m_context->curr_path;
}

void op::Op::GetBasePath(std::wstring &path) {
    path = RuntimeEnvironment::getBasePath();
}

void op::Op::GetID(long *ret) {
    internal::set_result(ret, m_context->id);
}

void op::Op::GetLastError(long *ret) {
    internal::set_result(ret, ::GetLastError());
}

void op::Op::SetShowErrorMsg(long show_type, long *ret) {
    RuntimeEnvironment::m_showErrorMsg = show_type;
    internal::set_result(ret, 1L);
}

void op::Op::Sleep(long millseconds, long *ret) {
    ::Sleep(millseconds);
    internal::set_result(ret, 1L);
}

void op::Op::Delay(long mis, long *ret) {
    internal::set_result(ret, ::Delay(mis));
}

void op::Op::Delays(long mis_min, long mis_max, long *ret) {
    internal::set_result(ret, ::Delays(mis_min, mis_max));
}

void op::Op::GetScreenWidth(long *ret) {
    internal::set_result(ret, static_cast<long>(::GetSystemMetrics(SM_CXSCREEN)));
}

void op::Op::GetScreenHeight(long *ret) {
    internal::set_result(ret, static_cast<long>(::GetSystemMetrics(SM_CYSCREEN)));
}

void op::Op::GetScreenDepth(long *ret) {
    HDC dc = ::GetDC(nullptr);
    const int depth = dc ? ::GetDeviceCaps(dc, BITSPIXEL) : 0;
    if (dc)
        ::ReleaseDC(nullptr, dc);
    internal::set_result(ret, static_cast<long>(depth));
}

void op::Op::GetDPI(long *ret) {
    internal::set_result(ret, static_cast<long>(::GetDpiForSystem()));
}

void op::Op::GetTime(std::wstring &ret) {
    SYSTEMTIME st;
    ::GetLocalTime(&st);
    wchar_t buf[32] = {0};
    swprintf_s(buf, _countof(buf), L"%04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour,
               st.wMinute, st.wSecond);
    ret = buf;
}

void op::Op::Beep(long freq, long dur, long *ret) {
    internal::set_result(ret, ::Beep(static_cast<DWORD>(freq), static_cast<DWORD>(dur)) ? 1L : 0L);
}

void op::Op::GetRandomNumber(long min, long max, long *ret) {
    if (min > max)
        std::swap(min, max);
    std::uniform_int_distribution<long> dist(min, max);
    internal::set_result(ret, dist(Rng()));
}

void op::Op::GetRandomDouble(double min, double max, double *ret) {
    if (min > max)
        std::swap(min, max);
    std::uniform_real_distribution<double> dist(min, max);
    *ret = dist(Rng());
}

void op::Op::GaiLu(long p, long *ret) {
    if (p <= 0) {
        internal::set_result(ret, 0L);
        return;
    }
    if (p == 1) {
        internal::set_result(ret, 1L);
        return;
    }
    std::uniform_int_distribution<long> dist(0, p - 1);
    internal::set_result(ret, dist(Rng()) == 0 ? 1L : 0L);
}

void op::Op::GetMachineCode(std::wstring &ret) {
    ret.clear();
    HKEY key = nullptr;
    // 64位视图读 MachineGuid(32位进程也能取到本机唯一标识)
    if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", 0,
                        KEY_READ | KEY_WOW64_64KEY, &key) == ERROR_SUCCESS) {
        wchar_t buf[64] = {0};
        DWORD size = sizeof(buf);
        DWORD type = 0;
        if (::RegQueryValueExW(key, L"MachineGuid", nullptr, &type, reinterpret_cast<LPBYTE>(buf), &size) ==
                ERROR_SUCCESS &&
            type == REG_SZ) {
            ret = buf;
        }
        ::RegCloseKey(key);
    }
}

void op::Op::IsElevated(long *ret) {
    // 不用 IsUserAnAdmin（依赖 _WIN32_WINNT>=0x0600 声明，本项目未达标）；
    // 直查进程令牌提权状态，语义等价：UAC 开启时管理员进程 TokenIsElevated=1
    HANDLE token = nullptr;
    if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token) == FALSE) {
        internal::set_result(ret, 0L);
        return;
    }
    TOKEN_ELEVATION elevation = {};
    DWORD len = 0;
    const BOOL ok =
        ::GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &len);
    ::CloseHandle(token);
    internal::set_result(ret, (ok && elevation.TokenIsElevated) ? 1L : 0L);
}

void op::Op::EnableDebugPrivilege(long *ret) {
    internal::set_result(ret, 0L);
    HANDLE token = nullptr;
    if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token) == FALSE)
        return;
    LUID luid = {};
    if (::LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &luid) == FALSE) {
        ::CloseHandle(token);
        return;
    }
    TOKEN_PRIVILEGES tp = {};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Luid = luid;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    // AdjustTokenPrivileges 即使部分生效也返回 TRUE，须用 GetLastError 区分
    if (::AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), nullptr, nullptr) != FALSE &&
        ::GetLastError() != ERROR_NOT_ALL_ASSIGNED) {
        internal::set_result(ret, 1L);
    }
    ::CloseHandle(token);
}

void op::Op::GetLastErrorString(std::wstring &ret) {
    ret.clear();
    // 必须最先捕获：后续任何 Win32 调用都会覆盖线程错误码
    const DWORD err = ::GetLastError();
    if (err == 0)
        return;
    wchar_t *buf = nullptr;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD len = ::FormatMessageW(flags, nullptr, err, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                       reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
    if (len > 0 && buf) {
        ret.assign(buf, len);
        // 去掉尾随的 \r\n
        while (!ret.empty() && (ret.back() == L'\r' || ret.back() == L'\n'))
            ret.pop_back();
    }
    if (buf)
        ::LocalFree(buf);
}

// ---- #4 注册表四件套（2026-11-23）----
namespace {

bool split_reg_path(const std::wstring &path, HKEY &root, std::wstring &sub) {
    const size_t sep = path.find(L'\\');
    std::wstring head = sep == std::wstring::npos ? path : path.substr(0, sep);
    for (auto &c : head)
        c = static_cast<wchar_t>(towupper(c));
    if (head == L"HKCU" || head == L"HKEY_CURRENT_USER") {
        root = HKEY_CURRENT_USER;
    } else if (head == L"HKLM" || head == L"HKEY_LOCAL_MACHINE") {
        root = HKEY_LOCAL_MACHINE;
    } else if (head == L"HKCR" || head == L"HKEY_CLASSES_ROOT") {
        root = HKEY_CLASSES_ROOT;
    } else if (head == L"HKU" || head == L"HKEY_USERS") {
        root = HKEY_USERS;
    } else if (head == L"HKCC" || head == L"HKEY_CURRENT_CONFIG") {
        root = HKEY_CURRENT_CONFIG;
    } else {
        return false;
    }
    sub = sep == std::wstring::npos ? L"" : path.substr(sep + 1);
    return true;
}

} // namespace

void op::Op::RegistryReadString(const wchar_t *path, const wchar_t *name, std::wstring &retstr, long *ret) {
    retstr.clear();
    internal::set_result(ret, 0L);
    if (!path || !path[0])
        return;
    HKEY root = nullptr;
    std::wstring sub;
    if (!split_reg_path(path, root, sub))
        return;
    HKEY key = nullptr;
    if (::RegOpenKeyExW(root, sub.empty() ? nullptr : sub.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS)
        return;
    const wchar_t *value_name = (name && name[0]) ? name : nullptr;
    DWORD type = 0, size = 0;
    if (::RegQueryValueExW(key, value_name, nullptr, &type, nullptr, &size) != ERROR_SUCCESS ||
        (type != REG_SZ && type != REG_EXPAND_SZ) || size < sizeof(wchar_t)) {
        ::RegCloseKey(key);
        return;
    }
    std::vector<wchar_t> buf(size / sizeof(wchar_t) + 1, L'\0');
    DWORD got = size;
    if (::RegQueryValueExW(key, value_name, nullptr, &type, reinterpret_cast<LPBYTE>(buf.data()), &got) ==
        ERROR_SUCCESS) {
        size_t len = got / sizeof(wchar_t);
        if (len > 0 && buf[len - 1] == L'\0')
            --len;
        std::wstring value(buf.data(), len);
        if (type == REG_EXPAND_SZ && !value.empty()) {
            DWORD need = ::ExpandEnvironmentStringsW(value.c_str(), nullptr, 0);
            if (need > 1) {
                std::vector<wchar_t> expanded(need, L'\0');
                if (::ExpandEnvironmentStringsW(value.c_str(), expanded.data(), need) > 0)
                    value.assign(expanded.data());
            }
        }
        retstr = std::move(value);
        internal::set_result(ret, 1L);
    }
    ::RegCloseKey(key);
}

void op::Op::RegistryWriteString(const wchar_t *path, const wchar_t *name, const wchar_t *value, long *ret) {
    internal::set_result(ret, 0L);
    if (!path || !path[0] || !value)
        return;
    HKEY root = nullptr;
    std::wstring sub;
    if (!split_reg_path(path, root, sub) || sub.empty())
        return;
    HKEY key = nullptr;
    DWORD disp = 0;
    if (::RegCreateKeyExW(root, sub.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, &disp) != ERROR_SUCCESS)
        return;
    const wchar_t *value_name = (name && name[0]) ? name : nullptr;
    const DWORD bytes = static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t));
    const LONG rc = ::RegSetValueExW(key, value_name, 0, REG_SZ, reinterpret_cast<const BYTE *>(value), bytes);
    ::RegCloseKey(key);
    internal::set_result(ret, rc == ERROR_SUCCESS ? 1L : 0L);
}

void op::Op::RegistryReadDword(const wchar_t *path, const wchar_t *name, long *value, long *ret) {
    if (value)
        *value = 0;
    internal::set_result(ret, 0L);
    if (!path || !path[0])
        return;
    HKEY root = nullptr;
    std::wstring sub;
    if (!split_reg_path(path, root, sub))
        return;
    HKEY key = nullptr;
    if (::RegOpenKeyExW(root, sub.empty() ? nullptr : sub.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS)
        return;
    const wchar_t *value_name = (name && name[0]) ? name : nullptr;
    DWORD type = 0, data = 0, size = sizeof(data);
    if (::RegQueryValueExW(key, value_name, nullptr, &type, reinterpret_cast<LPBYTE>(&data), &size) == ERROR_SUCCESS &&
        type == REG_DWORD && size == sizeof(DWORD)) {
        if (value)
            *value = static_cast<long>(data);
        internal::set_result(ret, 1L);
    }
    ::RegCloseKey(key);
}

void op::Op::RegistryWriteDword(const wchar_t *path, const wchar_t *name, long value, long *ret) {
    internal::set_result(ret, 0L);
    if (!path || !path[0])
        return;
    HKEY root = nullptr;
    std::wstring sub;
    if (!split_reg_path(path, root, sub) || sub.empty())
        return;
    HKEY key = nullptr;
    DWORD disp = 0;
    if (::RegCreateKeyExW(root, sub.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, &disp) != ERROR_SUCCESS)
        return;
    const wchar_t *value_name = (name && name[0]) ? name : nullptr;
    const DWORD data = static_cast<DWORD>(value);
    const LONG rc = ::RegSetValueExW(key, value_name, 0, REG_DWORD, reinterpret_cast<const BYTE *>(&data), sizeof(data));
    ::RegCloseKey(key);
    internal::set_result(ret, rc == ERROR_SUCCESS ? 1L : 0L);
}
