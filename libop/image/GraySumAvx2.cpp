// 灰度 + 积分图的 AVX2 内核（2026-12-13 perf6）。
//
// ⚠ 本文件**单独以 /arch:AVX2 编译**（见 libop/CMakeLists.txt 的 set_source_files_properties）。
// 因此里面的任何函数都只允许在确认 CPU/OS 支持 AVX2 之后调用 —— 分派点唯一：
// `ImageSearchAlgorithms::build_gray_and_sum`。在 SSE2-only 机器上执行到 VEX 指令会直接 #UD。
// 同理，`gray_sum_avx2_supported()` 这个检测函数**不能放在本文件**（它会被编成 AVX2 代码，
// 还没检测就先跑 AVX2 指令了），它实现于 ImageSearchAlgorithms.cpp（普通编译）。
//
// 语义与 build_gray_and_sum_sse2 逐位相同（不是"足够接近"）：
//   - 灰度 = (R*299 + G*587 + B*114 + 500) / 1000，整数除法，magic 0x10624DD3 >> 38
//   - 行内前缀和 + 叠加到上一行同列，行尾不足 8 像素走标量补扫
// 逐字节比对见 tests/gray_sum_avx2_test.cpp（多种宽度，含 1/7/13 这类非 8 倍数的尾巴）。

#include "ImageSearchAlgorithms.h"

#include <immintrin.h>

namespace op::image {
namespace {

// 8 个 int32 的组内前缀和。
// 坑：_mm256_slli_si256 是**每 128 位 lane 内**移位，所以前两步只得到两段独立的 4 元素前缀和；
// 高 lane 还必须加上低 lane 的总和（低 lane 的 dword3）才等于 8 元素前缀和。
inline __m256i prefix_sum8(__m256i v) {
    v = _mm256_add_epi32(v, _mm256_slli_si256(v, 4));
    v = _mm256_add_epi32(v, _mm256_slli_si256(v, 8));
    // 低 lane 的 dword3 广播到高 lane；低 lane 保持原值（blend 只取高 4 个 dword）。
    __m256i carry = _mm256_permutevar8x32_epi32(v, _mm256_set_epi32(3, 3, 3, 3, 0, 0, 0, 0));
    carry = _mm256_blend_epi32(_mm256_setzero_si256(), carry, 0xF0);
    return _mm256_add_epi32(v, carry);
}

// 8 个非负 int32 精确除以 1000（与标量 `x / 1000` 取值完全一致，**不是**浮点近似）。
// 输入上界 = 255*299 + 255*587 + 255*114 + 500 = 255500，magic 已在该区间全量验证。
// AVX2 与 SSE2 一样没有带符号 32x32→64 乘法：_mm256_mul_epu32 分奇偶两路，
// 取 64 位积的高 32 位拼回连续 4 个，再 >>6（等价于 >>38）。
inline __m256i div1000_epi32(__m256i x) {
    const __m256i M = _mm256_set1_epi32(0x10624DD3);
    const __m256i even = _mm256_mul_epu32(x, M);                   // x0*M, x2*M, x4*M, x6*M
    const __m256i odd = _mm256_mul_epu32(_mm256_srli_si256(x, 4), M); // x1*M, x3*M, x5*M, x7*M
    const __m256i eh = _mm256_shuffle_epi32(even, _MM_SHUFFLE(3, 1, 3, 1)); // [x0hi, x2hi, ...]
    const __m256i oh = _mm256_shuffle_epi32(odd, _MM_SHUFFLE(3, 1, 3, 1));  // [x1hi, x3hi, ...]
    // lane 内 unpack：低 lane [x0hi,x1hi,x2hi,x3hi]，高 lane [x4hi..x7hi]，顺序天然正确
    return _mm256_srli_epi32(_mm256_unpacklo_epi32(eh, oh), 6);
}

// 8 个 BGRA 像素（32 字节）→ 8 个灰度 int32，顺序 px0..px7。
// 通道系数按 unpack 后的 int16 布局 [B,G,R,A] 排：B*114 + G*587 + R*299 + A*0。
// pmaddwd 一次算完相邻两通道的乘加，再把半对相加得到完整分子。
// 注意 unpacklo/unpackhi 在 256 位上仍是 lane 内行为：低 lane 处理 px0..px3，高 lane 处理 px4..px7，
// 所以结果的两个 lane 拼起来正好是 px0..px7 的顺序，不需要再跨 lane 重排。
inline __m256i gray8_from_bgra(const unsigned char *psrc) {
    const __m256i z = _mm256_setzero_si256();
    const __m256i coeff =
        _mm256_set_epi16(0, 299, 587, 114, 0, 299, 587, 114, 0, 299, 587, 114, 0, 299, 587, 114);
    const __m256i a = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(psrc));
    __m256i t0 = _mm256_madd_epi16(_mm256_unpacklo_epi8(a, z), coeff); // lane 内 px0,px1 / px4,px5
    __m256i t1 = _mm256_madd_epi16(_mm256_unpackhi_epi8(a, z), coeff); // lane 内 px2,px3 / px6,px7
    // 每个 lane 内是 [B*114+G*587, R*299, ...]，把相邻两项相加得完整分子
    t0 = _mm256_add_epi32(t0, _mm256_shuffle_epi32(t0, _MM_SHUFFLE(2, 3, 0, 1)));
    t1 = _mm256_add_epi32(t1, _mm256_shuffle_epi32(t1, _MM_SHUFFLE(2, 3, 0, 1)));
    // 此时每个 t 的 lane 内是 [P0,P0,P1,P1]，取各自的 0/2 位拼成连续 4 像素
    __m256i g = _mm256_castps_si256(
        _mm256_shuffle_ps(_mm256_castsi256_ps(t0), _mm256_castsi256_ps(t1), _MM_SHUFFLE(2, 0, 2, 0)));
    return div1000_epi32(_mm256_add_epi32(g, _mm256_set1_epi32(500)));
}

} // namespace

void build_gray_and_sum_avx2(ImageBin &gray, Image &sum, const Image &src4) {
    const int w = src4.width;
    const int h = src4.height;
    gray.create(w, h);
    sum.create(w + 1, h + 1);
    clear_sum_borders(sum);

    unsigned char *grow = gray.pixels.data();
    int *prev = sum.ptr<int>(0);
    int *cur = sum.ptr<int>(1);
    const unsigned char *psrc = src4.pdata;
    for (int y = 0; y < h; ++y) {
        int run = 0;
        int x = 0;
        // 主段：一次 8 像素（32 字节）。下标语义与 SSE2 版 / 标量式逐位一致。
        for (; x + 8 <= w; x += 8) {
            const __m256i g = gray8_from_bgra(psrc);
            psrc += 32;
            // 灰度图：8 个 int32 → 8 个 uint8，一次写 8 字节（movq）
            const __m128i lo = _mm256_castsi256_si128(g);
            const __m128i hi = _mm256_extracti128_si256(g, 1);
            const __m128i p16 = _mm_packs_epi32(lo, hi);
            _mm_storel_epi64(reinterpret_cast<__m128i *>(grow + x), _mm_packus_epi16(p16, p16));
            // 积分图：cur[x+1 .. x+8] = prev[同列] + run(块前) + 组内前缀和
            const __m256i pfx = prefix_sum8(g);
            const __m256i acc = _mm256_add_epi32(
                _mm256_set1_epi32(run),
                _mm256_add_epi32(_mm256_loadu_si256(reinterpret_cast<const __m256i *>(prev + x + 1)), pfx));
            _mm256_storeu_si256(reinterpret_cast<__m256i *>(cur + x + 1), acc);
            run += _mm256_extract_epi32(pfx, 7); // 低 8 像素之和
        }
        // 行尾不足 8 像素：标量补扫（与 SSE2 版同一段代码，含 /1000 的整数除法语义）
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
        cur += sum.width;
    }
}

} // namespace op::image
