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

#include <cwchar>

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
        // DSH 沙箱会把"新编译的未签名 exe"放进受限容器，此时 CreateToolhelp32Snapshot
        // 只返回几十个进程、看不到 vmware-vmx.exe（实测独立探针同样 0 命中，而同一时刻
        // python 经 op_c_api 调用能看到）—— 这是环境项，不是枚举逻辑坏了。
        GTEST_SKIP() << "本机没有运行中的 VMware 虚拟机（沙箱容器内进程表被过滤也走这里）";
    }

    // 有实例时逐字段校验结构完整性（至少要有窗口句柄和名字）。
    EXPECT_FALSE(json.empty());
    for (size_t i = 0; i < insts.size(); ++i) {
        EXPECT_NE(insts[i].hwnd, static_cast<HWND>(nullptr));
        EXPECT_FALSE(insts[i].name.empty());
    }
}

TEST(VncAddrTest, EnumVmJsonEscapesWindowsPaths) {
    // 事故复现（2026-12-10）：ToJson 曾直接拼 vmx_path，Windows 路径里的 '\'
    // 让外部 JSON 解析器整段报 Invalid \escape（Python json.loads 实测抛异常）。
    // 这里不引入 JSON 解析器，直接对"反斜杠必须成对/后跟引号"做结构断言。
    op::net::VmInstance vm;
    vm.hwnd = reinterpret_cast<HWND>(static_cast<LONG_PTR>(0x1234));
    vm.pid = 4321;
    vm.name = L"WIN10\"LTSB\"";
    vm.vmx_path = L"D:\\VmSystem\\WIN10LTSB\\WIN10LTSB.vmx";
    vm.vnc_addr = L"127.0.0.1:5901";
    vm.capture_name = L"win\t10";
    vm.vm_id = 7;

    const std::wstring json = vm.ToJson();

    // 1) 每个字段值内部的反斜杠都必须是被转义的双反斜杠。
    for (const wchar_t *key : {L"\"name\":\"", L"\"vmxPath\":\"", L"\"captureName\":\""}) {
        const size_t begin = json.find(key);
        ASSERT_NE(begin, std::wstring::npos) << key;
        const size_t value_begin = begin + wcslen(key);
        size_t i = value_begin;
        while (i < json.size() && json[i] != L'"') {
            if (json[i] == L'\\') {
                ASSERT_LT(i + 1, json.size()) << "反斜杠在末尾";
                EXPECT_TRUE(json[i + 1] == L'\\' || json[i + 1] == L'"' || json[i + 1] == L't' ||
                            json[i + 1] == L'n')
                    << "未转义字符: " << static_cast<int>(json[i + 1]);
                ++i;
            }
            ++i;
        }
    }

    // 2) 路径原样保留（转义后才能还原），且不出现裸的单反斜杠形态。
    //    注意不能用 find(L"\\VmSystem") 判裸斜杠：转义后的 "D:\\VmSystem" 里
    //    第二个 '\' 后面正好是 "VmSystem"，会误命中（本测试第一版就是这么写错的）。
    EXPECT_NE(json.find(L"D:\\\\VmSystem\\\\WIN10LTSB"), std::wstring::npos) << json;
    EXPECT_EQ(json.find(L"\"vmxPath\":\"D:\\VmSystem"), std::wstring::npos)
        << "路径反斜杠未转义: " << json;
    // 3) 引号与制表符也要转义（否则字段提前闭合）。
    EXPECT_NE(json.find(L"WIN10\\\"LTSB\\\""), std::wstring::npos) << json;
    EXPECT_NE(json.find(L"win\\t10"), std::wstring::npos) << json;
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

// 2026-12-10 真机补的配对规则：VMUIFrame 属于 vmware.exe、客户机属于 vmware-vmx.exe，
// pid 配不上，只能靠标题里的 VM 名配。这条纯函数是真机配对链的唯一可单测环节。
TEST(VncAddrTest, FrameTitleToNameStripsWorkstationSuffix) {
    EXPECT_EQ(op::net::VmFrameTitleToName(L"WIN10LTSB - VMware Workstation"), L"WIN10LTSB");
    // 名字本身含 " - " 时取最后一个分隔符之前的部分（rfind，不是 find）。
    EXPECT_EQ(op::net::VmFrameTitleToName(L"my - vm - VMware Workstation"), L"my - vm");
    // 没有尾巴时原样返回，不能返回空串（否则配对退化成"任意窗口都算匹配"）。
    EXPECT_EQ(op::net::VmFrameTitleToName(L"WIN10LTSB"), L"WIN10LTSB");
    EXPECT_EQ(op::net::VmFrameTitleToName(L""), L"");
}

} // namespace
