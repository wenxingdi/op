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
    // 透明图匹配
    template <bool nodfcolor>
    long trans_match(long x, long y, Image *timg, color_t dfcolor, const vector<uint> &points, int max_error);
    // 灰度匹配
    long real_match(long x, long y, ImageBin *timg, int tnorm, double sim);
    // 记录和
    void record_sum(const ImageBin &gray);
    //[x1,x2),[y1,y2)
    int region_sum(int x1, int y1, int x2, int y2);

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

    // 垂直方向投影,投到x轴
    void binshadowx(const rect_t &rc, std::vector<rect_t> &out_put);
    // 水平方向投影，投到(y)轴
    void binshadowy(const rect_t &rc, std::vector<rect_t> &out_put);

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
    void get_rois(int min_word_h, std::vector<rect_t> &vroi);
    void get_rois(int min_word_w, int min_word_h, int padding, std::vector<rect_t> &vroi);
    // ocr识别，返回识别到的字及对应坐标

    void bin_ocr(const Dictionary &dict, double sim, std::map<point_t, ocr_rec_t> &ps);

  public:
    Image _src;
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
