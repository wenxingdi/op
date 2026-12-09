#include "VncMouse.h"

#include "../../net/vnc/RfbClient.h"

#define NOMINMAX
#include <windows.h>

namespace op::input {

namespace {

// RFB 没有"按下持续多少毫秒"的概念，点击间隔只是给远端 UI 留反应时间。
constexpr DWORD kVncClickGapMs = 20;
constexpr DWORD kVncDoubleClickGapMs = 40;

} // namespace

VncMouse::VncMouse(std::shared_ptr<net::vnc::RfbClient> client) : _client(std::move(client)) {
    _hwnd = nullptr;
    _mode = 0;
    _x = _y = 0;
    _button_state = 0;
}

VncMouse::~VncMouse() = default;

long VncMouse::Bind(HWND h, int mode) {
    // VNC 后端不看窗口句柄（坐标是远端帧缓冲坐标），绑定只是状态记录。
    // 句柄可能是桌面窗口或 0，都不能像 WinMouse 那样要求 IsWindow。
    _hwnd = h;
    _mode = mode;
    _x = _y = 0;
    _button_state = 0;
    _mask = 0;
    return _client ? 1 : 0;
}

long VncMouse::UnBind() {
    // 先把还按着的键放掉：UnBindWindow 之后没人会再发那个 Up 事件，
    // 远端会一直处于"某键按下"状态，表现为拖拽粘滞。
    if (_client && _mask != 0) {
        _mask = 0;
        _client->SendPointer(_x, _y, 0);
    }
    _hwnd = nullptr;
    _mode = 0;
    _x = _y = 0;
    _button_state = 0;
    _mask = 0;
    return 1;
}

long VncMouse::GetCursorPos(long &x, long &y) {
    // 返回我们**发出过**的远端坐标，而不是本地系统光标。
    // 本地光标在 VNC 场景下没有意义，读它会让上层算错相对偏移。
    x = _x;
    y = _y;
    return 1;
}

long VncMouse::GetCursorShape(std::wstring &ret) {
    // 远端光标形状需要 CursorPseudoEncoding(-239)，当前未声明该编码。
    ret.clear();
    return 0;
}

long VncMouse::MoveR(int rx, int ry) {
    return MoveTo(_x + rx, _y + ry);
}

bool VncMouse::pointer(int mask) {
    if (!_client || !_client->connected())
        return false;
    return _client->SendPointer(_x, _y, mask);
}

long VncMouse::MoveTo(int x, int y) {
    _x = x;
    _y = y;
    if (!pointer(_mask))
        return 0;
    trace_move(x, y);
    return 1;
}

long VncMouse::press(int mask, long trace_flag) {
    _mask |= mask;
    if (!pointer(_mask))
        return 0;
    trace_button(trace_flag);
    return 1;
}

long VncMouse::release(int mask, long trace_flag) {
    _mask &= ~mask;
    if (!pointer(_mask))
        return 0;
    trace_button(trace_flag);
    return 1;
}

long VncMouse::click_once(int mask, long trace_flag) {
    if (!press(mask, trace_flag))
        return 0;
    ::Sleep(kVncClickGapMs);
    return release(mask, trace_flag);
}

long VncMouse::click_twice(int mask, long trace_flag) {
    if (!click_once(mask, trace_flag))
        return 0;
    ::Sleep(kVncDoubleClickGapMs);
    return click_once(mask, trace_flag);
}

long VncMouse::wheel_turn(bool up, int times) {
    // RFB 滚轮是"按下 bit + 立即抬起"，一个脉冲对应一格。
    // down/up 之间必须有一次独立事件，否则远端把两个 bit 合并当成没动作。
    const int bit = up ? kMaskWheelUp : kMaskWheelDown;
    if (!_client || !_client->connected())
        return 0;
    for (int i = 0; i < times; ++i) {
        if (!_client->SendPointer(_x, _y, _mask | bit))
            return 0;
        if (!_client->SendPointer(_x, _y, _mask))
            return 0;
    }
    trace_wheel(up ? MOUSEEVENTF_WHEEL : MOUSEEVENTF_WHEEL, up ? 1 : -1);
    return 1;
}

long VncMouse::LeftClick() { return click_once(kMaskLeft, MOUSEEVENTF_LEFTDOWN); }
long VncMouse::LeftDoubleClick() { return click_twice(kMaskLeft, MOUSEEVENTF_LEFTDOWN); }
long VncMouse::LeftDown() { return press(kMaskLeft, MOUSEEVENTF_LEFTDOWN); }
long VncMouse::LeftUp() { return release(kMaskLeft, MOUSEEVENTF_LEFTUP); }

long VncMouse::MiddleClick() { return click_once(kMaskMiddle, MOUSEEVENTF_MIDDLEDOWN); }
long VncMouse::MiddleDoubleClick() { return click_twice(kMaskMiddle, MOUSEEVENTF_MIDDLEDOWN); }
long VncMouse::MiddleDown() { return press(kMaskMiddle, MOUSEEVENTF_MIDDLEDOWN); }
long VncMouse::MiddleUp() { return release(kMaskMiddle, MOUSEEVENTF_MIDDLEUP); }

long VncMouse::RightClick() { return click_once(kMaskRight, MOUSEEVENTF_RIGHTDOWN); }
long VncMouse::RightDoubleClick() { return click_twice(kMaskRight, MOUSEEVENTF_RIGHTDOWN); }
long VncMouse::RightDown() { return press(kMaskRight, MOUSEEVENTF_RIGHTDOWN); }
long VncMouse::RightUp() { return release(kMaskRight, MOUSEEVENTF_RIGHTUP); }

// XButton1/2 在 RFB 里是 bit5/bit6；部分服务端（老的 UltraVNC）只认 8/16 位，
// 那种情况下会表现为"侧键无反应"，属服务端能力限制。
long VncMouse::XButton1Click() { return click_once(kMaskX1, MOUSEEVENTF_XDOWN); }
long VncMouse::XButton1DoubleClick() { return click_twice(kMaskX1, MOUSEEVENTF_XDOWN); }
long VncMouse::XButton1Down() { return press(kMaskX1, MOUSEEVENTF_XDOWN); }
long VncMouse::XButton1Up() { return release(kMaskX1, MOUSEEVENTF_XUP); }

long VncMouse::XButton2Click() { return click_once(kMaskX2, MOUSEEVENTF_XDOWN); }
long VncMouse::XButton2DoubleClick() { return click_twice(kMaskX2, MOUSEEVENTF_XDOWN); }
long VncMouse::XButton2Down() { return press(kMaskX2, MOUSEEVENTF_XDOWN); }
long VncMouse::XButton2Up() { return release(kMaskX2, MOUSEEVENTF_XUP); }

long VncMouse::Wheel(int delta) {
    // 与 WinMouse 口径一致：delta 以 120(=WHEEL_DELTA) 为一格。
    const int steps = delta / WHEEL_DELTA;
    if (steps == 0)
        return 0;
    return wheel_turn(steps > 0, steps > 0 ? steps : -steps);
}

long VncMouse::HWheel(int delta) {
    // RFB ButtonMask 没有横向滚轮位；横向滚动在远端只能靠 Shift+滚轮近似，
    // 这里明确不支持（返回 0），避免"看起来成功但方向乱滚"。
    (void)delta;
    return 0;
}

long VncMouse::WheelDown() { return wheel_turn(false, 1); }
long VncMouse::WheelUp() { return wheel_turn(true, 1); }

} // namespace op::input
