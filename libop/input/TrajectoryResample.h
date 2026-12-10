#pragma once
#ifndef OP_INPUT_TRAJECTORY_RESAMPLE_H_
#define OP_INPUT_TRAJECTORY_RESAMPLE_H_

// 轨迹补点（真人操作录制，2026-12-10 第八批）。
//
// ## 为什么必须补点
//
// `WH_MOUSE_LL` 的采样率受钩子消息队列限制，实测真实用户在快速划动时
// 相邻采样点可以间隔 40~70px（Windows 会合并相邻的 WM_MOUSEMOVE）。
// 直接把这种稀疏点序列放出去，光标是**跳跃**的：轨迹变成折线，拐角处出现
// 明显的"导直线"，一眼就是机器人。
//
// 补点做两件事：
//   1. **几何插值**：在相邻采样点之间按 Catmull-Rom 样条补点。Catmull-Rom 过所有
//      控制点（与贝塞尔不同），所以补出来的曲线**必然穿过原始采样点** —— 原始
//      轨迹被完整保留，只是在中间变密了。
//   2. **时间插值**：每段按"原样条长度比例"分配时间，而不是平均分配。用户慢速
//      精调时会走得很密，快速甩动时跨度很大；平均分配会把速度曲线压平，正是
//      真伪判定的重要特征。
//
// ## 为什么是 Catmull-Rom 而不是贝塞尔
//
// 三次贝塞尔需要额外算控制点才能过中间点（通常用 Catmull-Rom 转贝塞尔，
// 多绕一步）。Catmull-Rom 直接用四个相邻采样点算出中间点，过点性天然成立，
// 且切向量由相邻点自动给出 —— 在"已知采样点、要求过点"这个场景下它就是标准解。
//
// ## 参数的选择依据（实测，见报告）
//
//   * 段数 `max_step_px = 6`：单段最多 6px 一个点。实测人眼光滑阈值约 3~8px，
//     取 6 是为了在"足够平滑"与"不把 1s 的操作撑成 5s"之间折中。
//   * 段数下限 1、上限 24：防止 2000px 的瞬时跳变被拆成 300 个点（那会把
//     一段 50ms 的操作撑成几百毫秒，节奏全错）。
//   * 关闭插值时**逐点照放**，所以"开插值 vs 不开"可以直接对拍。

#include "InputEvent.h"

#include <vector>

namespace op::input {

struct ResampleOptions {
    // 相邻两个采样点的距离超过它才补点（像素）。<=0 走默认 6。
    int max_step_px = 6;
    // 单段最多补出多少个点（含原始终点）。<=0 走默认 24。
    int max_steps = 24;
    // 单段补点的最小间隔（像素）：够近就不补，避免静止抖动补出一堆点。
    int min_step_px = 2;
    // 是否对**第一段**也用三点外推的起始切向（true 更平滑，false 更"直出"）。
    bool smooth_start = true;
};

// 把事件序列里的鼠标移动补密。规则：
//   * 连续的 MouseMove 构成一条"笔画"，笔画内的相邻点做 Catmull-Rom 插值；
//   * 遇到非移动事件（按键/滚轮）时笔画断开 —— 补点绝不能跨过一次点击，
//     否则"按下的位置"会被插到别处（点击落点必须逐像素精确，这是硬约束）；
//   * 时间按段长比例分配，保持原终点 t 不变（总时长不变）。
//
// 输入：已按 t 升序排列的事件。输出：补点后的新序列（不修改输入）。
// 关闭插值（max_step_px<=0 且 min_step_px<=0）时直接返回输入的副本。
std::vector<InputEvent> resample_trajectory(const std::vector<InputEvent> &events,
                                            const ResampleOptions &options);

} // namespace op::input

#endif // OP_INPUT_TRAJECTORY_RESAMPLE_H_
