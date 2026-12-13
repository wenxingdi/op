// 批 E 遗留补齐（2026-12-13）：9 个批次 E 内存/进程 API 的**跨进程路径**端到端。
//
// 为什么需要这个文件：批 E 全部用例此前都在 hwnd=0（本进程）闭环，于是这三条远程分支
// 从来没被真正执行过 ——
//   1) 搜索类：PrepareProcess → OpenProcess + ReadProcessMemory 分块读；
//   2) OpGetRemoteApiAddress：BlackBone 解析**目标进程**的导出表（还会追转发导出）；
//   3) OpGetCommandLine：NtQueryInformationProcess / PEB 读远端命令行。
// 它们在 hwnd=0 时全部走短路分支（直接 GetProcAddress / GetCommandLineW），一行远程代码都不执行。
//
// 靶子：plain_carrier.exe --memmark 自报一张 64KB「已知布局」靶页（布局见 scripts/plain_carrier.cpp
// 顶部注释）。靶页偏移与期望值在本文件里**独立硬编码**，与载体侧不共用宏 —— 任何一侧写错，
// 用例必红；共用定义会让"同一份错误"两边一起错，等于没测。
//
// 判据纪律（与 memory_typo_test.cpp 一致，且更严）：
//   - 命中地址断言**精确相等**，不用"非空"交差；
//   - 每条正向断言都配一条反向（改值/改串/改字节 ⇒ 必须搜不到）；
//   - 进程身份用"测试侧生成的 marker 出现在返回值里"钉住，而不是"pid 看着不一样"。

#include <gtest/gtest.h>

#include <op_c_api.h>

#include <Windows.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "plain_carrier_support.h"

namespace {

struct CApiHandle {
    op_handle handle = OpCreate();
    ~CApiHandle() { OpDestroy(handle); }
};

// JSON 里取 "<key>":"<hex>" 的值（OpVirtualQueryEx 的地址类字段）。
bool json_hex(const std::wstring &json, const wchar_t *key, uintptr_t *out) {
    const std::wstring needle = std::wstring(L"\"") + key + L"\":\"";
    const size_t pos = json.find(needle);
    if (pos == std::wstring::npos)
        return false;
    size_t cur = pos + needle.size();
    uintptr_t value = 0;
    bool any = false;
    while (cur < json.size() && json[cur] != L'"') {
        const wchar_t c = json[cur++];
        value <<= 4;
        if (c >= L'0' && c <= L'9')
            value |= static_cast<uintptr_t>(c - L'0');
        else if (c >= L'A' && c <= L'F')
            value |= static_cast<uintptr_t>(c - L'A' + 10);
        else if (c >= L'a' && c <= L'f')
            value |= static_cast<uintptr_t>(c - L'a' + 10);
        else
            return false;
        any = true;
    }
    if (!any)
        return false;
    *out = value;
    return true;
}

// JSON 里取 "<key>":<十进制> 的值（state / protect / size）。
bool json_uint(const std::wstring &json, const wchar_t *key, unsigned long long *out) {    const std::wstring needle = std::wstring(L"\"") + key + L"\":";
    const size_t pos = json.find(needle);
    if (pos == std::wstring::npos)
        return false;
    size_t cur = pos + needle.size();
    unsigned long long value = 0;
    bool any = false;
    while (cur < json.size() && json[cur] >= L'0' && json[cur] <= L'9') {
        value = value * 10 + static_cast<unsigned long long>(json[cur++] - L'0');
        any = true;
    }
    if (!any)
        return false;
    *out = value;
    return true;
}

// 纯十六进制串（无 0x 前缀，如 OpGetModuleBaseAddr 的返回）-> uintptr。
// 与 op_test::HexU 互逆；解析失败返回 0（0 不是合法模块基址，调用方据 0 判红）。
uintptr_t parse_hex(const std::wstring &hex) {
    uintptr_t value = 0;
    for (wchar_t c : hex) {
        value <<= 4;
        if (c >= L'0' && c <= L'9')
            value |= static_cast<uintptr_t>(c - L'0');
        else if (c >= L'A' && c <= L'F')
            value |= static_cast<uintptr_t>(c - L'A' + 10);
        else if (c >= L'a' && c <= L'f')
            value |= static_cast<uintptr_t>(c - L'a' + 10);
        else
            return 0;
    }
    return value;
}

// plain_carrier.cpp --memmark 的靶页布局（本文件独立硬编码，改载体不改这里就该红）。
constexpr size_t kMemMarkBytes = 64 * 1024;
constexpr uintptr_t kOffInt32A = 0x100; // 0x11223344
constexpr uintptr_t kOffInt32B = 0x104; // -123456789
constexpr uintptr_t kOffInt64 = 0x108;  // 0x0123456789ABCDEF
constexpr uintptr_t kOffDouble = 0x110; // 3.141592653589793
constexpr uintptr_t kOffFloatA = 0x118; // 2.5f
constexpr uintptr_t kOffFloatB = 0x11C; // -0.5f
constexpr uintptr_t kOffWide = 0x120;   // L"OP远程靶子ABC"
constexpr uintptr_t kOffAnsi = 0x200;   // "OPANSI-TARGET-XYZ"
constexpr uintptr_t kOffSig = 0x300;    // 11 22 33 44 55 66 77 88

constexpr int32_t kValInt32A = 0x11223344;
constexpr int32_t kValInt32B = -123456789;
constexpr int64_t kValInt64 = 0x0123456789ABCDEFll;
constexpr double kValDouble = 3.141592653589793;
constexpr float kValFloatA = 2.5f;
constexpr float kValFloatB = -0.5f;

class MemoryRemoteTest : public ::testing::Test {
  protected:
    void SetUp() override {
        // marker 进命令行 + 回报文件：证明"远程读到的命令行属于这一次启动"，
        // 而不是撞上某个残留进程。带 pid + tick，同机并发跑也不会重名。
        marker_ = L"OPMK-" + std::to_wstring(::GetCurrentProcessId()) + L"-" +
                  std::to_wstring(static_cast<unsigned long long>(::GetTickCount64()));
        ASSERT_TRUE(carrier_.Start(30, marker_, true))
            << "plain_carrier.exe 起不来（先确认 op_test.exe 同目录有它，且已 --memmark 构建）";
        hwnd_ = reinterpret_cast<intptr_t>(carrier_.hwnd());
        ASSERT_NE(hwnd_, 0);

        bool ok = false;
        mem_ = carrier_.hex_field("mem", &ok);
        ASSERT_TRUE(ok) << "载体回报文件缺 mem= 行（--memmark 没生效？）";
        ASSERT_NE(mem_, 0);
        const uintptr_t size = carrier_.hex_field("mem_size", &ok);
        ASSERT_TRUE(ok);
        ASSERT_EQ(size, kMemMarkBytes) << "靶页尺寸与测试侧硬编码不一致";
        range_ = op_test::RangeStr(mem_, kMemMarkBytes);
    }

    void TearDown() override { carrier_.Stop(); }

    // 载体内某个偏移的绝对地址（大写十六进制串，op 的返回口径）。
    std::wstring at(uintptr_t offset) const { return op_test::HexU(mem_ + offset); }

    op_test::PlainCarrier carrier_;
    intptr_t hwnd_ = 0;
    uintptr_t mem_ = 0;
    std::wstring marker_;
    std::wstring range_;
};

// ===================== 一、进程身份 / 命令行（PEB 路径）=====================

TEST_F(MemoryRemoteTest, RemotePidAndCommandLineIdentifyThisCarrier) {
    CApiHandle api;

    // ① OpOpenProcess 远程分支：报的 pid 必须等于载体自报的 pid，且不是自己。
    int pid = -1;
    ASSERT_EQ(OpOpenProcess(api.handle, hwnd_, &pid), 1) << "远程窗口所在进程必然可以读写打开";
    EXPECT_EQ(pid, static_cast<int>(carrier_.pid()));
    EXPECT_NE(pid, static_cast<int>(::GetCurrentProcessId())) << "报了自己的 pid = 根本没走远程分支";

    // ② OpGetCommandLine 远程分支（NtQueryInformationProcess 主路径 / PEB 退化路径）：
    //    marker 是**测试侧**这一轮生成的，出现在远端命令行里才算真的读到了目标进程。
    const std::wstring cmd = OpGetCommandLine(api.handle, hwnd_);
    ASSERT_FALSE(cmd.empty()) << "远程命令行读到空串";
    EXPECT_NE(cmd.find(marker_), std::wstring::npos) << "命令行里没有本轮 marker：" << cmd.c_str();
    EXPECT_NE(cmd.find(L"plain_carrier.exe"), std::wstring::npos) << cmd.c_str();
    EXPECT_EQ(cmd.find(L"op_test"), std::wstring::npos) << "读到了自己的命令行 = hwnd 被忽略";
    EXPECT_NE(cmd, std::wstring(::GetCommandLineW())) << "与本进程命令行完全相同 = 走了本进程短路分支";
}

// ===================== 二、PE 导出解析（BlackBone GetExport）=====================

TEST_F(MemoryRemoteTest, RemoteApiAddressResolvesCarrierOwnExport) {
    CApiHandle api;

    // ① **硬判据**：目标进程**自有**导出（plain_carrier.exe!OpCarrierMarkerExport）。
    //    载体把自己的 GetProcAddress 结果写进回报文件；远程解析必须精确等于它。
    //    为什么只有这条算数：op_test 进程里根本没加载 plain_carrier.exe，忽略 hwnd
    //    退回本进程的实现拿不到这个模块 ⇒ 返回空串，断言必红。
    bool ok = false;
    const uintptr_t marker = carrier_.hex_field("self_marker_export", &ok);
    ASSERT_TRUE(ok) << "载体回报文件缺 self_marker_export= 行";
    ASSERT_NE(marker, 0) << "载体自己都没取到自有导出（--memmark 版本的 exe 才有导出表）";
    const std::wstring own = OpGetRemoteApiAddress(api.handle, hwnd_, L"plain_carrier.exe", L"OpCarrierMarkerExport");
    EXPECT_EQ(own, op_test::HexU(marker)) << "没解析出载体进程的自有导出地址";

    // 反向：本进程分支（hwnd=0）查同一个模块必须失败 —— 不加载就没有导出。
    EXPECT_EQ(std::wstring(OpGetRemoteApiAddress(api.handle, 0, L"plain_carrier.exe", L"OpCarrierMarkerExport")),
              std::wstring())
        << "本进程也有 plain_carrier.exe 的导出？那上面那条判据就失去区分力了";

    // ② 系统 DLL 只做"能解析"冒烟，**不能**用"远程 != 本地"当证据：
    //    Windows 对 KnownDLLs 采用跨进程共享基址，2026-12-13 实测本进程与载体的
    //    kernel32!GetProcAddress 同为 0x7FFCB75EA310。这里只断言"解析结果等于载体自报值"，
    //    并显式记录同址这一事实，避免后来人误以为它证明了远程。
    const uintptr_t k32 = carrier_.hex_field("self_k32_getproc", &ok);
    ASSERT_TRUE(ok);
    const std::wstring got = OpGetRemoteApiAddress(api.handle, hwnd_, L"kernel32.dll", L"GetProcAddress");
    EXPECT_EQ(got, op_test::HexU(k32));
    FARPROC local = ::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"), "GetProcAddress");
    ASSERT_NE(local, nullptr);
    RecordProperty("kernel32_shared_base",
                   got == op_test::HexU(reinterpret_cast<uintptr_t>(local))
                       ? "本机系统 DLL 跨进程共享基址（两进程同址）=> 系统 DLL 导出地址无法证明远程解析"
                       : "两进程同址关系不成立（本机对该 DLL 做了独立随机化）");

    // ③ 反向：不存在的导出 / 不存在的模块 -> 空串（不许"随便返回一个地址"）。
    EXPECT_EQ(std::wstring(OpGetRemoteApiAddress(api.handle, hwnd_, L"kernel32.dll", L"NoSuchExport_xyz")),
              std::wstring());
    EXPECT_EQ(std::wstring(OpGetRemoteApiAddress(api.handle, hwnd_, L"no_such_module_xyz.dll", L"GetProcAddress")),
              std::wstring());
}

// ===================== 三、类型化搜索（OpenProcess + 分块远程读）=====================

TEST_F(MemoryRemoteTest, RemoteTypedSearchesHitPlantedSlots) {
    CApiHandle api;

    // 靶页里每个特征值都只出现一次（其余 0xCC 填充不可能与它们撞车），因此命中地址必须唯一且精确。
    EXPECT_EQ(std::wstring(OpFindInt(api.handle, hwnd_, range_.c_str(), 0, kValInt32A, 1, 0)), at(kOffInt32A))
        << "int32 0x11223344 未命中 0x100";
    EXPECT_EQ(std::wstring(OpFindInt(api.handle, hwnd_, range_.c_str(), 0, kValInt32B, 1, 0)), at(kOffInt32B))
        << "int32 -123456789 未命中 0x104";
    EXPECT_EQ(std::wstring(OpFindInt(api.handle, hwnd_, range_.c_str(), 3, kValInt64, 1, 0)), at(kOffInt64))
        << "int64 0x0123456789ABCDEF 未命中 0x108";
    EXPECT_EQ(std::wstring(OpFindFloat(api.handle, hwnd_, range_.c_str(), kValFloatA, 1, 0)), at(kOffFloatA))
        << "float 2.5 未命中 0x118";
    EXPECT_EQ(std::wstring(OpFindFloat(api.handle, hwnd_, range_.c_str(), kValFloatB, 1, 0)), at(kOffFloatB))
        << "float -0.5 未命中 0x11C";
    EXPECT_EQ(std::wstring(OpFindDouble(api.handle, hwnd_, range_.c_str(), kValDouble, 1, 0)), at(kOffDouble))
        << "double 3.141592653589793 未命中 0x110";

    // 反向：靶页里不存在的值必须搜不到（否则说明拿的是本地/缓存内容而不是远端真实内存）。
    EXPECT_EQ(std::wstring(OpFindInt(api.handle, hwnd_, range_.c_str(), 3, 0x7EDCBA9876543210ll, 1, 0)),
              std::wstring());
    EXPECT_EQ(std::wstring(OpFindFloat(api.handle, hwnd_, range_.c_str(), 2.5000005, 1, 0)), std::wstring());
    EXPECT_EQ(std::wstring(OpFindDouble(api.handle, hwnd_, range_.c_str(), 3.1415926535897931 + 1e-9, 1, 0)),
              std::wstring());

    // 范围外：把范围挪到靶页之后 1MB，同样的值必须搜不到（证明范围参数真的约束了扫描）。
    const std::wstring outside = op_test::RangeStr(mem_ + kMemMarkBytes, 0x1000);
    EXPECT_EQ(std::wstring(OpFindInt(api.handle, hwnd_, outside.c_str(), 3, kValInt64, 1, 0)), std::wstring());
}

TEST_F(MemoryRemoteTest, RemoteStringAndSignatureSearchesHitPlantedSlots) {
    CApiHandle api;

    // ① UTF-16：特征码含结尾 0 ⇒ 前缀子串必须搜不到（漏了结尾 0 就会命中前缀）。
    const wchar_t wide[] = L"OP\u8FDC\u7A0B\u9776\u5B50ABC";
    EXPECT_EQ(std::wstring(OpFindString(api.handle, hwnd_, range_.c_str(), wide, 1, 1, 0)), at(kOffWide));
    EXPECT_EQ(std::wstring(OpFindString(api.handle, hwnd_, range_.c_str(), L"OP\u8FDC\u7A0B\u9776\u5B50AB", 1, 1, 0)),
              std::wstring())
        << "前缀子串命中 = 特征码没带结尾 0";

    // ② ANSI 同上。
    EXPECT_EQ(std::wstring(OpFindString(api.handle, hwnd_, range_.c_str(), L"OPANSI-TARGET-XYZ", 0, 1, 0)),
              at(kOffAnsi));
    EXPECT_EQ(std::wstring(OpFindString(api.handle, hwnd_, range_.c_str(), L"OPANSI-TARGET-XY", 0, 1, 0)),
              std::wstring());

    // ③ 特征码按**字节序**匹配，不是按"整数值"匹配：
    //    靶页 0x100 是 int32 0x11223344（小端字节 44 33 22 11），0x300 才是字节 11 22 33 44 ...
    //    搜 "1122334455667788" 只能命中 0x300，搜 "44332211" 只能命中 0x100。
    //    这条能抓住"把特征码当整数解析"或"大小端搞反"两类错误。
    EXPECT_EQ(std::wstring(OpFindData(api.handle, hwnd_, range_.c_str(), L"1122334455667788")), at(kOffSig));
    EXPECT_EQ(std::wstring(OpFindData(api.handle, hwnd_, range_.c_str(), L"44332211")), at(kOffInt32A));
    // 反向：改最后一个字节必须搜不到
    EXPECT_EQ(std::wstring(OpFindData(api.handle, hwnd_, range_.c_str(), L"11223344556677FF")), std::wstring());

    // ④ 通配符：?? 只跳过字节比较，其余必须逐字节相同
    EXPECT_EQ(std::wstring(OpFindData(api.handle, hwnd_, range_.c_str(), L"11223344556677??")), at(kOffSig));
    EXPECT_EQ(std::wstring(OpFindData(api.handle, hwnd_, range_.c_str(), L"11223344556678??")), std::wstring());
}

// 远程模块名的**规范化口径**：本进程分支靠 loader（GetModuleHandleW）自动补扩展名，
// 远程分支靠 BlackBone 的模块表精确名匹配 ⇒ 必须由实现把两条路径对齐，否则同一入参
// 在 hwnd=0 / hwnd!=0 下结果不同。这条用例把对齐结果钉住。
//
// ⚠ 实现侧有一个坑（2026-12-13 实测）：**不能用"先查原名、失败再补 .dll 重试"**。
// 同一 Process 实例上第一次 GetExport(L"kernel32") 失败之后，紧接着的
// GetExport(L"kernel32.dll") 仍返回失败（黑盒现象，BlackBone 内部状态被第一次失败污染），
// 于是"重试式"修复看起来写了却完全无效；必须在**首次查询前**就把名字补全。
TEST_F(MemoryRemoteTest, RemoteModuleNameFormsNormalizeToSameExport) {
    CApiHandle api;
    const std::wstring full = OpGetRemoteApiAddress(api.handle, hwnd_, L"kernel32.dll", L"GetProcAddress");
    ASSERT_FALSE(full.empty());

    // 省略扩展名 / 全大写：必须与全名同址（这三条一起钉住"规范化"而不是"碰巧"）。
    EXPECT_EQ(std::wstring(OpGetRemoteApiAddress(api.handle, hwnd_, L"kernel32", L"GetProcAddress")), full)
        << "省略扩展名的远程查找失败或指向别处";
    EXPECT_EQ(std::wstring(OpGetRemoteApiAddress(api.handle, hwnd_, L"KERNEL32.DLL", L"GetProcAddress")), full)
        << "大小写不敏感这条不成立";

    // 反向：换个模块必须是**不同**地址（否则说明根本没按模块名查，而是返回了同一个东西）。
    const std::wstring kernelbase = OpGetRemoteApiAddress(api.handle, hwnd_, L"kernelbase", L"GetProcAddress");
    ASSERT_FALSE(kernelbase.empty());
    EXPECT_NE(kernelbase, full) << "kernelbase 与 kernel32 返回同一地址 = 模块名被忽略";

    // 反向：模块存在但无该导出 -> 空（user32 没有 GetProcAddress）；exe 无导出表 -> 空。
    EXPECT_EQ(std::wstring(OpGetRemoteApiAddress(api.handle, hwnd_, L"user32", L"GetProcAddress")), std::wstring());
    EXPECT_EQ(std::wstring(OpGetRemoteApiAddress(api.handle, hwnd_, L"plain_carrier", L"GetProcAddress")),
              std::wstring());
}

// 同一"模块名规范化"规则的另两个出口：GetModuleBaseAddr（走 str2address 的 `<mod>`
// 语法，远程分支是 BlackBone 模块表的 map 精确查名）与 GetModuleSize（EnumProcessModules
// + GetModuleBaseNameW + _wcsicmp 精确比较）。
//
// 2026-12-13 修 RemoteModuleExportAddr 时只改了那一条出口，这两条仍不认省略扩展名的
// 模块名：实测 hwnd=0 时 `GetModuleSize(0, L"kernel32")` = 0 而全名 = 729088；
// hwnd!=0 时 `GetModuleBaseAddr(hwnd, L"kernel32")` 返回空。三条出口各写一遍后缀逻辑
// 迟早再漂，故统一到 normalize_module_name，本用例就是钉住"三处一致"。
TEST_F(MemoryRemoteTest, RemoteModuleBaseAndSizeAcceptBareName) {
    CApiHandle api;

    // ① GetModuleBaseAddr：远程路径真的走 BlackBone 模块表（本进程那条靠 loader 宽松，
    //    天然看不出问题，所以这条必须在载体进程上验）。
    const std::wstring base_full = OpGetModuleBaseAddr(api.handle, hwnd_, L"kernel32.dll");
    ASSERT_FALSE(base_full.empty()) << "拿不到远程 kernel32 基址";
    EXPECT_EQ(std::wstring(OpGetModuleBaseAddr(api.handle, hwnd_, L"kernel32")), base_full)
        << "远程基址不认省略扩展名的模块名";
    EXPECT_EQ(std::wstring(OpGetModuleBaseAddr(api.handle, hwnd_, L"KERNEL32.DLL")), base_full)
        << "远程基址对大小写敏感";

    // ② GetModuleSize：远程 EnumProcessModules。两个名字必须给出同一非零值 ——
    //    只判 `> 0` 是不够的：补错后缀时只要碰巧命中别的模块也会 > 0。
    const long size_full = OpGetModuleSize(api.handle, hwnd_, L"kernel32.dll");
    ASSERT_GT(size_full, 0) << "远程 kernel32 SizeOfImage 应当非零";
    EXPECT_EQ(OpGetModuleSize(api.handle, hwnd_, L"kernel32"), size_full) << "远程大小不认省略扩展名的模块名";

    // ③ 交叉：基址必须页对齐（PE 映像按 SectionAlignment 映射，最小 4KB）。
    //    防止"规范化"把入参改坏后仍返回某个非零垃圾值。
    const uintptr_t base_value = parse_hex(base_full);
    ASSERT_NE(base_value, 0u) << "基址串无法解析: " << base_full.c_str();
    EXPECT_EQ(base_value % 4096u, 0u) << "远程模块基址未按页对齐: " << base_full.c_str();

    // ④ 反向：补 .dll 后仍不存在的模块 -> 空/0（不许"随便返回一个模块"）。
    EXPECT_EQ(std::wstring(OpGetModuleBaseAddr(api.handle, hwnd_, L"no_such_module_xyz")), std::wstring());
    EXPECT_EQ(OpGetModuleSize(api.handle, hwnd_, L"no_such_module_xyz"), 0);

    // ⑤ 钉住已知代价：载体自己是 .exe，省略扩展名会按 .dll 补 -> 查不到。
    //    这条**故意**断言失败语义，避免将来有人把它当 bug「修」成猜 .exe
    //    （猜两次会重新引入 BlackBone 首次失败即污染的问题）。
    EXPECT_EQ(std::wstring(OpGetModuleBaseAddr(api.handle, hwnd_, L"plain_carrier")), std::wstring());
    EXPECT_GT(OpGetModuleSize(api.handle, hwnd_, L"plain_carrier.exe"), 0) << "全名 exe 必须能查到";
}

// ===================== 四、远程虚存查询与释放 =====================
TEST_F(MemoryRemoteTest, RemoteVirtualQueryExDescribesCarrierPage) {
    CApiHandle api;
    const std::wstring json = OpVirtualQueryEx(api.handle, hwnd_, at(0).c_str());
    ASSERT_FALSE(json.empty());

    unsigned long long ok = 0, state = 0, protect = 0, size = 0;
    ASSERT_TRUE(json_uint(json, L"ok", &ok)) << json.c_str();
    EXPECT_EQ(ok, 1ull) << json.c_str();
    ASSERT_TRUE(json_uint(json, L"state", &state)) << json.c_str();
    EXPECT_EQ(state, static_cast<unsigned long long>(MEM_COMMIT)) << json.c_str();
    ASSERT_TRUE(json_uint(json, L"protect", &protect)) << json.c_str();
    EXPECT_EQ(protect, static_cast<unsigned long long>(PAGE_READWRITE)) << json.c_str();
    ASSERT_TRUE(json_uint(json, L"size", &size)) << json.c_str();
    EXPECT_GE(size, static_cast<unsigned long long>(kMemMarkBytes)) << json.c_str();

    // base 必须就是靶页基址（VirtualAlloc 返回的就是 region 起点）
    uintptr_t base = 0;
    ASSERT_TRUE(json_hex(json, L"base", &base)) << json.c_str();
    EXPECT_EQ(base, mem_) << json.c_str();

    // 反向 ①：未映射地址**不是失败路径**。VirtualQueryEx 对用户空间内任何地址都成功，
    // 返回"包含它的 region"，空闲区 state=MEM_FREE。写成 ok=0 会假红（2026-12-13 实测：
    // 地址 0x1 返回 {"ok":1,"base":"0","size":268435456,"state":65536,...}）。
    const std::wstring unmapped = OpVirtualQueryEx(api.handle, hwnd_, L"0000000000000001");
    unsigned long long um_ok = 0, um_state = 0;
    ASSERT_TRUE(json_uint(unmapped, L"ok", &um_ok)) << unmapped.c_str();
    EXPECT_EQ(um_ok, 1ull) << unmapped.c_str();
    ASSERT_TRUE(json_uint(unmapped, L"state", &um_state)) << unmapped.c_str();
    EXPECT_EQ(um_state, static_cast<unsigned long long>(MEM_FREE)) << unmapped.c_str();

    // 反向 ②：真正的失败边界是**超出 x64 用户空间上限**（0x800000000000）的地址，
    // VirtualQueryEx 返回 0 ⇒ ok=0。这条把"确实查了目标进程"与"任何输入都回 ok=1"分开。
    const std::wstring beyond = OpVirtualQueryEx(api.handle, hwnd_, L"0000800000000000");
    unsigned long long b_ok = 1;
    ASSERT_TRUE(json_uint(beyond, L"ok", &b_ok)) << beyond.c_str();
    EXPECT_EQ(b_ok, 0ull) << beyond.c_str();
}

TEST_F(MemoryRemoteTest, RemoteFreeReleasesCarrierPageButNotItsImage) {
    CApiHandle api;

    // ① 释放前必须是已提交（顺序判据：先确认真的存在，再释放，再看它没了）
    const std::wstring before = OpVirtualQueryEx(api.handle, hwnd_, at(0).c_str());
    unsigned long long state = 0;
    ASSERT_TRUE(json_uint(before, L"state", &state)) << before.c_str();
    ASSERT_EQ(state, static_cast<unsigned long long>(MEM_COMMIT)) << before.c_str();

    // ② 跨进程释放：VirtualFreeEx 作用在**目标进程**，返回 1
    EXPECT_EQ(OpFreeProcessMemory(api.handle, hwnd_, at(0).c_str(), 0, 0), 1)
        << "远程释放失败（RemoteFreeMemory 的 OpenProcess/VirtualFreeEx 分支没生效？）";

    // ③ 释放后同一地址必须变成 MEM_FREE —— 这是"真的在别人进程里解映射了"的唯一硬证据
    const std::wstring after = OpVirtualQueryEx(api.handle, hwnd_, at(0).c_str());
    unsigned long long state_after = 0;
    ASSERT_TRUE(json_uint(after, L"state", &state_after)) << after.c_str();
    EXPECT_EQ(state_after, static_cast<unsigned long long>(MEM_FREE)) << after.c_str();

    // ④ 反向：同一地址再释放一次必须失败（页已经不在了）
    EXPECT_EQ(OpFreeProcessMemory(api.handle, hwnd_, at(0).c_str(), 0, 0), 0);

    // ⑤ 安全边界：对载体自己的**镜像**做 MEM_RELEASE 必须失败（镜像页不可释放），
    //    且载体必须还活着 —— 若实现把 hwnd 对应的 pid 搞错、真去释放了宿主或自己，
    //    IsWindow 立刻变假。
    const wchar_t *image_base = OpGetModuleBaseAddr(api.handle, hwnd_, L"plain_carrier.exe");
    ASSERT_NE(image_base, nullptr);
    EXPECT_EQ(OpFreeProcessMemory(api.handle, hwnd_, image_base, 0, 0), 0) << "竟然释放了别人的镜像页";
    EXPECT_TRUE(::IsWindow(carrier_.hwnd())) << "载体窗口消失：释放打错了目标进程";

    // ⑥ 载体进程仍在运行（窗口活着 ≠ 进程没崩，两个都查）
    DWORD exit_code = 0;
    ASSERT_TRUE(::GetExitCodeProcess(carrier_.process(), &exit_code));
    EXPECT_EQ(exit_code, static_cast<DWORD>(STILL_ACTIVE));
}

} // namespace
