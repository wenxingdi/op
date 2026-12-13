#include "InputHook.h"
#include "../base/Utils.h"
#include "../base/Environment.h"
#include "../input/keyboard/KeyMessageUtils.h"
#include "../input/mouse/CursorShape.h"
#include "../hook/ApiResolver.h"
#include "MinHookRuntime.h"
#include "MinHook.h"
#include "HookProtocol.h"

#ifndef DIRECTINPUT_VERSION
#define DIRECTINPUT_VERSION 0x0800
#endif
#include "dinput.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <atlbase.h>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <vector>

namespace op::hook {

const GUID OP_IID_IDirectInput8W = {0xBF798031, 0x483A, 0x4DA2, 0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00};
const GUID OP_GUID_SysMouse = {0x6F1D2B60, 0xD5A0, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00};
const GUID OP_GUID_SysKeyboard = {0x6F1D2B61, 0xD5A0, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00};

HWND InputHook::input_hwnd = nullptr;
MouseState InputHook::m_mouseState = {};
BYTE InputHook::m_keyboardState[256] = {};
BYTE InputHook::m_vkState[256] = {};
LONG InputHook::m_lastMouseX = 0;
LONG InputHook::m_lastMouseY = 0;
LONG InputHook::m_wheelDelta = 0;
HCURSOR InputHook::m_cursor = nullptr;
bool InputHook::m_cursorVisible = false;
unsigned long long InputHook::m_cursorHash = 0;
unsigned long long InputHook::m_cursorMeta = 0;
std::atomic<LONG> InputHook::m_inputLock = 0;
std::atomic<LONG> InputHook::m_dxAttrs = DX_ATTR_ALL;
std::atomic<LONG> InputHook::m_fakeActive = 0;
bool InputHook::is_hooked = false;

namespace {

namespace key_message = op::input::key_message;

WNDPROC g_rawWindowProc = nullptr;
void *g_mouseGetDeviceStateRaw = nullptr;
void *g_keyboardGetDeviceStateRaw = nullptr;
void *g_mouseGetDeviceDataRaw = nullptr;
void *g_keyboardGetDeviceDataRaw = nullptr;
void *g_getKeyStateRaw = nullptr;
void *g_getAsyncKeyStateRaw = nullptr;
void *g_getKeyboardStateRaw = nullptr;
void *g_getRawInputDataRaw = nullptr;
void *g_getRawInputBufferRaw = nullptr;
void *g_registerRawInputDevicesRaw = nullptr;
void *g_getRawInputDeviceInfoWRaw = nullptr;
void *g_getRawInputDeviceInfoARaw = nullptr;
void *g_getRawInputDeviceListRaw = nullptr;
void *g_getRegisteredRawInputDevicesRaw = nullptr;
void *g_setCursorRaw = nullptr;
std::array<void *, 32> g_mouseVtable{};
std::array<void *, 32> g_keyboardVtable{};
void **g_mouseVtablePtr = nullptr;
void **g_keyboardVtablePtr = nullptr;
std::vector<void *> g_hookTargets;
std::mutex g_eventMutex;
// 保护 DirectInput/GetKeyState 状态镜像（m_mouseState/m_keyboardState/m_vkState/m_wheelDelta）：
// 写侧是窗口消息线程（moveTo/button/updateWheel/updateKey），读侧是游戏轮询线程
// （GetDeviceState/GetKeyState 系 hook），无锁 RMW 会丢位移/重复累加/状态撕裂。
std::mutex g_stateMutex;
std::deque<DIDEVICEOBJECTDATA> g_mouseEvents;
std::deque<DIDEVICEOBJECTDATA> g_keyboardEvents;
std::deque<std::pair<HRAWINPUT, RAWINPUT>> g_rawEvents;
RAWINPUTDEVICE g_registeredMouse = {};
RAWINPUTDEVICE g_registeredKeyboard = {};
bool g_rawMouseRegistered = false;
bool g_rawKeyboardRegistered = false;
DWORD g_eventSequence = 0;
UINT_PTR g_rawSequence = 0;
constexpr int kAcquireIndex = 7;
constexpr int kGetDeviceStateIndex = 9;
constexpr int kGetDeviceDataIndex = 10;
constexpr int kPollIndex = 25;
constexpr size_t kDinputEventLimit = 128;
constexpr size_t kRawEventLimit = 128;
constexpr USHORT kHidUsagePageGeneric = 0x01;
constexpr USHORT kHidUsageMouse = 0x02;
constexpr USHORT kHidUsageKeyboard = 0x06;
#ifdef _WIN64
constexpr UINT_PTR kFakeRawBase = 0x4F50000000000000ull;
constexpr UINT_PTR kFakeRawMask = 0xFFFF000000000000ull;
constexpr UINT_PTR kFakeRawMouseDevice = 0x4F51000000000001ull;
constexpr UINT_PTR kFakeRawKeyboardDevice = 0x4F51000000000002ull;
#else
constexpr UINT_PTR kFakeRawBase = 0x4F500000u;
constexpr UINT_PTR kFakeRawMask = 0xFFFF0000u;
constexpr UINT_PTR kFakeRawMouseDevice = 0x4F510001u;
constexpr UINT_PTR kFakeRawKeyboardDevice = 0x4F510002u;
#endif
constexpr wchar_t kFakeMouseName[] =
    L"\\\\?\\HID#VID_4F50&PID_0001&MI_00#OP_RAW_MOUSE#{378de44c-56ef-11d1-bc8c-00a0c91405dd}";
constexpr wchar_t kFakeKeyboardName[] =
    L"\\\\?\\HID#VID_4F50&PID_0002&MI_00#OP_RAW_KEYBOARD#{884b96c3-56ef-11d1-bc8c-00a0c91405dd}";
constexpr char kFakeMouseNameA[] =
    "\\\\?\\HID#VID_4F50&PID_0001&MI_00#OP_RAW_MOUSE#{378de44c-56ef-11d1-bc8c-00a0c91405dd}";
constexpr char kFakeKeyboardNameA[] =
    "\\\\?\\HID#VID_4F50&PID_0002&MI_00#OP_RAW_KEYBOARD#{884b96c3-56ef-11d1-bc8c-00a0c91405dd}";

using ATL::CComPtr;

HRESULT __stdcall hkAcquire(IDirectInputDevice8W *device);
HRESULT __stdcall hkPoll(IDirectInputDevice8W *device);
HRESULT __stdcall hkGetDeviceState(IDirectInputDevice8W *device, DWORD size, LPVOID ptr);
HRESULT __stdcall hkGetDeviceData(IDirectInputDevice8W *device, DWORD object_size, LPDIDEVICEOBJECTDATA data,
                                  LPDWORD count, DWORD flags);
SHORT WINAPI hkGetKeyState(int vk);
SHORT WINAPI hkGetAsyncKeyState(int vk);
BOOL WINAPI hkGetKeyboardState(PBYTE key_state);UINT WINAPI hkGetRawInputData(HRAWINPUT raw_input, UINT command, LPVOID data, PUINT size, UINT header_size);
UINT WINAPI hkGetRawInputBuffer(PRAWINPUT data, PUINT size, UINT header_size);
BOOL WINAPI hkRegisterRawInputDevices(PCRAWINPUTDEVICE devices, UINT count, UINT size);
UINT WINAPI hkGetRawInputDeviceInfoW(HANDLE device, UINT command, LPVOID data, PUINT size);
UINT WINAPI hkGetRawInputDeviceInfoA(HANDLE device, UINT command, LPVOID data, PUINT size);
UINT WINAPI hkGetRawInputDeviceList(PRAWINPUTDEVICELIST devices, PUINT count, UINT size);
UINT WINAPI hkGetRegisteredRawInputDevices(PRAWINPUTDEVICE devices, PUINT count, UINT size);
HCURSOR WINAPI hkSetCursor(HCURSOR cursor);
LRESULT CALLBACK opWndProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);

bool create_hook(void *target, void *detour, void **original = nullptr) {
    if (!target || !detour)
        return false;

    const MH_STATUS status = MH_CreateHook(target, detour, original);
    if (status != MH_OK && status != MH_ERROR_ALREADY_CREATED)
        return false;

    if (std::find(g_hookTargets.begin(), g_hookTargets.end(), target) == g_hookTargets.end())
        g_hookTargets.push_back(target);
    return true;
}

void enable_input_hooks() {
    for (void *target : g_hookTargets)
        MH_EnableHook(target);
}

void remove_input_hooks() {
    for (void *target : g_hookTargets) {
        MH_DisableHook(target);
        MH_RemoveHook(target);
    }
    g_hookTargets.clear();
}
template <typename Target, typename Value> void set_out(Target *target, Value value) {
    if (target)
        *target = static_cast<Target>(value);
}

using GetDeviceStateFn = HRESULT(__stdcall *)(IDirectInputDevice8W *, DWORD, LPVOID);
using GetDeviceDataFn = HRESULT(__stdcall *)(IDirectInputDevice8W *, DWORD, LPDIDEVICEOBJECTDATA, LPDWORD, DWORD);
using GetKeyStateFn = SHORT(WINAPI *)(int);
using GetKeyboardStateFn = BOOL(WINAPI *)(PBYTE);
using GetRawInputDataFn = UINT(WINAPI *)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
using GetRawInputBufferFn = UINT(WINAPI *)(PRAWINPUT, PUINT, UINT);
using RegisterRawInputDevicesFn = BOOL(WINAPI *)(PCRAWINPUTDEVICE, UINT, UINT);
using GetRawInputDeviceInfoWFn = UINT(WINAPI *)(HANDLE, UINT, LPVOID, PUINT);
using GetRawInputDeviceInfoAFn = UINT(WINAPI *)(HANDLE, UINT, LPVOID, PUINT);
using GetRawInputDeviceListFn = UINT(WINAPI *)(PRAWINPUTDEVICELIST, PUINT, UINT);
using GetRegisteredRawInputDevicesFn = UINT(WINAPI *)(PRAWINPUTDEVICE, PUINT, UINT);
using SetCursorFn = HCURSOR(WINAPI *)(HCURSOR);

bool same_vtable(IDirectInputDevice8W *device, void **vtable) {
    return device && vtable && *(void ***)device == vtable;
}

bool fake_raw_handle(HRAWINPUT handle) {
    const UINT_PTR value = reinterpret_cast<UINT_PTR>(handle);
    return (value & kFakeRawMask) == kFakeRawBase;
}

bool fake_mouse_device(HANDLE device) {
    return reinterpret_cast<UINT_PTR>(device) == kFakeRawMouseDevice;
}

bool fake_keyboard_device(HANDLE device) {
    return reinterpret_cast<UINT_PTR>(device) == kFakeRawKeyboardDevice;
}

bool fake_raw_device(HANDLE device) {
    return fake_mouse_device(device) || fake_keyboard_device(device);
}

bool raw_type_locked(DWORD type) {
    if (type == RIM_TYPEMOUSE)
        return InputHook::mouseLocked();
    if (type == RIM_TYPEKEYBOARD)
        return InputHook::keyboardLocked();
    return InputHook::mouseLocked() && InputHook::keyboardLocked();
}

bool has_input_lock() {
    return InputHook::mouseLocked() || InputHook::keyboardLocked();
}

bool mouse_window_message(UINT message) {
    switch (message) {
    case WM_MOUSEMOVE:
    case WM_NCMOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
    case WM_NCLBUTTONDOWN:
    case WM_NCLBUTTONUP:
    case WM_NCLBUTTONDBLCLK:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_MBUTTONDBLCLK:
    case WM_NCMBUTTONDOWN:
    case WM_NCMBUTTONUP:
    case WM_NCMBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_RBUTTONDBLCLK:
    case WM_NCRBUTTONDOWN:
    case WM_NCRBUTTONUP:
    case WM_NCRBUTTONDBLCLK:
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP:
    case WM_XBUTTONDBLCLK:
    case WM_NCXBUTTONDOWN:
    case WM_NCXBUTTONUP:
    case WM_NCXBUTTONDBLCLK:
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
        return true;
    default:
        return false;
    }
}

bool keyboard_window_message(UINT message) {
    switch (message) {
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYDOWN:
    case WM_SYSKEYUP:
    case WM_CHAR:
    case WM_SYSCHAR:
    case WM_DEADCHAR:
    case WM_SYSDEADCHAR:
    case WM_UNICHAR:
    case WM_HOTKEY:
        return true;
    default:
        return false;
    }
}

bool mouse_button_vk(int vk) {
    return vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON || vk == VK_XBUTTON1 || vk == VK_XBUTTON2;
}

bool virtual_key_locked(int vk) {
    return mouse_button_vk(vk) ? InputHook::mouseLocked() : InputHook::keyboardLocked();
}

UINT raw_input_aligned_size(UINT size) {
    const UINT_PTR align = sizeof(void *);
    return static_cast<UINT>((static_cast<UINT_PTR>(size) + align - 1) & ~(align - 1));
}

UINT empty_raw_input(PUINT size) {
    if (size)
        *size = 0;
    return 0;
}

UINT blocked_raw_input_data(LPVOID data, PUINT size) {
    if (size)
        *size = 0;
    if (!data)
        return 0;

    ::SetLastError(ERROR_INVALID_HANDLE);
    return static_cast<UINT>(-1);
}

void push_dinput_event(std::deque<DIDEVICEOBJECTDATA> &events, DWORD offset, DWORD data) {
    if (events.size() >= kDinputEventLimit)
        events.pop_front();

    DIDEVICEOBJECTDATA event = {};
    event.dwOfs = offset;
    event.dwData = data;
    event.dwTimeStamp = ::GetTickCount();
    event.dwSequence = ++g_eventSequence;
    events.push_back(event);
}

void push_raw_event(const RAWINPUT &raw) {
    if (g_rawEvents.size() >= kRawEventLimit)
        g_rawEvents.pop_front();

    const HRAWINPUT handle = reinterpret_cast<HRAWINPUT>(kFakeRawBase | (++g_rawSequence & 0xFFFF));
    g_rawEvents.emplace_back(handle, raw);
    if (InputHook::input_hwnd)
        ::PostMessage(InputHook::input_hwnd, WM_INPUT, RIM_INPUT, reinterpret_cast<LPARAM>(handle));
}

std::deque<std::pair<HRAWINPUT, RAWINPUT>>::iterator find_raw_event(HRAWINPUT handle) {
    return std::find_if(g_rawEvents.begin(), g_rawEvents.end(), [&](const auto &event) {
        return event.first == handle;
    });
}

DWORD mouse_button_offset(int key) {
    return static_cast<DWORD>(FIELD_OFFSET(DIMOUSESTATE2, rgbButtons) + key);
}

DWORD key_data(bool down) {
    return down ? 0x80 : 0;
}

bool raw_usage_is_mouse(const RAWINPUTDEVICE &device) {
    return device.usUsagePage == kHidUsagePageGeneric && device.usUsage == kHidUsageMouse;
}

bool raw_usage_is_keyboard(const RAWINPUTDEVICE &device) {
    return device.usUsagePage == kHidUsagePageGeneric && device.usUsage == kHidUsageKeyboard;
}

RAWINPUTDEVICE make_registered_device(USHORT usage, HWND hwnd) {
    RAWINPUTDEVICE device = {};
    device.usUsagePage = kHidUsagePageGeneric;
    device.usUsage = usage;
    device.dwFlags = 0;
    device.hwndTarget = hwnd;
    return device;
}

bool same_guid(const GUID &lhs, const GUID &rhs) {
    return std::memcmp(&lhs, &rhs, sizeof(GUID)) == 0;
}

bool dinput_device_kind(IDirectInputDevice8W *device, bool &is_mouse, bool &is_keyboard) {
    is_mouse = false;
    is_keyboard = false;
    if (!device)
        return false;

    DIDEVICEINSTANCEW info = {};
    info.dwSize = sizeof(info);
    if (FAILED(device->GetDeviceInfo(&info)))
        return false;

    const DWORD type = GET_DIDEVICE_TYPE(info.dwDevType);
    is_mouse = type == DI8DEVTYPE_MOUSE || same_guid(info.guidInstance, OP_GUID_SysMouse);
    is_keyboard = type == DI8DEVTYPE_KEYBOARD || same_guid(info.guidInstance, OP_GUID_SysKeyboard);
    return is_mouse || is_keyboard;
}

// HK1: 设备种类缓存。GetDeviceInfo 是 COM 虚调用（填 DIDEVICEINSTANCEW 含字符串拷贝），
// 而游戏每帧轮询 GetDeviceState/GetDeviceData 数次 ——  steady-state 不能每次付这个钱。
// 种类在设备生命周期内固定（CreateDevice 时由设备类型决定），故"设备指针 → 种类"映射
// 可安全缓存；只缓存 GetDeviceInfo 的成功结果，命中路径与原实现语义一致。
// 唯一残余风险：旧设备销毁后新设备复用同一地址且种类不同 —— 窗口极小；release() 整体
// 清空缓存，8 槽 round-robin 复写，真实进程里 dinput 设备通常两三个。
struct DeviceKindEntry {
    IDirectInputDevice8W *device = nullptr;
    bool is_mouse = false;
    bool is_keyboard = false;
};
std::mutex g_deviceKindMutex;
std::array<DeviceKindEntry, 8> g_deviceKindCache;
size_t g_deviceKindNextVictim = 0;

// 返回 false = 缓存未命中且 GetDeviceInfo 也判不出种类（与原 dinput_device_kind 失败
// 路径一致，调用方继续走 !known 的尺寸/虚表启发式）。
bool known_device_kind(IDirectInputDevice8W *device, bool &is_mouse, bool &is_keyboard) {
    is_mouse = false;
    is_keyboard = false;
    if (!device)
        return false;

    {
        std::lock_guard<std::mutex> lock(g_deviceKindMutex);
        for (const auto &entry : g_deviceKindCache) {
            if (entry.device == device) {
                is_mouse = entry.is_mouse;
                is_keyboard = entry.is_keyboard;
                return true;
            }
        }
    }

    if (!dinput_device_kind(device, is_mouse, is_keyboard))
        return false;

    std::lock_guard<std::mutex> lock(g_deviceKindMutex);
    DeviceKindEntry &slot = g_deviceKindCache[g_deviceKindNextVictim];
    g_deviceKindNextVictim = (g_deviceKindNextVictim + 1) % g_deviceKindCache.size();
    slot.device = device;
    slot.is_mouse = is_mouse;
    slot.is_keyboard = is_keyboard;
    return true;
}

void clear_device_kind_cache() {
    std::lock_guard<std::mutex> lock(g_deviceKindMutex);
    for (auto &entry : g_deviceKindCache) {
        entry = DeviceKindEntry{};
    }
    g_deviceKindNextVictim = 0;
}

bool load_dinput_vtables() {
    using DirectInput8CreateFn = decltype(DirectInput8Create);
    // 按需加载：目标进程可能只是**还没**加载 dinput8（DirectInput 设备通常在进游戏场景、
    // 甚至点开设置界面时才创建）。原先只 GetModuleHandle 的话，"时机未到"会被当成
    // "目标不用 DirectInput"，进而让整个输入绑定失败（P1-9 的诚实失败在这里代价过大：
    // op 还有 win32 键状态 / Raw Input / 窗口过程三条通道可以工作）。
    // 若 exe 目录或 cwd 存在同名 dinput8.dll（手柄映射包装器很常见），LoadApiModule 会拒绝加载。
    auto directInput8Create =
        reinterpret_cast<DirectInput8CreateFn *>(ResolveApiLazy("dinput8.dll", "DirectInput8Create"));
    if (!directInput8Create) {
        setlog("dinput8 not found");
        return false;
    }

    // DirectInput8Create 要求调用线程是"活"的 GUI 线程：控制台宿主 / 无消息循环的进程
    // （如 op_test、python 嵌入宿主）里，线程虽有消息队列（PeekMessage 可建）但从未分发过
    // 消息，DirectInput8Create 会返回 E_FAIL(0x80004005)。先把本线程队列里积压的消息
    // 取出并分发（含 ThreadDesktop 上的初始化消息），再做真实等待，让线程完成 GUI 初始化。
    {
        MSG msg{};
        // 泵一小段时间（复现验证：单次 PeekMessage 不足以让 DirectInput8Create 成功）
        const DWORD t0 = ::GetTickCount();
        do {
            while (::PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
                ::TranslateMessage(&msg);
                ::DispatchMessageW(&msg);
            }
            ::Sleep(10);
        } while (::GetTickCount() - t0 < 300);
    }
    CComPtr<IDirectInput8W> directInput;
    const HRESULT direct_input_hr =
        directInput8Create(::GetModuleHandle(NULL), DIRECTINPUT_VERSION, OP_IID_IDirectInput8W,
                           reinterpret_cast<void **>(&directInput), NULL);
    if (direct_input_hr < 0) {
        char diagnostic[128];
        std::snprintf(diagnostic, sizeof(diagnostic), "DirectInput8Create failed hr=0x%08lX\n",
                      static_cast<unsigned long>(direct_input_hr));
        ::OutputDebugStringA(diagnostic);
        setlog("DirectInput8Create failed hr=0x%08lX", static_cast<unsigned long>(direct_input_hr));
        return false;
    }

    CComPtr<IDirectInputDevice8W> mouse;
    CComPtr<IDirectInputDevice8W> keyboard;
    const HRESULT mouse_hr = directInput->CreateDevice(OP_GUID_SysMouse, &mouse, NULL);
    const HRESULT keyboard_hr = directInput->CreateDevice(OP_GUID_SysKeyboard, &keyboard, NULL);
    const bool mouse_ok = mouse_hr >= 0;
    const bool keyboard_ok = keyboard_hr >= 0;

    if (mouse_ok) {
        g_mouseVtablePtr = *(void ***)mouse.p;
        std::copy_n(g_mouseVtablePtr, g_mouseVtable.size(), g_mouseVtable.begin());
    }
    if (keyboard_ok) {
        g_keyboardVtablePtr = *(void ***)keyboard.p;
        std::copy_n(g_keyboardVtablePtr, g_keyboardVtable.size(), g_keyboardVtable.begin());
    }

    if (!mouse_ok && !keyboard_ok) {
        char diagnostic[192];
        std::snprintf(diagnostic, sizeof(diagnostic),
                      "DirectInput device creation failed mouse_hr=0x%08lX keyboard_hr=0x%08lX\n",
                      static_cast<unsigned long>(mouse_hr), static_cast<unsigned long>(keyboard_hr));
        ::OutputDebugStringA(diagnostic);
        setlog("DirectInput device creation failed mouse_hr=0x%08lX keyboard_hr=0x%08lX",
               static_cast<unsigned long>(mouse_hr), static_cast<unsigned long>(keyboard_hr));
        return false;
    }
    return true;
}

bool hook_dinput() {
    if (!load_dinput_vtables())
        return false;

    bool hooked = false;
    if (g_mouseVtable[kGetDeviceStateIndex]) {
        hooked |= create_hook(g_mouseVtable[kGetDeviceStateIndex], reinterpret_cast<void *>(hkGetDeviceState),
                              &g_mouseGetDeviceStateRaw);
        if (g_mouseVtable[kGetDeviceDataIndex])
            hooked |= create_hook(g_mouseVtable[kGetDeviceDataIndex], reinterpret_cast<void *>(hkGetDeviceData),
                                  &g_mouseGetDeviceDataRaw);
        if (g_mouseVtable[kPollIndex])
            create_hook(g_mouseVtable[kPollIndex], reinterpret_cast<void *>(hkPoll));
    }
    if (g_keyboardVtable[kGetDeviceStateIndex]) {
        if (g_keyboardVtable[kGetDeviceStateIndex] == g_mouseVtable[kGetDeviceStateIndex]) {
            g_keyboardGetDeviceStateRaw = g_mouseGetDeviceStateRaw;
            hooked = true;
        } else {
            hooked |= create_hook(g_keyboardVtable[kGetDeviceStateIndex], reinterpret_cast<void *>(hkGetDeviceState),
                                  &g_keyboardGetDeviceStateRaw);
        }
        if (g_keyboardVtable[kGetDeviceDataIndex]) {
            if (g_keyboardVtable[kGetDeviceDataIndex] == g_mouseVtable[kGetDeviceDataIndex]) {
                g_keyboardGetDeviceDataRaw = g_mouseGetDeviceDataRaw;
                hooked = true;
            } else {
                hooked |= create_hook(g_keyboardVtable[kGetDeviceDataIndex], reinterpret_cast<void *>(hkGetDeviceData),
                                      &g_keyboardGetDeviceDataRaw);
            }
        }
        if (g_keyboardVtable[kPollIndex] && g_keyboardVtable[kPollIndex] != g_mouseVtable[kPollIndex])
            create_hook(g_keyboardVtable[kPollIndex], reinterpret_cast<void *>(hkPoll));
    }
    if (g_mouseVtable[kAcquireIndex])
        create_hook(g_mouseVtable[kAcquireIndex], reinterpret_cast<void *>(hkAcquire));
    if (g_keyboardVtable[kAcquireIndex] && g_keyboardVtable[kAcquireIndex] != g_mouseVtable[kAcquireIndex])
        create_hook(g_keyboardVtable[kAcquireIndex], reinterpret_cast<void *>(hkAcquire));

    return hooked;
}

void hook_win32_key_state() {
    auto getKeyState = reinterpret_cast<void *>(ResolveApi("user32.dll", "GetKeyState"));
    auto getAsyncKeyState = reinterpret_cast<void *>(ResolveApi("user32.dll", "GetAsyncKeyState"));
    auto getKeyboardState = reinterpret_cast<void *>(ResolveApi("user32.dll", "GetKeyboardState"));

    if (getKeyState)
        create_hook(getKeyState, reinterpret_cast<void *>(hkGetKeyState), &g_getKeyStateRaw);
    if (getAsyncKeyState)
        create_hook(getAsyncKeyState, reinterpret_cast<void *>(hkGetAsyncKeyState), &g_getAsyncKeyStateRaw);
    if (getKeyboardState)
        create_hook(getKeyboardState, reinterpret_cast<void *>(hkGetKeyboardState), &g_getKeyboardStateRaw);
}

void hook_win32_cursor() {
    auto setCursor = reinterpret_cast<void *>(ResolveApi("user32.dll", "SetCursor"));
    if (setCursor)
        create_hook(setCursor, reinterpret_cast<void *>(hkSetCursor), &g_setCursorRaw);
}

void hook_raw_input() {
    auto getRawInputData = reinterpret_cast<void *>(ResolveApi("user32.dll", "GetRawInputData"));
    auto getRawInputBuffer = reinterpret_cast<void *>(ResolveApi("user32.dll", "GetRawInputBuffer"));
    auto registerRawInputDevices = reinterpret_cast<void *>(ResolveApi("user32.dll", "RegisterRawInputDevices"));
    auto getRawInputDeviceInfoW = reinterpret_cast<void *>(ResolveApi("user32.dll", "GetRawInputDeviceInfoW"));
    auto getRawInputDeviceInfoA = reinterpret_cast<void *>(ResolveApi("user32.dll", "GetRawInputDeviceInfoA"));
    auto getRawInputDeviceList = reinterpret_cast<void *>(ResolveApi("user32.dll", "GetRawInputDeviceList"));
    auto getRegisteredRawInputDevices =
        reinterpret_cast<void *>(ResolveApi("user32.dll", "GetRegisteredRawInputDevices"));

    if (getRawInputData)
        create_hook(getRawInputData, reinterpret_cast<void *>(hkGetRawInputData), &g_getRawInputDataRaw);
    if (getRawInputBuffer)
        create_hook(getRawInputBuffer, reinterpret_cast<void *>(hkGetRawInputBuffer), &g_getRawInputBufferRaw);
    if (registerRawInputDevices)
        create_hook(registerRawInputDevices, reinterpret_cast<void *>(hkRegisterRawInputDevices),
                    &g_registerRawInputDevicesRaw);
    if (getRawInputDeviceInfoW)
        create_hook(getRawInputDeviceInfoW, reinterpret_cast<void *>(hkGetRawInputDeviceInfoW),
                    &g_getRawInputDeviceInfoWRaw);
    if (getRawInputDeviceInfoA)
        create_hook(getRawInputDeviceInfoA, reinterpret_cast<void *>(hkGetRawInputDeviceInfoA),
                    &g_getRawInputDeviceInfoARaw);
    if (getRawInputDeviceList)
        create_hook(getRawInputDeviceList, reinterpret_cast<void *>(hkGetRawInputDeviceList),
                    &g_getRawInputDeviceListRaw);
    if (getRegisteredRawInputDevices)
        create_hook(getRegisteredRawInputDevices, reinterpret_cast<void *>(hkGetRegisteredRawInputDevices),
                    &g_getRegisteredRawInputDevicesRaw);
}

void fill_mouse_state(DWORD size, LPVOID ptr) {
    // DirectInput 鼠标轴是相对移动量，读取后需要消费，避免同一次移动被重复返回。
    // 与写侧（窗口消息线程累加）互斥：读-清零必须原子，否则丢位移/重复累加。
    std::lock_guard<std::mutex> lock(g_stateMutex);
    const LONG dx = InputHook::m_mouseState.lAxisX;
    const LONG dy = InputHook::m_mouseState.lAxisY;
    const LONG wheel = InputHook::m_wheelDelta;
    InputHook::m_mouseState.lAxisX = 0;
    InputHook::m_mouseState.lAxisY = 0;
    InputHook::m_wheelDelta = 0;

    // HK6: DIMOUSESTATE 是 DIMOUSESTATE2 的前缀子布局（lX/lY/lZ + rgbButtons 前置），
    // 统一构建 DIMOUSESTATE2 后按调用方 size 截断拷贝，两个分支合并。
    DIMOUSESTATE2 state = {};
    state.lX = dx;
    state.lY = dy;
    state.lZ = wheel;
    for (int i = 0; i < 5; ++i) {
        state.rgbButtons[i] = InputHook::m_mouseState.abButtons[i];
    }
    memcpy(ptr, &state, (std::min)(size, static_cast<DWORD>(sizeof(state))));
}

void fill_keyboard_state(LPVOID ptr) {
    // DirectInput 键盘状态是 256 字节数组，最高位表示按下。
    std::lock_guard<std::mutex> lock(g_stateMutex);
    memcpy(ptr, InputHook::m_keyboardState, 256);
}

HRESULT read_dinput_events(std::deque<DIDEVICEOBJECTDATA> &events, DWORD object_size, LPDIDEVICEOBJECTDATA data,
                           LPDWORD count, DWORD flags) {
    if (!count || object_size < sizeof(DIDEVICEOBJECTDATA))
        return DIERR_INVALIDPARAM;

    std::lock_guard<std::mutex> lock(g_eventMutex);
    const DWORD available = static_cast<DWORD>(events.size());
    const DWORD requested = *count;

    if (!data) {
        set_out(count, available);
        return DI_OK;
    }

    const DWORD copied = (std::min)(requested, available);
    for (DWORD i = 0; i < copied; ++i) {
        data[i] = events[i];
    }
    set_out(count, copied);

    // PEEK 只查看事件，不消费队列。
    if ((flags & DIGDD_PEEK) == 0) {
        for (DWORD i = 0; i < copied; ++i) {
            events.pop_front();
        }
    }
    return copied < available ? DI_BUFFEROVERFLOW : DI_OK;
}

RAWINPUT make_raw_mouse(LONG dx, LONG dy, USHORT button_flags, USHORT button_data) {
    RAWINPUT raw = {};
    raw.header.dwType = RIM_TYPEMOUSE;
    raw.header.dwSize = sizeof(RAWINPUT);
    raw.header.hDevice = reinterpret_cast<HANDLE>(kFakeRawMouseDevice);
    raw.header.wParam = RIM_INPUT;
    raw.data.mouse.usFlags = MOUSE_MOVE_RELATIVE;
    raw.data.mouse.usButtonFlags = button_flags;
    raw.data.mouse.usButtonData = button_data;
    raw.data.mouse.lLastX = dx;
    raw.data.mouse.lLastY = dy;
    return raw;
}

RAWINPUT make_raw_keyboard(WPARAM vk, bool down) {
    RAWINPUT raw = {};
    raw.header.dwType = RIM_TYPEKEYBOARD;
    raw.header.dwSize = sizeof(RAWINPUT);
    raw.header.hDevice = reinterpret_cast<HANDLE>(kFakeRawKeyboardDevice);
    raw.header.wParam = RIM_INPUT;
    raw.data.keyboard.MakeCode = key_message::ScanCode(static_cast<UINT>(vk));
    raw.data.keyboard.Flags = static_cast<USHORT>(
        (down ? RI_KEY_MAKE : RI_KEY_BREAK) |
        (key_message::IsExtendedVirtualKey(static_cast<UINT>(vk)) ? RI_KEY_E0 : 0));
    raw.data.keyboard.VKey = static_cast<USHORT>(vk);
    raw.data.keyboard.Message = down ? WM_KEYDOWN : WM_KEYUP;
    return raw;
}

UINT write_raw_input(const RAWINPUT &raw, UINT command, LPVOID data, PUINT size) {
    const UINT bytes = command == RID_HEADER ? sizeof(RAWINPUTHEADER) : sizeof(RAWINPUT);
    if (!size)
        return static_cast<UINT>(-1);
    if (!data) {
        set_out(size, bytes);
        return 0;
    }
    if (*size < bytes) {
        set_out(size, bytes);
        return static_cast<UINT>(-1);
    }

    if (command == RID_HEADER)
        memcpy(data, &raw.header, sizeof(RAWINPUTHEADER));
    else
        memcpy(data, &raw, sizeof(RAWINPUT));
    set_out(size, bytes);
    return bytes;
}

bool real_raw_input_locked(HRAWINPUT raw_input) {
    if (!has_input_lock())
        return false;
    if (!g_getRawInputDataRaw)
        return true;

    RAWINPUTHEADER header = {};
    UINT header_size = sizeof(header);
    const UINT ret = reinterpret_cast<GetRawInputDataFn>(g_getRawInputDataRaw)(
        raw_input, RID_HEADER, &header, &header_size, sizeof(RAWINPUTHEADER));
    if (ret == sizeof(RAWINPUTHEADER))
        return raw_type_locked(header.dwType);

    return InputHook::mouseLocked() && InputHook::keyboardLocked();
}

UINT read_filtered_raw_input_buffer(PRAWINPUT data, PUINT size, UINT header_size) {
    if (!g_getRawInputBufferRaw)
        return empty_raw_input(size);
    if (!data)
        return reinterpret_cast<GetRawInputBufferFn>(g_getRawInputBufferRaw)(data, size, header_size);

    const UINT capacity_bytes = *size;
    if (capacity_bytes == 0)
        return empty_raw_input(size);

    std::vector<BYTE> buffer(capacity_bytes);
    UINT read_bytes = capacity_bytes;
    const UINT count = reinterpret_cast<GetRawInputBufferFn>(g_getRawInputBufferRaw)(
        reinterpret_cast<PRAWINPUT>(buffer.data()), &read_bytes, header_size);
    if (count == static_cast<UINT>(-1))
        return count;

    BYTE *src = buffer.data();
    BYTE *end = buffer.data() + read_bytes;
    BYTE *dst = reinterpret_cast<BYTE *>(data);
    UINT written_count = 0;
    UINT written_bytes = 0;
    for (UINT i = 0; i < count && src + sizeof(RAWINPUTHEADER) <= end; ++i) {
        auto *raw = reinterpret_cast<PRAWINPUT>(src);
        const UINT raw_size = raw->header.dwSize;
        if (raw_size < sizeof(RAWINPUTHEADER) || src + raw_size > end)
            break;

        const UINT aligned_size = raw_input_aligned_size(raw_size);
        if (!raw_type_locked(raw->header.dwType) && written_bytes + aligned_size <= capacity_bytes) {
            std::memmove(dst + written_bytes, src, raw_size);
            if (aligned_size > raw_size)
                std::memset(dst + written_bytes + raw_size, 0, aligned_size - raw_size);
            written_bytes += aligned_size;
            ++written_count;
        }

        BYTE *next_src = src + aligned_size;
        if (next_src <= src || next_src > end)
            break;
        src = next_src;
    }

    set_out(size, written_bytes);
    return written_count;
}

RID_DEVICE_INFO make_raw_device_info(HANDLE device) {
    RID_DEVICE_INFO info = {};
    info.cbSize = sizeof(info);
    if (fake_mouse_device(device)) {
        info.dwType = RIM_TYPEMOUSE;
        info.mouse.dwId = 1;
        info.mouse.dwNumberOfButtons = 5;
        info.mouse.dwSampleRate = 125;
        info.mouse.fHasHorizontalWheel = FALSE;
    } else {
        info.dwType = RIM_TYPEKEYBOARD;
        info.keyboard.dwType = 4;
        info.keyboard.dwSubType = 0;
        info.keyboard.dwKeyboardMode = 1;
        info.keyboard.dwNumberOfFunctionKeys = 12;
        info.keyboard.dwNumberOfIndicators = 3;
        info.keyboard.dwNumberOfKeysTotal = 104;
    }
    return info;
}

template <class CharT>
UINT write_raw_device_name(const CharT *name, LPVOID data, PUINT size) {
    const UINT chars = static_cast<UINT>(std::char_traits<CharT>::length(name) + 1);
    if (!size)
        return static_cast<UINT>(-1);
    if (!data) {
        set_out(size, chars);
        return 0;
    }
    if (*size < chars) {
        set_out(size, chars);
        return static_cast<UINT>(-1);
    }
    memcpy(data, name, chars * sizeof(CharT));
    set_out(size, chars);
    return chars;
}

UINT write_raw_device_info(HANDLE device, LPVOID data, PUINT size) {
    if (!size)
        return static_cast<UINT>(-1);
    if (!data) {
        set_out(size, sizeof(RID_DEVICE_INFO));
        return 0;
    }
    if (*size < sizeof(RID_DEVICE_INFO)) {
        set_out(size, sizeof(RID_DEVICE_INFO));
        return static_cast<UINT>(-1);
    }

    auto *info = static_cast<RID_DEVICE_INFO *>(data);
    if (info->cbSize != sizeof(RID_DEVICE_INFO))
        info->cbSize = sizeof(RID_DEVICE_INFO);
    *info = make_raw_device_info(device);
    set_out(size, sizeof(RID_DEVICE_INFO));
    return sizeof(RID_DEVICE_INFO);
}

UINT write_fake_raw_device_info_w(HANDLE device, UINT command, LPVOID data, PUINT size) {
    if (command == RIDI_DEVICENAME)
        return write_raw_device_name(fake_mouse_device(device) ? kFakeMouseName : kFakeKeyboardName, data, size);
    if (command == RIDI_DEVICEINFO)
        return write_raw_device_info(device, data, size);
    return static_cast<UINT>(-1);
}

UINT write_fake_raw_device_info_a(HANDLE device, UINT command, LPVOID data, PUINT size) {
    if (command == RIDI_DEVICENAME)
        return write_raw_device_name(fake_mouse_device(device) ? kFakeMouseNameA : kFakeKeyboardNameA, data, size);
    if (command == RIDI_DEVICEINFO)
        return write_raw_device_info(device, data, size);
    return static_cast<UINT>(-1);
}

UINT write_registered_raw_devices(PRAWINPUTDEVICE devices, PUINT count, UINT size) {
    if (!count || size != sizeof(RAWINPUTDEVICE))
        return static_cast<UINT>(-1);

    RAWINPUTDEVICE registered[2] = {};
    UINT available = 0;
    if (g_rawMouseRegistered)
        registered[available++] = g_registeredMouse;
    if (g_rawKeyboardRegistered)
        registered[available++] = g_registeredKeyboard;

    if (!devices) {
        set_out(count, available);
        return 0;
    }
    if (*count < available) {
        set_out(count, available);
        return static_cast<UINT>(-1);
    }

    for (UINT i = 0; i < available; ++i)
        devices[i] = registered[i];
    set_out(count, available);
    return available;
}

UINT write_raw_device_list(PRAWINPUTDEVICELIST devices, PUINT count, UINT size) {
    if (!count || size != sizeof(RAWINPUTDEVICELIST))
        return static_cast<UINT>(-1);

    constexpr UINT available = 2;
    if (!devices) {
        set_out(count, available);
        return 0;
    }
    if (*count < available) {
        set_out(count, available);
        return static_cast<UINT>(-1);
    }

    devices[0].hDevice = reinterpret_cast<HANDLE>(kFakeRawMouseDevice);
    devices[0].dwType = RIM_TYPEMOUSE;
    devices[1].hDevice = reinterpret_cast<HANDLE>(kFakeRawKeyboardDevice);
    devices[1].dwType = RIM_TYPEKEYBOARD;
    set_out(count, available);
    return available;
}

UINT append_fake_raw_device_list(PRAWINPUTDEVICELIST devices, PUINT count, UINT size) {
    if (!count || size != sizeof(RAWINPUTDEVICELIST))
        return static_cast<UINT>(-1);

    if (!g_getRawInputDeviceListRaw)
        return write_raw_device_list(devices, count, size);

    UINT real_count = 0;
    const UINT query_ret =
        reinterpret_cast<GetRawInputDeviceListFn>(g_getRawInputDeviceListRaw)(nullptr, &real_count, size);
    if (query_ret == static_cast<UINT>(-1))
        return write_raw_device_list(devices, count, size);

    const UINT total = real_count + 2;
    if (!devices) {
        set_out(count, total);
        return 0;
    }
    if (*count < total) {
        set_out(count, total);
        return static_cast<UINT>(-1);
    }

    UINT written_real = real_count;
    if (real_count > 0) {
        const UINT real_ret =
            reinterpret_cast<GetRawInputDeviceListFn>(g_getRawInputDeviceListRaw)(devices, &written_real, size);
        if (real_ret == static_cast<UINT>(-1))
            written_real = 0;
    }

    devices[written_real].hDevice = reinterpret_cast<HANDLE>(kFakeRawMouseDevice);
    devices[written_real].dwType = RIM_TYPEMOUSE;
    devices[written_real + 1].hDevice = reinterpret_cast<HANDLE>(kFakeRawKeyboardDevice);
    devices[written_real + 1].dwType = RIM_TYPEKEYBOARD;
    const UINT written_total = written_real + 2;
    set_out(count, written_total);
    return written_total;
}

BYTE dik_code(WPARAM vk) {
    return key_message::DirectInputScanCode(static_cast<UINT>(vk));
}

LPARAM make_key_lparam(WPARAM vk, bool up) {
    return key_message::BuildKeyLParam(static_cast<UINT>(vk), up);
}

LPARAM client_to_screen_lparam(HWND hwnd, LPARAM lparam) {
    POINT pt{static_cast<SHORT>(LOWORD(lparam)), static_cast<SHORT>(HIWORD(lparam))};
    ::ClientToScreen(hwnd, &pt);
    return MAKELPARAM(pt.x, pt.y);
}

void dispatch_window_message(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    // 窗口消息通道被关掉时，dx 输入只落到 DirectInput / Raw Input 队列。
    if (!InputHook::channelEnabled(DX_ATTR_WINDOWMSG))
        return;
    // 直接交给原窗口过程，避免异步队列里的真实鼠标消息覆盖脚本坐标。
    if (g_rawWindowProc)
        ::CallWindowProc(g_rawWindowProc, hwnd, message, wparam, lparam);
}

} // namespace

int InputHook::setup(HWND hwnd) {
    if (!::IsWindow(hwnd))
        return 0;

    RuntimeEnvironment::m_showErrorMsg = 0;
    input_hwnd = hwnd;
    memset(&m_mouseState, 0, sizeof(m_mouseState));
    memset(m_vkState, 0, sizeof(m_vkState));
    memset(m_keyboardState, 0, sizeof(m_keyboardState));
    m_lastMouseX = 0;
    m_lastMouseY = 0;
    m_wheelDelta = 0;
    m_inputLock = 0;
    m_dxAttrs = DX_ATTR_ALL;

    if (!AcquireMinHook())
        return 0;

    if (!hook_dinput()) {
        // P1-9: 不再谎报成功——DirectInput 通道完全装不上（目标进程无 dinput 设备可挂）
        // 时中止本次输入绑定，让宿主 Bind 显性失败，避免"绑定成功但 GetDeviceState 静默
        // 全失效"。此刻尚未替换窗口过程，release() 只清理已装 hook，安全。
        setlog("input hook dinput setup failed, abort input bind");
        release();
        return 0;
    }
    hook_win32_key_state();
    hook_win32_cursor();
    hook_raw_input();
    enable_input_hooks();

    ::SetLastError(ERROR_SUCCESS);
    g_rawWindowProc =
        reinterpret_cast<WNDPROC>(::SetWindowLongPtr(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(opWndProc)));
    const DWORD wndproc_error = ::GetLastError();
    if (!g_rawWindowProc) {
        char diagnostic[192];
        std::snprintf(diagnostic, sizeof(diagnostic),
                      "InputHook SetWindowLongPtr(GWLP_WNDPROC) failed hwnd=%p error=%lu (0x%08lX)\n",
                      static_cast<void *>(hwnd), static_cast<unsigned long>(wndproc_error),
                      static_cast<unsigned long>(wndproc_error));
        ::OutputDebugStringA(diagnostic);
        setlog("InputHook SetWindowLongPtr(GWLP_WNDPROC) failed hwnd=%p error=%lu (0x%08lX)",
               static_cast<void *>(hwnd), static_cast<unsigned long>(wndproc_error),
               static_cast<unsigned long>(wndproc_error));
        release();
        return 0;
    }
    return 1;
}

int InputHook::release() {
    LONG_PTR restored = 1;
    if (g_rawWindowProc && input_hwnd) {
        restored = ::SetWindowLongPtr(input_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_rawWindowProc));
    }

    remove_input_hooks();
    ReleaseMinHook();

    g_rawWindowProc = nullptr;
    input_hwnd = nullptr;
    g_mouseGetDeviceStateRaw = nullptr;
    g_keyboardGetDeviceStateRaw = nullptr;
    g_mouseGetDeviceDataRaw = nullptr;
    g_keyboardGetDeviceDataRaw = nullptr;
    g_getKeyStateRaw = nullptr;
    g_getAsyncKeyStateRaw = nullptr;
    g_getKeyboardStateRaw = nullptr;
    g_getRawInputDataRaw = nullptr;
    g_getRawInputBufferRaw = nullptr;
    g_registerRawInputDevicesRaw = nullptr;
    g_getRawInputDeviceInfoWRaw = nullptr;
    g_getRawInputDeviceInfoARaw = nullptr;
    g_getRawInputDeviceListRaw = nullptr;
    g_getRegisteredRawInputDevicesRaw = nullptr;
    g_setCursorRaw = nullptr;
    g_mouseVtable = {};
    g_keyboardVtable = {};
    g_mouseVtablePtr = nullptr;
    g_keyboardVtablePtr = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_eventMutex);
        g_mouseEvents.clear();
        g_keyboardEvents.clear();
        g_rawEvents.clear();
        g_registeredMouse = {};
        g_registeredKeyboard = {};
        g_rawMouseRegistered = false;
        g_rawKeyboardRegistered = false;
    }
    g_eventSequence = 0;
    g_rawSequence = 0;
    {
        // 与读侧（GetDeviceState/GetKeyState 系 hook 可能仍在执行）互斥，防清零窗口期撕裂。
        std::lock_guard<std::mutex> state_lock(g_stateMutex);
        memset(&m_mouseState, 0, sizeof(m_mouseState));
        memset(m_vkState, 0, sizeof(m_vkState));
        memset(m_keyboardState, 0, sizeof(m_keyboardState));
        m_lastMouseX = 0;
        m_lastMouseY = 0;
        m_wheelDelta = 0;
    }
    m_cursor = nullptr;
    m_cursorVisible = false;
    m_cursorHash = 0;
    m_cursorMeta = 0;
    m_inputLock = 0;
    m_dxAttrs = DX_ATTR_ALL;
    clear_device_kind_cache();
    return restored ? 1 : 0;
}

int InputHook::lockInput(int lock) {
    if (lock < 0 || lock > 3)
        return 0;
    m_inputLock = lock;
    return 1;
}

int InputHook::setInputAttr(int attrs) {
    if (attrs < 0 || (attrs & ~DX_ATTR_ALL) != 0)
        return 0;
    m_dxAttrs = attrs;
    return 1;
}

bool InputHook::channelEnabled(int channel) {
    return (m_dxAttrs & channel) != 0;
}

int InputHook::setFakeActive(int mode) {
    if (mode != 0 && mode != 1)
        return 0;
    m_fakeActive = mode;
    return 1;
}

bool InputHook::fakeActive() {
    return m_fakeActive != 0;
}

bool InputHook::mouseLocked() {
    return m_inputLock == 1 || m_inputLock == 2;
}

bool InputHook::keyboardLocked() {
    return m_inputLock == 1 || m_inputLock == 3;
}

void InputHook::moveTo(LPARAM lp) {
    const SHORT x = static_cast<SHORT>(LOWORD(lp));
    const SHORT y = static_cast<SHORT>(HIWORD(lp));
    const LONG dx = x - m_lastMouseX;
    const LONG dy = y - m_lastMouseY;
    // 坐标追踪与通道无关，必须始终更新，否则下一次的相对位移会算错。
    m_lastMouseX = x;
    m_lastMouseY = y;

    if (dx == 0 && dy == 0)
        return;

    const bool dinput_on = channelEnabled(DX_ATTR_DINPUT);
    const bool rawinput_on = channelEnabled(DX_ATTR_RAWINPUT);
    if (dinput_on) {
        // 累加与读侧（fill_mouse_state 读-清零）互斥，防位移丢失/重复。
        std::lock_guard<std::mutex> state_lock(g_stateMutex);
        m_mouseState.lAxisX += dx;
        m_mouseState.lAxisY += dy;
    }
    if (!dinput_on && !rawinput_on)
        return;

    std::lock_guard<std::mutex> lock(g_eventMutex);
    // Buffered DirectInput 读取的是事件队列，Raw Input 读取的是 WM_INPUT 后的原始包。
    if (dinput_on) {
        if (dx != 0)
            push_dinput_event(g_mouseEvents, DIMOFS_X, static_cast<DWORD>(dx));
        if (dy != 0)
            push_dinput_event(g_mouseEvents, DIMOFS_Y, static_cast<DWORD>(dy));
    }
    if (rawinput_on)
        push_raw_event(make_raw_mouse(dx, dy, 0, 0));
}

void InputHook::button(LPARAM lp, int key, bool down) {
    moveTo(lp);
    if (0 <= key && key < 5) {
        static constexpr int vk_buttons[] = {VK_LBUTTON, VK_MBUTTON, VK_RBUTTON, VK_XBUTTON1, VK_XBUTTON2};
        const bool dinput_on = channelEnabled(DX_ATTR_DINPUT);
        const bool rawinput_on = channelEnabled(DX_ATTR_RAWINPUT);
        {
            std::lock_guard<std::mutex> state_lock(g_stateMutex);
            // GetKeyState / GetAsyncKeyState 的状态镜像不属于三通道之一，始终维护。
            m_vkState[vk_buttons[key]] = down ? 0x80 : 0;
            if (dinput_on)
                m_mouseState.abButtons[key] = down ? 0x80 : 0;
        }
        if (!dinput_on && !rawinput_on)
            return;

        std::lock_guard<std::mutex> lock(g_eventMutex);
        if (dinput_on)
            push_dinput_event(g_mouseEvents, mouse_button_offset(key), down ? 0x80 : 0);

        static constexpr USHORT down_flags[] = {RI_MOUSE_LEFT_BUTTON_DOWN, RI_MOUSE_MIDDLE_BUTTON_DOWN,
                                                RI_MOUSE_RIGHT_BUTTON_DOWN, RI_MOUSE_BUTTON_4_DOWN,
                                                RI_MOUSE_BUTTON_5_DOWN};
        static constexpr USHORT up_flags[] = {RI_MOUSE_LEFT_BUTTON_UP, RI_MOUSE_MIDDLE_BUTTON_UP,
                                              RI_MOUSE_RIGHT_BUTTON_UP, RI_MOUSE_BUTTON_4_UP, RI_MOUSE_BUTTON_5_UP};
        if (rawinput_on)
            push_raw_event(make_raw_mouse(0, 0, down ? down_flags[key] : up_flags[key], 0));
    }
}

void InputHook::updateWheel(WPARAM wp, LPARAM lp, bool horizontal) {
    moveTo(lp);
    const SHORT delta = static_cast<SHORT>(HIWORD(wp));
    const bool dinput_on = channelEnabled(DX_ATTR_DINPUT);
    const bool rawinput_on = channelEnabled(DX_ATTR_RAWINPUT);
    if (dinput_on) {
        // m_wheelDelta 只被 DirectInput 的 GetDeviceState 消费；累加与消费互斥。
        std::lock_guard<std::mutex> state_lock(g_stateMutex);
        m_wheelDelta += delta;
    }
    if (!dinput_on && !rawinput_on)
        return;

    std::lock_guard<std::mutex> lock(g_eventMutex);
    if (dinput_on)
        push_dinput_event(g_mouseEvents, DIMOFS_Z, static_cast<DWORD>(static_cast<LONG>(delta)));
    if (rawinput_on)
        push_raw_event(
            make_raw_mouse(0, 0, horizontal ? RI_MOUSE_HWHEEL : RI_MOUSE_WHEEL, static_cast<USHORT>(delta)));
}

LONG InputHook::consumeWheelDelta() {
    std::lock_guard<std::mutex> lock(g_stateMutex);
    const LONG delta = m_wheelDelta;
    m_wheelDelta = 0;
    return delta;
}

void InputHook::updateKey(WPARAM vk, bool down) {
    if (vk >= 256)
        return;

    const BYTE value = down ? 0x80 : 0;
    const BYTE dik = dik_code(vk);
    const bool dinput_on = channelEnabled(DX_ATTR_DINPUT);
    const bool rawinput_on = channelEnabled(DX_ATTR_RAWINPUT);
    {
        std::lock_guard<std::mutex> state_lock(g_stateMutex);
        // GetKeyState / GetAsyncKeyState 的状态镜像不属于三通道之一，始终维护。
        m_vkState[vk] = value;
        // DirectInput 键盘数组使用 DIK/扫描码下标，不能直接拿 VK 当下标。
        if (dik != 0 && dinput_on)
            m_keyboardState[dik] = value;
    }
    if (dik == 0 || (!dinput_on && !rawinput_on))
        return;

    std::lock_guard<std::mutex> lock(g_eventMutex);
    if (dinput_on)
        push_dinput_event(g_keyboardEvents, dik, key_data(down));
    if (rawinput_on)
        push_raw_event(make_raw_keyboard(vk, down));
}

bool InputHook::isKeyDown(int vk) {
    // 与写侧（updateKey/button 状态镜像更新）互斥，防读到半更新字节。
    std::lock_guard<std::mutex> lock(g_stateMutex);
    return 0 <= vk && vk < 256 && (m_vkState[vk] & 0x80);
}

void InputHook::updateCursor(HCURSOR cursor, bool visible) {
    m_cursor = cursor;
    m_cursorVisible = visible;

    CursorShapeInfo info;
    if (cursor && cursor_shape::FromCursor(cursor, visible, info)) {
        m_cursorHash = info.hash;
        m_cursorMeta = cursor_shape::PackMeta(info, true);
        return;
    }

    // SetCursor(NULL) 表示目标隐藏系统光标，这是一个有效状态。
    info.visible = false;
    m_cursorHash = 0;
    m_cursorMeta = cursor_shape::PackMeta(info, cursor == nullptr);
}

unsigned long long InputHook::cursorShapeHash() {
    return m_cursorHash;
}

unsigned long long InputHook::cursorShapeMeta() {
    return m_cursorMeta;
}

namespace {

HRESULT __stdcall hkAcquire(IDirectInputDevice8W *) {
    return DI_OK;
}

HRESULT __stdcall hkPoll(IDirectInputDevice8W *) {
    return DI_OK;
}

HRESULT __stdcall hkGetDeviceState(IDirectInputDevice8W *device, DWORD size, LPVOID ptr) {
    bool is_mouse = false;
    bool is_keyboard = false;
    // HK1: 先查设备种类缓存，steady-state 从一次 COM 调用降为指针比较 + 短锁。
    const bool known_device = known_device_kind(device, is_mouse, is_keyboard);

    if (ptr && (is_keyboard || (!known_device && size == 256)) && size == 256) {
        fill_keyboard_state(ptr);
        return DI_OK;
    }
    if (ptr && (is_mouse || (!known_device && same_vtable(device, g_mouseVtablePtr))) &&
        (size == sizeof(DIMOUSESTATE) || size == sizeof(DIMOUSESTATE2))) {
        fill_mouse_state(size, ptr);
        return DI_OK;
    }

    void *raw = g_mouseGetDeviceStateRaw;
    if (same_vtable(device, g_keyboardVtablePtr) && g_keyboardGetDeviceStateRaw)
        raw = g_keyboardGetDeviceStateRaw;
    if (raw)
        return reinterpret_cast<GetDeviceStateFn>(raw)(device, size, ptr);
    return DIERR_NOTINITIALIZED;
}

HRESULT __stdcall hkGetDeviceData(IDirectInputDevice8W *device, DWORD object_size, LPDIDEVICEOBJECTDATA data,
                                  LPDWORD count, DWORD flags) {
    bool is_mouse = false;
    bool is_keyboard = false;
    // HK1: 先查设备种类缓存（同 hkGetDeviceState）。
    const bool known_device = known_device_kind(device, is_mouse, is_keyboard);
    if (is_keyboard)
        return read_dinput_events(g_keyboardEvents, object_size, data, count, flags);
    if (is_mouse)
        return read_dinput_events(g_mouseEvents, object_size, data, count, flags);
    if (!known_device && same_vtable(device, g_keyboardVtablePtr))
        return read_dinput_events(g_keyboardEvents, object_size, data, count, flags);
    if (!known_device && same_vtable(device, g_mouseVtablePtr))
        return read_dinput_events(g_mouseEvents, object_size, data, count, flags);

    void *raw = g_mouseGetDeviceDataRaw;
    if (same_vtable(device, g_keyboardVtablePtr) && g_keyboardGetDeviceDataRaw)
        raw = g_keyboardGetDeviceDataRaw;
    if (raw)
        return reinterpret_cast<GetDeviceDataFn>(raw)(device, object_size, data, count, flags);
    return DIERR_NOTINITIALIZED;
}

// HK6: GetKeyState / GetAsyncKeyState 两 detour 的公共体（原实现逐行相同，仅 raw 指针不同）：
// 未锁定的键透传真实 API，锁定的键以脚本状态镜像覆盖高位。
SHORT key_state_with_mirror(void *raw_fn, int vk) {
    SHORT original = 0;
    if (!virtual_key_locked(vk) && raw_fn)
        original = reinterpret_cast<GetKeyStateFn>(raw_fn)(vk);
    if (InputHook::isKeyDown(vk))
        return static_cast<SHORT>(original | 0x8000);
    return original;
}

SHORT WINAPI hkGetKeyState(int vk) {
    return key_state_with_mirror(g_getKeyStateRaw, vk);
}

SHORT WINAPI hkGetAsyncKeyState(int vk) {
    return key_state_with_mirror(g_getAsyncKeyStateRaw, vk);
}

BOOL WINAPI hkGetKeyboardState(PBYTE key_state) {
    if (!key_state)
        return FALSE;

    BOOL ret = TRUE;
    if (g_getKeyboardStateRaw)
        ret = reinterpret_cast<GetKeyboardStateFn>(g_getKeyboardStateRaw)(key_state);
    else
        memset(key_state, 0, 256);

    {
        // 与写侧状态镜像更新互斥，防读到半更新字节。
        std::lock_guard<std::mutex> lock(g_stateMutex);
        for (int i = 0; i < 256; ++i) {
            if (virtual_key_locked(i))
                key_state[i] &= 0x7F;
            if (InputHook::m_vkState[i] & 0x80)
                key_state[i] |= 0x80;
        }
    }
    return ret;
}

HCURSOR WINAPI hkSetCursor(HCURSOR cursor) {
    HCURSOR ret = nullptr;
    if (g_setCursorRaw)
        ret = reinterpret_cast<SetCursorFn>(g_setCursorRaw)(cursor);

    InputHook::updateCursor(cursor, cursor != nullptr);
    return ret;
}

UINT WINAPI hkGetRawInputData(HRAWINPUT raw_input, UINT command, LPVOID data, PUINT size, UINT header_size) {
    if (fake_raw_handle(raw_input)) {
        if (header_size != sizeof(RAWINPUTHEADER))
            return static_cast<UINT>(-1);

        std::lock_guard<std::mutex> lock(g_eventMutex);
        // 这是脚本自己压进来的 Raw Input，锁定外部输入时也要放行。
        auto it = find_raw_event(raw_input);
        if (it == g_rawEvents.end())
            return static_cast<UINT>(-1);

        const UINT ret = write_raw_input(it->second, command, data, size);
        if (ret != static_cast<UINT>(-1) && command == RID_INPUT && data)
            g_rawEvents.erase(it);
        return ret;
    }

    if (real_raw_input_locked(raw_input))
        return blocked_raw_input_data(data, size);

    if (g_getRawInputDataRaw)
        return reinterpret_cast<GetRawInputDataFn>(g_getRawInputDataRaw)(raw_input, command, data, size, header_size);
    return static_cast<UINT>(-1);
}

UINT WINAPI hkGetRawInputBuffer(PRAWINPUT data, PUINT size, UINT header_size) {
    if (!size || header_size != sizeof(RAWINPUTHEADER))
        return static_cast<UINT>(-1);

    std::lock_guard<std::mutex> lock(g_eventMutex);
    const UINT available = static_cast<UINT>(g_rawEvents.size());
    if (!data) {
        if (available > 0) {
            set_out(size, sizeof(RAWINPUT));
            return 0;
        }
        if (InputHook::mouseLocked() && InputHook::keyboardLocked())
            return empty_raw_input(size);
        if (g_getRawInputBufferRaw)
            return reinterpret_cast<GetRawInputBufferFn>(g_getRawInputBufferRaw)(data, size, header_size);
        set_out(size, 0);
        return 0;
    }

    const UINT capacity = *size / sizeof(RAWINPUT);
    const UINT copied = (std::min)(capacity, available);
    for (UINT i = 0; i < copied; ++i) {
        data[i] = g_rawEvents[i].second;
    }
    for (UINT i = 0; i < copied; ++i) {
        g_rawEvents.pop_front();
    }
    set_out(size, copied * sizeof(RAWINPUT));

    if (copied > 0 || !g_getRawInputBufferRaw)
        return copied;
    if (has_input_lock())
        return read_filtered_raw_input_buffer(data, size, header_size);
    return reinterpret_cast<GetRawInputBufferFn>(g_getRawInputBufferRaw)(data, size, header_size);
}

BOOL WINAPI hkRegisterRawInputDevices(PCRAWINPUTDEVICE devices, UINT count, UINT size) {
    if (!devices || size != sizeof(RAWINPUTDEVICE))
        return FALSE;

    bool handled = false;
    {
        std::lock_guard<std::mutex> lock(g_eventMutex);
        for (UINT i = 0; i < count; ++i) {
            const RAWINPUTDEVICE &device = devices[i];
            if (raw_usage_is_mouse(device)) {
                handled = true;
                g_rawMouseRegistered = (device.dwFlags & RIDEV_REMOVE) == 0;
                g_registeredMouse = make_registered_device(kHidUsageMouse, device.hwndTarget);
                g_registeredMouse.dwFlags = device.dwFlags;
            } else if (raw_usage_is_keyboard(device)) {
                handled = true;
                g_rawKeyboardRegistered = (device.dwFlags & RIDEV_REMOVE) == 0;
                g_registeredKeyboard = make_registered_device(kHidUsageKeyboard, device.hwndTarget);
                g_registeredKeyboard.dwFlags = device.dwFlags;
            }
        }
    }

    BOOL ret = FALSE;
    if (g_registerRawInputDevicesRaw)
        ret = reinterpret_cast<RegisterRawInputDevicesFn>(g_registerRawInputDevicesRaw)(devices, count, size);
    return ret || handled;
}

UINT WINAPI hkGetRawInputDeviceInfoW(HANDLE device, UINT command, LPVOID data, PUINT size) {
    if (fake_raw_device(device))
        return write_fake_raw_device_info_w(device, command, data, size);
    if (g_getRawInputDeviceInfoWRaw)
        return reinterpret_cast<GetRawInputDeviceInfoWFn>(g_getRawInputDeviceInfoWRaw)(device, command, data, size);
    return static_cast<UINT>(-1);
}

UINT WINAPI hkGetRawInputDeviceInfoA(HANDLE device, UINT command, LPVOID data, PUINT size) {
    if (fake_raw_device(device))
        return write_fake_raw_device_info_a(device, command, data, size);
    if (g_getRawInputDeviceInfoARaw)
        return reinterpret_cast<GetRawInputDeviceInfoAFn>(g_getRawInputDeviceInfoARaw)(device, command, data, size);
    return static_cast<UINT>(-1);
}

UINT WINAPI hkGetRawInputDeviceList(PRAWINPUTDEVICELIST devices, PUINT count, UINT size) {
    if (count && size == sizeof(RAWINPUTDEVICELIST))
        return append_fake_raw_device_list(devices, count, size);

    if (g_getRawInputDeviceListRaw)
        return reinterpret_cast<GetRawInputDeviceListFn>(g_getRawInputDeviceListRaw)(devices, count, size);
    return static_cast<UINT>(-1);
}

UINT WINAPI hkGetRegisteredRawInputDevices(PRAWINPUTDEVICE devices, PUINT count, UINT size) {
    {
        std::lock_guard<std::mutex> lock(g_eventMutex);
        if (write_registered_raw_devices(devices, count, size) != static_cast<UINT>(-1))
            return devices ? *count : 0;
    }
    if (g_getRegisteredRawInputDevicesRaw)
        return reinterpret_cast<GetRegisteredRawInputDevicesFn>(g_getRegisteredRawInputDevicesRaw)(devices, count, size);
    return static_cast<UINT>(-1);
}

LRESULT CALLBACK opWndProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case OP_WM_MOUSEMOVE:
        InputHook::moveTo(lparam);
        dispatch_window_message(hwnd, WM_MOUSEMOVE, wparam, lparam);
        return 1;
    case OP_WM_LBUTTONDOWN:
        InputHook::button(lparam, 0, true);
        dispatch_window_message(hwnd, WM_LBUTTONDOWN, wparam ? wparam : MK_LBUTTON, lparam);
        return 1;
    case OP_WM_LBUTTONDBLCLK:
        InputHook::button(lparam, 0, true);
        dispatch_window_message(hwnd, WM_LBUTTONDBLCLK, wparam ? wparam : MK_LBUTTON, lparam);
        return 1;
    case OP_WM_LBUTTONUP:
        InputHook::button(lparam, 0, false);
        dispatch_window_message(hwnd, WM_LBUTTONUP, wparam, lparam);
        return 1;
    case OP_WM_MBUTTONDOWN:
        InputHook::button(lparam, 1, true);
        dispatch_window_message(hwnd, WM_MBUTTONDOWN, wparam ? wparam : MK_MBUTTON, lparam);
        return 1;
    case OP_WM_MBUTTONDBLCLK:
        InputHook::button(lparam, 1, true);
        dispatch_window_message(hwnd, WM_MBUTTONDBLCLK, wparam ? wparam : MK_MBUTTON, lparam);
        return 1;
    case OP_WM_MBUTTONUP:
        InputHook::button(lparam, 1, false);
        dispatch_window_message(hwnd, WM_MBUTTONUP, wparam, lparam);
        return 1;
    case OP_WM_RBUTTONDOWN:
        InputHook::button(lparam, 2, true);
        dispatch_window_message(hwnd, WM_RBUTTONDOWN, wparam ? wparam : MK_RBUTTON, lparam);
        return 1;
    case OP_WM_RBUTTONDBLCLK:
        InputHook::button(lparam, 2, true);
        dispatch_window_message(hwnd, WM_RBUTTONDBLCLK, wparam ? wparam : MK_RBUTTON, lparam);
        return 1;
    case OP_WM_RBUTTONUP:
        InputHook::button(lparam, 2, false);
        dispatch_window_message(hwnd, WM_RBUTTONUP, wparam, lparam);
        return 1;
    case OP_WM_XBUTTONDOWN: {
        const WORD xbutton = HIWORD(wparam);
        const int key = xbutton == XBUTTON1 ? 3 : 4;
        InputHook::button(lparam, key, true);
        dispatch_window_message(hwnd, WM_XBUTTONDOWN, wparam, lparam);
        return 1;
    }
    case OP_WM_XBUTTONDBLCLK: {
        const WORD xbutton = HIWORD(wparam);
        const int key = xbutton == XBUTTON1 ? 3 : 4;
        InputHook::button(lparam, key, true);
        dispatch_window_message(hwnd, WM_XBUTTONDBLCLK, wparam, lparam);
        return 1;
    }
    case OP_WM_XBUTTONUP: {
        const WORD xbutton = HIWORD(wparam);
        const int key = xbutton == XBUTTON1 ? 3 : 4;
        InputHook::button(lparam, key, false);
        dispatch_window_message(hwnd, WM_XBUTTONUP, wparam, lparam);
        return 1;
    }
    case OP_WM_MOUSEWHEEL:
        InputHook::updateWheel(wparam, lparam, false);
        dispatch_window_message(hwnd, WM_MOUSEWHEEL, wparam, client_to_screen_lparam(hwnd, lparam));
        return 1;
    case OP_WM_MOUSEHWHEEL:
        InputHook::updateWheel(wparam, lparam, true);
        dispatch_window_message(hwnd, WM_MOUSEHWHEEL, wparam, client_to_screen_lparam(hwnd, lparam));
        return 1;
    case OP_WM_KEYDOWN:
        InputHook::updateKey(wparam, true);
        dispatch_window_message(hwnd, WM_KEYDOWN, wparam, lparam ? lparam : make_key_lparam(wparam, false));
        return 1;
    case OP_WM_KEYUP:
        InputHook::updateKey(wparam, false);
        dispatch_window_message(hwnd, WM_KEYUP, wparam, lparam ? lparam : make_key_lparam(wparam, true));
        return 1;
    case OP_WM_CHAR:
        // 文本投递不受 WINDOWMSG 通道开关约束：该开关只约束鼠标/键盘事件的窗口
        // 消息镜像；WM_CHAR 是向 GDI/Qt 类目标输入文本的唯一载体，关掉窗口消息通道
        // 不应让 KeyPressStr 静默失效（dinput 类游戏目标会忽略 WM_CHAR，无害）。
        if (g_rawWindowProc)
            ::CallWindowProc(g_rawWindowProc, hwnd, WM_CHAR, wparam, lparam ? lparam : 1);
        return 1;
    }

    // 只拦外部输入。OP_WM_* 是脚本自己发来的消息，上面的分支已经放行。
    if ((InputHook::mouseLocked() && mouse_window_message(message)) ||
        (InputHook::keyboardLocked() && keyboard_window_message(message))) {
        return 1;
    }

    // 窗口假激活（2026-12-09，对应 dx.public.fake.window.min）。
    // 目标程序常靠这几个信号判断"我在后台/被最小化"从而停渲染、停音频：
    //   - WM_SIZE(SIZE_MINIMIZED)：最小化通知，直接吞掉（不能让 wndproc 看到）。
    //   - WM_ACTIVATE / WM_ACTIVATEAPP / WM_NCACTIVATE 的失活分支：改写成激活态再转发。
    // 只改写转发给原 wndproc 的参数，不改真实窗口状态 —— 真实最小化/失活照旧，
    // 但目标程序自认为一直在前台。判定逻辑在 decideFakeActive，这里只做派发。
    if (InputHook::fakeActive()) {
        const FakeActiveDecision decision = decideFakeActive(true, message, wparam, lparam);
        if (decision.action == FakeActiveAction::Swallow)
            return 0;
        if (decision.action == FakeActiveAction::ForceActive)
            return ::CallWindowProc(g_rawWindowProc, hwnd, message, decision.wparam, lparam);
    }

    return ::CallWindowProc(g_rawWindowProc, hwnd, message, wparam, lparam);
}

} // namespace

} // namespace op::hook
