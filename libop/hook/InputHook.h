#ifndef OP_HOOK_INPUT_HOOK_H_
#define OP_HOOK_INPUT_HOOK_H_

#include "../base/AutomationModes.h"
#include "FakeActiveRule.h"

#include <atomic>

namespace op::hook {

struct MouseState {
    LONG lAxisX;
    LONG lAxisY;
    // 内部累计状态，不对应 DirectInput 的 DIMOUSESTATE 内存布局。
    BYTE abButtons[5];
    BYTE bPadding[3]; // 保持结构体 4 字节对齐。
};

class InputHook {
  public:
    // 远端目标窗口，只在被注入进程内使用。
    static HWND input_hwnd;
    static bool is_hooked;

    static int setup(HWND hwnd_);
    static int release();
    static int lockInput(int lock);
    static bool mouseLocked();
    static bool keyboardLocked();
    // 设置 dx 输入通道开关，attrs 是 DX_ATTR_* 位掩码。
    static int setInputAttr(int attrs);
    // 窗口假激活（2026-12-09，功能增强规划 阶段一 #5.2，对应 dx.public.fake.window.min）。
    // mode: 0=关，1=开启（伪装"始终激活且非最小化"）。
    // 开启后 opWndProc 会拦下两类会暴露真实状态的消息：
    //   - WM_SIZE(SIZE_MINIMIZED) / WM_WINDOWPOSCHANGED 的最小化标志 → 丢弃
    //   - WM_ACTIVATE/WM_ACTIVATEAPP/WM_NCACTIVATE 的失活通知 → 一律回报 WA_ACTIVE
    // 另外 hook IsIconic/IsZoomed，让轮询 IsIconic 的游戏拿不到"已最小化"。
    // 只改本进程内的行为，真实窗口状态不变（后台仍可被遮挡/隐藏）。
    static int setFakeActive(int mode);
    static bool fakeActive();
    static bool channelEnabled(int channel);    static void moveTo(LPARAM lp);
    static void button(LPARAM lp, int key, bool down);
    static void updateWheel(WPARAM, LPARAM, bool horizontal);
    static LONG consumeWheelDelta();
    static void updateKey(WPARAM vk, bool down);
    static bool isKeyDown(int vk);
    static void updateCursor(HCURSOR cursor, bool visible);
    static unsigned long long cursorShapeHash();
    static unsigned long long cursorShapeMeta();
    static MouseState m_mouseState;
    static BYTE m_vkState[256];
    static BYTE m_keyboardState[256];
    static LONG m_lastMouseX;
    static LONG m_lastMouseY;
    static LONG m_wheelDelta;
    static HCURSOR m_cursor;
    static bool m_cursorVisible;
    static unsigned long long m_cursorHash;
    static unsigned long long m_cursorMeta;
    static std::atomic<LONG> m_inputLock;
    // dx 输入通道开关位掩码，默认三通道全开，保持旧行为。
    static std::atomic<LONG> m_dxAttrs;
    // 假激活开关（0 关/1 开）。
    static std::atomic<LONG> m_fakeActive;
};

} // namespace op::hook

#endif // OP_HOOK_INPUT_HOOK_H_
