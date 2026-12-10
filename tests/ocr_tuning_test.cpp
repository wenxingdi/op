// 批 F（2026-12-11）：OCR 参数微调 8 项端到端用例。
//
// 被验的对象：OpSetMinRowGap / OpSetMinColGap / OpSetWordGap / OpSetWordLineHeight /
// OpSetExactOcr / OpSetRowGapNoDict / OpSetColGapNoDict / OpSetDictPwd。
//
// 每个参数都要走通完整闭环，任何一环断掉用例就必须变红：
//   1) 能写（返回 1）且非法值被拒绝、原值不被破坏；
//   2) 能读回（OpOcrLastProfile 的 "tuning" 对象里出现该字段）；
//   3) 真的作用到 OCR 行为上（分段矩形数量/位置、识别文本、字典能不能读出）；
//   4) 改回 -1 后结果复原（证明是参数在起作用，不是环境抖动）。
//
// 图都是自造的 1bpp 点阵（白底黑字），不依赖 testdata 素材。

#include "test_support.h"

#include "op_c_api.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

using namespace std;
using test_support::BuildBmp32TopDown;
using test_support::PtrToWString;

namespace {

// ---------------------------------------------------------------- 造图

// 白底像素缓冲（BGRA）。
vector<unsigned char> MakePixels(int width, int height, unsigned char b = 0xff, unsigned char g = 0xff,
                                 unsigned char r = 0xff) {
    vector<unsigned char> pixels(static_cast<size_t>(width) * static_cast<size_t>(height) * 4, 0);
    for (size_t i = 0; i + 3 < pixels.size(); i += 4) {
        pixels[i + 0] = b;
        pixels[i + 1] = g;
        pixels[i + 2] = r;
        pixels[i + 3] = 0xff;
    }
    return pixels;
}

// 单像素落笔。
void PaintPixel(vector<unsigned char> &pixels, int width, int x, int y, unsigned char b, unsigned char g,
                unsigned char r) {
    const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4;
    pixels[idx + 0] = b;
    pixels[idx + 1] = g;
    pixels[idx + 2] = r;
    pixels[idx + 3] = 0xff;
}

// 在 (offset_x, offset_y) 处画一枚放大 scale 倍的 "A" 字形（5x5 点阵，硬编码 8 个墨点）。
// scale=2 / offset(0,0) 时墨迹包围盒是 x[2,7] y[2,9]；offset(1,1) 时是 x[3,8] y[3,10]。
void PaintScaledGlyphA(vector<unsigned char> &pixels, int width, int offset_x, int offset_y, int scale,
                       unsigned char b, unsigned char g, unsigned char r) {
    static const pair<int, int> points[] = {{2, 1}, {1, 2}, {3, 2}, {1, 3}, {2, 3}, {3, 3}, {1, 4}, {3, 4}};
    for (const auto &pt : points) {
        for (int dy = 0; dy < scale; ++dy) {
            for (int dx = 0; dx < scale; ++dx) {
                PaintPixel(pixels, width, offset_x + pt.first * scale + dx, offset_y + pt.second * scale + dy, b,
                           g, r);
            }
        }
    }
}

// 通过 "mem:" 输入把像素灌给上下文；bmp 由调用方持有（指针必须一直有效）。
wstring UsePixels(op_handle handle, int width, int height, const vector<unsigned char> &pixels,
                  vector<unsigned char> &bmp_storage) {
    bmp_storage = BuildBmp32TopDown(width, height, pixels);
    const wstring mode = L"mem:" + PtrToWString(bmp_storage.data());
    EXPECT_EQ(1, OpSetDisplayInput(handle, mode.c_str())) << "OpSetDisplayInput(mem:) 失败";
    return mode;
}

// ---------------------------------------------------------------- 结果解析

// 数条目：结果串按 '|'（矩形）或 '/'（词）分隔，且**末尾也带分隔符**，
// 所以不能简单按分隔符个数 +1 数（会把 2 条数成 3 条）。
int CountSegments(const wstring &text) {
    int count = 0;
    wstring current;
    for (size_t i = 0; i <= text.size(); ++i) {
        const bool at_end = (i == text.size());
        const wchar_t ch = at_end ? L'|' : text[i];
        if (ch == L'|' || ch == L'/') {
            if (!current.empty()) {
                ++count;
                current.clear();
            }
            continue;
        }
        current.push_back(ch);
    }
    return count;
}

struct RectL {
    int x1 = 0;
    int y1 = 0;
    int x2 = 0;
    int y2 = 0;
    int width() const { return x2 - x1; }
    int height() const { return y2 - y1; }
};

vector<RectL> ParseRects(const wstring &text) {
    vector<RectL> rects;
    wstring current;
    for (size_t i = 0; i <= text.size(); ++i) {
        const bool at_end = (i == text.size());
        const wchar_t ch = at_end ? L'|' : text[i];
        if (ch != L'|') {
            current.push_back(ch);
            continue;
        }
        if (!current.empty()) {
            RectL rect;
            if (swscanf_s(current.c_str(), L"%d,%d,%d,%d", &rect.x1, &rect.y1, &rect.x2, &rect.y2) == 4)
                rects.push_back(rect);
            current.clear();
        }
    }
    return rects;
}

// 从 OcrLastProfile 的 JSON 里取整数 / 布尔字段（不依赖 double 的打印格式）。
bool JsonFieldInt(const wstring &json, const wchar_t *key, long &value) {
    const wstring needle = wstring(L"\"") + key + L"\":";
    const size_t pos = json.find(needle);
    if (pos == wstring::npos)
        return false;
    size_t i = pos + needle.size();
    bool negative = false;
    if (i < json.size() && json[i] == L'-') {
        negative = true;
        ++i;
    }
    long parsed = 0;
    bool any = false;
    while (i < json.size() && json[i] >= L'0' && json[i] <= L'9') {
        parsed = parsed * 10 + (json[i] - L'0');
        ++i;
        any = true;
    }
    if (!any)
        return false;
    value = negative ? -parsed : parsed;
    return true;
}

bool JsonFieldBool(const wstring &json, const wchar_t *key, bool &value) {
    const wstring needle = wstring(L"\"") + key + L"\":";
    const size_t pos = json.find(needle);
    if (pos == wstring::npos)
        return false;
    const size_t i = pos + needle.size();
    if (json.compare(i, 4, L"true") == 0) {
        value = true;
        return true;
    }
    if (json.compare(i, 5, L"false") == 0) {
        value = false;
        return true;
    }
    return false;
}

// 读一次 profile（先跑一次 OCR，profile 才有内容）。
wstring ProfileAfterOcr(op_handle handle, int width, int height) {
    (void)OpOcr(handle, 0, 0, width, height, L"000000", 0.9);
    const wchar_t *profile = OpOcrLastProfile(handle);
    return profile ? wstring(profile) : wstring();
}

// ---------------------------------------------------------------- 用例夹具

class OcrTuningTest : public ::testing::Test {
  protected:
    void SetUp() override {
        handle_ = OpCreate();
        ASSERT_NE(nullptr, handle_) << "OpCreate 失败";
        ResetTuning();
    }

    void TearDown() override {
        ResetTuning();
        if (handle_ != nullptr) {
            OpDestroy(handle_);
            handle_ = nullptr;
        }
    }

    // 8 项全部回默认值：-1（跟随内置默认），密码清空。
    void ResetTuning() {
        if (handle_ == nullptr)
            return;
        OpSetMinRowGap(handle_, -1);
        OpSetMinColGap(handle_, -1);
        OpSetWordGap(handle_, -1);
        OpSetWordLineHeight(handle_, -1);
        OpSetExactOcr(handle_, -1);
        OpSetRowGapNoDict(handle_, -1);
        OpSetColGapNoDict(handle_, -1);
        OpSetDictPwd(handle_, L"");
    }

    op_handle handle_ = nullptr;
};

// 两枚字形横排：(1,1) 与 (14,1) → 墨迹包围盒 x[3,8] / x[16,21]，中间空白列 9..15 共 7 列。
constexpr int kPairWidth = 32;
constexpr int kPairHeight = 14;

vector<unsigned char> MakeGlyphPairPixels() {
    vector<unsigned char> pixels = MakePixels(kPairWidth, kPairHeight);
    PaintScaledGlyphA(pixels, kPairWidth, 1, 1, 2, 0, 0, 0);
    PaintScaledGlyphA(pixels, kPairWidth, 14, 1, 2, 0, 0, 0);
    return pixels;
}

// ------------------------------------------------------------------ 用例

// 分段矩形列表（字库路径 get_rois(min_word_h, ..., no_dict=false)）。
vector<RectL> ExtractRects(op_handle handle, int width, int height, int min_word_h = 3) {
    const wchar_t *text = OpExtractWordRects(handle, 0, 0, width, height, L"000000", 0.9, min_word_h);
    return ParseRects(text ? wstring(text) : wstring());
}

// 1) SetMinColGap：列方向空白阈值。够不够宽决定"两枚字形算一个字还是两个字"。
TEST_F(OcrTuningTest, MinColGapControlsColumnSplit) {
    vector<unsigned char> bmp;
    const vector<unsigned char> pixels = MakeGlyphPairPixels();
    UsePixels(handle_, kPairWidth, kPairHeight, pixels, bmp);

    // 默认列阈值 2：7 列空白远超它 → 两枚字形各成一个字块。
    vector<RectL> rects = ExtractRects(handle_, kPairWidth, kPairHeight);
    ASSERT_EQ(2u, rects.size()) << "默认参数下应是两个字块";
    EXPECT_LT(rects[0].x2, rects[1].x1) << "两块不应重叠";

    // 阈值抬到 8（> 实际 7 列空白）→ 不该再切，合成一个字块。
    ASSERT_EQ(1, OpSetMinColGap(handle_, 8));
    rects = ExtractRects(handle_, kPairWidth, kPairHeight);
    ASSERT_EQ(1u, rects.size()) << "min_col_gap=8 时 7 列空白不足以切块";
    EXPECT_GT(rects[0].width(), 12) << "合并后的块应横跨两枚字形";

    // 回落默认 → 复原成两块。
    ASSERT_EQ(1, OpSetMinColGap(handle_, -1));
    rects = ExtractRects(handle_, kPairWidth, kPairHeight);
    EXPECT_EQ(2u, rects.size()) << "改回 -1 必须复原";
}

// 2) SetMinRowGap：行方向空白阈值。
TEST_F(OcrTuningTest, MinRowGapControlsRowSplit) {
    constexpr int width = 24;
    constexpr int height = 28;
    vector<unsigned char> pixels = MakePixels(width, height);
    PaintScaledGlyphA(pixels, width, 1, 1, 2, 0, 0, 0);   // 墨迹 y[3,10]
    PaintScaledGlyphA(pixels, width, 1, 14, 2, 0, 0, 0);  // 墨迹 y[16,23]；中间空白行 11..15 共 5 行
    vector<unsigned char> bmp;
    UsePixels(handle_, width, height, pixels, bmp);

    vector<RectL> rects = ExtractRects(handle_, width, height);
    ASSERT_EQ(2u, rects.size()) << "默认行阈值下应是两行";

    // 阈值抬到 6（> 实际 5 行空白）→ 两行合成一块。
    ASSERT_EQ(1, OpSetMinRowGap(handle_, 6));
    rects = ExtractRects(handle_, width, height);
    ASSERT_EQ(1u, rects.size()) << "min_row_gap=6 时 5 行空白不足以断行";
    EXPECT_GT(rects[0].height(), 12) << "合并后的块应纵跨两行";

    ASSERT_EQ(1, OpSetMinRowGap(handle_, -1));
    rects = ExtractRects(handle_, width, height);
    EXPECT_EQ(2u, rects.size()) << "改回 -1 必须复原";
}

// 3) SetWordGap：字块切完之后再按间隙做一次合并（同一行内的碎块并成整词）。
TEST_F(OcrTuningTest, WordGapMergesAdjacentColumnBlocks) {
    vector<unsigned char> bmp;
    const vector<unsigned char> pixels = MakeGlyphPairPixels();
    UsePixels(handle_, kPairWidth, kPairHeight, pixels, bmp);

    ASSERT_EQ(2u, ExtractRects(handle_, kPairWidth, kPairHeight).size()) << "默认应是两块";

    // 两块间隙 = 16 - 9 = 7 列；word_gap=7 恰好够，合并成一块。
    ASSERT_EQ(1, OpSetWordGap(handle_, 7));
    vector<RectL> rects = ExtractRects(handle_, kPairWidth, kPairHeight);
    ASSERT_EQ(1u, rects.size()) << "word_gap=7 应合并相邻两块";

    // 差一点就不合（word_gap=6 < 7）——证明是阈值本身在起作用，不是别的副作用。
    ASSERT_EQ(1, OpSetWordGap(handle_, 6));
    rects = ExtractRects(handle_, kPairWidth, kPairHeight);
    EXPECT_EQ(2u, rects.size()) << "word_gap=6 不应合并";

    ASSERT_EQ(1, OpSetWordGap(handle_, -1));
    EXPECT_EQ(2u, ExtractRects(handle_, kPairWidth, kPairHeight).size()) << "改回 -1 必须复原";
}

// 4) SetWordLineHeight：剔除过高的字块（常见用途是过滤掉把整行/整段当成一个字的误分段）。
TEST_F(OcrTuningTest, WordLineHeightDropsTallBlocks) {
    vector<unsigned char> bmp;
    const vector<unsigned char> pixels = MakeGlyphPairPixels();
    UsePixels(handle_, kPairWidth, kPairHeight, pixels, bmp);

    vector<RectL> rects = ExtractRects(handle_, kPairWidth, kPairHeight);
    ASSERT_EQ(2u, rects.size()) << "默认应保留两个字块";
    ASSERT_GT(rects[0].height(), 5);

    // 字形高 8 列像素；上限压到 5 → 两块都被视为"太高"而丢弃。
    ASSERT_EQ(1, OpSetWordLineHeight(handle_, 5));
    EXPECT_EQ(0u, ExtractRects(handle_, kPairWidth, kPairHeight).size()) << "上限 5 应把高 8 的块全过滤掉";

    // 放宽到 8（字形高度正好 8，不超）→ 两块回来。
    ASSERT_EQ(1, OpSetWordLineHeight(handle_, 8));
    EXPECT_EQ(2u, ExtractRects(handle_, kPairWidth, kPairHeight).size()) << "上限 8 不该误伤高 8 的块";

    ASSERT_EQ(1, OpSetWordLineHeight(handle_, -1));
    EXPECT_EQ(2u, ExtractRects(handle_, kPairWidth, kPairHeight).size()) << "改回 -1 必须复原";
}

// 5) SetColGapNoDict：免字库路径专用列阈值，缺省时回落到 SetMinColGap，设了就以它为准。
TEST_F(OcrTuningTest, ColGapNoDictOverridesGeneralColGapOnNoDictPath) {
    vector<unsigned char> bmp;
    const vector<unsigned char> pixels = MakeGlyphPairPixels();
    UsePixels(handle_, kPairWidth, kPairHeight, pixels, bmp);

    auto word_count = [&]() {
        const wchar_t *text = OpGetWordsNoDict(handle_, 0, 0, kPairWidth, kPairHeight, L"000000");
        return CountSegments(text ? wstring(text) : wstring());
    };

    EXPECT_EQ(2, word_count()) << "默认免字库路径应是两个字";

    // 免字库专用阈值 20 → 7 列空白不够切 → 一个字。
    ASSERT_EQ(1, OpSetColGapNoDict(handle_, 20));
    EXPECT_EQ(1, word_count()) << "col_gap_no_dict=20 应合并成一个字";

    // 专用值为 -1 时回落到通用值 min_col_gap=20，同样是合并（证明回落链生效）。
    ASSERT_EQ(1, OpSetColGapNoDict(handle_, -1));
    ASSERT_EQ(1, OpSetMinColGap(handle_, 20));
    EXPECT_EQ(1, word_count()) << "no_dict 未设时应回落到 min_col_gap";

    // 专用值设为 1：此时通用值 min_col_gap=20 本会合并，但专用值优先 → 仍按 1 切回两个字。
    ASSERT_EQ(1, OpSetColGapNoDict(handle_, 1));
    EXPECT_EQ(2, word_count()) << "col_gap_no_dict=1 应盖过 min_col_gap=20";

    // 清掉两者 → 复原两个字。
    ASSERT_EQ(1, OpSetColGapNoDict(handle_, -1));
    ASSERT_EQ(1, OpSetMinColGap(handle_, -1));
    EXPECT_EQ(2, word_count()) << "改回 -1 必须复原";
}

// 6) SetRowGapNoDict：免字库路径专用行阈值。
TEST_F(OcrTuningTest, RowGapNoDictControlsNoDictRowSplit) {
    constexpr int width = 24;
    constexpr int height = 28;
    vector<unsigned char> pixels = MakePixels(width, height);
    PaintScaledGlyphA(pixels, width, 1, 1, 2, 0, 0, 0);
    PaintScaledGlyphA(pixels, width, 1, 14, 2, 0, 0, 0);
    vector<unsigned char> bmp;
    UsePixels(handle_, width, height, pixels, bmp);

    auto word_count = [&]() {
        const wchar_t *text = OpGetWordsNoDict(handle_, 0, 0, width, height, L"000000");
        return CountSegments(text ? wstring(text) : wstring());
    };

    EXPECT_EQ(2, word_count()) << "默认免字库路径应是两行两字";

    ASSERT_EQ(1, OpSetRowGapNoDict(handle_, 6));
    EXPECT_EQ(1, word_count()) << "row_gap_no_dict=6 应把 5 行空白判为同一行";

    // 通用行阈值同样能拉动它（回落链），但不该掩盖专用值。
    ASSERT_EQ(1, OpSetRowGapNoDict(handle_, -1));
    ASSERT_EQ(1, OpSetMinRowGap(handle_, 6));
    EXPECT_EQ(1, word_count()) << "no_dict 未设时应回落到 min_row_gap";

    ASSERT_EQ(1, OpSetMinRowGap(handle_, -1));
    EXPECT_EQ(2, word_count()) << "改回 -1 必须复原";
}

// 7) SetExactOcr：强制像素级全等匹配（关掉内置的相似度松弛）。
TEST_F(OcrTuningTest, ExactOcrForcesPixelPerfectMatch) {
    constexpr int width = 24;
    constexpr int height = 12;
    vector<unsigned char> clean = MakePixels(width, height);
    PaintScaledGlyphA(clean, width, 0, 0, 2, 0, 0, 0);

    // 用干净字形建一条内存字库。
    vector<unsigned char> bmp;
    UsePixels(handle_, width, height, clean, bmp);
    const wchar_t *entry = OpFetchWordEx(handle_, 0, 0, 10, 12, L"000000", 0.9, L"A");
    ASSERT_NE(nullptr, entry);
    const wstring dict_info = entry;
    ASSERT_FALSE(dict_info.empty()) << "取不到字形条目，后续断言无意义";
    ASSERT_EQ(1, OpAddDict(handle_, 0, dict_info.c_str()));
    ASSERT_EQ(1, OpUseDict(handle_, 0));

    // 近失配图：同一字形 + 额外一个墨点（(7,3) 在包围盒内，不改变 bbox）。
    vector<unsigned char> near_miss = clean;
    PaintPixel(near_miss, width, 7, 3, 0, 0, 0);

    // 宽松相似度（sim=0.3 → 内部阈值 0.65）下，近失配仍然认得出 A。
    UsePixels(handle_, width, height, near_miss, bmp);
    {
        const wchar_t *text = OpOcr(handle_, 0, 0, width, height, L"000000", 0.3);
        EXPECT_EQ(wstring(L"A"), text ? wstring(text) : wstring()) << "默认应带容错";
    }

    // 打开精确模式 → 同一个近失配图必须识别失败（空串）。
    ASSERT_EQ(1, OpSetExactOcr(handle_, 1));
    UsePixels(handle_, width, height, near_miss, bmp);
    {
        const wchar_t *text = OpOcr(handle_, 0, 0, width, height, L"000000", 0.3);
        const wstring recognized = text ? wstring(text) : wstring();
        EXPECT_TRUE(recognized.empty()) << "精确模式下多一个像素就不该命中，实际输出：" << recognized;
    }

    // 精确模式下干净图仍要认得出（不是把功能关死）。
    UsePixels(handle_, width, height, clean, bmp);
    {
        const wchar_t *text = OpOcr(handle_, 0, 0, width, height, L"000000", 0.3);
        EXPECT_EQ(wstring(L"A"), text ? wstring(text) : wstring()) << "精确模式不该误杀全等样本";
    }

    // 回默认 → 近失配又认得出来。
    ASSERT_EQ(1, OpSetExactOcr(handle_, -1));
    UsePixels(handle_, width, height, near_miss, bmp);
    {
        const wchar_t *text = OpOcr(handle_, 0, 0, width, height, L"000000", 0.3);
        EXPECT_EQ(wstring(L"A"), text ? wstring(text) : wstring()) << "改回 -1 必须复原";
    }
}

// 8) SetDictPwd：字典落盘加密 + 读取门禁。密文必须只有带对密码才读得出来。
TEST_F(OcrTuningTest, DictPwdSealsSavedDictAndGatesReading) {
    constexpr int width = 24;
    constexpr int height = 12;
    vector<unsigned char> pixels = MakePixels(width, height);
    PaintScaledGlyphA(pixels, width, 0, 0, 2, 0, 0, 0);
    vector<unsigned char> bmp;
    UsePixels(handle_, width, height, pixels, bmp);

    const wchar_t *entry = OpFetchWordEx(handle_, 0, 0, 10, 12, L"000000", 0.9, L"A");
    ASSERT_NE(nullptr, entry);
    const wstring dict_info = entry;
    ASSERT_FALSE(dict_info.empty());
    ASSERT_EQ(1, OpAddDict(handle_, 0, dict_info.c_str()));
    ASSERT_EQ(1, OpGetDictCount(handle_, 0));

    const filesystem::path dir = filesystem::temp_directory_path();
    const filesystem::path plain_path = dir / (L"ocr_tuning_plain_" + to_wstring(GetCurrentProcessId()) + L".dict");
    const filesystem::path sealed_path =
        dir / (L"ocr_tuning_sealed_" + to_wstring(GetCurrentProcessId()) + L".dict");
    error_code ignored;
    filesystem::remove(plain_path, ignored);
    filesystem::remove(sealed_path, ignored);

    // 无密码落盘 → 明文。
    ASSERT_EQ(1, OpSaveDict(handle_, 0, plain_path.c_str())) << "明文保存失败";
    const auto plain_size = filesystem::file_size(plain_path);
    ASSERT_GT(plain_size, 12u);

    // 设密码后落盘 → 密文容器（8 字节 magic "opdictv1" + 56 字节头）。
    ASSERT_EQ(1, OpSetDictPwd(handle_, L"密钥-Ω-42")) << "密码设置失败";
    ASSERT_EQ(1, OpSaveDict(handle_, 0, sealed_path.c_str())) << "加密保存失败";
    const auto sealed_size = filesystem::file_size(sealed_path);
    EXPECT_EQ(plain_size + 64u, sealed_size) << "密文应比明文多一个 CryptoBox 头";
    {
        ifstream fin(sealed_path, ios::binary);
        ASSERT_TRUE(fin.good());
        string magic(8, '\0');
        fin.read(magic.data(), 8);
        EXPECT_EQ(string("opdictv1"), magic) << "落盘内容不是加密容器（可能写成了明文）";
    }

    // 带对密码读密文 → 读得出来。
    ASSERT_EQ(1, OpSetDict(handle_, 1, sealed_path.c_str())) << "带密码读密文失败";
    EXPECT_EQ(1, OpGetDictCount(handle_, 1)) << "密文字典条数应还原";

    // 错密码 → 读不出来，且不能悄悄退回明文。
    ASSERT_EQ(1, OpSetDictPwd(handle_, L"wrong-password"));
    EXPECT_EQ(0, OpSetDict(handle_, 2, sealed_path.c_str())) << "错密码不该读出内容";
    EXPECT_EQ(0, OpGetDictCount(handle_, 2));

    // 清掉密码读密文 → 读不出来（密文不能当明文用）。
    ASSERT_EQ(1, OpSetDictPwd(handle_, L""));
    EXPECT_EQ(0, OpSetDict(handle_, 3, sealed_path.c_str())) << "无密码不该读出密文";

    // 清掉密码读明文 → 正常（没破坏既有明文兼容）。
    ASSERT_EQ(1, OpSetDict(handle_, 4, plain_path.c_str())) << "无密码读明文应正常";
    EXPECT_EQ(1, OpGetDictCount(handle_, 4));

    filesystem::remove(plain_path, ignored);
    filesystem::remove(sealed_path, ignored);
}

// 9) 8 个参数都能读回：OcrLastProfile 的 "tuning" 对象。
TEST_F(OcrTuningTest, TuningValuesAreReadableFromLastProfile) {
    vector<unsigned char> bmp;
    const vector<unsigned char> pixels = MakeGlyphPairPixels();
    UsePixels(handle_, kPairWidth, kPairHeight, pixels, bmp);

    // 默认：7 个数值字段都是 -1，密码未设置。
    wstring profile = ProfileAfterOcr(handle_, kPairWidth, kPairHeight);
    ASSERT_FALSE(profile.empty()) << "profile 为空";
    ASSERT_NE(wstring::npos, profile.find(L"\"tuning\"")) << "profile 里没有 tuning 对象";
    long value = 0;
    for (const wchar_t *key : {L"min_row_gap", L"min_col_gap", L"word_gap", L"word_line_height", L"exact_ocr",
                               L"row_gap_no_dict", L"col_gap_no_dict"}) {
        ASSERT_TRUE(JsonFieldInt(profile, key, value)) << "缺字段：" << key;
        EXPECT_EQ(-1, value) << "默认值应为 -1：" << key;
    }
    bool flag = true;
    ASSERT_TRUE(JsonFieldBool(profile, L"dict_pwd_set", flag));
    EXPECT_FALSE(flag) << "默认不该有密码";

    // 设成一组非默认值 → 逐字段读回。
    ASSERT_EQ(1, OpSetMinRowGap(handle_, 7));
    ASSERT_EQ(1, OpSetMinColGap(handle_, 5));
    ASSERT_EQ(1, OpSetWordGap(handle_, 3));
    ASSERT_EQ(1, OpSetWordLineHeight(handle_, 40));
    ASSERT_EQ(1, OpSetExactOcr(handle_, 1));
    ASSERT_EQ(1, OpSetRowGapNoDict(handle_, 4));
    ASSERT_EQ(1, OpSetColGapNoDict(handle_, 6));
    ASSERT_EQ(1, OpSetDictPwd(handle_, L"abc"));

    profile = ProfileAfterOcr(handle_, kPairWidth, kPairHeight);
    ASSERT_TRUE(JsonFieldInt(profile, L"min_row_gap", value));
    EXPECT_EQ(7, value);
    ASSERT_TRUE(JsonFieldInt(profile, L"min_col_gap", value));
    EXPECT_EQ(5, value);
    ASSERT_TRUE(JsonFieldInt(profile, L"word_gap", value));
    EXPECT_EQ(3, value);
    ASSERT_TRUE(JsonFieldInt(profile, L"word_line_height", value));
    EXPECT_EQ(40, value);
    ASSERT_TRUE(JsonFieldInt(profile, L"exact_ocr", value));
    EXPECT_EQ(1, value);
    ASSERT_TRUE(JsonFieldInt(profile, L"row_gap_no_dict", value));
    EXPECT_EQ(4, value);
    ASSERT_TRUE(JsonFieldInt(profile, L"col_gap_no_dict", value));
    EXPECT_EQ(6, value);
    ASSERT_TRUE(JsonFieldBool(profile, L"dict_pwd_set", flag));
    EXPECT_TRUE(flag);
    ASSERT_TRUE(JsonFieldInt(profile, L"dict_pwd_len", value));
    EXPECT_EQ(3, value) << "密码长度应按 UTF-8 字节数报";
    EXPECT_EQ(wstring::npos, profile.find(L"abc")) << "密码明文绝不能进 profile";
}

// 10) 非法值必须被拒绝，且不破坏已经设好的值。
TEST_F(OcrTuningTest, InvalidValuesAreRejectedWithoutClobberingState) {
    ASSERT_EQ(1, OpSetMinRowGap(handle_, 7));
    EXPECT_EQ(0, OpSetMinRowGap(handle_, 5000)) << "超过上限应拒绝";
    EXPECT_EQ(0, OpSetMinRowGap(handle_, -2)) << "-2 不是合法哨兵";
    EXPECT_EQ(0, OpSetMinColGap(handle_, 4097));
    EXPECT_EQ(0, OpSetExactOcr(handle_, 2)) << "exact_ocr 只接受 0/1/-1";

    vector<unsigned char> bmp;
    const vector<unsigned char> pixels = MakeGlyphPairPixels();
    UsePixels(handle_, kPairWidth, kPairHeight, pixels, bmp);
    const wstring profile = ProfileAfterOcr(handle_, kPairWidth, kPairHeight);
    long value = 0;
    ASSERT_TRUE(JsonFieldInt(profile, L"min_row_gap", value));
    EXPECT_EQ(7, value) << "被拒绝的写入不该改掉原值";

    // 空句柄：C API 边界必须挡住，不能崩。
    EXPECT_EQ(0, OpSetMinRowGap(nullptr, 1));
    EXPECT_EQ(0, OpSetMinColGap(nullptr, 1));
    EXPECT_EQ(0, OpSetWordGap(nullptr, 1));
    EXPECT_EQ(0, OpSetWordLineHeight(nullptr, 1));
    EXPECT_EQ(0, OpSetExactOcr(nullptr, 1));
    EXPECT_EQ(0, OpSetRowGapNoDict(nullptr, 1));
    EXPECT_EQ(0, OpSetColGapNoDict(nullptr, 1));
    EXPECT_EQ(0, OpSetDictPwd(nullptr, L"x"));
}

// 11) 参数变化必须让 OCR 记忆缓存失效（否则改了参数还吐旧结果 = 假接口）。
TEST_F(OcrTuningTest, TuningChangeInvalidatesOcrMemo) {
    vector<unsigned char> bmp;
    const vector<unsigned char> pixels = MakeGlyphPairPixels();
    UsePixels(handle_, kPairWidth, kPairHeight, pixels, bmp);

    ASSERT_EQ(1, OpSetOcrMemoEnabled(handle_, 1));
    (void)OpOcr(handle_, 0, 0, kPairWidth, kPairHeight, L"000000", 0.9);
    (void)OpOcr(handle_, 0, 0, kPairWidth, kPairHeight, L"000000", 0.9);
    ASSERT_EQ(1, OpGetOcrMemoHits(handle_)) << "同参数同区域第二次应命中";
    ASSERT_EQ(1, OpGetOcrMemoMisses(handle_));

    // 改参数 → 指纹变了 → 必须当新请求重算。
    ASSERT_EQ(1, OpSetMinRowGap(handle_, 5));
    (void)OpOcr(handle_, 0, 0, kPairWidth, kPairHeight, L"000000", 0.9);
    EXPECT_EQ(1, OpGetOcrMemoHits(handle_)) << "改参数后不该命中旧缓存";
    EXPECT_EQ(2, OpGetOcrMemoMisses(handle_)) << "改参数后应重新计算";

    ASSERT_EQ(1, OpSetOcrMemoEnabled(handle_, 0));
}

} // namespace
