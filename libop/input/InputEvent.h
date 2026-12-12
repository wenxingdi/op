#pragma once
#ifndef OP_INPUT_INPUT_EVENT_H_
#define OP_INPUT_INPUT_EVENT_H_

// 时间轴层的事件记录（批 E 2026-11-22）。
//
// 落盘格式是 **JSONL**（一行一个事件），字段与规划 §6 一致：
//   {"t":123.4,"type":"mouse_move","vk":0,"x":300,"y":200,"wheel":0,"flags":0}
//
// 设计取舍（为什么不用"每个 API 一个事件类型"）：
//   鼠标移动是高频事件（MoveToSmooth 一次能产生上百个 MoveTo），用独立的
//   mouse_move 类型可以让回放端**合并/抽稀**；而按键/滚轮是离散事件，
//   必须原样重放（少一个 down 就是点了个寂寞）。
//
// flags 的语义按事件类型分（与 Win32 的 MOUSEEVENTF_* 数值对齐，便于核对）：
//   mouse_move      0（纯移动，不带按键状态）
//   mouse_button    MOUSEEVENTF_LEFTDOWN/LEFTUP/RIGHT.../XDOWN/XUP（0x0002/0x0004/…）
//   mouse_wheel     MOUSEEVENTF_WHEEL(0x0800) 或 MOUSEEVENTF_HWHEEL(0x1000)
//   key             KEYEVENTF_EXTENDEDKEY(0x0001) | KEYEVENTF_KEYUP(0x0002)
//   key_char        KEYEVENTF_UNICODE(0x0004)；x 字段复用为字符码
//   sync（主从投递）不落盘，只在总线内部流动。
//
// 坐标系：x/y 是**客户区坐标**（与 Mouse/Key 各 API 同口径，见 libop.h 顶部约定）。
// 未绑定窗口时客户区即屏幕坐标。回放时要落在同一个绑定窗口上才有意义——
// 这一点在 InputPlayback 的 JSON 里以 "bound":0/1 报出来，不做静默假装。

#include <string>

namespace op::input {

enum class InputEventType : int {
    MouseMove = 0,
    MouseButton = 1,
    MouseWheel = 2,
    Key = 3,
    KeyChar = 4,
};

// `type` 字段的字符串形式（JSONL 落盘用）
const wchar_t *input_event_type_name(InputEventType type);

struct InputEvent {
    // 相对录制起点的时间（毫秒，浮点保留亚毫秒精度：高速移动时相邻事件可能 <1ms）
    double t = 0.0;
    InputEventType type = InputEventType::MouseMove;
    long vk = 0;
    long x = 0;
    long y = 0;
    long wheel = 0;
    long flags = 0;

    // ---- 外部采集（真人操作录制，2026-12-10 第八批）----
    // 下面三个字段只在"系统输入采集器"产生的事件上非零，OP 自身 API 录制的事件
    // 保持 0，所以旧录制文件与旧回放行为**完全不变**。
    //
    // 为什么需要屏幕坐标：x/y 是客户区坐标，口径依赖"当时绑定的是哪个窗口"。
    // 用户手动操作时鼠标可能在任意窗口、跨越桌面任意位置，甚至录制时 OP 根本没绑定。
    // 屏幕坐标是**唯一不依赖绑定的绝对坐标**，录下来才能在回放时二选一：
    //   有绑定 → 用 sx/sy 换算回目标窗口客户区（replay_on_window）
    //   没绑定 → 直接用 sx/sy 全屏回放（replay_on_screen）
    long sx = 0;
    long sy = 0;
    // 事件发生时的前台窗口句柄。只用于诊断与"按窗口分组回放"，回放不依赖它。
    long hwnd_fg = 0;

    // JSONL 单行（不含换行符）。字段顺序固定为 t,type,vk,x,y,wheel,flags，
    // 外部采集事件在后面追加 ,sx,sy,hwnd —— 追加而非改序，旧解析器读到多余键
    // 会忽略，新解析器缺键则按 0 处理，两个方向都兼容。
    std::wstring to_jsonl() const;

    // 是否为外部采集（真人操作）事件。
    bool external() const {
        return sx != 0 || sy != 0 || hwnd_fg != 0;
    }
};

// 解析一行 JSONL。结构不合法（缺字段/类型不符）返回 false。
// 未知的 type 字符串视为不合法：宁可拒绝，也不要把事件错投成移动。
bool parse_input_event(const std::wstring &line, InputEvent &out);

} // namespace op::input

#endif // OP_INPUT_INPUT_EVENT_H_
