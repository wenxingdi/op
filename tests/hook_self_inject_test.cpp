// dx.inject 选项解析 + winhook 引导记录（2026-12-09，功能增强规划 阶段四 #9）
//
// 真注入的端到端判据在 tests/hook_capture_test.cpp 的
// `HookCaptureTest.Dx9WinhookInjectionCapturesQuadrantPixels`（需要 dx_carrier）。
// 本文件钉的是两个"错了会静默失效"的纯逻辑面：
//   1) display 串拆分与选项校验 —— 拼错的键若被忽略，用户只会看到"绑不上/截黑"；
//   2) 共享段引导记录的编解码 —— 魔数/版本/pid 任一写错，目标侧就不会动手，
//      而宿主侧只能看到"超时"，没有任何其他线索。

#include "test_support.h"

#include "../libop/hook/DisplayBindOptions.h"
#include "../libop/hook/HookSelfInject.h"

#include <string>

using op::hook::DisplayBindOptions;
using op::hook::InjectMode;

TEST(DisplayBindOptionsTest, SplitsModeNameAndOptions) {
    std::wstring name, opts;
    ASSERT_TRUE(op::hook::SplitDisplaySpec(L"dx.d3d9|dx.inject=winhook", name, opts));
    EXPECT_EQ(name, L"dx.d3d9");
    EXPECT_EQ(opts, L"dx.inject=winhook");

    // ';' 与 '|' 等价；两侧空白要吃掉（手写脚本里常见 " dx.d3d9 | dx.inject = remote "）。
    std::wstring name2, opts2;
    ASSERT_TRUE(op::hook::SplitDisplaySpec(L" dx.d3d9 ; dx.inject = remote ", name2, opts2));
    EXPECT_EQ(name2, L"dx.d3d9");
    EXPECT_EQ(opts2, L"dx.inject = remote");

    // 没有分隔符：name 原样、options 空。
    std::wstring name3, opts3;
    ASSERT_TRUE(op::hook::SplitDisplaySpec(L"gdi", name3, opts3));
    EXPECT_EQ(name3, L"gdi");
    EXPECT_TRUE(opts3.empty());

    // 空模式名非法（"|dx.inject=winhook" 这种误写不能当成"没写模式"）。
    std::wstring name4, opts4;
    EXPECT_FALSE(op::hook::SplitDisplaySpec(L"|dx.inject=winhook", name4, opts4));
    EXPECT_FALSE(op::hook::SplitDisplaySpec(L"   ", name4, opts4));
}

TEST(DisplayBindOptionsTest, ParsesInjectModes) {
    DisplayBindOptions o;
    std::string err;

    ASSERT_TRUE(op::hook::ParseDisplayBindOptions(L"", o, &err)) << err;
    EXPECT_EQ(o.inject, InjectMode::Auto);
    EXPECT_FALSE(o.inject_specified) << "空串不能算'显式指定了注入方式'";

    ASSERT_TRUE(op::hook::ParseDisplayBindOptions(L"dx.inject=winhook", o, &err)) << err;
    EXPECT_EQ(o.inject, InjectMode::WindowHook);
    EXPECT_TRUE(o.inject_specified);

    ASSERT_TRUE(op::hook::ParseDisplayBindOptions(L"inject=REMOTE", o, &err)) << err;
    EXPECT_EQ(o.inject, InjectMode::Remote);
    EXPECT_TRUE(o.inject_specified) << "键与值都不区分大小写";

    ASSERT_TRUE(op::hook::ParseDisplayBindOptions(L"dx.inject=auto", o, &err)) << err;
    EXPECT_EQ(o.inject, InjectMode::Auto);
    EXPECT_TRUE(o.inject_specified) << "显式 auto 与'没写'语义不同，必须区分";
}

TEST(DisplayBindOptionsTest, RejectsUnknownKeysAndValues) {
    DisplayBindOptions o;
    std::string err;

    // 未知键：静默忽略的后果是用户以为换了通道。
    err.clear();
    EXPECT_FALSE(op::hook::ParseDisplayBindOptions(L"dx.injectt=winhook", o, &err));
    EXPECT_FALSE(err.empty());

    // 未知值。
    err.clear();
    EXPECT_FALSE(op::hook::ParseDisplayBindOptions(L"dx.inject=wndhook", o, &err));
    EXPECT_NE(err.find("wndhook"), std::string::npos) << "错误信息要带上原始值，方便对照拼写";

    // 缺 '='。
    EXPECT_FALSE(op::hook::ParseDisplayBindOptions(L"dx.inject", o, &err));

    // 混在合法项里的非法项也要拒绝（不能"部分成功"）。
    EXPECT_FALSE(op::hook::ParseDisplayBindOptions(L"dx.inject=remote;bogus=1", o, &err));

    // 多余分隔符是合法的冗余写法。
    EXPECT_TRUE(op::hook::ParseDisplayBindOptions(L";;dx.inject=remote;;", o, &err)) << err;
    EXPECT_EQ(o.inject, InjectMode::Remote);
}

TEST(DisplayBindOptionsTest, InjectModeNamesRoundTrip) {
    EXPECT_STREQ(op::hook::InjectModeName(InjectMode::Auto), L"auto");
    EXPECT_STREQ(op::hook::InjectModeName(InjectMode::Remote), L"remote");
    EXPECT_STREQ(op::hook::InjectModeName(InjectMode::WindowHook), L"winhook");
    for (InjectMode m : {InjectMode::Auto, InjectMode::Remote, InjectMode::WindowHook}) {
        InjectMode back = InjectMode::Auto;
        ASSERT_TRUE(op::hook::ParseInjectMode(op::hook::InjectModeName(m), back));
        EXPECT_EQ(back, m) << "名字与解析必须互逆，否则日志里的名字抄进脚本会失败";
    }
}

TEST(HookBootstrapTest, NameIsPidScopedAndInLocalNamespace) {
    const std::wstring a = op::hook::MakeHookBootstrapName(1234);
    const std::wstring b = op::hook::MakeHookBootstrapName(5678);
    EXPECT_NE(a, b);
    // Local\ 前缀：按会话隔离，多用户/多 RDP 会话下不会读到别人的记录。
    EXPECT_EQ(a.rfind(L"Local\\", 0), 0u) << "缺 Local\\ 前缀会跨会话串段";
    EXPECT_NE(a.find(L"1234"), std::wstring::npos);
}

TEST(HookBootstrapTest, RecordInitAndValidation) {
    op::hook::HookBootstrapRecord record;
    op::hook::InitHookBootstrapRecord(record, 4321, 0x1234, 12);
    EXPECT_EQ(record.magic, op::hook::kHookBootstrapMagic);
    EXPECT_EQ(record.version, op::hook::kHookBootstrapVersion);
    EXPECT_EQ(record.pid, 4321u);
    EXPECT_EQ(record.hwnd, 0x1234u);
    EXPECT_EQ(record.render_type, 12u);
    EXPECT_EQ(record.status, 0) << "初始化后必须是'待处理'，否则目标侧会直接跳过";

    EXPECT_TRUE(op::hook::IsHookBootstrapUsable(record, 4321));
    // pid 不符（别的一代 op 留下的段）必须拒绝。
    EXPECT_FALSE(op::hook::IsHookBootstrapUsable(record, 9999));

    // 魔数/版本/句柄/渲染类型任一不成立都必须拒绝。
    op::hook::HookBootstrapRecord bad = record;
    bad.magic = 0;
    EXPECT_FALSE(op::hook::IsHookBootstrapUsable(bad, 4321));

    bad = record;
    bad.version = op::hook::kHookBootstrapVersion + 1;
    EXPECT_FALSE(op::hook::IsHookBootstrapUsable(bad, 4321))
        << "版本升级后旧宿主/新目标混跑，必须拒绝而不是按旧布局解释";

    bad = record;
    bad.hwnd = 0;
    EXPECT_FALSE(op::hook::IsHookBootstrapUsable(bad, 4321));

    bad = record;
    bad.render_type = 0;
    EXPECT_FALSE(op::hook::IsHookBootstrapUsable(bad, 4321));
}

// 记录布局必须跨位数一致：hwnd 用 8 字节固定宽度，指针不许进来。
// 32 位宿主写的记录会被 64 位目标读 —— 布局漂移的表现是"句柄被截断成垃圾"。
TEST(HookBootstrapTest, RecordHasStableBinaryLayout) {
    EXPECT_EQ(sizeof(op::hook::HookBootstrapRecord) % 4, 0u) << "pack(4) 下总长必须 4 字节对齐";
    EXPECT_GE(sizeof(op::hook::HookBootstrapRecord), 280u);
    op::hook::HookBootstrapRecord r;
    op::hook::InitHookBootstrapRecord(r, 1, 0x1122334455667788ull, 3);
    // 句柄必须完整保留 64 位（跨位数传递时低 32 位为零的高位不能丢）。
    EXPECT_EQ(r.hwnd, 0x1122334455667788ull);
}

TEST(HookBootstrapTest, BitnessCheckSeesOwnProcess) {
    // 宿主自己的位数当然一致 —— 这条同时证明 IsWow64Process2 探测路径可用，
    // 否则 TargetMatchesHostBitness 会恒返回 false，winhook 通道永远打不开。
    EXPECT_TRUE(op::hook::TargetMatchesHostBitness(::GetCurrentProcessId()));

    // 不存在的 pid：必须返回 false 而不是崩/误判为一致。
    EXPECT_FALSE(op::hook::TargetMatchesHostBitness(0xFFFFFFF0u));
}
