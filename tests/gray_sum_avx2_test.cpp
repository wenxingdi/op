// 灰度 + 积分图：AVX2 内核 vs SSE2 内核的逐字节等价性（2026-12-13 perf6）。
//
// 为什么必须"逐字节"而不是"结果近似"：这份积分图被 find_pic 用来算灰度 SAD 下界，
// 灰度值差 1 就可能把真命中位置拒掉，表现为"偶发找不到图"，而且小图上完全不显形。
// 所以对照口径是 _gray 的每个字节 + _sum 的每个 int，不是均值/最大误差。
//
// 覆盖重点（都是 SIMD 改造的典型失效点）：
//   - 宽度非 8 倍数：1..7 全走标量尾巴，13/15/17/31 是"主段 + 尾巴"混合
//   - 极端颜色：全黑/全白/纯色（灰度 0 与 255，卡 magic 除法的饱和边界）
//   - 大面积：1600x900（前缀和累加上界、跨行叠加的进位问题只在大图上暴露）
//   - 分派路径：走 ImageSearchAlgorithms::build_gray_and_sum，验证"选中的内核"也一致
//
// 机器不支持 AVX2 时对拍用例 SKIP（不能跳过时硬跑 —— AVX2 指令会直接 #UD）。

#include "../libop/image/ImageSearchAlgorithms.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace {

using op::Image;
using op::image::build_gray_and_sum_avx2;
using op::image::build_gray_and_sum_sse2;
using op::image::gray_sum_avx2_supported;
using op::ImageBin; // 注意：ImageBin 在 namespace op，不在 op::image
using op::image::ImageSearchAlgorithms;

// 确定性伪随机：新代码禁裸 rand()（跨运行不可复现 ⇒ 失败无法复算）。
inline unsigned int xorshift(unsigned int &s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

void fill_noise(Image &img, unsigned int seed) {
    unsigned int s = seed ? seed : 0x9E3779B9u;
    for (int y = 0; y < img.height; ++y) {
        unsigned int *row = img.ptr<unsigned int>(y);
        for (int x = 0; x < img.width; ++x)
            row[x] = xorshift(s) | 0xFF000000u; // alpha 全 255：灰度系数为 0，正好验证它不参与
    }
}

void fill_solid(Image &img, unsigned char b, unsigned char g, unsigned char r) {
    const unsigned int v =
        static_cast<unsigned int>(b) | (static_cast<unsigned int>(g) << 8) | (static_cast<unsigned int>(r) << 16) |
        0xFF000000u;
    for (int y = 0; y < img.height; ++y) {
        unsigned int *row = img.ptr<unsigned int>(y);
        for (int x = 0; x < img.width; ++x)
            row[x] = v;
    }
}

// 独立标量判据：普通整数除法，不复用 SIMD magic 除法；积分期望值用 int64_t 累加。
// 只保存各列的上一行积分值，避免为了验证再分配整张参考图。
std::string diff_scalar_oracle(const Image &src, const ImageBin &gray, const Image &sum) {
    const int w = src.width;
    const int h = src.height;
    if (gray.width != w || gray.height != h || sum.width != w + 1 || sum.height != h + 1)
        return "标量参考：输出尺寸不一致";
    std::vector<std::int64_t> column_sums(static_cast<size_t>(w) + 1, 0);
    char buf[192];
    for (int x = 0; x <= w; ++x) {
        if (sum.ptr<int>(0)[x] != 0)
            return "标量参考：积分图第 0 行不为零";
    }
    for (int y = 0; y < h; ++y) {
        const unsigned int *pixels = src.ptr<unsigned int>(y);
        const unsigned char *actual_gray = gray.ptr(y);
        const int *actual_sum = sum.ptr<int>(y + 1);
        if (actual_sum[0] != 0)
            return "标量参考：积分图第 0 列不为零";
        std::int64_t row_sum = 0;
        for (int x = 0; x < w; ++x) {
            const unsigned int pixel = pixels[x];
            const unsigned int b = pixel & 255u;
            const unsigned int g = (pixel >> 8) & 255u;
            const unsigned int r = (pixel >> 16) & 255u;
            const unsigned int expected_gray = (r * 299u + g * 587u + b * 114u + 500u) / 1000u;
            if (actual_gray[x] != expected_gray) {
                std::snprintf(buf, sizeof buf, "标量灰度(%d,%d) expected=%u actual=%u", x, y, expected_gray,
                              static_cast<unsigned int>(actual_gray[x]));
                return buf;
            }
            row_sum += expected_gray;
            column_sums[x + 1] += row_sum;
            const std::int64_t expected_sum = column_sums[x + 1];
            if (expected_sum > (std::numeric_limits<int>::max)())
                return "标量参考：用例超出现有 int32 积分图的表示范围";
            if (actual_sum[x + 1] != expected_sum) {
                std::snprintf(buf, sizeof buf, "标量积分(%d,%d) expected=%lld actual=%d", x + 1, y + 1,
                              static_cast<long long>(expected_sum), actual_sum[x + 1]);
                return buf;
            }
        }
    }
    return {};
}

// 两版在同一张图上各跑一遍并逐字节对比，再独立核验。返回空串 = 完全一致。
std::string diff_sse2_vs_avx2(const Image &src) {
    ImageBin g1, g2;
    Image s1, s2;
    build_gray_and_sum_sse2(g1, s1, src);
    build_gray_and_sum_avx2(g2, s2, src);

    const int w = src.width;
    const int h = src.height;
    if (g1.width != w || g1.height != h || g2.width != w || g2.height != h)
        return "灰度图尺寸不一致";
    char buf[192];
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            if (g1.ptr(y)[x] != g2.ptr(y)[x]) {
                std::snprintf(buf, sizeof buf, "灰度(%d,%d) sse2=%u avx2=%u", x, y,
                              static_cast<unsigned>(g1.ptr(y)[x]), static_cast<unsigned>(g2.ptr(y)[x]));
                return buf;
            }
        }
    }
    if (s1.width != w + 1 || s1.height != h + 1 || s2.width != w + 1 || s2.height != h + 1)
        return "积分图尺寸不一致";
    for (int y = 0; y <= h; ++y) {
        const int *p1 = s1.ptr<int>(y);
        const int *p2 = s2.ptr<int>(y);
        for (int x = 0; x <= w; ++x) {
            if (p1[x] != p2[x]) {
                std::snprintf(buf, sizeof buf, "积分图(%d,%d) sse2=%d avx2=%d", x, y, p1[x], p2[x]);
                return buf;
            }
        }
    }
    const std::string sse2_error = diff_scalar_oracle(src, g1, s1);
    if (!sse2_error.empty())
        return "SSE2: " + sse2_error;
    const std::string avx2_error = diff_scalar_oracle(src, g2, s2);
    if (!avx2_error.empty())
        return "AVX2: " + avx2_error;
    return {};
}

} // namespace

TEST(GraySumAvx2Test, ReportsAvailability) {
    // 本机 i5-13400 支持 AVX2；此条只打印实际检测结果，便于在别的机器上看出为什么 SKIP。
    RecordProperty("avx2_supported", gray_sum_avx2_supported() ? "true" : "false");
    SUCCEED();
}

TEST(GraySumAvx2Test, MatchesSse2OnManyWidths) {
    if (!gray_sum_avx2_supported())
        GTEST_SKIP() << "本机/本系统不支持 AVX2（或系统未开 YMM 上下文），跳过对拍";
    // 宽度 1..7 全走标量尾巴；8 恰好一个整向量；13/15/17/31 是"主段 + 尾巴"混合，
    // 越界写/漏写尾巴会立刻在 _sum 的 x=w 那列暴露。
    const int sizes[][2] = {{1, 1},  {2, 1},  {3, 5},  {7, 3},  {8, 1},   {8, 8},
                            {9, 2},  {13, 17}, {15, 1}, {16, 4}, {17, 3}, {31, 11}};
    for (const auto &sz : sizes) {
        Image src(sz[0], sz[1]);
        fill_noise(src, 0x1234567u + static_cast<unsigned>(sz[0]) * 131u + static_cast<unsigned>(sz[1]));
        EXPECT_EQ(diff_sse2_vs_avx2(src), "") << "尺寸 " << sz[0] << "x" << sz[1];
    }
}

TEST(GraySumAvx2Test, MatchesSse2OnExtremeColors) {
    if (!gray_sum_avx2_supported())
        GTEST_SKIP() << "本机/本系统不支持 AVX2";
    // 灰度 0（全黑）与 255（全白）卡在 magic 除法与 packus 饱和的两端；
    // 单通道纯色验证 [B,G,R] 系数没有错位（错位时灰度值会明显不同）。
    // 最后一项是手工核算的灰度，防止两份实现一起写错系数/通道顺序而相互通过。
    const unsigned char colors[][4] =
        {{0, 0, 0, 0}, {255, 255, 255, 255}, {255, 0, 0, 29}, {0, 255, 0, 150}, {0, 0, 255, 76}, {1, 2, 3, 2}};
    for (const auto &c : colors) {
        Image src(37, 19); // 37 = 4*8+5：主段 + 尾巴都有
        fill_solid(src, c[0], c[1], c[2]);
        EXPECT_EQ(diff_sse2_vs_avx2(src), "") << "BGR=(" << int(c[0]) << "," << int(c[1]) << "," << int(c[2]) << ")";
        ImageBin gray;
        Image sum;
        build_gray_and_sum_avx2(gray, sum, src);
        for (int y = 0; y < src.height; ++y) {
            for (int x = 0; x < src.width; ++x) {
                EXPECT_EQ(gray.ptr(y)[x], c[3]) << "x=" << x << " y=" << y;
                EXPECT_EQ(sum.ptr<int>(y + 1)[x + 1], int(c[3]) * (x + 1) * (y + 1));
            }
        }
    }
}

TEST(GraySumAvx2Test, MatchesSse2OnFullHdFrame) {
    if (!gray_sum_avx2_supported())
        GTEST_SKIP() << "本机/本系统不支持 AVX2";
    // 1600x900：真实分辨率。前缀和累加上界（255*1440000 ≈ 3.67e8 < INT_MAX）与
    // 跨 lane 进位的错误只在这个量级才可能显形。
    Image src(1600, 900);
    fill_noise(src, 0xDEADBEEFu);
    EXPECT_EQ(diff_sse2_vs_avx2(src), "") << "大图才暴露前缀和进位/高位问题";
}

TEST(GraySumAvx2Test, DispatchPathMatchesSse2Reference) {
    // 不看 CPU 支不支持都必须过：build_gray_and_sum 选中哪个内核，结果都得与 SSE2 参考一致。
    // 这条同时能抓到"分派写反了"和"缓存登记把数据搞坏了"（走 ensure_gray_and_sum 的完整路径）。
    Image src(157, 43);
    fill_noise(src, 0x5EED5EEDu);

    ImageBin ref_gray;
    Image ref_sum;
    build_gray_and_sum_sse2(ref_gray, ref_sum, src);

    ImageSearchAlgorithms alg;
    alg.set_borrowed_source(std::make_shared<Image>(src));
    // 空模板集也会先执行 ensure_gray_and_sum（FindPicTh 的第一件事），但不进扫描循环 ——
    // 这样不必构造模板就能覆盖「分派 + 缓存登记」的完整路径（build_gray_and_sum 是 private）。
    std::vector<op::image::PicMatchTemplate *> no_pics;
    long fx = -1, fy = -1;
    EXPECT_EQ(alg.FindPicTh(no_pics, op::color_t{}, 0.9, 0, fx, fy), -1) << "空模板集必须返回 -1";

    ASSERT_EQ(alg._gray.width, ref_gray.width);
    ASSERT_EQ(alg._gray.height, ref_gray.height);
    ASSERT_EQ(alg._sum.width, ref_sum.width);
    ASSERT_EQ(alg._sum.height, ref_sum.height);
    EXPECT_EQ(diff_scalar_oracle(src, alg._gray, alg._sum), "");
    for (int y = 0; y < ref_gray.height; ++y)
        EXPECT_EQ(std::memcmp(alg._gray.ptr(y), ref_gray.ptr(y), static_cast<size_t>(ref_gray.width)), 0) << "y=" << y;
    for (int y = 0; y < ref_sum.height; ++y)
        EXPECT_EQ(std::memcmp(alg._sum.ptr<int>(y), ref_sum.ptr<int>(y),
                              static_cast<size_t>(ref_sum.width) * sizeof(int)),
                  0)
            << "y=" << y;
}
