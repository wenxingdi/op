#include "HookSelfInject.h"

#include "../base/Utils.h"
#include "HookExport.h"

#include <atomic>
#include <cstring>

namespace op::hook {
namespace {

// IsWow64Process2 在 Win10 1709+ 可用；本机 1909 有，但仍按 GetProcAddress 取，
// 免得在更老的机器上启动即失败。
using IsWow64Process2Fn = BOOL(WINAPI *)(HANDLE, USHORT *, USHORT *);

IsWow64Process2Fn wow64_process2() {
    static IsWow64Process2Fn fn = reinterpret_cast<IsWow64Process2Fn>(
        ::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"), "IsWow64Process2"));
    return fn;
}

USHORT process_machine(HANDLE proc) {
    USHORT machine = 0;
    USHORT native = 0;
    if (IsWow64Process2Fn fn = wow64_process2()) {
        if (fn(proc, &machine, &native)) {
            // 对"与系统同位数"的进程返回 IMAGE_FILE_MACHINE_UNKNOWN，
            // 真实位数在 native 里。
            return machine == IMAGE_FILE_MACHINE_UNKNOWN ? native : machine;
        }
        return 0;
    }
    BOOL wow = FALSE;
    if (!::IsWow64Process(proc, &wow))
        return 0;
    return wow ? IMAGE_FILE_MACHINE_I386 : IMAGE_FILE_MACHINE_AMD64;
}

// 取出"包含本钩子过程的模块"。宿主可能是 op_x64.dll / op_c_api_x64.dll，
// 也可能是把本文件链进来的 exe —— 用 FROM_ADDRESS 让系统自己回答，避免猜模块名。
HMODULE module_containing_hook_proc() {
    HMODULE mod = nullptr;
    if (!::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                  GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              reinterpret_cast<LPCWSTR>(&OpGetMessageHookProc), &mod))
        return nullptr;
    return mod;
}

bool module_is_dll(HMODULE mod) {
    wchar_t path[MAX_PATH] = {};
    if (!::GetModuleFileNameW(mod, path, MAX_PATH))
        return false;
    const wchar_t *dot = wcsrchr(path, L'.');
    if (!dot)
        return false;
    return _wcsicmp(dot, L".dll") == 0;
}

// --- 目标侧 -----------------------------------------------------------------

void run_bootstrap_once() {
    const uint32_t pid = ::GetCurrentProcessId();
    const std::wstring name = MakeHookBootstrapName(pid);
    HANDLE map = ::OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name.c_str());
    if (!map)
        return;
    auto *record = static_cast<HookBootstrapRecord *>(
        ::MapViewOfFile(map, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(HookBootstrapRecord)));
    if (!record) {
        ::CloseHandle(map);
        return;
    }

    if (IsHookBootstrapUsable(*record, pid) && record->status == 0) {
        // 先把自己钉住：宿主那边 UnhookWindowsHookEx 之后，若目标进程里这个 DLL 的
        // 引用计数掉到 0，detour 会连着代码一起被卸掉 —— 表现为"刚绑上就截不到帧"。
        HMODULE self = nullptr;
        if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                 reinterpret_cast<LPCWSTR>(&OpGetMessageHookProc), &self)) {
            ::GetModuleFileNameW(self, record->module_path, ARRAYSIZE(record->module_path));
        }
        const long r = ::SetDisplayHook(reinterpret_cast<HWND>(static_cast<uintptr_t>(record->hwnd)),
                                        static_cast<int>(record->render_type));
        record->last_error = static_cast<int32_t>(::GetLastError());
        record->status = (r == 1 ? 1 : -1);
        setlog(L"winhook: SetDisplayHook hwnd=%llu render_type=%u ret=%ld",
               static_cast<unsigned long long>(record->hwnd), record->render_type, r);
    }

    ::UnmapViewOfFile(record);
    ::CloseHandle(map);
}

} // namespace

std::wstring MakeHookBootstrapName(uint32_t pid) {
    return L"Local\\OpHookBootstrap_" + std::to_wstring(pid);
}

void InitHookBootstrapRecord(HookBootstrapRecord &record, uint32_t pid, uint64_t hwnd, uint32_t render_type) {
    record = HookBootstrapRecord{};
    record.magic = kHookBootstrapMagic;
    record.version = kHookBootstrapVersion;
    record.pid = pid;
    record.hwnd = hwnd;
    record.render_type = render_type;
    record.status = 0;
}

bool IsHookBootstrapUsable(const HookBootstrapRecord &record, uint32_t pid) {
    return record.magic == kHookBootstrapMagic && record.version == kHookBootstrapVersion &&
           record.pid == pid && record.hwnd != 0 && record.render_type != 0;
}

LRESULT CALLBACK OpGetMessageHookProc(int code, WPARAM wparam, LPARAM lparam) {
    if (code >= 0) {
        // 只做一次：钩子会在目标线程的每一条消息上被回调（16ms 一次），
        // 装 detour 是重活，重复执行不但慢，还会把自己的 hook 叠多层。
        static LONG done = 0;
        if (::InterlockedCompareExchange(&done, 1, 0) == 0)
            run_bootstrap_once();
    }
    return ::CallNextHookEx(nullptr, code, wparam, lparam);
}

bool TargetMatchesHostBitness(DWORD pid) {
    HANDLE proc = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc)
        return false;
    const USHORT target = process_machine(proc);
    ::CloseHandle(proc);
    const USHORT host = process_machine(::GetCurrentProcess());
    return target != 0 && host != 0 && target == host;
}

long InstallDisplayHookViaWindowHook(HWND hwnd, long render_type, DWORD timeout_ms, std::wstring *err) {
    if (!hwnd || !::IsWindow(hwnd)) {
        if (err)
            *err = L"invalid hwnd";
        return 0;
    }

    DWORD pid = 0;
    const DWORD tid = ::GetWindowThreadProcessId(hwnd, &pid);
    if (!tid || !pid) {
        if (err)
            *err = L"cannot resolve target thread";
        return 0;
    }
    if (tid == ::GetCurrentThreadId()) {
        if (err)
            *err = L"target thread belongs to host process";
        return 0;
    }
    if (!TargetMatchesHostBitness(pid)) {
        if (err)
            *err = L"bitness mismatch (winhook requires same-bitness host)";
        return 0;
    }

    HMODULE self = module_containing_hook_proc();
    if (!self || !module_is_dll(self)) {
        // 本文件被静态链进了 exe：系统无法把 exe 映射成钩子模块。
        if (err)
            *err = L"hook module is not a dll";
        return 0;
    }

    const std::wstring name = MakeHookBootstrapName(pid);
    HANDLE map = ::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                      sizeof(HookBootstrapRecord), name.c_str());
    if (!map) {
        if (err)
            *err = L"CreateFileMapping failed: " + std::to_wstring(::GetLastError());
        return 0;
    }
    auto *record = static_cast<HookBootstrapRecord *>(
        ::MapViewOfFile(map, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(HookBootstrapRecord)));
    if (!record) {
        const DWORD gle = ::GetLastError();
        ::CloseHandle(map);
        if (err)
            *err = L"MapViewOfFile failed: " + std::to_wstring(gle);
        return 0;
    }

    InitHookBootstrapRecord(*record, pid, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd)),
                            static_cast<uint32_t>(render_type));

    HHOOK hook = ::SetWindowsHookExW(WH_GETMESSAGE, &OpGetMessageHookProc, self, tid);
    if (!hook) {
        const DWORD gle = ::GetLastError();
        ::UnmapViewOfFile(record);
        ::CloseHandle(map);
        if (err)
            *err = L"SetWindowsHookEx failed: " + std::to_wstring(gle);
        return 0;
    }

    // 目标线程可能正阻塞在 GetMessage 上（没有新消息就不会回调），
    // 一条 WM_NULL 把它叫醒即可；失败不影响（它本来就在跑消息循环的情况）。
    ::PostThreadMessageW(tid, WM_NULL, 0, 0);

    long result = 0;
    const DWORD deadline = ::GetTickCount() + (timeout_ms ? timeout_ms : 3000);
    for (;;) {
        const LONG status =
            ::InterlockedCompareExchange(reinterpret_cast<volatile LONG *>(&record->status), 0, 0);
        if (status == 1) {
            result = 1;
            break;
        }
        if (status < 0) {
            if (err)
                *err = L"SetDisplayHook failed in target: " + std::to_wstring(record->last_error);
            break;
        }
        if (::GetTickCount() >= deadline) {
            if (err)
                *err = L"timeout waiting for target message loop";
            break;
        }
        ::Sleep(10);
    }

    // 无论成败都卸钩子：它只是"载入 + 递一次话"的载体。DLL 由目标侧的 PIN 保证常驻。
    ::UnhookWindowsHookEx(hook);
    ::UnmapViewOfFile(record);
    ::CloseHandle(map);
    return result;
}

} // namespace op::hook
