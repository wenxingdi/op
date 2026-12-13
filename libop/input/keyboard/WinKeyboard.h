#pragma once
#ifndef OP_INPUT_KEYBOARD_WIN_KEYBOARD_H_
#define OP_INPUT_KEYBOARD_WIN_KEYBOARD_H_
#include "KeyboardBackend.h"

namespace op::input {

class WinKeyboard : public KeyboardBackend {
  public:
    WinKeyboard();

    virtual ~WinKeyboard();

    virtual long Bind(HWND hwnd, long mode);

    virtual long UnBind();

    virtual long GetKeyState(long vk_code);

    virtual long KeyDown(long vk_code);

    // virtual long GetKeyState(long vk_code);

    virtual long KeyUp(long vk_code);

    virtual long WaitKey(long vk_code, unsigned long time_out);

    virtual long KeyPress(long vk_code);

    virtual long InputChar(wchar_t ch);

  private:
    // KeyDown / KeyUp 的共用实现（2026-12-10 opt2 重构）：三种模式 IN_NORMAL /
    // IN_NORMAL2 / IN_WINDOWS 的按下与抬起逐字同构，只有 is_up 一个布尔量不同
    // （影响 KEYEVENTF_KEYUP、消息类型、BuildKeyLParam 的 is_up、修饰键状态位）。
    // 收成一份后，扩展键标志、Alt 上下文这类细节不会再出现"按下正常、抬起卡键"。
    long SendKey(long vk_code, bool is_up);

    bool _shift_down = false;
    bool _ctrl_down = false;
    bool _alt_down = false;
};

} // namespace op::input

#endif // OP_INPUT_KEYBOARD_WIN_KEYBOARD_H_
