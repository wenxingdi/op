#pragma once
#ifndef OP_IMAGE_IMAGE_SEARCH_ALGORITHMS_H_
#define OP_IMAGE_IMAGE_SEARCH_ALGORITHMS_H_
/*
常见的图像算法，例如图像查找，颜色序列匹配（多点着色）
由于ocr与图像查找类似，故也在类ImageLoc中实现
*/
#include "../base/Types.h"
#include "../ocr/Dictionary.h"
#include "../image/BitFunctions.h"
#include "../image/Color.h"
#include "../base/ThreadPool.h"
#include <string>
#include <vector>
#include <memory>
#include <algorithm> // clear_sum_borders 用 std::fill（原本靠 .cpp 里间接包含，移进头文件后要显式带）

namespace op::image {

using namespace op::ocr;

inline int HEX2INT(wchar_t c) {
    if (L'0' <= c && c <= L'9')
        return c - L'0';
    if (L'A' <= c && c <= L'Z')
        return c - L'A' + 10;
    if (L'a' <= c && c <= L'z')
        return c - L'a' + 10;
    return 0;
}

using img_names = std::vector<std::wstring>;
struct PicMatchTemplate {
    // image 由缓存层持有，这里只保存匹配阶段需要的视图和派生数据。
    Image *image = nullptr;
    int transparent_count = 0;
    int gray_norm = 0;
    ImageBin gray;
    vector<uint> transparent_points;
};

// 检查是否为透明图
int check_transparent(Image *img);
// 获取匹配点
void get_match_points(const Image &img, vector<uint> &points, int transparent_count = 0);
// 预处理找图模板，避免同一张图在多次查找时重复转灰度或提取透明点。
void build_pic_match_template(Image &img, PicMatchTemplate &match);

// 积分图只依赖第 0 行与第 0 列作为零边界：填充循环只写行 1..h、列 1..w，
// region_sum 的四角取值也只在 [0,w]x[0,h] 内。因此不必清整图（1600x900 要写 5.7MB），
// 只清这两条边（w+1+h 个 int，约 10KB），被写的格子集合与被读的零值集合都与整图清零完全相同。
inline void clear_sum_borders(Image &sum) {
    const int w = sum.width;  // = gray.width + 1
    const int h = sum.height; // = gray.height + 1
    int *row0 = sum.ptr<int>(0);
    std::fill(row0, row0 + w, 0);
    for (int y = 1; y < h; ++y)
        sum.ptr<int>(y)[0] = 0;
}

// ---- 灰度图 + 积分图：两种指令集实现（2026-12-13 perf6）----
// 两者语义逐位相同：灰度 = (R*299 + G*587 + B*114 + 500) / 1000（整数除法），
// 同一趟遍历里做行内前缀和并叠加到上一行；行尾不足一个向量的像素走标量补扫。
// 拆成两个自由函数的目的有两条，缺一不可：
//   1) 运行时分派：AVX2 版单独一个翻译单元、单独以 /arch:AVX2 编译，
//      老机器上只有 SSE2 时**绝不会执行到 VEX 指令**（执行到就直接 #UD）；
//   2) 可对拍：等价性测试会把两版在同一份图上各跑一遍，逐字节比较 _gray 与 _sum。
// 参数是输出缓冲而不是成员，正是为了让测试能并排跑两份结果。
void build_gray_and_sum_sse2(ImageBin &gray, Image &sum, const Image &src4);
void build_gray_and_sum_avx2(ImageBin &gray, Image &sum, const Image &src4);
// AVX2 是否真的能用：CPUID.7.0:EBX[5] + OSXSAVE + XCR0 的 YMM 位。
// 少查 XCR0 是老坑：CPU 支持但系统没开 YMM 上下文保存时，AVX2 指令仍然 #UD。
bool gray_sum_avx2_supported();
// 像素值求和
int inline sum(uchar *begin, uchar *end) {
    int s = 0;
    while (begin != end)
        s += *begin++;
    return s;
}

struct gray_diff_t {
    gray_diff_t(color_df_t const &cd) : gray(cd.color.toGray()), diff(cd.df.toGray()) {
    }
    unsigned char gray;
    unsigned char diff;
};

/*
此类用于实现一些图像功能，如图像定位，简单ocr等
*/
class ImageSearchAlgorithms {
  public:
    const static int _max_return_obj_ct = 1800;

    using vcolor_diff_t = vector<color_df_t>; // rgb color-diff
    using vgray_diff_t = vector<gray_diff_t>; // gray

    ImageSearchAlgorithms();

    ~ImageSearchAlgorithms();

    // brief:输入图像，建立图形矩阵,在图像操作前调用
    // image_data:	4子节对齐的像素指针
    // widht:		图像宽度
    // hegith:		h
    // x1,y1,x2,y2 拷贝区域
    // type:			输入类型,type=0表示正常输入，为-1时表示倒置输入
    // long input_image(byte* psrc, int cols, int height,long x1,long y1,long x2,long y2, int type = 0);

    void set_offset(int x1, int y1);

    long is_valid(long x, long y) {
        return x >= 0 && y >= 0 && x < _src.width && y < _src.height;
    }

    long GetPixel(long x, long y, color_t &cr);

    long CmpColor(color_t color, std::vector<color_df_t> &colors, double sim);

    long FindColor(std::vector<color_df_t> &colors, double sim, int dir, long &x, long &y);

    long FindColorEx(std::vector<color_df_t> &colors, double sim, int dir, std::wstring &retstr);

    long FindColorNum(std::vector<color_df_t> &colors, double sim);

    long FindMultiColor(std::vector<color_df_t> &first_color, std::vector<pt_cr_df_t> &offset_color, double sim,
                        long dir, long &x, long &y);

    long FindMultiColorEx(std::vector<color_df_t> &first_color, std::vector<pt_cr_df_t> &offset_color, double sim,
                          long dir, std::wstring &retstr);

    // 找图只有一套实现：预处理模板 + 线程池分块扫描（PicMatchTemplate* 重载）。
    // 服务层经 files2mats 走缓存的 PicMatchTemplate，非线程版与裸 Image* 重载已无调用方，已删除
    // （2026-10-15 精简批），消除双份维护源。
    long FindPicTh(std::vector<PicMatchTemplate *> &pics, color_t dfcolor, double sim, long dir, long &x, long &y);

    long FindPicExTh(std::vector<PicMatchTemplate *> &pics, color_t dfcolor, double sim, long dir, vpoint_desc_t &vpd);

    long FindColorBlock(long count, long height, long width, long &x, long &y);

    long FindColorBlockEx(long count, long height, long width, std::wstring &retstr);

    // mode=0 raw（兼容 FindColorBlockEx）；mode=1 重合窗口聚类合并，返回各簇左上角。
    long FindColorBlockExS(long count, long height, long width, long mode, std::wstring &retstr);

    long Ocr(Dictionary &dict, double sim, std::wstring &ret_str);

    long OcrEx(Dictionary &dict, double sim, std::wstring &out_str);

    long FindStr(std::map<point_t, ocr_rec_t> &ps, const vector<wstring> &vstr, long &retx, long &rety);

    long FindStrEx(std::map<point_t, ocr_rec_t> &ps, const vector<wstring> &vstr, std::wstring &out_str);
    // 描述：查找目标图像中的直线
    // 输出：outStr:直线描述[法线角度，直线到原点的距离];ret:该直线上的点的数量
    long FindLine(std::wstring &outStr);

  private:
    // ---- 点阵 OCR 的"按列位打包"加速（2026-12-10 提效）----
    // 字库点阵按**列**存位（word1_t::data 就是 x 外层、y 内层的位流），而 _binary 是行优先
    // 字节图。原先逐像素比较等于"每列 h 次取位+比较"，一笔候选字要 w*h 次。这里把二值图预先
    // 转成"每列一个 32 位字"的位矩阵，于是每列只需 一次打包 + 一次 popcount(XOR) 就知道该列
    // 有几个像素不同 —— 宽度方向变成每列 1~2 个指令，实测模糊 OCR 4~6 倍。
    // 只对 h<=32 且 w<=64 的字条启用（点阵字库实际全在此范围内），其余走原逐像素实现。
    //
    // 2026-12-12 合并：本优化在 opt2（模糊匹配 popcount 路线）与 master（精确匹配全等路线）
    // 上各演进了一版，此处统一保留 master 版 _colbits/extract_col（下文 182 行起），
    // 因为精确匹配路径依赖其"调用方自行掩码"的语义，且带 _colbits_words==0 空值防御。

    // 透明图匹配
    template <bool nodfcolor>
    long trans_match(long x, long y, Image *timg, color_t dfcolor, const vector<uint> &points, int max_error);
    // 灰度匹配。
    // reject_slack / maxErr 是循环不变量（只依赖模板的 gray_norm 与 sim），由调用方在模板循环外
    // 一次算好传入：原先每扫描位置重算 `(double)tnorm*(1.0-sim)` 与 `(int)((1.0-sim)*tnorm)`，
    // 1600x900 区域每模板约 136 万次、8 模板约 1090 万次。表达式与求值顺序完全不变，逐位等价。
    long real_match(long x, long y, ImageBin *timg, int tnorm, double sim, double reject_slack, int maxErr);
    // 记录和
    void record_sum(const ImageBin &gray);
    // 单趟同时算出灰度图 _gray 与积分图 _sum。
    // 把原来两步（fromImage4 逐像素转灰度、record_sum 再扫一遍累加）合并成一次数据遍历：
    // 每行先算灰度并用行内累加器做前缀和，再叠加到上一行。语义与
    // `_gray.fromImage4(src); record_sum(_gray);` 逐位等价（浮点无关，纯整数运算），
    // 但少了一整趟 4MB 级内存读取，实测 1366x768 前缀开销 2.83ms -> 1.11ms（2.5x）。
    void build_gray_and_sum(const Image &src4);

    // ---- 找图灰度/积分图缓存（2026-12-13 perf5）----
    // 背景：`build_gray_and_sum(_src)` 占单模板 find_pic 总耗时的 63%（1600x900 空模板集
    // 1.148ms / 单模板 1.813ms）。它对**源图**做一次全图遍历，而 `img:` 内存版的一个常见
    // 写法是「同一张截图 + 循环换模板反复 find_pic_from_mem」—— 像素完全没变，却每次都重建。
    // 缓存命中即跳过重建，端到端只剩扫描成本。
    //
    // 命中判据必须同时成立（缺一就会拿到脏数据，甚至因 _sum 尺寸不符而越界读）：
    //   1) 源图身份：pdata + width + height 相同；
    //   2) 源图内容代次 _src_epoch 未变（任何改写 _src 像素的入口都会 mark_src_dirty）；
    //   3) 缓冲未被别的算法改写：_gs_token 与建缓存时一致
    //      （record_sum / bgr2binarybk / FindLine 三个写者各自 +1，见 .cpp 里的 invalidate 调用）；
    //   4) 尺寸自洽：_gray == 源图尺寸、_sum == 源图尺寸 + 1（纯防御，挡住尺寸被换掉的脏缓冲）。
    //
    // 线程：与非缓存版同样的前提 —— 同一 ImageSearchService 上的并发 find_pic 本来就会互相
    // 覆写 _gray/_sum（实例不是线程安全的），缓存不新增这一约束。
    void ensure_gray_and_sum();
    bool _gs_valid = false;
    const unsigned char *_gs_pdata = nullptr;
    int _gs_w = 0;
    int _gs_h = 0;
    uint64_t _gs_src_epoch = 0;
    uint64_t _gs_token = 0;    // _gray/_sum 内容代次，任何非缓存写者都要 +1
    uint64_t _gs_built = 0;    // 建缓存时的 _gs_token
    // 命中/未命中计数（公开：单测与探针要判断"缓存是否真的生效"，不能靠计时 —— 计时
    // 在 1ms 量级上与噪声同阶，判不出"命中了"还是"碰巧快"）。
    uint64_t _gs_hits = 0;
    uint64_t _gs_misses = 0;
    //[x1,x2),[y1,y2)
    // 内联到 header：这是找图内层循环里每个扫描位置都要调一次的判据函数
    // （1600x900 区域约 144 万次）。原先定义在 .cpp 里，跨翻译单元无法内联，
    // 每个位置多付一次函数调用开销；移进头文件后由编译器在 real_match / trans_match
    // 的调用点上内联展开，语义与实现逐位不变（纯 4 次积分图取值加减）。
    inline int region_sum(int x1, int y1, int x2, int y2) const {
        const int *base = reinterpret_cast<const int *>(_sum.pdata);
        const int stride = _sum.width;
        const int *row_lo = base + static_cast<size_t>(y1) * stride;
        const int *row_hi = base + static_cast<size_t>(y2) * stride;
        return row_hi[x2] - row_hi[x1] - row_lo[x2] + row_lo[x1];
    }

    // 点阵 OCR 精确匹配的列位打包（快路径）：把 _binary 按列打成 32 位字，
    // 候选比较从"逐像素查位"退化为"逐列整字全等"，比较结果与 full_match 逐位等价。
    // 只在 h<=32 && w<=64 时启用，其余尺寸仍走 full_match。
    std::vector<unsigned int> _colbits; // width * _colbits_words 个字
    int _colbits_words = 0;
    void build_colbits();
    // 取 _binary 第 x 列、起点 py 的列位窗口（bit(y) 对应行 py+y）。
    // 返回 32 位窗口，其中只有低 h(h<=32) 位属于目标区域，调用方必须自行掩码。
    // 防御：_colbits 没建过（_colbits_words == 0）时直接返回 0，而不是拿 null
    // data() 做指针算术再解引用。当前唯一调用方（精确 _bin_ocr）一定先
    // build_colbits()，这条分支到不了；但 extract_col 是类内可复用的小工具，
    // 不该依赖"调用方记得先建"这种隐含约定。
    unsigned int extract_col(int x, int py, int h) const {
        (void)h;
        if (_colbits_words == 0)
            return 0;
        const unsigned int *col =
            _colbits.data() + static_cast<size_t>(x) * static_cast<size_t>(_colbits_words);
        const int w0 = py >> 5;
        const int sh = py & 31;
        unsigned int v = col[w0] >> sh;
        if (sh != 0 && w0 + 1 < _colbits_words)
            v |= col[w0 + 1] << (32 - sh);
        return v;
    }

    int get_bk_color(inputbin bin);

    // 批 F（2026-12-11）：no_dict=true 走"免字库路径"的间距覆盖值
    // （SetRowGapNoDict / SetColGapNoDict），false 用通用值（SetMinRowGap / SetMinColGap）；
    // 两者都没设置时退回原有硬编码常量，逐位保持历史行为。
    // 垂直方向投影,投到x轴
    void binshadowx(const rect_t &rc, std::vector<rect_t> &out_put, bool no_dict = false);
    // 水平方向投影，投到(y)轴
    void binshadowy(const rect_t &rc, std::vector<rect_t> &out_put, bool no_dict = false);

    // ocr 完全匹配模式
    void _bin_ocr(const Dictionary &dict, std::map<point_t, ocr_rec_t> &ps);
    // ocr 模糊匹配模式
    void _bin_ocr(const Dictionary &dict, double sim, std::map<point_t, ocr_rec_t> &ps);

  public:
    /*
    if(abs(cr-src)<=df) pixel=1;
    else pixel=0;
    */
    void bgr2binary(vector<color_df_t> &colors);
    // 二值化 auto
    void bgr2binarybk(const vector<color_df_t> &bk_colors);
    // 图像裁剪
    bool bin_image_cut(int min_word_h, const rect_t &inrc, rect_t &outrc);
    // no_dict 同 binshadowx/binshadowy（免字库路径的间距覆盖值）。
    void get_rois(int min_word_h, std::vector<rect_t> &vroi, bool no_dict = false);
    void get_rois(int min_word_w, int min_word_h, int padding, std::vector<rect_t> &vroi, bool no_dict = false);
    // ocr识别，返回识别到的字及对应坐标

    void bin_ocr(const Dictionary &dict, double sim, std::map<point_t, ocr_rec_t> &ps);

  public:
    // 把 _src 设为对 img 的零拷贝借用视图，并持有 img 的生命周期（shared_ptr）。
    // 用于找图入口：原先 `_src = *img` 是整图深拷贝（1600x900 约 5.6ms），
    // 而找图内层扫描对整图 144 万个位置只需约 0.6ms —— 拷贝占整体开销的九成以上。
    // 借用后 _src 与 img 共享像素，任何写入路径（create/release）都会因为
    // owns_data=false 而自动退回"新分配"，不会 free 别人的缓冲。
    void set_borrowed_source(std::shared_ptr<Image> img) {
        // 代次只在**真的换了源图**时推进。必须这么判：`img:` 内存版的每个 C API 调用都会
        // 重新绑定一次（with_mem_region -> bind_image_region -> 本函数），而绝大多数循环
        // 反复搜索的是**同一个句柄**（像素没变）。无条件 +1 会让缓存命中率恒为 0，
        // 等于白加一层（实测：首版就是这样，bench 命中率为 0）。
        const bool source_changed = img != _src_holder || img == nullptr || img->pdata != _src.pdata;
        _src_holder = std::move(img);
        if (_src_holder && !_src_holder->empty())
            _src.borrow(_src_holder->width, _src_holder->height, _src_holder->pdata);
        else
            _src.release();
        if (source_changed)
            mark_src_dirty();
    }

    Image _src;
    // 源图像素内容代次：任何**改写 _src 像素**的入口（截屏、读文件、裁剪拷贝、借用切换、
    // OCR 预放大换图/还原）都必须 mark_src_dirty()，否则找图的灰度/积分图缓存会拿到
    // 上一帧的结果（表现为"换了画面还按旧画面找"，且不报错）。
    // 屏幕模式下每次截屏都会推进它 —— 所以缓存在屏幕模式**永不命中**（这是设计，不是缺陷：
    // 每帧像素都不同，命中就意味着拿旧帧结果）。
    uint64_t _src_epoch = 0;
    void mark_src_dirty() {
        ++_src_epoch;
    }

    // _gray / _sum 被挪作它用（record_sum / bgr2binarybk / FindLine）后必须调用：
    // 内容代次 +1，令找图的灰度/积分图缓存全部失效。公开是因为单测要验证这条失效路径，
    // 且未来新增的写者可能写在这个类之外。
    void invalidate_gray_sum_cache() {
        ++_gs_token;
    }
    // 缓存命中统计（单测/探针用：1ms 量级的分辨率下计时判不出"命中"，只能数次数）。
    uint64_t gray_sum_cache_hits() const {
        return _gs_hits;
    }
    uint64_t gray_sum_cache_misses() const {
        return _gs_misses;
    }
    // _src 借用时的源图所有者（借用期间保证像素不被释放）。空 = _src 自有缓冲。
    std::shared_ptr<Image> _src_holder;
    ImageBin _gray;
    ImageBin _record;
    ImageBin _binary;
    Image _sum;
    // 起始点
    int _x1, _y1;
    // 偏移
    int _dx, _dy;

  private:
    ThreadPool m_threadPool;
};

} // namespace op::image

#endif // OP_IMAGE_IMAGE_SEARCH_ALGORITHMS_H_
