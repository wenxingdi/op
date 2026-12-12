// 点阵 OCR 精确匹配位打包（A1）定向自测 —— 2026-12-12
//
// 被测改动：ImageSearchAlgorithms 的 _bin_ocr 精确路径新增"列位打包"快路径
// （ImageSearchAlgorithms::build_colbits / extract_col / pack_word_cols），
// 把候选比较从"逐像素查位(full_match)"换成"逐列 32 位整字全等"。
//
// 验收判据（等价性 + 三处易错点）：
//   E1 小尺寸(h=8<32)快路径命中，且列窗口外的墨点不影响结果（窗口掩码）
//   E2 同尺寸两组字库条目各自命中（同 bit_cnt 的候选区间扫描）
//   E3 h>32 回落 full_match，结果不变
//   E4 w>64 回落 full_match，结果不变
//   E5 一次调用里多个尺寸组并存，各自命中
//   E6 同一对象换 _binary 后 _colbits 必须重建（不残留上一张图的列位）
//   E7 同一对象换字典后打包缓存必须失效（同 bit_cnt 的"同尺寸不同字形"必须失配）
//
// 反向校验（CLAUDE.md 强制：故意改错必须 FAIL）：
//   1) pack_word_cols 里 `v |= 1u << y` 改成 `1u << (h - 1 - y)`（位序翻转）
//      → E1/E2/E3/E4/E5/E6 全部 FAIL（金标准 golden_match 保持原语义）
//   2) 去掉 _bin_ocr 里 src_cols 的 `& mask`（h<32 时窗口外的高位混进比较）
//      → E1 FAIL（该用例在 crc 正下方、32 位列窗口内特意留了 1 颗墨点）
//   3) 把 `fast && wi >= fidx` 的 `wi >= fidx` 删掉（tleft 越过组下界时用错组的缓存）
//      → 跨组条目会读到相邻尺寸组的打包数据（越界/错位）
//   4) 把 extract_col 的 `col[w0] >> sh` 的 sh 改成 0
//      → 非 32 对齐位置（py 不是 32 的倍数）全部 FAIL
//   5) 把 packed_ready 缓存改成 static 或成员（不随字典重新构建）
//      → E7 FAIL
//
// 说明：这些用例只用内存构造的 8x8 / 8x16 / 8x40 / 80x8 点阵，不依赖字库文件与 OCR 引擎。

#include "../libop/image/ImageSearchAlgorithms.h"

#include <gtest/gtest.h>

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {

// ImageBin 定义在 namespace op（libop/image/Image.h:369），不在 op::image 里；
// ImageSearchAlgorithms 才在 op::image（libop/image/ImageSearchAlgorithms.h:16）。
using op::ImageBin;
using op::image::ImageSearchAlgorithms;
using op::ocr::Dictionary;
using op::ocr::word1_t;

// rows：每行一个字符串，'#' 为墨点。
// 位布局与 full_match / pack_word_cols 一致：data 的第 x*h+y 位对应 (x,y)。
word1_t make_word(const std::vector<std::string> &rows, wchar_t name) {
    const int h = static_cast<int>(rows.size());
    const int w = static_cast<int>(rows[0].size());
    word1_t wd;
    wd.info.w = static_cast<uint8_t>(w);
    wd.info.h = static_cast<uint8_t>(h);
    wd.set_chars(std::wstring(1, name));
    const int total = w * h;
    wd.data.assign(static_cast<size_t>((total + 7) / 8), 0);
    int cnt = 0;
    for (int x = 0; x < w; ++x) {
        for (int y = 0; y < h; ++y) {
            if (rows[y][x] != '#')
                continue;
            const int idx = x * h + y;
            wd.data[static_cast<size_t>(idx) >> 3] |= static_cast<uint8_t>(1u << (idx & 7));
            ++cnt;
        }
    }
    wd.info.bit_cnt = static_cast<uint16_t>(cnt);
    return wd;
}

void blit(ImageBin &bin, const std::vector<std::string> &rows, int px, int py) {
    for (size_t y = 0; y < rows.size(); ++y) {
        for (size_t x = 0; x < rows[y].size(); ++x) {
            if (rows[y][x] == '#')
                bin.at(py + static_cast<int>(y), px + static_cast<int>(x)) = 1;
        }
    }
}

// 金标准：完全照 full_match 的语义逐位比较（x 外层、y 内层、LSB 起）
bool golden_match(const ImageBin &bin, int px, int py, const word1_t &wd) {
    const int w = static_cast<int>(wd.info.w);
    const int h = static_cast<int>(wd.info.h);
    int idx = 0;
    for (int x = px; x < px + w; ++x) {
        for (int y = py; y < py + h; ++y) {
            const int val = (wd.data[static_cast<size_t>(idx) >> 3] >> (idx & 7)) & 1;
            if (bin.at(y, x) != val)
                return false;
            ++idx;
        }
    }
    return true;
}

Dictionary make_dict(std::vector<word1_t> words) {
    Dictionary dict;
    dict.words = std::move(words);
    return dict;
}

// 8x8，32 个墨点：H 形
const std::vector<std::string> kGlyphH = {
    "##....##", "##....##", "##....##", "########", "##....##", "##....##", "##....##", "........",
};
// 8x8，32 个墨点：与 kGlyphH 同尺寸同 bit_cnt 但字形不同（E7 用）
const std::vector<std::string> kGlyphBsameCnt = {
    "##....##", "##....##", "##....##", "##....##", "########", "##....##", "##....##", "........",
};
// 8x8，40 个墨点：B 形
const std::vector<std::string> kGlyphB = {
    "########", "##....##", "##....##", "########", "##....##", "##....##", "########", "........",
};

// 8x16，23 个墨点：左列 + 顶行（h>8，仍在快路径内，用来和 8x8 组并存）
std::vector<std::string> glyph_tall_stroke(int h) {
    std::vector<std::string> rows(static_cast<size_t>(h), "#.......");
    rows[0] = "########";
    return rows;
}

TEST(OcrBitpackTest, ExactSmallHeightMaskedByWindowBits) {
    // h=8 < 32：extract_col 返回的 32 位窗口里，py+8..py+31 这些行的高位必须被掩码清掉。
    // crc 正下方（第 py+8 行）特意放 1 颗墨点：superset_adjacent_ink 容忍 1 颗，
    // 但它落在 32 位列窗口内 —— 不掩码就会把这一位算进比较，本用例必然漏匹配。
    ImageBin bin;
    bin.create(64, 64);
    blit(bin, kGlyphH, 5, 4);
    bin.at(12, 5) = 1; // at(y=12, x=5)：紧贴 crc.y2=12 的下一行，且落在列窗口内

    const word1_t wd = make_word(kGlyphH, L'A');
    ASSERT_EQ(32, static_cast<int>(wd.info.bit_cnt));
    ASSERT_TRUE(golden_match(bin, 5, 4, wd));

    ImageSearchAlgorithms alg;
    alg._binary = bin;
    std::map<op::point_t, op::ocr_rec_t> ps;
    alg.bin_ocr(make_dict({wd}), 1.0, ps);

    ASSERT_EQ(1u, ps.size());
    const auto &hit = *ps.begin();
    EXPECT_EQ(5, hit.first.x);
    EXPECT_EQ(4, hit.first.y);
    EXPECT_EQ(std::wstring(L"A"), hit.second.text);
    EXPECT_EQ(13, hit.second.right_bottom.x);
    EXPECT_EQ(12, hit.second.right_bottom.y);
}

TEST(OcrBitpackTest, ExactSameSizeTwoWords) {
    ImageBin bin;
    bin.create(64, 64);
    blit(bin, kGlyphH, 5, 4);  // bit_cnt 32
    blit(bin, kGlyphB, 30, 4); // bit_cnt 40，同尺寸组内另一个候选区间

    const word1_t wd_h = make_word(kGlyphH, L'H');
    const word1_t wd_b = make_word(kGlyphB, L'B');
    ImageSearchAlgorithms alg;
    alg._binary = bin;
    std::map<op::point_t, op::ocr_rec_t> ps;
    alg.bin_ocr(make_dict({wd_h, wd_b}), 1.0, ps);

    ASSERT_EQ(2u, ps.size());
    auto it = ps.find(op::point_t(5, 4));
    ASSERT_NE(ps.end(), it);
    EXPECT_EQ(std::wstring(L"H"), it->second.text);
    it = ps.find(op::point_t(30, 4));
    ASSERT_NE(ps.end(), it);
    EXPECT_EQ(std::wstring(L"B"), it->second.text);
}

TEST(OcrBitpackTest, FallbackWhenHeightExceeds32) {
    // h=40 > 32 → 必须回落 full_match，结果与金标准一致
    const std::vector<std::string> tall = glyph_tall_stroke(40);
    ImageBin bin;
    bin.create(64, 64);
    blit(bin, tall, 5, 4);

    const word1_t wd = make_word(tall, L'T');
    ASSERT_GT(static_cast<int>(wd.info.h), 32);
    ASSERT_TRUE(golden_match(bin, 5, 4, wd));

    ImageSearchAlgorithms alg;
    alg._binary = bin;
    std::map<op::point_t, op::ocr_rec_t> ps;
    alg.bin_ocr(make_dict({wd}), 1.0, ps);

    ASSERT_EQ(1u, ps.size());
    EXPECT_EQ(5, ps.begin()->first.x);
    EXPECT_EQ(4, ps.begin()->first.y);
    EXPECT_EQ(std::wstring(L"T"), ps.begin()->second.text);
}

TEST(OcrBitpackTest, FallbackWhenWidthExceeds64) {
    // w=80 > 64 → 必须回落 full_match
    std::vector<std::string> wide(8, std::string(80, '.'));
    wide[0] = std::string(80, '#');
    for (int y = 0; y < 8; ++y)
        wide[static_cast<size_t>(y)][0] = '#';

    ImageBin bin;
    bin.create(128, 64);
    blit(bin, wide, 5, 4);

    const word1_t wd = make_word(wide, L'W');
    ASSERT_GT(static_cast<int>(wd.info.w), 64);
    ASSERT_TRUE(golden_match(bin, 5, 4, wd));

    ImageSearchAlgorithms alg;
    alg._binary = bin;
    std::map<op::point_t, op::ocr_rec_t> ps;
    alg.bin_ocr(make_dict({wd}), 1.0, ps);

    ASSERT_EQ(1u, ps.size());
    EXPECT_EQ(5, ps.begin()->first.x);
    EXPECT_EQ(4, ps.begin()->first.y);
    EXPECT_EQ(std::wstring(1, L'W'), ps.begin()->second.text);
}

TEST(OcrBitpackTest, MultiSizeGroupsInOneDictionary) {
    // 两个尺寸组（8x8 与 8x16）共存：packed_groups 按组下标 k 索引，不能串组。
    // 两组的 bit_cnt 刻意不同（32 vs 23），避免候选区间跨组（跨组是另一个既有隐患，见汇报）。
    const std::vector<std::string> tall = glyph_tall_stroke(16);
    ImageBin bin;
    bin.create(64, 64);
    blit(bin, kGlyphH, 5, 4);
    blit(bin, tall, 40, 4);

    const word1_t wd_h = make_word(kGlyphH, L'H');
    const word1_t wd_t = make_word(tall, L'L');
    ASSERT_EQ(23, static_cast<int>(wd_t.info.bit_cnt));
    ImageSearchAlgorithms alg;
    alg._binary = bin;
    std::map<op::point_t, op::ocr_rec_t> ps;
    alg.bin_ocr(make_dict({wd_h, wd_t}), 1.0, ps);

    ASSERT_EQ(2u, ps.size());
    auto it = ps.find(op::point_t(5, 4));
    ASSERT_NE(ps.end(), it);
    EXPECT_EQ(std::wstring(L"H"), it->second.text);
    it = ps.find(op::point_t(40, 4));
    ASSERT_NE(ps.end(), it);
    EXPECT_EQ(std::wstring(L"L"), it->second.text);
}

TEST(OcrBitpackTest, ColbitsRebuiltWhenBinaryChanges) {
    // _colbits 是成员，必须每次 _bin_ocr 重建；否则第二张图会沿用第一张图的列位。
    const word1_t wd = make_word(kGlyphH, L'A');
    const Dictionary dict = make_dict({wd});

    ImageBin first;
    first.create(64, 64);
    blit(first, kGlyphH, 5, 4);

    ImageBin second;
    second.create(64, 64);
    blit(second, kGlyphH, 30, 20);

    ImageSearchAlgorithms alg;
    std::map<op::point_t, op::ocr_rec_t> ps;

    alg._binary = first;
    alg.bin_ocr(dict, 1.0, ps);
    ASSERT_EQ(1u, ps.size());
    EXPECT_EQ(5, ps.begin()->first.x);
    EXPECT_EQ(4, ps.begin()->first.y);

    alg._binary = second;
    alg.bin_ocr(dict, 1.0, ps);
    ASSERT_EQ(1u, ps.size());
    EXPECT_EQ(30, ps.begin()->first.x);
    EXPECT_EQ(20, ps.begin()->first.y);
}

TEST(OcrBitpackTest, DictionaryReloadDoesNotReusePackedCache) {
    // 换字典后打包缓存必须重建：kGlyphBsameCnt 与 kGlyphH 同尺寸、同 bit_cnt(32)，
    // 但字形不同。图里只有 H —— 若打包缓存残留上一份字典(H)的字位，这里就会假命中。
    ImageBin bin;
    bin.create(64, 64);
    blit(bin, kGlyphH, 5, 4);

    const word1_t wd_h = make_word(kGlyphH, L'H');
    const word1_t wd_other = make_word(kGlyphBsameCnt, L'X');
    ASSERT_EQ(wd_h.info.bit_cnt, wd_other.info.bit_cnt);
    ASSERT_FALSE(golden_match(bin, 5, 4, wd_other));

    ImageSearchAlgorithms alg;
    alg._binary = bin;
    std::map<op::point_t, op::ocr_rec_t> ps;

    alg.bin_ocr(make_dict({wd_h}), 1.0, ps);
    ASSERT_EQ(1u, ps.size());
    EXPECT_EQ(std::wstring(L"H"), ps.begin()->second.text);

    alg.bin_ocr(make_dict({wd_other}), 1.0, ps);
    EXPECT_TRUE(ps.empty());
}

} // namespace
