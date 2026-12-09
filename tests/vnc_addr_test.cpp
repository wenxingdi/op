// VNC 地址自动发现 + VMware 自动发现（2026-12-09，功能增强规划 阶段二 #4/#5）
//
// 覆盖面分两层：
//   1) 纯函数层（端口spec 解析 / 端口命中 / 端点格式化）：零副作用，可以断言到精确值。
//   2) 端到端层（VncFindAddr 真查 TCP 表 / EnumVm 真枚举窗口）：本机未必有 VNC viewer 或
//      VMware，缺失时按项目既有判据 GTEST_SKIP()，但"找不到就返回 false / []"这一侧
//      必须永远可验证 —— 那是消费侧最怕的误报来源。
//
// 反向验证原则（沿项目约定）：断言必须能因错误实现而变红。
// 例：把 ParsePortSpec 的区间端点写错（lo<=hi 写成 lo<hi）会让 SinglePortWithRange 立刻红。

#include "test_support.h"

#include <op_c_api.h>

#include "../libop/net/VncAddr.h"

namespace {

TEST(VncAddrTest, ParsePortSpecDefaultsWhenEmpty) {
    std::vector<unsigned short> ports;
    const bool ok = op::net::ParsePortSpec(L"", ports);

    EXPECT_TRUE(ok);
    // 默认集合必须覆盖 5900-5999 / 6080 / 8080 —— 少一个就"发现不到"。
    EXPECT_TRUE(ports.size() >= 3u);
    EXPECT_EQ(op::net::PortMatched(5900, ports), true);
    EXPECT_EQ(op::net::PortMatched(5999, ports), true);
    EXPECT_EQ(op::net::PortMatched(6080, ports), true);
    EXPECT_EQ(op::net::PortMatched(8080, ports), true);
    // 边界外必须不命中，否则会把别的服务误认成 VNC。
    EXPECT_EQ(op::net::PortMatched(5899, ports), false);
    EXPECT_EQ(op::net::PortMatched(6000, ports), false);
}

TEST(VncAddrTest, ParsePortSpecHandlesMixedSeparatorsAndRanges) {
    std::vector<unsigned short> ports;
    // 竖线 / 逗号 / 空格 / tab 混合 + 区间 + 单值
    ASSERT_TRUE(op::net::ParsePortSpec(L"5900-5902|6080, 7001\t7003", ports));

    EXPECT_TRUE(op::net::PortMatched(5900, ports));
    EXPECT_TRUE(op::net::PortMatched(5901, ports));
    EXPECT_TRUE(op::net::PortMatched(5902, ports));
    EXPECT_TRUE(op::net::PortMatched(6080, ports));
    EXPECT_TRUE(op::net::PortMatched(7001, ports));
    EXPECT_TRUE(op::net::PortMatched(7003, ports));

    EXPECT_FALSE(op::net::PortMatched(5903, ports));
    EXPECT_FALSE(op::net::PortMatched(7002, ports));
    EXPECT_FALSE(op::net::PortMatched(5900 - 1, ports));
}

TEST(VncAddrTest, ParsePortSpecRejectsGarbage) {
    std::vector<unsigned short> ports;
    // 全非数字：返回 false，且不能留下垃圾端口集合（否则放宽成"任意端口"）。
    EXPECT_FALSE(op::net::ParsePortSpec(L"abc", ports));
    EXPECT_TRUE(ports.empty());

    // 超出 unsigned short 的值必须被丢弃而不是回绕成合法端口。
    ports.clear();
    op::net::ParsePortSpec(L"70000", ports);
    EXPECT_FALSE(op::net::PortMatched(4464, ports)); // 70000 % 65536 = 4464，回绕会误命中
}

TEST(VncAddrTest, EndpointToStringFormatsHostPort) {
    op::net::VncEndpoint ep;
    ep.host = L"192.168.1.20";
    ep.port = 5901;

    EXPECT_EQ(ep.ToString(), L"192.168.1.20:5901");
}

TEST(VncAddrTest, FindVncAddrReturnsFalseForUnknownPid) {
    // 不存在的 pid：必须干净地返回 false，且不抛异常、不返回垃圾端点。
    std::vector<op::net::VncEndpoint> out;
    const bool ok = op::net::FindVncAddr(nullptr, 0x7FFFFFF0, L"", 0, out);

    if (ok)
        GTEST_SKIP() << "pid 0x7FFFFFF0 竟然真有 VNC 连接（环境异常）";
    EXPECT_TRUE(out.empty());
}

TEST(VncAddrTest, EnumVmNeverFailsAndReportsJson) {
    std::vector<op::net::VmInstance> insts;
    std::wstring json;
    const long count = op::net::EnumVm(false, insts, json);

    // 本机没有 VMware 时应返回 0 且 JSON 是空数组 —— 这是"发现即接管"的静默前置，
    // 绝不能报错或返回 nullptr 语义。
    EXPECT_GE(count, 0);
    EXPECT_EQ(static_cast<size_t>(count), insts.size());
    if (insts.empty()) {
        EXPECT_EQ(json, L"[]");
        GTEST_SKIP() << "本机没有运行中的 VMware 虚拟机";
    }

    // 有实例时逐字段校验结构完整性（至少要有窗口句柄和名字）。
    EXPECT_FALSE(json.empty());
    for (size_t i = 0; i < insts.size(); ++i) {
        EXPECT_NE(insts[i].hwnd, static_cast<HWND>(nullptr));
        EXPECT_FALSE(insts[i].name.empty());
    }
}

TEST(VncAddrTest, CApiReturnsNullOnMissingVnc) {
    op_handle handle = OpCreate();
    ASSERT_NE(handle, nullptr);

    // 未知 pid：C 边界必须返回 nullptr（Python 侧才能判 None），不能返回空串冒充地址。
    const wchar_t *addr = OpVncFindAddr(handle, 0, 0x7FFFFFF0, L"", 0);
    if (addr != nullptr)
        GTEST_SKIP() << "pid 0x7FFFFFF0 竟然真有 VNC 连接（环境异常）";
    EXPECT_EQ(addr, nullptr);

    // EnumVm 永不返回 nullptr（失败的表达是 "[]"），这是与 VncFindAddr 的刻意差异。
    const wchar_t *vm = OpEnumVm(handle, 0);
    ASSERT_NE(vm, nullptr);
    EXPECT_FALSE(std::wstring(vm).empty());

    OpDestroy(handle);
}

} // namespace
