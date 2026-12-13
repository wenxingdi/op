// 批次 E（2026-12-10）：内存类型化搜索 4 接口 + 进程管理侧 5 接口自测。
//
// 判据设计（本仓库硬标准：断言必须反向可验证）：
//   1) 纯函数层直接对着**精确十六进制期望值**断言，不做"长度像就行"的宽松比较。
//   2) 搜索类断言不用"返回非空"交差：把值种进自建 VirtualAlloc 页里，然后
//      ①核对命中地址 == 种入地址  ②核对所有命中都落在 [range_begin, range_end] 内
//      ③反向断言：把特征值改掉后同一范围必须搜不到。
//   3) 字符串特征码**含结尾 0** 这条最容易被省掉（省了照样"能搜到"），
//      所以专门用 "ABC" vs "ABCD" 的相邻布局把结尾 0 钉住：若特征码不带结尾 0，
//      搜 "ABC" 会命中 "ABCD" 的前 3 字符 —— 用例必须变红。
//   4) 进程管理侧全部用 hwnd=0（本进程）闭环，唯一的外部依赖是 kernel32 导出地址，
//      它自带"与本地 GetProcAddress 精确相等"的判据，不需要人工核对。

#include <gtest/gtest.h>

#include <op_c_api.h>

#include <Windows.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

// 纯函数层（libop/memory/OpMemoryEx.cpp 同时被编进 op_test，见 tests/CMakeLists.txt）。
#include "memory/OpMemoryEx.h"

namespace {

constexpr size_t kPageBytes = 64 * 1024; // 64KB：留足空间，且远小于扫描器 16MB 分块

// 一页可读写的自建缓冲（析构时整块释放）。搜索类用例全部在它内部种值，
// 这样"命中必须落在自建缓冲内"的断言才有意义。
class OwnPage {
  public:
    OwnPage() {
        base_ = static_cast<unsigned char *>(
            ::VirtualAlloc(nullptr, kPageBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (base_)
            std::memset(base_, 0xCC, kPageBytes); // 0xCC 填充：任何整型特征值都不会撞上
    }
    ~OwnPage() {
        if (base_)
            ::VirtualFree(base_, 0, MEM_RELEASE);
    }
    OwnPage(const OwnPage &) = delete;
    OwnPage &operator=(const OwnPage &) = delete;

    unsigned char *data() { return base_; }
    uintptr_t begin() const { return reinterpret_cast<uintptr_t>(base_); }
    // 搜索范围串 "start-end"（大写十六进制，与 FindData 的 range 表达式同口径）。
    std::wstring range() const { return to_hex(begin()) + L"-" + to_hex(begin() + kPageBytes - 1); }
    uintptr_t at(size_t offset) const { return begin() + offset; }

    template <typename T> void put(size_t offset, T value) { std::memcpy(base_ + offset, &value, sizeof(T)); }
    void put_bytes(size_t offset, const void *src, size_t size) { std::memcpy(base_ + offset, src, size); }

    static std::wstring to_hex(uintptr_t value) {
        static const wchar_t *digits = L"0123456789ABCDEF";
        std::wstring out;
        bool started = false;
        for (int i = static_cast<int>(sizeof(uintptr_t) * 2) - 1; i >= 0; --i) {
            const unsigned nibble = static_cast<unsigned>((value >> (i * 4)) & 0xF);
            if (nibble || started || i == 0) {
                out.push_back(digits[nibble]);
                started = true;
            }
        }
        return out;
    }

  private:
    unsigned char *base_ = nullptr;
};

// "addr|addr" -> 逐项解析成 uintptr；空串解析成空列表；出现非十六进制字符返回 false。
bool split_hits(const std::wstring &text, std::vector<uintptr_t> &out) {
    out.clear();
    if (text.empty())
        return true;
    size_t start = 0;
    while (start <= text.size()) {
        const size_t bar = text.find(L'|', start);
        const std::wstring token = text.substr(start, bar == std::wstring::npos ? std::wstring::npos : bar - start);
        if (token.empty())
            return false;
        uintptr_t value = 0;
        for (wchar_t c : token) {
            value <<= 4;
            if (c >= L'0' && c <= L'9')
                value |= static_cast<uintptr_t>(c - L'0');
            else if (c >= L'A' && c <= L'F')
                value |= static_cast<uintptr_t>(c - L'A' + 10);
            else
                return false; // 只接受大写十六进制
        }
        out.push_back(value);
        if (bar == std::wstring::npos)
            break;
        start = bar + 1;
    }
    return true;
}

// 断言 text 只命中 addresses 这一组地址。
void expect_hits(const std::wstring &text, const std::vector<uintptr_t> &addresses) {
    std::vector<uintptr_t> hits;
    ASSERT_TRUE(split_hits(text, hits)) << "返回串不是合法的大写十六进制列表: " << text.c_str();
    ASSERT_EQ(hits.size(), addresses.size()) << "命中数不符: " << text.c_str();
    for (size_t i = 0; i < addresses.size(); ++i)
        EXPECT_EQ(hits[i], addresses[i]) << "第 " << i << " 个命中地址不符";
}

// 断言所有命中都落在 [lo, hi] 内（防止"搜到了别处同名数据"的假通过）。
void expect_all_within(const std::wstring &text, uintptr_t lo, uintptr_t hi) {
    std::vector<uintptr_t> hits;
    ASSERT_TRUE(split_hits(text, hits));
    for (uintptr_t hit : hits)
        EXPECT_TRUE(hit >= lo && hit <= hi) << "命中越出自建缓冲：0x" << std::hex << hit << std::dec;
}

struct CApiHandle {
    op_handle handle = OpCreate();
    ~CApiHandle() {
        OpDestroy(handle);
    }
};

// JSON 里取 "<key>":"<hex>" 的值。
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

// JSON 里取 "<key>":<十进制> 的值。
bool json_uint(const std::wstring &json, const wchar_t *key, unsigned long long *out) {
    const std::wstring needle = std::wstring(L"\"") + key + L"\":";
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

} // namespace

// ===================== 一、纯函数层：精确十六进制期望值 =====================

TEST(MemoryTypoTest, PatternIntLittleEndianExactHex) {
    using op::memex::PatternInt;
    // 小端：低字节在前
    EXPECT_EQ(PatternInt(0x12345678LL, 0), L"78563412"); // i32
    EXPECT_EQ(PatternInt(0x12345678LL, 4), L"78563412"); // u32 同宽度
    EXPECT_EQ(PatternInt(0LL, 0), L"00000000");
    EXPECT_EQ(PatternInt(0x7FFFFFFFLL, 0), L"FFFFFF7F");
    EXPECT_EQ(PatternInt(0x1234LL, 1), L"3412");         // i16
    EXPECT_EQ(PatternInt(0x12LL, 2), L"12");             // i8
    EXPECT_EQ(PatternInt(0x0102030405060708LL, 3), L"0807060504030201"); // i64
}

TEST(MemoryTypoTest, PatternIntNegativeUsesTwosComplement) {
    using op::memex::PatternInt;
    EXPECT_EQ(PatternInt(-1LL, 0), L"FFFFFFFF");
    // 小端：低字节在前 -> i16 的 -2 = 0xFFFE 落盘字节是 FE FF
    // （若序列化写成大端，这里会得到 "FFFE" —— 正是本条要卡住的错）
    EXPECT_EQ(PatternInt(-2LL, 1), L"FEFF");
    EXPECT_EQ(PatternInt(-1LL, 2), L"FF");     // i8 -1 = 0xFF
    EXPECT_EQ(PatternInt(-128LL, 2), L"80");   // i8 最小值
    EXPECT_EQ(PatternInt(-1LL, 3), L"FFFFFFFFFFFFFFFF");
    // 高位被截断：i8 只留低 8 位（0x1122 -> 0x22）
    EXPECT_EQ(PatternInt(0x1122LL, 2), L"22");
}

TEST(MemoryTypoTest, PatternIntInvalidTypeReturnsEmpty) {
    using op::memex::PatternInt;
    EXPECT_TRUE(PatternInt(1LL, 7).empty());
    EXPECT_TRUE(PatternInt(1LL, -1).empty());
    EXPECT_TRUE(PatternInt(1LL, 1000).empty());
    // 宽度表：0=i32 1=i16 2=i8 3=i64 4=u32 5=u16 6=u8
    EXPECT_EQ(op::memex::IntTypeSize(0), 4u);
    EXPECT_EQ(op::memex::IntTypeSize(1), 2u);
    EXPECT_EQ(op::memex::IntTypeSize(2), 1u);
    EXPECT_EQ(op::memex::IntTypeSize(3), 8u);
    EXPECT_EQ(op::memex::IntTypeSize(4), 4u);
    EXPECT_EQ(op::memex::IntTypeSize(5), 2u);
    EXPECT_EQ(op::memex::IntTypeSize(6), 1u);
    EXPECT_EQ(op::memex::IntTypeSize(7), 0u);
    // 特征码长度必须与宽度表自洽（8 个十六进制字符 = 4 字节）
    for (long type = 0; type <= 6; ++type)
        EXPECT_EQ(PatternInt(0x5A5A5A5A5A5A5A5ALL, type).size(), op::memex::IntTypeSize(type) * 2)
            << "type=" << type;
}

TEST(MemoryTypoTest, PatternFloatBitPatternExactHex) {
    using op::memex::PatternFloat;
    EXPECT_EQ(PatternFloat(1.0f), L"0000803F");
    EXPECT_EQ(PatternFloat(0.0f), L"00000000");
    EXPECT_EQ(PatternFloat(-0.0f), L"00000080"); // 负零 != 零：位模式不同，这正是位模式搜索的价值
    EXPECT_EQ(PatternFloat(-2.5f), L"000020C0");
    EXPECT_EQ(PatternFloat(3.5f), L"00006040");
    // 1 位有效数字不同 -> 特征码必须不同（否则 float 搜索退化成"差不多就中"）
    EXPECT_NE(PatternFloat(1.0f), PatternFloat(1.0000001f));
}

TEST(MemoryTypoTest, PatternDoubleBitPatternExactHex) {
    using op::memex::PatternDouble;
    EXPECT_EQ(PatternDouble(1.0), L"000000000000F03F");
    EXPECT_EQ(PatternDouble(0.0), L"0000000000000000");
    EXPECT_EQ(PatternDouble(-0.25), L"000000000000D0BF");
    EXPECT_EQ(PatternDouble(-1.0), L"000000000000F0BF");
}

TEST(MemoryTypoTest, PatternStringUtf16IncludesTerminator) {
    using op::memex::PatternString;
    // "AB" -> 41 00 42 00 + 结尾 00 00
    EXPECT_EQ(PatternString(L"AB", 1), L"410042000000");
    // 中文 U+4E2D U+6587 -> 2D 4E 87 65 + 00 00
    EXPECT_EQ(PatternString(L"中文", 1), L"2D4E87650000");
    // 结尾 0 的字节数必须精确是 2（4 个十六进制字符），不是 1 也不是 4
    const std::wstring ab = PatternString(L"AB", 1);
    EXPECT_EQ(ab.size(), 12u) << "UTF-16 \"AB\" 应为 2*2+2=6 字节";
    EXPECT_EQ(ab, L"4100" + std::wstring(L"4200") + L"0000");
    // 单字符："A" -> 41 00 + 00 00（与 "AB" 互为前缀但绝不相等）
    EXPECT_EQ(PatternString(L"A", 1), L"41000000");
    EXPECT_NE(PatternString(L"A", 1), ab);
}

TEST(MemoryTypoTest, PatternStringAnsiAndUtf8AndRejects) {
    using op::memex::PatternString;
    // ASCII 在 ANSI/UTF-8 下字节相同，都带结尾 0
    EXPECT_EQ(PatternString(L"AB", 0), L"414200");
    EXPECT_EQ(PatternString(L"AB", 2), L"414200");
    // 中文：ANSI 走本机代码页（GBK 环境 4 字节），UTF-8 是 6 字节；两者必须不同
    const std::wstring ansi = PatternString(L"中文", 0);
    const std::wstring utf8 = PatternString(L"中文", 2);
    EXPECT_FALSE(ansi.empty());
    EXPECT_EQ(utf8, L"E4B8ADE6968700"); // U+4E2D E4B8AD / U+6587 E69687 + 00
    // 非法 type / 空串 -> 空串（调用方据此拒绝，绝不能让空特征码进扫描器）
    EXPECT_TRUE(PatternString(L"AB", 3).empty());
    EXPECT_TRUE(PatternString(L"AB", -1).empty());
    EXPECT_TRUE(PatternString(L"", 0).empty());
    EXPECT_TRUE(PatternString(L"", 1).empty());
}

// ===================== 二、搜索层：命中地址与反向断言 =====================

TEST(MemoryTypoTest, FindIntHitsExactPlantedAddressWithinOwnBuffer) {
    OwnPage page;
    ASSERT_NE(page.data(), nullptr);
    const uintptr_t planted = page.at(0x100);
    const int32_t value = 0x12345678;
    page.put(0x100, value);

    CApiHandle api;
    const std::wstring hits = OpFindInt(api.handle, 0, page.range().c_str(), 0, value, 1, 0);
    // ① 命中地址必须精确等于种入地址
    expect_hits(hits, {planted});
    // ② 所有命中都必须落在自建缓冲内（不许"返回非空就算过"）
    expect_all_within(hits, page.begin(), page.begin() + kPageBytes - 1);

    // ③ 反向断言：把特征值改掉，同一范围内必须搜不到
    page.put(0x100, static_cast<int32_t>(value + 1));
    EXPECT_EQ(std::wstring(OpFindInt(api.handle, 0, page.range().c_str(), 0, value, 1, 0)), std::wstring())
        << "特征值已改变，仍命中原地址 = 搜索没按特征码判定";
}

TEST(MemoryTypoTest, FindIntRespectsStepAndCount) {
    OwnPage page;
    ASSERT_NE(page.data(), nullptr);
    // 三处相同值：0x200 / 0x300 / 0x400
    for (size_t off : {size_t(0x200), size_t(0x300), size_t(0x400)})
        page.put(off, static_cast<int64_t>(-7));
    CApiHandle api;

    // 全命中（i64 口径）
    const std::wstring all = OpFindInt(api.handle, 0, page.range().c_str(), 3, -7, 1, 0);
    expect_hits(all, {page.at(0x200), page.at(0x300), page.at(0x400)});
    expect_all_within(all, page.begin(), page.begin() + kPageBytes - 1);

    // count=1：只允许 1 个命中（上限必须真的生效）
    std::vector<uintptr_t> hits;
    ASSERT_TRUE(split_hits(OpFindInt(api.handle, 0, page.range().c_str(), 3, -7, 1, 1), hits));
    EXPECT_EQ(hits.size(), 1u);

    // step=4：按 4 字节步进扫描 —— 0x201/0x301/0x401 这些非 4 对齐偏移不再被检查，
    // 但 0x200/0x300/0x400 本身就是 4 对齐，所以仍然全命中（这是 step 的正确语义）。
    const std::wstring stepped = OpFindInt(api.handle, 0, page.range().c_str(), 3, -7, 4, 0);
    expect_hits(stepped, {page.at(0x200), page.at(0x300), page.at(0x400)});

    // ⚠ 上面这段**单独存在时是空断言**（2026-12-13 实测）：三处种入全在 4 对齐偏移，
    // 把 step 整个忽略掉（强制 1）也照样全中，用例仍 PASS。step 的真正判据是
    // "非网格偏移必须被跳过"，所以在 0x2A1（奇偏移）再种一个同值：
    //   step=1 必须看到它；step=2/4/8 必须跳过它。
    // 这条断言第一次写出来时直接抓到实现缺陷：scan_chunk 里 memchr 会把候选位置
    // 直接跳到锚点字节，绕过了 step 网格，导致 step=8 仍返回奇偏移命中。
    page.put(0x2A1, static_cast<int64_t>(-7));
    expect_hits(OpFindInt(api.handle, 0, page.range().c_str(), 3, -7, 1, 0),
                {page.at(0x200), page.at(0x2A1), page.at(0x300), page.at(0x400)});
    for (long step : {2L, 4L, 8L}) {
        SCOPED_TRACE(testing::Message() << "step=" << step << " 仍命中了奇偏移 0x2A1：step 网格未被遵守");
        expect_hits(OpFindInt(api.handle, 0, page.range().c_str(), 3, -7, step, 0),
                    {page.at(0x200), page.at(0x300), page.at(0x400)});
    }
}

TEST(MemoryTypoTest, FindFloatAndDoubleHitOwnSlots) {
    OwnPage page;
    ASSERT_NE(page.data(), nullptr);
    page.put(0x180, 3.5f);
    page.put(0x880, -0.25);

    CApiHandle api;
    expect_hits(OpFindFloat(api.handle, 0, page.range().c_str(), 3.5, 1, 0), {page.at(0x180)});
    expect_hits(OpFindDouble(api.handle, 0, page.range().c_str(), -0.25, 1, 0), {page.at(0x880)});

    // 反向：换成相邻可表示的浮点数必须搜不到
    EXPECT_EQ(std::wstring(OpFindFloat(api.handle, 0, page.range().c_str(), 3.5000005, 1, 0)), std::wstring());
    EXPECT_EQ(std::wstring(OpFindDouble(api.handle, 0, page.range().c_str(), -0.250000001, 1, 0)), std::wstring());
}

TEST(MemoryTypoTest, FindStringUtf16RequiresTerminator) {
    OwnPage page;
    ASSERT_NE(page.data(), nullptr);
    // 三处"同前缀、不同长度"的 UTF-16 字符串并存：特征码带 2 字节结尾 0，
    // 因此每个搜索只能命中长度恰好一致的那一处（命不中更长的那处 = 结尾 0 真的参与了比较）。
    const wchar_t two[] = L"AB";
    const wchar_t three[] = L"ABC";
    const wchar_t four[] = L"ABCD";
    page.put_bytes(0x100, two, sizeof(two));     // 41 00 42 00 00 00
    page.put_bytes(0x200, three, sizeof(three)); // 41 00 42 00 43 00 00 00
    page.put_bytes(0x300, four, sizeof(four));   // 41 00 42 00 43 00 44 00 00 00

    CApiHandle api;
    // 若序列化漏掉结尾 0，下面的 "AB" 会同时命中 0x200 / 0x300 处的前 4 字节
    expect_hits(OpFindString(api.handle, 0, page.range().c_str(), L"AB", 1, 1, 0), {page.at(0x100)});
    expect_hits(OpFindString(api.handle, 0, page.range().c_str(), L"ABC", 1, 1, 0), {page.at(0x200)});
    expect_hits(OpFindString(api.handle, 0, page.range().c_str(), L"ABCD", 1, 1, 0), {page.at(0x300)});

    // 非 ASCII：中 = U+4E2D -> 2D 4E，文 = U+6587 -> 87 65，尾随 00 00
    const wchar_t cjk[] = L"中文";
    page.put_bytes(0x400, cjk, sizeof(cjk));
    expect_hits(OpFindString(api.handle, 0, page.range().c_str(), L"中文", 1, 1, 0), {page.at(0x400)});
    // 反向：把特征值改一个字（"中X"）必须搜不到
    EXPECT_EQ(std::wstring(OpFindString(api.handle, 0, page.range().c_str(), L"中X", 1, 1, 0)), std::wstring())
        << "改字后仍命中 —— 命中判定没看内容";
}

TEST(MemoryTypoTest, FindStringAnsiHitsOwnBuffer) {
    OwnPage page;
    ASSERT_NE(page.data(), nullptr);
    const char ansi[] = "HelloWorld";
    page.put_bytes(0x500, ansi, sizeof(ansi));

    CApiHandle api;
    expect_hits(OpFindString(api.handle, 0, page.range().c_str(), L"HelloWorld", 0, 1, 0), {page.at(0x500)});
    // 反向：大小写/字符不同必须搜不到
    EXPECT_EQ(std::wstring(OpFindString(api.handle, 0, page.range().c_str(), L"helloworld", 0, 1, 0)),
              std::wstring());
}

TEST(MemoryTypoTest, TypedFindRejectsIllegalArguments) {
    OwnPage page;
    ASSERT_NE(page.data(), nullptr);
    CApiHandle api;
    // 非法整数类型：空串（而不是把 0 字节特征码丢进扫描器）
    EXPECT_EQ(std::wstring(OpFindInt(api.handle, 0, page.range().c_str(), 9, 1, 1, 0)), std::wstring());
    // 空串搜索：空串
    EXPECT_EQ(std::wstring(OpFindString(api.handle, 0, page.range().c_str(), L"", 1, 1, 0)), std::wstring());
    // 非法字符串编码类型：空串
    EXPECT_EQ(std::wstring(OpFindString(api.handle, 0, page.range().c_str(), L"AB", 7, 1, 0)), std::wstring());
    // 非法范围表达式（没有 '-' 分隔符）：空串
    EXPECT_EQ(std::wstring(OpFindInt(api.handle, 0, L"zzzznothex", 0, 1, 1, 0)), std::wstring());
    // 空句柄：空串（不崩）
    EXPECT_EQ(std::wstring(OpFindInt(nullptr, 0, page.range().c_str(), 0, 1, 1, 0)), std::wstring());
}

// ===================== 三、进程管理侧 5 接口 =====================

TEST(MemoryTypoTest, VirtualQueryExReportsOwnAllocatedRegion) {
    OwnPage page;
    ASSERT_NE(page.data(), nullptr);
    // 查询页中间地址（不是页首）：返回的 base 应该是页首，且 addr ∈ [base, base+size)
    const uintptr_t probe = page.at(0x1234);
    const std::wstring addr_text = OwnPage::to_hex(probe);

    CApiHandle api;
    const std::wstring json = OpVirtualQueryEx(api.handle, 0, addr_text.c_str());
    EXPECT_NE(json.find(L"\"ok\":1"), std::wstring::npos) << "json: " << json.c_str();

    uintptr_t base = 0;
    unsigned long long size = 0, state = 0, protect = 0;
    ASSERT_TRUE(json_hex(json, L"base", &base)) << json.c_str();
    ASSERT_TRUE(json_uint(json, L"size", &size)) << json.c_str();
    ASSERT_TRUE(json_uint(json, L"state", &state)) << json.c_str();
    ASSERT_TRUE(json_uint(json, L"protect", &protect)) << json.c_str();
    EXPECT_EQ(base % 4096, 0u) << "区域基址应按页对齐";
    EXPECT_GE(probe, base);
    EXPECT_LT(probe, base + size) << "探测地址必须落在返回的区域里";
    EXPECT_EQ(state, static_cast<unsigned long long>(MEM_COMMIT));
    EXPECT_EQ(protect, static_cast<unsigned long long>(PAGE_READWRITE));

    // 反向：非法地址表达式 -> {"ok":0}，不能给出一份"碰巧合法"的区域
    const std::wstring bad = OpVirtualQueryEx(api.handle, 0, L"zzz-not-hex");
    EXPECT_NE(bad.find(L"\"ok\":0"), std::wstring::npos) << bad.c_str();
}

TEST(MemoryTypoTest, FreeProcessMemoryReleasesOwnPage) {
    // 分配 -> 释放 -> 再释放（必须失败）-> 区域内状态变 MEM_FREE
    void *raw = ::VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    ASSERT_NE(raw, nullptr);
    const std::wstring addr = OwnPage::to_hex(reinterpret_cast<uintptr_t>(raw));

    CApiHandle api;
    EXPECT_EQ(OpFreeProcessMemory(api.handle, 0, addr.c_str(), 0, 0), 1) << "MEM_RELEASE 口径释放应成功";
    // 反向下界：同一地址再释放一次必然失败（页已经不在了）
    EXPECT_EQ(OpFreeProcessMemory(api.handle, 0, addr.c_str(), 0, 0), 0) << "重复释放竟然成功 = 未真正校验结果";

    const std::wstring json = OpVirtualQueryEx(api.handle, 0, addr.c_str());
    unsigned long long state = 1;
    ASSERT_TRUE(json_uint(json, L"state", &state)) << json.c_str();
    EXPECT_EQ(state, static_cast<unsigned long long>(MEM_FREE)) << json.c_str();

    // 非法地址 / 空句柄：0
    EXPECT_EQ(OpFreeProcessMemory(api.handle, 0, L"zzz-not-hex", 0, 0), 0);
    EXPECT_EQ(OpFreeProcessMemory(nullptr, 0, addr.c_str(), 0, 0), 0);
}

TEST(MemoryTypoTest, RemoteApiAddressMatchesLocalGetProcAddress) {
    CApiHandle api;
    // hwnd=0 = 本进程：拿到的地址必须与本地取到的完全一致（精确相等，不是"非空"）
    const std::wstring api_hex =
        OpGetRemoteApiAddress(api.handle, 0, L"kernel32.dll", L"GetProcAddress");
    ASSERT_FALSE(api_hex.empty());
    FARPROC local = ::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"), "GetProcAddress");
    ASSERT_NE(local, nullptr);
    EXPECT_EQ(api_hex, OwnPage::to_hex(reinterpret_cast<uintptr_t>(local)));

    // 模块名不带扩展名的写法也应命中同一地址
    EXPECT_EQ(std::wstring(OpGetRemoteApiAddress(api.handle, 0, L"kernel32", L"GetProcAddress")), api_hex);

    // 反向：不存在的导出 / 不存在的模块 / 空参数 -> 空串
    EXPECT_EQ(std::wstring(OpGetRemoteApiAddress(api.handle, 0, L"kernel32.dll", L"NoSuchExport_xyz")),
              std::wstring());
    EXPECT_EQ(std::wstring(OpGetRemoteApiAddress(api.handle, 0, L"no_such_module_xyz.dll", L"GetProcAddress")),
              std::wstring());
    EXPECT_EQ(std::wstring(OpGetRemoteApiAddress(api.handle, 0, L"", L"GetProcAddress")), std::wstring());
    EXPECT_EQ(std::wstring(OpGetRemoteApiAddress(api.handle, 0, L"kernel32.dll", L"")), std::wstring());
}

TEST(MemoryTypoTest, CommandLineReturnsSelfCommandLine) {
    CApiHandle api;
    const std::wstring got = OpGetCommandLine(api.handle, 0);
    const std::wstring expect = ::GetCommandLineW();
    ASSERT_FALSE(expect.empty());
    EXPECT_EQ(got, expect) << "本进程命令行应与 GetCommandLineW 完全一致";
    // 强判据：可执行文件名必须出现在命令行里（防止"返回了别的进程/空壳字符串"）
    EXPECT_NE(got.find(L"op_test"), std::wstring::npos) << got.c_str();
}

TEST(MemoryTypoTest, OpenProcessSelfReportsPid) {
    CApiHandle api;
    int pid = -1;
    EXPECT_EQ(OpOpenProcess(api.handle, 0, &pid), 1) << "本进程必然可以以读写权限打开";
    EXPECT_EQ(pid, static_cast<int>(::GetCurrentProcessId()));

    // 反向：非法窗口句柄 -> 0，且 pid 被置 0（不能残留上一次的值）
    int bad_pid = 12345;
    EXPECT_EQ(OpOpenProcess(api.handle, static_cast<intptr_t>(0x7FFFFFFE), &bad_pid), 0);
    EXPECT_EQ(bad_pid, 0);
    // 空句柄 -> 0
    EXPECT_EQ(OpOpenProcess(nullptr, 0, nullptr), 0);
}

// C API 契约：handle=nullptr 时 9 个批次 E 导出必须返回失败值且**不碰任何内存**。
// 为什么单写一条：tests/c_api_null_handle_test.cpp 是脚本从 op_c_api.h 生成的，但那份
// 生成件当前停在 2026-12-10 之前（还缺若干批次的 API），批次 E 的 9 个导出没被覆盖；
// 重跑生成器会连带改动其它批次的覆盖范围（批外），所以在本批自己的用例里补齐。
TEST(MemoryTypoTest, BatchENullHandleContractFailsClosed) {
    OwnPage page;
    ASSERT_NE(page.data(), nullptr);
    const int64_t planted = -7;
    page.put(0x40, planted);
    const std::wstring addr = OwnPage::to_hex(page.at(0x40));

    // 4 个类型化搜索：空句柄 -> 空串（而不是崩溃或读到垃圾）
    EXPECT_STREQ(OpFindInt(nullptr, 0, addr.c_str(), 3, planted, 1, 0), L"");
    EXPECT_STREQ(OpFindFloat(nullptr, 0, addr.c_str(), 1.5, 1, 0), L"");
    EXPECT_STREQ(OpFindDouble(nullptr, 0, addr.c_str(), 3.5, 1, 0), L"");
    EXPECT_STREQ(OpFindString(nullptr, 0, addr.c_str(), L"AB", 1, 1, 0), L"");
    // 进程管理侧 5 个
    EXPECT_STREQ(OpVirtualQueryEx(nullptr, 0, addr.c_str()), L"");
    EXPECT_EQ(OpFreeProcessMemory(nullptr, 0, addr.c_str(), 0, 0), 0) << "空句柄绝不能真的解映射内存";
    EXPECT_STREQ(OpGetRemoteApiAddress(nullptr, 0, L"kernel32.dll", L"GetProcAddress"), L"");
    EXPECT_STREQ(OpGetCommandLine(nullptr, 0), L"");
    int pid = -1;
    EXPECT_EQ(OpOpenProcess(nullptr, 0, &pid), 0);
    EXPECT_EQ(pid, 0) << "失败时出参必须归零，不能把调用方的脏值留着";

    // 反向证据：上面那次 OpFreeProcessMemory(空句柄, 自建页地址) 若是漏了 null 检查，
    // 页面会被真解映射 —— 这里立刻能发现（读回首字节 + 复读种入值）。
    int64_t readback = 0;
    std::memcpy(&readback, page.data() + 0x40, sizeof(readback));
    EXPECT_EQ(readback, planted) << "空句柄调用改动了自建页：null 检查被绕过";
    EXPECT_EQ(page.data()[0], 0xCC) << "自建页被释放/改写（0xCC 填充应保持不变）";
}
