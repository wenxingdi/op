// 时间轴层：进程级输入事件总线（批 E 2026-11-22）。
//
// 标准库**成组前置**（本仓库硬约定，见 op/OpContext.h 顶部）：
// 2026-11-22 批 A 实测过，把 <atomic>/<chrono> 放在项目头之后会让 MSVC 的
// <chrono>/<filesystem> 解析坏（C2061 / C3861）。下面所有标准库头都在项目头之前。
#include <atomic>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <Windows.h>


#include "InputEventBus.h"
#include "TrajectoryResample.h"
#include "mouse/WinMouse.h"
#include "keyboard/KeyboardBackend.h"

#include "../base/AutomationModes.h"
#include "../base/Utils.h"

namespace op::input {

namespace {

// ---- 线程局部状态 ----
//
// ## 为什么不用 C++ `thread_local`（2026-12-12 实测踩坑，x86 专用坑）
//
// `thread_local` 在 MSVC 下展开成**静态 TLS**（`__declspec(thread)`），每个模块
// 各自一份 `_tls_index`。本库是 /MT（各自一份静态 CRT），而监听回调是跨模块的
// `__stdcall` 函数指针（op_c_api_x86.dll 里注册，exe/DLL 里触发），进入回调后
// `_tls_index` 解析到的是**宿主模块**的槽位，于是：
//
//     RecordBypass 构造写 ++g_bypass_depth  → 写进 emit 所在模块的 TLS
//     in_record_bypass() 读 g_bypass_depth  → 读到另一个槽位
//
// x86 实测表现：`OpMoveTo` 触发一次回调后，下一次 `emit`（LeftDown）进来时
// `in_record_bypass()` 已经是 true，于是**鼠标按下/抬起事件被旁路护栏整体丢光**，
// 监听只收到第一条 move（录制路径正常，因为录制不经过 bypass 判定后的分支）。
// x64 因为静态 TLS 布局不同恰好没表现出来。
//
// 修法：改用 Win32 `TlsAlloc` 动态槽。槽由内核按线程分配，与本模块的
// `_tls_index` 无关，跨模块/跨 CRT 都可靠。
//
// 但只换 TlsAlloc 还不够（2026-12-12 第二次实测）：`TlsAlloc` 返回的是**进程级**
// 索引，可每个模块各自调一次就拿到**不同的索引**——exe 从索引 B 读、DLL 往索引 A
// 写，护栏照样失效。索引本身也必须进程唯一，所以这里把它存在共享槽里
// （见 tls_index_slot），第二个模块直接复用第一个模块分配的索引。
class TlsSlot {
  public:
    explicit TlsSlot(DWORD shared_index) : index_(shared_index) {}
    ~TlsSlot() = default;
    TlsSlot(const TlsSlot &) = delete;
    TlsSlot &operator=(const TlsSlot &) = delete;

    int get(int fallback = 0) const {
        if (index_ == TLS_OUT_OF_INDEXES)
            return fallback;
        return static_cast<int>(reinterpret_cast<intptr_t>(::TlsGetValue(index_)));
    }
    void set(int value) const {
        if (index_ != TLS_OUT_OF_INDEXES)
            ::TlsSetValue(index_, reinterpret_cast<void *>(static_cast<intptr_t>(value)));
    }

  private:
    DWORD index_;
};

// TLS 索引必须是**进程唯一**的：本文件在 exe 与各 DLL 里各编一份，若各模块自己
// 调 TlsAlloc 就会拿到不同索引，护栏的"写"和"读"落到两个槽位，等于没有护栏。
// 这里把索引登记在进程级命名共享内存里，第一个到达的模块分配，其余复用。
//
// slot_id：0 = bypass 深度，1 = 当前实例 id。
DWORD shared_tls_index(int slot_id) {
    static DWORD cached[2] = {TLS_OUT_OF_INDEXES, TLS_OUT_OF_INDEXES};
    static std::once_flag once[2];
    std::call_once(once[slot_id], [slot_id]() {
        wchar_t name[128];
        _snwprintf_s(name, 128, L"Local\\op_input_event_tls_%d_%lu", slot_id, ::GetCurrentProcessId());
        HANDLE map = ::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(unsigned long), name);
        if (!map)
            return;
        // 故意不 CloseHandle(map)：句柄随进程结束回收，关掉会让名字对象消失。
        auto *view = static_cast<unsigned long *>(::MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(unsigned long)));
        if (!view)
            return;
        // 0 是"未分配"的哨兵（TlsAlloc 的返回恒不为 0）。
        unsigned long expected = 0;
        const DWORD fresh = ::TlsAlloc();
        if (fresh == TLS_OUT_OF_INDEXES)
            return;
        if (::InterlockedCompareExchange(view, fresh, expected) == 0)
            cached[slot_id] = fresh; // 本模块是赢家，索引由我们分配
        else
            cached[slot_id] = *view; // 复用别的模块分配的索引
    });
    return cached[slot_id];
}

const TlsSlot g_bypass_slot(shared_tls_index(0));
const TlsSlot g_instance_slot(shared_tls_index(1));

// 初始值：bypass 深度 0，当前实例 -1（-1 表示"还没绑定任何实例"）。
// TlsAlloc 出来的槽初值恒为 NULL(0)，与 long 的 -1 语义不符，所以读实例 id 时
// 单独把 0 映射回 -1（见 current_instance_id）。
int g_bypass_depth = 0; // 仅作为读取失败时的兜底默认值
constexpr long kNoInstance = -1;

using SteadyClock = std::chrono::steady_clock;

double elapsed_ms(SteadyClock::time_point from, SteadyClock::time_point to) {
    return std::chrono::duration<double, std::milli>(to - from).count();
}

// 主从投递队列上限。输入是边沿事件，积压本身就是错的（迟到的点击会落到别的地方），
// 所以宁可丢也不阻塞主实例。256 条约等于鼠标高速移动半秒的量，够吸收偶发抖动。
constexpr size_t kSyncQueueLimit = 256;

// ---- 异步投递 worker ----
// 从实例可能是**另一个脚本线程**在跑回放/等待，所以投递不能同步做（会卡住主实例）。
// 单个后台线程按时间顺序把事件灌进从实例。
class SyncWorker {
  public:
    ~SyncWorker() {
        stop();
    }

    struct Job {
        long slave_id = 0;
        InputEvent event;
        std::function<long(const InputEvent &)> deliver;
    };

    // 投递成功返回 true；队列满返回 false（调用方计入 dropped）。
    bool post(Job job) {
        bool accepted = false;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            if (stopping_)
                return false;
            if (jobs_.size() < kSyncQueueLimit) {
                jobs_.push_back(std::move(job));
                accepted = true;
            }
        }
        if (!accepted)
            return false;
        ensure_thread();
        cond_.notify_one();
        return true;
    }

    // 阻塞等待队列排空（含正在执行的那一条）。测试与"停止前收尾"用。
    bool drain(int timeout_ms) {
        const auto deadline = SteadyClock::now() + std::chrono::milliseconds(timeout_ms);
        for (;;) {
            {
                std::lock_guard<std::mutex> lk(mutex_);
                if (jobs_.empty() && !busy_)
                    return true;
            }
            if (SteadyClock::now() >= deadline)
                return false;
            ::Sleep(1);
        }
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lk(mutex_);
            if (stopping_ && !thread_.joinable())
                return;
            stopping_ = true;
        }
        cond_.notify_all();
        std::lock_guard<std::mutex> thread_lk(thread_mutex_);
        if (thread_.joinable())
            thread_.join();
    }

  private:
    void ensure_thread() {
        std::lock_guard<std::mutex> thread_lk(thread_mutex_);
        if (thread_.joinable())
            return;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            if (stopping_)
                return;
        }
        thread_ = std::thread([this] { run(); });
    }

    void run() {
        // 从实例可能走 IN_WINDOWS/DX 路径发窗口消息：COM 初始化让 OLE 相关的
        // 消息派发保持一致行为（与 OpDraw 的 overlay 线程同一做法）。
        ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        for (;;) {
            Job job;
            {
                std::unique_lock<std::mutex> lk(mutex_);
                cond_.wait(lk, [this] { return stopping_ || !jobs_.empty(); });
                if (stopping_)
                    break;
                job = std::move(jobs_.front());
                jobs_.erase(jobs_.begin());
                busy_ = true;
            }
            try {
                if (job.deliver)
                    job.deliver(job.event);
            } catch (...) {
                setlog("input sync: slave delivery threw (slave=%ld type=%s)", job.slave_id,
                       input_event_type_name(job.event.type));
            }
            {
                std::lock_guard<std::mutex> lk(mutex_);
                busy_ = false;
            }
        }
        ::CoUninitialize();
    }

    mutable std::mutex mutex_;
    std::mutex thread_mutex_;
    std::condition_variable cond_;
    std::vector<Job> jobs_;
    std::thread thread_;
    bool stopping_ = false;
    bool busy_ = false;
};

std::wstring default_record_path() {
    SYSTEMTIME st{};
    ::GetLocalTime(&st);
    wchar_t name[80];
    _snwprintf_s(name, 80, L"input_record_%04d%02d%02d_%02d%02d%02d.jsonl", st.wYear, st.wMonth, st.wDay, st.wHour,
                 st.wMinute, st.wSecond);

    std::wstring dir;
    wchar_t buf[MAX_PATH] = {};
    if (::GetCurrentDirectoryW(MAX_PATH, buf) > 0)
        dir = buf;
    if (dir.empty())
        return name;
    if (dir.back() != L'\\' && dir.back() != L'/')
        dir.push_back(L'\\');
    return dir + name;
}

// 逐行读取 JSONL（UTF-8，无 BOM；BOM 也容错跳过）。
bool load_events(const std::wstring &path, std::vector<InputEvent> &out, std::wstring &error) {
    out.clear();
    error.clear();

    HANDLE file = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = L"无法打开录制文件（错误码 " + std::to_wstring(::GetLastError()) + L"）";
        return false;
    }

    std::string bytes;
    char buf[8192];
    for (;;) {
        DWORD read = 0;
        const BOOL ok = ::ReadFile(file, buf, sizeof(buf), &read, nullptr);
        if (!ok) {
            error = L"读取录制文件失败（错误码 " + std::to_wstring(::GetLastError()) + L"）";
            ::CloseHandle(file);
            return false;
        }
        if (read == 0)
            break;
        bytes.append(buf, read);
    }
    ::CloseHandle(file);

    if (bytes.empty())
        return true;

    const int wide_len = ::MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    if (wide_len <= 0)
        return true;
    std::wstring text(static_cast<size_t>(wide_len), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), text.data(), wide_len);
    if (!text.empty() && text[0] == 0xFEFF)
        text.erase(text.begin());

    size_t begin = 0;
    long bad_lines = 0;
    while (begin <= text.size()) {
        size_t end = text.find(L'\n', begin);
        if (end == std::wstring::npos)
            end = text.size();
        std::wstring line = text.substr(begin, end - begin);
        while (!line.empty() && (line.back() == L'\r' || line.back() == L' ' || line.back() == L'\t'))
            line.pop_back();
        if (line.find_first_not_of(L" \t") != std::wstring::npos) {
            InputEvent ev;
            if (parse_input_event(line, ev))
                out.push_back(ev);
            else
                ++bad_lines;
        }
        if (end >= text.size())
            break;
        begin = end + 1;
    }
    if (bad_lines > 0) {
        // 坏行不致命（人工编辑过的文件常见），但必须报出来——静默跳过等于
        // 回放出"少了几个点击"的诡异现象。
        error = L"跳过 " + std::to_wstring(bad_lines) + L" 行无法解析的事件";
        setlog("input playback: skipped %ld malformed line(s) in %s", bad_lines, path.c_str());
    }
    return true;
}

// 把一条事件投到某个输入后端。移动统一走 WinMouse::MoveTo（绝对客户区坐标），
// 按键/滚轮按 WIN 后端语义发。
//
// 为什么回放直接调后端而不走 op::Op：
//   op::Op 层有防抖/拟人/随机偏移（MoveToEx 会加随机落点），回放必须**确定性**；
//   而 LeftClick 等合成方法会把"按一下"拆成 down+up，录制里已经有这两条，
//   再走合成就重复了。
//
// 已知限制（如实记录）：DX 绑定模式下 WinMouse::MoveTo 返回 0，因为 DX 后端的
// 移动只能在 DxMouse 上发。回放这里用 WIN 后端对象是**有意**的：DX/GL 注入需要
// 目标进程里的载入器，而录制文件跨进程通用；用 WIN 语义回放至少能保证 IN_NORMAL
// 与 IN_WINDOWS 两种模式正确。DX 模式下的回放支持见五模块总结报告的"未做"一节。
//
// 屏幕级回放（external 事件）：真人录制时鼠标可能落在**任意窗口**，
// 行里的 x/y 是"操作发生那一刻的客户区坐标"，绑回哪个窗口由 hwnd_fg 决定。
// 直接按客户区投递会落到当前绑定窗口里 —— 录的是浏览器、放的时候绑的是记事本，
// 光标就会跑到记事本里的同一个相对位置，完全是另一个地方。
//
// 所以 external 事件走**屏幕坐标**：录制侧已经存了 sx/sy（绝对屏幕像素），
// 这里用 SPI 语义投递（SetCursorPos + MOUSEEVENTF_ABSOLUTE），与当前绑定
// 窗口无关，跨窗口/跨绑定都能落回原地。按键/滚轮同理——它们作用于"光标所在处
// 或前台窗口"，不需要坐标。
static bool post_screen_position(int sx, int sy) {
    const int vx = ::GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = ::GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = ::GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int vh = ::GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 0 || vh <= 0)
        return false;
    // 多显示器时虚拟桌面原点可能是负的（左侧/上方副屏），必须先减原点再归一化，
    // 否则副屏上的坐标会被夹到主屏边缘。
    int nx = sx - vx;
    int ny = sy - vy;
    if (nx < 0)
        nx = 0;
    if (ny < 0)
        ny = 0;
    if (nx > vw - 1)
        nx = vw - 1;
    if (ny > vh - 1)
        ny = vh - 1;
    const LONG ax = static_cast<LONG>((static_cast<long long>(nx) * 65535) / (vw - 1));
    const LONG ay = static_cast<LONG>((static_cast<long long>(ny) * 65535) / (vh - 1));
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    in.mi.dx = ax;
    in.mi.dy = ay;
    ::SendInput(1, &in, sizeof(INPUT));
    // SendInput 之外再 SetCursorPos 一次：UIPI/前台限制下 SendInput 可能被降级，
    // SetCursorPos 仍能落位（失败也不报错，交给上层判 ret）。
    ::SetCursorPos(sx, sy);
    return true;
}

long replay_with_backends(WinMouse *mouse, KeyboardBackend *keyboard, const InputEvent &ev) {
    if (!mouse || !keyboard)
        return 0;

    // external = 真人采集事件，具备屏幕语义：移动走绝对屏幕坐标。
    const bool screen_semantic = ev.external();

    switch (ev.type) {
    case InputEventType::MouseMove:
        if (screen_semantic)
            return post_screen_position(static_cast<int>(ev.sx), static_cast<int>(ev.sy)) ? 1 : 0;
        return mouse->MoveTo(static_cast<int>(ev.x), static_cast<int>(ev.y));
    case InputEventType::MouseWheel:
        if (ev.flags == MOUSEEVENTF_HWHEEL)
            return mouse->HWheel(static_cast<int>(ev.wheel));
        return mouse->Wheel(static_cast<int>(ev.wheel));
    case InputEventType::MouseButton: {
        // flags 与 Win32 原语一一对应，见 InputEvent.h 顶部注释
        switch (ev.flags) {
        case MOUSEEVENTF_LEFTDOWN:
            return mouse->LeftDown();
        case MOUSEEVENTF_LEFTUP:
            return mouse->LeftUp();
        case MOUSEEVENTF_RIGHTDOWN:
            return mouse->RightDown();
        case MOUSEEVENTF_RIGHTUP:
            return mouse->RightUp();
        case MOUSEEVENTF_MIDDLEDOWN:
            return mouse->MiddleDown();
        case MOUSEEVENTF_MIDDLEUP:
            return mouse->MiddleUp();
        case MOUSEEVENTF_XDOWN:
            return ev.wheel == XBUTTON1 ? mouse->XButton1Down() : mouse->XButton2Down();
        case MOUSEEVENTF_XUP:
            return ev.wheel == XBUTTON1 ? mouse->XButton1Up() : mouse->XButton2Up();
        default:
            return 0;
        }
    }
    case InputEventType::Key:
        return (ev.flags & KEYEVENTF_KEYUP) ? keyboard->KeyUp(ev.vk) : keyboard->KeyDown(ev.vk);
    case InputEventType::KeyChar:
        // x 字段复用为字符码（见 InputEvent.h）
        return keyboard->InputChar(static_cast<wchar_t>(ev.x));
    }
    return 0;
}

} // namespace

// ---- 实例上下文 ----

long current_instance_id() {
    const int raw = g_instance_slot.get(0);
    // TLS 槽初值是 NULL(0)，而"未绑定"的语义是 -1，所以这里把 0 映射回 -1。
    return raw == 0 ? kNoInstance : static_cast<long>(raw);
}

void set_current_instance_id(long id) {
    g_instance_slot.set(static_cast<int>(id == kNoInstance ? 0 : id));
}

InstanceInputBinder::InstanceInputBinder(long instance_id) : previous_(current_instance_id()) {
    if (instance_id >= 0)
        set_current_instance_id(instance_id);
}

InstanceInputBinder::~InstanceInputBinder() {
    set_current_instance_id(previous_);
}

// ---- RecordBypass ----

RecordBypass::RecordBypass() {
    g_bypass_slot.set(g_bypass_slot.get(0) + 1);
}

RecordBypass::~RecordBypass() {
    const int depth = g_bypass_slot.get(0);
    if (depth > 0)
        g_bypass_slot.set(depth - 1);
}

bool in_record_bypass() {
    return g_bypass_slot.get(0) > 0;
}

// ---- Impl ----

struct InputEventBus::Impl {
    std::atomic<bool> enabled{false};

    std::mutex monitor_mutex;
    InputMonitorCallback monitor = nullptr;
    void *monitor_user = nullptr;
    std::atomic<long> monitor_errors{0};

    // 录制
    mutable std::mutex record_mutex;
    FILE *record_file = nullptr;
    std::wstring record_path;
    long record_count = 0;
    SteadyClock::time_point record_origin;

    // 回放
    mutable std::mutex playback_mutex;
    std::vector<InputEvent> playback_events;
    std::atomic<bool> playback_stop_request{false};
    std::atomic<bool> playback_running{false};
    std::atomic<long> playback_counter{0}; // 已重放条数（跨 loop 累计），诊断用
    std::atomic<bool> trajectory_smooth{true}; // 回放前补点（见 TrajectoryResample.h）
    std::atomic<long> playback_expanded{0};    // 补点后实际放出的条数

    // 主从
    mutable std::mutex sync_mutex;
    // master -> slaves（1:N 扇出，2026-11-25 起一对多；重复建链同一对幂等）。
    // 早期实现是 map<long,long>（1:1），同一 master 建第二个 slave 会把前一个
    // 覆盖掉——多开同步（1 master + N slave 星型）必须一对多。
    //
    // 改成定长 POD 数组（2026-12-12 x86 踩坑）：`emit` 在热路径上要读这份关系，
    // 而本文件在 exe 与各 DLL 里各编一份（/MT，各自静态 CRT）。实测只要 `emit`
    // 里出现 `impl_->link`（哪怕只是 find 一个不存在的 key），x86 就会在
    // op_c_api 的 C 边界外抛访问违例，表现为"OpMoveTo 明明成功却返回 0"。
    // 定长裸数组没有任何堆/容器操作，`emit` 里只剩线性扫描 + 整数比较，
    // 跨 CRT 绝对安全。规模上限 16 组链路 × 每组 16 个 slave，远超实际用法
    // （多开同步是星型 1 master + 少数 slave），超限时建链直接返回失败。
    static constexpr size_t kMaxLinks = 16;
    static constexpr size_t kMaxSlaves = 16;
    struct LinkSlot {
        long master = -1; // -1 = 空槽
        long slaves[kMaxSlaves] = {};
        size_t count = 0;
    };
    LinkSlot links[kMaxLinks] = {};

    // 链路表查找：命中返回槽指针，否则 nullptr。调用方持 sync_mutex。
    LinkSlot *find_link_slot(long master_id) {
        for (size_t i = 0; i < kMaxLinks; ++i) {
            if (links[i].master == master_id)
                return &links[i];
        }
        return nullptr;
    }
    // 取一个空槽并标记为占用（master 先置 0，调用方随后赋真正的 id）。
    LinkSlot *free_link_slot() {
        for (size_t i = 0; i < kMaxLinks; ++i) {
            if (links[i].master < 0)
                return &links[i];
        }
        return nullptr;
    }
    std::atomic<long> sync_dropped{0};
    std::unique_ptr<SyncWorker> worker;

    // 实例 -> 输入后端。回放与主从投递都从这里找"往哪儿发"。
    // 指针不拥有后端（所有权在 BindingSession 的 op::Op 实例里），注销在
    // op::Op::InputSyncEnable / 实例销毁时发生。
    mutable std::mutex backend_mutex;
    std::map<long, std::pair<WinMouse *, KeyboardBackend *>> backends;
    // 最近一次注册的实例：owner_id<0（"不指定实例"）时用它，语义是"当前这个实例"。
    long last_registered = -1;

    SyncWorker &ensure_worker() {
        std::lock_guard<std::mutex> lk(sync_mutex);
        if (!worker)
            worker = std::make_unique<SyncWorker>();
        return *worker;
    }
};

InputEventBus::InputEventBus() : impl_(new Impl()) {
}

InputEventBus::~InputEventBus() {
    {
        std::lock_guard<std::mutex> lk(impl_->record_mutex);
        if (impl_->record_file) {
            std::fclose(impl_->record_file);
            impl_->record_file = nullptr;
        }
    }
    {
        std::lock_guard<std::mutex> lk(impl_->sync_mutex);
        if (impl_->worker)
            impl_->worker->stop();
    }
    delete impl_;
}

InputEventBus &InputEventBus::instance() {
    return shared_input_event_bus();
}

// 进程唯一的输入事件总线。
//
// ## 为什么不能用函数内静态变量（2026-11-22 实测踩坑）
//
// `static InputEventBus bus;` 是"每个模块一份"。测试进程同时载入 op_com.dll 与
// op_c_api_x64.dll，而 op_test.exe 又直接编进了 WinMouse.cpp / InputEventBus.cpp，
// 于是进程里出现了三份 instance()：录制钩子跑在 exe 那份上，OpInputPlayback 通过
// op_c_api.dll 操作的是另一份 → 实测表现为"START 看得见事件、STOP 永远看不见，
// 2s 的间隔照走完"。发布环境里这是同一个错（COM 入口与 C API 入口各录各的）。
//
// ## 修法：单例的**状态**放进进程级命名共享内存
//
// 三个 DLL/exe 都是 /MT（各自一份静态 CRT），跨模块共享状态只能靠内核对象。
// 这里用 `CreateFileMapping`（名字带 PID，避免跨进程串用）+ `MapViewOfFile`，
// 首次创建者做 placement-new，后来的模块直接复用同一块内存。
// `InputEventBus` 本身只持有指向该块的指针，所以"每模块一个 InputEventBus 对象"
// 无害 —— 它们操作的是同一份状态。
//
// 验证方式见 tests/input_timeline_batch_test.cpp 的 PlaybackStopInterruptsLongWait：
// 若退化成每模块一份，那条用例会因为 STOP 看不见而失败（本次就是这么抓到的）。
namespace {

// 共享块布局：哨兵 + 指向真实实例的指针 + 指向实例所属模块的接口表。
//
// 为什么要多一层接口表（2026-12-12 x86 踩坑）：
//   `InputEventBus` 的 Impl 里全是 std::map / std::vector / std::mutex。本文件在
//   op_test.exe 与两个 DLL 里各编一份（/MT，各自静态 CRT）。把 Impl 指针共享出去、
//   让别的模块直接用它，等于用 B 的 CRT 去复制/释放 A 的 CRT 分配的堆块 ——
//   实测触发访问违例（被 op_c_api 的 catch(...) 吞成"移动成功却返回 0"）。
//   正解是：**接口只在持有 Impl 的那个模块里执行**，其他模块通过这里登记的函数
//   指针调用过去。这样所有容器操作永远发生在同一个 CRT 里。
struct SharedBusSlot {
    unsigned long magic;
    void *impl; // 指向首个模块内的 InputEventBus 实例
    // 由持有实例的模块填好；emit 等热路径通过它跨模块调用，避免跨 CRT 碰容器。
    void (*emit_fn)(void *bus, long owner_id, const InputEvent *event);
    // 属主模块的身份标记（属主模块里一个文件级函数的地址）。
    // 为什么需要它（2026-12-12 组合回归崩溃根因）：`instance().record_start()` 这类
    // **非虚成员**调用，代码跑在**调用方模块**的 CRT 里，而 this 指向属主模块的对象 ——
    // `this == slot->impl` 并不能说明"当前正在执行的代码"就属于属主模块。各模块拿自己
    // 的 &bus_module_marker 与槽里的比对，不同就必须转发，不能本地执行。
    void *owner_marker;
    // 录制接口同样必须在属主模块里执行：FILE* 是 CRT 私有对象，A 模块 _wfopen 得到的
    // fd 在 B 模块的 lowio 表里不存在，B 模块的 fflush 会走 _invalid_parameter →
    // _invoke_watson → fastfail 0xC0000409（本次组合回归的实测崩溃点）。
    long (*record_start_fn)(void *bus, const wchar_t *path, long *ret);
    long (*record_stop_fn)(void *bus, wchar_t *path_buf, long path_cap);
};

// 各编译单元（exe / 每个 DLL）各持一份地址，正好当模块指纹用。
void bus_module_marker() {}

long record_start_thunk(void *self, const wchar_t *path, long *ret) {
    return static_cast<InputEventBus *>(self)->record_start(path ? path : L"", ret);
}

long record_stop_thunk(void *self, wchar_t *path_buf, long path_cap) {
    std::wstring stopped;
    const long written = static_cast<InputEventBus *>(self)->record_stop(stopped);
    if (path_buf && path_cap > 0)
        ::wcsncpy_s(path_buf, static_cast<size_t>(path_cap), stopped.c_str(), _TRUNCATE);
    return written;
}

constexpr unsigned long kBusMagic = 0x4F504255u; // 'OPBU'

SharedBusSlot *shared_slot() {
    static SharedBusSlot *cached = []() -> SharedBusSlot * {
        wchar_t name[128];
        _snwprintf_s(name, 128, L"Local\\op_input_event_bus_slot_%lu", ::GetCurrentProcessId());
        HANDLE map = ::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(SharedBusSlot), name);
        if (!map)
            return nullptr;
        auto *view = static_cast<SharedBusSlot *>(::MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedBusSlot)));
        if (!view) {
            ::CloseHandle(map);
            return nullptr;
        }
        // 故意不 CloseHandle(map)：句柄随进程结束回收，关掉会让名字对象消失。
        return view;
    }();
    return cached;
}

} // namespace

InputEventBus &shared_input_event_bus() {
    SharedBusSlot *slot = shared_slot();
    if (!slot) {
        // 命名共享内存建不出来（极端受限环境）：退化为模块内单例。
        // 这时是"各模块各录各的"——比崩溃好，但必须在日志里明说。
        static InputEventBus fallback;
        static std::atomic<bool> warned{false};
        bool expect = false;
        if (warned.compare_exchange_strong(expect, true)) {
            setlog("input bus: shared slot unavailable, falling back to per-module singleton "
                   "(recording/monitoring will NOT see events produced through another DLL)");
        }
        return fallback;
    }

    InputEventBus *bus = static_cast<InputEventBus *>(slot->impl);
    if (bus)
        return *bus;

    // 首个到达的模块创建实例。用 InterlockedCompareExchange 保证只有一个赢家。
    static InputEventBus owner;
    // 接口表必须由**创建者**填：只有它的 CRT 能安全操作这份 Impl。
    static void (*const kEmitThunk)(void *, long, const InputEvent *) = [](void *self, long owner_id,
                                                                          const InputEvent *event) {
        static_cast<InputEventBus *>(self)->emit(owner_id, *event);
    };
    void *expected = nullptr;
    if (::InterlockedCompareExchangePointer(&slot->impl, static_cast<void *>(&owner), expected) == nullptr) {
        slot->magic = kBusMagic;
        slot->emit_fn = kEmitThunk;
        slot->owner_marker = reinterpret_cast<void *>(&bus_module_marker);
        slot->record_start_fn = &record_start_thunk;
        slot->record_stop_fn = &record_stop_thunk;
        return owner;
    }
    return *static_cast<InputEventBus *>(slot->impl);
}

// 跨模块投递事件的唯一入口。热路径：本模块就是持有者时直接调用，否则走共享槽里
// 登记的函数指针，让执行发生在持有 Impl 的那个模块（见 SharedBusSlot 的说明）。
void emit_via_shared_bus(long owner_id, const InputEvent &event) {
    SharedBusSlot *slot = shared_slot();
    if (slot && slot->impl && slot->emit_fn) {
        slot->emit_fn(slot->impl, owner_id, &event);
        return;
    }
    InputEventBus::instance().emit(owner_id, event);
}

void InputEventBus::set_enabled(bool on) {
    impl_->enabled.store(on, std::memory_order_release);
}

bool InputEventBus::enabled() const {
    return impl_->enabled.load(std::memory_order_acquire);
}

void InputEventBus::set_monitor(InputMonitorCallback cb, void *user) {
    std::lock_guard<std::mutex> lk(impl_->monitor_mutex);
    impl_->monitor = cb;
    impl_->monitor_user = user;
}

long InputEventBus::record_start(const std::wstring &path, long *ret) {
    // 本函数是非虚成员：调用方模块的代码在跑，但 Impl 可能属于另一个模块。
    // FILE* 与 std::wstring 都是 CRT 私有资源，必须转发给属主模块执行（判定依据见
    // SharedBusSlot::owner_marker 的注释；2026-12-12 组合回归 fastfail 即此坑）。
    if (SharedBusSlot *slot = shared_slot()) {
        if (slot->impl && slot->owner_marker != reinterpret_cast<void *>(&bus_module_marker) &&
            slot->record_start_fn)
            return slot->record_start_fn(slot->impl, path.c_str(), ret);
    }
    std::lock_guard<std::mutex> lk(impl_->record_mutex);
    if (impl_->record_file) {
        // 已在录制：拒绝，而不是悄悄截断前一段。脚本误写成两次 Start 时，
        // 静默重开会让"为什么只录到后半段"成为极难定位的问题。
        setlog("input record: already recording to %s", impl_->record_path.c_str());
        if (ret)
            *ret = 0;
        return 0;
    }

    const std::wstring target = path.empty() ? default_record_path() : path;

    FILE *file = _wfopen(target.c_str(), L"wb");
    if (!file) {
        setlog("input record: cannot open %s for writing", target.c_str());
        if (ret)
            *ret = 0;
        return 0;
    }

    impl_->record_file = file;
    impl_->record_path = target;
    impl_->record_count = 0;
    impl_->record_origin = SteadyClock::now();
    impl_->enabled.store(true, std::memory_order_release);
    setlog("input record: started -> %s", target.c_str());
    if (ret)
        *ret = 1;
    return 1;
}

long InputEventBus::record_stop(std::wstring &out_path) {
    // 与 record_start 同理：fclose 必须与 _wfopen 同属一个 CRT，否则句柄校验失败。
    if (SharedBusSlot *slot = shared_slot()) {
        if (slot->impl && slot->owner_marker != reinterpret_cast<void *>(&bus_module_marker) &&
            slot->record_stop_fn) {
            wchar_t buf[4096] = {};
            const long written = slot->record_stop_fn(slot->impl, buf, 4096);
            out_path = buf;
            return written;
        }
    }
    std::lock_guard<std::mutex> lk(impl_->record_mutex);
    out_path = impl_->record_path;
    if (!impl_->record_file)
        return 0;

    std::fflush(impl_->record_file);
    std::fclose(impl_->record_file);
    impl_->record_file = nullptr;
    const long count = impl_->record_count;
    setlog("input record: stopped, %ld event(s) -> %s", count, impl_->record_path.c_str());
    return count;
}

bool InputEventBus::recording() const {
    std::lock_guard<std::mutex> lk(impl_->record_mutex);
    return impl_->record_file != nullptr;
}

std::wstring InputEventBus::record_path() const {
    std::lock_guard<std::mutex> lk(impl_->record_mutex);
    return impl_->record_path;
}

long InputEventBus::record_count() const {
    std::lock_guard<std::mutex> lk(impl_->record_mutex);
    return impl_->record_count;
}

long InputEventBus::playback_load(const std::wstring &path, long *ret) {
    std::vector<InputEvent> events;
    std::wstring error;
    if (!load_events(path, events, error)) {
        setlog("input playback: load failed: %s", error.c_str());
        if (ret)
            *ret = 0;
        return -1;
    }

    std::lock_guard<std::mutex> lk(impl_->playback_mutex);
    impl_->playback_events = std::move(events);
    impl_->playback_counter.store(0, std::memory_order_relaxed);
    // LOAD 是"重新开始一次回放"的边界：这里清掉上一轮 STOP 的残留置位。
    // 放在 LOAD 而不是 START，就是为了避开 START/STOP 抢跑的那个坑。
    impl_->playback_stop_request.store(false, std::memory_order_release);
    if (ret)
        *ret = static_cast<long>(impl_->playback_events.size());
    return static_cast<long>(impl_->playback_events.size());
}

long InputEventBus::playback_loaded_count() const {
    std::lock_guard<std::mutex> lk(impl_->playback_mutex);
    return static_cast<long>(impl_->playback_events.size());
}

void InputEventBus::set_trajectory_smooth(bool on) {
    impl_->trajectory_smooth.store(on, std::memory_order_relaxed);
}

bool InputEventBus::trajectory_smooth() const {
    return impl_->trajectory_smooth.load(std::memory_order_relaxed);
}

long InputEventBus::playback_expanded_count() const {
    return impl_->playback_expanded.load(std::memory_order_relaxed);
}

bool InputEventBus::playback_running() const {
    return impl_->playback_running.load(std::memory_order_acquire);
}

void InputEventBus::playback_stop() {
    // 只置标志，不在这里 join：Stop 可能由 Monitor 回调里（同一线程）调用。
    impl_->playback_stop_request.store(true, std::memory_order_release);
}

bool InputEventBus::playback_stop_requested() const {
    return impl_->playback_stop_request.load(std::memory_order_acquire);
}

const void *InputEventBus::identity() const {
    return impl_;
}

long InputEventBus::playback_run(double speed, long loop_count, long owner_id, long *ret) {
    if (ret)
        *ret = 0;

    // 同一时刻只允许一个回放在跑：两个回放线程同时往同一实例打输入，
    // 事件序列会交错成"谁都不认识"的东西。
    bool expected = false;
    if (!impl_->playback_running.compare_exchange_strong(expected, true)) {
        setlog("input playback: already running");
        return 0;
    }

    std::vector<InputEvent> events;
    {
        std::lock_guard<std::mutex> lk(impl_->playback_mutex);
        events = impl_->playback_events;
    }
    if (events.empty()) {
        impl_->playback_running.store(false);
        return 0; // 未 Load（或空文件）：返回 0，调用方可从 ret=0 判出没东西可放
    }

    if (!(speed > 0.0))
        speed = 1.0;
    const long loops = loop_count <= 0 ? 1 : loop_count;

    // 轨迹补点：录制侧是稀疏采样（低级钩子受消息队列合并，快速划动相邻点能差
    // 几十像素），逐点放出就是折线。这里在放之前把移动段补密，让轨迹成为连续
    // 曲线。补点在**时间轴之前**做，所以 t 已经是补好的，下面的等差/等比排序
    // 与 Stop 判据完全不用改。
    if (impl_->trajectory_smooth.load(std::memory_order_relaxed)) {
        ResampleOptions ropt;
        std::vector<InputEvent> dense = resample_trajectory(events, ropt);
        if (!dense.empty()) {
            events.swap(dense);
            impl_->playback_expanded.store(static_cast<long>(events.size()),
                                           std::memory_order_relaxed);
        }
    } else {
        impl_->playback_expanded.store(static_cast<long>(events.size()),
                                       std::memory_order_relaxed);
    }

    // ⚠ 这里**不能**清零 playback_stop_request。
    // 2026-11-22 实测踩到：START 与 STOP 抢跑（STOP 已落地、START 才进到这里）时，
    // 清零会把 STOP 抹掉，于是 2s 的间隔照走完 —— 表现为"STOP 没生效"。
    // 正确顺序是：STOP 置位 → START 看到置位立刻收工。
    // 上一轮回放结束后的残留置位由 InputPlayback(STOP) 之后的 START 自行消化：
    // 首次检查就会命中并直接返回 0，语义上等价于"已被停止"，不会静默重放。
    //
    // 回放线程自身产生的事件不进录制/监听/主从：否则边放边录会自激放大。
    RecordBypass guard;

    // owner_id < 0 表示"投给当前实例"：在**本线程**上固化一次，不要等到每条事件
    // 再去查线程局部（后台投递线程里那个值是 -1，会退化成"最近注册的实例"）。
    long target = owner_id;
    if (target < 0)
        target = current_instance_id();
    if (target < 0)
        target = impl_->last_registered;

    long played = 0;
    bool aborted = false;
    for (long loop = 0; loop < loops && !aborted; ++loop) {
        const auto origin = SteadyClock::now();
        for (size_t i = 0; i < events.size(); ++i) {            if (impl_->playback_stop_request.load(std::memory_order_acquire)) {
                aborted = true;
                break;
            }
            const InputEvent &ev = events[i];
            // 时间轴按 t 等比缩放：目标时刻 = t / speed。
            // 用"从回放起点累加的绝对时间"而不是"相邻差值累加"，避免长录音里
            // 每步的调度误差累积成秒级漂移。
            const double target_ms = ev.t / speed;
            for (;;) {
                const double now_ms = elapsed_ms(origin, SteadyClock::now());
                const double remain = target_ms - now_ms;
                if (remain <= 0.0)
                    break;
                // 分片睡，保证 Stop 在 5ms 内生效（Stop 不该等一整段长间隔）
                const DWORD slice = static_cast<DWORD>(remain > 5.0 ? 5 : (remain < 1.0 ? 1.0 : remain));
                ::Sleep(slice);
                if (impl_->playback_stop_request.load(std::memory_order_acquire)) {
                    aborted = true;
                    break;
                }
            }
            if (aborted)
                break;

            replay_on_instance(target, ev);
            ++played;
            impl_->playback_counter.fetch_add(1, std::memory_order_relaxed);
        }
    }

    impl_->playback_running.store(false);
    if (ret)
        *ret = played;
    setlog("input playback: %ld event(s) replayed (speed=%.3f loop=%ld, instance=%ld)%s", played, speed, loops, target,
           aborted ? " [stopped]" : "");
    return played;
}

std::wstring InputEventBus::sync_status(long master_id, long slave_id) const {
    long as_master_of = 0; // slave 数量（1:N 扇出后 as_master_of 是计数不是 id）
    long as_slave_of = -1;
    std::wstring slaves_json = L"[]";
    {
        std::lock_guard<std::mutex> lk(impl_->sync_mutex);
        const Impl::LinkSlot *slot = impl_->find_link_slot(master_id);
        if (slot) {
            as_master_of = static_cast<long>(slot->count);
            slaves_json = L"[";
            for (size_t i = 0; i < slot->count; ++i) {
                if (i)
                    slaves_json += L",";
                slaves_json += std::to_wstring(slot->slaves[i]);
            }
            slaves_json += L"]";
        }
        for (size_t i = 0; i < Impl::kMaxLinks; ++i) {
            const Impl::LinkSlot &ls = impl_->links[i];
            if (ls.master < 0)
                continue;
            for (size_t j = 0; j < ls.count; ++j) {
                if (ls.slaves[j] == slave_id) {
                    as_slave_of = ls.master;
                    break;
                }
            }
            if (as_slave_of >= 0)
                break;
        }
    }

    wchar_t buf[320];
    _snwprintf_s(buf, 320,
                 L"{\"ok\":1,\"enabled\":%d,\"master\":%ld,\"as_master_of\":%ld,\"slaves\":%ls,"
                 L"\"as_slave_of\":%ld,\"async_dropped\":%ld,\"queue\":%ld}",
                 as_master_of > 0 ? 1 : 0, master_id, as_master_of, slaves_json.c_str(), as_slave_of,
                 impl_->sync_dropped.load(std::memory_order_relaxed),
                 impl_->worker ? impl_->worker->drain(0) ? 0L : 1L : 0L);
    return buf;
}

long InputEventBus::sync_link(long master_id, long slave_id, long enable, long *ret) {
    if (enable == 0) {
        std::lock_guard<std::mutex> lk(impl_->sync_mutex);
        Impl::LinkSlot *slot = impl_->find_link_slot(master_id);
        if (!slot) {
            if (ret)
                *ret = 0;
            return 0;
        }
        if (slave_id == 0) {
            // slave=0 是通配：撤掉该 master 的全部链路（1:N 下逐条撤太啰嗦）
            slot->master = -1;
            slot->count = 0;
            if (ret)
                *ret = 1;
            return 1;
        }
        size_t at = slot->count;
        for (size_t i = 0; i < slot->count; ++i) {
            if (slot->slaves[i] == slave_id) {
                at = i;
                break;
            }
        }
        if (at == slot->count) {
            // 关闭时校验从实例：避免"关错了另一条链路"却返回成功
            if (ret)
                *ret = 0;
            return 0;
        }
        for (size_t i = at; i + 1 < slot->count; ++i)
            slot->slaves[i] = slot->slaves[i + 1];
        if (--slot->count == 0)
            slot->master = -1;
        if (ret)
            *ret = 1;
        return 1;
    }

    if (master_id == slave_id) {
        // 自己投给自己会形成自我放大（一条输入变两条，再变四条）
        setlog("input sync: refusing to link instance %ld to itself", master_id);
        if (ret)
            *ret = 0;
        return 0;
    }

    {
        std::lock_guard<std::mutex> lk(impl_->sync_mutex);
        // 1:N 扇出：同一 master 可挂多个 slave；重复建链同一对幂等（不再覆盖）。
        Impl::LinkSlot *slot = impl_->find_link_slot(master_id);
        if (!slot) {
            slot = impl_->free_link_slot();
            if (!slot) {
                // 上限到了：宁可明确失败，也不静默丢链路（回头查不出"为什么没同步"）
                setlog("input sync: link table full (%zu masters), cannot add %ld -> %ld",
                       static_cast<size_t>(Impl::kMaxLinks), master_id, slave_id);
                if (ret)
                    *ret = 0;
                return 0;
            }
            slot->master = master_id;
            slot->count = 0;
        }
        bool exists = false;
        for (size_t i = 0; i < slot->count; ++i) {
            if (slot->slaves[i] == slave_id) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            if (slot->count >= Impl::kMaxSlaves) {
                setlog("input sync: too many slaves for master %ld (max %zu)", master_id,
                       static_cast<size_t>(Impl::kMaxSlaves));
                if (ret)
                    *ret = 0;
                return 0;
            }
            slot->slaves[slot->count++] = slave_id;
        }
    }
    ensure_worker_running();
    impl_->enabled.store(true, std::memory_order_release);
    setlog("input sync: master %ld -> slave %ld", master_id, slave_id);
    if (ret)
        *ret = 1;
    return 1;
}

long InputEventBus::sync_unlink_all(long *ret) {
    SyncWorker *worker = nullptr;
    long removed = 0;
    {
        std::lock_guard<std::mutex> lk(impl_->sync_mutex);
        removed = 0;
        for (size_t i = 0; i < Impl::kMaxLinks; ++i) {
            if (impl_->links[i].master >= 0) {
                ++removed;
                impl_->links[i].master = -1;
                impl_->links[i].count = 0;
            }
        }
        worker = impl_->worker.get();
    }
    if (worker) {
        // 收尾：先把已入队的事件放完，再停线程——"刚录完就切走"不该丢尾巴
        worker->drain(2000);
        worker->stop();
    }
    if (ret)
        *ret = removed;
    return removed;
}

void InputEventBus::ensure_worker_running() {
    impl_->ensure_worker();
}

void InputEventBus::register_backends(long instance_id, WinMouse *mouse, KeyboardBackend *keyboard) {
    if (instance_id < 0)
        return;
    std::lock_guard<std::mutex> lk(impl_->backend_mutex);
    impl_->backends[instance_id] = std::make_pair(mouse, keyboard);
    impl_->last_registered = instance_id;
}

long InputEventBus::last_registered_instance() const {
    std::lock_guard<std::mutex> lk(impl_->backend_mutex);
    return impl_->last_registered;
}

void InputEventBus::unregister_backends(long instance_id) {    std::lock_guard<std::mutex> lk(impl_->backend_mutex);
    impl_->backends.erase(instance_id);
    if (impl_->last_registered == instance_id)
        impl_->last_registered = -1;
}

long InputEventBus::backends_registered() const {
    std::lock_guard<std::mutex> lk(impl_->backend_mutex);
    return static_cast<long>(impl_->backends.size());
}

long InputEventBus::replay_on_instance(long owner_id, const InputEvent &event) {
    WinMouse *mouse = nullptr;
    KeyboardBackend *keyboard = nullptr;
    long resolved = -1;
    {
        std::lock_guard<std::mutex> lk(impl_->backend_mutex);
        long want = owner_id;
        if (want < 0) {
            // "-1 = 任意一个"：优先用当前线程正在服务的实例（脚本常见形态就是
            // "自己录、自己放"），否则退到最近注册的那个。
            want = impl_->last_registered;
            const auto self = impl_->backends.find(current_instance_id());
            if (current_instance_id() >= 0 && self != impl_->backends.end())
                want = current_instance_id();
        }
        const auto it = impl_->backends.find(want);
        if (it != impl_->backends.end()) {
            mouse = it->second.first;
            keyboard = it->second.second;
            resolved = it->first;
        }
    }
    if (resolved < 0) {
        // 静默丢弃会让"回放跑了但画面没动"变成玄学，必须留痕（只打一次太多行，
        // 这里限流：每秒最多一条）。
        static std::atomic<long> last_warn{0};
        const long now_s = static_cast<long>(::GetTickCount64() / 1000);
        long expect = last_warn.load(std::memory_order_relaxed);
        if (now_s > expect && last_warn.compare_exchange_strong(expect, now_s))
            setlog("input replay: no input backend registered for instance %ld (idle drop)", owner_id);
        return -1;
    }
    return replay_with_backends(mouse, keyboard, event) ? resolved : -1;
}

// ---- 事件分发 ----

void InputEventBus::emit(long owner_id, InputEvent event) {
    // 最外层快速退出：绝大多数脚本没开采集，热路径只花一次原子读。
    if (!impl_->enabled.load(std::memory_order_acquire))
        return;

    // owner_id<0：后端只知道"当前线程在服务哪个实例"（见 InstanceInputBinder）
    const long owner = owner_id >= 0 ? owner_id : current_instance_id();

    const auto now = SteadyClock::now();

    // 1) 录制（旁路判定：回放/回调里产生的事件不再录，否则边放边录会自激）
    if (!in_record_bypass()) {
        std::lock_guard<std::mutex> lk(impl_->record_mutex);
        if (impl_->record_file) {
            event.t = elapsed_ms(impl_->record_origin, now);
            if (event.t < 0.0)
                event.t = 0.0;
            const std::wstring line = event.to_jsonl();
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
            // 逐行 fflush：录制进程可能被脚本强杀，缓冲在崩溃时全丢。
            // 输入量级（每秒几百条）远没到需要批量写的程度。
            if (std::fwrite(utf8.data(), 1, utf8.size(), impl_->record_file) == utf8.size()) {
                std::fputc('\n', impl_->record_file);
                std::fflush(impl_->record_file);
                ++impl_->record_count;
            }
        }
    }

    // 2) 监听回调（调用方线程同步触发，与 OLA InputMonitorCallback 同构）
    InputMonitorCallback cb = nullptr;
    void *user = nullptr;
    {
        std::lock_guard<std::mutex> lk(impl_->monitor_mutex);
        cb = impl_->monitor;
        user = impl_->monitor_user;
    }
    if (cb && !in_record_bypass()) {
        // 回调里再调输入 API 会重入 emit：旁路护栏把"回调触发的输入"挡在
        // 录制/监听/投递之外，否则一次回调能放大成指数级递归输入。
        //
        // 护栏必须用**进程级**深度计数（见 g_bypass_depth 的说明）：本文件在
        // exe 与各 DLL 里各编一份，thread_local 是两个独立槽位，DLL 里置的深度
        // exe 读不到 —— 实测表现为回调里的输入没有被挡住，一路重入到上限。
        RecordBypass guard;
        try {
            cb(&event, user);
        } catch (...) {
            impl_->monitor_errors.fetch_add(1, std::memory_order_relaxed);
            setlog("input monitor: callback threw");
        }
    }

    // 3) 主从投递（异步、可丢弃；1:N 扇出——每个 slave 一份独立投递任务）
    if (in_record_bypass())
        return;

    // 注意（2026-12-12 x86 实测）：**不要**给这一段套 try/catch。emit 是热路径，
    // 本文件在 exe 与两个 DLL 里各编一份（/MT，各自静态 CRT）。一旦引入 try 块，
    // MSVC /EHa 会把局部对象登记到异常展开表，展开表本身跨模块不兼容，反而
    // 让"监听只收到 1 条事件""回放 recorded=0"这类不相关用例连锁失败。
    // 这里的正确边界在调用方：op_c_api 的 call_int 已经把异常挡在 C 边界外。
    std::vector<long> slaves;
    SyncWorker *worker = nullptr;
    {
        std::lock_guard<std::mutex> lk(impl_->sync_mutex);
        for (size_t i = 0; i < Impl::kMaxLinks; ++i) {
            const Impl::LinkSlot &ls = impl_->links[i];
            if (ls.master != owner)
                continue;
            for (size_t j = 0; j < ls.count; ++j)
                slaves.push_back(ls.slaves[j]);
            break;
        }
        worker = impl_->worker.get();
    }
    if (slaves.empty() || !worker)
        return;

    // 投递线程里不能读"当前实例"的线程局部（那里是 -1），所以 slave 用**显式 id**。
    // 注意不能用 this 捕获：worker 的生命周期独立于本次调用。
    InputEventBus *self = this;
    for (long slave : slaves) {
        SyncWorker::Job job;
        job.slave_id = slave;
        job.event = event;
        job.deliver = [self, slave](const InputEvent &ev) -> long { return self->replay_on_instance(slave, ev); };
        if (!worker->post(std::move(job)))
            impl_->sync_dropped.fetch_add(1, std::memory_order_relaxed);
    }
}

void emit_input_event(long owner_id, InputEvent event) {
    emit_via_shared_bus(owner_id, event);
}

} // namespace op::input
