#ifndef OP_HOOK_SELF_INJECT_H_
#define OP_HOOK_SELF_INJECT_H_

// SetWindowsHookEx 自注入（2026-12-09，功能增强规划 阶段四 #9 / dx.inject=winhook）。
//
// 背景：dx/dx2/dx3 的显示 hook 一直是同一套做派 —— blackbone Attach 目标 →
// CreateRemoteThread + LoadLibraryW 把 op DLL 塞进目标 → 再远程调用 SetDisplayHook。
// 这套组合在网络游戏的安全模块里是**首要识别特征**，命中后常见结果是注入被拦
// （d3d9/dinput8 都不出现，见 HookCaptureTest.BindLoadsMissingGraphicsAndInputModulesOnDemand），
// 或者更糟：DLL 进去了但远程 RPC 被静默丢弃。
//
// WH_GETMESSAGE 钩子是把同一个 DLL 载入目标进程的最常规手段：输入法、屏幕取词、
// 无障碍工具都这么干，系统自己负责把 DLL 映射进去并回调我们的过程。目标线程下一次
// PeekMessage/GetMessage 时我们就拿到了执行权，此时调用 SetDisplayHook 与远程注入
// 那条路的终点完全一样。
//
// 时序（宿主侧）：
//   1. 在命名共享内存段里写下"要装什么"（hwnd / render_type / pid）
//   2. SetWindowsHookExW(WH_GETMESSAGE, 本模块内的过程指针, 本模块, 目标线程 id)
//   3. PostThreadMessageW(WM_NULL) 催一下目标线程，让它进消息循环
//   4. 轮询共享内存里的 status，直到 1（成功）/ 负数（失败）/ 超时
//   5. 成功后立刻 UnhookWindowsHookEx —— 钩子只用于"载入 + 递一次话"，
//      常驻钩子会拖慢目标线程并且更容易被检测；显示 hook 自己由 detour 维持。
//      DLL 之所以卸不掉，是目标侧用了 GET_MODULE_HANDLE_EX_FLAG_PIN 钉住了自己。
//
// 限制（必须显式失败，不能悄悄退化）：
//   - 位数必须与宿主一致：x64 宿主进程里加载不了 op_x86.dll，也就拿不到 x86 目标
//     需要的钩子模块句柄。此时返回 0 并由调用方回落到远程注入。
//   - 宿主必须是 DLL 形态（op_x64.dll / op_c_api_x64.dll）。若调用方把本文件链进了
//     exe，SetWindowsHookEx 会失败（ERROR_INVALID_PARAMETER / 无 DllMain）。

#include <Windows.h>

#include <cstdint>
#include <string>

namespace op::hook {

// 共享内存段里的引导记录。只在宿主的写入与目标的读取之间用一次，
// 布局必须跨位数一致（固定宽度），不能放指针/引用。
#pragma pack(push, 4)
struct HookBootstrapRecord {
    uint32_t magic;       // kHookBootstrapMagic
    uint32_t version;     // kHookBootstrapVersion
    uint32_t pid;         // 目标进程（双端都校验，防止段名撞车读错记录）
    uint32_t render_type; // RDT_DX_D3D9 等
    uint64_t hwnd;        // 目标窗口
    int32_t status;       // 0=待处理, 1=SetDisplayHook 返回 1, 负数=失败
    int32_t last_error;   // 失败时的 GetLastError（诊断用）
    wchar_t module_path[260]; // 目标侧钉住用的模块路径（诊断）
};
#pragma pack(pop)

constexpr uint32_t kHookBootstrapMagic = 0x4248504Fu; // 'OPHB'
constexpr uint32_t kHookBootstrapVersion = 1;

// 共享段名：Local\ 作用域按会话隔离，避免多用户会话互相串。
std::wstring MakeHookBootstrapName(uint32_t pid);

// 初始化记录（magic/version/pid/hwnd/render_type，status 归零）。
void InitHookBootstrapRecord(HookBootstrapRecord &record, uint32_t pid, uint64_t hwnd, uint32_t render_type);

// 记录是否可用：魔数/版本/pid 都对上，且窗口句柄与渲染类型非空。
bool IsHookBootstrapUsable(const HookBootstrapRecord &record, uint32_t pid);

// 目标侧钩子过程。放进 WH_GETMESSAGE 后，第一次被回调时完成"读引导记录 →
// 钉住自身模块 → SetDisplayHook"，随后立刻变为纯转发。
LRESULT CALLBACK OpGetMessageHookProc(int code, WPARAM wparam, LPARAM lparam);

// 宿主侧入口：装钩子 → 等目标侧完成 → 卸钩子。
// 返回：1 = 显示 hook 已在目标进程里装好；0 = 失败（err 写入原因）。
long InstallDisplayHookViaWindowHook(HWND hwnd, long render_type, DWORD timeout_ms, std::wstring *err);

// 目标位数是否与宿主一致（不一致时本方案不可用）。仅作诊断/判据，不改变行为。
bool TargetMatchesHostBitness(DWORD pid);

} // namespace op::hook

#endif // OP_HOOK_SELF_INJECT_H_
