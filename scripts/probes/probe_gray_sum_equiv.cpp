// build_gray_and_sum 的 SSE2 版 vs 原标量版 —— 逐字节等价性探针。
//
// 为什么独立编译：这函数没有对外出口能直接读 _gray / _sum 的原始字节，
// 而它又是 find_pic 家族的地基（灰度值偏 1 就会让 SAD 判据漂）。所以把两版实现
// 都照抄到这里，用随机图 + 全部边界尺寸做逐字节比对，比走 API 间接验证更硬。
//
// 编译：cl /utf-8 /O2 /std:c++17 /EHsc /MD probe_gray_sum_equiv.cpp /Fe:...
// 用法：probe_gray_sum_equiv.exe [随机图张数]
// 退出码：0 = 全等价；1 = 有差异（打印首个差异点的坐标与两边取值）

#include <emmintrin.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

// ===================== 原标量实现（从 ImageSearchAlgorithms.cpp 逐字照抄）=====================
static void build_scalar(const unsigned char *psrc, int w, int h,
                         std::vector<unsigned char> &gray, std::vector<int> &sum, int &sum_stride) {
    gray.assign(static_cast<size_t>(w) * h, 0);
    sum_stride = w + 1;
    sum.assign(static_cast<size_t>(sum_stride) * (h + 1), 0);

    unsigned char *grow = gray.data();
    int *prev = sum.data();
    int *cur = sum.data() + sum_stride;
    for (int y = 0; y < h; ++y) {
        int run = 0;
        for (int x = 0; x < w; ++x) {
            const unsigned int v =
                static_cast<unsigned int>((psrc[2] * 299 + psrc[1] * 587 + psrc[0] * 114 + 500) / 1000);
            psrc += 4;
            grow[x] = static_cast<unsigned char>(v);
            run += static_cast<int>(v);
            cur[x + 1] = prev[x + 1] + run;
        }
        grow += w;
        prev = cur;
        cur += sum_stride;
    }
}

// ===================== 新 SSE2 实现（与 libop 内保持一致）=====================
static inline __m128i prefix_sum4(__m128i v) {
    v = _mm_add_epi32(v, _mm_slli_si128(v, 4));
    v = _mm_add_epi32(v, _mm_slli_si128(v, 8));
    return v;
}

static inline __m128i div1000_epi32(__m128i x) {
    const __m128i M = _mm_set1_epi32(0x10624DD3);
    const __m128i even = _mm_mul_epu32(x, M);
    const __m128i odd = _mm_mul_epu32(_mm_srli_si128(x, 4), M);
    const __m128i eh = _mm_shuffle_epi32(even, _MM_SHUFFLE(3, 1, 3, 1));
    const __m128i oh = _mm_shuffle_epi32(odd, _MM_SHUFFLE(3, 1, 3, 1));
    return _mm_srli_epi32(_mm_unpacklo_epi32(eh, oh), 6);
}

static inline void gray8_from_bgra(const unsigned char *psrc, __m128i &g0, __m128i &g1) {
    const __m128i z = _mm_setzero_si128();
    const __m128i coeff = _mm_set_epi16(0, 299, 587, 114, 0, 299, 587, 114);
    const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i *>(psrc));
    const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i *>(psrc + 16));
    __m128i t0 = _mm_madd_epi16(_mm_unpacklo_epi8(a, z), coeff);
    __m128i t1 = _mm_madd_epi16(_mm_unpackhi_epi8(a, z), coeff);
    __m128i t2 = _mm_madd_epi16(_mm_unpacklo_epi8(b, z), coeff);
    __m128i t3 = _mm_madd_epi16(_mm_unpackhi_epi8(b, z), coeff);
    t0 = _mm_add_epi32(t0, _mm_shuffle_epi32(t0, _MM_SHUFFLE(2, 3, 0, 1)));
    t1 = _mm_add_epi32(t1, _mm_shuffle_epi32(t1, _MM_SHUFFLE(2, 3, 0, 1)));
    t2 = _mm_add_epi32(t2, _mm_shuffle_epi32(t2, _MM_SHUFFLE(2, 3, 0, 1)));
    t3 = _mm_add_epi32(t3, _mm_shuffle_epi32(t3, _MM_SHUFFLE(2, 3, 0, 1)));
    g0 = _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(t0), _mm_castsi128_ps(t1), _MM_SHUFFLE(2, 0, 2, 0)));
    g1 = _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(t2), _mm_castsi128_ps(t3), _MM_SHUFFLE(2, 0, 2, 0)));
    const __m128i r500 = _mm_set1_epi32(500);
    g0 = div1000_epi32(_mm_add_epi32(g0, r500));
    g1 = div1000_epi32(_mm_add_epi32(g1, r500));
}

static void build_simd(const unsigned char *psrc, int w, int h,
                       std::vector<unsigned char> &gray, std::vector<int> &sum, int &sum_stride) {
    gray.assign(static_cast<size_t>(w) * h, 0);
    sum_stride = w + 1;
    sum.assign(static_cast<size_t>(sum_stride) * (h + 1), 0);

    unsigned char *grow = gray.data();
    int *prev = sum.data();
    int *cur = sum.data() + sum_stride;
    for (int y = 0; y < h; ++y) {
        int run = 0;
        int x = 0;
        for (; x + 8 <= w; x += 8) {
            __m128i g0, g1;
            gray8_from_bgra(psrc, g0, g1);
            psrc += 32;
            const __m128i p16 = _mm_packs_epi32(g0, g1);
            _mm_storel_epi64(reinterpret_cast<__m128i *>(grow + x), _mm_packus_epi16(p16, p16));
            __m128i pfx = prefix_sum4(g0);
            __m128i acc = _mm_add_epi32(
                _mm_set1_epi32(run),
                _mm_add_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(prev + x + 1)), pfx));
            _mm_storeu_si128(reinterpret_cast<__m128i *>(cur + x + 1), acc);
            run += _mm_cvtsi128_si32(_mm_shuffle_epi32(pfx, 0xFF));
            pfx = prefix_sum4(g1);
            acc = _mm_add_epi32(
                _mm_set1_epi32(run),
                _mm_add_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(prev + x + 5)), pfx));
            _mm_storeu_si128(reinterpret_cast<__m128i *>(cur + x + 5), acc);
            run += _mm_cvtsi128_si32(_mm_shuffle_epi32(pfx, 0xFF));
        }
        for (; x < w; ++x) {
            const unsigned int v =
                static_cast<unsigned int>((psrc[2] * 299 + psrc[1] * 587 + psrc[0] * 114 + 500) / 1000);
            psrc += 4;
            grow[x] = static_cast<unsigned char>(v);
            run += static_cast<int>(v);
            cur[x + 1] = prev[x + 1] + run;
        }
        grow += w;
        prev = cur;
        cur += sum_stride;
    }
}

int main(int argc, char **argv) {
    const int rounds = argc > 1 ? atoi(argv[1]) : 300;
    std::mt19937 rng(20261213);

    long long checked = 0, mismatches = 0;
    for (int r = 0; r < rounds; ++r) {
        // 边界尺寸必测：宽 1..24 覆盖"恰好 8 的倍数 / 余 1..7"、高 1..3 覆盖首行末行
        int w, h;
        if (r < 24) {
            w = r + 1;
            h = (r % 3) + 1;
        } else if (r == 24) {
            w = 1600;
            h = 900;
        } else {
            w = 1 + (r % 41);
            h = 1 + (r % 7);
        }

        std::vector<unsigned char> img(static_cast<size_t>(w) * h * 4);
        // 一半用随机噪声，一半用"通道极值"（255 组合最容易撞到 /1000 的取整边界）
        for (size_t i = 0; i < img.size(); i += 4) {
            const bool extreme = (rng() & 1) != 0;
            img[i + 0] = extreme ? 255 : static_cast<unsigned char>(rng() & 0xFF);
            img[i + 1] = extreme ? 0 : static_cast<unsigned char>(rng() & 0xFF);
            img[i + 2] = extreme ? 255 : static_cast<unsigned char>(rng() & 0xFF);
            img[i + 3] = 255;
        }

        std::vector<unsigned char> ga, gb;
        std::vector<int> sa, sb;
        int stra = 0, strb = 0;
        build_scalar(img.data(), w, h, ga, sa, stra);
        build_simd(img.data(), w, h, gb, sb, strb);

        // ① 灰度图逐字节
        if (ga != gb) {
            for (size_t i = 0; i < ga.size(); ++i) {
                if (ga[i] != gb[i]) {
                    printf("MISMATCH gray: round=%d size=%dx%d idx=%zu (x=%zu,y=%zu) scalar=%u simd=%u\n",
                           r, w, h, i, i % static_cast<size_t>(w), i / static_cast<size_t>(w),
                           static_cast<unsigned>(ga[i]), static_cast<unsigned>(gb[i]));
                    break;
                }
            }
            ++mismatches;
        }
        // ② 积分图逐个 int（含零边界行列）
        if (sa != sb) {
            for (size_t i = 0; i < sa.size(); ++i) {
                if (sa[i] != sb[i]) {
                    printf("MISMATCH sum: round=%d size=%dx%d idx=%zu (col=%zu,row=%zu) scalar=%d simd=%d\n",
                           r, w, h, i, i % static_cast<size_t>(stra), i / static_cast<size_t>(stra),
                           sa[i], sb[i]);
                    break;
                }
            }
            ++mismatches;
        }
        checked += static_cast<long long>(ga.size()) + static_cast<long long>(sa.size());
        if (mismatches > 5) {
            printf("差异过多，提前中止\n");
            break;
        }
    }

    printf("rounds=%d pixel+cell=%lld mismatches=%lld\n", rounds, checked, mismatches);
    printf("%s\n", mismatches == 0 ? "OK: SSE2 与标量逐字节等价" : "FAILED: 存在差异");
    return mismatches == 0 ? 0 : 1;
}
