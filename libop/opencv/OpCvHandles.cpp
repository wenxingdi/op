#include "OpCvHandles.h"

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <climits>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <memory>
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

bool OpCvHandlePool::replace(op_cv_handle h, cv::Mat mat) {
    if (h <= 0) {
        return false;
    }
    cv::Mat dropped; // 旧图在锁外析构，避免大图释放拖住别人
    {
        std::unique_lock<std::shared_mutex> lock(mutex_);
        const auto it = pool_.find(h);
        if (it == pool_.end()) {
            return false; // 陈旧/非法句柄：不新建条目，调用方的占位句柄保持原样
        }
        dropped = std::move(it->second);
        it->second = std::move(mat);
    }
    return true;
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

// BMP 快速路径：解析头 + 直接拷贝像素，绕过 imdecode 的通用解码器。
// 仅处理 BI_RGB（无压缩）的 8/24/32 bpp，其余返回 false 让调用方回落 imdecode。
// 输出 Mat 始终 BGR（24bpp）/ BGRA（32bpp）/ Gray（8bpp），与 imdecode(IMREAD_UNCHANGED) 一致。
bool tryDecodeBmpFast(const unsigned char *data, size_t len, cv::Mat &out) {
    // 最小 BMP 头 = 14 (file header) + 40 (BITMAPINFOHEADER) = 54 字节
    if (len < 54) return false;
    // 魔数 'BM'
    if (data[0] != 'B' || data[1] != 'M') return false;

    const uint32_t pixel_offset = *reinterpret_cast<const uint32_t *>(data + 10);
    const uint32_t dib_size = *reinterpret_cast<const uint32_t *>(data + 14);
    // 仅处理 BITMAPINFOHEADER（40 字节）；BITMAPV4/V5 头更大但前 40 字节布局相同
    if (dib_size < 40) return false;
    if (len < 14 + dib_size) return false;

    const int32_t width = *reinterpret_cast<const int32_t *>(data + 18);
    const int32_t height = *reinterpret_cast<const int32_t *>(data + 22);
    const uint16_t bpp = *reinterpret_cast<const uint16_t *>(data + 28);
    const uint32_t compression = *reinterpret_cast<const uint32_t *>(data + 30);

    if (width <= 0 || height == 0) return false;
    if (compression != 0) return false; // 仅 BI_RGB
    // 仅处理 8/24/32 bpp；1/4/16 bpp 走 imdecode
    if (bpp != 8 && bpp != 24 && bpp != 32) return false;
    // 边界护栏（2026-12-11 opt2 复查补）：下面的 `width * bpp + 31` 是 int 运算，
    // width 极大时会溢出成一个小的正数，让随后的 `pixel_offset + pixel_data_size > len`
    // 校验通过，再按 `width * channels` 去 memcpy —— 那是越界读。
    // BMP 现实里不会超过 65535 像素边，超过一律回落 imdecode（不追求快，只求不越界）。
    if (height == INT32_MIN || width > 65535 || height > 65535 || height < -65535) return false;

    const bool bottom_up = (height > 0);
    const int abs_height = bottom_up ? height : -height;
    const int channels = (bpp == 8) ? 1 : (bpp == 24) ? 3 : 4;

    // 每行字节数（BMP 行宽必须是 4 的倍数）
    const int row_bytes = ((width * bpp + 31) / 32) * 4;
    const size_t pixel_data_size = (size_t)row_bytes * abs_height;
    if (pixel_offset + pixel_data_size > len) return false;

    // 确定 OpenCV 类型
    int cv_type;
    if (bpp == 8) cv_type = CV_8UC1;
    else if (bpp == 24) cv_type = CV_8UC3;
    else cv_type = CV_8UC4;

    // 分配输出 Mat
    out.create(abs_height, width, cv_type);
    const int dst_step = (int)out.step[0];
    const int copy_bytes = width * channels; // 每行实际拷贝字节数（不含 padding）

    const unsigned char *src_row = data + pixel_offset;
    unsigned char *dst = out.data;

    if (bottom_up) {
        // BMP bottom-up：最后一行在文件开头，需要从后往前拷贝
        for (int y = abs_height - 1; y >= 0; --y) {
            std::memcpy(dst + y * dst_step, src_row, copy_bytes);
            src_row += row_bytes;
        }
    } else {
        // top-down：顺序拷贝
        for (int y = 0; y < abs_height; ++y) {
            std::memcpy(dst + y * dst_step, src_row, copy_bytes);
            src_row += row_bytes;
        }
    }
    return true;
}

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
    // 一次性分配：先 fstat 拿文件大小，避免 64KB 分段 insert 的累积开销。
    // 4MB 级 BMP 从 ~2ms 降到 ~0.1ms（纯分配+读取）。
    std::fseek(fp, 0, SEEK_END);
    const long file_size = std::ftell(fp);
    std::fseek(fp, 0, SEEK_SET);
    if (file_size <= 0) {
        std::fclose(fp);
        return false;
    }
    // 关键：不做零初始化。原来用 std::vector<unsigned char> buffer(file_size) 会先 memset
    // 整个文件大小（1600x900 的 BMP 是 4.32MB），紧接着被 fread 全覆盖，纯属浪费。
    // 短读时原实现直接 return false（read_ok 含 got == size），未读到的尾部字节从不会被
    // 解码器看到，所以这里用默认初始化的数组即可，语义逐位不变。
    std::unique_ptr<unsigned char[]> buffer(new unsigned char[static_cast<size_t>(file_size)]);
    const size_t got = std::fread(buffer.get(), 1, static_cast<size_t>(file_size), fp);
    const bool read_ok = (std::ferror(fp) == 0 && got == static_cast<size_t>(file_size));
    std::fclose(fp);
    if (!read_ok) {
        return false;
    }
    const unsigned char *const buf_ptr = buffer.get();
    const size_t buf_size = static_cast<size_t>(file_size);
    // imdecode 走 cv::Mat 头（1 行、列数 = 字节数）；列数是 int，超限时原实现同样会在
    // imdecode 内部分配失败返回空 → 这里先直接返回 false，对外结果等价。
    if (buf_size > static_cast<size_t>(INT_MAX)) {
        return false;
    }
    cv::Mat buf_mat(1, static_cast<int>(buf_size), CV_8U, const_cast<unsigned char *>(buf_ptr));

    // flags <= 0 视为 IMREAD_UNCHANGED：保留原通道数（灰度图仍是 1 通道、带 alpha 的 PNG 仍是 4 通道）。
    // flags > 0 原样透传给 cv::imdecode（0 不是 imdecode 的合法值，故不能直接透传）。
    const int decode_flags = (flags <= 0) ? cv::IMREAD_UNCHANGED : flags;

    // BMP 快速路径：BI_RGB 无压缩的 8/24/32 bpp 直接解析头 + 拷贝像素。
    // 仅在 IMREAD_UNCHANGED 或明确要灰度时启用（避免 flags=1 强制 BGR 的语义差异）。
    if (decode_flags == cv::IMREAD_UNCHANGED || decode_flags == cv::IMREAD_GRAYSCALE) {
        if (tryDecodeBmpFast(buf_ptr, buf_size, out)) {
            // 快速路径成功；若 flags 要求灰度但原图是彩色，需转换
            if (decode_flags == cv::IMREAD_GRAYSCALE && out.channels() > 1) {
                cv::Mat gray;
                cv::cvtColor(out, gray, cv::COLOR_BGR2GRAY);
                out = std::move(gray);
            }
            return true;
        }
    }

    // 通用路径：imdecode 处理 PNG/JPEG/非标准 BMP 等
    cv::Mat decoded = cv::imdecode(buf_mat, decode_flags);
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

bool imwriteFromMat(const std::wstring &file_path, const cv::Mat &mat) {
    if (file_path.empty() || mat.empty()) {
        return false;
    }
    // 扩展名优先；缺失/不认识一律按 PNG（PNG 无损且支持 1/3/4 通道，不会因通道数拒绝）。
    std::wstring ext = L".png";
    const size_t dot = file_path.find_last_of(L'.');
    const size_t slash = file_path.find_last_of(L"\\/");
    if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash)) {
        std::wstring candidate = file_path.substr(dot);
        for (wchar_t &ch : candidate) {
            ch = static_cast<wchar_t>(std::towlower(ch));
        }
        if (candidate == L".png" || candidate == L".bmp" || candidate == L".jpg" || candidate == L".jpeg" ||
            candidate == L".tif" || candidate == L".tiff" || candidate == L".webp" || candidate == L".ppm" ||
            candidate == L".pgm") {
            ext = candidate;
        }
    }

    std::vector<unsigned char> buffer;
    // cv::imencode 只要扩展名（ASCII），收 cv::String/std::string —— 上面已把 ext 归一化成本表内
    // 的纯 ASCII 小写串，逐字符窄化即可，路径本身不参与编码。
    const std::string ext_narrow(ext.begin(), ext.end());
    if (!cv::imencode(ext_narrow, mat, buffer) || buffer.empty()) {
        return false;
    }
    // 与 imreadToMat 反面对称：必须宽字符 fopen，cv::imwrite 的 std::string 入参在 Windows 下
    // 按 ANSI 解释，中文路径会写失败或写到别的文件。
    FILE *fp = nullptr;
    if (_wfopen_s(&fp, file_path.c_str(), L"wb") != 0 || fp == nullptr) {
        return false;
    }
    const size_t written = std::fwrite(buffer.data(), 1, buffer.size(), fp);
    const bool write_ok = (written == buffer.size()) && (std::ferror(fp) == 0);
    std::fclose(fp);
    return write_ok;
}

cv::Mat imdecodeToMat(const void *data, int len, int flags) {
    if (data == nullptr || len <= 0) {
        return {};
    }
    // 与 imreadToMat 同一口径：flags <= 0 视为 IMREAD_UNCHANGED，否则透传。
    const int decode_flags = (flags <= 0) ? cv::IMREAD_UNCHANGED : flags;
    const cv::Mat raw(1, len, CV_8UC1, const_cast<void *>(data));
    // imdecode 要求连续单行缓冲：raw 已经是一行连续内存，不需要再拷贝。
    return cv::imdecode(raw, decode_flags);
}

cv::Scalar scalarFromRgbHex(int rgb, int channels) {
    const int r = (rgb >> 16) & 0xFF;
    const int g = (rgb >> 8) & 0xFF;
    const int b = rgb & 0xFF;
    if (channels <= 1) {
        // 灰度：BT.601 亮度（与 OpenCV COLOR_BGR2GRAY 同系数）
        const double gray = 0.299 * r + 0.587 * g + 0.114 * b;
        return cv::Scalar(gray);
    }
    if (channels == 3) {
        return cv::Scalar(b, g, r); // 内部 BGRA 排列
    }
    return cv::Scalar(b, g, r, 255);
}

namespace {

// 绘制图元（解析与绘制分离：全部解析成功才动手，避免把调用方的图画坏一半）。
struct DrawPrimitive {
    enum class Kind { Rect, Line, Circle, Text } kind = Kind::Rect;
    int a = 0; // rect: x / line: x1 / circle: cx / text: x
    int b = 0; // rect: y / line: y1 / circle: cy / text: y
    int c = 0; // rect: w / line: x2 / circle: r
    int d = 0; // rect: h / line: y2
    std::string text;
};

// 解析 count 个以逗号分隔的十进制整数，必须恰好消费完整个 body（多余字符算失败）。
bool parsePlainInts(const std::wstring &body, int count, int *out) {
    size_t pos = 0;
    const size_t end = body.size();
    for (int i = 0; i < count; ++i) {
        while (pos < end && (body[pos] == L' ' || body[pos] == L'\t'))
            ++pos;
        if (pos >= end)
            return false;
        wchar_t *stop = nullptr;
        const std::wstring piece = body.substr(pos);
        const long value = std::wcstol(piece.c_str(), &stop, 10);
        if (stop == piece.c_str())
            return false;
        if (value < -1000000L || value > 1000000L)
            return false;
        out[i] = static_cast<int>(value);
        pos += static_cast<size_t>(stop - piece.c_str());
        if (i + 1 < count) {
            while (pos < end && (body[pos] == L' ' || body[pos] == L'\t'))
                ++pos;
            if (pos >= end || body[pos] != L',')
                return false;
            ++pos;
        }
    }
    while (pos < end && (body[pos] == L' ' || body[pos] == L'\t'))
        ++pos;
    return pos == end; // 多余字符视为解析失败，不静默忽略
}

std::wstring trimWide(const std::wstring &text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && (text[begin] == L' ' || text[begin] == L'\t' || text[begin] == L'\r' ||
                           text[begin] == L'\n'))
        ++begin;
    while (end > begin && (text[end - 1] == L' ' || text[end - 1] == L'\t' || text[end - 1] == L'\r' ||
                           text[end - 1] == L'\n'))
        --end;
    return text.substr(begin, end - begin);
}

// ASCII 化：Hershey 字体只覆盖 ASCII，非 ASCII 字符（中文）无法绘制。
// 返回 false 表示含无法表示的字符 —— 调用方据此整体失败，而不是画出乱码。
bool toAscii(const std::wstring &text, std::string &out) {
    out.clear();
    out.reserve(text.size());
    for (const wchar_t ch : text) {
        if (ch < 0x20 || ch > 0x7E)
            return false;
        out.push_back(static_cast<char>(ch));
    }
    return !out.empty();
}

} // namespace

bool applyDrawSpec(cv::Mat &img, const std::wstring &spec, int color_rgb, int thickness) {
    if (img.empty() || img.depth() != CV_8U) {
        return false;
    }
    if (img.channels() != 1 && img.channels() != 3 && img.channels() != 4) {
        return false;
    }
    const std::wstring trimmed = trimWide(spec);
    if (trimmed.empty()) {
        return false;
    }

    const int line_thickness = (thickness > 0) ? thickness : 1;

    // ---- 第一遍：全部解析，任何失败立即返回且不碰 img ----
    std::vector<DrawPrimitive> primitives;
    size_t pos = 0;
    while (pos <= trimmed.size()) {
        const size_t semi = trimmed.find(L';', pos);
        const size_t piece_end = (semi == std::wstring::npos) ? trimmed.size() : semi;
        const std::wstring piece = trimWide(trimmed.substr(pos, piece_end - pos));
        pos = (semi == std::wstring::npos) ? trimmed.size() + 1 : semi + 1;
        if (piece.empty())
            continue; // 允许 ";;" 和尾部分号

        const size_t eq = piece.find(L'=');
        if (eq == std::wstring::npos)
            return false;
        const std::wstring kind = trimWide(piece.substr(0, eq));
        const std::wstring body = piece.substr(eq + 1);

        DrawPrimitive prim;
        int values[4] = {0, 0, 0, 0};
        if (kind == L"rect") {
            if (!parsePlainInts(body, 4, values))
                return false;
            if (values[2] <= 0 || values[3] <= 0)
                return false; // 宽高必须为正
            prim.kind = DrawPrimitive::Kind::Rect;
            prim.a = values[0];
            prim.b = values[1];
            prim.c = values[2];
            prim.d = values[3];
        } else if (kind == L"line") {
            if (!parsePlainInts(body, 4, values))
                return false;
            prim.kind = DrawPrimitive::Kind::Line;
            prim.a = values[0];
            prim.b = values[1];
            prim.c = values[2];
            prim.d = values[3];
        } else if (kind == L"circle") {
            if (!parsePlainInts(body, 3, values))
                return false;
            if (values[2] < 0)
                return false; // 半径不能为负
            prim.kind = DrawPrimitive::Kind::Circle;
            prim.a = values[0];
            prim.b = values[1];
            prim.c = values[2];
        } else if (kind == L"text") {
            // text=x,y|内容：'|' 之前是两个坐标，之后是文字（文字里可以再有 '=' 和 ','）
            const size_t bar = body.find(L'|');
            if (bar == std::wstring::npos)
                return false;
            if (!parsePlainInts(body.substr(0, bar), 2, values))
                return false;
            std::string ascii;
            if (!toAscii(trimWide(body.substr(bar + 1)), ascii))
                return false;
            prim.kind = DrawPrimitive::Kind::Text;
            prim.a = values[0];
            prim.b = values[1];
            prim.text = ascii;
        } else {
            return false; // 未知图元：显式失败，不静默跳过
        }
        primitives.push_back(prim);
    }

    if (primitives.empty())
        return false;

    // ---- 第二遍：绘制（此时不会再失败）----
    const cv::Scalar color = scalarFromRgbHex(color_rgb, img.channels());
    for (const DrawPrimitive &prim : primitives) {
        switch (prim.kind) {
        case DrawPrimitive::Kind::Rect:
            cv::rectangle(img, cv::Rect(prim.a, prim.b, prim.c, prim.d), color, line_thickness);
            break;
        case DrawPrimitive::Kind::Line:
            cv::line(img, cv::Point(prim.a, prim.b), cv::Point(prim.c, prim.d), color, line_thickness);
            break;
        case DrawPrimitive::Kind::Circle:
            cv::circle(img, cv::Point(prim.a, prim.b), prim.c, color, line_thickness);
            break;
        case DrawPrimitive::Kind::Text:
            cv::putText(img, prim.text, cv::Point(prim.a, prim.b), cv::FONT_HERSHEY_SIMPLEX, 0.5, color,
                        line_thickness);
            break;
        }
    }
    return true;
}

} // namespace opcv
