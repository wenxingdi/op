#include "OpCvHandles.h"

#include <opencv2/imgcodecs.hpp>

#include <cstdio>
#include <cstring>
#include <vector>

// 设计取舍（详见 OpCvHandles.h 顶部注释）：
// 1) 句柄单调递增、永不复用 —— 陈旧句柄必然查找失败，这是反向断言的地基。
// 2) 池上限 4096：超限插入返回 0。进程级泄漏在这里变成显式失败而不是慢慢吃满内存。
// 3) get() 返回 cv::Mat 浅拷贝：引用计数保活，调用方持有期间即便并发 release 也不会 UAF
//    （release 只从表里摘除，最后一个引用析构时才真正释放像素）。
// 4) get_data() 返回裸指针，生命周期与池内 cv::Mat 绑定：Release 后立即失效。

namespace {

// dtype（对外口径）→ OpenCV depth。0=uint8 1=int32 2=float32 3=float64。
int depthFromDtype(int dtype) {
    switch (dtype) {
    case 0:
        return CV_8U;
    case 1:
        return CV_32S;
    case 2:
        return CV_32F;
    case 3:
        return CV_64F;
    default:
        return -1;
    }
}

// cv::Mat::depth() → dtype（对外口径）。
int dtypeFromDepth(int depth) {
    switch (depth) {
    case CV_8U:
        return 0;
    case CV_32S:
        return 1;
    case CV_32F:
        return 2;
    case CV_64F:
        return 3;
    default:
        return -1;
    }
}

} // namespace

namespace opcv {

OpCvHandlePool &OpCvHandlePool::instance() {
    static OpCvHandlePool pool;
    return pool;
}

int opDepthFromDtype(int dtype) { return depthFromDtype(dtype); }
int opDtypeFromDepth(int depth) { return dtypeFromDepth(depth); }

op_cv_handle OpCvHandlePool::insert(cv::Mat mat) {
    if (mat.empty()) {
        return 0;
    }
    const int64_t candidate = next_handle_.fetch_add(1);
    if (candidate <= 0) {
        return 0; // 计数器溢出（理论上不可能：每秒 100 万个句柄也要 29 万年）
    }

    std::unique_lock<std::shared_mutex> lock(mutex_);
    if (pool_.size() >= kMaxHandles) {
        return 0;
    }
    pool_.emplace(candidate, std::move(mat));
    return candidate;
}

cv::Mat OpCvHandlePool::get(op_cv_handle h) {
    if (h <= 0) {
        return {};
    }
    std::shared_lock<std::shared_mutex> lock(mutex_);
    const auto it = pool_.find(h);
    if (it == pool_.end()) {
        return {};
    }
    return it->second;
}

void *OpCvHandlePool::get_data(op_cv_handle h) {
    if (h <= 0) {
        return nullptr;
    }
    std::shared_lock<std::shared_mutex> lock(mutex_);
    const auto it = pool_.find(h);
    if (it == pool_.end() || it->second.empty()) {
        return nullptr;
    }
    return it->second.data;
}

bool OpCvHandlePool::release(op_cv_handle h) {
    if (h <= 0) {
        return false;
    }
    cv::Mat dropped; // 在锁外析构，避免大图释放拖住别人
    {
        std::unique_lock<std::shared_mutex> lock(mutex_);
        const auto it = pool_.find(h);
        if (it == pool_.end()) {
            return false;
        }
        dropped = std::move(it->second);
        pool_.erase(it);
    }
    return true;
}

size_t OpCvHandlePool::size() const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return pool_.size();
}

size_t OpCvHandlePool::capacity() { return kMaxHandles; }

bool imreadToMat(const std::wstring &file_path, int flags, cv::Mat &out) {
    if (file_path.empty()) {
        return false;
    }
    // 必须走宽字符 fopen + imdecode：cv::imread 的 std::string 入参在 Windows 下是 ANSI，
    // 中文/日文路径会打开失败（既有 opcv::helpers::loadImageFromFile 就是这个坑）。
    FILE *fp = nullptr;
    if (_wfopen_s(&fp, file_path.c_str(), L"rb") != 0 || fp == nullptr) {
        return false;
    }
    std::vector<unsigned char> buffer;
    unsigned char chunk[64 * 1024];
    size_t got = 0;
    while ((got = std::fread(chunk, 1, sizeof(chunk), fp)) > 0) {
        buffer.insert(buffer.end(), chunk, chunk + got);
    }
    const bool read_ok = std::ferror(fp) == 0;
    std::fclose(fp);
    if (!read_ok || buffer.empty()) {
        return false;
    }

    // flags <= 0 视为 IMREAD_UNCHANGED：保留原通道数（灰度图仍是 1 通道、带 alpha 的 PNG 仍是 4 通道）。
    // flags > 0 原样透传给 cv::imdecode（0 不是 imdecode 的合法值，故不能直接透传）。
    const int decode_flags = (flags <= 0) ? cv::IMREAD_UNCHANGED : flags;
    cv::Mat decoded = cv::imdecode(buffer, decode_flags);
    if (decoded.empty()) {
        return false;
    }
    out = std::move(decoded);
    return true;
}

cv::Mat matFromBuffer(const void *data, int width, int height, int channels, int dtype) {
    if (data == nullptr || width <= 0 || height <= 0) {
        return {};
    }
    if (channels != 1 && channels != 3 && channels != 4) {
        return {};
    }
    const int depth = depthFromDtype(dtype);
    if (depth < 0) {
        return {};
    }
    const int type = CV_MAKETYPE(depth, channels);
    // 行步长按「宽 × 每像素字节」算：CV_ELEM_SIZE(type) 含通道数，
    // 避免 CV_32FC3 这类多通道非 8U 类型按 channels 少算 4 倍。
    // （另注意：cv::Mat(rows, cols, type) 这个构造会**分配内存**，不能拿它当探针。）
    const size_t elem_size = CV_ELEM_SIZE(type);
    if (elem_size == 0) {
        return {};
    }
    const size_t step = static_cast<size_t>(width) * elem_size;
    if (step == 0) {
        return {};
    }
    const cv::Mat wrapped(height, width, type, const_cast<void *>(data), step);
    return wrapped.clone(); // 深拷贝：调用方的 buffer 生命周期与本池解耦
}

} // namespace opcv
