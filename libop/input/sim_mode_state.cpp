// 模拟方式/指针精确的**进程级状态**（批 B 2026-12-10）。
//
// 为什么单独成文件：WinMouse.cpp 的消息级分支要问 op::internal::sim_message_mode()，
// 而 WinMouse.cpp 被直接编进 tests 目标（op_com 是 SHARED，只导出 op.def 符号，
// 内部 C++ 类链不进去）。若这两样状态住在 OpInput.cpp 里，测试目标就得把整个
// Op 运行时拉进来——不现实，结果是 LNK2019。拆到本文件后库与测试共用同一份实现，
// 不存在第二份开关（"设了模式却不生效"最容易出在这种双份状态上）。

#include "../op/OpResult.h"

#include <Windows.h>
#include <cstdio>
#include <cstdlib>

#include <atomic>
#include <mutex>

namespace {

// 「消息级」模拟开关。true 时 WinMouse 走 PostMessage 而不是 SendInput：
// 目标窗口能收到 WM_MOUSEMOVE/WM_LBUTTONDOWN 等消息（后台自动化），
// 但**不会**移动真实光标，也不会触发全局钩子链。未绑定窗口时消息无处可发，
// 各入口自行退化为硬件级。
//
// 跨模块共享（2026-12-12 x86 踩坑）：本文件在 exe 与各 DLL 里各编一份，
// `std::atomic<bool>` 是各自独立的全局变量。`OpSetSimMode` 从 exe 调用、
// `WinMouse::MoveTo` 在 DLL 里读，两边读到的是不同值 → IN_WINDOWS 路径失效、
// SendInput 返回 0。这里用命名共享内存做单一事实来源。
struct SharedSimSlot {
    unsigned long magic;
    // 0 = off, 1 = on. 用 volatile 确保编译器不做寄存器缓存优化。
    volatile unsigned long sim_on;
};

constexpr unsigned long kSimMagic = 0x53494D4Du; // 'SIMD'

SharedSimSlot *shared_sim_slot() {
    static SharedSimSlot *cached = nullptr;
    if (cached)
        return cached;
    const wchar_t name[] = L"Local\\op_sim_message_mode";
    HANDLE map = ::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(SharedSimSlot), name);
    if (!map)
        return nullptr;
    auto *view = static_cast<SharedSimSlot *>(::MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedSimSlot)));
    if (!view) {
        ::CloseHandle(map);
        return nullptr;
    }
    // 第一个到达的模块初始化哨兵；其余复用。
    unsigned long expected = 0;
    if (::InterlockedCompareExchange(&view->magic, kSimMagic, expected) == 0) {
        view->sim_on = 0;
    }
    // 故意不 CloseHandle(map)：句柄随进程结束回收。
    cached = view;
    return cached;
}

} // namespace

namespace op {
namespace internal {

bool sim_message_mode() {
    SharedSimSlot *slot = shared_sim_slot();
    if (!slot)
        return false;
    return slot->sim_on != 0;
}

void set_sim_message_mode(bool enabled) {
    SharedSimSlot *slot = shared_sim_slot();
    if (!slot)
        return;
    slot->sim_on = enabled ? 1 : 0;
}

// 关闭指针加速前的原始参数（EnableMouseAccuracy(1) 时保存，EnableMouseAccuracy(0) 还原）。
// 同一把锁串行化"读-保存-写"三步，避免两个线程同时首次调用时把「已加速态」当原值存下来。
struct MouseAccelSnapshot {
    std::mutex mutex;
    bool saved = false;
    int threshold1 = 6;
    int threshold2 = 10;
    int speed = 1;
};

MouseAccelSnapshot g_mouse_accel;

template <typename Fn> void with_accel_snapshot(Fn &&fn) {
    std::lock_guard<std::mutex> lock(g_mouse_accel.mutex);
    fn(g_mouse_accel);
}

long disable_mouse_acceleration() {
    long ret = 0;
    with_accel_snapshot([&](MouseAccelSnapshot &snap) {
        int current_speed = 10;
        if (::SystemParametersInfoW(SPI_GETMOUSESPEED, 0, &current_speed, 0) == FALSE || current_speed <= 0)
            current_speed = 10;

        if (!snap.saved) {
            int accel[3] = {0, 0, 0};
            if (::SystemParametersInfoW(SPI_GETMOUSE, 0, accel, 0) != FALSE) {
                snap.threshold1 = accel[0];
                snap.threshold2 = accel[1];
            }
            snap.speed = current_speed;
            snap.saved = true;
        }

        // 关掉两段加速度（阈值全 0 = 指针位移与鼠标位移 1:1），速度回到中位 10。
        int off[3] = {0, 0, 0};
        if (::SystemParametersInfoW(SPI_SETMOUSE, 0, off, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE) == FALSE) {
            ret = 0;
            return;
        }
        if (::SystemParametersInfoW(SPI_SETMOUSESPEED, 0, reinterpret_cast<void *>(static_cast<INT_PTR>(10)),
                                    SPIF_UPDATEINIFILE | SPIF_SENDCHANGE) == FALSE) {
            ret = 0;
            return;
        }
        ret = 1;
    });
    return ret;
}

long restore_mouse_acceleration() {
    long ret = 0;
    with_accel_snapshot([&](MouseAccelSnapshot &snap) {
        int restore[3] = {0, 0, 0};
        if (snap.saved) {
            restore[0] = snap.threshold1;
            restore[1] = snap.threshold2;
            restore[2] = (snap.threshold1 > 0 || snap.threshold2 > 0) ? 1 : 0;
        } else {
            // 没有保存值 = 本进程没关过加速：回到系统默认阈值 6/10 + 速度 10。
            restore[0] = 6;
            restore[1] = 10;
            restore[2] = 1;
        }
        if (::SystemParametersInfoW(SPI_SETMOUSE, 0, restore, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE) == FALSE) {
            ret = 0;
            return;
        }
        const int speed = snap.saved ? snap.speed : 10;
        if (::SystemParametersInfoW(SPI_SETMOUSESPEED, 0, reinterpret_cast<void *>(static_cast<INT_PTR>(speed)),
                                    SPIF_UPDATEINIFILE | SPIF_SENDCHANGE) == FALSE) {
            ret = 0;
            return;
        }
        ret = 1;
    });
    return ret;
}

bool mouse_acceleration_snapshot(int *threshold1, int *threshold2, int *speed) {
    bool saved = false;
    with_accel_snapshot([&](MouseAccelSnapshot &snap) {
        saved = snap.saved;
        if (threshold1)
            *threshold1 = snap.threshold1;
        if (threshold2)
            *threshold2 = snap.threshold2;
        if (speed)
            *speed = snap.speed;
    });
    return saved;
}

} // namespace internal
} // namespace op
