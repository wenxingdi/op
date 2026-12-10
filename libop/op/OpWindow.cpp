#include "OpContext.h"
#include "OpResult.h"

#include "base/DpiContext.h"
#include "base/Utils.h"
#include "window/WindowLayout.h"

#include <libop.h>

#include <cwchar>
#include <string>
#include <vector>

#include <algorithm>
#include <functional>
#include <imm.h>
#include <mutex>
#include <regex>
#include <thread>

#undef FindWindow
#undef FindWindowEx
#undef SetWindowText

namespace {

bool parse_layout_type(long value, op::window_layout::Type &type) {
    switch (value) {
    case 0:
        type = op::window_layout::Type::Grid;
        return true;
    case 1:
        type = op::window_layout::Type::Diagonal;
        return true;
    case 2:
        type = op::window_layout::Type::Cascade;
        return true;
    default:
        setlog(L"LayoutWindows: 非法 layout_type=%ld（0=宫格 1=对角线 2=层叠）", value);
        return false;
    }
}

bool parse_size_mode(long value, op::window_layout::SizeMode &mode) {
    switch (value) {
    case 0:
        mode = op::window_layout::SizeMode::Keep;
        return true;
    case 1:
        mode = op::window_layout::SizeMode::Uniform;
        return true;
    default:
        setlog(L"LayoutWindows: 非法 size_mode=%ld（0=保持原大小 1=统一客户区大小）", value);
        return false;
    }
}

bool parse_anchor_mode(long value, op::window_layout::AnchorMode &mode) {
    switch (value) {
    case 0:
        mode = op::window_layout::AnchorMode::Window;
        return true;
    case 1:
        mode = op::window_layout::AnchorMode::Client;
        return true;
    default:
        setlog(L"LayoutWindows: 非法 anchor_mode=%ld（0=窗口外框 1=客户区）", value);
        return false;
    }
}

bool parse_window_list(const wchar_t *hwnds, std::vector<HWND> &windows) {
    if (hwnds == nullptr || hwnds[0] == L'\0') {
        setlog(L"LayoutWindows: 窗口句柄串为空");
        return false;
    }

    std::vector<std::wstring> items;
    split(hwnds, items, L"|");
    if (items.empty())
        return false;

    windows.clear();
    windows.reserve(items.size());
    for (const auto &item : items) {
        wchar_t *end = nullptr;
        const auto value = _wcstoi64(item.c_str(), &end, 0);
        if (end == item.c_str() || (end && *end != L'\0')) {
            setlog(L"LayoutWindows: 句柄串含非法项 \"%s\"（应为十进制 hwnd 竖线分隔）", item.c_str());
            return false;
        }
        if (value <= 0) {
            // HWND 0/负值必然过不了 IsWindow，拦在这里避免"前面窗口已摆好才失败"的半应用状态
            setlog(L"LayoutWindows: 句柄串含非法 hwnd 值 %lld（必须为正整数）", value);
            return false;
        }
        windows.push_back(reinterpret_cast<HWND>(static_cast<LONG_PTR>(value)));
    }

    return !windows.empty();
}

std::wstring get_window_class_name(HWND hwnd) {
    std::vector<wchar_t> buffer(256, L'\0');
    for (;;) {
        const int copied = ::GetClassNameW(hwnd, buffer.data(), static_cast<int>(buffer.size()));
        if (copied <= 0)
            return L"";
        if (static_cast<size_t>(copied) < buffer.size() - 1)
            return std::wstring(buffer.data(), static_cast<size_t>(copied));
        buffer.assign(buffer.size() * 2, L'\0');
    }
}

std::wstring get_window_title(HWND hwnd) {
    const int length = ::GetWindowTextLengthW(hwnd);
    if (length <= 0)
        return L"";

    std::vector<wchar_t> buffer(static_cast<size_t>(length) + 1, L'\0');
    const int copied = ::GetWindowTextW(hwnd, buffer.data(), static_cast<int>(buffer.size()));
    if (copied <= 0)
        return L"";
    return std::wstring(buffer.data(), static_cast<size_t>(copied));
}

LONG_PTR hwnd_result(HWND hwnd) {
    return reinterpret_cast<LONG_PTR>(hwnd);
}

// 大小写不敏感的「包含」判断：大漠的标题/类名匹配不区分大小写（Windows 窗口标题
// 本身也没有大小写语义），这里与之对齐。
bool wstring_contains_ci(const std::wstring &text, const wchar_t *needle) {
    if (!needle || !*needle)
        return true;
    const size_t len = std::wcslen(needle);
    if (text.size() < len)
        return false;
    for (size_t i = 0; i + len <= text.size(); ++i) {
        if (::_wcsnicmp(text.c_str() + i, needle, len) == 0)
            return true;
    }
    return false;
}

} // namespace

void op::Op::EnumWindow(LONG_PTR parent, const wchar_t *title, const wchar_t *class_name, long filter,
                            std::wstring &retstr) {
    m_context->window_service.EnumWindow(reinterpret_cast<HWND>(parent), title, class_name, filter, retstr);
}

void op::Op::EnumWindowByProcess(const wchar_t *process_name, const wchar_t *title, const wchar_t *class_name,
                                     long filter, std::wstring &retstring) {
    m_context->window_service.EnumWindow(nullptr, title, class_name, filter, retstring, process_name);
}

void op::Op::GetWindowThreadId(LONG_PTR hwnd, long *ret) {
    internal::set_result(ret, 0L);
    const HWND target = reinterpret_cast<HWND>(hwnd);
    if (!target || !::IsWindow(target))
        return;
    DWORD pid = 0;
    const DWORD tid = ::GetWindowThreadProcessId(target, &pid);
    internal::set_result(ret, static_cast<long>(tid));
}

// EnumWindowByProcessId：以「进程 Id」为唯一进程判据的窗口枚举。
// 不能直接复用 EnumWindow(process_name) —— 那条路径按**映像名**过滤，同一 exe 多开时
// 会把所有实例的窗口都吐出来。这里先用 OWNER/GW_OWNER 不可见性等 window API 语义
// 保持与 EnumWindow 一致，再逐窗口用 GetWindowThreadProcessId 精确比对 pid。
void op::Op::EnumWindowByProcessId(long process_id, const wchar_t *title, const wchar_t *class_name, long filter,
                                   std::wstring &retstring) {
    retstring.clear();
    if (process_id <= 0) {
        setlog(L"EnumWindowByProcessId: 非法 process_id=%ld（必须 > 0）", process_id);
        return;
    }
    const bool want_title = (filter & 1) != 0;
    const bool want_class = (filter & 2) != 0;
    const bool first_level = (filter & 4) != 0;
    const bool owner_zero = (filter & 8) != 0;
    const bool visible_only = (filter & 16) != 0;
    if (filter < 0 || filter > 31) {
        setlog(L"EnumWindowByProcessId: 非法 filter=%ld（0~31）", filter);
        return;
    }
    if (want_title && (!title || !*title)) {
        setlog(L"EnumWindowByProcessId: filter 置位按标题匹配但 title 为空");
        return;
    }
    if (want_class && (!class_name || !*class_name)) {
        setlog(L"EnumWindowByProcessId: filter 置位按类名匹配但 class_name 为空");
        return;
    }

    // 顶层枚举一律从桌面的直接子窗口开始；first_level 决定是否下钻到子窗口。
    const HWND desktop = ::GetDesktopWindow();
    std::wstring result;

    const auto match_text = [&](HWND hwnd) {
        if (want_title && !wstring_contains_ci(get_window_title(hwnd), title))
            return false;
        if (want_class && !wstring_contains_ci(get_window_class_name(hwnd), class_name))
            return false;
        return true;
    };
    const auto accept = [&](HWND hwnd) {
        if (!::IsWindow(hwnd))
            return;
        DWORD pid = 0;
        ::GetWindowThreadProcessId(hwnd, &pid);
        if (static_cast<long>(pid) != process_id)
            return;
        if (owner_zero && ::GetWindow(hwnd, GW_OWNER) != nullptr)
            return;
        if (visible_only && !::IsWindowVisible(hwnd))
            return;
        if (!match_text(hwnd))
            return;
        if (!result.empty())
            result.push_back(L',');
        result += std::to_wstring(reinterpret_cast<unsigned long long>(hwnd));
    };

    for (HWND w = ::GetWindow(desktop, GW_CHILD); w; w = ::GetWindow(w, GW_HWNDNEXT)) {
        accept(w);
        if (first_level) {
            for (HWND c = ::GetWindow(w, GW_CHILD); c; c = ::GetWindow(c, GW_HWNDNEXT))
                accept(c);
        }
    }
    retstring = result;
}

namespace {

// ---- EnumWindowSuper / FindWindowSuper 的 spec 解析 ----
//
// spec 是一串「键=值」，用 '|' 或 '&' 连接（均为「与」语义，与大漠同构）。
// 键都是大小写不敏感；值保留原样（标题/类名区分大小写匹配，与大漠一致）。
struct WindowSuperSpec {
    std::wstring class_name;
    std::wstring title;
    bool title_fuzzy = false;
    std::wstring process_name;
    long pid = 0;
    bool has_pid = false;
    LONG_PTR parent = 0;
    bool has_parent = false;
    long level = 0;
    bool has_level = false;
    bool visible = false;
    bool has_visible = false;
    bool enabled = false;
    bool has_enabled = false;
    bool regex = false;
};

bool spec_equals_ci(const std::wstring &a, const wchar_t *b) {
    return ::_wcsicmp(a.c_str(), b) == 0;
}

bool parse_window_super_spec(const wchar_t *spec, WindowSuperSpec &out) {
    if (!spec || !*spec)
        return false;
    std::wstring text(spec);
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t end = text.find_first_of(L"|&", pos);
        if (end == std::wstring::npos)
            end = text.size();
        std::wstring token = text.substr(pos, end - pos);
        pos = end + 1;
        while (!token.empty() && iswspace(token.front()))
            token.erase(token.begin());
        while (!token.empty() && iswspace(token.back()))
            token.pop_back();
        if (token.empty())
            continue;
        const size_t eq = token.find(L'=');
        if (eq == std::wstring::npos || eq == 0)
            return false; // 每个条件必须是 key=value
        const std::wstring key = token.substr(0, eq);
        std::wstring value = token.substr(eq + 1);
        if (spec_equals_ci(key, L"class")) {
            out.class_name = value;
        } else if (spec_equals_ci(key, L"title")) {
            if (!value.empty() && value.front() == L'~') {
                out.title_fuzzy = true;
                value.erase(value.begin());
            }
            out.title = value;
        } else if (spec_equals_ci(key, L"process")) {
            out.process_name = value;
        } else if (spec_equals_ci(key, L"pid")) {
            if (value.empty())
                return false;
            wchar_t *stop = nullptr;
            const long parsed = wcstol(value.c_str(), &stop, 10);
            if (!stop || *stop != L'\0' || parsed <= 0)
                return false;
            out.pid = parsed;
            out.has_pid = true;
        } else if (spec_equals_ci(key, L"parent")) {
            if (value.empty())
                return false;
            // 支持 0x 前缀与十进制
            wchar_t *stop = nullptr;
            const long long parsed = wcstoll(value.c_str(), &stop, 0);
            if (!stop || *stop != L'\0' || parsed < 0)
                return false;
            out.parent = static_cast<LONG_PTR>(parsed);
            out.has_parent = true;
        } else if (spec_equals_ci(key, L"level")) {
            if (value.empty())
                return false;
            wchar_t *stop = nullptr;
            const long parsed = wcstol(value.c_str(), &stop, 10);
            if (!stop || *stop != L'\0' || parsed < 0)
                return false;
            out.level = parsed;
            out.has_level = true;
        } else if (spec_equals_ci(key, L"visible")) {
            out.visible = value == L"1";
            out.has_visible = true;
        } else if (spec_equals_ci(key, L"enable")) {
            out.enabled = value == L"1";
            out.has_enabled = true;
        } else if (spec_equals_ci(key, L"regex")) {
            out.regex = value == L"1";
        } else {
            // 未知键：**忽略**（与 OLA 的 level 入口一致——它只认自己那几个键，
            // 其余静默丢弃）。这里不能改成"整条 spec 失效"：调用方常把一串条件
            // 混着传（含版本相关的键），一处不认识就连已知条件一起废掉，
            // 表现是"找不到窗口"，排查成本极高。真正的保护在末尾：
            // 一个已知条件都没有时仍然返回 false（不会退化成"全匹配"）。
        }
    }
    return !out.class_name.empty() || !out.title.empty() || !out.process_name.empty() || out.has_pid ||
           out.has_parent || out.has_level || out.has_visible || out.has_enabled;
}

// 窗口深度：顶层窗口（桌面的直接子窗口）为 0，其子窗口为 1，依此类推。
// 用 GetParent 逐级上溯而不是拿枚举时的层数，是因为 spec 里只会拿到单个 hwnd，
// 必须能独立算出某个窗口的绝对深度（parent= 与 level= 组合时才换算成相对深度）。
long window_depth(HWND hwnd) {
    long depth = -1;
    for (HWND w = hwnd; w; w = ::GetParent(w))
        ++depth;
    return depth;
}

// 进程名匹配（不含路径、大小写不敏感）。用 OpenProcess + QueryFullProcessImageNameW 取全路径。
bool window_process_matches(HWND hwnd, const std::wstring &exe_name) {
    DWORD pid = 0;
    ::GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0)
        return false;
    const HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return false;
    wchar_t buffer[MAX_PATH * 2] = {};
    DWORD size = static_cast<DWORD>(std::size(buffer));
    bool matched = false;
    if (::QueryFullProcessImageNameW(process, 0, buffer, &size)) {
        const wchar_t *base = std::wcsrchr(buffer, L'\\');
        base = base ? base + 1 : buffer;
        matched = spec_equals_ci(base, exe_name.c_str());
    }
    ::CloseHandle(process);
    return matched;
}

bool regex_match_ci(const std::wstring &text, const std::wstring &pattern) {
    try {
        const std::wregex re(pattern, std::regex::icase);
        return std::regex_search(text, re);
    } catch (const std::regex_error &) {
        return false;
    }
}

bool window_matches_super(HWND hwnd, const WindowSuperSpec &spec) {
    if (!hwnd || !::IsWindow(hwnd))
        return false;
    if (spec.has_visible && (::IsWindowVisible(hwnd) != 0) != spec.visible)
        return false;
    if (spec.has_enabled && (::IsWindowEnabled(hwnd) != 0) != spec.enabled)
        return false;
    if (!spec.class_name.empty() && get_window_class_name(hwnd) != spec.class_name)
        return false;
    if (!spec.title.empty()) {
        const std::wstring title = get_window_title(hwnd);
        if (spec.regex) {
            if (!regex_match_ci(title, spec.title))
                return false;
        } else if (spec.title_fuzzy) {
            if (title.find(spec.title) == std::wstring::npos)
                return false;
        } else if (title != spec.title) {
            return false;
        }
    }
    if (spec.has_pid) {
        DWORD pid = 0;
        ::GetWindowThreadProcessId(hwnd, &pid);
        if (static_cast<long>(pid) != spec.pid)
            return false;
    }
    if (!spec.process_name.empty() && !window_process_matches(hwnd, spec.process_name))
        return false;
    // parent：父句柄必须精确相等（parent=0 即"顶层窗口"，其 GetParent 为 NULL）。
    // 注意 parent 与 level 是**叠加**关系，不是互斥：早先的实现给了 level 就跳过
    // parent 校验，结果 parent=<某窗口>&level=0 会把整个桌面都吐回来。
    const LONG_PTR actual_parent = reinterpret_cast<LONG_PTR>(::GetParent(hwnd));
    if (spec.has_parent && actual_parent != spec.parent)
        return false;
    // level：窗口深度，0 = 顶层窗口。指定 parent 时按**相对 parent** 计深度
    // （0 = parent 的直接子窗口），与大漠 EnumWindowSuper 里 level 只与 parent
    // 配合使用的语义一致。默认（不给 level）不限深度 —— 否则不带 level 的 spec
    // 会静默漏掉所有子窗口，是最典型的"看着能跑但找不到窗口"。
    if (spec.has_level) {
        const long base = spec.has_parent ? window_depth(reinterpret_cast<HWND>(spec.parent)) : -1;
        if (window_depth(hwnd) - base - 1 != spec.level)
            return false;
    }
    return true;
}

void walk_windows(HWND parent, const std::function<void(HWND)> &visit) {
    for (HWND w = ::GetWindow(parent, GW_CHILD); w; w = ::GetWindow(w, GW_HWNDNEXT)) {
        visit(w);
        walk_windows(w, visit);
    }
}

} // namespace

void op::Op::EnumWindowSuper(const wchar_t *spec, long find_type, long sort, std::wstring &ret) {
    ret.clear();
    WindowSuperSpec parsed;
    if (!parse_window_super_spec(spec, parsed)) {
        setlog(L"EnumWindowSuper: spec 非法或为空：%s", spec ? spec : L"(null)");
        return;
    }
    if (find_type != 0 && find_type != 1) {
        setlog(L"EnumWindowSuper: 非法 find_type=%ld（0=列表 1=第一个）", find_type);
        return;
    }
    std::vector<HWND> hits;
    walk_windows(::GetDesktopWindow(), [&](HWND w) {
        if (window_matches_super(w, parsed))
            hits.push_back(w);
    });
    if (sort == 1) {
        // 可见且未最小化的优先，其余保持 Z 序（stable_sort 保序）
        std::stable_sort(hits.begin(), hits.end(), [](HWND a, HWND b) {
            const bool va = ::IsWindowVisible(a) && !::IsIconic(a);
            const bool vb = ::IsWindowVisible(b) && !::IsIconic(b);
            return va && !vb;
        });
    }
    std::wstring out;
    for (size_t i = 0; i < hits.size(); ++i) {
        if (i)
            out.push_back(L',');
        out += std::to_wstring(reinterpret_cast<unsigned long long>(hits[i]));
        if (find_type == 1)
            break;
    }
    ret = out;
}

void op::Op::FindWindowSuper(const wchar_t *spec, LONG_PTR hwnd, long *ret) {
    internal::set_result(ret, 0L);
    WindowSuperSpec parsed;
    if (!parse_window_super_spec(spec, parsed)) {
        setlog(L"FindWindowSuper: spec 非法或为空：%s", spec ? spec : L"(null)");
        return;
    }
    internal::set_result(ret, window_matches_super(reinterpret_cast<HWND>(hwnd), parsed) ? 1L : 0L);
}

void op::Op::ClientToScreen(LONG_PTR hwnd, long *x, long *y, long *bret) {
    internal::set_result(bret, m_context->window_service.ClientToScreen(reinterpret_cast<HWND>(hwnd), *x, *y));
}

void op::Op::FindWindow(const wchar_t *class_name, const wchar_t *title, LONG_PTR *rethwnd) {
    internal::set_result(rethwnd, hwnd_result(m_context->window_service.FindWindow(class_name, title)));
}

void op::Op::FindWindowByProcess(const wchar_t *process_name, const wchar_t *class_name, const wchar_t *title,
                                     LONG_PTR *rethwnd) {

    HWND hwnd = nullptr;
    m_context->window_service.FindWindowByProcess(class_name, title, hwnd, process_name);
    internal::set_result(rethwnd, hwnd_result(hwnd));
}

void op::Op::FindWindowByProcessId(long process_id, const wchar_t *class_name, const wchar_t *title,
                                       LONG_PTR *rethwnd) {
    HWND hwnd = nullptr;
    m_context->window_service.FindWindowByProcess(class_name, title, hwnd, NULL, process_id);
    internal::set_result(rethwnd, hwnd_result(hwnd));
}

void op::Op::FindWindowEx(LONG_PTR parent, const wchar_t *class_name, const wchar_t *title, LONG_PTR *rethwnd) {
    internal::set_result(
        rethwnd, hwnd_result(m_context->window_service.FindWindowEx(reinterpret_cast<HWND>(parent), class_name, title)));
}

void op::Op::GetClientRect(LONG_PTR hwnd, long *x1, long *y1, long *x2, long *y2, long *nret) {
    long left = 0;
    long top = 0;
    long right = 0;
    long bottom = 0;
    auto target = reinterpret_cast<HWND>(static_cast<LONG_PTR>(hwnd));
    internal::set_result(nret, m_context->window_service.GetClientRect(target, left, top, right, bottom));
    // 最小化窗口的矩形是 -32000 哨兵值。它会被调用方当作正常尺寸继续参与
    // 坐标换算与裁剪，结果是一个巨大的负数（表现为"坐标全乱"），而这里
    // 是唯一能提前说明原因的地方。
    if (target && ::IsIconic(target)) {
        setlog(L"get_client_rect: hwnd=%p is minimized, the rect is a -32000 sentinel; restore it first",
               static_cast<void *>(target));
    }
    internal::set_result(x1, left);
    internal::set_result(y1, top);
    internal::set_result(x2, right);
    internal::set_result(y2, bottom);
}

void op::Op::GetClientSize(LONG_PTR hwnd, long *width, long *height, long *nret) {
    long client_width = 0;
    long client_height = 0;
    internal::set_result(
        nret, m_context->window_service.GetClientSize(reinterpret_cast<HWND>(hwnd), client_width, client_height));
    internal::set_result(width, client_width);
    internal::set_result(height, client_height);
}

void op::Op::GetForegroundFocus(LONG_PTR *rethwnd) {
    internal::set_result(rethwnd, hwnd_result(::GetFocus()));
}

void op::Op::GetForegroundWindow(LONG_PTR *rethwnd) {
    internal::set_result(rethwnd, hwnd_result(::GetForegroundWindow()));
}

void op::Op::GetMousePointWindow(LONG_PTR *rethwnd) {
    //::Sleep(2000);
    HWND hwnd = nullptr;
    m_context->window_service.GetMousePointWindow(hwnd);
    internal::set_result(rethwnd, hwnd_result(hwnd));
}

void op::Op::GetPointWindow(long x, long y, LONG_PTR *rethwnd) {
    HWND hwnd = nullptr;
    m_context->window_service.GetMousePointWindow(hwnd, x, y);
    internal::set_result(rethwnd, hwnd_result(hwnd));
}

void op::Op::GetSpecialWindow(long flag, LONG_PTR *rethwnd) {
    internal::set_result(rethwnd, 0);
    if (flag == 0)
        internal::set_result(rethwnd, hwnd_result(GetDesktopWindow()));
    else if (flag == 1) {
        internal::set_result(rethwnd, hwnd_result(::FindWindowW(L"Shell_TrayWnd", NULL)));
    }
}

void op::Op::GetWindow(LONG_PTR hwnd, long flag, LONG_PTR *nret) {
    HWND target = nullptr;
    m_context->window_service.GetWindow(reinterpret_cast<HWND>(hwnd), flag, target);
    internal::set_result(nret, hwnd_result(target));
}

void op::Op::GetWindowClass(LONG_PTR hwnd, std::wstring &retstring) {
    retstring = get_window_class_name(reinterpret_cast<HWND>(static_cast<LONG_PTR>(hwnd)));
}

void op::Op::GetWindowRect(LONG_PTR hwnd, long *x1, long *y1, long *x2, long *y2, long *nret) {
    RECT winrect = {};
    HWND target = reinterpret_cast<HWND>(static_cast<LONG_PTR>(hwnd));
    LONG ok = 0;
    {
        // 与 GetClientRect 同口径（窗口自身 DPI 上下文）。两者混用口径会让
        // 「边框宽度 = client.x - window.left」算出负数或翻倍。
        const win32::dpi_context_scope scope(target);
        ok = ::GetWindowRect(target, &winrect);
    }
    internal::set_result(nret, ok);
    internal::set_result(x1, winrect.left);
    internal::set_result(y1, winrect.top);
    internal::set_result(x2, winrect.right);
    internal::set_result(y2, winrect.bottom);
}

void op::Op::GetWindowState(LONG_PTR hwnd, long flag, long *rethwnd) {
    internal::set_result(rethwnd,
                         m_context->window_service.GetWindowState(reinterpret_cast<HWND>(static_cast<LONG_PTR>(hwnd)), flag));
}

void op::Op::GetWindowTitle(LONG_PTR hwnd, std::wstring &rettitle) {
    rettitle = get_window_title(reinterpret_cast<HWND>(static_cast<LONG_PTR>(hwnd)));
}

void op::Op::MoveWindow(LONG_PTR hwnd, long x, long y, long *nret) {
    RECT winrect;
    HWND target = reinterpret_cast<HWND>(static_cast<LONG_PTR>(hwnd));
    ::GetWindowRect(target, &winrect);
    int width = winrect.right - winrect.left;
    int height = winrect.bottom - winrect.top;
    internal::set_result(nret, ::MoveWindow(target, x, y, width, height, false));
}

void op::Op::ScreenToClient(LONG_PTR hwnd, long *x, long *y, long *nret) {
    HWND target = reinterpret_cast<HWND>(static_cast<LONG_PTR>(hwnd));
    POINT point;
    point.x = x ? *x : 0;
    point.y = y ? *y : 0;
    // 入参是调用方视角的屏幕坐标（宿主 DPI 口径），输出必须是「帧口径」客户区坐标
    // —— 与 Capture/FindPic/Ocr 的区域共用同一套像素空间，否则 DPI 不感知的目标
    // 上会把框选的屏幕坐标原样当成帧坐标，区域整体偏大 1.5 倍。
    const POINT frame = win32::screen_to_client_frame(target, point);
    internal::set_result(nret, (target && ::IsWindow(target)) ? 1L : 0L);
    internal::set_result(x, frame.x);
    internal::set_result(y, frame.y);
}

void op::Op::SetClientSize(LONG_PTR hwnd, long width, long height, long *nret) {
    internal::set_result(nret, m_context->window_service.SetWindowSize(reinterpret_cast<HWND>(static_cast<LONG_PTR>(hwnd)),
                                                                       width, height));
}

void op::Op::SetWindowState(LONG_PTR hwnd, long flag, long *nret) {
    internal::set_result(nret,
                         m_context->window_service.SetWindowState(reinterpret_cast<HWND>(static_cast<LONG_PTR>(hwnd)), flag));
}

void op::Op::SetWindowSize(LONG_PTR hwnd, long width, long height, long *nret) {
    internal::set_result(nret, m_context->window_service.SetWindowSize(reinterpret_cast<HWND>(static_cast<LONG_PTR>(hwnd)),
                                                                       width, height, 1));
}

void op::Op::LayoutWindows(const wchar_t *hwnds, long layout_type, long columns, long start_x, long start_y,
                                long gap_x, long gap_y, long size_mode, long window_width, long window_height,
                                long anchor_mode, long *ret) {
    internal::set_result(ret, 0L);

    std::vector<HWND> windows;
    if (!parse_window_list(hwnds, windows))
        return;

    op::window_layout::Options options;
    if (!parse_layout_type(layout_type, options.type))
        return;
    if (!parse_size_mode(size_mode, options.size_mode))
        return;
    if (!parse_anchor_mode(anchor_mode, options.anchor_mode))
        return;

    options.columns = columns;
    options.start_x = start_x;
    options.start_y = start_y;
    options.gap_x = gap_x;
    options.gap_y = gap_y;
    options.window_width = window_width;
    options.window_height = window_height;

    internal::set_result(ret, op::window_layout::Layout(windows, options));
}

void op::Op::SetWindowText(LONG_PTR hwnd, const wchar_t *title, long *nret) {
    internal::set_result(nret, ::SetWindowTextW(reinterpret_cast<HWND>(static_cast<LONG_PTR>(hwnd)), title));
}

void op::Op::SetWindowTransparent(LONG_PTR hwnd, long trans, long *nret) {
    internal::set_result(nret,
                         m_context->window_service.SetWindowTransparent(reinterpret_cast<HWND>(static_cast<LONG_PTR>(hwnd)),
                                                                        trans));
}

void op::Op::SendString(LONG_PTR hwnd, const wchar_t *str, long *ret) {
    internal::set_result(ret, m_context->window_service.SendString(reinterpret_cast<HWND>(static_cast<LONG_PTR>(hwnd)), str));
}

void op::Op::SendStringIme(LONG_PTR hwnd, const wchar_t *str, long *ret) {
    internal::set_result(ret,
                         m_context->window_service.SendStringIme(reinterpret_cast<HWND>(static_cast<LONG_PTR>(hwnd)), str));
}

namespace {

// ---------------- 窗口几何锁 ----------------
// 守护线程 50ms 轮询:锁定项的窗口被外部移动/缩放时自动拉回锚点矩形。
// 设计取舍:跨进程子类化 WM_WINDOWPOSCHANGED 需要注入 DLL,轮询 + SetWindowPos 足够且零注入。
struct GeoLockEntry {
    HWND hwnd = nullptr;
    bool lock_pos = false;
    bool lock_size = false;
    bool orig_style_saved = false;
    LONG_PTR orig_style = 0;
    RECT anchor = {};
};

std::mutex g_geo_lock_mtx;
std::vector<GeoLockEntry> g_geo_locks;
std::thread g_geo_lock_thread;
std::once_flag g_geo_lock_thread_once;

void geo_lock_worker() {
    for (;;) {
        Sleep(50);
        std::vector<GeoLockEntry> snapshot;
        {
            std::lock_guard<std::mutex> lk(g_geo_lock_mtx);
            snapshot = g_geo_locks;
        }
        for (auto it = snapshot.begin(); it != snapshot.end(); ++it) {
            if (!IsWindow(it->hwnd))
                continue; // 窗口已销毁:条目由下次解锁/开关调用清理
            RECT now = {};
            if (!::GetWindowRect(it->hwnd, &now))
                continue;
            const LONG want_w = it->anchor.right - it->anchor.left;
            const LONG want_h = it->anchor.bottom - it->anchor.top;
            const LONG want_x = it->lock_pos ? it->anchor.left : now.left;
            const LONG want_y = it->lock_pos ? it->anchor.top : now.top;
            const LONG want_cx = it->lock_size ? want_w : now.right - now.left;
            const LONG want_cy = it->lock_size ? want_h : now.bottom - now.top;
            if (want_x != now.left || want_y != now.top || want_cx != now.right - now.left ||
                want_cy != now.bottom - now.top) {
                // 注意:SetWindowPos 会同步向目标窗口发送 WM_WINDOWPOSCHANGED,
                // 目标线程消息循环不活动(如测试中纯 Sleep)时回弹会延迟到其恢复泵消息后——与 DM/AJ 行为一致。
                SetWindowPos(it->hwnd, nullptr, want_x, want_y, want_cx, want_cy,
                             SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSENDCHANGING);
            }
        }
    }
}

GeoLockEntry *geo_lock_find_locked(HWND hwnd) {
    for (auto &e : g_geo_locks) {
        if (e.hwnd == hwnd)
            return &e;
    }
    return nullptr;
}

void geo_lock_ensure_thread() {
    std::call_once(g_geo_lock_thread_once, []() { g_geo_lock_thread = std::thread(geo_lock_worker); });
}

// 返回 false 表示该条目已无任何锁标志,调用方应删除
bool geo_lock_prune(GeoLockEntry &e) { return !e.lock_pos && !e.lock_size && !e.orig_style_saved; }

// ---------------- 锁内助手（第十二批 OP5）：三个公开函数的公共骨架 ----------------
// 注意：均要求调用方已持有 g_geo_lock_mtx。

// 取条目；create 为 true 且无条目时新建（anchor_on_create 控制是否立即锚定当前矩形，
// DisableMinMax 不需要锚点）。create 为 false 时纯查找，不会凭空产生条目
// （disable 路径不得为不存在的窗口创建空条目）。
GeoLockEntry *geo_lock_entry_locked(HWND target, bool create, bool anchor_on_create) {
    GeoLockEntry *e = geo_lock_find_locked(target);
    if (!e && create) {
        g_geo_locks.push_back(GeoLockEntry{});
        e = &g_geo_locks.back();
        e->hwnd = target;
        if (anchor_on_create)
            ::GetWindowRect(target, &e->anchor);
    }
    return e;
}

// 条目已无任何锁标志时从表中删除。
void geo_lock_drop_locked(HWND target) {
    GeoLockEntry *e = geo_lock_find_locked(target);
    if (e && geo_lock_prune(*e)) {
        auto it = std::find_if(g_geo_locks.begin(), g_geo_locks.end(),
                               [&](const GeoLockEntry &x) { return x.hwnd == target; });
        if (it != g_geo_locks.end())
            g_geo_locks.erase(it);
    }
}

// ---------------- 输入法(imm32 动态加载,免改链接库) ----------------
struct ImmApi {
    HMODULE mod = nullptr;
    HIMC(WINAPI *get_context)(HWND) = nullptr;
    BOOL(WINAPI *set_open_status)(HIMC, BOOL) = nullptr;
    BOOL(WINAPI *release_context)(HWND, HIMC) = nullptr;
    BOOL(WINAPI *associate_context_ex)(HWND, HIMC, DWORD) = nullptr;
    bool ready = false;
};

ImmApi &imm_api() {
    static ImmApi api = [] {
        ImmApi a;
        a.mod = LoadLibraryW(L"imm32.dll");
        if (a.mod) {
            a.get_context = reinterpret_cast<HIMC(WINAPI *)(HWND)>(GetProcAddress(a.mod, "ImmGetContext"));
            a.set_open_status =
                reinterpret_cast<BOOL(WINAPI *)(HIMC, BOOL)>(GetProcAddress(a.mod, "ImmSetOpenStatus"));
            a.release_context =
                reinterpret_cast<BOOL(WINAPI *)(HWND, HIMC)>(GetProcAddress(a.mod, "ImmReleaseContext"));
            a.associate_context_ex = reinterpret_cast<BOOL(WINAPI *)(HWND, HIMC, DWORD)>(
                GetProcAddress(a.mod, "ImmAssociateContextEx"));
            a.ready = a.get_context && a.set_open_status && a.release_context;
        }
        return a;
    }();
    return api;
}

} // namespace

void op::Op::LockWindowPosition(LONG_PTR hwnd, long enable, long *ret) {
    internal::set_result(ret, 0L);
    HWND target = reinterpret_cast<HWND>(static_cast<LONG_PTR>(hwnd));
    if (!target || !IsWindow(target))
        return;

    geo_lock_ensure_thread();
    std::lock_guard<std::mutex> lk(g_geo_lock_mtx);
    GeoLockEntry *e = geo_lock_entry_locked(target, enable != 0, false);
    if (enable) {
        if (!e->lock_pos) {
            // 新建条目或重新启用时锚定当前位置(避免旧锚点残留)
            ::GetWindowRect(target, &e->anchor);
        }
        e->lock_pos = true;
    } else if (e) {
        e->lock_pos = false;
        geo_lock_drop_locked(target);
    }
    internal::set_result(ret, 1L);
}

void op::Op::LockWindowSize(LONG_PTR hwnd, long enable, long *ret) {
    internal::set_result(ret, 0L);
    HWND target = reinterpret_cast<HWND>(static_cast<LONG_PTR>(hwnd));
    if (!target || !IsWindow(target))
        return;

    geo_lock_ensure_thread();
    std::lock_guard<std::mutex> lk(g_geo_lock_mtx);
    GeoLockEntry *e = geo_lock_entry_locked(target, enable != 0, false);
    if (enable) {
        if (!e->lock_size) {
            // 新建条目或重新启用时锚定当前位置(避免旧锚点残留)
            ::GetWindowRect(target, &e->anchor);
        }
        e->lock_size = true;
    } else if (e) {
        e->lock_size = false;
        geo_lock_drop_locked(target);
    }
    internal::set_result(ret, 1L);
}

void op::Op::DisableMinMax(LONG_PTR hwnd, long enable, long *ret) {
    internal::set_result(ret, 0L);
    HWND target = reinterpret_cast<HWND>(static_cast<LONG_PTR>(hwnd));
    if (!target || !IsWindow(target))
        return;

    constexpr LONG_PTR kMask = WS_MAXIMIZEBOX | WS_MINIMIZEBOX;
    std::lock_guard<std::mutex> lk(g_geo_lock_mtx);
    if (enable) {
        GeoLockEntry *e = geo_lock_entry_locked(target, true, false);
        if (!e->orig_style_saved) {
            e->orig_style = GetWindowLongPtrW(target, GWL_STYLE);
            e->orig_style_saved = true;
        }
        SetWindowLongPtrW(target, GWL_STYLE, e->orig_style & ~kMask);
    } else {
        // 纯查找不新建；恢复原始样式,若位置/尺寸锁已不存在则删除条目
        GeoLockEntry *e = geo_lock_find_locked(target);
        if (e && e->orig_style_saved) {
            SetWindowLongPtrW(target, GWL_STYLE, e->orig_style);
            e->orig_style = 0;
            e->orig_style_saved = false;
            geo_lock_drop_locked(target);
        }
    }
    SetWindowPos(target, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    internal::set_result(ret, 1L);
}

void op::Op::SetIme(LONG_PTR hwnd, long enable, long *ret) {
    internal::set_result(ret, 0L);
    HWND target = reinterpret_cast<HWND>(static_cast<LONG_PTR>(hwnd));
    if (!target || !IsWindow(target))
        return;

    ImmApi &api = imm_api();
    if (!api.ready)
        return;

    HIMC himc = api.get_context(target);
    if (himc) {
        api.set_open_status(himc, enable ? TRUE : FALSE);
        api.release_context(target, himc);
        internal::set_result(ret, 1L);
        return;
    }
    // 窗口尚无输入上下文:关闭时直接取消其默认 IME 关联
    if (!enable && api.associate_context_ex) {
        if (api.associate_context_ex(target, nullptr, IACE_DEFAULT))
            internal::set_result(ret, 1L);
    }
}

void op::Op::GetWindowScale(LONG_PTR hwnd, std::wstring &retstr) {
    retstr.clear();
    HWND target = reinterpret_cast<HWND>(static_cast<LONG_PTR>(hwnd));
    if (!target || !IsWindow(target))
        return;

    // GetDpiForWindow 对 DPI 不感知的窗口恒返 96（系统按 96dpi 记录它），但那不代表
    // 它在屏幕上没被放大 —— 150% 系统上它被拉伸 1.5 倍显示，实测「宿主/窗口」像素比
    // 就是 1.5，而旧实现报 1.00，凡依赖此值做换算的调用方全错。所以优先用实测比例，
    // 量不出来（1.0，即窗口与当前线程同上下文）时再退回 DPI 推算 —— 两者在普通
    // DPI 感知窗口上给出同一个数，不会回归。
    double scale = win32::window_pixel_scale(target);
    if (scale == 1.0) {
        // 优先 GetDpiForWindow（与 OpRuntime::GetDPI 用 GetDpiForSystem 同口径，
        // 均要求 Win10 1607+，本仓库已以此为基线）；退化到窗口所在显示器 DPI。
        UINT dpi = ::GetDpiForWindow(target);
        if (dpi == 0) {
            HMONITOR monitor = ::MonitorFromWindow(target, MONITOR_DEFAULTTONEAREST);
            const HMODULE shcore = ::LoadLibraryW(L"Shcore.dll");
            if (shcore) {
                typedef HRESULT(WINAPI * GetDpiForMonitor_t)(HMONITOR, int, UINT *, UINT *);
                const auto get_dpi_for_monitor =
                    reinterpret_cast<GetDpiForMonitor_t>(::GetProcAddress(shcore, "GetDpiForMonitor"));
                UINT dpi_x = 0, dpi_y = 0;
                if (get_dpi_for_monitor && SUCCEEDED(get_dpi_for_monitor(monitor, 0, &dpi_x, &dpi_y)))
                    dpi = dpi_x;
                ::FreeLibrary(shcore);
            }
        }
        if (dpi == 0)
            dpi = 96;
        scale = dpi / 96.0;
    }

    wchar_t buf[16] = {};
    swprintf(buf, L"%.2f", scale);
    retstr = buf;
}
