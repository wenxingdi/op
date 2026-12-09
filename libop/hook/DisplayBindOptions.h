#ifndef OP_HOOK_DISPLAY_BIND_OPTIONS_H_
#define OP_HOOK_DISPLAY_BIND_OPTIONS_H_

// display 模式串上的绑定选项（2026-12-09，功能增强规划 阶段四 #9）。
//
// 为什么需要：dx/dx2/dx3 系列的注入方式原本只有一条路 —— blackbone 的
// Attach + Inject(LoadLibraryW) + 远程调用 SetDisplayHook。网络游戏的安全模块对
// "远程线程 + LoadLibrary" 这一组行为的识别率极高，而 SetWindowsHookEx(WH_GETMESSAGE)
// 是把同一个 DLL 天然载入目标进程的最常规手段（输入法/无障碍工具都这么干），
// 痕迹与成功率都不同。两种方式需要能按进程切换，所以放进 display 串的选项里：
//
//     BindWindowEx(hwnd, "dx.d3d9|dx.inject=winhook", "dx", "dx", 0, 0)
//
// 语法与 VNC 端点串一致（`|` 或 `;` 分隔的 k=v 列表），并且**未知键/未知值一律报错**：
// 拼错的 `dx.inject=wndhook` 若被静默忽略，用户看到的是"注入失败"或"能绑但截黑"，
// 排查成本远高于直接拒绝绑定。
//
// 本文件只依赖标准库，不引入 <Windows.h>，便于在任意测试目标里编译。

#include <string>

namespace op::hook {

enum class InjectMode {
    Auto = 0,     // 默认：远程注入（保持现有行为）
    Remote = 1,   // 显式 remote：blackbone Attach+Inject+远程 RPC
    WindowHook = 2 // SetWindowsHookEx 自注入：DLL 随消息钩子载入目标进程
};

struct DisplayBindOptions {
    InjectMode inject = InjectMode::Auto;
    // 是否显式写了 dx.inject 键（用于区分"没写"与"写了 auto"，
    // 因为非钩子类模式下写 auto 也要报错）。
    bool inject_specified = false;
};

// 把 "dx.d3d9|dx.inject=winhook" 拆成模式名与选项串。
// 没有分隔符时 options 为空、name 原样返回。空模式名返回 false。
bool SplitDisplaySpec(const std::wstring &spec, std::wstring &name, std::wstring &options_text);

// 解析选项串（分隔符 `|` 或 `;`）。成功返回 true；失败时 err 写入原因。
// 空串合法（相当于没有选项）。
bool ParseDisplayBindOptions(const std::wstring &options_text, DisplayBindOptions &out, std::string *err);

// 模式名 → 注入方式；未识别的名字返回 false（调用方应报错而非猜默认值）。
bool ParseInjectMode(const std::wstring &value, InjectMode &mode);

// 注入方式 → 规范名字（日志/错误信息用）。
const wchar_t *InjectModeName(InjectMode mode);

} // namespace op::hook

#endif // OP_HOOK_DISPLAY_BIND_OPTIONS_H_
