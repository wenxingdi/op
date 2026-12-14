// #include "stdafx.h"
#include "ImageSearchAlgorithms.h"
// 批 F（2026-12-11）：行/列分段阈值、词内合并、WordLineHeight、精确匹配开关的进程级设置。
#include "ocr/OcrTuning.h"
#include <intrin.h>
#include <emmintrin.h>
#include <immintrin.h>
#include <algorithm>

namespace {
// 位图 OCR 快路径用的 popcount（MSVC 在 x64 上映射到 POPCNT 指令）
inline int pc32(unsigned int v) {
    return static_cast<int>(__popcnt(v));
}

// 把一个字条的点阵（word1_t::data：x 外层、y 内层、LSB 起）按列打成 32 位字。
inline void pack_word_cols(const op::ocr::word1_t &wd, unsigned int *out) {
    const int h = wd.info.h;
    for (int x = 0; x < static_cast<int>(wd.info.w); ++x) {
        unsigned int v = 0;
        int base = x * h;
        for (int y = 0; y < h; ++y) {
            const int idx = base + y;
            if ((wd.data[idx >> 3] >> (idx & 7)) & 1)
                v |= 1u << y;
        }
        out[x] = v;
    }
}
} // namespace

#include <assert.h>
#include <time.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <numeric>
#include <queue>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../base/Utils.h"
#include "../base/AutomationModes.h"

using std::to_wstring;

namespace op::image {

namespace {

// 把字库条目（word1_t::data：x 外层、y 内层、LSB 起，与 full_match 的遍历顺序一致）
// 按列打成 32 位字：out[x] 的 bit(y) 对应 data 里的第 x*h+y 位。
void pack_word_cols(const op::ocr::word1_t &wd, unsigned int *out) {
    const int h = static_cast<int>(wd.info.h);
    const int w = static_cast<int>(wd.info.w);
    for (int x = 0; x < w; ++x) {
        unsigned int v = 0;
        const int base = x * h;
        for (int y = 0; y < h; ++y) {
            const int idx = base + y;
            if ((wd.data[static_cast<size_t>(idx) >> 3] >> (idx & 7)) & 1)
                v |= 1u << y;
        }
        out[x] = v;
    }
}

void append_long(std::wstring &out, long value) {
    char digits[32];
    const auto converted = std::to_chars(digits, digits + sizeof(digits), value);
    if (converted.ec != std::errc{}) {
        out += to_wstring(value);
        return;
    }
    for (const char *digit = digits; digit != converted.ptr; ++digit)
        out.push_back(static_cast<wchar_t>(*digit));
}

void append_position(std::wstring &out, long x, long y) {
    append_long(out, x);
    out.push_back(L',');
    append_long(out, y);
    out.push_back(L'|');
}

color_t sim_to_color_diff(double sim) {
    if (sim < 0.0 || sim > 1.0)
        sim = 1.0;

    const auto diff = static_cast<uchar>(std::ceil((1.0 - sim) * 255.0));
    color_t color_diff;
    color_diff.b = diff;
    color_diff.g = diff;
    color_diff.r = diff;
    return color_diff;
}

bool has_color_diff(const color_t &df) {
    return df.b != 0 || df.g != 0 || df.r != 0;
}

bool color_matches(const color_t &color, const color_df_t &expected, double sim) {
    const color_t df = has_color_diff(expected.df) ? expected.df : sim_to_color_diff(sim);
    return IN_RANGE(color, expected.color, df);
}

void apply_implicit_color_diff(std::vector<color_df_t> &colors, double sim) {
    const color_t implicit_df = sim_to_color_diff(sim);
    for (auto &it : colors) {
        if (!has_color_diff(it.df))
            it.df = implicit_df;
    }
}

std::vector<color_df_t> prepared_color_dfs(const std::vector<color_df_t> &colors, double sim) {
    std::vector<color_df_t> prepared = colors;
    apply_implicit_color_diff(prepared, sim);
    return prepared;
}

std::vector<pt_cr_df_t> prepared_point_color_dfs(const std::vector<pt_cr_df_t> &points, double sim) {
    std::vector<pt_cr_df_t> prepared = points;
    for (auto &it : prepared)
        apply_implicit_color_diff(it.crdfs, sim);
    return prepared;
}

bool color_matches_prepared(const color_t &color, const color_df_t &expected) {
    return IN_RANGE(color, expected.color, expected.df);
}

bool any_color_matches_prepared(const color_t &color, const std::vector<color_df_t> &colors) {
    for (const auto &it : colors) {
        if (color_matches_prepared(color, it))
            return true;
    }
    return false;
}

// ---- SSE2 颜色范围比较（2026-12-11 opt2，找色/颜色计数用）----
// 单条颜色描述时，逐像素调 color_matches_prepared 是"每像素一次函数调用 + 4 次
// 分支比较"，1600x900 = 144 万像素时开销主要体现在这里。改成一个 128 位寄存器一次
// 处理 4 个 BGRA 像素。
// 逐字节等价性证明：IN_RANGE 判据是 (int)|lhs.c - rhs.c| <= df.c（uchar 提升成 int，
// 差值 <= 255 恰好落在 uchar 内），而 SSE2 的 subs_epu8 是"饱和无符号减"，
// max(a-b,0) | max(b-a,0) 逐字节就等于 |a-b|；再 subs_epu8(diff, df) == 0
// 等价于 diff <= df。alpha 通道在 IN_RANGE 里不参与判据，这里把 df.alpha 置 0xFF
// 让它恒通过，因此结果与标量版本逐位相同。
static inline __m128i color_range_mask(__m128i px, __m128i vcolor, __m128i vdf) {
    const __m128i d1 = _mm_subs_epu8(px, vcolor);
    const __m128i d2 = _mm_subs_epu8(vcolor, px);
    const __m128i diff = _mm_or_si128(d1, d2);                 // |px - color|（逐字节）
    const __m128i over = _mm_subs_epu8(diff, vdf);             // 超出偏色的量
    return _mm_cmpeq_epi8(over, _mm_setzero_si128());           // 0xFF = 该字节在范围内
}

// 一次比较 4 个像素，返回 4 位掩码（bit k = 第 k 个像素三通道全部命中）。
// 2026-12-13 试过改成整数位折叠（b & b>>1 & b>>2 & b>>3 再压缩），实测反而更慢：
// find_color 全 miss +15~20%、GetColorNum +15~21%（同进程 A/B 交替，7 轮）。
// 串行依赖链比原来 4 次独立移位迭代的 ILP 差，故保留原写法。
static inline int color_range_mask4(const unsigned int *p, __m128i vcolor, __m128i vdf) {
    const __m128i px = _mm_loadu_si128(reinterpret_cast<const __m128i *>(p));
    const __m128i m = color_range_mask(px, vcolor, vdf);
    const int bits = _mm_movemask_epi8(m);                     // 每像素 4 位，全 1 才算命中
    int out = 0;
    for (int k = 0; k < 4; ++k) {
        if (((bits >> (k * 4)) & 0xF) == 0xF)
            out |= 1 << k;
    }
    return out;
}

namespace {
// 把一条颜色描述转成 SSE2 用的广播常量；alpha 偏色补 0xFF 使该通道恒通过。
struct simd_color_df {
    __m128i color;
    __m128i df;
    color_t scalar_color; // 尾部/标量兜底用的原始值（语义与标量版完全一致）
    color_t scalar_df;
    explicit simd_color_df(const color_df_t &e) : scalar_color(e.color), scalar_df(e.df) {
        color_t c = e.color;
        color_t d = e.df;
        c.alpha = 0;
        d.alpha = 0xFF;
        color = _mm_set1_epi32(static_cast<int>(color2uint(c)));
        df = _mm_set1_epi32(static_cast<int>(color2uint(d)));
    }
};
} // namespace

struct ocr_text_span_t {
    size_t begin = 0;
    size_t end = 0;
    point_t point;
};

// 把 OCR 命中块按"阅读顺序"展开成有序列表:
// 先按字符包围盒的纵向重叠聚类成行(替代旧的 y/row_height 量化分行,见 point_t::row_height),
// 行内再按 x 升序。Ocr/OcrEx/FindStr/FindStrEx 的拼接顺序一律以本函数为准,
// 不再依赖 std::map 的 key 序(量化分行会把同一视觉行拆成多个逻辑行)。
std::vector<std::pair<point_t, ocr_rec_t>> ocr_items_in_reading_order(const std::map<point_t, ocr_rec_t> &ps) {
    std::vector<std::pair<point_t, ocr_rec_t>> items(ps.begin(), ps.end());
    if (items.size() <= 1)
        return items;

    std::sort(items.begin(), items.end(), [](const auto &a, const auto &b) {
        const int ay = a.second.left_top.y, by = b.second.left_top.y;
        return ay != by ? ay < by : a.first.x < b.first.x;
    });

    // 行聚类:上边缘落在当前行下边缘之内(包围盒纵向重叠 ≥1px)即并入,
    // 行下边缘取成员最大值——同一视觉行内字形高度/上下错位(如 "]" 与数字)因此不会断行。
    struct line_t {
        int bottom = 0;
        std::vector<size_t> idx;
    };
    std::vector<line_t> lines;
    for (size_t i = 0; i < items.size(); ++i) {
        const int top = items[i].second.left_top.y;
        int bottom = items[i].second.right_bottom.y;
        if (bottom <= top)
            bottom = top + 1; // 退化包围盒按 1px 高处理
        if (!lines.empty() && top < lines.back().bottom) {
            lines.back().idx.push_back(i);
            if (bottom > lines.back().bottom)
                lines.back().bottom = bottom;
        } else {
            line_t ln;
            ln.bottom = bottom;
            ln.idx.push_back(i);
            lines.push_back(std::move(ln));
        }
    }

    std::vector<std::pair<point_t, ocr_rec_t>> out;
    out.reserve(items.size());
    for (auto &ln : lines) {
        std::sort(ln.idx.begin(), ln.idx.end(), [&items](size_t a, size_t b) {
            return items[a].first.x < items[b].first.x;
        });
        for (const size_t i : ln.idx)
            out.push_back(std::move(items[i]));
    }
    return out;
}

std::wstring build_ocr_text_spans(const std::map<point_t, ocr_rec_t> &ps, std::vector<ocr_text_span_t> &spans) {
    spans.clear();
    std::wstring text;

    for (const auto &it : ocr_items_in_reading_order(ps)) {
        if (it.second.text.empty())
            continue;

        ocr_text_span_t span;
        span.begin = text.size();
        text.append(it.second.text);
        span.end = text.size();
        span.point = it.first;
        spans.push_back(span);
    }

    return text;
}

const ocr_text_span_t *find_ocr_text_span(const std::vector<ocr_text_span_t> &spans, size_t index) {
    for (const auto &span : spans) {
        if (span.begin <= index && index < span.end)
            return &span;
    }
    return nullptr;
}

size_t default_thread_count() {
    const size_t count = std::thread::hardware_concurrency();
    return count == 0 ? 1 : count;
}

size_t scan_block_count(const rect_t &range, bool split_by_y, size_t thread_count) {
    const int span = split_by_y ? range.height() : range.width();
    if (span <= 1 || thread_count <= 1)
        return 1;
    return thread_count < static_cast<size_t>(span) ? thread_count : static_cast<size_t>(span);
}

} // namespace

// 这里的透明图沿用旧规则：四角同色时，把角点色当背景，只匹配剩下的前景点。
int check_transparent(Image *img) {
    if (img->width < 2 || img->height < 2)
        return 0;
    uint c0 = *img->begin();
    bool x = c0 == img->at<uint>(0, img->width - 1) && c0 == img->at<uint>(img->height - 1, 0) &&
             c0 == img->at<uint>(img->height - 1, img->width - 1);
    if (!x)
        return 0;

    int ct = 0;
    for (auto it : *img)
        if (it == c0)
            ++ct;
    int total = img->height * img->width;
    return total * 0.5 <= ct && ct < total ? ct : 0;
}

void get_match_points(const Image &img, vector<uint> &points, int transparent_count) {
    points.clear();
    const int foreground_count = img.width * img.height - transparent_count;
    if (foreground_count > 0)
        points.reserve(static_cast<size_t>(foreground_count));
    uint cbk = *img.begin();
    for (int i = 0; i < img.height; ++i) {
        for (int j = 0; j < img.width; ++j)
            if (cbk != img.at<uint>(i, j))
                points.push_back((i << 16) | j);
    }
}

void build_pic_match_template(Image &img, PicMatchTemplate &match) {
    match.image = &img;
    match.transparent_count = check_transparent(&img);
    match.gray_norm = 0;
    match.transparent_points.clear();
    match.gray.clear();
    if (match.transparent_count) {
        get_match_points(img, match.transparent_points, match.transparent_count);
        return;
    }

    match.gray.fromImage4(img);
    match.gray_norm = sum(match.gray.begin(), match.gray.end());
}

ImageSearchAlgorithms::ImageSearchAlgorithms() : m_threadPool(default_thread_count()) {
    _x1 = _y1 = 0;
    _dx = _dy = 0;
}

ImageSearchAlgorithms::~ImageSearchAlgorithms() {
}

void ImageSearchAlgorithms::set_offset(int x1, int y1) {
    _x1 = x1;
    _y1 = y1;
}

long ImageSearchAlgorithms::GetPixel(long x, long y, color_t &cr) {
    const int local_x = static_cast<int>(x) - _x1 - _dx;
    const int local_y = static_cast<int>(y) - _y1 - _dy;
    if (!is_valid(local_x, local_y))
        return 0;

    cr = _src.at<color_t>(local_y, local_x);
    return 1;
}

long ImageSearchAlgorithms::CmpColor(color_t color, std::vector<color_df_t> &colors, double sim) {
    for (auto &it : colors) {
        if (color_matches(color, it, sim))
            return 1;
    }

    return 0;
}
static int normalize_dir(int dir) {
    return dir >= 0 && dir <= 8 ? dir : 0;
}

static long long center_distance2(const point_t &p, const rect_t &range) {
    const long long center2x = static_cast<long long>(range.x1) + range.x2 - 1;
    const long long center2y = static_cast<long long>(range.y1) + range.y2 - 1;
    const long long dx = static_cast<long long>(p.x) * 2 - center2x;
    const long long dy = static_cast<long long>(p.y) * 2 - center2y;
    return dx * dx + dy * dy;
}

static long long center_distance2(int x, int y, const rect_t &range) {
    const long long center2x = static_cast<long long>(range.x1) + range.x2 - 1;
    const long long center2y = static_cast<long long>(range.y1) + range.y2 - 1;
    const long long dx = static_cast<long long>(x) * 2 - center2x;
    const long long dy = static_cast<long long>(y) * 2 - center2y;
    return dx * dx + dy * dy;
}

struct CenterRowScan {
    CenterRowScan(int row, int begin_x, int end_x, const rect_t &range)
        : y(row), x1(begin_x), x2(end_x), center2x(static_cast<long long>(range.x1) + range.x2 - 1) {
        left = static_cast<int>(center2x / 2);
        right = left + 1;
        if (left >= x2)
            left = x2 - 1;
        if (right < x1)
            right = x1;
    }

    bool next(int &x) {
        while ((left >= x1 && left < x2) || (right >= x1 && right < x2)) {
            const bool has_left = left >= x1 && left < x2;
            const bool has_right = right >= x1 && right < x2;
            if (has_left && has_right) {
                const long long left_dx = static_cast<long long>(left) * 2 - center2x;
                const long long right_dx = static_cast<long long>(right) * 2 - center2x;
                if (left_dx * left_dx <= right_dx * right_dx) {
                    x = left--;
                    return true;
                }
                x = right++;
                return true;
            }
            if (has_left) {
                x = left--;
                return true;
            }
            x = right++;
            return true;
        }
        return false;
    }

    int y;
    int x1;
    int x2;
    long long center2x;
    int left;
    int right;
};

struct CenterScanNode {
    long long distance = 0;
    int y = 0;
    int x = 0;
    size_t row_index = 0;
};

struct CenterScanNodeGreater {
    bool operator()(const CenterScanNode &lhs, const CenterScanNode &rhs) const {
        if (lhs.distance != rhs.distance)
            return lhs.distance > rhs.distance;
        if (lhs.y != rhs.y)
            return lhs.y > rhs.y;
        return lhs.x > rhs.x;
    }
};

template <typename Fn> static bool for_each_center_scan_point(const rect_t &scan_range, const rect_t &order_range, Fn fn) {
    std::vector<CenterRowScan> rows;
    rows.reserve(static_cast<size_t>(scan_range.height()));
    std::priority_queue<CenterScanNode, std::vector<CenterScanNode>, CenterScanNodeGreater> queue;

    for (int y = scan_range.y1; y < scan_range.y2; ++y) {
        rows.emplace_back(y, scan_range.x1, scan_range.x2, order_range);
        int x = 0;
        if (rows.back().next(x)) {
            queue.push({center_distance2(x, y, order_range), y, x, rows.size() - 1});
        }
    }

    while (!queue.empty()) {
        const CenterScanNode node = queue.top();
        queue.pop();
        if (fn(node.x, node.y))
            return true;

        int x = 0;
        if (rows[node.row_index].next(x))
            queue.push({center_distance2(x, node.y, order_range), node.y, x, node.row_index});
    }

    return false;
}

static bool point_precedes_in_dir(const point_t &lhs, const point_t &rhs, int dir, const rect_t &range) {
    if (rhs.x == -1 || rhs.y == -1)
        return true;

    dir = normalize_dir(dir);
    if (dir == 0)
        return lhs.y < rhs.y || (lhs.y == rhs.y && lhs.x < rhs.x);
    if (dir == 1)
        return lhs.y > rhs.y || (lhs.y == rhs.y && lhs.x < rhs.x);
    if (dir == 2)
        return lhs.y < rhs.y || (lhs.y == rhs.y && lhs.x > rhs.x);
    if (dir == 3)
        return lhs.y > rhs.y || (lhs.y == rhs.y && lhs.x > rhs.x);
    if (dir == 4) {
        const long long lhs_dist = center_distance2(lhs, range);
        const long long rhs_dist = center_distance2(rhs, range);
        if (lhs_dist != rhs_dist)
            return lhs_dist < rhs_dist;
        return lhs.y < rhs.y || (lhs.y == rhs.y && lhs.x < rhs.x);
    }
    if (dir == 5)
        return lhs.x < rhs.x || (lhs.x == rhs.x && lhs.y < rhs.y);
    if (dir == 6)
        return lhs.x > rhs.x || (lhs.x == rhs.x && lhs.y < rhs.y);
    if (dir == 7)
        return lhs.x < rhs.x || (lhs.x == rhs.x && lhs.y > rhs.y);

    return lhs.x > rhs.x || (lhs.x == rhs.x && lhs.y > rhs.y);
}

template <typename Fn> static bool for_each_scan_point(const rect_t &scan_range, int dir, const rect_t &order_range, Fn fn) {
    if (!scan_range.valid())
        return false;

    dir = normalize_dir(dir);
    if (dir == 0) {
        for (int y = scan_range.y1; y < scan_range.y2; ++y)
            for (int x = scan_range.x1; x < scan_range.x2; ++x)
                if (fn(x, y))
                    return true;
    } else if (dir == 1) {
        for (int y = scan_range.y2 - 1; y >= scan_range.y1; --y)
            for (int x = scan_range.x1; x < scan_range.x2; ++x)
                if (fn(x, y))
                    return true;
    } else if (dir == 2) {
        for (int y = scan_range.y1; y < scan_range.y2; ++y)
            for (int x = scan_range.x2 - 1; x >= scan_range.x1; --x)
                if (fn(x, y))
                    return true;
    } else if (dir == 3) {
        for (int y = scan_range.y2 - 1; y >= scan_range.y1; --y)
            for (int x = scan_range.x2 - 1; x >= scan_range.x1; --x)
                if (fn(x, y))
                    return true;
    } else if (dir == 4) {
        // 中心扫描按距离、y、x 顺序直接生成，避免为大区域分配并排序所有坐标。
        return for_each_center_scan_point(scan_range, order_range, fn);
    } else if (dir == 5) {
        for (int x = scan_range.x1; x < scan_range.x2; ++x)
            for (int y = scan_range.y1; y < scan_range.y2; ++y)
                if (fn(x, y))
                    return true;
    } else if (dir == 6) {
        for (int x = scan_range.x2 - 1; x >= scan_range.x1; --x)
            for (int y = scan_range.y1; y < scan_range.y2; ++y)
                if (fn(x, y))
                    return true;
    } else if (dir == 7) {
        for (int x = scan_range.x1; x < scan_range.x2; ++x)
            for (int y = scan_range.y2 - 1; y >= scan_range.y1; --y)
                if (fn(x, y))
                    return true;
    } else {
        for (int x = scan_range.x2 - 1; x >= scan_range.x1; --x)
            for (int y = scan_range.y2 - 1; y >= scan_range.y1; --y)
                if (fn(x, y))
                    return true;
    }

    return false;
}

template <typename Fn> static bool for_each_scan_point(const rect_t &scan_range, int dir, Fn fn) {
    return for_each_scan_point(scan_range, dir, scan_range, fn);
}

static bool point_desc_precedes_in_dir(const point_desc_t &lhs, const point_desc_t &rhs, int dir, const rect_t &range) {
    if (lhs.pos == rhs.pos)
        return lhs.id < rhs.id;

    return point_precedes_in_dir(lhs.pos, rhs.pos, dir, range);
}

static long sort_and_limit_point_desc(vpoint_desc_t &vpd, long dir, size_t max_count, const rect_t &range) {
    std::stable_sort(vpd.begin(), vpd.end(), [dir, range](const point_desc_t &lhs, const point_desc_t &rhs) {
        return point_desc_precedes_in_dir(lhs, rhs, dir, range);
    });
    if (vpd.size() > max_count)
        vpd.resize(max_count);
    return static_cast<long>(vpd.size());
}

long ImageSearchAlgorithms::FindColor(vector<color_df_t> &colors, double sim, int dir, long &x, long &y) {
    const auto prepared_colors = prepared_color_dfs(colors, sim);
    rect_t range(0, 0, _src.width, _src.height);
    // 按扫描方向优先返回最靠前的坐标；同一点再按颜色列表顺序匹配。
    // SSE2 快路径：dir=0..3 都是"按行扫"，相邻 4 个像素在内存里连续，一次判完；
    // dir=5..8 是"按列扫"（内层是 i，像素不连续）、dir=4 是中心扩散，一律走标量。
    const int ndir = normalize_dir(dir);
    // 2026-12-13：dir=1/2/3 纳入快路径。此前只放行 dir=0，原因是块内固定"取最低命中位"，
    // 对 x 递减的 dir=2/3 会先返回块内右侧像素，与标量扫描序相反。现在按 ndir 分别决定
    // 行序、行内序与块内展开方向（x 升取最低位、x 降取最高位），逐点顺序与
    // for_each_scan_point 完全一致（由 ImageColorTest.FindColorHonorsAllDirections 钉住 dir=0..8）。
    const bool row_major = (ndir <= 3);
    const int nc = static_cast<int>(prepared_colors.size());
    if (row_major && nc > 0 && nc <= 8) {
        std::vector<simd_color_df> sv;
        sv.reserve(nc);
        for (const auto &it : prepared_colors)
            sv.emplace_back(it);
        const bool y_asc = (ndir == 0 || ndir == 2); // 行序：0/2 由上到下，1/3 由下到上
        const bool x_asc = (ndir == 0 || ndir == 1); // 行内序：0/1 左→右，2/3 右→左
        // x 升/降分成两个循环体（编译期特化）：dir=0 是最常用方向，任何多出来的
        // 运行期条件都会让它比原来的专用循环慢（实测重构合并版 +8~25%）。
        for (int i = y_asc ? 0 : _src.height - 1;
             y_asc ? i < _src.height : i >= 0;
             y_asc ? ++i : --i) {
            const unsigned int *row = _src.ptr<unsigned int>(i);
            const int w = _src.width;
            if (x_asc) {
                int j = 0;
                for (; j + 4 <= w; j += 4) {
                    int any = 0;
                    for (const auto &it : sv)
                        any |= color_range_mask4(row + j, it.color, it.df);
                    if (!any)
                        continue;
                    int k = 0; // 取最低命中位 = 块内最靠左
                    while (!((any >> k) & 1))
                        ++k;
                    x = j + k + _x1 + _dx;
                    y = i + _y1 + _dy;
                    return 1;
                }
                for (int k = j; k < w; ++k) // 行尾不足 4 像素，按扫描序标量补扫
                    for (const auto &it : sv) {
                        const color_t &px = reinterpret_cast<const color_t *>(row)[k];
                        if (IN_RANGE(px, it.scalar_color, it.scalar_df)) {
                            x = k + _x1 + _dx;
                            y = i + _y1 + _dy;
                            return 1;
                        }
                    }
            } else {
                int j = w - 1;
                for (; j >= 3; j -= 4) {
                    const int base = j - 3; // 块首（最小 x），块内扫描序是 base+3 → base
                    int any = 0;
                    for (const auto &it : sv)
                        any |= color_range_mask4(row + base, it.color, it.df);
                    if (!any)
                        continue;
                    int k = 3; // 取最高命中位 = 块内最靠右
                    while (!((any >> k) & 1))
                        --k;
                    x = base + k + _x1 + _dx;
                    y = i + _y1 + _dy;
                    return 1;
                }
                for (int k = j; k >= 0; --k) // 行首不足 4 像素，按扫描序标量补扫
                    for (const auto &it : sv) {
                        const color_t &px = reinterpret_cast<const color_t *>(row)[k];
                        if (IN_RANGE(px, it.scalar_color, it.scalar_df)) {
                            x = k + _x1 + _dx;
                            y = i + _y1 + _dy;
                            return 1;
                        }
                    }
            }
        }
        x = y = -1;
        return 0;
    }
    if (for_each_scan_point(range, dir, [&](int j, int i) {
            for (const auto &it : prepared_colors) {
                if (color_matches_prepared(_src.at<color_t>(i, j), it)) {
                    x = j + _x1 + _dx;
                    y = i + _y1 + _dy;
                    return true;
                }
            }
            return false;
        })) {
        return 1;
    }

    x = y = -1;
    return 0;
}

long ImageSearchAlgorithms::FindColorEx(vector<color_df_t> &colors, double sim, int dir, std::wstring &retstr) {
    retstr.clear();
    retstr.reserve(static_cast<size_t>(_max_return_obj_ct + 1) * 16);
    const auto prepared_colors = prepared_color_dfs(colors, sim);
    int find_ct = 0;
    rect_t range(0, 0, _src.width, _src.height);

    // SSE2 快路径：同 FindColor 的 row-major 分支，但收集全部命中。
    const int ndir = normalize_dir(dir);
    // 2026-12-11 修正：只对 dir=0（行升序、列升序）启用 4 像素快路径。
    // dir=1/2/3 是反向行/列序，4 像素块的内部顺序与标量逐点顺序不一致，
    // 会改变「最靠前命中点」的返回值（ImageColorTest.FindColorHonorsAllDirections 回归），
    // dir=4 中心扩散、5..8 列优先同理。这些方向一律走下面的标量扫描。
    const bool row_major = (ndir == 0);
    const int nc = static_cast<int>(prepared_colors.size());
    if (row_major && nc > 0 && nc <= 8) {
        std::vector<simd_color_df> sv;
        sv.reserve(nc);
        for (const auto &it : prepared_colors)
            sv.emplace_back(it);
        for (int i = (ndir == 0 || ndir == 2) ? 0 : _src.height - 1;
             (ndir == 0 || ndir == 2) ? i < _src.height : i >= 0;
             (ndir == 0 || ndir == 2) ? ++i : --i) {
            const unsigned int *row = _src.ptr<unsigned int>(i);
            const int w = _src.width;
            for (int j = (ndir == 0 || ndir == 2) ? 0 : w - 1;
                 (ndir == 0 || ndir == 2) ? j < w : j >= 0;
                 (ndir == 0 || ndir == 2) ? j += 4 : j -= 4) {
                if ((ndir == 0 || ndir == 2) && j + 4 > w) {
                    for (int k = j; k < w; ++k) {
                        for (const auto &it : sv) {
                            const color_t &px = reinterpret_cast<const color_t *>(row)[k];
                            if (IN_RANGE(px, it.scalar_color, it.scalar_df)) {
                                if (find_ct >= _max_return_obj_ct) {
                                    if (!retstr.empty() && retstr.back() == L'|')
                                        retstr.pop_back();
                                    return find_ct;
                                }
                                retstr += std::to_wstring(k + _x1 + _dx) + L"," + std::to_wstring(i + _y1 + _dy) + L"|";
                                ++find_ct;
                                break;
                            }
                        }
                    }
                    break;
                }
                // 与 FindColor 同构：先一次求出 4 个像素的命中掩码，全不命中就整块跳过；
                // 掩码非零才按 k=0..3 顺序展开。展开顺序与逐像素标量版逐位相同，
                // 每个像素只记一次（首个命中色），所以输出串不受影响。
                int any = 0;
                for (const auto &it : sv)
                    any |= color_range_mask4(row + j, it.color, it.df);
                if (!any)
                    continue;
                for (int k = 0; k < 4; ++k) {
                    if (!((any >> k) & 1))
                        continue;
                    if (find_ct >= _max_return_obj_ct) {
                        if (!retstr.empty() && retstr.back() == L'|')
                            retstr.pop_back();
                        return find_ct;
                    }
                    retstr += std::to_wstring(j + k + _x1 + _dx) + L"," + std::to_wstring(i + _y1 + _dy) + L"|";
                    ++find_ct;
                }
            }
        }
        if (!retstr.empty() && retstr.back() == L'|')
            retstr.pop_back();
        return find_ct;
    }

    for_each_scan_point(range, dir, [&](int j, int i) {
        for (const auto &it : prepared_colors) { // 对每个颜色描述
            if (color_matches_prepared(_src.at<color_t>(i, j), it)) {
                if (find_ct >= _max_return_obj_ct) // 已达上限：不再收集，立即停止
                    return true;
                retstr += std::to_wstring(j + _x1 + _dx) + L"," + std::to_wstring(i + _y1 + _dy);
                retstr += L"|";
                ++find_ct;
                if (find_ct >= _max_return_obj_ct)
                    return true; // 集满立即停止，避免多扫
                break;           // 该像素按首个命中色计一次
            }
        }
        return false;
    });
    if (!retstr.empty() && retstr.back() == L'|')
        retstr.pop_back();
    return find_ct;
}

long ImageSearchAlgorithms::FindColorNum(vector<color_df_t> &colors, double sim) {
    const auto prepared_colors = prepared_color_dfs(colors, sim);
    long long find_ct = 0; // 64 位计数，不再依赖 INT_MAX 提前截断
    // SSE2 快路径（2026-12-11 opt2）：内层 j 循环一次 4 像素，用 _mm_movemask_epi8
    // 的位掩码提取命中位置。1600x900 = 144 万像素，4 像素/次 → 36 万次迭代，
    // 每次 1 次 SSE2 比较 + 1 次 movemask + 1 次 popcount，比逐像素 IN_RANGE 快 ~3×。
    const int nc = static_cast<int>(prepared_colors.size());
    if (nc > 0 && nc <= 8) {
        std::vector<simd_color_df> sv;
        sv.reserve(nc);
        for (const auto &it : prepared_colors)
            sv.emplace_back(it);
        for (int i = 0; i < _src.height && find_ct < INT_MAX; ++i) {
            const unsigned int *row = _src.ptr<unsigned int>(i);
            const int w = _src.width;
            int j = 0;
            for (; j + 4 <= w; j += 4) {
                int any = 0;
                for (const auto &it : sv) {
                    int m = color_range_mask4(row + j, it.color, it.df);
                    any |= m;
                }
                if (any) {
                    // 每个 bit 对应一个像素
                    for (int k = 0; k < 4; ++k) {
                        if ((any >> k) & 1)
                            ++find_ct;
                    }
                }
            }
            // 尾部标量
            for (; j < w; ++j) {
                for (const auto &it : sv) {
                    const color_t &px = reinterpret_cast<const color_t *>(row)[j];
                    if (IN_RANGE(px, it.scalar_color, it.scalar_df)) {
                        ++find_ct;
                        break;
                    }
                }
            }
        }
        return static_cast<long>(find_ct);
    }
    for (int i = 0; i < _src.height && find_ct < INT_MAX; ++i) {
        auto p = _src.ptr<color_t>(i);
        for (int j = 0; j < _src.width; ++j) {
            for (const auto &it : prepared_colors) { // 对每个颜色描述
                if (color_matches_prepared(*p, it)) {
                    ++find_ct;
                    break;
                }
            }
            p++;
        }
    }
    return static_cast<long>(find_ct);
}

long ImageSearchAlgorithms::FindMultiColor(std::vector<color_df_t> &first_color, std::vector<pt_cr_df_t> &offset_color, double sim,
                               long dir, long &x, long &y) {
    const auto prepared_first_color = prepared_color_dfs(first_color, sim);
    const auto prepared_offset_color = prepared_point_color_dfs(offset_color, sim);
    int max_err_ct = static_cast<int>(offset_color.size() * (1. - sim));
    rect_t range(0, 0, _src.width, _src.height);
    if (for_each_scan_point(range, dir, [&](int j, int i) {
            // step 1. find first color
            for (const auto &it : prepared_first_color) { // 对每个颜色描述
                if (!color_matches_prepared(_src.at<color_t>(i, j), it))
                    continue;

                // 匹配其他坐标
                int err_ct = 0;
                for (const auto &off_cr : prepared_offset_color) {
                    int ptX = j + off_cr.x;
                    int ptY = i + off_cr.y;
                    if (ptX >= 0 && ptX < _src.width && ptY >= 0 && ptY < _src.height) {
                        color_t currentColor = _src.at<color_t>(ptY, ptX);
                        if (!any_color_matches_prepared(currentColor, off_cr.crdfs))
                            ++err_ct;
                    } else {
                        ++err_ct;
                    }
                    if (err_ct > max_err_ct)
                        break;
                }
                if (err_ct <= max_err_ct) {
                    x = j + _x1 + _dx;
                    y = i + _y1 + _dy;
                    return true;
                }
            }
            return false;
        })) {
        return 1;
    }

    x = y = -1;
    return 0;
}

long ImageSearchAlgorithms::FindMultiColorEx(std::vector<color_df_t> &first_color, std::vector<pt_cr_df_t> &offset_color,
                                 double sim, long dir, std::wstring &retstr) {
    retstr.clear();
    retstr.reserve(static_cast<size_t>(_max_return_obj_ct + 1) * 16);
    const auto prepared_first_color = prepared_color_dfs(first_color, sim);
    const auto prepared_offset_color = prepared_point_color_dfs(offset_color, sim);
    int max_err_ct = static_cast<int>(offset_color.size() * (1. - sim));
    int find_ct = 0;
    rect_t range(0, 0, _src.width, _src.height);

    for_each_scan_point(range, dir, [&](int j, int i) {
        // step 1. find first color
        for (const auto &it : prepared_first_color) { // 对每个颜色描述
            if (!color_matches_prepared(_src.at<color_t>(i, j), it))
                continue;

            // 匹配其他坐标
            int err_ct = 0;
            for (const auto &off_cr : prepared_offset_color) {
                int ptX = j + off_cr.x;
                int ptY = i + off_cr.y;
                if (ptX >= 0 && ptX < _src.width && ptY >= 0 && ptY < _src.height) {
                    color_t currentColor = _src.at<color_t>(ptY, ptX);
                    if (!any_color_matches_prepared(currentColor, off_cr.crdfs))
                        ++err_ct;
                } else {
                    ++err_ct;
                }
                if (err_ct > max_err_ct)
                    break;
            }
            if (err_ct <= max_err_ct) {
                if (find_ct >= _max_return_obj_ct) // 已达上限：不再收集，立即停止
                    return true;
                retstr += to_wstring(j + _x1 + _dx) + L"," + to_wstring(i + _y1 + _dy);
                retstr += L"|";
                ++find_ct;
                if (find_ct >= _max_return_obj_ct)
                    return true; // 集满立即停止，避免多扫
            }
        }
        return false;
    });
    if (!retstr.empty() && retstr.back() == L'|')
        retstr.pop_back();
    return find_ct;
}

namespace {
inline long real_match_gray_sad(const unsigned char *src_row, int src_stride, ImageBin *timg, int maxErr) {
    int err = 0;
    // 逐像素 SAD → SSE2 _mm_sad_epu8（每次算 16 个无符号字节的绝对差之和，结果落在两个 64 位半区）。
    // 灰度匹配里 err 是 |差| 的累加，正好对应 U8 的 SAD 语义，无需饱和/转换，数值逐位等价。
    // 行级早退语义保持不变（仍旧是"这一行累加完再看是否超限"）。
    const int tw = timg->width;
    const int tw16 = tw & ~15;
    for (int i = 0; i < timg->height; i++) {
        const unsigned char *p1 = src_row;
        src_row += src_stride;
        const unsigned char *p2 = timg->ptr(i);
        int j = 0;
        __m128i acc = _mm_setzero_si128();
        for (; j < tw16; j += 16) {
            const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i *>(p1 + j));
            const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i *>(p2 + j));
            acc = _mm_add_epi64(acc, _mm_sad_epu8(a, b));
        }
        // 收尾：横向把两个 64 位半区拼起来落到整数
        const __m128i hi = _mm_srli_si128(acc, 8);
        const __m128i sum64 = _mm_add_epi64(acc, hi);
        err += static_cast<int>(_mm_cvtsi128_si64(sum64));
        for (; j < tw; ++j)
            err += abs(static_cast<int>(p1[j]) - static_cast<int>(p2[j]));
        if (err > maxErr)
            return 0;
    }

    return 1;
}

struct GraySadTile {
    int x1;
    int y1;
    int x2;
    int y2;
    int gray_sum;
};

struct GraySadTiles {
    GraySadTile tiles[16]{};
    int count = 0;
};

inline int gray_rect_sum(ImageBin *timg, int x1, int y1, int x2, int y2) {
    int sum = 0;
    for (int y = y1; y < y2; ++y) {
        const unsigned char *row = timg->ptr(y);
        for (int x = x1; x < x2; ++x)
            sum += static_cast<int>(row[x]);
    }
    return sum;
}

inline GraySadTiles build_gray_sad_tiles(ImageBin *timg) {
    GraySadTiles result{};
    if (!timg || timg->width <= 0 || timg->height <= 0)
        return result;
    const long long area = static_cast<long long>(timg->width) * timg->height;
    if (area > (std::numeric_limits<int>::max)() / 255)
        return result;

    if (timg->width >= 2 && timg->height >= 2) {
        const int x_mid = timg->width / 2;
        const int y_mid = timg->height / 2;
        const int x1[2] = {0, x_mid};
        const int x2[2] = {x_mid, timg->width};
        const int y1[2] = {0, y_mid};
        const int y2[2] = {y_mid, timg->height};
        for (int tile_y = 0; tile_y < 2; ++tile_y) {
            for (int tile_x = 0; tile_x < 2; ++tile_x) {
                result.tiles[result.count++] = {x1[tile_x], y1[tile_y], x2[tile_x], y2[tile_y],
                                                gray_rect_sum(timg, x1[tile_x], y1[tile_y], x2[tile_x], y2[tile_y])};
            }
        }
    } else if (timg->width > 1) {
        const int mid = timg->width / 2;
        result.tiles[result.count++] = {0, 0, mid, timg->height, gray_rect_sum(timg, 0, 0, mid, timg->height)};
        result.tiles[result.count++] = {mid, 0, timg->width, timg->height,
                                        gray_rect_sum(timg, mid, 0, timg->width, timg->height)};
    } else if (timg->height > 1) {
        const int mid = timg->height / 2;
        result.tiles[result.count++] = {0, 0, timg->width, mid, gray_rect_sum(timg, 0, 0, timg->width, mid)};
        result.tiles[result.count++] = {0, mid, timg->width, timg->height,
                                        gray_rect_sum(timg, 0, mid, timg->width, timg->height)};
    } else {
        result.tiles[result.count++] = {0, 0, timg->width, timg->height,
                                        gray_rect_sum(timg, 0, 0, timg->width, timg->height)};
    }
    return result;
}

inline GraySadTiles build_gray_sad_tiles4x4(ImageBin *timg) {
    GraySadTiles result{};
    if (!timg || timg->width < 4 || timg->height < 4)
        return result;
    const long long area = static_cast<long long>(timg->width) * timg->height;
    if (area > (std::numeric_limits<int>::max)() / 255)
        return result;

    for (int tile_y = 0; tile_y < 4; ++tile_y) {
        const int y1 = static_cast<int>(static_cast<long long>(timg->height) * tile_y / 4);
        const int y2 = static_cast<int>(static_cast<long long>(timg->height) * (tile_y + 1) / 4);
        for (int tile_x = 0; tile_x < 4; ++tile_x) {
            const int x1 = static_cast<int>(static_cast<long long>(timg->width) * tile_x / 4);
            const int x2 = static_cast<int>(static_cast<long long>(timg->width) * (tile_x + 1) / 4);
            result.tiles[result.count++] = {x1, y1, x2, y2, gray_rect_sum(timg, x1, y1, x2, y2)};
        }
    }
    return result;
}

inline bool gray_sad_tile_lower_bound_exceeds(const int *sum_base, int sum_stride, int x, int y,
                                               const GraySadTiles &tiles, int maxErr) {
    long long lower_bound = 0;
    for (int index = 0; index < tiles.count; ++index) {
        const GraySadTile &tile = tiles.tiles[index];
        const size_t top = static_cast<size_t>(y + tile.y1) * static_cast<size_t>(sum_stride) +
                           static_cast<size_t>(x);
        const size_t bottom = static_cast<size_t>(y + tile.y2) * static_cast<size_t>(sum_stride) +
                              static_cast<size_t>(x);
        const int source_sum = sum_base[bottom + tile.x2] - sum_base[bottom + tile.x1] -
                               sum_base[top + tile.x2] + sum_base[top + tile.x1];
        const int tile_diff = source_sum >= tile.gray_sum ? source_sum - tile.gray_sum : tile.gray_sum - source_sum;
        lower_bound += tile_diff;
        if (lower_bound > maxErr)
            return true;
    }
    return false;
}

// 与 ImageSearchAlgorithms::region_sum 逐位相同的自由函数版本（供静态扫描助手在无 this 时使用）。
inline int region_sum_of(const int *sum_base, int sum_stride, int x, int y, int w, int h) {
    const int *row_lo = sum_base + static_cast<size_t>(y) * static_cast<size_t>(sum_stride);
    const int *row_hi = sum_base + static_cast<size_t>(y + h) * static_cast<size_t>(sum_stride);
    return row_hi[x + w] - row_hi[x] - row_lo[x + w] + row_lo[x];
}

// 灰度级联预筛扫描：一个扫描块内按 y 递增、x 递增（每 4 个位置一次 SSE2 整块下界）判定，
// 命中交给 on_match(j, i)，其返回 true 表示调用方要求立即停止本块。
// FindPicTh（首个命中即停）与 FindPicExTh（收集全部命中）共用同一份级联判据，
// 避免两处各写一遍、日后只改一处导致判定口径分叉。
struct GraySimdScan {
    ImageBin *gray;
    const Image *sum;
    ImageBin *tpl;
    int tpl_w;
    int tpl_h;
    int tpl_norm;
    double sim;
    double slack;
    int max_err;
    int min_sum;
    int max_sum;
    GraySadTiles coarse_tiles;
    GraySadTiles fine_tiles;
};

template <typename OnMatch> static void scan_block_gray_simd(const GraySimdScan &s, const rect_t &block, OnMatch on_match) {
    const int *sum_base = reinterpret_cast<const int *>(s.sum->pdata);
    const int sum_stride = s.sum->width;
    const __m128i vmin = _mm_set1_epi32(s.min_sum);
    const __m128i vmax = _mm_set1_epi32(s.max_sum);
    for (int i = block.y1; i < block.y2; ++i) {
        const int *sum_lo = sum_base + static_cast<size_t>(i) * static_cast<size_t>(sum_stride);
        const int *sum_hi = sum_lo + static_cast<size_t>(s.tpl_h) * static_cast<size_t>(sum_stride);
        int j = block.x1;
        for (; block.x2 - j >= 4; j += 4) {
            const __m128i r_hi = _mm_loadu_si128(reinterpret_cast<const __m128i *>(sum_hi + j + s.tpl_w));
            const __m128i l_hi = _mm_loadu_si128(reinterpret_cast<const __m128i *>(sum_hi + j));
            const __m128i r_lo = _mm_loadu_si128(reinterpret_cast<const __m128i *>(sum_lo + j + s.tpl_w));
            const __m128i l_lo = _mm_loadu_si128(reinterpret_cast<const __m128i *>(sum_lo + j));
            const __m128i region_sums = _mm_sub_epi32(_mm_sub_epi32(r_hi, l_hi), _mm_sub_epi32(r_lo, l_lo));
            const __m128i reject = _mm_or_si128(_mm_cmpgt_epi32(vmin, region_sums), _mm_cmpgt_epi32(region_sums, vmax));
            const int reject_mask = _mm_movemask_ps(_mm_castsi128_ps(reject));
            for (int k = 0; k < 4; ++k) {
                if (reject_mask & (1 << k))
                    continue;
                if (gray_sad_tile_lower_bound_exceeds(sum_base, sum_stride, j + k, i, s.coarse_tiles, s.max_err))
                    continue;
                // 细级重新起累加器，两级下界不叠加（同一批像素的界不能相加）。
                if (gray_sad_tile_lower_bound_exceeds(sum_base, sum_stride, j + k, i, s.fine_tiles, s.max_err))
                    continue;
                if (real_match_gray_sad(s.gray->ptr(i) + j + k, s.gray->width, s.tpl, s.max_err)) {
                    if (on_match(j + k, i))
                        return;
                }
            }
        }
        // 不足 4 个的尾部保留原来的标量判据（整块下界 + 精确 SAD），语义不变。
        for (; j < block.x2; ++j) {
            int region_sum = region_sum_of(sum_base, sum_stride, j, i, s.tpl_w, s.tpl_h);
            if ((double)abs(s.tpl_norm - region_sum) > s.slack)
                continue;
            if (real_match_gray_sad(s.gray->ptr(i) + j, s.gray->width, s.tpl, s.max_err)) {
                if (on_match(j, i))
                    return;
            }
        }
    }
}
} // namespace
long ImageSearchAlgorithms::FindPicTh(std::vector<PicMatchTemplate *> &pics, color_t dfcolor, double sim, long dir,
                                      long &x, long &y) {
    x = y = -1;
    ensure_gray_and_sum();
    std::vector<rect_t> blocks;
    // 将小循环放在最外面，提高处理速度
    for (size_t pic_id = 0; pic_id < pics.size(); ++pic_id) {
        auto match = pics[pic_id];
        if (!match || !match->image)
            continue;
        auto pic = match->image;
        const int use_ts_match = match->transparent_count;
        auto pgimg = &match->gray;
        rect_t matchRect(0, 0, _src.width, _src.height);
        matchRect.shrinkRect(pic->width, pic->height);
        if (!matchRect.valid())
            continue;
        const int max_err_ct = static_cast<int>((pic->height * pic->width - use_ts_match) * (1.0 - sim));
        // real_match 的灰度拒判常数只与模板和 sim 有关，提到扫描循环外（每模板算一次）。
        const double gray_reject_slack = static_cast<double>(match->gray_norm) * (1.0 - sim);
        const int gray_max_err = static_cast<int>((1.0 - sim) * match->gray_norm);
        // 与 FindPicExTh 同一套灰度级联预筛（整块 SSE2 下界 → 2x2 → 4x4 → 精确 SAD）。
        // 只看 dir==0（y↑ x↑）这一种扫描顺序：SIMD 按 x 递增每 4 个位置一组，只有该顺序下
        // "组内先命中者即扫描序最靠前者"，与标量路径的首个命中语义逐位一致；其余 dir 走原标量
        // 路径不变。透明色模板（trans_match）不适用，保持原路。
        const long long pic_src_area = static_cast<long long>(_gray.width) * _gray.height;
        const bool gray_sums_fit_int =
            pic_src_area <= (std::numeric_limits<int>::max)() / 255 && match->gray_norm >= 0;
        const bool use_gray_simd_prefilter =
            dir == 0 && !use_ts_match && gray_sums_fit_int && std::isfinite(gray_reject_slack) &&
            gray_reject_slack >= 0.0 &&
            gray_reject_slack <= static_cast<double>((std::numeric_limits<int>::max)());
        GraySimdScan gray_scan{};
        if (use_gray_simd_prefilter) {
            const int gray_floor_slack = static_cast<int>(std::floor(gray_reject_slack));
            const long long gray_min_sum64 = static_cast<long long>(match->gray_norm) - gray_floor_slack;
            const long long gray_max_sum64 = static_cast<long long>(match->gray_norm) + gray_floor_slack;
            gray_scan.gray = &_gray;
            gray_scan.sum = &_sum;
            gray_scan.tpl = pgimg;
            gray_scan.tpl_w = pic->width;
            gray_scan.tpl_h = pic->height;
            gray_scan.tpl_norm = match->gray_norm;
            gray_scan.sim = sim;
            gray_scan.slack = gray_reject_slack;
            gray_scan.max_err = gray_max_err;
            gray_scan.max_sum = static_cast<int>(
                (std::min<long long>)((std::numeric_limits<int>::max)(), gray_max_sum64));
            gray_scan.min_sum = static_cast<int>(
                (std::max<long long>)((std::numeric_limits<int>::min)(), gray_min_sum64));
            gray_scan.coarse_tiles = build_gray_sad_tiles(pgimg);
            gray_scan.fine_tiles = build_gray_sad_tiles4x4(pgimg);
        }
        const bool split_by_y = matchRect.width() > matchRect.height();
        const size_t block_count = scan_block_count(matchRect, split_by_y, m_threadPool.getThreadNum());
        matchRect.divideBlock(static_cast<int>(block_count), split_by_y, blocks);
        std::vector<std::future<point_t>> results;
        results.reserve(blocks.size());
        for (size_t i = 0; i < blocks.size(); ++i) {
            results.push_back(m_threadPool.enqueue(
                [this, dfcolor, dir, match, pgimg, matchRect, max_err_ct, gray_reject_slack,
                 gray_max_err, use_gray_simd_prefilter, gray_scan](rect_t block, Image *pic, int use_ts_match,
                                                                   double sim) {
                    point_t found(-1, -1);
                    if (use_gray_simd_prefilter) {
                        scan_block_gray_simd(gray_scan, block, [&](int j, int i) {
                            found = point_t(j + _x1 + _dx, i + _y1 + _dy);
                            return true;
                        });
                        if (found.x != -1)
                            return found;
                        return point_t(-1, -1);
                    }
                    for_each_scan_point(block, dir, matchRect, [&](int j, int i) {
                        int match_ret =
                            (use_ts_match ? trans_match<false>(j, i, pic, dfcolor, match->transparent_points, max_err_ct)
                                          : real_match(j, i, pgimg, match->gray_norm, sim, gray_reject_slack,
                                                       gray_max_err));
                        if (match_ret) {
                            found = point_t(j + _x1 + _dx, i + _y1 + _dy);
                            return true;
                        }
                        return false;
                    });
                    if (found.x != -1)
                        return found;
                    return point_t(-1, -1);
                },
                blocks[i], pic, use_ts_match, sim));
        }
        // wait all
        point_t best(-1, -1);
        rect_t globalMatchRect(matchRect.x1 + _x1 + _dx, matchRect.y1 + _y1 + _dy, matchRect.x2 + _x1 + _dx,
                               matchRect.y2 + _y1 + _dy);
        for (auto &&f : results) {
            point_t p = f.get();
            if (p.x != -1 && point_precedes_in_dir(p, best, dir, globalMatchRect))
                best = p;
        }
        if (best.x != -1) {
            x = best.x;
            y = best.y;
            return static_cast<long>(pic_id);
        }

    } // end for pics
    return -1;
}


long ImageSearchAlgorithms::FindPicExTh(std::vector<PicMatchTemplate *> &pics, color_t dfcolor, double sim, long dir,
                                        vpoint_desc_t &vpd) {
    vpd.clear();
    ensure_gray_and_sum();
    std::vector<rect_t> blocks;
    // 将小循环放在最外面，提高处理速度
    for (size_t pic_id = 0; pic_id < pics.size(); ++pic_id) {
        auto match = pics[pic_id];
        if (!match || !match->image)
            continue;
        auto pic = match->image;
        const int use_ts_match = match->transparent_count;
        auto pgimg = &match->gray;
        rect_t matchRect(0, 0, _src.width, _src.height);
        matchRect.shrinkRect(pic->width, pic->height);
        if (!matchRect.valid())
            continue;
        const int max_err_ct = static_cast<int>((pic->height * pic->width - use_ts_match) * (1.0 - sim));
        const double gray_reject_slack = static_cast<double>(match->gray_norm) * (1.0 - sim);
        const int gray_max_err = static_cast<int>((1.0 - sim) * match->gray_norm);
        // region_sum is integral, so abs(diff) > slack is exactly outside the inclusive
        // [gray_norm - floor(slack), gray_norm + floor(slack)] interval for finite slack >= 0.
        // Fall back to real_match for unusual values, preserving its existing floating-point check.
        const long long src_area = static_cast<long long>(_gray.width) * _gray.height;
        const bool gray_sums_fit_int =
            src_area <= (std::numeric_limits<int>::max)() / 255 && match->gray_norm >= 0;
        const bool use_gray_simd_prefilter =
            !use_ts_match && gray_sums_fit_int && std::isfinite(gray_reject_slack) && gray_reject_slack >= 0.0 &&
            gray_reject_slack <= static_cast<double>((std::numeric_limits<int>::max)());
        const GraySadTiles gray_sad_coarse_tiles =
            use_gray_simd_prefilter ? build_gray_sad_tiles(pgimg) : GraySadTiles{};
        const GraySadTiles gray_sad_fine_tiles =
            use_gray_simd_prefilter ? build_gray_sad_tiles4x4(pgimg) : GraySadTiles{};
        const int gray_floor_slack =
            use_gray_simd_prefilter ? static_cast<int>(std::floor(gray_reject_slack)) : 0;
        const long long gray_min_sum64 = static_cast<long long>(match->gray_norm) - gray_floor_slack;
        const long long gray_max_sum64 = static_cast<long long>(match->gray_norm) + gray_floor_slack;
        const int gray_min_sum = static_cast<int>(
            (std::max<long long>)((std::numeric_limits<int>::min)(), gray_min_sum64));
        const int gray_max_sum = static_cast<int>(
            (std::min<long long>)((std::numeric_limits<int>::max)(), gray_max_sum64));
        // 级联预筛的判据与 FindPicTh 共用 scan_block_gray_simd，这里只把参数装进结构体。
        GraySimdScan gray_scan{};
        if (use_gray_simd_prefilter) {
            gray_scan.gray = &_gray;
            gray_scan.sum = &_sum;
            gray_scan.tpl = pgimg;
            gray_scan.tpl_w = pic->width;
            gray_scan.tpl_h = pic->height;
            gray_scan.tpl_norm = match->gray_norm;
            gray_scan.sim = sim;
            gray_scan.slack = gray_reject_slack;
            gray_scan.max_err = gray_max_err;
            gray_scan.min_sum = gray_min_sum;
            gray_scan.max_sum = gray_max_sum;
            gray_scan.coarse_tiles = gray_sad_coarse_tiles;
            gray_scan.fine_tiles = gray_sad_fine_tiles;
        }
        const bool split_by_y = matchRect.width() > matchRect.height();
        const size_t block_count = scan_block_count(matchRect, split_by_y, m_threadPool.getThreadNum());
        matchRect.divideBlock(static_cast<int>(block_count), split_by_y, blocks);
        std::vector<std::future<vpoint_t>> results;
        results.reserve(blocks.size());
        for (size_t i = 0; i < blocks.size(); ++i) {
            results.push_back(m_threadPool.enqueue(
                [this, dfcolor, match, pgimg, max_err_ct, gray_reject_slack, gray_max_err, use_gray_simd_prefilter,
                 gray_scan](rect_t block, Image *pic, int use_ts_match, double sim) -> vpoint_t {
                    vpoint_t vp;
                    if (use_ts_match) {
                        for (int i = block.y1; i < block.y2; ++i) {
                            for (int j = block.x1; j < block.x2; ++j) {
                                if (trans_match<false>(j, i, pic, dfcolor, match->transparent_points, max_err_ct))
                                    vp.push_back(point_t(j + _x1 + _dx, i + _y1 + _dy));
                            }
                        }
                    } else if (use_gray_simd_prefilter) {
                        // 与 FindPicTh 同一份级联判据；这里收集全部命中，故回调恒返回 false。
                        scan_block_gray_simd(gray_scan, block, [&](int j, int i) {
                            vp.push_back(point_t(j + _x1 + _dx, i + _y1 + _dy));
                            return false;
                        });
                    } else {
                        for (int i = block.y1; i < block.y2; ++i) {
                            for (int j = block.x1; j < block.x2; ++j) {
                                if (real_match(j, i, pgimg, match->gray_norm, sim, gray_reject_slack, gray_max_err))
                                    vp.push_back(point_t(j + _x1 + _dx, i + _y1 + _dy));
                            }
                        }
                    }
                    return vp;
                },
                blocks[i], pic, use_ts_match, sim));
        }
        // wait all
        for (auto &&f : results) {
            vpoint_t vp = f.get();
            if (vp.size() > 0) {
                for (auto &p : vp) {
                    point_desc_t pd = {static_cast<int>(pic_id), p};
                    vpd.push_back(pd);
                }

                // return pic_id;
            }
        }
    }

    rect_t resultRange(_x1 + _dx, _y1 + _dy, _x1 + _dx + _src.width, _y1 + _dy + _src.height);
    return sort_and_limit_point_desc(vpd, dir, _max_return_obj_ct, resultRange);
}

namespace {

// 十进制追加到 wstring：与 std::to_wstring(int) 输出逐字相同（含负号；INT_MIN 经无符号取反
// 也不会溢出），但省掉 swprintf 的格式解析——一次全命中 1800 条的路径上这是主要开销。
inline void append_int(std::wstring &out, int v) {
    unsigned int u = static_cast<unsigned int>(v);
    if (v < 0) {
        out.push_back(L'-');
        u = 0u - u;
    }
    wchar_t buf[12];
    int n = 0;
    do {
        buf[n++] = static_cast<wchar_t>(L'0' + static_cast<int>(u % 10u));
        u /= 10u;
    } while (u);
    while (n > 0)
        out.push_back(buf[--n]);
}

// 找色块的内层扫描：窗口和 = 右下 + 左上 − 右上 − 左下。
// 原先是每个窗口调一次 region_sum（4 次 int 读取 + 3 次加减），1600x900 上 20x20 窗口
// 就有约 139 万个位置，每位置还重算一次行基址。这里把两行指针提到行循环外，并按 SSE2
// 一次处理 4 个相邻窗口（4 条 16 字节 unaligned load，两条减、一条比较、一条 movemask），
// 每行尾部不足 4 个窗口退回标量。
// 逐窗口判定与标量版逐位相同：整数加减、无浮点、无重排，比较仍是 `窗口和 >= count`。
// sink(j, i) 返回 false 表示停止扫描（命中数上限早停）。
template <typename Sink>
void scan_block_windows(const Image &sum, int img_w, int img_h, int bw, int bh, int count, Sink &&sink) {
    const int *base = reinterpret_cast<const int *>(sum.pdata);
    const int stride = sum.width;
    const int jmax = img_w - bw; // 含
    const __m128i vthr = _mm_set1_epi32(count - 1); // 调用方保证 count >= 1
    for (int i = 0; i <= img_h - bh; ++i) {
        const int *lo = base + static_cast<size_t>(i) * stride;
        const int *hi = base + static_cast<size_t>(i + bh) * stride;
        int j = 0;
        for (; j + 3 <= jmax; j += 4) {
            // 最远读到的列是 j+3+bw <= jmax+bw = img_w，恰是积分图最后一列，不越界。
            const __m128i r_hi = _mm_loadu_si128(reinterpret_cast<const __m128i *>(hi + j + bw));
            const __m128i l_hi = _mm_loadu_si128(reinterpret_cast<const __m128i *>(hi + j));
            const __m128i r_lo = _mm_loadu_si128(reinterpret_cast<const __m128i *>(lo + j + bw));
            const __m128i l_lo = _mm_loadu_si128(reinterpret_cast<const __m128i *>(lo + j));
            const __m128i v = _mm_sub_epi32(_mm_sub_epi32(r_hi, l_hi), _mm_sub_epi32(r_lo, l_lo));
            if (_mm_movemask_epi8(_mm_cmpgt_epi32(v, vthr))) {
                alignas(16) int vals[4];
                _mm_store_si128(reinterpret_cast<__m128i *>(vals), v);
                for (int k = 0; k < 4; ++k) {
                    if (vals[k] >= count && !sink(j + k, i))
                        return;
                }
            }
        }
        for (; j <= jmax; ++j) {
            if (hi[j + bw] - hi[j] - lo[j + bw] + lo[j] >= count && !sink(j, i))
                return;
        }
    }
}

} // namespace

long ImageSearchAlgorithms::FindColorBlock(long count, long height, long width, long &x, long &y) {
    x = y = -1;
    if (_binary.empty() || count <= 0 || height <= 0 || width <= 0 || height > _binary.height || width > _binary.width)
        return 0;
    // 窗口内最多 width*height 个命中像素，count 超过它不可能达标（原实现会白扫整个图像）。
    if (count > static_cast<long>(width) * static_cast<long>(height))
        return 0;

    record_sum(_binary);
    int hit_j = -1, hit_i = -1;
    // 2026-12-13：改用与 FindColorBlockEx 共用的积分图 SSE2 扫描（一次判 4 个相邻窗口）。
    // scan_block_windows 的遍历顺序就是「i 升序、j 升序」，且判据同为「窗口和 >= count」，
    // 所以"扫描序最靠前的窗口"与原裸 region_sum 版本一致；取到第一个即停。
    scan_block_windows(_sum, _binary.width, _binary.height, static_cast<int>(width),
                       static_cast<int>(height), static_cast<int>(count), [&](int j, int i) {
                           hit_j = j;
                           hit_i = i;
                           return false;
                       });
    if (hit_j < 0)
        return 0;
    x = hit_j + _x1 + _dx;
    y = hit_i + _y1 + _dy;
    return 1;
}

long ImageSearchAlgorithms::FindColorBlockEx(long count, long height, long width, std::wstring &retstr) {
    retstr.clear();
    if (_binary.empty() || count <= 0 || height <= 0 || width <= 0 || height > _binary.height || width > _binary.width)
        return 0;
    // 窗口内命中像素最多 width*height 个，count 超过它不可能有窗口达标（原实现必然全不命中）。
    // 顺手保证下面按 int 比较不溢出。
    if (count > static_cast<long>(width) * static_cast<long>(height) || _max_return_obj_ct <= 0)
        return 0;

    record_sum(_binary);
    int cnt = 0;
    const int maxn = static_cast<int>(_max_return_obj_ct);
    retstr.reserve(static_cast<size_t>(maxn) * 12);
    scan_block_windows(_sum, _binary.width, _binary.height, static_cast<int>(width), static_cast<int>(height),
                       static_cast<int>(count), [&](int j, int i) {
                           append_int(retstr, j + _x1 + _dx);
                           retstr.push_back(L',');
                           append_int(retstr, i + _y1 + _dy);
                           retstr.push_back(L'|');
                           return ++cnt < maxn; // 先判上限再收集，恰收 1800 条（与 FindColorEx 一致）
                       });
    if (cnt) {
        retstr.pop_back();
    }
    return cnt;
}

namespace {

// 并查集：重合滑动窗口聚类。窗口 [j,j+w)×[i,i+h)，相交即 |Δj|<w && |Δi|<h，
// 链式相交（A交B、B交C）同属一簇。
class window_cluster {
  public:
    explicit window_cluster(size_t n) : parent_(n), min_j_(n), min_i_(n) {
        for (size_t k = 0; k < n; ++k) {
            parent_[k] = k;
            min_j_[k] = INT_MAX;
            min_i_[k] = INT_MAX;
        }
    }

    size_t find(size_t k) {
        while (parent_[k] != k) {
            parent_[k] = parent_[parent_[k]];
            k = parent_[k];
        }
        return k;
    }

    void unite(size_t a, size_t b) {
        const size_t ra = find(a), rb = find(b);
        if (ra == rb)
            return;
        parent_[rb] = ra;
        min_j_[ra] = (std::min)(min_j_[ra], min_j_[rb]);
        min_i_[ra] = (std::min)(min_i_[ra], min_i_[rb]);
    }

    void set_origin(size_t k, int j, int i) {
        min_j_[k] = j;
        min_i_[k] = i;
    }

    int origin_j(size_t k) {
        return min_j_[find(k)];
    }
    int origin_i(size_t k) {
        return min_i_[find(k)];
    }

  private:
    std::vector<size_t> parent_;
    std::vector<int> min_j_;
    std::vector<int> min_i_;
};

} // namespace

long ImageSearchAlgorithms::FindColorBlockExS(long count, long height, long width, long mode, std::wstring &retstr) {
    retstr.clear();
    if (_binary.empty() || count <= 0 || height <= 0 || width <= 0 || height > _binary.height || width > _binary.width)
        return 0;
    if (mode == 0)
        return FindColorBlockEx(count, height, width, retstr);

    // mode=1：先收集全部命中窗口锚点，再按网格哈希 + 并查集聚类。
    // cell 尺寸 = 窗口尺寸，相交窗口锚点必落在相邻 2×2 cell 内，避免 O(n²)。
    record_sum(_binary);
    std::vector<std::pair<int, int>> hits;
    if (count <= static_cast<long>(width) * static_cast<long>(height)) {
        scan_block_windows(_sum, _binary.width, _binary.height, static_cast<int>(width), static_cast<int>(height),
                           static_cast<int>(count), [&](int j, int i) {
                               hits.emplace_back(j, i);
                               return true;
                           });
    }
    if (hits.empty())
        return 0;

    window_cluster uf(hits.size());
    std::unordered_map<uint64_t, std::vector<size_t>> cells;
    const int cw = static_cast<int>(width), ch = static_cast<int>(height);
    for (size_t k = 0; k < hits.size(); ++k) {
        const int j = hits[k].first, i = hits[k].second;
        uf.set_origin(k, j, i);
        const int cj = j / cw, ci = i / ch;
        // 只查左上的 2×2 cell（其余方向由那些锚点查过来时覆盖），防重复比较
        for (int dy = -1; dy <= 0; ++dy) {
            for (int dx = -1; dx <= 0; ++dx) {
                auto it = cells.find((static_cast<uint64_t>(static_cast<uint32_t>(ci + dy)) << 32) |
                                     static_cast<uint32_t>(cj + dx));
                if (it == cells.end())
                    continue;
                for (const size_t other : it->second) {
                    const int oj = hits[other].first, oi = hits[other].second;
                    if (std::abs(j - oj) < cw && std::abs(i - oi) < ch)
                        uf.unite(k, other);
                }
            }
        }
        cells[(static_cast<uint64_t>(static_cast<uint32_t>(ci)) << 32) | static_cast<uint32_t>(cj)].push_back(k);
    }

    // 每簇输出左上角，按出现顺序去重（先判上限再收集，恰收 1800 条）
    std::unordered_set<size_t> seen;
    int cnt = 0;
    retstr.reserve(static_cast<size_t>(_max_return_obj_ct) * 12);
    for (size_t k = 0; k < hits.size() && cnt < _max_return_obj_ct; ++k) {
        const size_t root = uf.find(k);
        if (!seen.insert(root).second)
            continue;
        append_position(retstr, uf.origin_j(root) + _x1 + _dx, uf.origin_i(root) + _y1 + _dy);
        ++cnt;
    }
    if (cnt)
        retstr.pop_back();
    return cnt;
}

long ImageSearchAlgorithms::Ocr(Dictionary &dict, double sim, wstring &retstr) {
    retstr.clear();
    std::map<point_t, ocr_rec_t> ps;
    bin_ocr(dict, sim, ps);
    for (const auto &it : ocr_items_in_reading_order(ps)) {
        retstr += it.second.text;
    }
    // 返回实际命中块数，与 OcrEx 对齐（原恒返 1，空结果也返 1，见 OC4）；外部 COM/C-API 为 void，仅内部语义
    return static_cast<long>(ps.size());
}

long ImageSearchAlgorithms::OcrEx(Dictionary &dict, double sim, std::wstring &retstr) {
    retstr.clear();
    std::map<point_t, ocr_rec_t> ps;
    bin_ocr(dict, sim, ps);
    // x1,y1,str....|x2,y2,str2...|...
    int find_ct = 0;
    for (const auto &it : ocr_items_in_reading_order(ps)) {
        if (find_ct >= _max_return_obj_ct)
            break; // 先判上限再收集（恰收 1800 条，与免字库路径一致，修正原上限+1）
        retstr += std::to_wstring(it.first.x + _x1 + _dx);
        retstr += L",";
        retstr += std::to_wstring(it.first.y + _y1 + _dy);
        retstr += L",";
        retstr += it.second.text;
        retstr += L"|";
        ++find_ct;
    }
    if (!retstr.empty() && retstr.back() == L'|')
        retstr.pop_back();
    return find_ct;
}

long ImageSearchAlgorithms::FindStr(std::map<point_t, ocr_rec_t> &ps, const vector<wstring> &vstr, long &retx,
                        long &rety) {
    retx = rety = -1;

    std::vector<ocr_text_span_t> spans;
    const std::wstring str = build_ocr_text_spans(ps, spans);

    for (size_t i = 0; i < vstr.size(); ++i) {
        if (vstr[i].empty())
            continue;

        const size_t idx = str.find(vstr[i]);
        if (idx == std::wstring::npos)
            continue;

        const ocr_text_span_t *span = find_ocr_text_span(spans, idx);
        if (span == nullptr)
            continue;

        retx = span->point.x + _x1 + _dx;
        rety = span->point.y + _y1 + _dy;
        return static_cast<long>(i);
    }

    return -1;
}

long ImageSearchAlgorithms::FindStrEx(std::map<point_t, ocr_rec_t> &ps, const vector<wstring> &vstr,
                          std::wstring &retstr) {
    // 描述：查找屏幕指定位置的字符（或者字符串）位置，返回所有出现的坐标（注意与FindStr接口的区别）！！！
    //----------------------步骤-----------------
    //  step 1. 获取指定位置的字符及坐标信息
    //  step 2. 拼接字符，形成完整字符串 str
    //  step 2.对每个目标字符 ti , 查找其在str中的位置，并记录 index(如果存在）
    //  step 4.根据index ,获取其坐标，并将坐标转化为字符串，拼接到返回值
    //  step 5. 回到第3步

    retstr.clear();

    std::vector<ocr_text_span_t> spans;
    const std::wstring str = build_ocr_text_spans(ps, spans);

    int find_ct = 0;
    for (size_t i = 0; i < vstr.size() && find_ct < _max_return_obj_ct; ++i) {
        if (vstr[i].empty())
            continue;

        size_t search_from = 0;
        // 先判上限再收集（恰收 1800 条，与 FindColorEx 一致）；span 未命中时 find_ct
        // 不变，循环条件保持为真，继续查找下一个出现位置
        while (find_ct < _max_return_obj_ct) {
            const size_t index = str.find(vstr[i], search_from);
            if (index == std::wstring::npos)
                break;

            const ocr_text_span_t *span = find_ocr_text_span(spans, index);
            if (span != nullptr) {
                retstr += std::to_wstring(i);
                retstr += L",";
                retstr += std::to_wstring(span->point.x + _x1 + _dx);
                retstr += L",";
                retstr += std::to_wstring(span->point.y + _y1 + _dy);
                retstr += L"|";
                ++find_ct;
            }

            search_from = index + 1;
        }
    }
    if (!retstr.empty() && retstr.back() == L'|')
        retstr.pop_back();
    return find_ct;
}

long ImageSearchAlgorithms::FindLine(std::wstring &outStr) {
    outStr.clear();
    int h = static_cast<int>(sqrt(_binary.width * _binary.width + _binary.height * _binary.height)) + 2;
    // _sum 被改用作霍夫累加器（360 x h，尺寸与源图无关）—— 找图缓存必须作废，
    // 否则命中后 region_sum 会按源图尺寸去读这张小得多的表（越界）。
    invalidate_gray_sum_cache();
    _sum.create(360, h);
    // 行：距离，列：角度
    _sum.fill(0);
    // 三角表进程级缓存一次（magic static 线程安全），避免每次调用重建 360 项
    static const auto trig_tables = [] {
        std::pair<std::array<double, 360>, std::array<double, 360>> t;
        for (int i = 0; i < 360; ++i) {
            const double radians = i * 0.0174532925;
            t.first[i] = cos(radians);
            t.second[i] = sin(radians);
        }
        return t;
    }();
    const auto &cos_table = trig_tables.first;
    const auto &sin_table = trig_tables.second;
    for (int i = 0; i < _binary.height; i++) {
        for (int j = 0; j < _binary.width; j++) {
            if (_binary.at(i, j) == WORD_COLOR) {
                for (int t = 0; t < 360; t++) {
                    int d = static_cast<int>(j * cos_table[t] + i * sin_table[t]);
                    assert(d <= h);
                    if (d >= 0)
                        _sum.at<int>(d, t)++;
                }
            }
        }
    }
    int maxRow = 0, maxCol = 0;
    int maxval = -1;
    for (int i = 0; i < _sum.height; i++) {
        for (int j = 0; j < _sum.width; j++) {
            if (_sum.at<int>(i, j) > maxval) {
                maxRow = i;
                maxCol = j;
                maxval = _sum.at<int>(i, j);
            }
        }
    }
    // setlog("degree=%d,dis=%d,val=%d", maxCol, maxRow, maxval);
    outStr = to_wstring(maxCol) + L"," + to_wstring(maxRow);
    return maxval;
}

template <bool nodfcolor>
long ImageSearchAlgorithms::trans_match(long x, long y, Image *timg, color_t dfcolor, const vector<uint> &pts, int max_error) {
    int err_ct = 0;
    int left = 0;
    int right = static_cast<int>(pts.size()) - 1;
    while (left <= right) {
        if (nodfcolor) {
            if (_src.at<uint>(y + GET_RENDER_TYPE(pts[left]), x + GET_RENDER_FLAG(pts[left])) != timg->at<uint>(GET_RENDER_TYPE(pts[left]), GET_RENDER_FLAG(pts[left])))
                ++err_ct;
            if (left != right) {
                if (_src.at<uint>(y + GET_RENDER_TYPE(pts[right]), x + GET_RENDER_FLAG(pts[right])) !=
                    timg->at<uint>(GET_RENDER_TYPE(pts[right]), GET_RENDER_FLAG(pts[right])))
                    ++err_ct;
            }
        } else {
            color_t cr1, cr2;
            cr1 = _src.at<color_t>(y + GET_RENDER_TYPE(pts[left]), x + GET_RENDER_FLAG(pts[left]));
            cr2 = timg->at<color_t>(GET_RENDER_TYPE(pts[left]), GET_RENDER_FLAG(pts[left]));
            if (!IN_RANGE(cr1, cr2, dfcolor))
                ++err_ct;
            if (left != right) {
                cr1 = _src.at<color_t>(y + GET_RENDER_TYPE(pts[right]), x + GET_RENDER_FLAG(pts[right]));
                cr2 = timg->at<color_t>(GET_RENDER_TYPE(pts[right]), GET_RENDER_FLAG(pts[right]));
                if (!IN_RANGE(cr1, cr2, dfcolor))
                    ++err_ct;
            }
        }

        ++left;
        --right;
        if (err_ct > max_error)
            return 0;
    }
    return 1;
}

long ImageSearchAlgorithms::real_match(long x, long y, ImageBin *timg, int tnorm, double sim, double reject_slack,
                                       int maxErr) {
    // quick check
    if ((double)abs(tnorm - region_sum(x, y, x + timg->width, y + timg->height)) > reject_slack)
        return 0;
    return real_match_gray_sad(_gray.ptr(y) + x, _gray.width, timg, maxErr);
}

void ImageSearchAlgorithms::build_colbits() {
    _colbits.clear();
    _colbits_words = 0;
    if (_binary.empty() || _binary.width <= 0 || _binary.height <= 0)
        return;
    const int w = _binary.width;
    const int hgt = _binary.height;
    _colbits_words = (hgt + 31) >> 5;
    _colbits.assign(static_cast<size_t>(w) * static_cast<size_t>(_colbits_words), 0u);
    // ImageBin 是紧凑行主序（at(y,x) == pixels[y*width + x]），stride 恒等于 width
    const unsigned char *row0 = _binary.pixels.data();
    for (int y = 0; y < hgt; ++y) {
        const unsigned char *row = row0 + static_cast<size_t>(y) * static_cast<size_t>(w);
        const int word = y >> 5;
        const unsigned int bit = 1u << (y & 31);
        for (int x = 0; x < w; ++x) {
            if (row[x])
                _colbits[static_cast<size_t>(x) * static_cast<size_t>(_colbits_words) + word] |= bit;
        }
    }
}

void ImageSearchAlgorithms::record_sum(const ImageBin &gray) {
    // 本函数把 _sum 改写成 gray 的积分图 —— 找图缓存里那份"源图积分图"已被抹掉，必须作废。
    invalidate_gray_sum_cache();
    // 积分图多一行一列作为零边界；每行用前缀和叠加上一行，避免逐像素 at<T> 索引计算。
    _sum.create(gray.width + 1, gray.height + 1);
    clear_sum_borders(_sum);
    const int width = gray.width;
    int *prev = _sum.ptr<int>(0);
    for (int y = 0; y < gray.height; ++y) {
        const unsigned char *src = gray.ptr(y);
        int *cur = _sum.ptr<int>(y + 1);
        int row_sum = 0;
        for (int x = 0; x < width; ++x) {
            row_sum += static_cast<int>(src[x]);
            cur[x + 1] = prev[x + 1] + row_sum;
        }
        prev = cur;
    }
}

namespace {
// 4 个 int32 的组内前缀和（slli+add 两轮 = log2(4) 步）。
inline __m128i prefix_sum4(__m128i v) {
    v = _mm_add_epi32(v, _mm_slli_si128(v, 4));
    v = _mm_add_epi32(v, _mm_slli_si128(v, 8));
    return v;
}

// 4 个非负 int32 精确除以 1000（等价于标量的 /1000 整数除法，**不是**浮点近似）。
// magic = 0x10624DD3，即 q = (x * M) >> 38；已用 Python 在 x ∈ [0, 255500] 全区间验证
// 与 `x / 1000` 逐个相等（0 个不符）—— 输入上界就是 255*299+255*587+255*114+500 = 255500。
// SSE2 没有带符号 32x32→64 的乘法，用 _mm_mul_epu32 分奇偶两路取高 32 位再右移 6。
inline __m128i div1000_epi32(__m128i x) {
    const __m128i M = _mm_set1_epi32(0x10624DD3);
    const __m128i even = _mm_mul_epu32(x, M);                   // x0*M, x2*M（64 位结果）
    const __m128i odd = _mm_mul_epu32(_mm_srli_si128(x, 4), M); // x1*M, x3*M
    const __m128i eh = _mm_shuffle_epi32(even, _MM_SHUFFLE(3, 1, 3, 1)); // [x0hi, x2hi, ...]
    const __m128i oh = _mm_shuffle_epi32(odd, _MM_SHUFFLE(3, 1, 3, 1));  // [x1hi, x3hi, ...]
    return _mm_srli_epi32(_mm_unpacklo_epi32(eh, oh), 6); // [x0hi, x1hi, x2hi, x3hi] >> 6
}

// 8 个 BGRA 像素（32 字节）→ 两组各 4 个灰度 int32。
// 通道系数按插值后的 words 布局 [B,G,R,A] 排：B*114 + G*587 + R*299 + A*0，
// pmaddwd 一次把相邻两通道的乘加做完，再把半对相加 + 取偶数位拼成连续 4 像素。
inline void gray8_from_bgra(const unsigned char *psrc, __m128i &g0, __m128i &g1) {
    const __m128i z = _mm_setzero_si128();
    const __m128i coeff = _mm_set_epi16(0, 299, 587, 114, 0, 299, 587, 114);
    const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i *>(psrc));
    const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i *>(psrc + 16));
    __m128i t0 = _mm_madd_epi16(_mm_unpacklo_epi8(a, z), coeff); // px0,px1
    __m128i t1 = _mm_madd_epi16(_mm_unpackhi_epi8(a, z), coeff); // px2,px3
    __m128i t2 = _mm_madd_epi16(_mm_unpacklo_epi8(b, z), coeff); // px4,px5
    __m128i t3 = _mm_madd_epi16(_mm_unpackhi_epi8(b, z), coeff); // px6,px7
    // 每组内是 [B*114+G*587, R*299, B*114+G*587, R*299]，相邻两项相加得完整分子
    t0 = _mm_add_epi32(t0, _mm_shuffle_epi32(t0, _MM_SHUFFLE(2, 3, 0, 1)));
    t1 = _mm_add_epi32(t1, _mm_shuffle_epi32(t1, _MM_SHUFFLE(2, 3, 0, 1)));
    t2 = _mm_add_epi32(t2, _mm_shuffle_epi32(t2, _MM_SHUFFLE(2, 3, 0, 1)));
    t3 = _mm_add_epi32(t3, _mm_shuffle_epi32(t3, _MM_SHUFFLE(2, 3, 0, 1)));
    // 此时每个 t 是 [p,p,q,q]，取各自的 0/2 位拼成 [p0,p1,p2,p3]
    g0 = _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(t0), _mm_castsi128_ps(t1), _MM_SHUFFLE(2, 0, 2, 0)));
    g1 = _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(t2), _mm_castsi128_ps(t3), _MM_SHUFFLE(2, 0, 2, 0)));
    const __m128i r500 = _mm_set1_epi32(500);
    g0 = div1000_epi32(_mm_add_epi32(g0, r500));
    g1 = div1000_epi32(_mm_add_epi32(g1, r500));
}
} // namespace

// 单趟算出灰度图 + 积分图。
// 数学上 record_sum 的递推式 S[i][j] = S[i-1][j] + S[i][j-1] - S[i-1][j-1] + v
// 等价于"先把第 i-1 行做行内前缀和后，再与上一行同列叠加"：设 run(j) = sum_{k<j} v[k]，
// 则 S[i][j+1] = S[i-1][j+1] + run(j) 恰好等于上式（因为 S[i][j] = S[i-1][j] + run(j-1)）。
// 于是每行只需一次线性扫描，且去掉了模板函数 at<T> 每次乘加算下标的开销。
// 灰度公式与 Image::fromImage4 完全一致（R*299 + G*587 + B*114 + 500）/1000，逐位相同。
//
// SSE2 快路径（2026-12-13 perf4）：灰度转换与积分图在**同一次**遍历里做 —— 若先 SIMD 算灰度
// 写盘、再扫一遍做前缀和，等于多付一整趟 1.44M 字节的读写，收益会被吃掉。所以这里一次
// 处理 8 像素：pmaddwd 出灰度 → 打包写 _gray 低位 → 组内前缀和叠 prev 写 _sum。
// 分派与缓存登记。实现有两个翻译单元：本文件的 SSE2 版、GraySumAvx2.cpp 的 AVX2 版。
// 逐位等价由 tests/gray_sum_avx2_test.cpp 对拍保证；分派依据见 gray_sum_avx2_supported()。
void ImageSearchAlgorithms::build_gray_and_sum(const Image &src4) {
    const int w = src4.width;
    const int h = src4.height;
    if (w <= 0 || h <= 0) {
        _gray.clear();
        _sum.clear();
        return;
    }
    // AVX2 版单独以 /arch:AVX2 编译：CPU/OS 不支持时绝不能落进去（VEX 指令 => #UD）。
    if (gray_sum_avx2_supported())
        build_gray_and_sum_avx2(_gray, _sum, src4);
    else
        build_gray_and_sum_sse2(_gray, _sum, src4);
    // 缓存建立完成：记下这次用的源图身份/代次，以及 _gray/_sum 的内容代次。
    // 放在函数尾部而不是调用方：build_gray_and_sum 是唯一的"正确内容"生产者，
    // 由它自己登记，调用方就不可能登记错代次（早先想放在 ensure_ 里，但那样
    // 一旦有人直接调 build_gray_and_sum，缓存就会记成"未建立"而永不命中）。
    _gs_valid = true;
    _gs_pdata = reinterpret_cast<const unsigned char *>(src4.pdata);
    _gs_w = w;
    _gs_h = h;
    _gs_src_epoch = _src_epoch;
    _gs_built = _gs_token;
}

// AVX2 可用性检测。**必须**放在本文件（普通编译）而不是 GraySumAvx2.cpp：
// 那个文件整体以 /arch:AVX2 编译，连检测函数自己都会被编成 AVX2 代码 ——
// 还没检测完就先执行了 AVX2 指令，SSE2-only 机器直接 #UD。
bool gray_sum_avx2_supported() {
    static const bool supported = [] {
        int regs[4] = {0, 0, 0, 0};
        __cpuid(regs, 0);
        if (regs[0] < 7) // 最大 basic leaf < 7 ⇒ 没有 AVX2 位可查
            return false;
        __cpuid(regs, 1);
        const bool osxsave = (regs[2] & (1 << 27)) != 0;
        const bool avx = (regs[2] & (1 << 28)) != 0;
        if (!osxsave || !avx)
            return false;
        // 光 CPUID 说有 AVX 还不够：XCR0 的 XMM(bit1)/YMM(bit2) 必须都被系统置位，
        // 否则操作系统不保存 ymm 上下文，AVX 指令一执行就 #UD（老系统 / 虚拟机常见）。
        if ((_xgetbv(0) & 0x6) != 0x6)
            return false;
        __cpuidex(regs, 7, 0);
        return (regs[1] & (1 << 5)) != 0; // EBX.5 = AVX2
    }();
    return supported;
}

void build_gray_and_sum_sse2(ImageBin &gray, Image &sum, const Image &src4) {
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
        // 主段：一次 8 像素。psrc / grow / cur 的下标语义与标量式逐位一致。
        for (; x + 8 <= w; x += 8) {
            __m128i g0, g1;
            gray8_from_bgra(psrc, g0, g1);
            psrc += 32;
            // 灰度图：两组 int32 打包成 8 个 uint8 一次写
            const __m128i p16 = _mm_packs_epi32(g0, g1);
            _mm_storel_epi64(reinterpret_cast<__m128i *>(grow + x), _mm_packus_epi16(p16, p16));
            // 积分图第一组：cur[x+1..x+4] = prev[同列] + run(块前) + 组内前缀和
            __m128i pfx = prefix_sum4(g0);
            __m128i acc = _mm_add_epi32(
                _mm_set1_epi32(run),
                _mm_add_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(prev + x + 1)), pfx));
            _mm_storeu_si128(reinterpret_cast<__m128i *>(cur + x + 1), acc);
            run += _mm_cvtsi128_si32(_mm_shuffle_epi32(pfx, 0xFF)); // 组内 4 像素之和
            // 第二组：run 已含前 4 像素，直接接着累
            pfx = prefix_sum4(g1);
            acc = _mm_add_epi32(
                _mm_set1_epi32(run),
                _mm_add_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(prev + x + 5)), pfx));
            _mm_storeu_si128(reinterpret_cast<__m128i *>(cur + x + 5), acc);
            run += _mm_cvtsi128_si32(_mm_shuffle_epi32(pfx, 0xFF));
        }
        // 行尾不足 8 像素：标量补扫（与原实现逐位一致，含 /1000 的整数除法语义）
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

// 找图的灰度/积分图缓存闸门（判据见头文件注释）。
// 命中时 _gray/_sum 里已经是这份源图的正确内容，直接返回即可。
void ImageSearchAlgorithms::ensure_gray_and_sum() {
    if (_gs_valid && _src.pdata != nullptr && _gs_pdata == reinterpret_cast<const unsigned char *>(_src.pdata) &&
        _gs_w == _src.width && _gs_h == _src.height && _gs_src_epoch == _src_epoch && _gs_built == _gs_token &&
        _gray.width == _src.width && _gray.height == _src.height && _sum.width == _src.width + 1 &&
        _sum.height == _src.height + 1) {
        ++_gs_hits;
        return;
    }
    ++_gs_misses;
    build_gray_and_sum(_src);
}

// region_sum 已移入头文件内联（见 ImageSearchAlgorithms.h），此处不再有定义。

constexpr int MIN_CUT_W = 5;
constexpr int MIN_CUT_H = 2;

int ImageSearchAlgorithms::get_bk_color(inputbin bin) {
    int y[256] = {0};
    auto ptr = bin.pixels.data();
    int n = static_cast<int>(bin.pixels.size());
    for (int i = 0; i < n; ++i)
        y[ptr[i]]++;
    // scan max
    int m = 0;
    for (int i = 1; i < 256; ++i) {
        if (y[i] > y[m])
            m = i;
    }
    return m;
}

void ImageSearchAlgorithms::bgr2binary(vector<color_df_t> &colors) {
    _binary.clear();
    if (_src.empty())
        return;
    const int ncols = _src.width, nrows = _src.height;
    _binary.create(ncols, nrows);
    if (ncols <= 0 || nrows <= 0)
        return;
    // 先整图铺背景色，命中像素再单独改成 WORD_COLOR。
    // 原实现是"每像素先写 BKCOLOR、命中再覆盖成 COLOR"，即每次命中都多一次写；
    // 而二值图里背景像素本就占绝大多数，memset 一次比逐像素赋更快。
    memset(_binary.pixels.data(), WORD_BKCOLOR, static_cast<size_t>(_binary.size()));
    if (colors.empty())
        return; // 无色描述 ⇒ 全背景（与原实现一致：内层循环空转）

    // ---- SSE2 快路径（2026-12-13 perf3）----
    // 逐像素 IN_RANGE 是 4 次「取绝对值 + 比较」，1600x900 = 144 万像素时全部成本在此。
    // color_range_mask4 一次判 4 个像素，且 4 像素全不命中（扫色最常见情形）时
    // 只需一次 movemask 判断就跳过写回。颜色条数 <= 8 与 find_color 同口径，
    // 更多颜色走下面的标量兜底（避免每条颜色都过一遍 SIMD 反而变慢）。
    if (colors.size() <= 8) {
        std::vector<simd_color_df> sv;
        sv.reserve(colors.size());
        for (const auto &it : colors)
            sv.emplace_back(it);
        for (int i = 0; i < nrows; ++i) {
            const unsigned int *psrc = _src.ptr<unsigned int>(i);
            unsigned char *pbin = _binary.ptr(i);
            int j = 0;
            for (; j + 4 <= ncols; j += 4) {
                int any = 0;
                for (const auto &it : sv) // 对每个颜色描述
                    any |= color_range_mask4(psrc + j, it.color, it.df);
                if (!any)
                    continue;
                // 掩码按像素序号展开写回：保留"任一条颜色命中即为 WORD_COLOR"语义
                for (int k = 0; k < 4; ++k) {
                    if ((any >> k) & 1)
                        pbin[j + k] = WORD_COLOR;
                }
            }
            // 行尾不足 4 像素，按逐像素标量补扫（语义与 SIMD 分支完全一致）
            for (; j < ncols; ++j) {
                const color_t &px = reinterpret_cast<const color_t *>(psrc)[j];
                for (const auto &it : sv) {
                    if (IN_RANGE(px, it.scalar_color, it.scalar_df)) {
                        pbin[j] = WORD_COLOR;
                        break;
                    }
                }
            }
        }
        return;
    }

    // 标量兜底：颜色条数 > 8
    for (int i = 0; i < nrows; ++i) {
        auto psrc = _src.ptr<color_t>(i);
        auto pbin = _binary.ptr(i);
        for (int j = 0; j < ncols; ++j) {
            for (auto &it : colors) { // 对每个颜色描述
                if (IN_RANGE(psrc[j], it.color, it.df)) {
                    pbin[j] = WORD_COLOR;
                    break;
                }
            }
        }
    }
}

// 二值化
void ImageSearchAlgorithms::bgr2binarybk(const vector<color_df_t> &bk_colors) {
    _binary.clear();
    if (_src.empty())
        return;

    // 创建二值图
    _binary.create(_src.width, _src.height);
    memset(_binary.pixels.data(), WORD_BKCOLOR, _binary.size());
    int n = _binary.size();
    auto pdst = _binary.data();
    if (bk_colors.size() == 0) { // auto
        // 转为灰度图（_gray 被改写成源图灰度，但**没有**配套的 _sum）—— 找图缓存不能复用。
        invalidate_gray_sum_cache();
        _gray.fromImage4(_src);

        // 获取背景颜色
        int bkcolor = get_bk_color(_gray);

        auto pgray = _gray.data();
        for (int i = 0; i < n; ++i) {
            pdst[i] = (std::abs((int)pgray[i] - bkcolor) < 20 ? WORD_BKCOLOR : WORD_COLOR);
        }
    } else {
        for (int i = 0; i < n; ++i) {
            auto c = (color_t *)(_src.pdata + i * 4);
            bool is_bk_color = false;
            for (const auto &bk : bk_colors) {
                if (IN_RANGE(*c, bk.color, bk.df)) {
                    is_bk_color = true;
                    break;
                }
            }
            if (!is_bk_color) {
                pdst[i] = WORD_COLOR;
            }
        }
    }
}

// 垂直方向投影到x轴
void ImageSearchAlgorithms::binshadowx(const rect_t &rc, std::vector<rect_t> &out_put, bool no_dict) {
    // qDebug("in x rc:%d,%d,%d,%d", rc.x1, rc.y1, rc.x2, rc.y2);
    out_put.clear();
    // ys.clear();
    // Mat paintx(binary.size(), CV_8UC1, cv::Scalar(255));
    // //创建一个全白图片，用作显示

    // int* blackcout = new int[binary.cols];
    std::vector<int> vx;
    vx.resize(_binary.width); // resize 已零初始化
    for (int j = rc.x1; j < rc.x2; j++) {
        for (int i = rc.y1; i < rc.y2; i++) {
            if (_binary.at(i, j) == WORD_COLOR) {
                vx[j]++; // 垂直投影按列在x轴进行投影
            }
        }
    }

    // 批 F（SetMinColGap / SetColGapNoDict）：列切分所需的"连续空白列数"下限。
    // 未设置 → gap_need = 1 且 endindex 取"第一个空白列"，与原实现逐位等价；
    // 设成 N>1 时，宽度 < N 的空隙被跨过（同一列块），切点落在空白段起点。
    const int gap_cfg = op::ocr::tuning::effective_col_gap(no_dict);
    // 注意：本 TU 里 windows.h 的 max 宏会吃掉 std::max，这里用三元表达式避开。
    const int gap_need = gap_cfg >= 1 ? gap_cfg : 1;

    int startindex = 0;
    int endindex = 0;
    int blank_start = -1; // 当前连续空白段的起点；-1 = 不在空白段内
    bool inblock = false; // 是否遍历到字符位置
    rect_t roi;
    for (int j = rc.x1; j < rc.x2; j++) {
        if (vx[j] != 0) // 进入有字符区域（或空白段被打断）
        {
            if (!inblock) {
                inblock = true;
                startindex = j;
            }
            blank_start = -1;
            continue;
        }
        // 以下都是空白列
        if (!inblock)
            continue;
        if (blank_start < 0)
            blank_start = j;
        // 空白还不够长，或块宽还没到下限 → 继续往后看
        if (j - blank_start + 1 < gap_need || j - startindex < MIN_CUT_W)
            continue;

        endindex = gap_need <= 1 ? j : blank_start;
        inblock = false;
        blank_start = -1;
        roi.x1 = startindex;
        roi.y1 = rc.y1;
        roi.x2 = endindex;
        roi.y2 = rc.y2;
        out_put.push_back(roi);
    }
    // special case
    if (inblock) {
        roi.x1 = startindex;
        roi.y1 = rc.y1;
        roi.x2 = rc.x2;
        roi.y2 = rc.y2;
        out_put.push_back(roi);
    }

    // 批 F（SetWordGap）：把间隙 <= word_gap 的相邻列块并成一个词块。
    // 未设置（<= 0）时一条也不动，records 与改动前完全相同。
    // 用"相邻块之间的空白列数"（x2 是开区间右端）判定，与上面的切分阈值天然同口径。
    const int word_gap = op::ocr::tuning::effective_word_gap();
    if (word_gap > 0 && out_put.size() > 1) {
        std::vector<rect_t> merged;
        merged.reserve(out_put.size());
        rect_t cur = out_put.front();
        for (size_t i = 1; i < out_put.size(); ++i) {
            if (out_put[i].x1 - cur.x2 <= word_gap) {
                cur.x2 = out_put[i].x2;
            } else {
                merged.push_back(cur);
                cur = out_put[i];
            }
        }
        merged.push_back(cur);
        out_put.swap(merged);
    }
}
// 投影到y轴
void ImageSearchAlgorithms::binshadowy(const rect_t &rc, std::vector<rect_t> &out_put, bool no_dict) {
    // qDebug("in y rc:%d,%d,%d,%d", rc.x1, rc.y1, rc.x2, rc.y2);
    out_put.clear();
    // 是否为白色或者黑色根据二值图像的处理得来
    //  Mat painty(binary.size(), CV_8UC1, cv::Scalar(255)); //初始化为全白
    // 水平投影
    //  int* pointcount = new int[binary.rows]; //在二值图片中记录行中特征点的个数
    std::vector<int> vy;
    vy.resize(_binary.height); // resize 已零初始化

    for (int i = rc.y1; i < rc.y2; i++) {
        for (int j = rc.x1; j < rc.x2; j++) {
            if (_binary.at(i, j) == WORD_COLOR) {
                vy[i]++; // 记录每行中黑色点的个数 //水平投影按行在y轴上的投影
            }
        }
    }

    // 批 F（SetMinRowGap / SetRowGapNoDict）：同 binshadowx 的列切分，这里是"连续空白行数"。
    const int gap_cfg = op::ocr::tuning::effective_row_gap(no_dict);
    // 注意：本 TU 里 windows.h 的 max 宏会吃掉 std::max，这里用三元表达式避开。
    const int gap_need = gap_cfg >= 1 ? gap_cfg : 1;

    // std::vector<Mat> result;
    int startindex = 0;
    int endindex = 0;
    int blank_start = -1; // 当前连续空白行的起点；-1 = 不在空白段内
    bool inblock = false; // 是否遍历到字符位置
    rect_t roi;
    for (int i = rc.y1; i < rc.y2; i++) {
        if (vy[i] != 0) // 进入有字符区域（或空白段被打断）
        {
            if (!inblock) {
                inblock = true;
                startindex = i;
            }
            blank_start = -1;
            continue;
        }
        // 以下都是空白行
        if (!inblock)
            continue;
        if (blank_start < 0)
            blank_start = i;
        if (i - blank_start + 1 < gap_need || i - startindex < MIN_CUT_H)
            continue;

        endindex = gap_need <= 1 ? i : blank_start;
        inblock = false;
        blank_start = -1;

        roi.x1 = rc.x1;
        roi.y1 = startindex;
        roi.x2 = rc.x2;
        roi.y2 = endindex;
        out_put.push_back(roi);
    }

    if (inblock) {
        roi.x1 = rc.x1;
        roi.y1 = startindex;
        roi.x2 = rc.x2;
        roi.y2 = rc.y2;
        out_put.push_back(roi);
    }
}

bool ImageSearchAlgorithms::bin_image_cut(int min_word_h, const rect_t &inrc, rect_t &outrc) {
    rect_t rc(max(0, inrc.x1), max(0, inrc.y1), min(_binary.width, inrc.x2), min(_binary.height, inrc.y2));
    outrc = rc;
    if (_binary.empty() || !rc.valid()) {
        outrc = rect_t();
        return false;
    }

    auto row_has_word = [&](int y) {
        for (int x = rc.x1; x < rc.x2; ++x) {
            if (_binary.at(y, x) == WORD_COLOR)
                return true;
        }
        return false;
    };

    int top = rc.y1;
    while (top < rc.y2 && !row_has_word(top))
        ++top;
    if (top == rc.y2) {
        outrc = rect_t(rc.x1, rc.y1, rc.x1, rc.y1);
        return false;
    }

    int bottom = rc.y2 - 1;
    while (bottom >= top && !row_has_word(bottom))
        --bottom;
    outrc.y1 = top;
    if (bottom + 1 - top > min_word_h)
        outrc.y2 = bottom + 1;

    auto col_has_word = [&](int x) {
        for (int y = rc.y1; y < rc.y2; ++y) {
            if (_binary.at(y, x) == WORD_COLOR)
                return true;
        }
        return false;
    };

    int left = rc.x1;
    while (left < rc.x2 && !col_has_word(left))
        ++left;
    if (left == rc.x2) {
        outrc = rect_t(rc.x1, rc.y1, rc.x1, rc.y1);
        return false;
    }

    int right = rc.x2 - 1;
    while (right >= left && !col_has_word(right))
        --right;
    outrc.x1 = left;
    outrc.x2 = right + 1;
    return outrc.valid();
}

void ImageSearchAlgorithms::get_rois(int min_word_h, std::vector<rect_t> &vroi, bool no_dict) {
    vroi.clear();
    if (_binary.empty())
        return;

    // 批 F（SetWordLineHeight）：> 0 时丢弃高度超限的词块（通常是多行粘成一坨）。
    const int max_word_h = op::ocr::tuning::effective_word_line_height();

    std::vector<rect_t> vrcx, vrcy;
    rect_t rc;
    rc.x1 = rc.y1 = 0;
    rc.x2 = _binary.width;
    rc.y2 = _binary.height;
    binshadowy(rc, vrcy, no_dict);
    for (size_t i = 0; i < vrcy.size(); ++i) {
        binshadowx(vrcy[i], vrcx, no_dict);
        for (size_t j = 0; j < vrcx.size(); ++j) {
            if (vrcx[j].width() >= min_word_h && !bin_image_cut(min_word_h, vrcx[j], vrcx[j]))
                continue;
            if (max_word_h > 0 && vrcx[j].height() > max_word_h)
                continue;
            vroi.push_back(vrcx[j]);
        }
    }
}

void ImageSearchAlgorithms::get_rois(int min_word_w, int min_word_h, int padding, std::vector<rect_t> &vroi,
                                     bool no_dict) {
    vroi.clear();
    if (_binary.empty())
        return;

    min_word_w = max(1, min_word_w);
    min_word_h = max(1, min_word_h);
    padding = max(0, padding);
    // 批 F（SetWordLineHeight）：同两参版本。
    const int max_word_h = op::ocr::tuning::effective_word_line_height();

    std::vector<rect_t> vrcx, vrcy;
    rect_t rc(0, 0, _binary.width, _binary.height);
    binshadowy(rc, vrcy, no_dict);
    for (const auto &line_rc : vrcy) {
        binshadowx(line_rc, vrcx, no_dict);
        for (auto word_rc : vrcx) {
            rect_t cut_rc;
            if (!bin_image_cut(min_word_h, word_rc, cut_rc))
                continue;
            if (cut_rc.width() < min_word_w || cut_rc.height() < min_word_h)
                continue;
            if (max_word_h > 0 && cut_rc.height() > max_word_h)
                continue;

            cut_rc.x1 = max(0, cut_rc.x1 - padding);
            cut_rc.y1 = max(0, cut_rc.y1 - padding);
            cut_rc.x2 = min(_binary.width, cut_rc.x2 + padding);
            cut_rc.y2 = min(_binary.height, cut_rc.y2 + padding);
            vroi.push_back(cut_rc);
        }
    }
}

inline int full_match(const ImageBin &binary, rect_t &rc, const uint8_t *data) {
    // 匹配
    int idx = 0;
    for (int x = rc.x1; x < rc.x2; ++x) {
        for (int y = rc.y1; y < rc.y2; ++y) {
            int val = GET_BIT(data[idx / 8], idx & 7);
            if (binary.at(y, x) != val)
                return 0;
            idx++;
        }
    }
    return 1;
}

inline int part_match(const ImageBin &binary, rect_t &rc, int max_error, const uint8_t *data) {
    // 匹配
    int err_ct = 0;
    int idx = 0;
    for (int x = rc.x1; x < rc.x2; ++x) {
        for (int y = rc.y1; y < rc.y2; ++y) {
            int val = GET_BIT(data[idx / 8], idx & 7);
            if (binary.at(y, x) != val) {
                ++err_ct;
                if (err_ct > max_error)
                    return err_ct;
            }
            idx++;
        }
    }
    return err_ct;
}

inline void fill_rect(ImageBin &record, const rect_t &rc) {
    int w = rc.width();
    for (int y = rc.y1; y < rc.y2; ++y) {
        uchar *p = record.ptr(y) + rc.x1;
        memset(p, 1, sizeof(uchar) * w);
    }
}

// 邻域净空检查（字库超集根治）：模板窗口"紧贴"的上/下/左三条邻接线存在前景像素（>=2 点）
// 时判为超集子匹配并拒绝。典型场景：字库中 B 的点集是 A 的超集（太=大+点、犬=大+点），
// 屏幕上出现 B 时，A 的模板窗口内逐位全对（多出的笔画落在窗口外），会借窗口外笔画
// 以置信度 1.0 反杀本尊。依据：切字流水线（投影切分/字库制作）本身要求字/行间至少 1px
// 背景间隙，紧贴邻域的成块前景几乎只可能是同一字形的附加笔画；容忍 1px 抗锯齿残留。
// 注：右侧邻域沿用历史检查（rs < h/2），此处补齐另外三边；阈值刻意从宽，不追求四边对称。
// 已知取舍：行间/字间 0 间隙（二值化后笔画相连）的文本上下字都会被拒识，需保证 >=1px 间隙。
static inline bool superset_adjacent_ink(const ImageBin &binary, const rect_t &rc) {
    int ink = 0;
    if (rc.y1 > 0)
        for (int x = rc.x1; x < rc.x2; ++x)
            ink += binary.at(rc.y1 - 1, x);
    if (ink > 1)
        return true;
    ink = 0;
    if (rc.y2 < binary.height)
        for (int x = rc.x1; x < rc.x2; ++x)
            ink += binary.at(rc.y2, x);
    if (ink > 1)
        return true;
    ink = 0;
    if (rc.x1 > 0)
        for (int y = rc.y1; y < rc.y2; ++y)
            ink += binary.at(y, rc.x1 - 1);
    return ink > 1;
}

int binarySearch(const word1_t a[], int bidx, int eidx, int target) // 循环实现
{
    int low = bidx, high = eidx, middle;
    while (low < high) {
        middle = (low + high) / 2;
        if (target == a[middle].info.bit_cnt)
            return middle;
        else if (target > a[middle].info.bit_cnt)
            low = middle + 1;
        else if (target < a[middle].info.bit_cnt)
            high = middle;
    }
    return -1;
};

// 完全匹配 待识别文字不能含有任何噪声
/*
算法
f(p,size) 为从点p开始，大小为size的矩形块像素之和,这个函数使用查表法快速计算
字库:D 字的像素范围:m-M 字的大小范围:size_min-size_max
识别图像:src
for each point in src:
        if f(p,size_max)<m //像素太少
                continue;
        if f(p,size_min)>M //像素太多
                continue;
        //像素合适
        for each w in D
                if f(p,w_size)==w_cnt
                        ok=match(...) //作最后的匹配
                        if ok
                                add w to result;
                                delete rect(p,w_size);
                        else
                                continue;//to next w
                        endif
                end
        end
end
*/
void ImageSearchAlgorithms::_bin_ocr(const Dictionary &dict, std::map<point_t, ocr_rec_t> &ps) {
    int px, py;
    if (_binary.empty())
        return;
    //
    record_sum(_binary);
    // find cnt range
    // find width and height range;
    int cnt_min = 255 * 255, cnt_max = 0;
    int w_min = 255, h_min = 255;
    int w_max = 0, h_max = 0;
    for (auto &it : dict.words) {
        cnt_min = min(cnt_min, it.info.bit_cnt);
        cnt_max = max(cnt_max, it.info.bit_cnt);
        w_min = min(w_min, it.info.w);
        h_min = min(h_min, it.info.h);
        w_max = max(w_max, it.info.w);
        h_max = max(h_max, it.info.h);
    }

    // 将所有字库按照大小分成几类，对于每个大小根据像素密度查找对应的符合字库
    auto makeinfo = [](int begin, int end, int szh, int szw) {
        return std::make_pair(begin << 16 | end, szh << 8 | szw);
    };
    vector<std::pair<int, int>> dict_sz;
    auto &vword = dict.words;
    // 32 begin(8)
    dict_sz.push_back(makeinfo(0, 0, dict.words[0].info.h, dict.words[0].info.w));
    for (size_t i = 1; i < vword.size(); ++i) {
        int sz = vword[i].info.h << 8 | vword[i].info.w;
        if (dict_sz.back().second != sz) {
            dict_sz.back().first |= static_cast<int>(i);                                     // fix old end
            dict_sz.push_back(std::make_pair(static_cast<int>(i) << 16, sz)); // add new begin
        }
    }
    dict_sz.back().first |= static_cast<int>(vword.size());
    // 列位矩阵 + 每个尺寸组的打包缓存（组内条目按列打成 32 位字，首次用到时构建）
    build_colbits();
    std::vector<std::vector<unsigned int>> packed_groups(dict_sz.size());
    std::vector<unsigned char> packed_ready(dict_sz.size(), 0);

    // 遍历行
    for (py = 0; py < _binary.height - h_min + 1; ++py) {
        // 遍历列
        for (px = 0; px < _binary.width - w_min + 1; ++px) {
            if (_record.at(py, px))
                continue;
            // 检测像素密度
            if (region_sum(px, py, min(px + w_max, _binary.width), min(py + h_max, _binary.height)) <
                cnt_min) // too less
                continue;
            if (region_sum(px, py, px + w_min, py + h_min) > cnt_max) // too much
                continue;
            point_t pt;
            pt.x = px;
            pt.y = py;
            for (size_t k = 0; k < dict_sz.size(); ++k) {
                int h = dict_sz[k].second >> 8, w = dict_sz[k].second & 0xff;
                rect_t crc;
                crc.x1 = px;
                crc.y1 = py;
                crc.x2 = px + w;
                crc.y2 = py + h;
                // 边界检查
                if (crc.y2 > _binary.height || crc.x2 > _binary.width)
                    continue;

                int fidx = dict_sz[k].first >> 16, eidx = dict_sz[k].first & 0xffff;

                // quick check
                int cnt_src = region_sum(crc.x1, crc.y1, crc.x2, crc.y2);
                if (cnt_src < vword[fidx].info.bit_cnt || cnt_src > vword[eidx - 1].info.bit_cnt)
                    continue;
                int tidx = binarySearch(&vword[0], fidx, eidx, cnt_src);
                if (tidx == -1)
                    continue;
                int tleft = tidx, tright = tidx;
                while (tleft > 0 && vword[tleft - 1].info.bit_cnt == cnt_src)
                    --tleft;
                while (tright < eidx && vword[tright].info.bit_cnt == cnt_src)
                    ++tright;
                int matched = 0;
                // 快路径：本位置、本尺寸组的源列位只算一次，候选比较退化为"逐列整字全等"。
                // 精确匹配只需要判全等（err==0 ⇔ 所有列位相同 ⇔ full_match 返回 1），
                // 所以不需要 popcount，也不需要位计数误差容限。
                // 注意：tleft 的收缩条件是 tleft>0（可能越过本组下界 fidx 落到相邻尺寸组），
                // 那些条目尺寸不同、不能套本组的打包缓存，必须逐条回落到 full_match。
                const bool fast = (h <= 32 && w <= 64);
                unsigned int src_cols[64];
                if (fast) {
                    // 只保留 py..py+h-1 这些行对应的位：word 侧高位恒为 0，
                    // 源侧若不清掉窗口外的高位，逐字全等比较会假失败。
                    const unsigned int mask = (h >= 32) ? 0xffffffffu : ((1u << h) - 1u);
                    for (int cx = 0; cx < w; ++cx)
                        src_cols[cx] = extract_col(px + cx, py, h) & mask;
                    if (!packed_ready[k]) {
                        auto &pk = packed_groups[k];
                        pk.resize(static_cast<size_t>(eidx - fidx) * static_cast<size_t>(w));
                        for (int wi = fidx; wi < eidx; ++wi)
                            pack_word_cols(vword[wi],
                                           &pk[static_cast<size_t>(wi - fidx) * static_cast<size_t>(w)]);
                        packed_ready[k] = 1;
                    }
                }
                // match
                tidx = tleft;
                while (tidx < tright) {
                    const int wi = tidx++;
                    auto &it = vword[wi];
                    if (fast && wi >= fidx) { // wi<fidx = 跨组条目，现场回落逐位比较
                        const unsigned int *wc = packed_groups[k].data() +
                                                 static_cast<size_t>(wi - fidx) * static_cast<size_t>(w);
                        int err = 0;
                        for (int cx = 0; cx < w; ++cx) {
                            if (src_cols[cx] != wc[cx]) {
                                err = 1;
                                break;
                            }
                        }
                        matched = (err == 0) ? 1 : 0;
                    } else {
                        matched = full_match(_binary, crc, it.data.data());
                    }
                    if (matched) {
                        // final check
                        // check right col is empty/background
                        int rs = 0;
                        if (crc.x2 < _binary.width) {
                            for (int k = crc.y1; k < crc.y2; k++)
                                rs += _binary.at(k, crc.x2);
                        }
                        if (rs < it.info.h / 2) {
                            if (superset_adjacent_ink(_binary, crc)) {
                                // 上/下/左邻域紧贴前景 → 超集子匹配，拒绝并尝试其他条目
                                //（必须清 matched，否则最后一个候选被拒后残留 1，会跳出尺寸组循环，
                                // 导致后续更大的超集本尊条目失去匹配机会）
                                matched = 0;
                                continue;
                            }
                            ocr_rec_t ocr_res;
                            ocr_res.left_top = pt;
                            ocr_res.right_bottom = point_t(crc.x2, crc.y2);
                            ocr_res.text = it.info.name;
                            ocr_res.confidence = 1.0;
                            ps[pt] = ocr_res;
                            fill_rect(_record, crc);
                            // break;//words
                            break;
                        } else {
                            // not matched
                            matched = 0;
                        }
                    }
                }
                if (matched)
                    break;
            } // end for words
        }     // end for j
    }         // end for i
}
// 模糊匹配 待识别区域可以含有噪声
void ImageSearchAlgorithms::_bin_ocr(const Dictionary &dict, double sim, std::map<point_t, ocr_rec_t> &ps) {
    int px, py;
    if (_binary.empty())
        return;
    //
    record_sum(_binary);
    // find cnt range
    // find width and height range;
    int cnt_min = 255 * 255, cnt_max = 0;
    int w_min = 255, h_min = 255;
    int w_max = 0, h_max = 0;
    for (auto &it : dict.words) {
        cnt_min = min(cnt_min, it.info.bit_cnt);
        cnt_max = max(cnt_max, it.info.bit_cnt);
        w_min = min(w_min, it.info.w);
        h_min = min(h_min, it.info.h);
        w_max = max(w_max, it.info.w);
        h_max = max(h_max, it.info.h);
    }
    // 与精确版共用加速结构：sort_dict 已按 (h desc, w desc, bit_cnt asc) 排序，
    // 按 (h,w) 分组后组内 bit_cnt 升序，二分定位候选窗口，不再对每个像素点全词库扫描。
    auto &vword = dict.words;
    struct word_group {
        int h, w;
        size_t begin, end; // vword[begin, end)，组内 bit_cnt 升序
    };
    std::vector<word_group> groups;
    for (size_t i = 0; i < vword.size();) {
        size_t j = i + 1;
        while (j < vword.size() && vword[j].info.h == vword[i].info.h && vword[j].info.w == vword[i].info.w)
            ++j;
        groups.push_back({vword[i].info.h, vword[i].info.w, i, j});
        i = j;
    }
    // 列位矩阵：内层候选比较改走"按列 XOR + popcount"（快路径），逐像素 part_match 仍保留作兜底
    build_colbits();
    std::vector<std::vector<unsigned int>> packed_groups(groups.size());
    std::vector<unsigned char> packed_ready(groups.size(), 0);
    // 注：本轮曾试过「首列哈希预筛」（key = 字模首列位掩码，命中才进二分），
    // 实测 find_str_mem_dict 502→357ms、ocr_dict_mem 505→368ms（约 -29%），
    // 但它要求首列**逐位相等**才继续，而原判据允许「与字库某字相差 ≤ error_tolerance
    // 像素」即命中 —— sim<1 时存在「首列差 1 像素、本应命中却被拒」的漏识别，
    // 属于语义收紧。按"功能不得减弱"的红线**已移除**，保留原二分 + 列位比较路径。

    // 遍历行
    for (py = 0; py < _binary.height - h_min + 1; ++py) {
        // 遍历列
        for (px = 0; px < _binary.width - w_min + 1; ++px) {
            if (_record.at(py, px))
                continue;
            // 检测像素密度
            if (region_sum(px, py, min(px + w_max, _binary.width), min(py + h_max, _binary.height)) <
                cnt_min * sim) // too less
                continue;
            if (region_sum(px, py, px + w_min, py + h_min) > cnt_max * (2 - sim))
                continue;
            point_t pt;
            pt.x = px;
            pt.y = py;
            // 遍历各尺寸组，组内按 bit_cnt 二分定位候选窗口
            for (size_t gi = 0; gi < groups.size(); ++gi) {
                const auto &g = groups[gi];
                rect_t crc;
                crc.x1 = px;
                crc.y1 = py;
                crc.x2 = px + g.w;
                crc.y2 = py + g.h;
                // 边界检查
                if (crc.y2 > _binary.height || crc.x2 > _binary.width)
                    continue;
                // error tolerance：组内 w,h 相同，整组为定值
                const int error_tolerance = static_cast<int>((1 - sim) * g.w * g.h);
                const int cnt_src = region_sum(crc.x1, crc.y1, crc.x2, crc.y2);
                // 组级快速过滤：容限窗口与组内 bit_cnt 范围 [lo, hi] 无交集则整组跳过
                if (cnt_src + error_tolerance < vword[g.begin].info.bit_cnt ||
                    cnt_src - error_tolerance > vword[g.end - 1].info.bit_cnt)
                    continue;
                // 快路径前置：本位置本组只算一次源列位（h<=32 / w<=64 才启用）
                const bool fast = (g.h <= 32 && g.w <= 64);
                unsigned int src_cols[64];
                if (fast) {
                    for (int cx = 0; cx < g.w; ++cx)
                        src_cols[cx] = extract_col(px + cx, py, g.h);
                    if (!packed_ready[gi]) {
                        auto &pk = packed_groups[gi];
                        pk.resize(static_cast<size_t>(g.end - g.begin) * static_cast<size_t>(g.w));
                        for (size_t wi = g.begin; wi < g.end; ++wi)
                            pack_word_cols(vword[wi], &pk[(wi - g.begin) * static_cast<size_t>(g.w)]);
                        packed_ready[gi] = 1;
                    }
                }
                // 组内二分：候选 = bit_cnt ∈ [cnt_src-tol, cnt_src+tol]
                auto lo_it = std::lower_bound(vword.begin() + static_cast<std::ptrdiff_t>(g.begin),
                                              vword.begin() + static_cast<std::ptrdiff_t>(g.end),
                                              cnt_src - error_tolerance,
                                              [](const auto &wd, int v) { return wd.info.bit_cnt < v; });
                auto hi_it = std::upper_bound(vword.begin() + static_cast<std::ptrdiff_t>(g.begin),
                                              vword.begin() + static_cast<std::ptrdiff_t>(g.end),
                                              cnt_src + error_tolerance,
                                              [](int v, const auto &wd) { return v < wd.info.bit_cnt; });
                bool matched = false;
                for (auto wit = lo_it; wit != hi_it; ++wit) {
                    auto &it = *wit;
                    // match
                    int match_error;
                    if (fast) {
                        const unsigned int *wc = packed_groups[gi].data() +
                                                 static_cast<size_t>(wit - vword.begin() - g.begin) * g.w;
                        int err = 0;
                        for (int cx = 0; cx < g.w; ++cx) {
                            err += pc32(src_cols[cx] ^ wc[cx]);
                            if (err > error_tolerance)
                                break;
                        }
                        match_error = err;
                    } else {
                        match_error = part_match(_binary, crc, error_tolerance, it.data.data());
                    }
                    if (match_error > error_tolerance)
                        continue;
                    // final check
                    // check right col is empty/background（判定阈值与精确版统一为 < h/2）
                    int rs = 0;
                    if (crc.x2 < _binary.width) {
                        for (int k = crc.y1; k < crc.y2; k++)
                            rs += _binary.at(k, crc.x2);
                    }
                    if (rs < it.info.h / 2) {
                        if (superset_adjacent_ink(_binary, crc))
                            continue; // 超集子匹配拒绝（同精确版）
                        ocr_rec_t ocr_res;
                        ocr_res.left_top = pt;
                        ocr_res.right_bottom = point_t(crc.x2, crc.y2);
                        ocr_res.text = it.info.name;
                        ocr_res.confidence = static_cast<float>((crc.area() - match_error) / (double)crc.area());
                        ps[pt] = ocr_res;
                        fill_rect(_record, crc);
                        matched = true;
                        break;
                    }
                }
                if (matched)
                    break;
            } // end for groups
        }     // end for j
    }         // end for i
}

void ImageSearchAlgorithms::bin_ocr(const Dictionary &dict, double sim, std::map<point_t, ocr_rec_t> &ps) {
    ps.clear();
    if (dict.words.empty())
        return;
    if (_binary.empty())
        return;
    _record.create(_binary.width, _binary.height);
    memset(_record.data(), 0, sizeof(uchar) * _record.width * _record.height);

    if (sim > 1.0 - 1e-5 || op::ocr::tuning::exact_ocr_forced()) {
        // 批 F（SetExactOcr=1）：忽略调用方给的相似度，强制走逐位精确匹配分支。
        _bin_ocr(dict, ps);
    } else {
        sim = 0.5 + sim / 2;

        _bin_ocr(dict, sim, ps);
    }
}

} // namespace op::image
