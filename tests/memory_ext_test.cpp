// 内存三件套 + 模块列表自测（P2 第二十二批，2026-10-15）。
// 全部走本进程（hwnd=0）：分配/保护/读写闭环可在任何桌面会话验证；
// 模块大小与列表用进程自身 exe 断言，不依赖外部目标。

#include <gtest/gtest.h>

#include <op_c_api.h>

#include <Windows.h>

#include <cwchar>
#include <string>

namespace {

struct CApiHandle {
    op_handle handle = OpCreate();
    ~CApiHandle() {
        OpDestroy(handle);
    }
};

// 当前 exe 的模块基名（如 "op_test.exe"）。
std::wstring self_module_name() {
    wchar_t path[MAX_PATH] = {0};
    if (!GetModuleFileNameW(nullptr, path, MAX_PATH))
        return L"";
    const wchar_t *base = path;
    for (const wchar_t *p = path; *p; ++p) {
        if (*p == L'\\' || *p == L'/')
            base = p + 1;
    }
    return base;
}

// 大写十六进制串 -> uintptr（测试辅助）。
uintptr_t hex_to_ptr(const wchar_t *hex) {
    if (!hex)
        return 0;
    uintptr_t v = 0;
    while (*hex) {
        const wchar_t c = *hex++;
        v <<= 4;
        if (c >= L'0' && c <= L'9')
            v |= static_cast<uintptr_t>(c - L'0');
        else if (c >= L'A' && c <= L'F')
            v |= static_cast<uintptr_t>(c - L'A' + 10);
        else if (c >= L'a' && c <= L'f')
            v |= static_cast<uintptr_t>(c - L'a' + 10);
        else
            return 0;
    }
    return v;
}

TEST(MemoryExtTest, GetModuleSizeSelfAndMissing) {
    CApiHandle api;
    const std::wstring self = self_module_name();
    ASSERT_FALSE(self.empty());
    // 自身模块大小：PE 映像 SizeOfImage，至少 64KB 量级
    const long size = OpGetModuleSize(api.handle, 0, self.c_str());
    EXPECT_GT(size, 0);
    // 不存在的模块返回 0
    EXPECT_EQ(OpGetModuleSize(api.handle, 0, L"no_such_module_xyz.dll"), 0);
    // 空串返回 0
    EXPECT_EQ(OpGetModuleSize(api.handle, 0, L""), 0);
}

// 模块名口径：省略扩展名按 .dll 补全（`ProcessMemory.cpp` 的 normalize_module_name）。
// 本进程路径走 EnumProcessModules + GetModuleBaseNameW（返回磁盘真实文件名）+ _wcsicmp
// 精确比较，不补后缀 ⇒ 2026-12-13 之前 `kernel32` 恒返回 0，而 `kernel32.dll` 是 729088。
// 这条不需要载体进程就能抓到，所以放在本文件做第一道红线。
TEST(MemoryExtTest, ModuleNameWithoutExtensionResolvesToSameModule) {
    CApiHandle api;

    const long full = OpGetModuleSize(api.handle, 0, L"kernel32.dll");
    ASSERT_GT(full, 0) << "kernel32.dll 的 SizeOfImage 应当非零";
    EXPECT_EQ(OpGetModuleSize(api.handle, 0, L"kernel32"), full) << "省略扩展名未按 .dll 补全";
    EXPECT_EQ(OpGetModuleSize(api.handle, 0, L"KERNEL32.DLL"), full) << "模块名匹配应大小写不敏感";

    // 基址侧同口径。本进程走 loader（本就宽松），这条防后续改动把它改坏，
    // 也保证「大小 / 基址」两个出口对同一入参给出同一模块。
    const std::wstring base_full = OpGetModuleBaseAddr(api.handle, 0, L"kernel32.dll");
    ASSERT_FALSE(base_full.empty());
    EXPECT_EQ(std::wstring(OpGetModuleBaseAddr(api.handle, 0, L"kernel32")), base_full);

    // 反向：补 .dll 后仍不存在 -> 0（不许"模糊匹配到某个模块"）。
    EXPECT_EQ(OpGetModuleSize(api.handle, 0, L"no_such_module_xyz"), 0);

    // 钉住已知代价：自身是 .exe，省略扩展名会补成 .dll 而查不到。
    // 故意断言这个失败语义，避免将来被"修"成先试 .dll 再试 .exe ——
    // 两次查询会重新踩上 BlackBone「首次失败即污染」的坑（见 ProcessMemory.cpp 注释）。
    std::wstring stem = self_module_name();
    const size_t dot = stem.rfind(L'.');
    ASSERT_NE(dot, std::wstring::npos) << "自身模块名应带扩展名: " << stem.c_str();
    stem.resize(dot);
    EXPECT_EQ(OpGetModuleSize(api.handle, 0, stem.c_str()), 0) << "exe 不得被省略扩展名命中";
    EXPECT_GT(OpGetModuleSize(api.handle, 0, self_module_name().c_str()), 0) << "全名 exe 必须能查到";
}

TEST(MemoryExtTest, GetModuleInfoListContainsSelf) {    CApiHandle api;
    const std::wstring json = OpGetModuleInfoList(api.handle, 0);
    ASSERT_FALSE(json.empty());
    EXPECT_NE(json.find(L"\"ok\":1"), std::wstring::npos);
    EXPECT_NE(json.find(L"\"modules\":["), std::wstring::npos);
    const std::wstring self = self_module_name();
    ASSERT_FALSE(self.empty());
    EXPECT_NE(json.find(self), std::wstring::npos) << "模块列表应包含自身 exe: " << self.c_str();
}

TEST(MemoryExtTest, VirtualAllocProtectWriteReadRoundTrip) {
    CApiHandle api;
    // 默认参数分配 4KB（MEM_COMMIT|MEM_RESERVE / PAGE_READWRITE）
    // 注意：返回值在共享 string_result 缓冲里，OpReadData 等 call_string 接口会先 clear
    // 它——跨调用使用前必须立即拷贝（与 crypto_draw_test 的 Base64 坑同源）。
    const std::wstring addr = OpVirtualAllocEx(api.handle, 0, L"", 4096, 0, 0);
    ASSERT_FALSE(addr.empty());
    const std::wstring addr_hex = addr;
    const uintptr_t addr_value = hex_to_ptr(addr_hex.c_str());
    ASSERT_NE(addr_value, 0u);
    EXPECT_EQ(addr_value % 4096, 0u) << "VirtualAllocEx 返回应按页对齐";

    // 默认可读写：写 "AB12CD" 三字节再读回
    EXPECT_EQ(OpWriteData(api.handle, 0, addr_hex.c_str(), L"AB12CD", 3), 1);
    const std::wstring read_back = OpReadData(api.handle, 0, addr_hex.c_str(), 3);
    EXPECT_EQ(read_back, L"AB12CD");

    // 改保护为 PAGE_NOACCESS(1)，原保护应为 PAGE_READWRITE(4)
    int old_protect = 0;
    EXPECT_EQ(OpVirtualProtectEx(api.handle, 0, addr_hex.c_str(), 4096, 1, &old_protect), 1);
    EXPECT_EQ(old_protect, 4);
    // 保护改成 NOACCESS 后 ReadData 应失败返回空串（读自己进程的 NOACCESS 会失败）
    EXPECT_EQ(std::wstring(OpReadData(api.handle, 0, addr_hex.c_str(), 3)), std::wstring());
    // 改回 READWRITE，读恢复
    EXPECT_EQ(OpVirtualProtectEx(api.handle, 0, addr_hex.c_str(), 4096, 4, &old_protect), 1);
    EXPECT_EQ(old_protect, 1);
    EXPECT_EQ(std::wstring(OpReadData(api.handle, 0, addr_hex.c_str(), 3)), L"AB12CD");

    // 非法表达式地址：VirtualProtectEx 失败、VirtualAllocEx 失败
    EXPECT_EQ(OpVirtualProtectEx(api.handle, 0, L"zzz-not-hex", 4096, 4, &old_protect), 0);
    EXPECT_EQ(std::wstring(OpVirtualAllocEx(api.handle, 0, L"zzz-not-hex", 4096, 0, 0)), std::wstring());
    // 非法窗口句柄：模块大小返回 0
    EXPECT_EQ(OpGetModuleSize(api.handle, 0x7FFFFFFE, self_module_name().c_str()), 0);
}

} // namespace
