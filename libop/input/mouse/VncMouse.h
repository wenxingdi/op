#pragma once

#include "../../base/Types.h"
#include "../mouse/WinMouse.h"

#include <memory>

namespace op::net::vnc {
class RfbClient;
}

namespace op::input {

// VNC(RFB) 鼠标后端：把 op 的鼠标语义转成 RFB PointerEvent。
//
// 继承 WinMouse 是为了复用轨迹录制钩子（trace_move/trace_button）与
// 拟人轨迹算法（MoveToSmooth/MovePath/DragPath 内部都回调虚函数 MoveTo，
// 因此只覆写原语即可，不必重写轨迹逻辑）。
//
// **凡是在基类里按 _mode switch 的入口都必须覆写**：未知 mode 落到末尾
// return 0，不覆写就是"调了没反应也不报错"。
class VncMouse : public WinMouse {
  public:
    explicit VncMouse(std::shared_ptr<net::vnc::RfbClient> client);
    ~VncMouse() override;

    long Bind(HWND h, int mode) override;

    long UnBind() override;

    long GetCursorPos(long &x, long &y) override;

    long GetCursorShape(std::wstring &ret) override;

    long MoveR(int rx, int ry) override;

    long MoveTo(int x, int y) override;

    long LeftClick() override;
    long LeftDoubleClick() override;
    long LeftDown() override;
    long LeftUp() override;

    long MiddleClick() override;
    long MiddleDoubleClick() override;
    long MiddleDown() override;
    long MiddleUp() override;

    long RightClick() override;
    long RightDoubleClick() override;
    long RightDown() override;
    long RightUp() override;

    long XButton1Click() override;
    long XButton1DoubleClick() override;
    long XButton1Down() override;
    long XButton1Up() override;

    long XButton2Click() override;
    long XButton2DoubleClick() override;
    long XButton2Down() override;
    long XButton2Up() override;

    long Wheel(int delta) override;
    long HWheel(int delta) override;
    long WheelDown() override;
    long WheelUp() override;

  private:
    // RFB ButtonMask：bit0=左 bit1=中 bit2=右 bit3=滚轮上 bit4=滚轮下 bit5/6=退/进
    static constexpr int kMaskLeft = 1;
    static constexpr int kMaskMiddle = 2;
    static constexpr int kMaskRight = 4;
    static constexpr int kMaskWheelUp = 8;
    static constexpr int kMaskWheelDown = 16;
    static constexpr int kMaskX1 = 32;
    static constexpr int kMaskX2 = 64;

    bool pointer(int mask);
    long press(int mask, long trace_flag);
    long release(int mask, long trace_flag);
    long click_once(int mask, long trace_flag);
    long click_twice(int mask, long trace_flag);
    long wheel_turn(bool up, int times);

    std::shared_ptr<net::vnc::RfbClient> _client;
    int _mask = 0; // 当前按下的 RFB 按键位
};

} // namespace op::input
