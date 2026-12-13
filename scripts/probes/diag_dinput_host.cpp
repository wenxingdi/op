// diag_dinput_host.cpp —— 宿主 DirectInput8 能力探针（不经 op 注入、不写注册表）。
//
// 用途：区分「本机/本会话 DirectInput8 整体不可用」与「op 的按需加载或 hook 路径有问题」。
// 背景：HookCaptureTest.BindLoadsMissingGraphicsAndInputModulesOnDemand 报
//   d3d9=true dinput8=true bind_ret=0（模块已按需加载，绑定仍失败）。注入侧实测
//   load_dinput_vtables 拿到 DirectInput8Create hr=0x80004005，随即按 P1-9 中止输入绑定。
// 判据：一个独立的普通窗口进程（真实桌面窗口 + 消息泵 + 300ms 预热）里 DI8Create 是否成功。
//   成功 -> 问题在 op 路径；失败 -> 宿主环境限制，用例应走环境门控而非断言失败。
//
// 构建（不入 CMake，仓库内其它探针同样独立编译）：
//   cl /nologo /utf-8 /EHsc probe.cpp /link dinput8.lib dxguid.lib user32.lib
// 注意 /utf-8 必须有：源码含中文注释，GBK 代码页下会把注释行与下一行合并导致声明消失。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#ifndef DIRECTINPUT_VERSION
#define DIRECTINPUT_VERSION 0x0800
#endif
#include <dinput.h>
#include <stdio.h>

static const GUID kIidDirectInput8W = {0xBF798031, 0x483A, 0x4DA2, {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
static const GUID kGuidSysMouse = {0x6F1D2B60, 0xD5A0, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID kGuidSysKeyboard = {0x6F1D2B61, 0xD5A0, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }

int main() {
    WNDCLASSEXW wc = {sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"DiagProbeWnd";
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"probe", WS_OVERLAPPEDWINDOW, 50, 50, 300, 200, nullptr,
                                nullptr, wc.hInstance, nullptr);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    printf("pid=%lu hwnd=%p desktop_window=%d\n", GetCurrentProcessId(), (void *)hwnd, hwnd != nullptr);

    // 与 op 一致：先泵 300ms 让线程完成 GUI 初始化
    MSG msg;
    DWORD t0 = GetTickCount();
    do {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(10);
    } while (GetTickCount() - t0 < 300);

    IDirectInput8W *di = nullptr;
    HRESULT hr = DirectInput8Create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, kIidDirectInput8W,
                                    reinterpret_cast<void **>(&di), nullptr);
    printf("DirectInput8Create hr=0x%08lX di=%p\n", (unsigned long)hr, (void *)di);
    if (FAILED(hr)) {
        printf("RESULT=DI8CREATE_FAILED\n");
        return 1;
    }

    IDirectInputDevice8W *mouse = nullptr, *kb = nullptr;
    HRESULT hm = di->CreateDevice(kGuidSysMouse, &mouse, nullptr);
    HRESULT hk = di->CreateDevice(kGuidSysKeyboard, &kb, nullptr);
    printf("CreateDevice SysMouse hr=0x%08lX ptr=%p | SysKeyboard hr=0x%08lX ptr=%p\n", (unsigned long)hm,
           (void *)mouse, (unsigned long)hk, (void *)kb);

    // 设备能力：有些会话下设备能创建但拿不到状态
    if (mouse) {
        mouse->SetDataFormat(&c_dfDIMouse2);
        HRESULT ha = mouse->Acquire();
        DIMOUSESTATE2 st = {};
        HRESULT hg = mouse->GetDeviceState(sizeof(st), &st);
        printf("mouse Acquire hr=0x%08lX GetDeviceState hr=0x%08lX\n", (unsigned long)ha, (unsigned long)hg);
        mouse->Release();
    }
    if (kb) {
        kb->SetDataFormat(&c_dfDIKeyboard);
        HRESULT ha = kb->Acquire();
        BYTE keys[256] = {};
        HRESULT hg = kb->GetDeviceState(sizeof(keys), keys);
        printf("kb Acquire hr=0x%08lX GetDeviceState hr=0x%08lX\n", (unsigned long)ha, (unsigned long)hg);
        kb->Release();
    }
    di->Release();
    printf("RESULT=OK\n");
    return 0;
}
