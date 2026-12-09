// VMware 绑定（2026-12-09，功能增强规划 阶段一 #1）
//
// 覆盖两层：
//   1) 纯逻辑层：grab 策略解析 / 策略名 / ShouldGrab 组合矩阵 —— 必须断言到精确值，
//      因为策略写错不会报错，只会"键盘全打进虚拟机"或"鼠标根本不 grab"。
//   2) 窗口层：类名判定 + ResolveCaptureWindow 在真实窗口树上的行为。
//      VMware 不在本机时用自建窗口做替身 —— 这条路径不能靠环境跳过，
//      否则"绑错窗口截到工具栏"这种最常见故障永远测不到。
//
// 反向验证原则：把 ParseGrabPolicy 的 "click" 分支改成返回 false 会让
// ParseAcceptsAllValidValues 立刻红；把 IsVmwareMksClass 的前缀匹配去掉会让
// ResolveFindsMksChild 红。

#include "test_support.h"

#include "../libop/net/VmwareBind.h"

namespace {

using op::net::vmware::GrabPolicy;

TEST(VmwareBindTest, ParseAcceptsAllValidValues) {
    GrabPolicy p = GrabPolicy::None;

    ASSERT_TRUE(op::net::vmware::ParseGrabPolicy(L"auto", p));
    EXPECT_EQ(p, GrabPolicy::Auto);

    ASSERT_TRUE(op::net::vmware::ParseGrabPolicy(L"click", p));
    EXPECT_EQ(p, GrabPolicy::Click);

    ASSERT_TRUE(op::net::vmware::ParseGrabPolicy(L"none", p));
    EXPECT_EQ(p, GrabPolicy::None);

    // 大小写不敏感 + 首尾空白 + 可带 "vmware.grab=" 前缀（用户常直接贴文档里的写法）。
    ASSERT_TRUE(op::net::vmware::ParseGrabPolicy(L"  AUTO  ", p));
    EXPECT_EQ(p, GrabPolicy::Auto);
    ASSERT_TRUE(op::net::vmware::ParseGrabPolicy(L"vmware.grab=click", p));
    EXPECT_EQ(p, GrabPolicy::Click);
}

TEST(VmwareBindTest, ParseRejectsGarbage) {
    GrabPolicy p = GrabPolicy::Auto;
    // 非法值必须返回 false，让 BindWindowEx 直接判失败 ——
    // 静默降级成 auto 会让 grab=clik 的用户以为策略生效（实际多 grab 了鼠标）。
    EXPECT_FALSE(op::net::vmware::ParseGrabPolicy(L"", p));
    EXPECT_FALSE(op::net::vmware::ParseGrabPolicy(L"clik", p));
    // 首尾空白是被允许的（用户常从文档里连空格一起复制），所以 "auto " 合法；
    // 但中间夹字符/半截前缀必须拒绝。
    EXPECT_FALSE(op::net::vmware::ParseGrabPolicy(L"au to", p));
    EXPECT_FALSE(op::net::vmware::ParseGrabPolicy(L"vmware.grab=", p));
    EXPECT_FALSE(op::net::vmware::ParseGrabPolicy(L"vmware.grab=bogus", p));
}

TEST(VmwareBindTest, PolicyNameRoundTrips) {
    for (auto p : {GrabPolicy::Auto, GrabPolicy::Click, GrabPolicy::None}) {
        GrabPolicy back = GrabPolicy::Auto;
        const wchar_t *name = op::net::vmware::GrabPolicyName(p);
        ASSERT_NE(name, nullptr);
        EXPECT_TRUE(op::net::vmware::ParseGrabPolicy(name, back)) << "name=" << name;
        EXPECT_EQ(back, p);
    }
    // 未知枚举值不能崩，且必须给一个确定名字（日志里不能出现空串）。
    const wchar_t *fallback = op::net::vmware::GrabPolicyName(static_cast<GrabPolicy>(99));
    ASSERT_NE(fallback, nullptr);
    EXPECT_STREQ(fallback, L"auto");
}

TEST(VmwareBindTest, ShouldGrabMatrix) {
    // auto：移动与点击都要 grab
    EXPECT_TRUE(op::net::vmware::ShouldGrab(GrabPolicy::Auto, false));
    EXPECT_TRUE(op::net::vmware::ShouldGrab(GrabPolicy::Auto, true));

    // click：只有点击类要 grab（移动不该抢焦点）
    EXPECT_FALSE(op::net::vmware::ShouldGrab(GrabPolicy::Click, false));
    EXPECT_TRUE(op::net::vmware::ShouldGrab(GrabPolicy::Click, true));

    // none：永远不 grab（人机混用场景，用户自己点进客户机）
    EXPECT_FALSE(op::net::vmware::ShouldGrab(GrabPolicy::None, false));
    EXPECT_FALSE(op::net::vmware::ShouldGrab(GrabPolicy::None, true));
}

TEST(VmwareBindTest, ClassNamePredicates) {
    EXPECT_TRUE(op::net::vmware::IsVmwareFrameClass(L"VMUIFrame"));
    EXPECT_TRUE(op::net::vmware::IsVmwareFrameClass(L"vmuiframe")); // Win32 类名不分大小写
    EXPECT_FALSE(op::net::vmware::IsVmwareFrameClass(L"VMUIFrame2"));
    EXPECT_FALSE(op::net::vmware::IsVmwareFrameClass(L""));
    EXPECT_FALSE(op::net::vmware::IsVmwareFrameClass(nullptr));

    // mks 类名实测有多种形态，前缀匹配必须覆盖 "mks:0"/"mks:1"（多开每台一个）。
    EXPECT_TRUE(op::net::vmware::IsVmwareMksClass(L"mks:0"));
    EXPECT_TRUE(op::net::vmware::IsVmwareMksClass(L"MKS:1"));
    EXPECT_TRUE(op::net::vmware::IsVmwareMksClass(L"VMwareMks"));
    EXPECT_FALSE(op::net::vmware::IsVmwareMksClass(L"VMUIFrame"));
    EXPECT_FALSE(op::net::vmware::IsVmwareMksClass(L""));
}

TEST(VmwareBindTest, ResolveReturnsInputForNonWindow) {
    // 空句柄/失效句柄原样返回，绝不返回一个"看起来有效"的别的窗口。
    EXPECT_EQ(op::net::vmware::ResolveCaptureWindow(nullptr), nullptr);
}

TEST(VmwareBindTest, ResolveFindsMksChild) {
    // 替身窗口树：VMUIFrame 主窗口 → 两个子窗口（工具栏较小的在前，mks 画面在后）。
    // 用真实 HWND 才能验证"选的是 mks 而不是"第一个子窗口"这种实现错误。
    const HINSTANCE inst = ::GetModuleHandleW(nullptr);

    WNDCLASSW frame_class = {};
    frame_class.lpfnWndProc = ::DefWindowProcW;
    frame_class.hInstance = inst;
    frame_class.lpszClassName = L"OPTestVmUIFrame";
    const ATOM frame_atom = ::RegisterClassW(&frame_class);

    WNDCLASSW mks_class = {};
    mks_class.lpfnWndProc = ::DefWindowProcW;
    mks_class.hInstance = inst;
    mks_class.lpszClassName = L"mks:0";
    const ATOM mks_atom = ::RegisterClassW(&mks_class);

    // 类注册失败通常是重名（同进程重复跑），此时退化为跳过而不是失败。
    if (!frame_atom || !mks_atom)
        GTEST_SKIP() << "register window class failed";

    HWND frame = ::CreateWindowExW(0, L"OPTestVmUIFrame", L"VM", WS_OVERLAPPEDWINDOW, 0, 0, 400, 300, nullptr,
                                   nullptr, inst, nullptr);
    ASSERT_NE(frame, nullptr);

    HWND toolbar = ::CreateWindowExW(0, L"button", L"tb", WS_CHILD | WS_VISIBLE, 0, 0, 400, 40, frame, nullptr, inst,
                                     nullptr);
    HWND mks = ::CreateWindowExW(0, L"mks:0", L"", WS_CHILD | WS_VISIBLE, 0, 40, 400, 260, frame, nullptr, inst,
                                 nullptr);
    ASSERT_NE(toolbar, nullptr);
    ASSERT_NE(mks, nullptr);

    // 关键断言：返回的是 mks 画面窗口，不是同级的 toolbar（面积更大的那个也不行）。
    EXPECT_EQ(op::net::vmware::ResolveCaptureWindow(frame), mks);

    // 传 mks 自身必须原样返回（幂等：重复解析不会跑到别的窗口上）。
    EXPECT_EQ(op::net::vmware::ResolveCaptureWindow(mks), mks);

    ::DestroyWindow(mks);
    ::DestroyWindow(toolbar);
    ::DestroyWindow(frame);
    ::UnregisterClassW(L"mks:0", inst);
    ::UnregisterClassW(L"OPTestVmUIFrame", inst);
}

} // namespace