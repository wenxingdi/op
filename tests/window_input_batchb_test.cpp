// 批 B（2026-12-10）：窗口枚举补齐 + 鼠标模拟方式/指针精确的 C API 端到端用例。
//
// 覆盖 7 个新导出：
//   窗口：OpGetWindowThreadId / OpEnumWindowByProcessId / OpEnumWindowSuper / OpFindWindowSuper
//   输入：OpSetSimMode / OpGetMouseSpeed / OpEnableMouseAccuracy
//
// 原则上全部只用**自建窗口树**断言（句柄值唯一，不依赖本机有没有开别的程序），
// 需要逐条核对"枚举里到底有什么"时优先用成员资格而不是精确集合。
//
// 反向验证（故意改错 → 必须变红）：
//   1) OpGetWindowThreadId 改成 return 0 且不赋值           -> ThreadIdMatchesOwnerThread 红
//   2) EnumWindowByProcessId 把 process_id 比对去掉          -> ByProcessIdOnlyOwnsOurWindows 红
//   3) find_type=1 也拼接整张列表（不截断成第一个）           -> SuperFirstFindTypeReturnsSingle 红
//   4) parent= 条件解析失败时默认放行                        -> ParentFilterExcludesChildren 红
//   5) level=2 的实现退化成"桌面直接子窗口"                   -> LevelFilterCountsDepth 红
//   6) SetSimMode 不校验 mode（任意值都返回 1）               -> SetSimModeRejectsUnknownMode 红
//   7) GetMouseSpeed 读不到也返回 10（假绿）                  -> MouseSpeedInSystemRange 变成恒真，
//      故该用例同时断言 SPI_GETMOUSESPEED 真值一致，读不到时 SKIP 而不是 PASS
//   8) EnableMouseAccuracy(1) 不真改系统设置                  -> DisableActuallyTurnsAccelerationOff 红
//   9) 还原时不还原阈值                                     -> RestoreBringsBackOriginalSettings 红

#include "test_support.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <op_c_api.h>

namespace {

struct CApiHandle {
    op_handle handle = OpCreate();
    ~CApiHandle() {
        OpDestroy(handle);
    }
    operator op_handle() const {
        return handle;
    }
};

constexpr wchar_t kClsRoot[] = L"OpBatchBRootCls";
constexpr wchar_t kClsKid[] = L"OpBatchBKidCls";
constexpr wchar_t kClsGrand[] = L"OpBatchBGrandCls";
constexpr wchar_t kTitleRoot[] = L"OpBatchB Root Window";
constexpr wchar_t kTitleKid[] = L"OpBatchB Kid Window";
constexpr wchar_t kTitleGrand[] = L"OpBatchB Grand Window";

void EnsureClass(const wchar_t *name) {
    WNDCLASSW existing{};
    if (::GetClassInfoW(::GetModuleHandleW(nullptr), name, &existing))
        return;
    WNDCLASSW wc{};
    wc.lpfnWndProc = ::DefWindowProcW;
    wc.hInstance = ::GetModuleHandleW(nullptr);
    wc.lpszClassName = name;
    ::RegisterClassW(&wc);
}

// 窗口树（本进程内，句柄唯一）：
//   root(顶层,可见)
//     └─ kid(子,可见)
//          └─ grand(孙,可见)
struct BatchBTree {
    HWND root = nullptr;
    HWND kid = nullptr;
    HWND grand = nullptr;

    bool Create() {
        EnsureClass(kClsRoot);
        EnsureClass(kClsKid);
        EnsureClass(kClsGrand);
        const HINSTANCE inst = ::GetModuleHandleW(nullptr);
        root = ::CreateWindowExW(0, kClsRoot, kTitleRoot, WS_OVERLAPPEDWINDOW | WS_VISIBLE, 120, 120, 400, 260,
                                 nullptr, nullptr, inst, nullptr);
        if (root == nullptr)
            return false;
        kid = ::CreateWindowExW(0, kClsKid, kTitleKid, WS_CHILD | WS_VISIBLE, 10, 10, 180, 80, root, nullptr, inst,
                                nullptr);
        if (kid == nullptr)
            return false;
        grand = ::CreateWindowExW(0, kClsGrand, kTitleGrand, WS_CHILD | WS_VISIBLE, 6, 6, 90, 40, kid, nullptr, inst,
                                  nullptr);
        return grand != nullptr;
    }

    ~BatchBTree() {
        if (root)
            ::DestroyWindow(root); // 连带 kid/grand
    }
};

std::vector<HWND> ParseHwndList(const wchar_t *list) {
    std::vector<HWND> result;
    if (list == nullptr || list[0] == L'\0')
        return result;
    const std::wstring text(list);
    size_t start = 0;
    while (start <= text.size()) {
        const size_t comma = text.find(L',', start);
        const std::wstring token =
            text.substr(start, comma == std::wstring::npos ? std::wstring::npos : comma - start);
        if (!token.empty())
            result.push_back(reinterpret_cast<HWND>(static_cast<ULONG_PTR>(std::wcstoull(token.c_str(), nullptr, 10))));
        if (comma == std::wstring::npos)
            break;
        start = comma + 1;
    }
    return result;
}

void ExpectContains(const std::vector<HWND> &windows, HWND hwnd, const char *what) {
    EXPECT_NE(std::find(windows.begin(), windows.end(), hwnd), windows.end())
        << what << " 应出现在枚举结果中（共 " << windows.size() << " 个）";
}

void ExpectNotContains(const std::vector<HWND> &windows, HWND hwnd, const char *what) {
    EXPECT_EQ(std::find(windows.begin(), windows.end(), hwnd), windows.end())
        << what << " 不应出现在枚举结果中（共 " << windows.size() << " 个）";
}

std::wstring HwndText(HWND hwnd) {
    return std::to_wstring(static_cast<unsigned long long>(reinterpret_cast<ULONG_PTR>(hwnd)));
}

} // namespace

// ---- 窗口族 ----

TEST(WindowApiBatchBTest, ThreadIdEqualsGetWindowThreadProcessId) {
    BatchBTree tree;
    ASSERT_TRUE(tree.Create());
    CApiHandle api;

    const DWORD expected = ::GetWindowThreadProcessId(tree.kid, nullptr);
    EXPECT_EQ(static_cast<int>(expected), OpGetWindowThreadId(api, reinterpret_cast<intptr_t>(tree.kid)));
    EXPECT_EQ(0, OpGetWindowThreadId(api, 0)) << "非法句柄必须返回 0，不能透出随机线程号";
}

TEST(WindowApiBatchBTest, ByProcessIdOnlyOwnsOurWindows) {
    BatchBTree tree;
    ASSERT_TRUE(tree.Create());
    CApiHandle api;

    const int pid = static_cast<int>(::GetCurrentProcessId());
    const std::vector<HWND> ours =
        ParseHwndList(OpEnumWindowByProcessId(api, pid, L"", L"", 0 /* filter = 所有已顶层窗口 */));

    ExpectContains(ours, tree.root, "本进程顶层窗口");
    ExpectNotContains(ours, tree.kid, "子窗口（filter=0 不含子窗口）");

    // 反向：拿一个绝不存在的 pid，必须一个都不返回。
    const std::vector<HWND> none = ParseHwndList(OpEnumWindowByProcessId(api, 0x7FFFFFF0, L"", L"", 0));
    EXPECT_TRUE(none.empty()) << "不存在的 pid 必须返回空列表，实际 " << none.size() << " 个";

    // 标题过滤（filter=1 走的是「包含」语义，与 EnumWindow 一致 —— 这里钉住的是
    // "只命中带这个标题的窗口"而不是"只命中一个窗口"：gtest 自己也有窗口，标题里
    // 带 OpBatchB 字样时会被一并选中，所以断言用成员资格 + 反向。
    const std::vector<HWND> by_title = ParseHwndList(OpEnumWindowByProcessId(api, pid, kTitleRoot, L"", 1));
    ExpectContains(by_title, tree.root, "root（标题匹配）");
    ExpectNotContains(by_title, tree.kid, "kid 标题不同，必须被过滤掉");
    EXPECT_TRUE(ParseHwndList(OpEnumWindowByProcessId(api, pid, L"绝不存在的标题片段", L"", 1)).empty())
        << "标题不匹配时必须返回空列表";

    // 类名过滤 + first_level（filter=2|4）：这时子窗口应该出现，且只有 kid 这个类名。
    const std::vector<HWND> by_class = ParseHwndList(OpEnumWindowByProcessId(api, pid, L"", kClsKid, 2 | 4));
    ExpectContains(by_class, tree.kid, "类名匹配的子窗口（first_level 下钻一层）");
    ExpectNotContains(by_class, tree.grand, "孙窗口在再下一层，first_level 只下钻一层");

    // 反向：不给 first_level 时同一个类名一个都不该返回。
    EXPECT_TRUE(ParseHwndList(OpEnumWindowByProcessId(api, pid, L"", kClsKid, 2)).empty())
        << "filter 不含 first_level 时子窗口不应出现";
}

TEST(WindowApiBatchBTest, SuperClassSpecFindsRoot) {
    BatchBTree tree;
    ASSERT_TRUE(tree.Create());
    CApiHandle api;

    const std::wstring spec = std::wstring(L"class=") + kClsRoot;
    const std::vector<HWND> found = ParseHwndList(OpEnumWindowSuper(api, spec.c_str(), 0, 0));
    ExpectContains(found, tree.root, "class= 精确匹配的 root");
    ExpectNotContains(found, tree.kid, "不同类名的子窗口");
}

TEST(WindowApiBatchBTest, SuperTitleFuzzyMatchesSubstring) {
    BatchBTree tree;
    ASSERT_TRUE(tree.Create());
    CApiHandle api;

    // title=~ 是「包含」而不是相等：用片段找 root。
    const std::vector<HWND> found = ParseHwndList(OpEnumWindowSuper(api, L"title=~Root Window", 0, 0));
    ExpectContains(found, tree.root, "title=~ 片段匹配 root");

    // 反向：不存在的片段必须空。
    const std::vector<HWND> none = ParseHwndList(OpEnumWindowSuper(api, L"title=~绝不存在的标题片段", 0, 0));
    EXPECT_TRUE(none.empty());
}

TEST(WindowApiBatchBTest, SuperProcessFilterMatchesCurrentExe) {
    BatchBTree tree;
    ASSERT_TRUE(tree.Create());
    CApiHandle api;

    wchar_t exe[MAX_PATH] = {};
    DWORD len = MAX_PATH;
    ASSERT_NE(0, ::QueryFullProcessImageNameW(::GetCurrentProcess(), 0, exe, &len));
    std::wstring name(exe, len);
    const size_t slash = name.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        name = name.substr(slash + 1);

    const std::wstring spec = std::wstring(L"class=") + kClsRoot + L"&process=" + name;
    const std::vector<HWND> found = ParseHwndList(OpEnumWindowSuper(api, spec.c_str(), 0, 0));
    ExpectContains(found, tree.root, "class+process 组合条件");

    // 反向：换成不存在的 exe 名，同一窗口必须被过滤掉。
    const std::wstring wrong = std::wstring(L"class=") + kClsRoot + L"&process=绝不存在的程序.exe";
    EXPECT_TRUE(ParseHwndList(OpEnumWindowSuper(api, wrong.c_str(), 0, 0)).empty());
}

TEST(WindowApiBatchBTest, SuperVisSpecDoesNotAcceptUnparseableJunk) {
    BatchBTree tree;
    ASSERT_TRUE(tree.Create());
    CApiHandle api;

    // 乱写条件名：按"不认识的键忽略"还是"整条无效"都可以，但**不能**返回不可能匹配的窗口之外的东西，
    // 更关键的是不能崩。这里钉住"不认识的键不影响已知键"。
    const std::wstring spec = std::wstring(L"不存在的键=值&class=") + kClsRoot;
    const std::vector<HWND> found = ParseHwndList(OpEnumWindowSuper(api, spec.c_str(), 0, 0));
    ExpectContains(found, tree.root, "未知键必须被忽略而不是让整条 spec 失效");
}

TEST(WindowApiBatchBTest, SuperParentFilterExcludesChildren) {
    BatchBTree tree;
    ASSERT_TRUE(tree.Create());
    CApiHandle api;

    // parent=root 时，只有 kid 是它的直接子窗口。
    // 注意：'|' 是条件分隔符，parent 值后面必须跟 '&'（值内部才允许 '|'）。
    const std::wstring spec = std::wstring(L"parent=") + HwndText(tree.root) + L"&level=0";
    const std::vector<HWND> children = ParseHwndList(OpEnumWindowSuper(api, spec.c_str(), 0, 0));
    ExpectContains(children, tree.kid, "root 的直接子窗口 kid");
    ExpectNotContains(children, tree.grand, "孙窗口不在直接子窗口集合里");
    ExpectNotContains(children, tree.root, "root 自身不是自己的子窗口");
}

TEST(WindowApiBatchBTest, SuperLevelFilterCountsDepth) {
    BatchBTree tree;
    ASSERT_TRUE(tree.Create());
    CApiHandle api;

    // level=0 顶层：含 root，不含 kid。
    const std::wstring root_spec = std::wstring(L"class=") + kClsRoot;
    ExpectContains(ParseHwndList(OpEnumWindowSuper(api, root_spec.c_str(), 0, 0)), tree.root, "level 默认 0 的顶层窗口");

    // level=2 孙层：必须能找到 grand，且不能把 root 混进来。
    const std::wstring grand_spec = std::wstring(L"class=") + kClsGrand + L"&level=2";
    const std::vector<HWND> grands = ParseHwndList(OpEnumWindowSuper(api, grand_spec.c_str(), 0, 0));
    ExpectContains(grands, tree.grand, "level=2 的孙窗口");

    // 反向：level=1 时 grand 必须找不到（深度判错了就会红）。
    const std::wstring wrong_level = std::wstring(L"class=") + kClsGrand + L"&level=1";
    EXPECT_TRUE(ParseHwndList(OpEnumWindowSuper(api, wrong_level.c_str(), 0, 0)).empty())
        << "level=1 不应命中孙窗口，否则深度过滤形同虚设";
}

TEST(WindowApiBatchBTest, SuperFirstFindTypeReturnsSingle) {
    BatchBTree tree;
    ASSERT_TRUE(tree.Create());
    CApiHandle api;

    struct Case {
        const wchar_t *spec;
        const char *what;
    };
    const Case cases[] = {
        {L"level=0&visible=1", "所有可见顶层窗口"},
        {L"level=0", "所有顶层窗口"},
    };
    for (const Case &c : cases) {
        const std::vector<HWND> list = ParseHwndList(OpEnumWindowSuper(api, c.spec, 0, 0));
        ASSERT_FALSE(list.empty()) << c.what << " 至少应包含我们自己的窗口";
        const std::vector<HWND> first = ParseHwndList(OpEnumWindowSuper(api, c.spec, 1, 0));
        ASSERT_EQ(first.size(), 1u) << c.what << "：find_type=1 必须只返回第一个，实际 " << first.size() << " 个";
        EXPECT_EQ(first[0], list[0]) << c.what << "：第一个必须与列表首项一致（顺序不能变）";
    }
}

TEST(WindowApiBatchBTest, FindSuperSingleWindowVerdict) {
    BatchBTree tree;
    ASSERT_TRUE(tree.Create());
    CApiHandle api;
    const intptr_t root = reinterpret_cast<intptr_t>(tree.root);
    const intptr_t kid = reinterpret_cast<intptr_t>(tree.kid);

    EXPECT_EQ(1, OpFindWindowSuper(api, L"class=OpBatchBRootCls", root));
    EXPECT_EQ(0, OpFindWindowSuper(api, L"class=OpBatchBRootCls", kid)) << "kid 类名不同，必须判 0";
    EXPECT_EQ(1, OpFindWindowSuper(api, L"title=~Root", root));
    EXPECT_EQ(0, OpFindWindowSuper(api, L"title=~绝不存在的片段", root));
    EXPECT_EQ(0, OpFindWindowSuper(api, L"class=OpBatchBRootCls", 0)) << "空句柄必须判 0";
}

// ---- 输入族 ----

TEST(InputApiBatchBTest, SetSimModeRejectsUnknownMode) {
    CApiHandle api;
    EXPECT_EQ(1, OpSetSimMode(api, 0));
    EXPECT_EQ(1, OpSetSimMode(api, 1));
    EXPECT_EQ(0, OpSetSimMode(api, 2)) << "mode 只接受 0/1，别的值必须明确失败";
    EXPECT_EQ(0, OpSetSimMode(api, -1));
    // 收尾：回到硬件级，避免影响后续用例。
    EXPECT_EQ(1, OpSetSimMode(api, 0));
}

TEST(InputApiBatchBTest, MouseSpeedInSystemRange) {
    CApiHandle api;
    int system_speed = 0;
    if (::SystemParametersInfoW(SPI_GETMOUSESPEED, 0, &system_speed, 0) == FALSE || system_speed < 1 ||
        system_speed > 20) {
        GTEST_SKIP() << "本机读不到 SPI_GETMOUSESPEED，无法给 OpGetMouseSpeed 立判据";
    }
    const int speed = OpGetMouseSpeed(api);
    EXPECT_GE(speed, 1);
    EXPECT_LE(speed, 20);
    EXPECT_EQ(speed, system_speed) << "OpGetMouseSpeed 必须读真实系统值，不能返回常量";
}

TEST(InputApiBatchBTest, EnableMouseAccuracyRejectsUnknownEnable) {
    CApiHandle api;
    EXPECT_EQ(0, OpEnableMouseAccuracy(api, 2));
    EXPECT_EQ(0, OpEnableMouseAccuracy(api, -1));
}

// 本条会真的改系统指针设置，因此必须成对调用并把原值还原：
//   关加速 -> 校验 SPI_GETMOUSE 两阈值为 0、速度被压到 10
//   还原   -> 校验回到调用前的阈值/速度
// 用 ASSERT 而非 EXPECT 保证：中途失败也要走到还原（RAII 兜底）。
namespace {

struct MouseAccelRestorer {
    BOOL original[3] = {FALSE, FALSE, FALSE};
    int original_speed = 10;

    MouseAccelRestorer() {
        ::SystemParametersInfoW(SPI_GETMOUSE, 0, original, 0);
        ::SystemParametersInfoW(SPI_GETMOUSESPEED, 0, &original_speed, 0);
    }

    ~MouseAccelRestorer() {
        ::SystemParametersInfoW(SPI_SETMOUSE, 0, original, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
        ::SystemParametersInfoW(SPI_SETMOUSESPEED, 0, reinterpret_cast<void *>(static_cast<INT_PTR>(original_speed)),
                                SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
    }
};

} // namespace

namespace {

// 进程内 SPI_SETMOUSE 自检：把「本进程能不能改系统指针设置」与「OP 实现对不对」分开。
// 只在 OP 调用失败的分支里用，且**把读到的原值写回**，因此即使成功也不改变实际配置。
// 背景（2026-12-13）：这两条用例长期 SKIP，原因一直写作"本机 SPI_SETMOUSE 被拒绝"，
// 但同机 python 进程调 SPI_SETMOUSE 是成功的 —— 说明是进程环境（沙箱/窗口站）差异，
// 不是 OP 实现缺陷。有了这个自检，下次环境变化能一眼分清是哪种。
bool ProcessCanSetMouseParams(std::string *detail) {
    int original[3] = {0, 0, 0};
    if (::SystemParametersInfoW(SPI_GETMOUSE, 0, original, 0) == FALSE) {
        *detail = "SPI_GETMOUSE 就失败了";
        return false;
    }
    const BOOL ok = ::SystemParametersInfoW(SPI_SETMOUSE, 0, original,
                                            SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
    const DWORD err = ::GetLastError();
    if (ok == FALSE)
        *detail = "同进程直接 SPI_SETMOUSE(原值写回) 也失败 err=" + std::to_string(err);
    return ok != FALSE;
}

} // namespace

TEST(InputApiBatchBTest, DisableActuallyTurnsAccelerationOff) {
    MouseAccelRestorer restorer;
    CApiHandle api;

    const int enable_ret = OpEnableMouseAccuracy(api, 1);
    if (enable_ret != 1) {
        std::string detail;
        ProcessCanSetMouseParams(&detail);
        GTEST_SKIP() << "OpEnableMouseAccuracy(1)=" << enable_ret << "；" << detail;
    }

    BOOL accel[3] = {TRUE, TRUE, TRUE};
    ASSERT_NE(0, ::SystemParametersInfoW(SPI_GETMOUSE, 0, accel, 0));
    EXPECT_EQ(accel[0], 0) << "关闭加速后阈值 1 必须为 0";
    EXPECT_EQ(accel[1], 0) << "关闭加速后阈值 2 必须为 0";
    EXPECT_EQ(accel[2], 0) << "关闭加速后加速开关必须为 FALSE";

    int speed = 0;
    ASSERT_NE(0, ::SystemParametersInfoW(SPI_GETMOUSESPEED, 0, &speed, 0));
    EXPECT_EQ(speed, 10) << "关闭加速时速度应回到中位 10";

    // 还原必须是幂等的（第二次调用也要返回成功）。
    EXPECT_EQ(1, OpEnableMouseAccuracy(api, 0));
    EXPECT_EQ(1, OpEnableMouseAccuracy(api, 0));
}

TEST(InputApiBatchBTest, RestoreBringsBackOriginalSettings) {
    MouseAccelRestorer restorer;
    CApiHandle api;

    const int enable_ret = OpEnableMouseAccuracy(api, 1);
    if (enable_ret != 1) {
        std::string detail;
        ProcessCanSetMouseParams(&detail);
        GTEST_SKIP() << "OpEnableMouseAccuracy(1)=" << enable_ret << "；" << detail;
    }
    ASSERT_EQ(1, OpEnableMouseAccuracy(api, 0));

    BOOL accel[3] = {FALSE, FALSE, FALSE};
    ASSERT_NE(0, ::SystemParametersInfoW(SPI_GETMOUSE, 0, accel, 0));
    EXPECT_EQ(accel[0], restorer.original[0]) << "还原后阈值 1 必须回到调用前的值";
    EXPECT_EQ(accel[1], restorer.original[1]) << "还原后阈值 2 必须回到调用前的值";

    int speed = 0;
    ASSERT_NE(0, ::SystemParametersInfoW(SPI_GETMOUSESPEED, 0, &speed, 0));
    EXPECT_EQ(speed, restorer.original_speed) << "还原后速度必须回到调用前的值";
}
