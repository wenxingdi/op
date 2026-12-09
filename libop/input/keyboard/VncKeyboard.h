#pragma once

#include "../../base/Types.h"
#include "../keyboard/WinKeyboard.h"

#include <memory>
#include <set>

namespace op::net::vnc {
class RfbClient;
}

namespace op::input {

// VNC(RFB) 键盘后端：把 VK / 字符转成 X11 keysym 后发 KeyEvent。
class VncKeyboard : public WinKeyboard {
  public:
    explicit VncKeyboard(std::shared_ptr<net::vnc::RfbClient> client);
    ~VncKeyboard() override;

    long Bind(HWND hwnd, long mode) override;

    long UnBind() override;

    long GetKeyState(long vk_code) override;

    long KeyDown(long vk_code) override;

    long KeyUp(long vk_code) override;

    long WaitKey(long vk_code, unsigned long time_out) override;

    long KeyPress(long vk_code) override;

    long InputChar(wchar_t ch) override;

  private:
    bool send_keysym(uint32_t keysym, bool down);

    std::shared_ptr<net::vnc::RfbClient> _client;
    std::set<long> _pressed; // 已按下未抬起的 VK：UnBind 时要全部补 Up
};

} // namespace op::input
