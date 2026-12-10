#pragma once
#ifndef OP_OP_RESULT_H_
#define OP_OP_RESULT_H_

namespace op::internal {

template <typename Result, typename Value>
void set_result(Result *result, Value value) noexcept {
    if (result)
        *result = static_cast<Result>(value);
}

// SetSimMode(1) 开启的「消息级」鼠标模拟开关。定义在 input/sim_mode_state.cpp
// （进程级、跨实例共享，与大漠 SetSimMode 的语义一致：对整台机器的所有 op 实例生效）。
// 后端（WinMouse）用它决定走 SendInput 还是 PostMessage。
bool sim_message_mode();
void set_sim_message_mode(bool enabled);

// 指针加速开关的落盘状态（SystemParametersInfoW SPI_SETMOUSE / SPI_SETMOUSESPEED 是
// **全局系统设置**，不是本进程私有的 —— 所以必须能原样还原，否则调用方退出后
// 用户的鼠标手感就被永久改了）。返回 false 表示从未关过加速、没有可还原的原值。
long disable_mouse_acceleration();
long restore_mouse_acceleration();
bool mouse_acceleration_snapshot(int *threshold1, int *threshold2, int *speed);

} // namespace op::internal

#endif // OP_OP_RESULT_H_
