#pragma once
#include "ImageSearchAlgorithms.h"
#include "../algorithm/StrMatch.h" // P1 FindStr 增强的匹配内核（纯头文件）
#include "../ocr/OcrService.h"     // vocr_rec_t / vocr_line_ext_t（P0 逐字 JSON 用）
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace op::image {

/*
此类为图像处理，包含以下工作
1.像素比较，查找
2.颜色转化
3.图像定位
4.简单OCR
5....

同一个 ImageSearchService 实例会复用截图和算法工作区，不支持并发调用；
多线程场景应保持每个线程使用独立 Op 对象。
*/
class ImageSearchService : public ImageSearchAlgorithms {
  public:
    // 字库槽位对外范围为 0-99。
    const static int _max_dict = 100;

    ImageSearchService();
    ~ImageSearchService();
    //
    long Capture(const std::wstring &file);

    long CmpColor(long x, long y, const std::wstring &scolor, double sim);

    long FindColor(const wstring &color, double sim, long dir, long &x, long &y);

    long FindColorEx(const wstring &color, double sim, long dir, wstring &retstr);

    long FindMultiColor(const wstring &first_color, const wstring &offset_color, double sim, long dir, long &x,
                        long &y);

    long FindMultiColorEx(const wstring &first_color, const wstring &offset_color, double sim, long dir,
                          wstring &retstr);
    // 图形定位
    long FindPic(const std::wstring &files, const wstring &delta_colors, double sim, long dir, long &x, long &y);
    //
    long FindPicEx(const std::wstring &files, const wstring &delta_colors, double sim, long dir, wstring &retstr,
                   bool returnID = true);

    long FindColorBlock(const wstring &color, double sim, long count, long height, long width, long &x, long &y);

    long FindColorBlockEx(const wstring &color, double sim, long count, long height, long width, wstring &retstr);

    long FindColorBlockExS(const wstring &color, double sim, long count, long height, long width, long mode, wstring &retstr);

    std::wstring GetColor(long x, long y);

    long GetColorNum(const wstring &color, double sim);

    long SetMemDict(int idx, const void *data, long size);

    long SetDict(int idx, const wstring &file);

    // 共享字库（2026-12-09，功能增强规划 阶段一 #2）。
    // name 为空 = 关闭共享。返回 1 开启 / 0 名字非法或关闭成功（沿用项目 0/1 约定，
    // 语义与 op::Op::EnableShareDict 一致：返回"当前是否处于共享状态"）。
    long EnableShareDict(const wstring &name);

    std::wstring GetDict(long idx, long font_index);

    long UseDict(int idx);

    // dict_info 支持多行（换行分隔，每行一条）。**全成功才入库**：任一行解析失败 → 整批不写入并返回 0，
    // 避免「前 499 条进库、第 500 条格式错」这种半成功状态（旧实现逐条调用才会这样）。
    // 返回成功处理的行数：单行成功 = 1（与旧行为一致）；点阵重复的行也是合法输入，照常计数。
    long AddDict(long idx, const wstring &dict_info);

    // 按点阵删除字条（字条靠点阵唯一，名字只是标注）。返回删除条数（0 或 1）。
    long RemoveDict(long idx, const wstring &dict_info);

    long SaveDict(long idx, const wstring &file_name);

    long ClearDict(long idx);

    long GetDictCount(long idx);

    long GetNowDict();

    long SetBinaryPreprocess(long mode, long isolated_threshold, long min_component_area, long bridge_gap);

    long GetBinaryPreprocess(long &mode, long &isolated_threshold, long &min_component_area, long &bridge_gap) const;

    std::wstring FetchWord(rect_t rc, const wstring &color, const wstring &word);

    std::wstring FetchWord(rect_t rc, const wstring &color, double sim, const wstring &word);

    // 取模（单字）：直接基于当前已二值化的 _binary，不再截屏/二值化（GetWordsNoDict 等批量场景用）
    std::wstring FetchWordFromBinary(rect_t rc, const wstring &word);

    long ExtractWordRects(const wstring &color, double sim, long min_word_h, std::vector<rect_t> &rects);

    long ExtractWordRectsEx(const wstring &color, double sim, long min_word_w, long min_word_h, long padding,
                            std::vector<rect_t> &rects);

    long FetchWords(const wstring &color, double sim, const wstring &words, long min_word_h, std::wstring &out_str);

    long FetchWordsEx(const wstring &color, double sim, const wstring &words, long min_word_w, long min_word_h,
                      long padding, std::wstring &out_str);

    long FetchWordsByRects(const wstring &color, double sim, const wstring &words, const std::vector<rect_t> &rects,
                           std::wstring &out_str);

    long GetBinaryPreview(const wstring &color, double sim, std::wstring &out_str);

    long GetWordPreview(const wstring &dict_info, std::wstring &out_str);

    long CheckWordDict(const wstring &dict_info, std::wstring &out_str);

    long NormalizeWordDict(const wstring &dict_info, std::wstring &out_str);

    long RenameWordDict(const wstring &dict_info, const wstring &words, std::wstring &out_str);

    long OCR(const wstring &color, double sim, std::wstring &out_str);

    // 免字库识别：按颜色对(已截入 _src 的)区域做二值化(白字黑底)后再做 OCR。
    // 与 OCR() 的区别：强制先按颜色二值化，适用于彩色背景下隔离指定颜色文字。
    long ocr_auto_color(const wstring &color, double sim, std::wstring &out_str);

    // 单行快模式 ocr_auto_color：颜色二值化后水平投影切行 -> 每行直 rec（跳过 det）。
    // 行定位自动裁掉上下留白（整窗直 rec 会压扁字符致错字），多行区域逐行拼接；
    // 适用于读出区/固定文本，比 det+rec 快。
    long ocr_auto_color_line(const wstring &color, double sim, std::wstring &out_str);

    // 结构化 ocr_auto_color：输出 "x1,y1,x2,y2,conf,text|..."（bbox 已偏移为客户区坐标，相对绑定窗口客户区左上角）。
    long ocr_auto_color_ex(const wstring &color, double sim, std::wstring &out_str);

    // P0（2026-11-20）逐字结构化输出：JSON
    //   [{"text","conf","conf_partial"?,"is_partial","box":[x1,y1,x2,y2],
    //     "partial_chars","chars":[{"ch","conf","x1","x2"}]}]
    // 坐标原图像素系；conf 与旧 API 同一口径（不可与 chars[].conf 互推）。
    // ocr_ex2 与 OcrEx 同源（有字库时走字库匹配，无逐字信息）；ocr_auto_color_ex2 与
    // ocr_auto_color_ex 同源。返回值 = 行数。
    long ocr_ex2(const wstring &color, double sim, std::wstring &out_json);
    long ocr_auto_color_ex2(const wstring &color, double sim, std::wstring &out_json);

    // ===== 图像句柄注册表（2026-11-21，内存直操作一期地基）=====
    // 设计见 docs/2026-11/内存模块优化_图像句柄注册表_方案_20261121.md
    //
    // 目的：让调用方把**自己手上已有的像素**直接交给 op，不必先落盘再读盘。
    // 句柄形态为字符串 "img:<n>"，与既有 "pic:<路径>" 的显示输入风格一致，
    // 因此在 C API / COM 层都是普通 BSTR，客户端零学习成本。
    //
    // 返回空串 = 失败（参数非法 / 尺寸过大 / 注册表已满）。不抛异常。

    // 从原始像素内存注册。fmt: "bgra"(默认) / "bgr" / "gray"；stride<=0 按紧凑排列。
    std::wstring register_image_mem(const void *data, long width, long height, long stride,
                                    const std::wstring &fmt);
    // 从 BMP 字节流注册（自动解析 24/32bpp 与 top-down/bottom-up）。
    std::wstring register_image_bmp(const void *data, long size);
    // 释放单个句柄；返回 1=成功释放，0=句柄不存在。
    long release_image(const std::wstring &handle);
    // 释放全部；返回释放数量。
    long release_all_images();
    // 尺寸查询；成功返回 1 并写 width/height/channels(恒 4，内部统一 BGRA)，否则 0。
    long get_image_size(const std::wstring &handle, long &width, long &height, long &channels);
    // 读回像素。fmt: "raw"(BGRA 紧凑) / "bmp"(带 BMP 头的完整字节流)。
    long get_image_bytes(const std::wstring &handle, const std::wstring &fmt, std::vector<unsigned char> &out);
    // 裁剪并注册为新句柄（深拷贝）；区域自动 clamp，空区域返回空串。
    std::wstring crop_image(const std::wstring &handle, long x, long y, long w, long h);
    // 按句柄取图像快照（2026-11-21 二期公开）。不存在返回 nullptr，锁外使用安全。
    // 二期所有 *FromMem 入口靠它把 "img:<n>" 变成像素，再复用屏幕版实现。
    std::shared_ptr<Image> acquire_image(const std::wstring &handle);

    // 在图像句柄上做多目标查找（复用 P1 的 find_str_batch 内核）。
    // 返回值 = 目标数；句柄无效或 JSON 非法返回 -1。
    long find_str_mem(const std::wstring &handle, const std::wstring &json_targets, double sim,
                      std::wstring &out_json);
    // 注册表当前条目数（诊断用）。
    long image_count();

    // P3（2026-11-21）OCR 分项耗时自省：返回上一次 OCR 的 det/cls/rec 分项毫秒数。
    // 引擎不支持或还没跑过 -> 输出 {"valid":false,...}。返回值 = 1 表示 valid。
    long ocr_last_profile(std::wstring &out_json);

    long OcrEx(const wstring &color, double sim, std::wstring &out_str);

    long FindStr(const wstring &str, const wstring &color, double sim, long &retx, long &rety);

    long FindStrEx(const wstring &str, const wstring &color, double sim, std::wstring &out_str);

    // P1（2026-11-21）FindStr 增强：多目标结构化查找。
    // json_targets 为 JSON 数组，元素可以是字符串（等价 {"text":...}）或对象：
    //   {"id","text","match":"contains|exact|prefix|suffix|regex",
    //    "fuzzy","max_hits","ci","confirmed_only"}
    // 一次 det+rec 后引擎内匹配，返回每目标的全部命中（含字符级精确范围）。
    // 返回值 = 成功解析并执行的目标数；JSON 非法时返回 -1 且 out_json 为空。
    long find_str_batch(const std::wstring &json_targets, const wstring &color, double sim,
                        std::wstring &out_json);

    // P1：单目标增强查找（标量入参，易语言友好）。flags 位定义见
    // docs/2026-11/P1_FindStr增强与P3耗时自省_实施方案.md §2.3。
    // JSON 结构与 find_str_batch 的同名单目标结果一致。返回值 = 命中总数。
    long find_str_ex2(const std::wstring &pattern, long flags, const wstring &color, double sim,
                      std::wstring &out_json);

    // 【2026-12-09】FindStrWithFont：GDI 渲染字形建临时字库，再在截图上滑窗匹配。
    // 不入全局字库槽、不改任何持久状态，纯一次性查询。
    void FindStrWithFont(const std::wstring &text, const std::wstring &font_name, long size, long weight,
                         long italic, long size_tolerance, const std::wstring &color, double sim, long &retx,
                         long &rety, long &ret, std::wstring &ret_xs);

  private:
    // 把 text 的各字符按 size±size_tolerance 渲染成字模，装入 dict；返回条目数。
    long build_font_dict(const std::wstring &text, const std::wstring &font_name, long size, long weight,
                         long italic, long size_tolerance, Dictionary &dict);
    // 在 _binary 上滑窗匹配 dict（bin_ocr 的模糊版语义），命中写入 ps；返回命中数。
    long match_font_dict(const Dictionary &dict, double sim, std::map<point_t, ocr_rec_t> &ps);

    // P1 共用：抓取全图 OCR 行（含逐字）并做匹配。targets 已校验合法。
    long match_targets(const std::vector<op::str_match::Target> &targets, const wstring &color, double sim,
                       std::wstring &out_json);
    // P1 共用：一次 OCR 得到「行文本 + 行框 + 逐字 x 区间」（已客户区化）。
    struct ocr_line_view_t {
        std::wstring text;
        int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
        bool partial = false;
        bool chars_usable = false;                  // chars.size()==text.size() 且非旋转降级
        std::vector<int> cx1, cx2;                  // 与 text 同下标的字符级 x 区间
    };
    bool collect_ocr_lines(const wstring &color, double sim, std::vector<ocr_line_view_t> &lines);

    // 图像注册表内部（2026-11-21）：
    // register_image_shared 把已构造好的 Image 放进注册表并返回句柄（达上限返回空串）；
    // acquire_image 按句柄取 shared_ptr 快照（不存在返回 nullptr，锁外使用安全）。
    std::wstring register_image_shared(std::shared_ptr<Image> img);

    // 智能选路（2026-11-20）：统计 _src 中命中指定颜色（逐通道容差）的像素数。
    // 返回 -1 = 无法探测（空串/@反白等特殊写法），调用方应保守沿用颜色路径。
    // out_total_px 输出总像素数，供调用方算占比。
    long count_color_hits(const wstring &color, int &out_total_px);
    // P0 JSON 构建：把逐字过滤后的结果拼成 JSON。off_x/off_y 为坐标偏移，
    // force_full_width_chars=true 时逐字退化为整行跨度（字库/旋转降级）。
    long build_ocr_json(const vocr_rec_t &res, const vocr_line_ext_t &ext, int off_x, int off_y,
                        int clip_w, int clip_h, bool bbox_known, bool force_full_width_chars,
                        std::wstring &out_json);
    // 字库路径 "x,y,text|..." 旧格式转 JSON（无逐字信息）。
    long legacy_ocr_to_json(const std::wstring &legacy, long count, std::wstring &out_json);
    // 免字库识别（OnnxOcrEngine 直吃 _src 原图，不按颜色二值化）。
    // 供 OCR() 的无字库兜底分支、以及 OcrAuto / OcrAutoFromFile 共用。
    long OcrFree(double sim, std::wstring &out_str);

  public:
    long OcrAuto(double sim, std::wstring &retstr);

    long OcrFromFile(const wstring &files, const wstring &color, double sim, std::wstring &retstr);

    // 文件版 ocr_auto_color：读取图片到 _src 后按颜色二值化再做免字库 OCR（与 ocr_auto_color 同源）。
    long ocr_auto_color_from_file(const wstring &files, const wstring &color, double sim, std::wstring &retstr);

    long OcrAutoFromFile(const wstring &files, double sim, std::wstring &retstr);

    long FindLine(const wstring &color, double sim, wstring &retStr);

    // 带阈值 + 去噪的找线：峰值点数 < min_points 时清空 retstr（根治幻觉线）。
    long FindLineExS(const wstring &color, double sim, long min_points, wstring &retStr);

    long LoadPic(const wstring &files);

    long FreePic(const wstring &files);

    // 清空进程级图片缓存（FindPic 自动缓存与 LoadPic/LoadMemPic 显式加载共用）。
    long clear_pic_cache();

    // 设置进程级图片缓存条目上限；max_count<=0 表示不设上限。默认 500，满时整体清空重存。
    void set_pic_cache_max(long max_count);

    long LoadMemPic(const wstring &file_name, void *data, long size);

    long GetPicSize(const wstring &file_name, long *x, long *y);

    void str2binaryfbk(const wstring &color);

    // OCR 颜色路径预放大倍率：<=1 关闭，建议 2~3。大图会被内部上限自动降级。
    void SetOcrPreScale(double k) { _ocr_pre_scale = (k > 1.0 && k <= 4.0) ? k : 1.0; }
    double GetOcrPreScale() const { return _ocr_pre_scale; }
    // OCR 颜色路径桥接开关（默认关，需配合 SetOcrPreScale>1 才安全）。
    void SetOcrBridge(bool on) { _ocr_bridge = on; }
    bool GetOcrBridge() const { return _ocr_bridge; }
    // OCR 自动挑色开关（默认关）：OcrAutoColorLine 颜色留空时，自动从图内挑文字主色
    // 再按颜色二值化识别；挑不到回退原图直识。填了颜色时本开关不影响（指定色优先）。
    void SetOcrAutoPickColor(bool on) { _ocr_auto_pick_color = on; }
    bool GetOcrAutoPickColor() const { return _ocr_auto_pick_color; }
    // OCR 帧 memo 开关（2026-11-26，默认关）：轮询场景（画面未变时反复对同一区域 OCR）
    // 命中时直接返回上次结果，跳过 det+rec/字库匹配。SetOcrEngine 传 --ocr_memo=1 开启。
    void SetOcrMemoEnabled(bool on) { _ocr_memo_enabled = on; }
    bool GetOcrMemoEnabled() const { return _ocr_memo_enabled; }
    // memo 命中/未命中累计（诊断用，验证 memo 是否生效）。
    long ocr_memo_hits() const { return _ocr_memo_hits; }
    long ocr_memo_misses() const { return _ocr_memo_misses; }

  private:
    // SetDict/SetMemDict 写入全局字库槽；AddDict/ClearDict 写入对象私有槽。
    Dictionary _private_dicts[_max_dict];
    bool _private_dict_overrides[_max_dict];
    // 当前字库索引
    int _curr_idx;
    long _binary_preprocess_mode;
    long _binary_isolated_threshold;
    long _binary_min_component_area;
    long _binary_bridge_gap;
    // OCR 颜色路径的预放大倍率：在**二值化之前**放大 _src，识别完把坐标除回。
    // 1.0 = 关闭（历史行为）。二值化是不可逆的阈值判决，先二值化再放大补不回
    // 被判成背景的抗锯齿边缘，所以放大必须发生在 str2binaryfbk 之前。
    // 只作用于免字库分支：字库模板按原尺寸制作，放大后模板匹配会失效。
    double _ocr_pre_scale;
    // OCR 颜色路径是否启用单像素桥接（补断笔）。默认关：1px 缝在原尺度上会把相邻
    // 笔画/相邻字粘成一团（实测命中数从 26/30 掉到 1/56），必须先放大再考虑桥接。
    bool _ocr_bridge;
    // OCR 自动挑色开关（默认关）。见 SetOcrAutoPickColor。
    bool _ocr_auto_pick_color;

    // ===== OCR 帧 memo（2026-11-26）=====
    // 单槽结果缓存：key = (入口 kind, color, sim, _src 像素 FNV-1a, 引擎代次, 字库代次, 设置指纹)。
    // 轮询场景画面未变时直接返回上次结果，跳过 det+rec（百毫秒级 → <1ms）。
    // 默认关（SetOcrEngine 传 --ocr_memo=1 开启）：开启期间字库/引擎/识别设置任何变更
    // 都会使指纹失配，不会返回过期结果。实例本身不支持并发调用（见类头注释），无需加锁。
    bool _ocr_memo_enabled = false;
    bool _ocr_memo_valid = false;
    uint64_t _ocr_memo_hash = 0;                 // _src 像素 FNV-1a（w*h*4 字节）
    unsigned long long _ocr_memo_engine_gen = 0; // OcrService 引擎代次
    unsigned long long _ocr_memo_dict_gen = 0;   // 字库内容代次（文件级全局原子）
    std::string _ocr_memo_kind;
    std::wstring _ocr_memo_color;
    double _ocr_memo_sim = 0;
    // 设置指纹：当前字库槽 + 颜色路径三开关 + 二值化预处理四参数（变更即失配，无需手动失效）。
    int _ocr_memo_dict_idx = -1;
    // 批 F（2026-12-11）：OCR 8 项参数 + 字典密码的指纹。任一项变化都必须让帧 memo 失配，
    // 否则"改完参数还命中旧缓存"，参数看起来就像没生效。
    uint64_t _ocr_memo_tuning_fp = 0;
    double _ocr_memo_pre_scale = 1.0;
    bool _ocr_memo_bridge = false;
    bool _ocr_memo_auto_pick = false;
    long _ocr_memo_bp_mode = 0, _ocr_memo_bp_iso = 0, _ocr_memo_bp_area = 0, _ocr_memo_bp_gap = 0;
    long _ocr_memo_ret = 0;
    std::wstring _ocr_memo_out;
    long _ocr_memo_hits = 0, _ocr_memo_misses = 0;
    uint64_t ocr_memo_hash_src() const;
    bool ocr_memo_match(const char *kind, const wstring &color, double sim) const;
    void ocr_memo_store(const char *kind, const wstring &color, double sim, long ret, const std::wstring &out);
    long ocr_memo_wrap(const char *kind, const wstring &color, double sim, std::wstring &out,
                       const std::function<long(std::wstring &)> &work);

  public:
    // 当前目录
    wstring _curr_path;
    // 是否允许 FindPic 自动缓存本地文件；LoadPic/LoadMemPic 属于显式加载，不受此开关影响。
    int _enable_cache;

  private:
    // RETURN TYPE 0:word colors info; 1:bk color info
    int str2colordfs(const wstring &color_str, std::vector<color_df_t> &colors);
    int str2colordfs(const wstring &color_str, std::vector<color_df_t> &colors, std::vector<bool> *explicit_dfs);
    void parse_multi_color_args(const wstring &first_color, const wstring &offset_color,
                                std::vector<color_df_t> &vfirst_color, std::vector<pt_cr_df_t> &voffset_cr);
void str2binaryfbk(const wstring &color, double sim, int implicit_df_override = -1);
    void str2pointbinaryfbk(const wstring &color);
    void str2pointbinaryfbk(const wstring &color, double sim);
    // mode_override >= 0 时临时用该模式（OCR 颜色路径固定传 3：去孤立点 + 去小块 + 桥接断笔），
    // 负值走成员 _binary_preprocess_mode（字库路径的既有行为）。
    void ApplyBinaryPreprocess(int mode_override = -1);
    // OCR 预放大：放大 _src 供二值化，返回实际倍率（1.0 = 未放大）。
    // 调用方必须成对调用 end_ocr_upscale 恢复 _src，否则后续 FindPic 等会拿到放大图。
    double begin_ocr_upscale(Image &saved_src);
    void end_ocr_upscale(Image &saved_src);
    // 把识别结果的坐标从放大空间除回原图空间（res 的框 + ext 的逐字 x）。
    void scale_ocr_result(vocr_rec_t &res, vocr_line_ext_t &ext, double inv) const;
    long FetchWordsFromBinary(const wstring &words, const std::vector<rect_t> &rects, std::wstring &out_str);
    std::shared_ptr<Dictionary> ActiveDict(int idx);
    Dictionary &MutablePrivateDict(int idx);
    void str2colors(const wstring &color, std::vector<color_t> &vcolor);
    // vmatches 是算法层使用的裸指针视图，holders 负责延长共享缓存对象的生命周期。
    void files2mats(const wstring &files, std::vector<PicMatchTemplate *> &vmatches, std::vector<wstring> &vstr,
                    std::vector<std::shared_ptr<Image>> &holders,
                    std::vector<std::shared_ptr<PicMatchTemplate>> &match_holders);
    // FindPic/FindPicEx 共用的入口准备结果：模板视图 + 名称 + 生命周期持有者 + delta 偏色。
    struct find_pic_ctx_t {
        std::vector<PicMatchTemplate *> vmatches;
        std::vector<wstring> vpic_name;
        std::vector<std::shared_ptr<Image>> holders;
        std::vector<std::shared_ptr<PicMatchTemplate>> match_holders;
        color_t dfcolor;
    };
    // files2mats + delta 偏色解析 + sim 域变换（0.5+sim/2），FindPic/FindPicEx 共用。
    void prepare_find_pic(const wstring &files, const wstring &delta_colors, double &sim, find_pic_ctx_t &ctx);
};

} // namespace op::image
