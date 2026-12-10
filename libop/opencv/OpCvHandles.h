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

} // namespace opcv
