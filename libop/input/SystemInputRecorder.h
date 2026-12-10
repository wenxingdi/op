#pragma once
#ifndef OP_INPUT_SYSTEM_INPUT_RECORDER_H_
#define OP_INPUT_SYSTEM_INPUT_RECORDER_H_

// 系统级输入采集器（真人操作录制，2026-12-10 第八批）。
//
// ## 为什么需要它
//
// 原有的录制（`op::Op::InputRecord`）钩在**输入原语后端的出口**上
// （`WinMouse::trace_*` / `KeyboardBackend::trace_*`）。它记录的是"OP 自己调用了哪些
// 输入 API"，对"录制用户手动操作"**毫无用处**——用户点鼠标时，OP 的代码根本不在
// 调用栈上，一行都录不到。
//
// 本模块补上这个缺口：用全局底层钩子（`WH_MOUSE_LL` / `WH_KEYBOARD_LL`）直接监听
// **系统级**输入，把真人操作转换成同一种 `InputEvent` 送进同一条总线。于是
// 录制/回放/主从同步的既有能力全部复用，不需要第二套时间轴。
//
// ## 两道通道（为什么是两个而不是一个）
//
// 1. **低级钩子（主通道）**：能够看到输入、也能拿到"这条输入进了谁的窗口"，
//    还能顺便看到组合键（Alt 系列）带来的系统菜单消息前的状态。缺点：
//    * 采样率受消息队列限制，实际约 100~125Hz（`LLMHF_INJECTED` 判定也在这里）；
//    * 钩子过程有超时（`LowLevelHooksTimeout`，默认 300ms），超时会被系统
//      静默摘除 —— 所以钩子过程里**绝不能做重活**，只做"取坐标 + 时间戳 + 入队"。
//
// 2. **光标轮询（补通道）**：`WH_MOUSE_LL` 只在鼠标**移动**时来消息。用户在拖动
//    滑块、画曲线这种快速连续操作时，消息队列会被连续填满，系统会合并（coalesce）
//    相邻移动消息 —— 实测快速划动时会出现 30~60px 的采样空隙，这正是"回放像折线"
//    的根源。轮询通道以固定间隔（默认 8ms）采样 `GetCursorPos`，把消息队列丢掉的
//    中间点补回来。它只在"屏幕坐标与上次记录差异超过阈值"时补点，静止时不产生噪声。
//
// ## 与 OP 自身录制的隔离
//
// 外部采集走 `emit_input_event` 的同一入口，会被同一份 `RecordBypass` 护栏挡住
// （回放产生的事件不录），也会同样经过监听回调与主从投递 —— 这是**刻意**的：
// 用户手动操作就是应当被"录下来"和"同步出去"的事件。
//
// 但有一处必须显式隔离：**钩子会看到 OP 自己注入的输入**。若不加处理，OP 一边录像
// 一边回放，或者脚本跑着的同时用户在操作，两条流会混在一起。用 `LLMHF_INJECTED`
// 标志位判定：注入事件默认**不录**（可配置打开，用于"录脚本运行时产生的事件"）。

#include "InputEvent.h"

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace op::input {

// 采集器配置。全部走位掩码与标量，便于 C API 逐步扩展而不改 ABI。
struct SystemRecordOptions {
    // 是否记录注入事件（SendInput / 消息注入产生的事件）。
    // 0 = 只录真人操作（默认）；1 = 连脚本注入的也录（用于"录脚本跑出来的轨迹"）。
    int capture_injected = 0;
    // 光标轮询周期（毫秒）。0 = 关闭轮询补点，只用钩子；<0 走默认（8ms）。
    int poll_interval_ms = -1;
    // 补点阈值（像素）：与上次记录点的距离小于它就不补，避免静止时刷点。
    int poll_min_distance = 2;
    // 是否记录按键（0 = 只录鼠标）。
    int capture_keyboard = 1;
    // 落盘路径（JSONL）。为空 = 只进总线不落盘。非空时 start 里直接打开文件，
    // 钩子线程追加写 —— 采集与落盘合成一次调用，是"录真人操作"最常用的形态。
    // 落盘与总线的 record_start 互不干扰（一个录真人、一个录 API 调用）。
    std::wstring record_path;
};

// 采集器状态快照（诊断用）。
struct SystemRecordStats {
    long events = 0;          // 已投递的事件条数
    long injected_skipped = 0; // 因是注入事件而跳过
    long poll_added = 0;      // 轮询补出来的点
    long hook_timeouts = 0;   // 钩子超时被系统摘除的次数（>0 说明该换机器/调低负载）
    long dropped = 0;         // 队列满丢弃
    int hooks_installed = 0;  // 当前实际装上的钩子数（0=鼠标 1=键盘，位或）
};

// 进程级单例（同样锚在导出函数上，理由见 InputEventBus.h 的跨 DLL 说明）。
class SystemInputRecorder;

// 取进程唯一的采集器。首次调用时创建，不装钩子。
SystemInputRecorder &shared_system_input_recorder();

class SystemInputRecorder {
  public:
    static SystemInputRecorder &instance();

    // 开始采集。返回 1 成功 / 0 失败（失败时可通过 last_error 取原因）。
    // 已在采集时返回 0 且**保持原状态不变**（与 InputRecord 的约定一致）。
    // 注意：本方法**不**负责打开录制文件 —— 采集与落盘是两件事，
    // 落盘仍由 `InputEventBus::record_start` 负责。两者可独立开关，
    // 因为有人只要"监听回调"不要"落盘"。
    long start(const SystemRecordOptions &options, long *ret);

    // 停止采集并卸钩子。返回采到的事件条数。
    long stop();

    bool running() const;
    SystemRecordStats stats() const;
    std::wstring last_error() const;
    // 当前（或最近一次）落盘路径；未落盘返回空串。
    std::wstring record_path() const;
    // 最近一次 stop() 之前的落盘路径（stop 会把它清空，但路径仍可查）。
    std::wstring last_path() const;

    // 把一条原始系统输入转换成总线事件并入队。钩子过程与轮询线程都走这里。
    // 返回 1 = 已投递；0 = 被过滤（注入/未开启/队列满）。
    //
    // 参数为什么是"原始窗口消息 + 结构体"而不是只给结构体：
    //   MSLLHOOKSTRUCT / KBDLLHOOKSTRUCT 里**没有** wparam —— 它只说"鼠标在哪、
    //   滚了多少"，不说"这是左键按下还是抬起"。那个信息在钩子过程的 wparam 里。
    //   把 wparam 一起传进来，才能区分 down/up、左右中侧键与 WM_MOUSEMOVE。
    long ingest_mouse(WPARAM msg, const MSLLHOOKSTRUCT &ms);
    long ingest_key(WPARAM msg, const KBDLLHOOKSTRUCT &kb);

  private:
    SystemInputRecorder();
    ~SystemInputRecorder();
    SystemInputRecorder(const SystemInputRecorder &) = delete;
    SystemInputRecorder &operator=(const SystemInputRecorder &) = delete;

    friend SystemInputRecorder &shared_system_input_recorder();

  public:
    // 实现细节。**必须公开**：钩子过程（自由函数 mouse_proc / keyboard_proc）
    // 和轮询线程的 lambda 都要读 options / 写统计，而它们不是成员函数，
    // 拿不到 private 区的 Impl。早期写成 private 直接编译不过（C2248）。
    // 公开一个不完整类型不泄漏任何实现细节（定义只在 .cpp 里）。
    struct Impl;

  private:
    Impl *impl_;
};

} // namespace op::input

#endif // OP_INPUT_SYSTEM_INPUT_RECORDER_H_
