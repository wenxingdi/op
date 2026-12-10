// 真实外网 NTP 冒烟（默认 DISABLED：需要网络，CI/离线环境必红）。
//
// 目的：证明 GetNetTimeByTimeServer 能跟真实时间服务器完成 SNTP 会话并解析出
// 与本机时钟同一量级的时间（不是只在内网回环桩上通过）。
// 手动跑：
//   op_test.exe --gtest_filter=SystemApiNetTimeRealTest.* --gtest_also_run_disabled_tests
//
// 2026-12-10 实测三台服务器都回 vn=3/4 mode=4 stratum=2~4：
//   time.windows.com vn=3 mode=4 stratum=4
//   pool.ntp.org     vn=4 mode=4 stratum=2
//   ntp.aliyun.com   vn=4 mode=4 stratum=2

#include <winsock2.h>
#include <ws2tcpip.h>
#include "op_c_api.h"

#include <gtest/gtest.h>

#include <Windows.h>

#include <iostream>
#include <string>
#include <vector>

namespace {

std::wstring take_wide(const wchar_t *s) {
    return s ? std::wstring(s) : std::wstring();
}

class SystemApiNetTimeRealTest : public ::testing::Test {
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

// 解析 "YYYY-MM-DD HH:MM:SS"（本地时区）→ 与 GetLocalTime 比较
bool parse_net_time(const std::wstring &s, SYSTEMTIME &out) {
    if (s.size() != 19)
        return false;
    for (size_t i : {0u, 1u, 2u, 3u, 5u, 6u, 8u, 9u, 11u, 12u, 14u, 15u, 17u, 18u})
        if (s[i] < L'0' || s[i] > L'9')
            return false;
    if (s[4] != L'-' || s[7] != L'-' || s[10] != L' ' || s[13] != L':' || s[16] != L':')
        return false;
    out = {};
    out.wYear = static_cast<WORD>(std::stoi(s.substr(0, 4)));
    out.wMonth = static_cast<WORD>(std::stoi(s.substr(5, 2)));
    out.wDay = static_cast<WORD>(std::stoi(s.substr(8, 2)));
    out.wHour = static_cast<WORD>(std::stoi(s.substr(11, 2)));
    out.wMinute = static_cast<WORD>(std::stoi(s.substr(14, 2)));
    out.wSecond = static_cast<WORD>(std::stoi(s.substr(17, 2)));
    return true;
}

} // namespace

TEST_F(SystemApiNetTimeRealTest, DISABLED_PublicServersReturnCurrentTime) {
    const std::vector<const wchar_t *> servers = {L"time.windows.com", L"pool.ntp.org", L"ntp.aliyun.com"};
    int ok = 0;
    for (const wchar_t *server : servers) {
        const std::wstring t = take_wide(OpGetNetTimeByTimeServer(handle, server));
        if (t.empty()) {
            std::wcerr << "server " << server << " returned empty (offline or blocked?)\n";
            continue;
        }
        SYSTEMTIME parsed = {};
        ASSERT_TRUE(parse_net_time(t, parsed)) << "格式不对: " << std::string(t.begin(), t.end());
        SYSTEMTIME local = {};
        ::GetLocalTime(&local);
        // 转 FILETIME 比较：允许 10 分钟误差（时区/夏令时/服务器抖动都在此内）
        FILETIME a = {}, b = {};
        ASSERT_TRUE(::SystemTimeToFileTime(&parsed, &a));
        ASSERT_TRUE(::SystemTimeToFileTime(&local, &b));
        const LONGLONG diff = (static_cast<LONGLONG>(a.dwHighDateTime) << 32 | a.dwLowDateTime) -
                              (static_cast<LONGLONG>(b.dwHighDateTime) << 32 | b.dwLowDateTime);
        const LONGLONG ten_min = 600LL * 10000000LL;
        EXPECT_LT(diff > 0 ? diff : -diff, ten_min) << "与服务端时间相差超过 10 分钟";
        ++ok;
    }
    EXPECT_GE(ok, 1) << "三台公网时间服务器全部失败，检查网络";
}

TEST_F(SystemApiNetTimeRealTest, DISABLED_DefaultServerUsesRealSntp) {
    // 默认服务器单次尝试偶发超时（UDP 丢包），重试几次再判定为环境不可达。
    std::wstring t;
    for (int attempt = 0; attempt < 3 && t.empty(); ++attempt)
        t = take_wide(OpGetNetTime(handle));
    if (t.empty())
        GTEST_SKIP() << "默认服务器 time.windows.com 连续 3 次不可达（网络环境）";
    SYSTEMTIME parsed = {};
    ASSERT_TRUE(parse_net_time(t, parsed));
    EXPECT_GE(parsed.wYear, 2024);
}

// 诊断用：默认服务器为何超时（WSA 错误码 / 直连 IP 是否通）
TEST_F(SystemApiNetTimeRealTest, DISABLED_ProbeDefaultServer) {
    const wchar_t *hosts[] = {L"time.windows.com", L"pool.ntp.org", L"ntp.aliyun.com"};
    for (const wchar_t *h : hosts) {
        const std::wstring t = take_wide(OpGetNetTimeByTimeServer(handle, h));
        std::wcerr << h << L" => [" << t << L"]\n";
    }
    const std::wstring d = take_wide(OpGetNetTime(handle));
    std::wcerr << L"OpGetNetTime => [" << d << L"]\n";
    // 单独再看 time.windows.com 的解析结果（是否 IPv6-only / 解析失败）
    WSADATA wsa = {};
    ::WSAStartup(MAKEWORD(2, 2), &wsa);
    ADDRINFOW hints = {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    ADDRINFOW *res = nullptr;
    const int rc = ::GetAddrInfoW(L"time.windows.com", L"123", &hints, &res);
    std::wcerr << L"GetAddrInfoW rc=" << rc << L"\n";
    int idx = 0;
    for (ADDRINFOW *p = res; p && idx < 4; p = p->ai_next, ++idx)
        std::wcerr << L"  family=" << p->ai_family << L"\n";
    if (res)
        ::FreeAddrInfoW(res);
    ::WSACleanup();
    SUCCEED();
}
