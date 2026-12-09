#include "VncKeyboard.h"

#include "../../net/vnc/RfbClient.h"

#define NOMINMAX
#include <windows.h>

namespace op::input {

VncKeyboard::VncKeyboard(std::shared_ptr<net::vnc::RfbClient> client) : _client(std::move(client)) {
    _hwnd = nullptr;
    _mode = 0;
}

VncKeyboard::~VncKeyboard() = default;

long VncKeyboard::Bind(HWND hwnd, long mode) {
    // 与 VncMouse::Bind 同理：远端键盘不看本地窗口句柄。
    _hwnd = hwnd;
    _mode = mode;
    _pressed.clear();
    return _client ? 1 : 0;
}

long VncKeyboard::UnBind() {
    // 补发所有未抬起的键：否则远端会一直认为某键按住（典型表现：远端连续输入）。
    if (_client && _client->connected()) {
        for (long vk : _pressed) {
            const uint32_t keysym = net::vnc::VkToKeysym(uint32_t(vk));
            if (keysym)
                _client->SendKey(keysym, false);
        }
    }
    _pressed.clear();
    _hwnd = nullptr;
    _mode = 0;
    return 1;
}

long VncKeyboard::GetKeyState(long vk_code) {
    // 只能反映"本会话发出去的按下状态"，读不到远端真实键盘状态
    // （RFB 没有按键状态查询消息）。上层若用它做"等用户按键"，在 VNC 下不可靠。
    return _pressed.count(vk_code) ? 1 : 0;
}

bool VncKeyboard::send_keysym(uint32_t keysym, bool down) {
    if (!_client || !_client->connected() || keysym == 0)
        return false;
    return _client->SendKey(keysym, down);
}

long VncKeyboard::KeyDown(long vk_code) {
    if (vk_code <= 0)
        return 0;
    const uint32_t keysym = net::vnc::VkToKeysym(uint32_t(vk_code));
    if (!send_keysym(keysym, true))
        return 0;
    _pressed.insert(vk_code);
    trace_key(vk_code, 0);
    return 1;
}

long VncKeyboard::KeyUp(long vk_code) {
    if (vk_code <= 0)
        return 0;
    const uint32_t keysym = net::vnc::VkToKeysym(uint32_t(vk_code));
    if (!send_keysym(keysym, false))
        return 0;
    _pressed.erase(vk_code);
    trace_key(vk_code, KEYEVENTF_KEYUP);
    return 1;
}

long VncKeyboard::KeyPress(long vk_code) {
    // 走 KeyDown/KeyUp 原语（已各自 trace），这里不再重复钩录制。
    if (!KeyDown(vk_code))
        return 0;
    return KeyUp(vk_code);
}

long VncKeyboard::WaitKey(long vk_code, unsigned long time_out) {
    // RFB 无按键状态回报，只能看本会话是否还按着它；
    // 表现为"按下未抬起"时立即返回 1，否则等满超时返回 0。
    const ULONGLONG deadline = ::GetTickCount64() + time_out;
    for (;;) {
        if (_pressed.count(vk_code))
            return 1;
        if (::GetTickCount64() >= deadline)
            return 0;
        ::Sleep(10);
    }
}

long VncKeyboard::InputChar(wchar_t ch) {
    if (ch == 0)
        return 0;
    // X11 keysym 约定：0x20~0x7E 与 ASCII 同值（含大写字母，
    // 服务端自己负责加 Shift）；非 ASCII 用 Unicode keysym
    // 0x01000000|码点（TigerVNC/RealVNC 支持，老服务端可能忽略）。
    const uint32_t cp = uint32_t(ch);
    const uint32_t keysym = cp >= 0x20 && cp <= 0x7E ? cp : (0x01000000u | cp);
    if (!send_keysym(keysym, true))
        return 0;
    if (!send_keysym(keysym, false))
        return 0;
    trace_char(ch);
    return 1;
}

} // namespace op::input
