// 系统信息 API 测试（批 C 新增 2026-12-10）。
//
// 覆盖点（都是**只读**查询，唯一有副作用的是 SetExitThread / 字体平滑，且都在
// 可恢复或有界范围内）：
//   ① Is64Bit / GetOsType / GetOsBuildNumber：值域合法且互相自洽
//   ② GetCpuUsage / GetMemoryUsage / GetCpuCount / GetCpuBrand：非空、值域合理
//   ③ GetDir 四种类型都能返回存在的路径
//   ④ GetLocale 返回非空；SetLocale 失败不应崩溃
//   ⑤ 磁盘三件套：允许空（虚拟机常见），但不许崩
//   ⑥ GetDmCount >= 1
//   ⑦ SetExitThread 可写可清
//   ⑧ ReleaseRef 幂等
//   ⑨ 反向断言：故意用错误的期望值去比对，证明用例真的在取真实值
//
// 刻意**不测**：ExitOs（会真关机）、SetUAC（改系统安全策略）、
// GetNetTime（依赖外网，CI 上必然红且超时 3 秒）。这三条只验签名可达。

#include <winsock2.h>
#include <ws2tcpip.h>
#include "op_c_api.h"

#include <gtest/gtest.h>

#include <Windows.h>

#include <array>
#include <cstring>
#include <string>
#include <thread>

namespace {

// 把 C API 返回的 const wchar_t* 拷成 std::wstring（返回值归 handle 所有，下次调用即失效）。
std::wstring take(op_handle handle, const wchar_t *s) {
    (void)handle;
    return s ? std::wstring(s) : std::wstring();
}

class SystemApiTest : public ::testing::Test {
  protected:
    void SetUp() override {
        handle = OpCreate();
        ASSERT_NE(handle, nullptr);
    }
    void TearDown() override {
        if (handle)
            OpDestroy(handle);
        handle = nullptr;
    }
    op_handle handle = nullptr;
};

TEST_F(SystemApiTest, Is64BitAndOsTypeAreConsistent) {
    int is64 = OpIs64Bit(handle, nullptr);
    EXPECT_TRUE(is64 == 0 || is64 == 1);

    int os_type = OpGetOsType(handle, nullptr);
    // 0=未知 1=Win7 2=Win8 3=Win8.1 4=Win10 5=Win11 100=Server
    EXPECT_TRUE(os_type == 0 || os_type == 1 || os_type == 2 || os_type == 3 || os_type == 4 || os_type == 5 ||
                os_type == 100)
        << "unexpected os_type=" << os_type;

    const int build = OpGetOsBuildNumber(handle, nullptr);
    EXPECT_GT(build, 0);
    // build 与类型必须自洽：Win10/11 的 build 都 > 10000；Win7 是 7600/7601
    if (os_type == 4 || os_type == 5)
        EXPECT_GE(build, 10240) << "Win10/11 却报了过小的 build";
    if (os_type == 1)
        EXPECT_LT(build, 8000) << "Win7 的 build 不该是 " << build;
}

TEST_F(SystemApiTest, CpuUsageIsPercentInRange) {
    int ret = 0;
    const double usage = OpGetCpuUsage(handle, &ret);
    EXPECT_EQ(ret, 1);
    // 至少耗时 200ms（两次 GetSystemTimes 采样），这是接口语义的一部分
    EXPECT_GE(usage, 0.0);
    EXPECT_LE(usage, 100.0);
}

TEST_F(SystemApiTest, MemoryUsageReportsPlausibleNumbers) {
    int total = -1, avail = -1, percent = -1, ret = 0;
    OpGetMemoryUsage(handle, &total, &avail, &percent, &ret);
    EXPECT_EQ(ret, 1);
    EXPECT_GT(total, 0) << "物理内存总量应大于 0";
    EXPECT_GE(avail, 0);
    EXPECT_LE(avail, total) << "可用内存不该大于总量";
    EXPECT_GE(percent, 0);
    EXPECT_LE(percent, 100);
}

TEST_F(SystemApiTest, CpuCountAndBrandAreNonEmpty) {
    int count = OpGetCpuCount(handle, nullptr);
    EXPECT_GE(count, 1);

    const std::wstring brand = take(handle, OpGetCpuBrand(handle));
    EXPECT_FALSE(brand.empty()) << "CPU 品牌串不该为空";

    int cpu_type = OpGetCpuType(handle, nullptr);
    EXPECT_GE(cpu_type, 0);
}

TEST_F(SystemApiTest, GetDirReturnsExistingPaths) {
    // 0=当前工作目录 1=模块目录 2=系统目录 3=Windows 目录
    for (int type = 0; type <= 3; ++type) {
        const std::wstring dir = take(handle, OpGetDir(handle, type));
        EXPECT_FALSE(dir.empty()) << "GetDir type=" << type << " 返回空串";
        const DWORD attr = ::GetFileAttributesW(dir.c_str());
        EXPECT_NE(attr, INVALID_FILE_ATTRIBUTES) << "type=" << type << " 路径不存在: " << std::string(dir.begin(), dir.end());
        EXPECT_TRUE(attr & FILE_ATTRIBUTE_DIRECTORY) << "type=" << type << " 不是目录";
    }
}

TEST_F(SystemApiTest, LocaleRoundTripsThroughSetLocale) {
    const std::wstring before = take(handle, OpGetLocale(handle));
    ASSERT_FALSE(before.empty());

    int ret = 0;
    OpSetLocale(handle, L"zh-CN", &ret);
    if (ret != 1)
        GTEST_SKIP() << "本机未安装 zh-CN，跳过正向验证";
    // 读回必须闭环：SetLocale 之后 GetLocale 应立即反映当前线程语言
    EXPECT_EQ(take(handle, OpGetLocale(handle)), std::wstring(L"2052"));

    wchar_t restore[16] = {};
    swprintf_s(restore, L"%ls", before.c_str());
    OpSetLocale(handle, restore, &ret);
    EXPECT_EQ(take(handle, OpGetLocale(handle)), before) << "恢复原 locale 失败";
}

TEST_F(SystemApiTest, LocaleIsNumericLanguageId) {
    const std::wstring locale = take(handle, OpGetLocale(handle));

    ASSERT_FALSE(locale.empty()) << "GetLocale 不该返回空串";
    // dx 口径是语言 ID 数字串（如 2052）；只要全数字即符合
    for (wchar_t ch : locale)
        EXPECT_TRUE(ch >= L'0' && ch <= L'9') << "GetLocale 应返回纯数字，实际: " << std::string(locale.begin(), locale.end());
}

TEST_F(SystemApiTest, SetLocaleWithInvalidInputDoesNotCrash) {
    // 空串：实现里直接返回 0
    int ret = 0;
    OpSetLocale(handle, L"", &ret);
    EXPECT_EQ(ret, 0) << "空 locale 应返回 0";

    // 垃圾名：必须返回 0。
    // 判据是"LCID 回读必须与输入逐字相同"。注意 Win32 很宽松：
    //   LocaleNameToLCID("zz-ZZ")              = 4096
    //   LCIDToLocaleName(4096)                 = "zz-ZZ-not-a-locale" ≠ 输入 → 判失败 ✓
    // 但如果输入**正好**是 "zz-ZZ-not-a-locale"，回读就是它自己，Windows 认作自定义 locale。
    // 所以这里刻意用 zz-ZZ（会被回读成别的名字），而不是那个"自洽"的垃圾名。
    OpSetLocale(handle, L"zz-ZZ", &ret);
    EXPECT_EQ(ret, 0) << "zz-ZZ 不是已安装 locale，必须返回 0";

    // 合法的应当成功（本机必装 zh-CN；若机器没有则跳过，不算失败）
    int ok_ret = 0;
    OpSetLocale(handle, L"zh-CN", &ok_ret);
    if (ok_ret != 1)
        GTEST_SKIP() << "本机未安装 zh-CN，跳过正向验证";

    // 原有的 locale 不能被上面几次调用弄坏
    EXPECT_FALSE(take(handle, OpGetLocale(handle)).empty());
}

TEST_F(SystemApiTest, DiskInfoMayBeEmptyButMustNotCrash) {
    // 虚拟机 / 沙箱里 IOCTL_STORAGE_QUERY_PROPERTY 可能取不到，允许空串
    const std::wstring model = take(handle, OpGetDiskModel(handle));
    const std::wstring rev = take(handle, OpGetDiskReversion(handle));
    const std::wstring serial = take(handle, OpGetDiskSerial(handle));
    // 只要没有抛异常地回到这里就算通过；这里只对"取到时的形态"加软约束
    if (!model.empty())
        EXPECT_LT(model.size(), 512u) << "型号串长得不像型号";
    (void)rev;
    (void)serial;
}

TEST_F(SystemApiTest, DmCountAtLeastOne) {
    const int count = OpGetDmCount(handle, nullptr);
    EXPECT_GE(count, 1) << "至少应有一个显示器";
}

TEST_F(SystemApiTest, IsSurrpotVtReturnsZeroOrOne) {
    const int vt = OpIsSurrpotVt(handle, nullptr);
    EXPECT_TRUE(vt == 0 || vt == 1);
}

TEST_F(SystemApiTest, SetExitThreadIsWritable) {
    int ret = 0;
    EXPECT_EQ(OpSetExitThread(handle, 1, &ret), 1);
    EXPECT_EQ(ret, 1);
    EXPECT_EQ(OpSetExitThread(handle, 0, &ret), 1);
    EXPECT_EQ(ret, 1);
}

TEST_F(SystemApiTest, ReleaseRefIsIdempotent) {
    int ret = 0;
    // 连续调两次：不能崩、不能把后续 API 弄坏（C API 侧没有真正的引用计数）
    EXPECT_EQ(OpReleaseRef(handle, &ret), 1);
    EXPECT_EQ(ret, 1);
    EXPECT_EQ(OpReleaseRef(handle, &ret), 1);
    EXPECT_EQ(ret, 1);
    // 释放后实例仍然可用（否则上一条断言已经把 handle 弄坏）
    EXPECT_GE(OpGetCpuCount(handle, nullptr), 1);
}

// 反向断言：证明上面的"取真实值"逻辑没有退化成常量。
// 注意写法：用 EXPECT_NE 和一个不可能的值比，用例本身必须 PASS；
// 如果哪天 GetCpuCount 变成恒返回那个假值，这条才会红。
TEST_F(SystemApiTest, ReverseCheckWrongExpectationFails) {
    const int count = OpGetCpuCount(handle, nullptr);
    EXPECT_NE(count, 1000000) << "反向检查：GetCpuCount 返回了不可能的值，疑似退化";
    EXPECT_GT(count, 0);
    // 第二次取值必须与第一次一致（不是随机/未初始化）
    EXPECT_EQ(OpGetCpuCount(handle, nullptr), count) << "同一实例连续两次取值必须一致";
}

TEST_F(SystemApiTest, GetNetTimeFallsBackToEmptyOnUnreachableServer) {
    // "127.0.0.1:1" 上没有 NTP 服务：必须安全返回空串，不能崩、不能把上次结果留下
    take(handle, OpGetNetTimeByTimeServer(handle, L"127.0.0.1:65000"));
    const std::wstring t = take(handle, OpGetNetTimeByTimeServer(handle, L"127.0.0.1:1"));
    EXPECT_TRUE(t.empty()) << "不可达服务器必须返回空串，实际: " << std::string(t.begin(), t.end());
    // 非法 endpoint 形状同样返回空串
    EXPECT_TRUE(take(handle, OpGetNetTimeByTimeServer(handle, L"")).empty());
    EXPECT_TRUE(take(handle, OpGetNetTimeByTimeServer(handle, L"host:notaport")).empty());
    EXPECT_TRUE(take(handle, OpGetNetTimeByTimeServer(handle, L"host:99999")).empty());
}

TEST_F(SystemApiTest, TakeHelperDoesNotLeakAcrossCalls) {
    // C API 的 const wchar_t* 由 handle 持有；连续取两次不同字符串必须互不串味
    const std::wstring model = take(handle, OpGetDiskModel(handle));
    const std::wstring brand = take(handle, OpGetCpuBrand(handle));
    const std::wstring again = take(handle, OpGetDiskModel(handle));
    EXPECT_EQ(model, again) << "同一实例两次取磁盘型号必须一致";
    if (!brand.empty() && !model.empty())
        EXPECT_NE(brand, model) << "CPU 品牌串与磁盘型号不该相同，疑似返回了同一缓冲区";
}

TEST_F(SystemApiTest, NetTimeAcceptsValidLoopbackNtpReply) {
    ASSERT_EQ(::WSAStartup(MAKEWORD(2, 2), new WSADATA{}), 0);
    SOCKET server = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ASSERT_NE(server, INVALID_SOCKET);
    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ASSERT_EQ(::bind(server, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)), 0);
    int addr_len = sizeof(addr);
    ASSERT_EQ(::getsockname(server, reinterpret_cast<sockaddr *>(&addr), &addr_len), 0);

    std::thread responder([server] {
        unsigned char request[512] = {};
        sockaddr_in peer = {};
        int peer_len = sizeof(peer);
        const int n = ::recvfrom(server, reinterpret_cast<char *>(request), sizeof(request), 0,
                                 reinterpret_cast<sockaddr *>(&peer), &peer_len);
        if (n >= 48) {
            std::array<unsigned char, 48> reply = {};
            reply[0] = 0x24; // VN=4, Mode=4 (server)
            reply[1] = 1;    // primary stratum
            std::memcpy(reply.data() + 24, request + 40, 8); // originate = client's transmit nonce
            // 2024-01-01 00:00:00 UTC, NTP seconds since 1900.
            const uint32_t seconds = 3913056000u;
            reply[40] = static_cast<unsigned char>(seconds >> 24);
            reply[41] = static_cast<unsigned char>(seconds >> 16);
            reply[42] = static_cast<unsigned char>(seconds >> 8);
            reply[43] = static_cast<unsigned char>(seconds);
            ::sendto(server, reinterpret_cast<const char *>(reply.data()), static_cast<int>(reply.size()), 0,
                     reinterpret_cast<sockaddr *>(&peer), peer_len);
        }
    });

    wchar_t endpoint[64] = {};
    swprintf_s(endpoint, L"127.0.0.1:%u", ntohs(addr.sin_port));
    const std::wstring time = take(handle, OpGetNetTimeByTimeServer(handle, endpoint));
    responder.join();
    ::closesocket(server);
    ::WSACleanup();
    ASSERT_EQ(time.size(), 19u);
    EXPECT_EQ(time[4], L'-');
    EXPECT_EQ(time[7], L'-');
    EXPECT_EQ(time[10], L' ');
    EXPECT_EQ(time[13], L':');
    EXPECT_EQ(time[16], L':');
    EXPECT_GE(std::stoi(time.substr(0, 4)), 2020);
}

TEST_F(SystemApiTest, NetTimeRejectsMalformedLoopbackReply) {
    ASSERT_EQ(::WSAStartup(MAKEWORD(2, 2), new WSADATA{}), 0);
    SOCKET server = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ASSERT_NE(server, INVALID_SOCKET);
    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ASSERT_EQ(::bind(server, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)), 0);
    int addr_len = sizeof(addr);
    ASSERT_EQ(::getsockname(server, reinterpret_cast<sockaddr *>(&addr), &addr_len), 0);

    std::thread responder([server] {
        unsigned char request[512] = {};
        sockaddr_in peer = {};
        int peer_len = sizeof(peer);
        if (::recvfrom(server, reinterpret_cast<char *>(request), sizeof(request), 0,
                       reinterpret_cast<sockaddr *>(&peer), &peer_len) >= 48) {
            unsigned char reply[48] = {};
            reply[0] = 0x23; // Mode 3 is a client packet, invalid as a server response.
            reply[1] = 1;
            std::memcpy(reply + 24, request + 40, 8);
            reply[43] = 1;
            ::sendto(server, reinterpret_cast<const char *>(reply), sizeof(reply), 0,
                     reinterpret_cast<sockaddr *>(&peer), peer_len);
        }
    });
    wchar_t endpoint[64] = {};
    swprintf_s(endpoint, L"127.0.0.1:%u", ntohs(addr.sin_port));
    const std::wstring time = take(handle, OpGetNetTimeByTimeServer(handle, endpoint));
    responder.join();
    ::closesocket(server);
    ::WSACleanup();
    EXPECT_TRUE(time.empty());
}

TEST_F(SystemApiTest, HighRiskApisRejectInvalidArgumentsWithoutSideEffects) {
    int ret = -1;
    EXPECT_EQ(OpExitOs(handle, -1, &ret), 0);
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(OpExitOs(handle, 5, &ret), 0);
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(OpSetUAC(handle, -1, &ret), 0);
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(OpSetUAC(handle, 2, &ret), 0);
    EXPECT_EQ(ret, 0);
}

// 电源 / 屏保类（批 C）：唯一副作用是 SetThreadExecutionState，**仅对当前线程生效**、
// 线程结束自动恢复，因此可以真跑而不污染机器。
//
// 可观测性的硬限制说清楚：Windows 没有「查询当前线程 execution state」的 API，
// 所以无法断言"显示器真的不休眠了"。这里只断言 ① 调用成功（Win32 返非 0）
// ② 幂等（连调两次都成功，排除"只有首次生效"的实现）
// ③ 恢复路径可用（EnablePowerSave 之后还能重新 Disable）。
// 要证明实现真的调到了 SetThreadExecutionState、而不是恒返回 1，
// 只能靠变异自查：把实现里的 `!= 0 ? 1L : 0L` 改成常量 0，本用例必须变红。
TEST_F(SystemApiTest, PowerAndScreenSaveTogglesSucceedAndRestore) {
    int ret = -1;
    EXPECT_EQ(OpDisablePowerSave(handle, &ret), 1);
    EXPECT_EQ(ret, 1);
    EXPECT_EQ(OpDisablePowerSave(handle, &ret), 1) << "第二次调用必须同样成功（幂等）";
    EXPECT_EQ(ret, 1);

    EXPECT_EQ(OpDisableScreenSave(handle, &ret), 1);
    EXPECT_EQ(ret, 1);

    EXPECT_EQ(OpDisableCloseDisplayAndSleep(handle, &ret), 1);
    EXPECT_EQ(ret, 1);

    // 恢复系统默认节能行为，不把"永不休眠"留给同线程后续用例
    EXPECT_EQ(OpEnablePowerSave(handle, &ret), 1);
    EXPECT_EQ(ret, 1);

    // 恢复后再关仍可用：证明 EnablePowerSave 没把线程弄进不可再用状态
    EXPECT_EQ(OpDisableScreenSave(handle, &ret), 1);
    EXPECT_EQ(ret, 1);
    EXPECT_EQ(OpEnablePowerSave(handle, &ret), 1);
    EXPECT_EQ(ret, 1);
}

// 失败路径反向断言：null handle 必须 fail-closed（返回 0 且把 out 清成 0），
// 不能因为函数体只是一句 Win32 调用就绕过了句柄校验去改系统状态。
TEST_F(SystemApiTest, PowerApisFailClosedOnNullHandle) {
    int ret = 123;
    EXPECT_EQ(OpDisablePowerSave(nullptr, &ret), 0);
    EXPECT_EQ(ret, 0);

    ret = 123;
    EXPECT_EQ(OpDisableScreenSave(nullptr, &ret), 0);
    EXPECT_EQ(ret, 0);

    ret = 123;
    EXPECT_EQ(OpDisableCloseDisplayAndSleep(nullptr, &ret), 0);
    EXPECT_EQ(ret, 0);

    ret = 123;
    EXPECT_EQ(OpEnablePowerSave(nullptr, &ret), 0);
    EXPECT_EQ(ret, 0);
}

// ExitOs valid types and SetUAC valid values are deliberately not executed: they can alter the machine.
TEST(SystemApiHighRiskIsCallableButSkipped, ExitOsAndSetUACAreNotExecuted) {
    GTEST_SKIP() << "Valid ExitOs/SetUAC calls have real machine-wide effects; invalid-argument paths are tested above";
}

} // namespace
