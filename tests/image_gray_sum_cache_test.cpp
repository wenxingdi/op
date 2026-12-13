// 找图灰度/积分图缓存（perf5，2026-12-13）定向自测
//
// 被测改动：`ImageSearchAlgorithms::ensure_gray_and_sum()` —— 同一份源图被连续多次 find_pic
// 时跳过 `build_gray_and_sum` 的全图重建。该函数占单模板 find_pic 的 63%
// （1600x900：空模板集 1.148ms / 单模板 1.813ms）。
//
// 验收判据（缓存必须"真的命中"，且四种失效路径一个都不能漏）：
//   C1 同源图连续两次 FindPicTh → 第二次命中缓存，结果与第一次逐位相同
//   C2 像素原地改写 + 重新借用（pdata/尺寸全不变，只有 _src_epoch 变）→ 必须重建
//   C3 _gray/_sum 被别的算法改写（record_sum 一类，内容代次 +1）→ 必须重建
//   C4 忘了推进代次、但 _sum 尺寸被换掉（FindLine 的 360 x h 霍夫表）→ 尺寸自洽判据兜底
//   C5 借用目标换成另一尺寸的图 → 必须重建
//
// 反向校验（CLAUDE.md 强制：故意改错必须 FAIL）：
//   1) 去掉 ensure_gray_and_sum 里 `_gs_src_epoch == _src_epoch` 这一项
//      → C2 FAIL（同一块内存被改写后仍命中，返回旧画面上的坐标）
//   2) 去掉 `_gs_built == _gs_token` 这一项
//      → C3 FAIL（_gray/_sum 已被二进制积分图覆盖，灰度下界把所有位置拒掉 → 找不到）
//   3) 去掉 `_sum.width == _src.width + 1 && _sum.height == _src.height + 1`
//      → C4 FAIL（按源图尺寸去读 360 宽的霍夫表，越界读到脏数据 → 结果错/崩）
//   4) 去掉 `_gs_w == _src.width && _gs_h == _src.height`
//      → C5 FAIL（上一张图的积分图被当成新尺寸用）
//   5) 把命中分支的 `++_gs_hits` 删掉（缓存其实没命中，只是结果碰巧对）
//      → C1 FAIL（用计数器判"真命中"，不用计时 —— 1ms 量级分辨不出缓存与噪声）
//   6) 让 set_borrowed_source 无条件 mark_src_dirty()（首版写法）
//      → C1 FAIL（每个 C API 调用都会重新绑定源图，命中率恒 0，缓存等于白加）
//
// 说明：只用内存构造图，不依赖磁盘素材、窗口绑定或 OCR 引擎。

#include "../libop/image/ImageSearchAlgorithms.h"

#include <gtest/gtest.h>

#include <cstring>
#include <memory>
#include <vector>

namespace {

using op::Image;
using op::image::build_pic_match_template;
using op::image::ImageSearchAlgorithms;
using op::image::PicMatchTemplate;

constexpr int kSrcW = 120;
constexpr int kSrcH = 80;
constexpr int kTplW = 16;
constexpr int kTplH = 16;
constexpr int kTplX = 30;
constexpr int kTplY = 20;

// BGRA 打包成 color_t（find_pic 内部直接把 4 字节当一个 uint 读）。
inline unsigned int bgra(unsigned char b, unsigned char g, unsigned char r) {
    return (unsigned int)b | (unsigned int(g) << 8) | (unsigned int(r) << 16) | (255u << 24);
}

// 纹理块：每个像素颜色都不同，避免 check_transparent 把模板判成透明图
// （>50% 像素等于某个角点颜色就会被当成透明模板，走 trans_match 分支）。
inline unsigned int textured(int x, int y) {
    return bgra(static_cast<unsigned char>((x * 37 + y * 11) & 0xFF),
                static_cast<unsigned char>((x * 13 + y * 53) & 0xFF),
                static_cast<unsigned char>((x * 71 + y * 7) & 0xFF));
}

// 底图：纯色平铺，只在 (kTplX,kTplY) 处贴一块纹理（就是模板）。
void fill_source(Image &img, bool with_template) {
    for (int y = 0; y < img.height; ++y) {
        unsigned int *row = img.ptr<unsigned int>(y);
        for (int x = 0; x < img.width; ++x)
            row[x] = bgra(100, 110, 120);
    }
    if (!with_template)
        return;
    for (int y = 0; y < kTplH; ++y) {
        unsigned int *row = img.ptr<unsigned int>(kTplY + y);
        for (int x = 0; x < kTplW; ++x)
            row[kTplX + x] = textured(x, y);
    }
}

Image make_template() {
    Image tpl(kTplW, kTplH);
    for (int y = 0; y < kTplH; ++y) {
        unsigned int *row = tpl.ptr<unsigned int>(y);
        for (int x = 0; x < kTplW; ++x)
            row[x] = textured(x, y);
    }
    return tpl;
}

// 一次完整 find_pic（与 ImageSearchService::FindPic 同一内核）。
long find_pic(ImageSearchAlgorithms &alg, PicMatchTemplate &match, long &x, long &y) {
    std::vector<PicMatchTemplate *> pics{&match};
    return alg.FindPicTh(pics, op::color_t{}, 0.9, 0, x, y);
}

struct Fixture {
    Image tpl = make_template();
    PicMatchTemplate match;
    ImageSearchAlgorithms alg;
    std::shared_ptr<Image> src = std::make_shared<Image>(kSrcW, kSrcH);

    Fixture() {
        fill_source(*src, true);
        build_pic_match_template(tpl, match);
        alg.set_borrowed_source(src);
    }
};

} // namespace

TEST(GraySumCacheTest, HitsOnRepeatedSearchOfSameSource) {
    Fixture f;
    ASSERT_EQ(f.match.transparent_count, 0) << "模板被误判成透明图，用例前提不成立";

    long x1 = -1, y1 = -1;
    ASSERT_EQ(find_pic(f.alg, f.match, x1, y1), 0) << "第一次必须命中";
    EXPECT_EQ(x1, kTplX);
    EXPECT_EQ(y1, kTplY);
    EXPECT_EQ(f.alg.gray_sum_cache_misses(), 1u) << "第一次必然未命中（缓存为空）";
    EXPECT_EQ(f.alg.gray_sum_cache_hits(), 0u);

    // 同一份源图、同一模板再找一次：必须走缓存，且结果逐位一致。
    // 关键前置：`img:` 内存版的每个 C API 调用都会重新绑定一次源图（with_mem_region ->
    // bind_image_region -> set_borrowed_source），所以这里也要重新借用 —— 绑同一个句柄
    // **不能**推进代次，否则真实调用链里命中率恒为 0（缓存等于白加）。
    f.alg.set_borrowed_source(f.src);
    long x2 = -1, y2 = -1;
    EXPECT_EQ(find_pic(f.alg, f.match, x2, y2), 0);
    EXPECT_EQ(x2, x1);
    EXPECT_EQ(y2, y1);
    EXPECT_EQ(f.alg.gray_sum_cache_hits(), 1u) << "第二次必须命中缓存（判据是计数器，不是计时）";
    EXPECT_EQ(f.alg.gray_sum_cache_misses(), 1u) << "命中时不得重建";
}

TEST(GraySumCacheTest, EpochBumpInvalidatesAfterPixelsChangeInPlace) {
    Fixture f;
    long x = -1, y = -1;
    ASSERT_EQ(find_pic(f.alg, f.match, x, y), 0);
    const unsigned char *pdata_before = f.src->pdata;
    ASSERT_EQ(f.alg.gray_sum_cache_misses(), 1u);

    // 原地改写同一块缓冲：pdata、宽高全都不变 —— 只有代次能区分"换了画面"。
    // 真实来源是 bind_image_region 的裁剪分支（`_src.create(w,h)` 走 realloc，同尺寸时
    // 拿到同一块内存，内容却是另一个区域）与 `_src.read(file)`，二者都显式 mark_src_dirty。
    fill_source(*f.src, false);
    ASSERT_EQ(f.src->pdata, pdata_before) << "缓冲区地址变了，本用例的判据就不成立";
    f.alg.mark_src_dirty();

    x = y = -1;
    EXPECT_EQ(find_pic(f.alg, f.match, x, y), -1) << "模板已被抹掉，必须找不到（不得命中旧缓存）";
    EXPECT_EQ(f.alg.gray_sum_cache_misses(), 2u) << "代次变了必须重建";
    EXPECT_EQ(f.alg.gray_sum_cache_hits(), 0u);
}

TEST(GraySumCacheTest, TokenInvalidationForcesRebuild) {
    Fixture f;
    long x = -1, y = -1;
    ASSERT_EQ(find_pic(f.alg, f.match, x, y), 0);

    // 模拟 record_sum / FindLine / bgr2binarybk 那类"把 _gray/_sum 挪作它用"的写者。
    f.alg.invalidate_gray_sum_cache();

    x = y = -1;
    EXPECT_EQ(find_pic(f.alg, f.match, x, y), 0) << "内容代次变了必须重建（否则读到别人的积分图）";
    EXPECT_EQ(x, kTplX);
    EXPECT_EQ(y, kTplY);
    EXPECT_EQ(f.alg.gray_sum_cache_misses(), 2u);
}

// 兜底判据：即便将来新增的写者忘了 `invalidate_gray_sum_cache()`，只要尺寸被换掉，
// 也不能拿它当源图积分图用（FindLine 的 360 x h 霍夫表最短，一读就越界）。
TEST(GraySumCacheTest, DimensionMismatchRebuildsAndStaysCorrect) {
    Fixture f;
    long x = -1, y = -1;
    ASSERT_EQ(find_pic(f.alg, f.match, x, y), 0);

    f.alg._sum.create(360, 50); // 故意不推进代次：只有尺寸自洽判据能挡住
    std::memset(f.alg._sum.pdata, 0, size_t(360) * 50 * sizeof(int));

    x = y = -1;
    EXPECT_EQ(find_pic(f.alg, f.match, x, y), 0) << "尺寸不符必须重建，而不是按源图尺寸去读";
    EXPECT_EQ(x, kTplX);
    EXPECT_EQ(y, kTplY);
    EXPECT_EQ(f.alg.gray_sum_cache_misses(), 2u);
}

TEST(GraySumCacheTest, BorrowSwitchToDifferentSizeRebuilds) {
    Fixture f;
    long x = -1, y = -1;
    ASSERT_EQ(find_pic(f.alg, f.match, x, y), 0);

    // 换成尺寸不同的源图（内容同样带模板）：key 里的宽高必须能区分开。
    auto other = std::make_shared<Image>(kSrcW + 40, kSrcH + 20);
    fill_source(*other, true);
    f.alg.set_borrowed_source(other);

    x = y = -1;
    EXPECT_EQ(find_pic(f.alg, f.match, x, y), 0);
    EXPECT_EQ(x, kTplX);
    EXPECT_EQ(y, kTplY);
    EXPECT_EQ(f.alg.gray_sum_cache_misses(), 2u) << "尺寸变了必须重建";
}
