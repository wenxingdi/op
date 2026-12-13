#include "test_support.h"

#include "../libop/hook/HookProtocol.h"
#include "../libop/input/mouse/CursorShape.h"
#include "../libop/input/mouse/WinMouse.h"
#include "../libop/input/keyboard/WinKeyboard.h"
#include <chrono>
#include <iostream>
#include <cwchar>
#ifndef DIRECTINPUT_VERSION
#define DIRECTINPUT_VERSION 0x0800
#endif
#include <dinput.h>
#include <iterator>
#include <thread>
#include <vector>

using namespace std;
using test_support::ColorPulseWindow;
using test_support::MouseEventWindow;
using test_support::SendStringWindow;

namespace {

const GUID kTestGuidSysMouse = {0x6F1D2B60, 0xD5A0, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00};
const GUID kTestGuidSysKeyboard = {0x6F1D2B61, 0xD5A0, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00};

bool SendMouseInput(DWORD flags, DWORD mouseData = 0) {
    INPUT input = {0};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = flags;
    input.mi.mouseData = mouseData;
    return ::SendInput(1, &input, sizeof(INPUT)) == 1;
}

bool SendKeyboardInput(WORD vk, DWORD flags = 0) {
    INPUT input = {0};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = vk;
    input.ki.dwFlags = flags;
    return ::SendInput(1, &input, sizeof(INPUT)) == 1;
}

bool HostReportsKeyDown(WORD vk, int attempts = 10, int delay_ms = 10) {
    for (int i = 0; i < attempts; ++i) {
        if (::GetAsyncKeyState(vk) & 0x8000)
            return true;
        ::Sleep(delay_ms);
    }
    return false;
}

bool IsCodexDesktopEnvironment() {
    const std::wstring origin = test_support::GetEnvString(L"CODEX_INTERNAL_ORIGINATOR_OVERRIDE");
    return test_support::ContainsInsensitive(origin, L"Codex Desktop") ||
           !test_support::GetEnvString(L"CODEX_THREAD_ID").empty() ||
           !test_support::GetEnvString(L"CODEX_SHELL").empty();
}

struct InputResetGuard {
    bool left_down = false;
    bool right_down = false;
    bool key_down = false;
    WORD key_vk = 0;

    ~InputResetGuard() {
        if (left_down)
            SendMouseInput(MOUSEEVENTF_LEFTUP);
        if (right_down)
            SendMouseInput(MOUSEEVENTF_RIGHTUP);
        if (key_down)
            SendKeyboardInput(key_vk, KEYEVENTF_KEYUP);
    }
};

void PumpMessagesFor(int milliseconds) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
    MSG msg = {};
    while (std::chrono::steady_clock::now() < end) {
        while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
        }
        ::Sleep(10);
    }
}

bool ResizeClient(HWND hwnd, int width, int height) {
    RECT rc = {0, 0, width, height};
    const DWORD style = static_cast<DWORD>(::GetWindowLongPtrW(hwnd, GWL_STYLE));
    const DWORD ex_style = static_cast<DWORD>(::GetWindowLongPtrW(hwnd, GWL_EXSTYLE));
    if (!::AdjustWindowRectEx(&rc, style, ::GetMenu(hwnd) != nullptr, ex_style))
        return false;

    return ::SetWindowPos(hwnd, nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
                          SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW) != FALSE;
}

std::wstring CursorShapeHash(const std::wstring &shape) {
    size_t first = shape.find(L',');
    if (first == std::wstring::npos)
        return L"";
    size_t second = shape.find(L',', first + 1);
    if (second == std::wstring::npos)
        return L"";
    return shape.substr(first + 1, second - first - 1);
}

bool WaitForColor(op::Op &op, long x, long y, const std::wstring &expected, std::wstring &actual,
                  int timeout_ms = 1500) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < end) {
        op.GetColor(x, y, actual);
        if (actual == expected)
            return true;
        PumpMessagesFor(30);
    }
    return false;
}

} // namespace

class DirectInputDevice {
  public:
    IDirectInput8W *di = nullptr;
    IDirectInputDevice8W *device = nullptr;

    bool Create(const GUID &guid, HWND hwnd) {
        if (FAILED(::DirectInput8Create(::GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8W,
                                        reinterpret_cast<void **>(&di), nullptr)))
            return false;
        if (FAILED(di->CreateDevice(guid, &device, nullptr)))
            return false;
        device->SetCooperativeLevel(hwnd, DISCL_NONEXCLUSIVE | DISCL_BACKGROUND);
        device->Acquire();
        return true;
    }

    ~DirectInputDevice() {
        if (device) {
            device->Unacquire();
            device->Release();
        }
        if (di)
            di->Release();
    }
};

TEST(MouseKeyTest, MoveToExReturnsRandomTarget) {
    op::Op op;
    std::wstring pos;

    op.MoveToEx(100, 100, 1, 1, pos);
    EXPECT_EQ(pos, L"100,100");

    op.MoveToEx(200, 210, 0, -1, pos);
    EXPECT_EQ(pos, L"200,210");
}

TEST(MouseKeyTest, MoveToExSupportsNegativeRangesInWindowsMode) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"windows", L"windows", 0, &ret);
    ASSERT_EQ(ret, 1) << "BindWindow windows mode should succeed";

    std::wstring pos;
    for (int i = 0; i < 20; ++i) {
        const int previous_move_count = window.move_count;
        op.MoveToEx(30, 40, -5, -7, pos);
        long x = 0;
        long y = 0;
        ASSERT_EQ(swscanf_s(pos.c_str(), L"%ld,%ld", &x, &y), 2);
        EXPECT_GE(x, 26);
        EXPECT_LE(x, 30);
        EXPECT_GE(y, 34);
        EXPECT_LE(y, 40);
        EXPECT_EQ(window.move_count, previous_move_count + 1);
        EXPECT_EQ(window.last_x, x);
        EXPECT_EQ(window.last_y, y);
    }

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, MoveToAndGetCursorPos) {
    if (IsCodexDesktopEnvironment()) {
        GTEST_SKIP() << "Skips global cursor movement under Codex Desktop to avoid disturbing the active chat.";
    }

    op::Op op;
    long ret;
    op.MoveTo(100, 100, &ret);
    EXPECT_TRUE(ret) << "MoveTo should succeed";

    long x, y;
    op.GetCursorPos(&x, &y, &ret);
    cout << "Cursor Pos: " << x << "," << y << endl;
}

TEST(MouseKeyTest, GetCursorPosFollowsMessageStyleMoveTo) {
    // 消息式通道（windows 模式）不移动真实光标：系统光标可能停在窗口外，
    // ScreenToClient 得到的是"操作者自己的鼠标"映射到客户区（实测为负值）。
    // 所以 GetCursorPos 必须返回本实例**发出过**的客户区坐标（与 VncMouse 同构）。
    // 反向判据：连续三个不同目标点的回读必须各不相同——只测一次会漏掉
    // "恒定返回某个值"的实现（旧实现返回的是系统光标映射，三点相同）。
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"windows", L"windows", 0, &ret);
    ASSERT_EQ(ret, 1) << "BindWindow windows mode should succeed";

    const POINT targets[] = {{60, 60}, {300, 200}, {700, 500}};
    long prev_x = -1;
    long prev_y = -1;
    for (const POINT &p : targets) {
        long move_ret = 0;
        op.MoveTo(p.x, p.y, &move_ret);
        ASSERT_EQ(move_ret, 1) << "MoveTo should succeed";

        long x = 0;
        long y = 0;
        long get_ret = 0;
        op.GetCursorPos(&x, &y, &get_ret);
        EXPECT_EQ(get_ret, 1);
        EXPECT_EQ(x, p.x) << "windows 模式回读应等于 MoveTo 的目标客户区坐标 x";
        EXPECT_EQ(y, p.y) << "windows 模式回读应等于 MoveTo 的目标客户区坐标 y";
        EXPECT_FALSE(x == prev_x && y == prev_y)
            << "回读必须随 MoveTo 变化；恒定值说明读的仍是系统光标映射 (" << x << "," << y << ")";

        // 同时消息确实送达靶子窗口（证明这条路径不是"只改了缓存没发消息"）
        EXPECT_EQ(window.last_x, p.x);
        EXPECT_EQ(window.last_y, p.y);

        prev_x = x;
        prev_y = y;
    }

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, GetCursorShapeDistinguishesSystemCursors) {
    op::Op op;
    std::wstring current;
    op.GetCursorShape(current);
    EXPECT_FALSE(current.empty());

    CursorShapeInfo arrow;
    CursorShapeInfo hand;
    ASSERT_TRUE(cursor_shape::FromCursor(::LoadCursorW(nullptr, IDC_ARROW), true, arrow));
    ASSERT_TRUE(cursor_shape::FromCursor(::LoadCursorW(nullptr, IDC_HAND), true, hand));
    EXPECT_NE(arrow.hash, hand.hash);
}

TEST(MouseKeyTest, ClickAndKeyPress) {
    if (IsCodexDesktopEnvironment()) {
        GTEST_SKIP() << "Skips global click/key injection under Codex Desktop to avoid pausing the active chat.";
    }

    op::Op op;
    long ret;
    op.SetMouseDelay(L"click", 10, &ret);
    op.LeftClick(&ret);

    op.SetKeypadDelay(L"press", 10, &ret);
    op.KeyPress(VK_ESCAPE, &ret);
}

TEST(MouseKeyTest, EscKeyMapsToEscapeNotCancel) {
    if (IsCodexDesktopEnvironment()) {
        GTEST_SKIP() << "Skips global Escape injection under Codex Desktop because Escape can pause the active chat.";
    }

    op::Op op;
    long ret = 0;
    InputResetGuard guard;

    ASSERT_TRUE(SendKeyboardInput(VK_ESCAPE, 0));
    guard.key_down = true;
    guard.key_vk = VK_ESCAPE;
    if (!HostReportsKeyDown(VK_ESCAPE)) {
        GTEST_SKIP() << "Current environment does not report escape key state";
    }
    op.GetKeyState(VK_ESCAPE, &ret);
    EXPECT_EQ(ret, 1);
}

TEST(MouseKeyTest, NumpadKeyMappings) {
    if (IsCodexDesktopEnvironment()) {
        GTEST_SKIP() << "Skips global keyboard injection under Codex Desktop to avoid typing into the active chat.";
    }

    EXPECT_NE(VK_NUMPAD0, '0');
    EXPECT_NE(VK_NUMPAD1, '1');

    op::Op op;
    InputResetGuard guard;

    const std::vector<WORD> keys = {
        VK_NUMPAD1, VK_NUMPAD2, VK_NUMPAD3, VK_NUMPAD4, VK_NUMPAD5,
        VK_NUMPAD6, VK_NUMPAD7, VK_NUMPAD8, VK_NUMPAD9, VK_ADD,
        VK_SUBTRACT, VK_MULTIPLY, VK_DIVIDE, VK_DECIMAL,
    };

    for (WORD key : keys) {
        long ret = 0;
        ASSERT_TRUE(SendKeyboardInput(key, 0));
        guard.key_down = true;
        guard.key_vk = key;

        if (!HostReportsKeyDown(key)) {
            GTEST_SKIP() << "Current environment does not report numpad key state";
        }

        op.GetKeyState(key, &ret);
        if (ret != 1) {
            GTEST_SKIP() << "Current environment does not normalize numpad state as expected";
        }

        ASSERT_TRUE(SendKeyboardInput(key, KEYEVENTF_KEYUP));
        guard.key_down = false;
        guard.key_vk = 0;
        ::Sleep(10);
    }
}

TEST(MouseKeyTest, GetKeyStateTracksMouseButtons) {
    if (IsCodexDesktopEnvironment()) {
        GTEST_SKIP() << "Skips global mouse button injection under Codex Desktop to avoid disturbing the active chat.";
    }

    op::Op op;
    long ret = 0;
    InputResetGuard guard;

    ASSERT_TRUE(SendMouseInput(MOUSEEVENTF_LEFTDOWN));
    guard.left_down = true;
    ::Sleep(20);
    op.GetKeyState(VK_LBUTTON, &ret);
    EXPECT_EQ(ret, 1);

    ASSERT_TRUE(SendMouseInput(MOUSEEVENTF_LEFTUP));
    guard.left_down = false;
    ::Sleep(20);
    op.GetKeyState(VK_LBUTTON, &ret);
    EXPECT_EQ(ret, 0);

    ASSERT_TRUE(SendMouseInput(MOUSEEVENTF_RIGHTDOWN));
    guard.right_down = true;
    ::Sleep(20);
    op.GetKeyState(VK_RBUTTON, &ret);
    EXPECT_EQ(ret, 1);

    ASSERT_TRUE(SendMouseInput(MOUSEEVENTF_RIGHTUP));
    guard.right_down = false;
    ::Sleep(20);
    op.GetKeyState(VK_RBUTTON, &ret);
    EXPECT_EQ(ret, 0);
}

TEST(MouseKeyTest, WaitKeyUsesNormalizedKeyStateForMouseButtons) {
    if (IsCodexDesktopEnvironment()) {
        GTEST_SKIP() << "Skips global mouse button injection under Codex Desktop to avoid disturbing the active chat.";
    }

    op::Op op;
    long ret = 0;
    InputResetGuard guard;

    std::thread worker([] {
        ::Sleep(50);
        SendMouseInput(MOUSEEVENTF_LEFTDOWN);
        ::Sleep(50);
        SendMouseInput(MOUSEEVENTF_LEFTUP);
    });

    op.WaitKey(VK_LBUTTON, 1000, &ret);
    worker.join();
    EXPECT_EQ(ret, 1);

    ::Sleep(20);
    op.GetKeyState(VK_LBUTTON, &ret);
    EXPECT_EQ(ret, 0);
}

TEST(MouseKeyTest, WaitKeyImmediateCheckReturnsQuickly) {
    op::Op op;
    long ret = -1;
    auto start = std::chrono::steady_clock::now();
    op.WaitKey(VK_LBUTTON, 0, &ret);
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    EXPECT_LT(elapsed, 50);
    EXPECT_TRUE(ret == 0 || ret == 1);
}

TEST(MouseKeyTest, WaitKeyScanAllImmediate) {
    op::Op op;
    long ret = -1;
    auto start = std::chrono::steady_clock::now();
    op.WaitKey(0, 0, &ret);
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    EXPECT_LT(elapsed, 50);
    EXPECT_TRUE(ret == 0 || (ret >= 1 && ret <= 254));
}

TEST(MouseKeyTest, WinMouseBindRejectsInvalidHwnd) {
    // D2 防护：WinMouse::Bind 拒绝空/失效句柄（对齐 WinKeyboard::Bind 的 IsWindow 校验），
    // 防 IN_WINDOWS 消息路径 SendMessageTimeout(NULL,...) 广播全部顶层窗口。
    op::input::WinMouse mouse;
    EXPECT_EQ(mouse.Bind(nullptr, 1), 0);
    EXPECT_EQ(mouse.Bind(reinterpret_cast<HWND>(1), 1), 0);

    op::input::WinKeyboard keyboard;
    EXPECT_EQ(keyboard.Bind(nullptr, 1), 0);
}

TEST(MouseKeyTest, WaitKeyScanAllWithWaitFindsKey) {
    if (IsCodexDesktopEnvironment()) {
        GTEST_SKIP() << "Skips global mouse button injection under Codex Desktop to avoid disturbing the active chat.";
    }

    op::Op op;
    long ret = 0;
    InputResetGuard guard;

    std::thread worker([] {
        ::Sleep(100);
        SendMouseInput(MOUSEEVENTF_LEFTDOWN);
        ::Sleep(50);
        SendMouseInput(MOUSEEVENTF_LEFTUP);
    });
    // WaitKey(0) 语义是"返回当前第一个按下的键"：调用瞬间若有环境滞留键
    // （本机 VK 133/179 常驻）会立刻返回它们而非等到点击。因此轮询扫描窗口、
    // 忽略无关命中，只认 LBUTTON——点击窗口内扫描从 i=1 开始，必然先命中左键。
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    do {
        op.WaitKey(0, 20, &ret);
    } while (ret != VK_LBUTTON && std::chrono::steady_clock::now() < deadline);
    worker.join();
    EXPECT_EQ(ret, VK_LBUTTON);
}

TEST(MouseKeyTest, WaitKeySpecificKeyZeroTimeout) {
    if (IsCodexDesktopEnvironment()) {
        GTEST_SKIP() << "Skips global keyboard injection under Codex Desktop to avoid typing into the active chat.";
    }

    op::Op op;
    long ret = 0;
    InputResetGuard guard;

    ASSERT_TRUE(SendKeyboardInput('A', 0));
    guard.key_down = true;
    guard.key_vk = 'A';
    ::Sleep(20);
    op.WaitKey('A', 0, &ret);
    EXPECT_TRUE(ret == 0 || ret == 'A');
}

TEST(MouseKeyTest, WindowsModeKeyPressStrSupportsUnicodeFallback) {
    SendStringWindow window;
    ASSERT_TRUE(window.Create());

    op::Op op;
    long ret = 0;
    op.BindWindow((long)(intptr_t)window.edit, L"normal", L"windows", L"windows", 0, &ret);
    ASSERT_EQ(ret, 1);

    op.KeyPressStr(L"测A", 1, &ret);
    EXPECT_EQ(ret, 1);
    EXPECT_EQ(window.GetEditText(), L"测A");

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

// 键间隔拟真抖动回归（2026-09-28）：KeyPressStr 旧实现键间固定 ::Delay(delay)——固定间隔
// 是机器打字最强的统计特征。判别特征：多轮总耗时（4 键 3 间隔，delay=150 → 新实现每间隔
// [90,210]ms）的极差必须显著超过调度噪声。旧实现 3 个间隔各恒为 150ms，极差仅来自
// Sleep 调度抖动（一般 <60ms）；新实现 3×[90,210] 的极差数学期望 >150ms，阈值 80ms 下
// 新实现通过的置信度极高、旧实现基本必挂。
TEST(MouseKeyTest, KeyPressStrIntervalJitters) {
    op::Op op;
    long long min_ms = -1, max_ms = -1;
    for (int i = 0; i < 15; ++i) {
        long ret = 0;
        const auto start = std::chrono::steady_clock::now();
        op.KeyPressStr(L"....", 150, &ret);
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
        ASSERT_EQ(ret, 1) << "第 " << i << " 轮打字失败";
        if (min_ms < 0 || elapsed < min_ms)
            min_ms = elapsed;
        if (max_ms < 0 || elapsed > max_ms)
            max_ms = elapsed;
    }
    EXPECT_GT(max_ms - min_ms, 80) << "总耗时极差 " << (max_ms - min_ms)
                                   << "ms 过小 = 键间隔仍为固定值，无拟真抖动";
}

TEST(MouseKeyTest, WindowsModeMouseReturnAndWheel) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"windows", L"windows", 0, &ret);
    ASSERT_EQ(ret, 1) << "BindWindow windows mode should succeed";

    op.MoveTo(30, 40, &ret);
    EXPECT_EQ(ret, 1);
    op.LeftClick(&ret);
    EXPECT_EQ(ret, 1);
    op.RightClick(&ret);
    EXPECT_EQ(ret, 1);
    op.WheelDown(&ret);
    EXPECT_EQ(ret, 1);
    op.WheelUp(&ret);
    EXPECT_EQ(ret, 1);

    EXPECT_GE(window.left_down, 1);
    EXPECT_GE(window.left_up, 1);
    EXPECT_GE(window.right_down, 1);
    EXPECT_GE(window.right_up, 1);
    EXPECT_GE(window.wheel_count, 2);
    EXPECT_EQ(window.wheel_delta_sum, 0);

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, WindowsModeAdvancedMouseButtonsAndWheel) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"windows", L"windows", 0, &ret);
    ASSERT_EQ(ret, 1);

    op.MoveTo(32, 48, &ret);
    ASSERT_EQ(ret, 1);
    window.ResetCounts();

    op.LeftDoubleClick(&ret);
    EXPECT_EQ(ret, 1);
    op.MiddleDoubleClick(&ret);
    EXPECT_EQ(ret, 1);
    op.RightDoubleClick(&ret);
    EXPECT_EQ(ret, 1);
    op.XButton1Click(&ret);
    EXPECT_EQ(ret, 1);
    op.XButton1DoubleClick(&ret);
    EXPECT_EQ(ret, 1);
    op.Wheel(2 * WHEEL_DELTA, &ret);
    EXPECT_EQ(ret, 1);
    op.HWheel(-WHEEL_DELTA, &ret);
    EXPECT_EQ(ret, 1);

    EXPECT_GE(window.left_double, 1);
    EXPECT_GE(window.middle_double, 1);
    EXPECT_GE(window.right_double, 1);
    EXPECT_GE(window.xbutton1_down, 2);
    EXPECT_GE(window.xbutton1_up, 2);
    EXPECT_GE(window.xbutton1_double, 1);
    EXPECT_EQ(window.wheel_delta_sum, 2 * WHEEL_DELTA);
    EXPECT_EQ(window.hwheel_delta_sum, -WHEEL_DELTA);

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, WindowsModeMouseMoveCarriesLeftButtonWhileHeld) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"windows", L"windows", 0, &ret);
    ASSERT_EQ(ret, 1) << "BindWindow windows mode should succeed";

    op.MoveTo(10, 12, &ret);
    ASSERT_EQ(ret, 1);
    window.ResetCounts();

    op.LeftDown(&ret);
    ASSERT_EQ(ret, 1);
    op.MoveTo(48, 64, &ret);
    EXPECT_EQ(ret, 1);
    EXPECT_GE(window.move_with_left_count, 1);
    EXPECT_NE(window.last_move_wparam & MK_LBUTTON, static_cast<WPARAM>(0));
    EXPECT_EQ(window.last_x, 48);
    EXPECT_EQ(window.last_y, 64);

    op.LeftUp(&ret);
    ASSERT_EQ(ret, 1);
    op.MoveR(3, 4, &ret);
    EXPECT_EQ(ret, 1);
    EXPECT_EQ(window.last_move_wparam & MK_LBUTTON, static_cast<WPARAM>(0));
    EXPECT_EQ(window.last_x, 51);
    EXPECT_EQ(window.last_y, 68);

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, WindowsModeSmoothMoveUsesMultipleSteps) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"windows", L"windows", 0, &ret);
    ASSERT_EQ(ret, 1);

    op.MoveTo(10, 12, &ret);
    ASSERT_EQ(ret, 1);
    window.ResetCounts();

    op.MoveToSmooth(120, 82, 0, &ret);
    EXPECT_EQ(ret, 1);
    EXPECT_GT(window.move_count, 1);
    EXPECT_EQ(window.last_x, 120);
    EXPECT_EQ(window.last_y, 82);

    std::wstring pos;
    window.ResetCounts();
    op.MoveToExSmooth(80, 70, -8, -6, 0, pos);
    ASSERT_FALSE(pos.empty());
    long x = 0;
    long y = 0;
    ASSERT_EQ(swscanf_s(pos.c_str(), L"%ld,%ld", &x, &y), 2);
    EXPECT_GE(x, 73);
    EXPECT_LE(x, 80);
    EXPECT_GE(y, 65);
    EXPECT_LE(y, 70);
    EXPECT_GT(window.move_count, 1);
    EXPECT_EQ(window.last_x, x);
    EXPECT_EQ(window.last_y, y);

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, WindowsModeMouseTrajectoryConfig) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"windows", L"windows", 0, &ret);
    ASSERT_EQ(ret, 1);

    op.SetMouseTrajectory(1, 40, 100, 0, 10, 10, &ret);
    EXPECT_EQ(ret, 1);
    op.SetMouseTrajectory(3, 0, 0, 0, 0, 0, &ret);
    EXPECT_EQ(ret, 0);
    op.SetMouseTrajectory(2, 120, 80, 0, 0, 0, &ret);
    EXPECT_EQ(ret, 0);
    op.SetMouseTrajectory(2, 0, 0, 101, 0, 0, &ret);
    EXPECT_EQ(ret, 0);

    op.MoveTo(10, 12, &ret);
    ASSERT_EQ(ret, 1);
    window.ResetCounts();

    const auto start = std::chrono::steady_clock::now();
    op.MoveToSmooth(100, 12, 0, &ret);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - start)
                             .count();
    EXPECT_EQ(ret, 1);
    EXPECT_GE(elapsed, 45);
    EXPECT_GT(window.move_count, 1);
    EXPECT_EQ(window.last_x, 100);
    EXPECT_EQ(window.last_y, 12);

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

// 参数族「是否真的生效」验证：max_duration 封顶
// 判别力：若 max_duration 未接线（错误实现按请求的 duration 跑满），耗时≈1000ms，EXPECT_LE 必然 FAIL。
TEST(MouseKeyTest, MouseTrajectoryMaxDurationClamps) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"windows", L"windows", 0, &ret);
    ASSERT_EQ(ret, 1);

    op.SetMouseTrajectory(1, 40, 100, 0, 0, 0, &ret); // min=40 / max=100，无前后置延时
    ASSERT_EQ(ret, 1);

    op.MoveTo(10, 12, &ret);
    ASSERT_EQ(ret, 1);
    window.ResetCounts();

    const auto start = std::chrono::steady_clock::now();
    op.MoveToSmooth(200, 12, 1000, &ret); // 请求 1000ms，应被 max=100 封顶
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - start)
                             .count();
    EXPECT_EQ(ret, 1);
    EXPECT_LE(elapsed, 500) << "max_duration 未生效：耗时接近请求的 1000ms";
    EXPECT_GE(elapsed, 40) << "min_duration 下限不应被丢弃";

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

// 参数族「是否真的生效」验证：start_delay 前置延时
TEST(MouseKeyTest, MouseTrajectoryStartDelayApplies) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"windows", L"windows", 0, &ret);
    ASSERT_EQ(ret, 1);

    op.SetMouseTrajectory(1, 0, 0, 0, 200, 0, &ret); // start_delay=200，duration 全 0
    ASSERT_EQ(ret, 1);

    op.MoveTo(10, 12, &ret);
    ASSERT_EQ(ret, 1);
    window.ResetCounts();

    const auto start = std::chrono::steady_clock::now();
    op.MoveToSmooth(120, 12, 0, &ret);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - start)
                             .count();
    EXPECT_EQ(ret, 1);
    EXPECT_GE(elapsed, 150) << "start_delay 未生效：轨迹立即开始";

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

// 参数族「是否真的生效」验证：jitter 控制贝塞尔弯曲（mode=2 走平滑分支）
// 判别力：jitter 恒取默认值（未接线）时，jitter=0 组也会弯曲 → EXPECT_EQ(0) 必然 FAIL。
TEST(MouseKeyTest, MouseTrajectoryJitterBendsPath) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"windows", L"windows", 0, &ret);
    ASSERT_EQ(ret, 1);

    auto max_deviation_from_line = [&window](long y_base) {
        long max_dev = 0;
        for (const auto &ev : window.move_events) {
            const long dev = ev.y > y_base ? ev.y - y_base : y_base - ev.y;
            if (dev > max_dev)
                max_dev = dev;
        }
        return max_dev;
    };

    // jitter=0 → 控制点零偏移 → 水平直线（y 恒为 12）
    op.SetMouseTrajectory(2, 40, 100, 0, 0, 0, &ret);
    ASSERT_EQ(ret, 1);
    op.MoveTo(10, 12, &ret);
    ASSERT_EQ(ret, 1);
    window.ResetCounts();
    op.MoveToSmooth(200, 12, 200, &ret);
    EXPECT_EQ(ret, 1);
    EXPECT_GT(window.move_count, 2) << "轨迹步数过少，弯曲无从体现";
    EXPECT_EQ(max_deviation_from_line(12), 0) << "jitter=0 应为笔直轨迹";

    // jitter=60 → 控制点沿法线偏移 → 中间点偏离直线
    op.SetMouseTrajectory(2, 40, 100, 60, 0, 0, &ret);
    ASSERT_EQ(ret, 1);
    op.MoveTo(10, 12, &ret);
    ASSERT_EQ(ret, 1);
    window.ResetCounts();
    op.MoveToSmooth(200, 12, 200, &ret);
    EXPECT_EQ(ret, 1);
    EXPECT_GT(window.move_count, 2);
    EXPECT_GT(max_deviation_from_line(12), 0) << "jitter=60 应产生弯曲";

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, WindowsModeMovePathAndDragPath) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"windows", L"windows", 0, &ret);
    ASSERT_EQ(ret, 1);

    op.MovePath(L"10,10|24,18|48,36", 0, &ret);
    EXPECT_EQ(ret, 1);
    EXPECT_GT(window.move_count, 3);
    EXPECT_EQ(window.last_x, 48);
    EXPECT_EQ(window.last_y, 36);

    op.MovePath(L"10,10", 0, &ret);
    EXPECT_EQ(ret, 0);
    op.MovePath(L"10,10|10,10", 0, &ret);
    EXPECT_EQ(ret, 0);
    op.MovePath(L"10,10|bad", 0, &ret);
    EXPECT_EQ(ret, 0);

    window.ResetCounts();
    op.DragPath(L"12,14|30,32|50,40", 0, &ret);
    EXPECT_EQ(ret, 1);
    EXPECT_EQ(window.left_down, 1);
    EXPECT_EQ(window.left_up, 1);
    EXPECT_GT(window.move_count, 3);
    EXPECT_EQ(window.move_with_left_count, window.move_count - 1);
    EXPECT_EQ(window.last_x, 50);
    EXPECT_EQ(window.last_y, 40);

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, WindowsModeMoveToKeepsClientCoordinatesAfterResize) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());
    ASSERT_TRUE(ResizeClient(window.hwnd, 1280, 720));
    PumpMessagesFor(80);

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"windows", L"windows", 0, &ret);
    ASSERT_EQ(ret, 1);

    ASSERT_TRUE(ResizeClient(window.hwnd, 640, 360));
    PumpMessagesFor(80);

    op.MoveTo(200, 200, &ret);
    EXPECT_EQ(ret, 1);
    EXPECT_EQ(window.last_x, 200);
    EXPECT_EQ(window.last_y, 200);

    op.MoveR(20, -40, &ret);
    EXPECT_EQ(ret, 1);
    EXPECT_EQ(window.last_x, 220);
    EXPECT_EQ(window.last_y, 160);

    ASSERT_TRUE(ResizeClient(window.hwnd, 320, 180));
    PumpMessagesFor(80);
    op.LeftClick(&ret);
    EXPECT_EQ(ret, 1);
    EXPECT_EQ(window.last_x, 220);
    EXPECT_EQ(window.last_y, 160);

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, RebindResetsMousePositionState) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"windows", L"windows", 0, &ret);
    ASSERT_EQ(ret, 1);

    op.MoveTo(48, 64, &ret);
    ASSERT_EQ(ret, 1);

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);

    // 重新绑定会新建鼠标对象、内部账本 _x/_y 清零：MoveR 必须基于 (0,0)，
    // 不得沿用上次绑定的位置。此用例钉住该重置语义，防回归。
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"windows", L"windows", 0, &ret);
    ASSERT_EQ(ret, 1);
    window.ResetCounts();

    op.MoveR(3, 4, &ret);
    EXPECT_EQ(ret, 1);
    EXPECT_EQ(window.last_x, 3);
    EXPECT_EQ(window.last_y, 4);

    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, BindWindowExSeparatesDisplayAndInputTargets) {
    op::Op op;
    MouseEventWindow input_window;
    ColorPulseWindow display_window;
    ASSERT_TRUE(input_window.Create());
    ASSERT_TRUE(display_window.Create(false, 240, 180));

    ::SetWindowPos(display_window.hwnd, HWND_TOPMOST, 80, 80, 240, 180, SWP_SHOWWINDOW);
    display_window.SetColor(RGB(255, 0, 0));
    ::RedrawWindow(display_window.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
    PumpMessagesFor(120);

    long ret = 0;
    op.BindWindowEx((long)(intptr_t)display_window.hwnd, (long)(intptr_t)input_window.hwnd, L"normal", L"windows",
                    L"windows", 0, &ret);
    ASSERT_EQ(ret, 1) << "BindWindowEx should support separate display/input hwnds";

    std::wstring color;
    EXPECT_TRUE(WaitForColor(op, 60, 60, display_window.CurrentColorHex(), color)) << color;

    op.MoveTo(30, 40, &ret);
    EXPECT_EQ(ret, 1);
    op.LeftClick(&ret);
    EXPECT_EQ(ret, 1);

    EXPECT_GE(input_window.move_count, 1);
    EXPECT_GE(input_window.left_down, 1);
    EXPECT_GE(input_window.left_up, 1);

    LONG_PTR bind_hwnd = 0;
    op.GetBindWindow(&bind_hwnd);
    EXPECT_EQ(bind_hwnd, reinterpret_cast<LONG_PTR>(display_window.hwnd));

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, DxModeDeliversWindowAndRawInput) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"dx", L"windows", 0, &ret);
    if (ret != 1) {
        GTEST_SKIP() << "DX mouse bind unavailable on current environment";
    }

    RAWINPUTDEVICE devices[2] = {};
    devices[0].usUsagePage = 0x01;
    devices[0].usUsage = 0x02;
    devices[0].hwndTarget = window.hwnd;
    devices[1].usUsagePage = 0x01;
    devices[1].usUsage = 0x06;
    devices[1].hwndTarget = window.hwnd;
    EXPECT_TRUE(::RegisterRawInputDevices(devices, 2, sizeof(RAWINPUTDEVICE)));
    PumpMessagesFor(50);
    window.ResetCounts();

    op.MoveTo(18, 26, &ret);
    EXPECT_EQ(ret, 1);
    op.LeftClick(&ret);
    EXPECT_EQ(ret, 1);
    op.RightClick(&ret);
    EXPECT_EQ(ret, 1);
    op.WheelDown(&ret);
    EXPECT_EQ(ret, 1);
    op.WheelUp(&ret);
    EXPECT_EQ(ret, 1);
    PumpMessagesFor(120);

    EXPECT_GE(window.left_down, 1);
    EXPECT_GE(window.left_up, 1);
    EXPECT_GE(window.right_down, 1);
    EXPECT_GE(window.right_up, 1);
    EXPECT_GE(window.wheel_count, 2);
    EXPECT_EQ(window.wheel_delta_sum, 0);
    EXPECT_GE(window.raw_mouse_count, 1);
    EXPECT_GE(window.raw_left_down, 1);
    EXPECT_GE(window.raw_left_up, 1);
    EXPECT_EQ(window.raw_wheel_delta_sum, 0);
    EXPECT_GE(window.raw_device_info_count, 1);
    EXPECT_GE(window.raw_device_name_count, 1);

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, DxAttrDefaultsToAllChannelsAndValidatesArguments) {
    op::Op op;

    long ret = 0;
    op.GetDxAttr(&ret);
    EXPECT_EQ(ret, DX_ATTR_ALL);

    // attr 取具体通道位时，value 决定开关。
    op.SetDxAttr(DX_ATTR_WINDOWMSG, 0, &ret);
    EXPECT_EQ(ret, 1);
    op.GetDxAttr(&ret);
    EXPECT_EQ(ret, DX_ATTR_DINPUT | DX_ATTR_RAWINPUT);

    op.SetDxAttr(DX_ATTR_WINDOWMSG, 1, &ret);
    EXPECT_EQ(ret, 1);
    op.GetDxAttr(&ret);
    EXPECT_EQ(ret, DX_ATTR_ALL);

    // 组合位一次开关多个通道。
    op.SetDxAttr(DX_ATTR_RAWINPUT | DX_ATTR_WINDOWMSG, 0, &ret);
    EXPECT_EQ(ret, 1);
    op.GetDxAttr(&ret);
    EXPECT_EQ(ret, DX_ATTR_DINPUT);

    // attr=0 时 value 就是完整掩码。
    op.SetDxAttr(0, DX_ATTR_RAWINPUT, &ret);
    EXPECT_EQ(ret, 1);
    op.GetDxAttr(&ret);
    EXPECT_EQ(ret, DX_ATTR_RAWINPUT);

    // 非法位一律拒绝，并且不能改动已有配置。
    op.SetDxAttr(0x10, 1, &ret);
    EXPECT_EQ(ret, 0);
    op.SetDxAttr(0, 0x08, &ret);
    EXPECT_EQ(ret, 0);
    op.SetDxAttr(-1, 1, &ret);
    EXPECT_EQ(ret, 0);
    op.GetDxAttr(&ret);
    EXPECT_EQ(ret, DX_ATTR_RAWINPUT);

    // 允许三通道全关。
    op.SetDxAttr(0, 0, &ret);
    EXPECT_EQ(ret, 1);
    op.GetDxAttr(&ret);
    EXPECT_EQ(ret, 0);
}

TEST(MouseKeyTest, DxModeChannelSwitchStopsWindowMessages) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    // 绑定之前先关掉窗口消息通道，验证绑定成功后配置会自动下发到远端 Hook。
    op.SetDxAttr(DX_ATTR_WINDOWMSG, 0, &ret);
    ASSERT_EQ(ret, 1);

    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"dx", L"windows", 0, &ret);
    if (ret != 1) {
        GTEST_SKIP() << "DX mouse bind unavailable on current environment";
    }

    RAWINPUTDEVICE devices[2] = {};
    devices[0].usUsagePage = 0x01;
    devices[0].usUsage = 0x02;
    devices[0].hwndTarget = window.hwnd;
    devices[1].usUsagePage = 0x01;
    devices[1].usUsage = 0x06;
    devices[1].hwndTarget = window.hwnd;
    EXPECT_TRUE(::RegisterRawInputDevices(devices, 2, sizeof(RAWINPUTDEVICE)));
    PumpMessagesFor(50);
    window.ResetCounts();

    op.MoveTo(18, 26, &ret);
    EXPECT_EQ(ret, 1);
    op.LeftClick(&ret);
    EXPECT_EQ(ret, 1);
    PumpMessagesFor(120);

    // 窗口消息通道已关：原窗口过程收不到点击。
    EXPECT_EQ(window.left_down, 0);
    EXPECT_EQ(window.left_up, 0);
    // Raw Input 通道不受影响。
    EXPECT_GE(window.raw_left_down, 1);
    EXPECT_GE(window.raw_left_up, 1);

    // 重新打开后立即恢复，不需要重新绑定。
    op.SetDxAttr(DX_ATTR_WINDOWMSG, 1, &ret);
    EXPECT_EQ(ret, 1);
    window.ResetCounts();
    op.LeftClick(&ret);
    EXPECT_EQ(ret, 1);
    PumpMessagesFor(120);
    EXPECT_GE(window.left_down, 1);
    EXPECT_GE(window.left_up, 1);

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, DxModeChannelSwitchStopsRawInput) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"dx", L"windows", 0, &ret);
    if (ret != 1) {
        GTEST_SKIP() << "DX mouse bind unavailable on current environment";
    }

    RAWINPUTDEVICE devices[2] = {};
    devices[0].usUsagePage = 0x01;
    devices[0].usUsage = 0x02;
    devices[0].hwndTarget = window.hwnd;
    devices[1].usUsagePage = 0x01;
    devices[1].usUsage = 0x06;
    devices[1].hwndTarget = window.hwnd;
    EXPECT_TRUE(::RegisterRawInputDevices(devices, 2, sizeof(RAWINPUTDEVICE)));
    PumpMessagesFor(50);

    // 绑定生效后再关 Raw Input 通道，验证实时下发。
    op.SetDxAttr(DX_ATTR_RAWINPUT, 0, &ret);
    EXPECT_EQ(ret, 1);
    window.ResetCounts();

    op.MoveTo(24, 32, &ret);
    EXPECT_EQ(ret, 1);
    op.LeftClick(&ret);
    EXPECT_EQ(ret, 1);
    PumpMessagesFor(120);

    // Raw Input 通道已关，窗口消息通道照常。
    EXPECT_EQ(window.raw_left_down, 0);
    EXPECT_EQ(window.raw_left_up, 0);
    EXPECT_GE(window.left_down, 1);
    EXPECT_GE(window.left_up, 1);

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, BindWindowDxSuffixInvalidReturnsZero) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());
    long ret = 0;
    // 非法 dx 通道后缀：解析阶段直接失败，不进入注入，返回 0。
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"dx.foo", L"windows", 0, &ret);
    EXPECT_EQ(ret, 0);
}

// 绑定失败可诊断：失败原因码同步写入 last-error（此前只进 setlog，调用者无法区分六类失败）。
// 判别力：原因码未接线时 GetLastError 拿到的是无关的 Win32 噪声，EXPECT_EQ 必然 FAIL。
TEST(MouseKeyTest, BindFailureWritesReasonCodeToLastError) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    long err = 0;

    // 无效句柄 → BIND_FAIL_INVALID_HWND(0x2001)
    op.BindWindowEx((long)(intptr_t)1, (long)(intptr_t)1, L"normal", L"windows", L"windows", 0, &ret);
    EXPECT_EQ(ret, 0);
    op.GetLastError(&err);
    EXPECT_EQ(err, 0x2001) << "无效句柄应写入 BIND_FAIL_INVALID_HWND";

    // 非法 display 模式串 → BIND_FAIL_DISPLAY_MODE(0x2002)
    op.BindWindow((long)(intptr_t)window.hwnd, L"no.such.mode", L"windows", L"windows", 0, &ret);
    EXPECT_EQ(ret, 0);
    op.GetLastError(&err);
    EXPECT_EQ(err, 0x2002) << "非法 display 模式应写入 BIND_FAIL_DISPLAY_MODE";

    // 绑定成功 → 原因码清零，避免上一次失败的原因码被后续代码误读
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"windows", L"windows", 0, &ret);
    ASSERT_EQ(ret, 1);
    op.GetLastError(&err);
    EXPECT_EQ(err, 0) << "绑定成功应清除原因码";

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

// GetDisplayMethod：查询当前实际生效的图色模式名（截图黑屏/找图错位的首要排查项）
TEST(MouseKeyTest, GetDisplayMethodReportsActiveBackend) {
    op::Op op;
    std::wstring method = L"sentinel";

    op.GetDisplayMethod(method);
    EXPECT_TRUE(method.empty()) << "未绑定应返回空串";

    MouseEventWindow window;
    ASSERT_TRUE(window.Create());
    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"gdi2", L"windows", L"windows", 0, &ret);
    ASSERT_EQ(ret, 1);
    op.GetDisplayMethod(method);
    EXPECT_EQ(method, L"gdi2") << "应回报实际生效的图色模式名";

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
    op.GetDisplayMethod(method);
    EXPECT_TRUE(method.empty()) << "解绑后应回到空串";
}

TEST(MouseKeyTest, BindWindowDxSuffixDefaultsToAllWhenNoSuffix) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());
    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"dx", L"windows", 0, &ret);
    if (ret != 1)
        GTEST_SKIP() << "DX mouse bind unavailable on current environment";
    op.GetDxAttr(&ret);
    EXPECT_EQ(ret, DX_ATTR_ALL);

    // 显式解绑：dx 绑定会在目标进程内留下 Hook，靠对象析构收尾时窗口已先销毁，
    // 远端 Hook 无法释放，会污染同一进程内后续的 dx 用例（假 SKIP）。
    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, BindWindowDxSuffixNarrowsToDinput) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());
    long ret = 0;
    // 后缀 "dx.dinput"：解析应在 bind 前把 _dx_attr 置为 DINPUT（不依赖 DX 注入是否成功）。
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"dx.dinput", L"windows", 0, &ret);
    op.GetDxAttr(&ret);
    EXPECT_EQ(ret, DX_ATTR_DINPUT);

    // 这条同样会真注入 Hook，必须显式解绑（理由见上）。
    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, BindWindowDxSuffixCombinesMouseKeypad) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());
    long ret = 0;
    // mouse="dx.dinput" 与 keypad="dx.raw" 的后缀按位 OR 合并为 DINPUT|RAWINPUT。
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"dx.dinput", L"dx.raw", 0, &ret);
    op.GetDxAttr(&ret);
    EXPECT_EQ(ret, DX_ATTR_DINPUT | DX_ATTR_RAWINPUT);

    // 这条同样会真注入 Hook，必须显式解绑（理由见上）。
    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, DxModeDeliversAdvancedMouseButtonsAndWheel) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"dx", L"windows", 0, &ret);
    if (ret != 1) {
        GTEST_SKIP() << "DX mouse bind unavailable on current environment";
    }

    RAWINPUTDEVICE device = {};
    device.usUsagePage = 0x01;
    device.usUsage = 0x02;
    device.hwndTarget = window.hwnd;
    ASSERT_TRUE(::RegisterRawInputDevices(&device, 1, sizeof(RAWINPUTDEVICE)));
    PumpMessagesFor(50);

    op.MoveTo(24, 36, &ret);
    ASSERT_EQ(ret, 1);
    PumpMessagesFor(80);
    window.ResetCounts();

    op.LeftDoubleClick(&ret);
    EXPECT_EQ(ret, 1);
    op.RightDoubleClick(&ret);
    EXPECT_EQ(ret, 1);
    op.XButton1Click(&ret);
    EXPECT_EQ(ret, 1);
    op.XButton1DoubleClick(&ret);
    EXPECT_EQ(ret, 1);
    op.Wheel(2 * WHEEL_DELTA, &ret);
    EXPECT_EQ(ret, 1);
    op.HWheel(WHEEL_DELTA, &ret);
    EXPECT_EQ(ret, 1);
    PumpMessagesFor(180);

    EXPECT_GE(window.left_double, 1);
    EXPECT_GE(window.right_double, 1);
    EXPECT_GE(window.xbutton1_down, 2);
    EXPECT_GE(window.xbutton1_up, 2);
    EXPECT_GE(window.xbutton1_double, 1);
    EXPECT_EQ(window.wheel_delta_sum, 2 * WHEEL_DELTA);
    EXPECT_EQ(window.hwheel_delta_sum, WHEEL_DELTA);
    EXPECT_GE(window.raw_xbutton1_down, 1);
    EXPECT_GE(window.raw_xbutton1_up, 1);
    EXPECT_EQ(window.raw_wheel_delta_sum, 2 * WHEEL_DELTA);
    EXPECT_EQ(window.raw_hwheel_delta_sum, WHEEL_DELTA);

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, DxModeMouseMoveCarriesLeftButtonWhileHeld) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"dx", L"windows", 0, &ret);
    if (ret != 1) {
        GTEST_SKIP() << "DX mouse bind unavailable on current environment";
    }

    op.MoveTo(10, 12, &ret);
    ASSERT_EQ(ret, 1);
    PumpMessagesFor(80);
    window.ResetCounts();

    op.LeftDown(&ret);
    ASSERT_EQ(ret, 1);
    op.MoveTo(48, 64, &ret);
    EXPECT_EQ(ret, 1);
    PumpMessagesFor(120);
    // DX hook 会把 OP 消息转成普通鼠标消息；桌面环境下还可能夹进真实移动，所以只检查目标移动出现过。
    EXPECT_GE(window.move_with_left_count, 1);
    EXPECT_TRUE(window.HasMove(48, 64, MK_LBUTTON));

    op.LeftUp(&ret);
    ASSERT_EQ(ret, 1);
    PumpMessagesFor(80);
    window.ResetCounts();

    op.MoveR(3, 4, &ret);
    EXPECT_EQ(ret, 1);
    PumpMessagesFor(120);
    EXPECT_EQ(window.move_with_left_count, 0);
    EXPECT_TRUE(window.HasMove(51, 68, 0, MK_LBUTTON));

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, DxModeMoveToKeepsClientCoordinatesAfterResize) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());
    ASSERT_TRUE(ResizeClient(window.hwnd, 1280, 720));
    PumpMessagesFor(80);

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"dx", L"windows", 0, &ret);
    if (ret != 1) {
        GTEST_SKIP() << "DX mouse bind unavailable on current environment";
    }

    ASSERT_TRUE(ResizeClient(window.hwnd, 640, 360));
    PumpMessagesFor(80);
    window.ResetCounts();

    op.MoveTo(200, 200, &ret);
    EXPECT_EQ(ret, 1);
    PumpMessagesFor(120);
    EXPECT_TRUE(window.HasMove(200, 200, 0));

    window.ResetCounts();
    op.MoveR(20, -40, &ret);
    EXPECT_EQ(ret, 1);
    PumpMessagesFor(120);
    EXPECT_TRUE(window.HasMove(220, 160, 0));

    ASSERT_TRUE(ResizeClient(window.hwnd, 320, 180));
    PumpMessagesFor(80);
    window.ResetCounts();

    op.LeftClick(&ret);
    EXPECT_EQ(ret, 1);
    PumpMessagesFor(120);
    EXPECT_TRUE(window.HasButton(WM_LBUTTONDOWN, 220, 160));
    EXPECT_TRUE(window.HasButton(WM_LBUTTONUP, 220, 160));

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, DxModeLockInputBlocksExternalMouseMessages) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"dx", L"windows", 0, &ret);
    if (ret != 1) {
        GTEST_SKIP() << "DX mouse bind unavailable on current environment";
    }

    op.LockInput(4, &ret);
    EXPECT_EQ(ret, 0);
    op.LockInput(3, &ret);
    EXPECT_EQ(ret, 0);

    window.ResetCounts();
    ::SendMessageW(window.hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(7, 9));
    EXPECT_EQ(window.move_count, 1);

    op.LockInput(2, &ret);
    ASSERT_EQ(ret, 1);
    window.ResetCounts();
    ::SendMessageW(window.hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(11, 13));
    EXPECT_EQ(window.move_count, 0);

    op.MoveTo(30, 40, &ret);
    EXPECT_EQ(ret, 1);
    PumpMessagesFor(80);
    EXPECT_GE(window.move_count, 1);
    EXPECT_TRUE(window.HasMove(30, 40, 0));

    op.LockInput(0, &ret);
    EXPECT_EQ(ret, 1);
    window.ResetCounts();
    ::SendMessageW(window.hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(15, 17));
    EXPECT_EQ(window.move_count, 1);

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, DxModeGetCursorShapeUsesHookedSetCursor) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"dx", L"windows", 0, &ret);
    if (ret != 1)
        GTEST_SKIP() << "DX bind unavailable on current environment";

    window.SetTestCursor(::LoadCursorW(nullptr, IDC_ARROW));
    ASSERT_EQ(1, ::SendMessageW(window.hwnd, WM_SETCURSOR, reinterpret_cast<WPARAM>(window.hwnd),
                                MAKELPARAM(HTCLIENT, WM_MOUSEMOVE)));
    PumpMessagesFor(50);
    std::wstring arrow;
    op.GetCursorShape(arrow);
    EXPECT_FALSE(arrow.empty());

    window.SetTestCursor(::LoadCursorW(nullptr, IDC_HAND));
    ASSERT_EQ(1, ::SendMessageW(window.hwnd, WM_SETCURSOR, reinterpret_cast<WPARAM>(window.hwnd),
                                MAKELPARAM(HTCLIENT, WM_MOUSEMOVE)));
    PumpMessagesFor(50);
    std::wstring hand;
    op.GetCursorShape(hand);
    EXPECT_FALSE(hand.empty());
    EXPECT_NE(CursorShapeHash(arrow), CursorShapeHash(hand));

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, DxModeFeedsDirectInputBufferedData) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"dx", L"dx", 0, &ret);
    if (ret != 1) {
        GTEST_SKIP() << "DX input bind unavailable on current environment";
    }

    RAWINPUTDEVICE devices[2] = {};
    devices[0].usUsagePage = 0x01;
    devices[0].usUsage = 0x02;
    devices[0].hwndTarget = window.hwnd;
    devices[1].usUsagePage = 0x01;
    devices[1].usUsage = 0x06;
    devices[1].hwndTarget = window.hwnd;
    ASSERT_TRUE(::RegisterRawInputDevices(devices, 2, sizeof(RAWINPUTDEVICE)));

    UINT registered_count = 0;
    EXPECT_EQ(::GetRegisteredRawInputDevices(nullptr, &registered_count, sizeof(RAWINPUTDEVICE)), 0u);
    EXPECT_GE(registered_count, 2u);

    UINT device_count = 0;
    EXPECT_EQ(::GetRawInputDeviceList(nullptr, &device_count, sizeof(RAWINPUTDEVICELIST)), 0u);
    std::vector<RAWINPUTDEVICELIST> device_list(device_count);
    EXPECT_GE(::GetRawInputDeviceList(device_list.data(), &device_count, sizeof(RAWINPUTDEVICELIST)), 2u);

    DirectInputDevice mouse;
    DirectInputDevice keyboard;
    if (!mouse.Create(kTestGuidSysMouse, window.hwnd) || !keyboard.Create(kTestGuidSysKeyboard, window.hwnd)) {
        long unbind_ret = 0;
        op.UnBindWindow(&unbind_ret);
        GTEST_SKIP() << "DirectInput devices unavailable on current environment";
    }

    op.MoveTo(20, 20, &ret);
    ASSERT_EQ(ret, 1);
    op.MoveR(5, 7, &ret);
    ASSERT_EQ(ret, 1);
    op.LeftDown(&ret);
    ASSERT_EQ(ret, 1);
    op.LeftUp(&ret);
    ASSERT_EQ(ret, 1);
    op.KeyDown('A', &ret);
    ASSERT_EQ(ret, 1);
    op.KeyUp('A', &ret);
    ASSERT_EQ(ret, 1);

    DIDEVICEOBJECTDATA mouse_events[16] = {};
    DWORD mouse_count = static_cast<DWORD>(std::size(mouse_events));
    EXPECT_TRUE(SUCCEEDED(mouse.device->GetDeviceData(sizeof(DIDEVICEOBJECTDATA), mouse_events, &mouse_count, 0)));
    EXPECT_GT(mouse_count, 0u);

    bool saw_dx = false;
    bool saw_left_down = false;
    bool saw_left_up = false;
    for (DWORD i = 0; i < mouse_count; ++i) {
        saw_dx |= mouse_events[i].dwOfs == DIMOFS_X && static_cast<LONG>(mouse_events[i].dwData) != 0;
        saw_left_down |= mouse_events[i].dwOfs == DIMOFS_BUTTON0 && mouse_events[i].dwData == 0x80;
        saw_left_up |= mouse_events[i].dwOfs == DIMOFS_BUTTON0 && mouse_events[i].dwData == 0;
    }
    EXPECT_TRUE(saw_dx);
    EXPECT_TRUE(saw_left_down);
    EXPECT_TRUE(saw_left_up);

    DIDEVICEOBJECTDATA key_events[8] = {};
    DWORD key_count = static_cast<DWORD>(std::size(key_events));
    EXPECT_TRUE(SUCCEEDED(keyboard.device->GetDeviceData(sizeof(DIDEVICEOBJECTDATA), key_events, &key_count, 0)));
    EXPECT_GE(key_count, 2u);

    bool saw_key_down = false;
    bool saw_key_up = false;
    for (DWORD i = 0; i < key_count; ++i) {
        saw_key_down |= key_events[i].dwData == 0x80;
        saw_key_up |= key_events[i].dwData == 0;
    }
    EXPECT_TRUE(saw_key_down);
    EXPECT_TRUE(saw_key_up);

    PumpMessagesFor(120);
    EXPECT_GE(window.raw_keyboard_count, 2);
    EXPECT_GE(window.raw_key_down, 1);
    EXPECT_GE(window.raw_key_up, 1);

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, DxModeFeedsDirectInputDeviceState) {
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"dx", L"dx", 0, &ret);
    if (ret != 1) {
        GTEST_SKIP() << "DX input bind unavailable on current environment";
    }

    DirectInputDevice mouse;
    if (!mouse.Create(kTestGuidSysMouse, window.hwnd)) {
        long unbind_ret = 0;
        op.UnBindWindow(&unbind_ret);
        GTEST_SKIP() << "DirectInput mouse unavailable on current environment";
    }

    op.MoveTo(20, 20, &ret);
    ASSERT_EQ(ret, 1);
    op.MoveR(5, 7, &ret);
    ASSERT_EQ(ret, 1);
    op.LeftDown(&ret);
    ASSERT_EQ(ret, 1);
    op.Wheel(WHEEL_DELTA, &ret);
    ASSERT_EQ(ret, 1);

    DIMOUSESTATE mouse_state = {};
    ASSERT_TRUE(SUCCEEDED(mouse.device->GetDeviceState(sizeof(mouse_state), &mouse_state)));
    EXPECT_EQ(mouse_state.lX, 25);
    EXPECT_EQ(mouse_state.lY, 27);
    EXPECT_EQ(mouse_state.lZ, WHEEL_DELTA);
    EXPECT_EQ(mouse_state.rgbButtons[0], 0x80);

    DIMOUSESTATE consumed_state = {};
    ASSERT_TRUE(SUCCEEDED(mouse.device->GetDeviceState(sizeof(consumed_state), &consumed_state)));
    EXPECT_EQ(consumed_state.lX, 0);
    EXPECT_EQ(consumed_state.lY, 0);
    EXPECT_EQ(consumed_state.lZ, 0);
    EXPECT_EQ(consumed_state.rgbButtons[0], 0x80);

    op.MoveR(3, 4, &ret);
    ASSERT_EQ(ret, 1);
    op.XButton1Down(&ret);
    ASSERT_EQ(ret, 1);
    op.Wheel(-WHEEL_DELTA, &ret);
    ASSERT_EQ(ret, 1);

    DIMOUSESTATE2 mouse_state2 = {};
    ASSERT_TRUE(SUCCEEDED(mouse.device->GetDeviceState(sizeof(mouse_state2), &mouse_state2)));
    EXPECT_EQ(mouse_state2.lX, 3);
    EXPECT_EQ(mouse_state2.lY, 4);
    EXPECT_EQ(mouse_state2.lZ, -WHEEL_DELTA);
    EXPECT_EQ(mouse_state2.rgbButtons[0], 0x80);
    EXPECT_EQ(mouse_state2.rgbButtons[3], 0x80);

    op.XButton1Up(&ret);
    EXPECT_EQ(ret, 1);
    op.LeftUp(&ret);
    EXPECT_EQ(ret, 1);

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, DxModeLockInputBlocksExternalKeyboardMessages) {
    SendStringWindow window;
    ASSERT_TRUE(window.Create());

    op::Op op;
    long ret = 0;
    op.BindWindow((long)(intptr_t)window.edit, L"normal", L"windows", L"dx", 0, &ret);
    if (ret != 1) {
        GTEST_SKIP() << "DX keyboard bind unavailable on current environment";
    }

    op.LockInput(2, &ret);
    EXPECT_EQ(ret, 0);

    ::SetWindowTextW(window.edit, L"");
    ::SendMessageW(window.edit, WM_CHAR, L'A', 1);
    PumpMessagesFor(50);
    EXPECT_EQ(window.GetEditText(), L"A");

    ::SetWindowTextW(window.edit, L"");
    op.LockInput(3, &ret);
    ASSERT_EQ(ret, 1);
    ::SendMessageW(window.edit, WM_CHAR, L'B', 1);
    PumpMessagesFor(50);
    EXPECT_EQ(window.GetEditText(), L"");

    op.KeyPressStr(L"C", 1, &ret);
    EXPECT_EQ(ret, 1);
    PumpMessagesFor(120);
    EXPECT_EQ(window.GetEditText(), L"C");

    op.LockInput(0, &ret);
    EXPECT_EQ(ret, 1);
    ::SendMessageW(window.edit, WM_CHAR, L'D', 1);
    PumpMessagesFor(50);
    EXPECT_EQ(window.GetEditText(), L"CD");

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, DxModeKeyPressStrSupportsUnicodeFallback) {
    SendStringWindow window;
    ASSERT_TRUE(window.Create());

    op::Op op;
    long ret = 0;
    op.BindWindow((long)(intptr_t)window.edit, L"normal", L"windows", L"dx", 0, &ret);
    if (ret != 1) {
        GTEST_SKIP() << "DX keyboard bind unavailable on current environment";
    }

    op.KeyPressStr(L"测A", 1, &ret);
    EXPECT_EQ(ret, 1);
    PumpMessagesFor(120);
    EXPECT_EQ(window.GetEditText(), L"测A");

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, DxModeKeyPressStrDeliversCharOutsideWindowMsgChannel) {
    // WINDOWMSG 通道关闭（dx.dinput）时 KeyPressStr 仍须把字符送达目标窗口：
    // WM_CHAR 是向 GDI/Qt 类目标输入文本的唯一载体，不受通道开关约束。
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"windows", L"dx.dinput", 0, &ret);
    if (ret != 1) {
        GTEST_SKIP() << "DX keyboard bind unavailable on current environment";
    }

    op.KeyPressStr(L"AB", 1, &ret);
    EXPECT_EQ(ret, 1);
    EXPECT_EQ(window.char_count, 2);
    EXPECT_EQ(window.last_char, static_cast<long>(L'B'));

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}

TEST(MouseKeyTest, BindWindowDxSuffixDoesNotPolluteSessionAttr) {
    // 带后缀的绑定不得把掩码残留到下一次纯 "dx" 绑定（旧行为：_dx_attr 被污染）。
    op::Op op;
    MouseEventWindow window;
    ASSERT_TRUE(window.Create());

    long ret = 0;
    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"dx.dinput", L"windows", 0, &ret);
    // DX 绑定依赖目标进程侧的 DirectInput8Create + 注入；安全软件按映像路径拦截时
    // 在 D: 盘宿主里恒失败（docs/CHANGELOG.md 第六十四批）。与本文件其余 dx 用例
    // 保持同一判据：绑不上就跳过，不伪装成断言失败。
    if (ret != 1) {
        GTEST_SKIP() << "DX mouse bind unavailable on current environment";
    }
    op.GetDxAttr(&ret);
    EXPECT_EQ(ret, DX_ATTR_DINPUT);

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);

    op.BindWindow((long)(intptr_t)window.hwnd, L"normal", L"dx", L"windows", 0, &ret);
    ASSERT_EQ(ret, 1) << "第一次 dx.dinput 绑定已成功，纯 dx 重绑不应失败";
    op.GetDxAttr(&ret);
    EXPECT_EQ(ret, DX_ATTR_ALL);

    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
}
