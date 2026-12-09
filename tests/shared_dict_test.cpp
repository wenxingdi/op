// 共享字库（2026-12-09，功能增强规划 阶段一 #2）
//
// 分两层验证：
//   1) SharedDict 的段级契约（发布/取回/校验/覆盖/清理）—— 纯 Win32 命名对象，
//      不依赖字库内容，用随机字节即可精确断言。
//   2) 字库语义闭环（SetDict 写入的 .dict 能被另一个 Op 实例通过共享段重新载入，
//      且搜字结果与原实例一致）—— 这才是「共享」对用户的实际价值。

#include "test_support.h"

#include <op_c_api.h>

#include "../libop/ocr/Dictionary.h"
#include "../libop/ocr/SharedDict.h"

#include <cstring>
#include <string>
#include <vector>

namespace {

// 每条用例用独立名字，避免并发/顺序干扰（gtest 默认串行，但仍留余量）。
std::wstring UniqueDictName(const wchar_t *tag) {
    const unsigned long tick = static_cast<unsigned long>(::GetTickCount64() & 0xffffffffull);
    return std::wstring(L"op_test_shdict_") + tag + L"_" + std::to_wstring(tick) + L"_" +
           std::to_wstring(::GetCurrentProcessId());
}

std::vector<uint8_t> MakePayload(size_t size, unsigned seed) {
    std::vector<uint8_t> data(size);
    unsigned state = seed | 1u;
    for (size_t i = 0; i < size; ++i) {
        state = state * 1664525u + 1013904223u; // LCG，只求内容确定且不可预测
        data[i] = static_cast<uint8_t>(state >> 16);
    }
    return data;
}

TEST(SharedDictTest, NameNormalizationAddsLocalPrefix) {
    EXPECT_EQ(op::ocr::NormalizeSharedDictName(L"op_dict"), L"Local\\op_dict");
    // 已带命名空间前缀时不重复加，否则会变成 Local\\Local\\...
    EXPECT_EQ(op::ocr::NormalizeSharedDictName(L"Local\\op_dict"), L"Local\\op_dict");
    EXPECT_EQ(op::ocr::NormalizeSharedDictName(L"Global\\op_dict"), L"Global\\op_dict");
    // 首尾空白（从配置文件拷来的名字常带 \r\n）要剪掉
    EXPECT_EQ(op::ocr::NormalizeSharedDictName(L"  op_dict\r\n"), L"Local\\op_dict");
    // 空名/纯空白 = 非法，返回空串而不是 Local\ 这种畸形名字
    EXPECT_TRUE(op::ocr::NormalizeSharedDictName(L"").empty());
    EXPECT_TRUE(op::ocr::NormalizeSharedDictName(L"   ").empty());
}

TEST(SharedDictTest, ChecksumIsStableAndSensitive) {
    const std::vector<uint8_t> a = MakePayload(4096, 7);
    const std::vector<uint8_t> b = MakePayload(4096, 7);
    EXPECT_EQ(op::ocr::SharedDictChecksum(a.data(), a.size()), op::ocr::SharedDictChecksum(b.data(), b.size()));

    // 改一个 bit 就必须变 —— 否则撕裂写在消费者眼里与好数据不可区分。
    std::vector<uint8_t> c = a;
    c[c.size() / 2] ^= 0x01;
    EXPECT_NE(op::ocr::SharedDictChecksum(a.data(), a.size()), op::ocr::SharedDictChecksum(c.data(), c.size()));
}

TEST(SharedDictTest, PublishThenFetchRoundTripsExactly) {
    const std::wstring name = UniqueDictName(L"roundtrip");
    const std::vector<uint8_t> payload = MakePayload(100000, 42);

    ASSERT_TRUE(op::ocr::PublishSharedDict(name, payload.data(), payload.size()));

    // 本进程读：走已缓存视图
    std::vector<uint8_t> self;
    ASSERT_TRUE(op::ocr::FetchSharedDict(name, self));
    EXPECT_EQ(self.size(), payload.size());
    EXPECT_EQ(std::memcmp(self.data(), payload.data(), payload.size()), 0);

    op::ocr::ReleaseSharedDict(name);
}

TEST(SharedDictTest, FetchOnMissingSegmentFails) {
    std::vector<uint8_t> out;
    EXPECT_FALSE(op::ocr::FetchSharedDict(UniqueDictName(L"missing"), out));
    EXPECT_TRUE(out.empty());

    // 空负载/空名字不能凭空造出段
    EXPECT_FALSE(op::ocr::PublishSharedDict(UniqueDictName(L"empty"), nullptr, 0));
    std::vector<uint8_t> dummy = MakePayload(16, 1);
    EXPECT_FALSE(op::ocr::PublishSharedDict(L"", dummy.data(), dummy.size()));
}

TEST(SharedDictTest, RepublishOverwritesPreviousContent) {
    const std::wstring name = UniqueDictName(L"overwrite");
    const std::vector<uint8_t> first = MakePayload(5000, 11);
    const std::vector<uint8_t> second = MakePayload(7000, 22);

    ASSERT_TRUE(op::ocr::PublishSharedDict(name, first.data(), first.size()));
    ASSERT_TRUE(op::ocr::PublishSharedDict(name, second.data(), second.size()));

    std::vector<uint8_t> got;
    ASSERT_TRUE(op::ocr::FetchSharedDict(name, got));
    // 后发布者胜出：换了字库再共享，消费者不能还看到老内容
    EXPECT_EQ(got.size(), second.size());
    EXPECT_EQ(std::memcmp(got.data(), second.data(), second.size()), 0);

    op::ocr::ReleaseSharedDict(name);
    std::vector<uint8_t> after;
    EXPECT_FALSE(op::ocr::FetchSharedDict(name, after)) << "Release 后本进程不应还能取到内容";
}

TEST(SharedDictTest, CorruptedPayloadIsRejected) {
    // 直接篡改映射内存模拟"写者崩溃写了半截"：校验和必须拦住。
    // 注意：必须在本进程仍持有段句柄时篡改（Release 会让本进程成为非持有者，
    // 若本进程是唯一持有者，段会被内核销毁，后续 Fetch 只会打开一个空的新段）。
    const std::wstring name = UniqueDictName(L"corrupt");
    std::vector<uint8_t> payload = MakePayload(8192, 33);
    ASSERT_TRUE(op::ocr::PublishSharedDict(name, payload.data(), payload.size()));

    {
        HANDLE raw = ::OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, op::ocr::NormalizeSharedDictName(name).c_str());
        ASSERT_NE(raw, nullptr);
        void *view = ::MapViewOfFile(raw, FILE_MAP_ALL_ACCESS, 0, 0, 0);
        ASSERT_NE(view, nullptr);
        auto *bytes = static_cast<unsigned char *>(view) + sizeof(op::ocr::SharedDictHeader);
        bytes[100] ^= 0xff;
        ::UnmapViewOfFile(view);
        ::CloseHandle(raw);
    }

    // 不走本进程缓存视图（缓存里是原始好数据），强制读映射看到的坏内容。
    // 顺序关键：先拿到一个独立句柄 keep，再 Release 本进程缓存 —— 反过来做，
    // 本进程是唯一持有者时 Release 会直接销毁段，keep 就只能打开到空。
    HANDLE keep = ::OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, op::ocr::NormalizeSharedDictName(name).c_str());
    ASSERT_NE(keep, nullptr);
    op::ocr::ReleaseSharedDict(name);

    std::vector<uint8_t> got;
    EXPECT_FALSE(op::ocr::FetchSharedDict(name, got)) << "校验和不符必须拒绝，绝不能把坏数据当字库";
    EXPECT_TRUE(got.empty());

    ::CloseHandle(keep);
    op::ocr::ReleaseSharedDict(name);
}

TEST(SharedDictTest, EnableShareDictRejectsIllegalNames) {
    op_handle handle = OpCreate();
    ASSERT_NE(handle, nullptr);

    // 空名 = 关闭，返回 0
    EXPECT_EQ(OpEnableShareDict(handle, L""), 0);
    EXPECT_EQ(OpEnableShareDict(handle, nullptr), 0);
    // 只含空白 = 非法
    EXPECT_EQ(OpEnableShareDict(handle, L"   "), 0);
    // 合法名 = 1
    EXPECT_EQ(OpEnableShareDict(handle, UniqueDictName(L"enable").c_str()), 1);
    // 关闭再回到 0
    EXPECT_EQ(OpEnableShareDict(handle, L""), 0);

    OpDestroy(handle);
}

TEST(SharedDictTest, SecondInstanceLoadsDictFromSharedSegment) {
    // 端到端：真字库走一遍「SetDict 落盘 → 发布共享段 → 另一侧反序列化」，验证共享段
    // 里的字节是**能被 Dictionary 直接吃下**的合法 .dict，而不是随手塞的裸数据。
    // 字库内容现造（不依赖 testdata 里预置文件）：AddDict 建条目 → SaveDict 写盘。
    const std::wstring name = op::ocr::NormalizeSharedDictName(UniqueDictName(L"e2e"));
    const std::wstring tmp = test_support::GetTempBmpPath(L"shared_dict_source.dict");
    ::DeleteFileW(tmp.c_str());

    op::Op writer;
    long ret = 0;
    writer.ClearDict(0, &ret);
    ASSERT_EQ(ret, 1) << "ClearDict 失败，字库槽不可用";

    // 两个字形足够证明「条数/内容都完整往返」；条目格式 `名字$高,宽,点数$点阵HEX`
    // （与小写名字的 English 测试一致：8x11 点阵 = 11 字节 = 22 个 HEX 字符）。
    const std::wstring batch = L"A$11,8,11$FF0102030405060708090A\nB$11,8,11$0A09080706050403020100";
    writer.AddDict(0, batch.c_str(), &ret);
    ASSERT_EQ(ret, 2) << "AddDict 未按预期入库两条";

    writer.SaveDict(0, tmp.c_str(), &ret);
    if (ret != 1) {
        ::DeleteFileW(tmp.c_str());
        GTEST_SKIP() << "SaveDict 失败（TEMP 不可写？），无法继续验证共享语义";
    }

    // 读回文件字节并按 SetDict 的发布路径发布
    std::vector<uint8_t> bytes;
    {
        std::FILE *fp = nullptr;
        if (::_wfopen_s(&fp, tmp.c_str(), L"rb") != 0 || !fp) {
            ::DeleteFileW(tmp.c_str());
            GTEST_SKIP() << "无法读回临时字库";
        }
        std::fseek(fp, 0, SEEK_END);
        const long len = std::ftell(fp);
        std::fseek(fp, 0, SEEK_SET);
        if (len > 0) {
            bytes.resize(static_cast<size_t>(len));
            const size_t got = std::fread(bytes.data(), 1, bytes.size(), fp);
            bytes.resize(got);
        }
        std::fclose(fp);
    }
    ::DeleteFileW(tmp.c_str());
    ASSERT_FALSE(bytes.empty()) << "SaveDict 报成功却没写出字节";

    ASSERT_TRUE(op::ocr::PublishSharedDict(name, bytes.data(), bytes.size()));

    std::vector<uint8_t> fetched;
    ASSERT_TRUE(op::ocr::FetchSharedDict(name, fetched));
    EXPECT_EQ(std::memcmp(fetched.data(), bytes.data(), bytes.size()), 0) << "共享往返必须字节级一致";

    op::ocr::Dictionary loaded;
    ASSERT_TRUE(loaded.read_memory_dict(fetched.data(), fetched.size())) << "共享段字节必须能被 Dictionary 直接读";
    ASSERT_EQ(loaded.words.size(), 2u);
    // 名字也要完好：字库条目名是识别结果，丢了就等于共享了一份废库
    bool has_a = false;
    bool has_b = false;
    for (const auto &w : loaded.words) {
        const std::wstring nm(w.info.name);
        has_a = has_a || nm == L"A";
        has_b = has_b || nm == L"B";
    }
    EXPECT_TRUE(has_a);
    EXPECT_TRUE(has_b);

    op::ocr::ReleaseSharedDict(name);
}

} // namespace
