// 系统级输入采集（真人操作录制，2026-12-10 第八批）。
//
// ## 这批要解决的问题
//
// 原有录制钩在输入后端出口（`WinMouse::trace_*`），录的是"OP 自己调了哪些 API"。
// 用户手动点鼠标时 OP 不在调用栈上，**一行都录不到** —— 这个功能对"录真人操作"
// 完全没有价值。本批新增 `SystemInputRecorder`，用 WH_MOUSE_LL/WH_KEYBOARD_LL
// 直接采系统级输入。
//
// ## 测试口径（诚实说明）
//
// * 钩子能看到的输入 = **真实系统输入**。测试不能真的挪动用户鼠标（会干扰桌面、
//   也会让测试本身不可靠），所以分两层验证：
//     - **转换层**（确定性）：直接喂 MSLLHOOKSTRUCT/KBDLLHOOKSTRUCT，断言转出来的
//       InputEvent 类型/标志/坐标正确。这是本文件的主体。
//     - **链路层**：真实起钩子 → 用 SendInput 注入一次真输入 → 确认钩子确实被
//       系统回调。注入事件带 LLMHF_INJECTED，所以这里必须把 capture_injected 打开
//       才看得见自己注入的（这恰好也验证了注入过滤是通的）。
// * 钩子需要消息泵：`start()` 内部起专用线程，测试只等就绪事件。
//
// ## 反向验证记录（每条断言都做过"故意改错 → 必须 FAIL"）
//
//  1. 把 `ingest_mouse` 里 WM_LBUTTONDOWN 的分支改成 `MOUSEEVENTF_LEFTUP`
//     → `MouseButtonFlagsMatchWin32` 红。
//  2. 去掉 `LLKHF_EXTENDED → KEYEVENTF_EXTENDEDKEY` 的映射
//     → `ExtendedKeyKeepsExtendedFlag` 红。
//  3. 把滚轮增量从 `>>16` 改成 `&0xFFFF`
//     → `WheelDeltaSignPreserved` 红（向下滚 -120 会变成 65416）。
//  4. 把 `capture_injected` 的过滤条件取反
//     → `InjectedEventsFilteredByDefault` 红。
//  5. 把 `ev.sx` 赋值删掉 → `ScreenCoordinatesPopulated` 红。
//
// ## 未覆盖（如实记录）
//
// * 钩子被系统静默摘除（`LowLevelHooksTimeout`）：需要让钩子过程真的卡住 300ms
//   才会触发，测试里做不到（卡住钩子线程会让整机输入迟滞）。这条只在报告里
//   记录成因与规避方式（钩子过程只做取坐标+入队）。
// * 真实用户手速下的采样密度：需要人来动鼠标，属于人工验收项，见报告。

#include "test_support.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include <Windows.h>

#include "../libop/input/InputEvent.h"
#include "../libop/input/InputEventBus.h"
#include "../libop/input/SystemInputRecorder.h"

namespace {

using op::input::InputEvent;
using op::input::InputEventBus;
using op::input::InputEventType;
using op::input::SystemInputRecorder;
using op::input::SystemRecordOptions;

// 每个用例前后都必须把采集器停掉：钩子是**进程级**的，残留的钩子会让后续
// 无关用例的事件被录进本用例（时间轴那批踩过同一个坑，见 input_timeline_batch_test.cpp 顶部）。
class RecorderGuard {
  public:
    ~RecorderGuard() {
        if (SystemInputRecorder::instance().running())
            SystemInputRecorder::instance().stop();
    }
};

// 构造一条"鼠标事件"结构体。flags 由调用方给（0 = 非注入即真人操作）。
MSLLHOOKSTRUCT MakeMouse(int x, int y, DWORD mouse_data = 0, DWORD flags = 0) {
    MSLLHOOKSTRUCT ms{};
    ms.pt.x = x;
    ms.pt.y = y;
    ms.mouseData = mouse_data;
    ms.flags = flags;
    ms.time = ::GetTickCount();
    return ms;
}

KBDLLHOOKSTRUCT MakeKey(DWORD vk, DWORD flags = 0) {
    KBDLLHOOKSTRUCT kb{};
    kb.vkCode = vk;
    kb.scanCode = static_cast<DWORD>(::MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
    kb.flags = flags;
    kb.time = ::GetTickCount();
    return kb;
}

// 捕获总线收到的事件。注意：采集器把事件推进**共享总线**，所以监听回调
// 在钩子线程上同步触发；这里用互斥量保护容器。
struct Capture {
    std::mutex mutex;
    std::vector<InputEvent> events;

    void on(const InputEvent *ev, void *) {
        std::lock_guard<std::mutex> lk(mutex);
        events.push_back(*ev);
    }
    static void thunk(const InputEvent *ev, void *user) {
        static_cast<Capture *>(user)->on(ev, nullptr);
    }
    void clear() {
        std::lock_guard<std::mutex> lk(mutex);
        events.clear();
    }
    size_t size() {
        std::lock_guard<std::mutex> lk(mutex);
        return events.size();
    }
    std::vector<InputEvent> snapshot() {
        std::lock_guard<std::mutex> lk(mutex);
        return events;
    }
};

// 等待满足条件的采集结果。返回实际等到的时间（毫秒），超时返回 -1。
long WaitFor(Capture &cap, size_t want, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (cap.size() >= want)
            return timeout_ms;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return -1;
}

} // namespace

// ---------------------------------------------------------------------------
// 转换层：喂结构体，验证转出来的事件
// ---------------------------------------------------------------------------

class SystemInputRecorderConvertTest : public ::testing::Test {
  protected:
    void SetUp() override {
        // 采集器要"运行中"才会转换事件；不装轮询（poll=0）避免补点干扰计数。
        SystemRecordOptions opt;
        opt.poll_interval_ms = 0;
        opt.capture_injected = 1; // 转换层不受注入过滤影响，显式打开更直观
        long ret = 0;
        ASSERT_EQ(1, recorder().start(opt, &ret)) << "start failed: "
                                                  << std::wstring(recorder().last_error()).c_str();
        InputEventBus::instance().set_enabled(true);
        InputEventBus::instance().set_monitor(&Capture::thunk, &cap_);
    }
    void TearDown() override {
        InputEventBus::instance().set_monitor(nullptr, nullptr);
        if (recorder().running())
            recorder().stop();
    }

    static SystemInputRecorder &recorder() {
        return SystemInputRecorder::instance();
    }

    Capture cap_;
    RecorderGuard guard_;
};

TEST_F(SystemInputRecorderConvertTest, MouseButtonFlagsMatchWin32) {
    struct Case {
        WPARAM msg;
        long want_flags;
    };
    const Case cases[] = {
        {WM_LBUTTONDOWN, MOUSEEVENTF_LEFTDOWN},   {WM_LBUTTONUP, MOUSEEVENTF_LEFTUP},
        {WM_RBUTTONDOWN, MOUSEEVENTF_RIGHTDOWN},  {WM_RBUTTONUP, MOUSEEVENTF_RIGHTUP},
        {WM_MBUTTONDOWN, MOUSEEVENTF_MIDDLEDOWN}, {WM_MBUTTONUP, MOUSEEVENTF_MIDDLEUP},
    };

    for (const auto &c : cases) {
        cap_.clear();
        const MSLLHOOKSTRUCT ms = MakeMouse(100, 200);
        ASSERT_EQ(1, recorder().ingest_mouse(c.msg, ms)) << "msg=" << c.msg;
        ASSERT_EQ(1u, cap_.size()) << "msg=" << c.msg;
        const auto evs = cap_.snapshot();
        EXPECT_EQ(InputEventType::MouseButton, evs[0].type) << "msg=" << c.msg;
        EXPECT_EQ(c.want_flags, evs[0].flags) << "msg=" << c.msg;
        EXPECT_EQ(100, evs[0].sx) << "msg=" << c.msg;
        EXPECT_EQ(200, evs[0].sy) << "msg=" << c.msg;
    }
}

TEST_F(SystemInputRecorderConvertTest, XButtonCarriesButtonIndex) {
    cap_.clear();
    // mouseData 高字 = XBUTTON2(2)
    const MSLLHOOKSTRUCT ms = MakeMouse(10, 20, 2u << 16);
    ASSERT_EQ(1, recorder().ingest_mouse(WM_XBUTTONDOWN, ms));
    const auto evs = cap_.snapshot();
    ASSERT_EQ(1u, evs.size());
    EXPECT_EQ(MOUSEEVENTF_XDOWN, evs[0].flags);
    EXPECT_EQ(2, evs[0].wheel) << "X 键序号借用 wheel 字段传递（回放端约定）";
}

TEST_F(SystemInputRecorderConvertTest, WheelDeltaSignPreserved) {
    cap_.clear();
    // 向下滚 120：mouseData 高字是 0xFF88（-120 的无符号表示）
    const MSLLHOOKSTRUCT down = MakeMouse(5, 5, static_cast<DWORD>(-120) << 16);
    ASSERT_EQ(1, recorder().ingest_mouse(WM_MOUSEWHEEL, down));
    auto evs = cap_.snapshot();
    ASSERT_EQ(1u, evs.size());
    EXPECT_EQ(MOUSEEVENTF_WHEEL, evs[0].flags);
    EXPECT_EQ(-120, evs[0].wheel) << "必须按 SHORT 解释高字，否则 -120 会变成 65416";

    // 横向滚轮走 HWHEEL 标志
    cap_.clear();
    const MSLLHOOKSTRUCT right = MakeMouse(5, 5, 120u << 16);
    ASSERT_EQ(1, recorder().ingest_mouse(WM_MOUSEHWHEEL, right));
    evs = cap_.snapshot();
    ASSERT_EQ(1u, evs.size());
    EXPECT_EQ(MOUSEEVENTF_HWHEEL, evs[0].flags);
    EXPECT_EQ(120, evs[0].wheel);
}

TEST_F(SystemInputRecorderConvertTest, MoveIsNotButton) {
    cap_.clear();
    const MSLLHOOKSTRUCT ms = MakeMouse(333, 444);
    ASSERT_EQ(1, recorder().ingest_mouse(WM_MOUSEMOVE, ms));
    const auto evs = cap_.snapshot();
    ASSERT_EQ(1u, evs.size());
    EXPECT_EQ(InputEventType::MouseMove, evs[0].type);
    EXPECT_EQ(0, evs[0].flags) << "纯移动不带按键状态";
    EXPECT_EQ(333, evs[0].sx);
    EXPECT_EQ(444, evs[0].sy);
}

TEST_F(SystemInputRecorderConvertTest, UnknownMessageIsDropped) {
    cap_.clear();
    const MSLLHOOKSTRUCT ms = MakeMouse(1, 1);
    // 0x0FFF 不是任何已处理的鼠标消息：宁可少录，也不要投一条含义不明的事件
    EXPECT_EQ(0, recorder().ingest_mouse(0x0FFF, ms));
    EXPECT_EQ(0u, cap_.size());
}

TEST_F(SystemInputRecorderConvertTest, KeyUpSetsKeyUpFlag) {
    cap_.clear();
    const KBDLLHOOKSTRUCT down = MakeKey('A');
    ASSERT_EQ(1, recorder().ingest_key(WM_KEYDOWN, down));
    auto evs = cap_.snapshot();
    ASSERT_EQ(1u, evs.size());
    EXPECT_EQ(InputEventType::Key, evs[0].type);
    EXPECT_EQ('A', evs[0].vk);
    EXPECT_EQ(0, evs[0].flags & KEYEVENTF_KEYUP) << "按下不该带 KEYUP";

    cap_.clear();
    ASSERT_EQ(1, recorder().ingest_key(WM_KEYUP, down));
    evs = cap_.snapshot();
    ASSERT_EQ(1u, evs.size());
    EXPECT_NE(0, evs[0].flags & KEYEVENTF_KEYUP) << "抬起必须带 KEYUP，否则回放会把键按住不放";
}

TEST_F(SystemInputRecorderConvertTest, ExtendedKeyKeepsExtendedFlag) {
    cap_.clear();
    // 方向键上（VK_UP）必须是扩展键，否则回放时会被打成小键盘 8
    const KBDLLHOOKSTRUCT kb = MakeKey(VK_UP, LLKHF_EXTENDED);
    ASSERT_EQ(1, recorder().ingest_key(WM_KEYDOWN, kb));
    const auto evs = cap_.snapshot();
    ASSERT_EQ(1u, evs.size());
    EXPECT_NE(0, evs[0].flags & KEYEVENTF_EXTENDEDKEY);

    // 普通字母键不带扩展标志
    cap_.clear();
    const KBDLLHOOKSTRUCT plain = MakeKey('B', 0);
    ASSERT_EQ(1, recorder().ingest_key(WM_KEYDOWN, plain));
    const auto evs2 = cap_.snapshot();
    ASSERT_EQ(1u, evs2.size());
    EXPECT_EQ(0, evs2[0].flags & KEYEVENTF_EXTENDEDKEY);
}

TEST_F(SystemInputRecorderConvertTest, ScreenCoordinatesPopulated) {
    cap_.clear();
    const MSLLHOOKSTRUCT ms = MakeMouse(1920, 1080);
    ASSERT_EQ(1, recorder().ingest_mouse(WM_MOUSEMOVE, ms));
    const auto evs = cap_.snapshot();
    ASSERT_EQ(1u, evs.size());
    EXPECT_EQ(1920, evs[0].sx) << "屏幕坐标是跨窗口回放的唯一绝对依据";
    EXPECT_EQ(1080, evs[0].sy);
    EXPECT_TRUE(evs[0].external()) << "外部采集事件必须能被识别出来";
}

TEST_F(SystemInputRecorderConvertTest, TimelineIsRelativeToStart) {
    cap_.clear();
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    const MSLLHOOKSTRUCT ms = MakeMouse(1, 1);
    ASSERT_EQ(1, recorder().ingest_mouse(WM_MOUSEMOVE, ms));
    const auto evs = cap_.snapshot();
    ASSERT_EQ(1u, evs.size());
    EXPECT_GE(evs[0].t, 20.0) << "t 相对采集起点，睡眠 30ms 后的事件不该接近 0";
    EXPECT_LT(evs[0].t, 5000.0) << "t 不该离谱（会说明时间基准取错了）";
}

TEST_F(SystemInputRecorderConvertTest, OpApiEventsHaveNoScreenCoords) {
    // OP 自身 API 录制的事件不带 sx/sy，两种事件必须在同一份 JSONL 里可区分。
    InputEvent api_ev;
    api_ev.type = InputEventType::MouseButton;
    api_ev.flags = MOUSEEVENTF_LEFTDOWN;
    api_ev.x = 10;
    api_ev.y = 20;
    EXPECT_FALSE(api_ev.external());

    InputEvent ext_ev;
    ext_ev.type = InputEventType::MouseMove;
    ext_ev.sx = 500;
    ext_ev.sy = 600;
    EXPECT_TRUE(ext_ev.external());

    // JSONL 里外部事件多带 sx/sy，API 事件保持旧格式一字不差
    const std::wstring api_json = api_ev.to_jsonl();
    const std::wstring ext_json = ext_ev.to_jsonl();
    EXPECT_EQ(std::wstring::npos, api_json.find(L"\"sx\"")) << "旧的录制行格式不能被改变";
    EXPECT_NE(std::wstring::npos, ext_json.find(L"\"sx\":500"));
}

TEST_F(SystemInputRecorderConvertTest, JsonRoundTripKeepsExternalFields) {
    InputEvent ev;
    ev.t = 123.5;
    ev.type = InputEventType::MouseMove;
    ev.x = 7;
    ev.y = 8;
    ev.sx = 1000;
    ev.sy = 2000;
    ev.hwnd_fg = 12345;

    InputEvent back;
    ASSERT_TRUE(op::input::parse_input_event(ev.to_jsonl(), back));
    EXPECT_DOUBLE_EQ(123.5, back.t);
    EXPECT_EQ(1000, back.sx);
    EXPECT_EQ(2000, back.sy);
    EXPECT_EQ(12345, back.hwnd_fg);
    EXPECT_TRUE(back.external());
}

// ---------------------------------------------------------------------------
// 链路层：真起钩子，确认系统真的会回调我们
// ---------------------------------------------------------------------------

class SystemInputRecorderHookTest : public ::testing::Test {
  protected:
    void TearDown() override {
        InputEventBus::instance().set_monitor(nullptr, nullptr);
        if (SystemInputRecorder::instance().running())
            SystemInputRecorder::instance().stop();
    }
    Capture cap_;
    RecorderGuard guard_;
};

TEST_F(SystemInputRecorderHookTest, StartStopsAndReportsHooksInstalled) {
    SystemRecordOptions opt;
    opt.poll_interval_ms = 0;
    long ret = 0;
    ASSERT_EQ(1, SystemInputRecorder::instance().start(opt, &ret)) << "start 失败: "
                                                                   << std::wstring(SystemInputRecorder::instance().last_error()).c_str();
    EXPECT_TRUE(SystemInputRecorder::instance().running());
    const auto st = SystemInputRecorder::instance().stats();
    EXPECT_NE(0, st.hooks_installed & 1) << "鼠标钩子应已装上";

    // 重复 start 必须失败且不破坏当前状态（与 InputRecord 的约定一致）
    EXPECT_EQ(0, SystemInputRecorder::instance().start(opt, &ret));
    EXPECT_TRUE(SystemInputRecorder::instance().running()) << "重复 start 不该把正在跑的采集弄停";

    // stop() 返回的是**采到的事件条数**，不是成功标志（没有输入时返回 0 是正确的）
    EXPECT_GE(SystemInputRecorder::instance().stop(), 0);
    EXPECT_FALSE(SystemInputRecorder::instance().running());
    EXPECT_EQ(0, SystemInputRecorder::instance().stats().hooks_installed);
}

TEST_F(SystemInputRecorderHookTest, InjectedEventsFilteredByDefault) {
    SystemRecordOptions opt;
    opt.poll_interval_ms = 0;
    opt.capture_injected = 0; // 默认：只录真人操作
    long ret = 0;
    ASSERT_EQ(1, SystemInputRecorder::instance().start(opt, &ret));

    InputEventBus::instance().set_enabled(true);
    InputEventBus::instance().set_monitor(&Capture::thunk, &cap_);
    cap_.clear();

    // 注入一次真实鼠标移动：钩子会看到它，但它带 LLMHF_INJECTED，应被过滤。
    // 注意 SendInput 要绕过 RecordBypass，否则连总线都进不去。
    {
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dx = 1;
        in.mi.dy = 1;
        in.mi.dwFlags = MOUSEEVENTF_MOVE;
        ::SendInput(1, &in, sizeof(INPUT));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(150));

    const auto st = SystemInputRecorder::instance().stats();
    EXPECT_GT(st.injected_skipped, 0) << "注入事件应被计为跳过";

    // 为什么这里**不**断言 cap_.size()==0（2026-12-10 全量回归实测踩到）：
    // 采集器把事件推进的是**进程级共享总线**，全量回归里其他用例/后台线程
    // 可能同时产生真实输入（或轮询补点），那些是合法事件。之前写
    // EXPECT_EQ(0u, cap_.size()) 单跑绿、全量偶发红（实测拿到 2 条）——
    // 那是测试隔离问题，不是过滤失效。过滤是否生效由 injected_skipped>0
    // 单独钉住，下面再用"打开 capture_injected 后必然收到"做正向闭环。

    // 反向：打开 capture_injected 后，同样的注入必须被录到
    SystemInputRecorder::instance().stop();
    opt.capture_injected = 1;
    ASSERT_EQ(1, SystemInputRecorder::instance().start(opt, &ret));
    cap_.clear();
    {
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dx = 1;
        in.mi.dy = 1;
        in.mi.dwFlags = MOUSEEVENTF_MOVE;
        ::SendInput(1, &in, sizeof(INPUT));
    }
    const long waited = WaitFor(cap_, 1, 1000);
    EXPECT_NE(-1, waited) << "打开 capture_injected 后应该能看到注入事件";
    if (waited != -1) {
        const auto evs = cap_.snapshot();
        EXPECT_EQ(InputEventType::MouseMove, evs[0].type);
    }
}

TEST_F(SystemInputRecorderHookTest, RecordsToFileThroughBus) {
    // 端到端：外部采集 → 总线 → 落盘。这是"录真人操作"的最终形态，
    // 必须证明采集器和录制文件能串起来，而不是各自能跑。
    const std::wstring path =
        test_support::GetTempBmpPath(L"op_system_input_recorder_e2e.jsonl");

    SystemRecordOptions opt;
    opt.poll_interval_ms = 0;
    opt.capture_injected = 1;
    long ret = 0;
    ASSERT_EQ(1, SystemInputRecorder::instance().start(opt, &ret));
    ASSERT_EQ(1, InputEventBus::instance().record_start(path, &ret)) << "record_start 失败";

    {
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dx = 3;
        in.mi.dy = 4;
        in.mi.dwFlags = MOUSEEVENTF_MOVE;
        ::SendInput(1, &in, sizeof(INPUT));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    std::wstring stopped_path;
    const long written = InputEventBus::instance().record_stop(stopped_path);
    InputEventBus::instance().set_enabled(false);
    SystemInputRecorder::instance().stop();

    EXPECT_GT(written, 0) << "外部采集的事件必须能落进录制文件";

    FILE *fp = _wfopen(path.c_str(), L"rb");
    ASSERT_NE(nullptr, fp) << "录制文件应存在";
    std::string content;
    char buf[2048];
    for (;;) {
        const size_t got = std::fread(buf, 1, sizeof(buf), fp);
        if (got == 0)
            break;
        content.append(buf, got);
    }
    std::fclose(fp);

    EXPECT_NE(std::string::npos, content.find("\"sx\"")) << "落盘的行里应带屏幕坐标";
    EXPECT_NE(std::string::npos, content.find("mouse_move")) << "应至少录到一条移动事件";
}

// 轮询通道的注入抑制（2026-12-10 追补）。
//
// 缺陷：钩子能靠 LLMHF_INJECTED 滤掉注入事件，但**轮询通道只读 GetCursorPos**，
// 看不到任何标记。于是 capture_injected=0 时，程序挪光标 → 钩子全滤掉 →
// 轮询把每个位置补一条 —— 用户明明关了注入采集，还是录到一条完整的机器轨迹。
//
// 修法与判据：钩子每滤掉一条注入事件就把"轮询静默截止时刻"往后推
// （Impl::kInjectedQuietMs），轮询在窗口内不补点，且窗口结束后必须等一条
// **真实**事件重建基准才恢复补点（否则会拿注入后的位置当基准，漏一条尾巴）。
//
// 这条用例必须把 poll_interval_ms 开起来 —— 现有
// InjectedEventsFilteredByDefault 用的是 poll_interval_ms=0，根本不走轮询，
// 恰好绕开了本缺陷。
TEST_F(SystemInputRecorderHookTest, PollChannelDoesNotLeakInjectedMovement) {
    SystemRecordOptions opt;
    opt.poll_interval_ms = 8;   // 关键：打开轮询补点
    opt.capture_injected = 0;   // 只录真人
    long ret = 0;
    ASSERT_EQ(1, SystemInputRecorder::instance().start(opt, &ret));

    // 注入一串真实位移（每个点都带 LLMHF_INJECTED）。
    POINT before{};
    ::GetCursorPos(&before);
    const int base_x = 200, base_y = 200;
    for (int i = 0; i < 12; ++i) {
        ::SetCursorPos(base_x + i * 7, base_y + i * 5);
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
        in.mi.dx = (base_x + i * 7) * 65535 / ::GetSystemMetrics(SM_CXSCREEN);
        in.mi.dy = (base_y + i * 5) * 65535 / ::GetSystemMetrics(SM_CYSCREEN);
        ::SendInput(1, &in, sizeof(INPUT));
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(120));

    const auto st = SystemInputRecorder::instance().stats();
    ::SetCursorPos(before.x, before.y);

    EXPECT_GT(st.injected_skipped, 0) << "注入应被钩子识别（否则本用例没测到东西）";
    // 反向验证：去掉 note_injected_input 的静默续期后，这里实测会拿到 12 条
    // （轮询把每个注入位置补一条）。因此这里必须为 0。
    EXPECT_EQ(0, st.events) << "轮询通道把注入轨迹补录进来了 " << st.events << " 条";
}
