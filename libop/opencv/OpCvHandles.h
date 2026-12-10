#pragma once

#include <opencv2/core.hpp>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>

// 进程级图像句柄池：存储 cv::Mat，返回单调递增、永不复用的 int64_t 句柄。
//
// 设计取舍：
// - 句柄上限 4096（kMaxHandles），超限 insert 返回 0（失败）。进程级泄漏在此变成显式失败，
//   而不是慢慢吃满内存；调用方拿到 0 就该 Release 自己手里的旧句柄。
// - 句柄单调递增、永不复用：Release 之后的陈旧句柄必然查找失败，这是反向断言的地基
//   （复用句柄会让「陈旧句柄必须失败」这条契约无法成立）。
// - dtype 对外口径：0=uint8 / 1=int32 / 2=float32 / 3=float64（与 OpenCV depth 解耦，
//   便于宿主语言只认一套数字）。
// - 线程安全：std::shared_mutex。get / get_data / size 走 shared_lock（读），
//   insert / release 走 unique_lock（写）。
// - get() 返回 cv::Mat 浅拷贝：引用计数保活，调用方持有期间即便并发 Release 也不会 UAF。
// - get_data() 返回池内数据的裸指针，生命周期与池内 cv::Mat 绑定：Release 后立即失效。

typedef int64_t op_cv_handle;

namespace opcv {

// dtype（对外口径）↔ OpenCV depth 互转；非法输入返回 -1。
int opDepthFromDtype(int dtype);
int opDtypeFromDepth(int depth);

class OpCvHandlePool {
public:
    static OpCvHandlePool &instance();

    // 插入 mat（空 mat 拒绝），返回句柄（≥1）；超上限或失败返回 0。
    op_cv_handle insert(cv::Mat mat);

    // 获取 mat 的浅拷贝（引用计数保活）；句柄无效返回空 mat。
    cv::Mat get(op_cv_handle h);

    // 获取池内数据的裸指针；句柄无效返回 nullptr。
    // 生命周期契约：Release 后指针立即失效，调用方必须在 Release 前使用完毕。
    void *get_data(op_cv_handle h);

    // 就地替换句柄内容（句柄 id 不变，语义同「写回输出参数」）；句柄无效返回 false。
    // 用途：OpCvToGrayEx / OpCvThresholdEx 这类「输入句柄 + 输出句柄」的接口，
    // 调用方先造一个占位句柄，运算成功后其内容被替换 —— 运算失败时这里不会被调到，
    // 于是「失败不动输出」由调用侧结构保证，而不是靠回滚。
    bool replace(op_cv_handle h, cv::Mat mat);

    // 释放句柄；成功返回 true，句柄无效（含已释放）返回 false。
    bool release(op_cv_handle h);

    // 当前池内句柄数（诊断用）。
    size_t size() const;

    // 句柄上限（诊断用）。
    static size_t capacity();

private:
    OpCvHandlePool() = default;
    OpCvHandlePool(const OpCvHandlePool &) = delete;
    OpCvHandlePool &operator=(const OpCvHandlePool &) = delete;

    std::atomic<int64_t> next_handle_{1};
    mutable std::shared_mutex mutex_;
    std::unordered_map<int64_t, cv::Mat> pool_;
    static constexpr size_t kMaxHandles = 4096;
};

// 从文件读入 cv::Mat（中文/日文路径可用）。
// flags <= 0 视为 IMREAD_UNCHANGED（保留原通道数），flags > 0 原样透传给 cv::imdecode。
bool imreadToMat(const std::wstring &file_path, int flags, cv::Mat &out);

// 从裸内存构造 cv::Mat（深拷贝，调用方 buffer 生命周期与本池解耦）。
// channels 必须是 1/3/4；dtype 见上。
cv::Mat matFromBuffer(const void *data, int width, int height, int channels, int dtype);

// ---- 批次 D-2b（2026-12-10）：句柄化运算的落地助手 ----

// 把 mat 编码后落盘（中文/日文路径可用，宽字符 fopen）。编码格式由扩展名决定，
// 扩展名缺失或不认识按 .png 编码。mat 为空或任何一步失败返回 false。
bool imwriteFromMat(const std::wstring &file_path, const cv::Mat &mat);

// 从裸内存解码成 cv::Mat。flags <= 0 视为 IMREAD_UNCHANGED（保留原通道数），
// 其余原样透传给 cv::imdecode。data 为空 / len <= 0 / 解码失败一律返回空 mat。
cv::Mat imdecodeToMat(const void *data, int len, int flags);

// RGB hex（0xRRGGBB，与 OP 对外口径一致）→ 与目标通道数匹配的 cv::Scalar：
// 3/4 通道按 BGR(A) 排列（内部是 BGRA），1 通道按 BT.601 亮度取灰度。
cv::Scalar scalarFromRgbHex(int rgb, int channels);

// 按 spec 串在 img 上**就地**绘制图元（img 必须是 8U 的 1/3/4 通道）。
// spec 以 ';' 分隔多个图元，每个图元形如 `kind=args`：
//   rect=x,y,w,h     —— 矩形（w/h 是宽高，含左上角）
//   line=x1,y1,x2,y2 —— 直线
//   circle=cx,cy,r   —— 圆
//   text=x,y|内容     —— 文字（Hershey 字体，只支持 ASCII；中文请用 OCR/绘制图元替代）
// 先整体解析、全部合法才逐个绘制：任何一个图元解析失败都返回 false 且**不修改 img**
// （调用方的图不能被写坏一半）。
bool applyDrawSpec(cv::Mat &img, const std::wstring &spec, int color_rgb, int thickness);

} // namespace opcv
