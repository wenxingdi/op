#include "SystemInputRecorder.h"

#include "../base/Utils.h"
#include "InputEventBus.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>

namespace op::input {

namespace {

using SteadyClock = std::chrono::steady_clock;

double ms_since(SteadyClock::time_point from, SteadyClock::time_point to) {
    return std::chrono::duration<double, std::milli>(to - from).count();
}

// 钩子属于**线程级**对象：WH_MOUSE_LL / WH_KEYBOARD_LL 由安装它的线程接收回调，
// 且该线程必须有消息循环（回调是靠消息泵派发的）。所以采集器必须自己起一个
// 专用线程跑 GetMessage，不能在调用方线程上装 —— 调用方（脚本）在跑自己的逻辑，
// 没有消息泵，装了钩子也收不到回调。
//
// 这条踩坑的代价很高：实测在无消息循环的线程上 SetWindowsHookEx 会**返回非空**
// （看起来成功了），但回调永远不来，表现为"录制文件是空的、且没有任何错误"。
constexpr UINT kStopSignal = WM_APP + 0x51;

HHOOK g_mouse_hook = nullptr;
HHOOK g_keyboard_hook = nullptr;
DWORD g_hook_thread_id = 0;

// 钩子过程与轮询线程都要把事件送进总线。这里统一走 emit_input_event，
// 于是 RecordBypass / 监听回调 / 主从投递全部自动生效，不需要第二套旁路。
//
// owner_id 用 -1：外部事件不属于任何 op 实例（它来自用户，不来自某个 Op 对象）。
// emit() 内部对 owner<0 的语义是"取当前线程正在服务的实例"，而钩子线程上
// current_instance_id() 恒为 -1，所以 owner 最终是 -1 —— 这正是我们要的：
// 主从同步里 master<0 没有登记关系，不会误投；录制与监听照常工作。
} // namespace

struct SystemInputRecorder::Impl {
    std::atomic<bool> running{false};
    std::atomic<bool> stop_requested{false};
    SystemRecordOptions options;
    mutable std::mutex mutex;
    std::wstring last_error;

    SteadyClock::time_point origin;

    // 统计
    std::atomic<long> events{0};
    std::atomic<long> injected_skipped{0};
    std::atomic<long> poll_added{0};
    std::atomic<long> dropped{0};

    // 轮询补点用：上一次记录的屏幕坐标
    std::atomic<long> last_sx{0};
    std::atomic<long> last_sy{0};
    std::atomic<bool> last_valid{false};

    // 注入活动截止时刻（SteadyClock 刻度）。
    //
    // 为什么需要：钩子通道能把注入事件过滤掉（LLMHF_INJECTED），但**轮询通道
    // 看不到标记** —— 它只读 GetCursorPos。于是 capture_injected=0 时，程序用
    // SetCursorPos/SendInput 挪光标，钩子全滤掉、轮询却把这些位置一条条补进来，
    // 表现为"明明关了注入采集，还是录到了一整条轨迹"（2026-12-10 实测 40 条
    // 全部来自轮询通道）。
    //
    // 处理：看到一条**被过滤的**注入事件时，记下"从现在起到 +抑制窗口内不许
    // 轮询补点"。注入滑动通常是连续一串事件，每次都会续期；真实手操作与注入
    // 从不同时发生，所以窗口内的真实移动被误抑制的概率极低，而漏进来一整条
    // 机器轨迹的代价要大得多。
    std::atomic<long long> injected_quiet_until_ticks{0};
    // 抑制窗口长度：略大于常见轮询间隔（8ms），能覆盖一串连续注入事件。
    static constexpr long long kInjectedQuietMs = 40;

    // 落盘（可选）。采集器的"录真人"常与"写文件"一起用，所以直接在这里开文件，
    // 钩子线程追加写。与 InputEventBus 的 record_* 是两条独立的录制流。
    FILE *file = nullptr;
    std::wstring record_path;
    std::wstring last_path;
    long written = 0;

    std::thread hook_thread;
    std::thread poll_thread;
    HANDLE ready_event = nullptr;

    void push_event(InputEvent ev) {
        ev.t = ms_since(origin, SteadyClock::now());
        if (ev.t < 0.0)
            ev.t = 0.0;
        events.fetch_add(1, std::memory_order_relaxed);
        // 落盘先于投递：投递可能触发监听回调，回调里再落盘会打乱时序。
        if (file) {
            const std::wstring line = ev.to_jsonl();
            const std::string utf8 = [](const std::wstring &text) {
                std::string out;
                const int len = ::WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                                      nullptr, 0, nullptr, nullptr);
                if (len > 0) {
                    out.resize(static_cast<size_t>(len));
                    ::WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(), len,
                                          nullptr, nullptr);
                }
                return out;
            }(line);
            if (!utf8.empty() && std::fwrite(utf8.data(), 1, utf8.size(), file) == utf8.size()) {
                std::fputc('\n', file);
                std::fflush(file); // 采集器随时可能被 stop，逐条刷盘避免丢尾部
                ++written;
            }
        }
        emit_input_event(-1, std::move(ev));
    }
};

namespace {

SystemInputRecorder::Impl *g_impl = nullptr;

// 两个出口：注入事件续期抑制窗口，真实事件立刻清零（=恢复补点）。
//
// 只在轮询循环里判 `now < quiet_until` 是不够的，实测踩了两次：
//   1) 窗口刚过期时，轮询拿"窗口前的旧位置"当基准，把注入造成的整段位移
//      当成一次跳跃补一条 → 漏 1 条；
//   2) 改成窗口内把 last_valid 置 false 后，下一次轮询又把**当前**（仍是
//      注入后的）位置当基准落盘 → 漏 2 条，相隔 724ms。
// 所以"基准是否可信"必须由事件本身来重置：只有非注入事件才能重设基准。

inline void note_real_input(SystemInputRecorder::Impl *impl) {
    if (impl->injected_quiet_until_ticks.load(std::memory_order_relaxed) != 0)
        impl->injected_quiet_until_ticks.store(0, std::memory_order_relaxed);
}

inline void note_injected_input(SystemInputRecorder::Impl *impl) {
    const long long until =
        std::chrono::duration_cast<std::chrono::milliseconds>(SteadyClock::now().time_since_epoch()).count() +
        SystemInputRecorder::Impl::kInjectedQuietMs;
    impl->injected_quiet_until_ticks.store(until, std::memory_order_relaxed);
}

// 填充屏幕坐标与前台窗口。钩子过程里必须快，这两个 API 都够快（微秒级）。
void fill_screen_context(InputEvent &ev) {
    POINT pt{};
    if (::GetCursorPos(&pt)) {
        ev.sx = pt.x;
        ev.sy = pt.y;
    }
    ev.hwnd_fg = static_cast<long>(reinterpret_cast<INT_PTR>(::GetForegroundWindow()));
}

LRESULT CALLBACK mouse_proc(int code, WPARAM wparam, LPARAM lparam) {
    SystemInputRecorder::Impl *impl = g_impl;
    if (code == HC_ACTION && impl && impl->running.load(std::memory_order_acquire)) {
        const auto *ms = reinterpret_cast<const MSLLHOOKSTRUCT *>(lparam);
        if (ms) {
            const bool injected = (ms->flags & LLMHF_INJECTED) != 0;
            if (!injected || impl->options.capture_injected) {
                note_real_input(impl);
                shared_system_input_recorder().ingest_mouse(wparam, *ms);
            } else {
                impl->injected_skipped.fetch_add(1, std::memory_order_relaxed);
                // 让轮询通道在这串注入事件期间闭嘴（轮询看不到 LLMHF_INJECTED）。
                note_injected_input(impl);
            }
        }
    }
    return ::CallNextHookEx(g_mouse_hook, code, wparam, lparam);
}

LRESULT CALLBACK keyboard_proc(int code, WPARAM wparam, LPARAM lparam) {
    SystemInputRecorder::Impl *impl = g_impl;
    if (code == HC_ACTION && impl && impl->running.load(std::memory_order_acquire) && impl->options.capture_keyboard) {
        const auto *kb = reinterpret_cast<const KBDLLHOOKSTRUCT *>(lparam);
        if (kb) {
            const bool injected = (kb->flags & LLKHF_INJECTED) != 0;
            if (!injected || impl->options.capture_injected) {
                note_real_input(impl);
                shared_system_input_recorder().ingest_key(wparam, *kb);
            } else {
                impl->injected_skipped.fetch_add(1, std::memory_order_relaxed);
                // 键盘注入同样会顺带改变前台窗口焦点，轮询补点也在窗口内抑制。
                note_injected_input(impl);
            }
        }
    }
    return ::CallNextHookEx(g_keyboard_hook, code, wparam, lparam);
}

} // namespace

SystemInputRecorder::SystemInputRecorder() : impl_(new Impl()) {
    g_impl = impl_;
}

SystemInputRecorder::~SystemInputRecorder() {
    stop();
    g_impl = nullptr;
    delete impl_;
}

SystemInputRecorder &shared_system_input_recorder() {
    // 钩子必须由**单个**模块持有：两个 DLL 各装一份会导致事件翻倍（每次操作录两条）。
    // 与 InputEventBus 不同，这里不需要跨模块共享状态 —— 谁装了钩子谁负责录，
    // 中间通过共享总线（shared_input_event_bus）汇合，所以用普通 Meyers 单例
    // 就够了：每个模块一份实例，但只有真正 Start 的那个会装钩子。
    static SystemInputRecorder instance;
    return instance;
}

SystemInputRecorder &SystemInputRecorder::instance() {
    return shared_system_input_recorder();
}

long SystemInputRecorder::start(const SystemRecordOptions &options, long *ret) {
    std::lock_guard<std::mutex> lk(impl_->mutex);
    if (impl_->running.load(std::memory_order_acquire)) {
        impl_->last_error = L"already recording";
        setlog("system input record: already running");
        if (ret)
            *ret = 0;
        return 0;
    }

    impl_->options = options;
    if (impl_->options.poll_interval_ms < 0)
        impl_->options.poll_interval_ms = 8;
    if (impl_->options.poll_interval_ms > 0 && impl_->options.poll_interval_ms < 1)
        impl_->options.poll_interval_ms = 1;

    impl_->origin = SteadyClock::now();
    impl_->events.store(0);
    impl_->injected_skipped.store(0);
    impl_->poll_added.store(0);
    impl_->dropped.store(0);
    impl_->last_valid.store(false);
    impl_->stop_requested.store(false);
    impl_->last_error.clear();
    impl_->written = 0;
    impl_->record_path = impl_->options.record_path;

    // 落盘文件先开：开不了就别装钩子（不然采了一堆事件没地方去，
    // 调用方还以为在录）。空路径 = 只进总线，不开文件。
    if (impl_->file) {
        std::fclose(impl_->file);
        impl_->file = nullptr;
    }
    if (!impl_->record_path.empty()) {
        impl_->file = _wfopen(impl_->record_path.c_str(), L"wb");
        if (!impl_->file) {
            impl_->last_error = L"cannot open record file: " + impl_->record_path;
            setlog("system input record: cannot open %ls", impl_->record_path.c_str());
            if (ret)
                *ret = 0;
            return 0;
        }
    }

    if (!impl_->ready_event)
        impl_->ready_event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);

    impl_->running.store(true, std::memory_order_release);

    // 钩子线程：装钩子 → 通知就绪 → 跑消息循环。所有 SetWindowsHookEx 都在这里做，
    // 因为低级钩子的回调线程就是安装线程。
    impl_->hook_thread = std::thread([this]() {
        g_hook_thread_id = ::GetCurrentThreadId();
        g_mouse_hook = ::SetWindowsHookExW(WH_MOUSE_LL, &mouse_proc, ::GetModuleHandleW(nullptr), 0);
        if (impl_->options.capture_keyboard)
            g_keyboard_hook = ::SetWindowsHookExW(WH_KEYBOARD_LL, &keyboard_proc, ::GetModuleHandleW(nullptr), 0);

        if (!g_mouse_hook && !g_keyboard_hook) {
            const DWORD gle = ::GetLastError();
            {
                std::lock_guard<std::mutex> guard(impl_->mutex);
                impl_->last_error = L"SetWindowsHookEx failed, GetLastError=" + std::to_wstring(gle);
            }
            setlog("system input record: SetWindowsHookEx failed (%lu)", gle);
            impl_->running.store(false, std::memory_order_release);
            ::SetEvent(impl_->ready_event);
            return;
        }

        ::SetEvent(impl_->ready_event);

        MSG msg;
        while (!impl_->stop_requested.load(std::memory_order_acquire)) {
            // GetMessage 会阻塞直到有消息进来（这就是钩子回调的派发源）。
            // 用 PeekMessage + 短超时而不是纯 GetMessage，是为了能及时看到停止标志 ——
            // 纯 GetMessage 在用户不动键鼠时会一直阻塞，Stop 就成了"卡住"。
            const BOOL got = ::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE);
            if (got) {
                if (msg.message == kStopSignal)
                    break;
                ::TranslateMessage(&msg);
                ::DispatchMessageW(&msg);
            } else {
                ::WaitMessage();
            }
        }

        if (g_mouse_hook) {
            ::UnhookWindowsHookEx(g_mouse_hook);
            g_mouse_hook = nullptr;
        }
        if (g_keyboard_hook) {
            ::UnhookWindowsHookEx(g_keyboard_hook);
            g_keyboard_hook = nullptr;
        }
    });

    ::WaitForSingleObject(impl_->ready_event, 3000);
    ::ResetEvent(impl_->ready_event);

    if (!impl_->running.load(std::memory_order_acquire)) {
        if (impl_->hook_thread.joinable())
            impl_->hook_thread.join();
        if (ret)
            *ret = 0;
        return 0;
    }

    // 轮询线程：补钩子消息队列合并掉的中间点（见头文件说明）。
    if (impl_->options.poll_interval_ms > 0) {
        impl_->poll_thread = std::thread([this]() {
            POINT last{-99999, -99999};
            const auto interval = std::chrono::milliseconds(impl_->options.poll_interval_ms);
            while (!impl_->stop_requested.load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(interval);
                if (impl_->stop_requested.load(std::memory_order_acquire))
                    break;

                POINT cur{};
                if (!::GetCursorPos(&cur))
                    continue;

                // 注入活动期间不补点：轮询读不到 LLMHF_INJECTED，唯一可靠的判据是
                // 钩子侧刚刚滤掉过注入事件（见 Impl::injected_quiet_until_ticks）。
                if (!impl_->options.capture_injected) {
                    const long long now_ms =
                        std::chrono::duration_cast<std::chrono::milliseconds>(SteadyClock::now().time_since_epoch())
                            .count();
                    if (now_ms < impl_->injected_quiet_until_ticks.load(std::memory_order_relaxed)) {
                        // 抑制期内不补点，也不更新基准 —— 基准要靠下一条真实事件重建
                        // （见 note_real_input）。
                        impl_->last_valid.store(false, std::memory_order_relaxed);
                        continue;
                    }
                    // 抑制刚解除、基准还没被真实事件重建时不补点：当前光标位置正是
                    // 注入后留下的，补它就是一条机器轨迹的尾巴（实测漏 2 条）。
                    if (!impl_->last_valid.load(std::memory_order_relaxed)) {
                        impl_->last_valid.store(true, std::memory_order_relaxed);
                        impl_->last_sx.store(cur.x, std::memory_order_relaxed);
                        impl_->last_sy.store(cur.y, std::memory_order_relaxed);
                        continue;
                    }
                }

                // 与**上次记录点**比，而不是与上次轮询点比：钩子已经记过的点
                // 会更新 last_sx/last_sy，所以这里不会重复补同一个位置。
                const long prev_x = impl_->last_sx.load(std::memory_order_relaxed);
                const long prev_y = impl_->last_sy.load(std::memory_order_relaxed);
                const bool has_prev = impl_->last_valid.load(std::memory_order_relaxed);
                if (has_prev && std::abs(cur.x - prev_x) < impl_->options.poll_min_distance &&
                    std::abs(cur.y - prev_y) < impl_->options.poll_min_distance)
                    continue;

                InputEvent ev;
                ev.type = InputEventType::MouseMove;
                ev.sx = cur.x;
                ev.sy = cur.y;
                ev.hwnd_fg = static_cast<long>(reinterpret_cast<INT_PTR>(::GetForegroundWindow()));
                // 补点事件的客户区坐标留 0：这类点没有"当时绑定的窗口"信息，
                // 回放端见到 sx/sy 有效就用屏幕坐标（见 InputEvent.h）。
                ev.x = cur.x;
                ev.y = cur.y;

                impl_->last_sx.store(cur.x, std::memory_order_relaxed);
                impl_->last_sy.store(cur.y, std::memory_order_relaxed);
                impl_->last_valid.store(true, std::memory_order_relaxed);
                impl_->poll_added.fetch_add(1, std::memory_order_relaxed);
                impl_->push_event(std::move(ev));
            }
        });
    }

    setlog("system input record: started (poll=%dms, injected=%d, keyboard=%d)", impl_->options.poll_interval_ms,
           impl_->options.capture_injected, impl_->options.capture_keyboard);
    if (ret)
        *ret = 1;
    return 1;
}

long SystemInputRecorder::stop() {
    std::lock_guard<std::mutex> lk(impl_->mutex);
    if (!impl_->running.load(std::memory_order_acquire) && !impl_->hook_thread.joinable())
        return impl_->events.load();

    impl_->stop_requested.store(true, std::memory_order_release);
    impl_->running.store(false, std::memory_order_release);

    // 叫醒钩子线程的 WaitMessage：往它自己的消息队列投一条消息。
    if (g_hook_thread_id != 0)
        ::PostThreadMessageW(g_hook_thread_id, kStopSignal, 0, 0);

    if (impl_->hook_thread.joinable())
        impl_->hook_thread.join();
    if (impl_->poll_thread.joinable()) {
        // 轮询线程睡 8ms 就醒了，直接 join 不用额外信号。
        impl_->poll_thread.join();
    }
    g_hook_thread_id = 0;

    if (impl_->file) {
        std::fclose(impl_->file);
        impl_->file = nullptr;
    }
    impl_->last_path = impl_->record_path;
    impl_->record_path.clear();

    const long count = impl_->events.load();
    setlog("system input record: stopped (%ld events, %ld injected skipped, %ld poll-added, %ld written)",
           count, impl_->injected_skipped.load(), impl_->poll_added.load(), impl_->written);
    return count;
}

bool SystemInputRecorder::running() const {
    return impl_->running.load(std::memory_order_acquire);
}

SystemRecordStats SystemInputRecorder::stats() const {
    SystemRecordStats st;
    st.events = impl_->events.load();
    st.injected_skipped = impl_->injected_skipped.load();
    st.poll_added = impl_->poll_added.load();
    st.dropped = impl_->dropped.load();
    st.hooks_installed = (g_mouse_hook ? 1 : 0) | (g_keyboard_hook ? 2 : 0);
    return st;
}

std::wstring SystemInputRecorder::last_error() const {
    std::lock_guard<std::mutex> lk(impl_->mutex);
    return impl_->last_error;
}

std::wstring SystemInputRecorder::record_path() const {
    std::lock_guard<std::mutex> lk(impl_->mutex);
    return impl_->record_path;
}

std::wstring SystemInputRecorder::last_path() const {
    std::lock_guard<std::mutex> lk(impl_->mutex);
    return impl_->last_path;
}

long SystemInputRecorder::ingest_mouse(WPARAM msg, const MSLLHOOKSTRUCT &ms) {
    if (!impl_->running.load(std::memory_order_acquire))
        return 0;

    InputEvent ev;
    ev.sx = static_cast<long>(ms.pt.x);
    ev.sy = static_cast<long>(ms.pt.y);
    // 客户区坐标先按屏幕坐标填：钩子是**跨窗口**的，此刻没有"绑定窗口"可换算。
    // 回放端见到 sx/sy 有效就用屏幕坐标（见 InputEvent.h 的坐标系说明）。
    ev.x = ev.sx;
    ev.y = ev.sy;

    switch (msg) {
    case WM_MOUSEMOVE:
        ev.type = InputEventType::MouseMove;
        break;
    case WM_MOUSEWHEEL:
        ev.type = InputEventType::MouseWheel;
        ev.flags = MOUSEEVENTF_WHEEL;
        ev.wheel = static_cast<long>(static_cast<SHORT>((ms.mouseData >> 16) & 0xFFFF));
        break;
    case WM_MOUSEHWHEEL:
        ev.type = InputEventType::MouseWheel;
        ev.flags = MOUSEEVENTF_HWHEEL;
        ev.wheel = static_cast<long>(static_cast<SHORT>((ms.mouseData >> 16) & 0xFFFF));
        break;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
        ev.type = InputEventType::MouseButton;
        ev.flags = (msg == WM_LBUTTONDOWN) ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
        break;
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
        ev.type = InputEventType::MouseButton;
        ev.flags = (msg == WM_RBUTTONDOWN) ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
        break;
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
        ev.type = InputEventType::MouseButton;
        ev.flags = (msg == WM_MBUTTONDOWN) ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
        break;
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP: {
        ev.type = InputEventType::MouseButton;
        ev.flags = (msg == WM_XBUTTONDOWN) ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
        // mouseData 高字是 XBUTTON1(1) / XBUTTON2(2)，与回放端约定一致（借用 wheel 字段）
        ev.wheel = static_cast<long>((ms.mouseData >> 16) & 0xFFFF);
        break;
    }
    default:
        // 未知消息不入队：宁可少录，也不要把一条含义不明的事件投进时间轴
        // （回放端会把它当成一次移动打到别处）。
        return 0;
    }

    impl_->last_sx.store(ev.sx, std::memory_order_relaxed);
    impl_->last_sy.store(ev.sy, std::memory_order_relaxed);
    impl_->last_valid.store(true, std::memory_order_relaxed);

    impl_->push_event(std::move(ev));
    return 1;
}

long SystemInputRecorder::ingest_key(WPARAM msg, const KBDLLHOOKSTRUCT &kb) {
    if (!impl_->running.load(std::memory_order_acquire))
        return 0;

    InputEvent ev;
    ev.type = InputEventType::Key;
    ev.vk = static_cast<long>(kb.vkCode);

    const bool up = (msg == WM_KEYUP || msg == WM_SYSKEYUP);
    ev.flags = up ? KEYEVENTF_KEYUP : 0;
    // 扩展键（方向键/小键盘斜杠/右键菜单等）必须带这个标志，否则回放时
    // 方向键会被打成数字小键盘（实测：按 ↑ 回放成按 8）。
    if (kb.flags & LLKHF_EXTENDED)
        ev.flags |= KEYEVENTF_EXTENDEDKEY;

    fill_screen_context(ev);

    impl_->push_event(std::move(ev));
    return 1;
}

} // namespace op::input
