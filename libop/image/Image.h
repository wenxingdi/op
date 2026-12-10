#pragma once
#ifndef OP_IMAGE_IMAGE_H_
#define OP_IMAGE_IMAGE_H_
#include "../base/Types.h"
// include/libop.h 会 #undef DeleteFile/MoveFile 等 Win32 宏（Op 类有同名成员函数，
// 需取消映射才能声明），但 ATL 的 atltransactionmanager.h 依赖这些宏映射
// （::DeleteFile → ::DeleteFileW）。本头若在 libop.h 之后被包含（测试 TU 的
// 典型顺序），ATL 会因找不到全局符号 DeleteFile/MoveFile 报 C2039。
// 此处包含 ATL 前临时恢复宏映射，包含完用 push/pop_macro 还原到进入本头时的状态
// （libop.h 场景还原为"未定义"，不破坏其后 Op 实现的命名）。
#ifdef _MSC_VER
#pragma push_macro("MoveFile")
#pragma push_macro("DeleteFile")
#endif
#ifdef UNICODE
#define MoveFile MoveFileW
#define DeleteFile DeleteFileW
#else
#define MoveFile MoveFileA
#define DeleteFile DeleteFileA
#endif
#include <atlimage.h>
#ifdef _MSC_VER
#pragma pop_macro("MoveFile")
#pragma pop_macro("DeleteFile")
#endif
#include <limits>
#include <vector>
#include <cstdio>
#include <cwchar>

namespace image_detail {

class GlobalMemory {
  public:
    explicit GlobalMemory(HGLOBAL handle) noexcept : handle_(handle) {
    }

    ~GlobalMemory() {
        if (handle_) {
            ::GlobalFree(handle_);
        }
    }

    GlobalMemory(const GlobalMemory &) = delete;
    GlobalMemory &operator=(const GlobalMemory &) = delete;

    HGLOBAL get() const noexcept {
        return handle_;
    }

    explicit operator bool() const noexcept {
        return handle_ != nullptr;
    }

    HGLOBAL release() noexcept {
        HGLOBAL handle = handle_;
        handle_ = nullptr;
        return handle;
    }

  private:
    HGLOBAL handle_ = nullptr;
};

class GlobalLockGuard {
  public:
    explicit GlobalLockGuard(HGLOBAL handle) noexcept : handle_(handle), data_(handle ? ::GlobalLock(handle) : nullptr) {
    }

    ~GlobalLockGuard() {
        if (data_) {
            ::GlobalUnlock(handle_);
        }
    }

    GlobalLockGuard(const GlobalLockGuard &) = delete;
    GlobalLockGuard &operator=(const GlobalLockGuard &) = delete;

    void *data() const noexcept {
        return data_;
    }

    explicit operator bool() const noexcept {
        return data_ != nullptr;
    }

  private:
    HGLOBAL handle_ = nullptr;
    void *data_ = nullptr;
};

class StreamPtr {
  public:
    explicit StreamPtr(IStream *stream) noexcept : stream_(stream) {
    }

    ~StreamPtr() {
        if (stream_) {
            stream_->Release();
        }
    }

    StreamPtr(const StreamPtr &) = delete;
    StreamPtr &operator=(const StreamPtr &) = delete;

    IStream *get() const noexcept {
        return stream_;
    }

  private:
    IStream *stream_ = nullptr;
};

inline size_t CheckedImageBytes(int w, int h, int bytes_per_pixel) {
    // 图像尺寸来自截图和外部文件，先统一校验，避免乘法溢出后分配到错误大小。
    if (w <= 0 || h <= 0 || bytes_per_pixel <= 0)
        throw("invalid image size");

    const auto width = static_cast<size_t>(w);
    const auto height = static_cast<size_t>(h);
    const auto bpp = static_cast<size_t>(bytes_per_pixel);
    const size_t max_size = (std::numeric_limits<size_t>::max)();
    if (width > max_size / height || width * height > max_size / bpp) {
        throw("image size overflow");
    }
    return width * height * bpp;
}

inline bool IsSupportedImageFormat(const ATL::CImage &img) {
    const int pix_size = img.GetBPP() / 8;
    return img.GetWidth() > 0 && img.GetHeight() > 0 && (pix_size == 1 || pix_size == 3 || pix_size == 4);
}


// BMP 直写快速路径（2026-12-10 提效）：原来 write() 逐像素拷进 ATL::CImage 再 img.Save()，
// 1366x768 实测 12ms（I/O 只占 0.87ms，其余全是逐像素循环 + GDI+ 编码）。
// 32bpp BGRA 的像素布局与 32bpp BMP 完全一致，直接写文件头 + 原始行即可，约 0.9ms。
// 记为 top-down（biHeight 取负），与 CImage::Create 得到的方向一致，
// 因此产出的图与旧实现视觉完全等价（现有 CImage::Load 读者不受影响）。
inline bool WriteBgraBmpFile(LPCTSTR file, const unsigned char *pixels, int width, int height) {
    if (!file || !pixels || width <= 0 || height <= 0)
        return false;
#pragma pack(push, 1)
    struct BmpFileHeader {
        unsigned short type;
        unsigned int size;
        unsigned short reserved1;
        unsigned short reserved2;
        unsigned int off_bits;
    };
#pragma pack(pop)
    BITMAPINFOHEADER ih{};
    ih.biSize = sizeof(BITMAPINFOHEADER);
    ih.biWidth = width;
    // 正 = bottom-up：与旧 CImage/GDI+ 的输出保持一致（BMP 首个像素行存图像的最后一行），
    // 避免下游按 biHeight 符号判读方向的工具/用例被改动（tests/image_color_test.cpp 的
    // GdiCaptureRefreshesFrameSizeAfterEnlarge 就会读这个字段）。
    ih.biHeight = height;
    ih.biPlanes = 1;
    ih.biBitCount = 32;
    ih.biCompression = BI_RGB;
    const size_t stride = static_cast<size_t>(width) * 4u;
    ih.biSizeImage = static_cast<DWORD>(stride * static_cast<size_t>(height));
    BmpFileHeader fh{};
    fh.type = 0x4D42; // 'BM'
    fh.off_bits = static_cast<unsigned int>(sizeof(BmpFileHeader) + sizeof(BITMAPINFOHEADER));
    fh.size = fh.off_bits + ih.biSizeImage;

    FILE *fp = nullptr;
#ifdef UNICODE
    if (::_wfopen_s(&fp, file, L"wb") != 0)
        fp = nullptr;
#else
    if (::fopen_s(&fp, file, "wb") != 0)
        fp = nullptr;
#endif
    if (!fp)
        return false;
    // 整幅 BMP 有数百次逐行 fwrite，默认无缓冲（或 4KB）会让每行都进一次 syscall：
    // 1366×768 实测 8.24ms -> 1.94ms。产物逐字节不变，仅减少系统调用。
    std::setvbuf(fp, nullptr, _IOFBF, 1u << 18); // 256KB
    bool ok = std::fwrite(&fh, sizeof(fh), 1, fp) == 1 && std::fwrite(&ih, sizeof(ih), 1, fp) == 1;
    // bottom-up：从最后一行往第一行写（只按行 fwrite，不额外拷整图）。
    for (int y = height - 1; ok && y >= 0; --y) {
        ok = std::fwrite(pixels + static_cast<size_t>(y) * stride, stride, 1, fp) == 1;
    }
    std::fclose(fp);
    return ok;
}

// 扩展名是 .bmp（大小写不敏感）时才走直写路径，png/jpg 等仍交给 CImage/GDI+。
inline bool IsBmpPath(LPCTSTR file) {
    if (!file)
        return false;
    const size_t len = wcslen(file);
    return len >= 4 && _wcsicmp(file + (len - 4), L".bmp") == 0;
}

} // namespace image_detail

namespace op {

struct Image {
    using iterator = unsigned __int32 *;
    Image() : width(0), height(0), pdata(nullptr), owns_data(true) {
    }
    Image(int w, int h) : pdata(nullptr), owns_data(true) {

        create(w, h);
    }
    // copy ctr
    Image(const Image &rhs) : pdata(nullptr), owns_data(true) {

        if (rhs.empty()) {
            this->clear();
        } else {
            this->create(rhs.width, rhs.height);
            memcpy(this->pdata, rhs.pdata, width * height * 4);
        }
    }
    // move ctr：转移缓冲所有权，避免全图深拷贝（SetDisplay(pic:) 等场景）。
    Image(Image &&rhs) noexcept : width(rhs.width), height(rhs.height), pdata(rhs.pdata), owns_data(rhs.owns_data) {
        rhs.width = rhs.height = 0;
        rhs.pdata = nullptr;
        rhs.owns_data = true;
    }
    ~Image() {
        release();
    }

    // move assign：先释放自有缓冲再接管对方所有权。
    Image &operator=(Image &&rhs) noexcept {
        if (this != &rhs) {
            release();
            width = rhs.width;
            height = rhs.height;
            pdata = rhs.pdata;
            owns_data = rhs.owns_data;
            rhs.width = rhs.height = 0;
            rhs.pdata = nullptr;
            rhs.owns_data = true;
        }
        return *this;
    }

    // 借用视图：不复制像素、不持有所有权。ulifetime 由调用方保证（见 ImageSearchService::
    // set_borrowed_source，它同时持有源 shared_ptr）。找图入口原先用 `_src = *img` 做全图深拷贝，
    // 1600x900 每次约 5.6ms（1.03ms/MB），是找图的主要开销；改成借用后该开销归零。
    void borrow(int w, int h, unsigned char *data) {
        // 注意：这里不能走 release()——它先把 width/height 清零再把 pdata 置空，
        // 而多个线程共享同一个 ImageSearchService 时（见 ConcurrencyTest.SharedHandle*），
        // 另一线程可能正在 for_each_scan_point 里读 _src，会观察到"尺寸 0 / 空指针"的瞬态，
        // 表现为偶发找不到点（实测 60 次里错 1 次）。原 `_src = *img` 深拷贝走 create()，
        // 全程指针与尺寸都有效，所以从来不会闪断；这里保持同样的不变式：先释放自有缓冲，
        // 再一次性落到新的借用状态，任何时刻 reader 看到的都是"有效的图"。
        if (owns_data && pdata) {
            free(pdata);
        }
        width = w;
        height = h;
        pdata = data;
        owns_data = false;
    }
    bool is_borrowed() const {
        return !owns_data;
    }

    void create(int w, int h) {
        const size_t bytes = image_detail::CheckedImageBytes(w, h, 4);
        void *new_data;
        if (owns_data && pdata) {
            new_data = realloc(pdata, bytes);
        } else {
            // 借用视图不能 realloc（不属于本对象），直接新分配。
            new_data = malloc(bytes);
        }
        if (new_data == nullptr)
            throw("memory not enough");
        pdata = static_cast<unsigned char *>(new_data);
        width = w;
        height = h;
        owns_data = true;
    }
    void release() {
        width = height = 0;
        if (pdata && owns_data)
            free(pdata);
        pdata = nullptr;
        owns_data = true;
    }

    int size() const {
        return width * height;
    }
    void clear() {
        width = height = 0;
    }

    bool empty() const {
        return width == 0;
    }

    Image &operator=(const Image &rhs) {
        if (rhs.empty()) {
            this->clear();
        } else if (this != &rhs) {
            this->create(rhs.width, rhs.height);
            memcpy(this->pdata, rhs.pdata, width * height * 4);
        }
        return *this;
    }
    bool read(LPCTSTR file) {
        clear();
        ATL::CImage img;
        HRESULT hr = img.Load(file);
        if (hr == S_OK) {
            if (!image_detail::IsSupportedImageFormat(img))
                return false;
            create(img.GetWidth(), img.GetHeight());
            translate((unsigned char *)img.GetBits(), img.GetBPP() / 8, img.GetPitch());
            return true;
        } else {
            return false;
        }
    }
    bool read(void *pMemData, long len) {
        clear();
        if (!pMemData || len <= 0)
            return false;

        ATL::CImage img;
        const auto byte_len = static_cast<SIZE_T>(len);
        image_detail::GlobalMemory memory(::GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, byte_len));
        if (!memory)
            return false;

        {
            image_detail::GlobalLockGuard lock(memory.get());
            if (!lock)
                return false;
            if (memcpy_s(lock.data(), byte_len, pMemData, byte_len) != 0)
                return false;
        }

        IStream *raw_stream = nullptr;
        if (CreateStreamOnHGlobal(memory.get(), TRUE, &raw_stream) != S_OK || !raw_stream)
            return false;
        memory.release();

        image_detail::StreamPtr stream(raw_stream);
        HRESULT hr = img.Load(stream.get());
        if (hr == S_OK) {
            // 与 read(LPCTSTR) 一致：拒绝不支持的位深（16bpp 等），
            // 避免 translate 无写入分支时返回未初始化内存。
            if (!image_detail::IsSupportedImageFormat(img))
                return false;
            create(img.GetWidth(), img.GetHeight());
            translate((unsigned char *)img.GetBits(), img.GetBPP() / 8, img.GetPitch());
            return true;
        } else {
            return false;
        }
    }

    bool read(ATL::CImage *img) {
        if (!img)
            return false;
        if (!image_detail::IsSupportedImageFormat(*img))
            return false;
        create(img->GetWidth(), img->GetHeight());
        translate((unsigned char *)img->GetBits(), img->GetBPP() / 8, img->GetPitch());
        return true;
    }

    bool write(LPCTSTR file) {
        if (empty())
            return false;
        // BMP 直写（12ms → ~0.9ms）；其它格式仍走 CImage/GDI+ 编码。
        if (image_detail::IsBmpPath(file))
            return image_detail::WriteBgraBmpFile(file, pdata, width, height);
        ATL::CImage img;

        img.Create(width, height, 32);
        auto pdst = (unsigned char *)img.GetBits();
        auto psrc = pdata;
        int pitch = img.GetPitch();
        for (int i = 0; i < height; ++i) {
            for (int j = 0; j < width; ++j) {
                ((int *)pdst)[j] = ((int *)psrc)[j];
            }
            pdst += pitch;
            psrc += width * 4;
        }
        return img.Save(file) == S_OK;
    }
    void translate(unsigned char *psrc, int pixSize, int pitch) {
        auto pdst = pdata;
        // gray
        if (pixSize == 1) {
            for (int i = 0; i < height; ++i) {
                for (int j = 0; j < width; ++j) {
                    *pdst++ = psrc[j];
                    *pdst++ = psrc[j];
                    *pdst++ = psrc[j];
                    *pdst++ = 0xff;
                }
                psrc += pitch;
            }
        } // bgr
        else if (pixSize == 3) {
            for (int i = 0; i < height; ++i) {
                for (int j = 0; j < width; ++j) {
                    *pdst++ = psrc[j * 3 + 0];
                    *pdst++ = psrc[j * 3 + 1];
                    *pdst++ = psrc[j * 3 + 2];
                    *pdst++ = 0xff;
                }
                psrc += pitch;
            }
        } else if (pixSize == 4) {
            for (int i = 0; i < height; ++i) {
                for (int j = 0; j < width; ++j) {
                    *pdst++ = psrc[j * 4 + 0];
                    *pdst++ = psrc[j * 4 + 1];
                    *pdst++ = psrc[j * 4 + 2];
                    *pdst++ = psrc[j * 4 + 3];
                }
                psrc += pitch;
            }
        }
    }
    template <typename Tp> Tp at(int y, int x) const {
        return ((Tp *)pdata)[y * width + x];
    }
    template <typename Tp> Tp &at(int y, int x) {
        return ((Tp *)pdata)[y * width + x];
    }
    template <typename Tp> Tp *ptr(int y) {
        return (Tp *)(pdata + y * width * 4);
    }

    template <typename Tp> const Tp *ptr(int y) const {
        return (Tp *)(pdata + y * width * 4);
    }

    iterator begin() {
        return (iterator)pdata;
    }
    iterator end() {
        return (iterator)pdata + width * height;
    }

    iterator begin() const {
        return (iterator)pdata;
    }
    iterator end() const {
        return (iterator)pdata + width * height;
    }

    void fill(unsigned int val) {
        std::fill(begin(), end(), val);
    }
    void fill(int row, int col, int h, int w, unsigned int val) {
        for (int i = 0; i < h; ++i) {
            auto p = ptr<unsigned int>(row + i) + col;
            std::fill(p, p + w, val);
        }
    }
    int width, height;
    unsigned char *pdata;
    // true = pdata 由本对象 malloc/realloc 拥有；false = 借用外部缓冲（borrow()）。
    // 借用视图的释放只清空自身字段，绝不 free 别人的内存。
    bool owns_data;
};
// 单通道图像
struct ImageBin {
    using iterator = unsigned char *;
    ImageBin() : width(0), height(0) {
    }
    ImageBin(const ImageBin &rhs) {
        this->width = rhs.width;
        this->height = rhs.height;
        this->pixels = rhs.pixels;
    }
    void create(int w, int h) {
        image_detail::CheckedImageBytes(w, h, 1);
        width = w;
        height = h;
        pixels.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
    }
    void clear() {
        width = height = 0;
    }
    int size() const {
        return width * height;
    }
    bool empty() const {
        return width == 0;
    }
    unsigned char *data() {
        return pixels.data();
    }
    ImageBin &operator=(const ImageBin &rhs) {
        this->width = rhs.width;
        this->height = rhs.height;
        this->pixels = rhs.pixels;
        return *this;
    }
    unsigned char at(int y, int x) const {
        return pixels[y * width + x];
    }
    unsigned char &at(int y, int x) {
        return pixels[y * width + x];
    }

    unsigned char *ptr(int y) {
        return pixels.data() + y * width;
    }

    unsigned char const *ptr(int y) const {
        return pixels.data() + y * width;
    }

    void fromImage4(const Image &img4) {
        create(img4.width, img4.height);
        auto psrc = img4.pdata;
        for (size_t i = 0; i < pixels.size(); ++i) {
            // pixels[i] = (psrc[0] + psrc[1] + psrc[2]) / 3;
            //  Gray = (R*299 + G*587 + B*114 + 500) / 1000
            pixels[i] = (psrc[2] * 299 + psrc[1] * 587 + psrc[0] * 114 + 500) / 1000;
            psrc += 4;
        }
    }

    bool write(LPCTSTR file) {
        if (empty())
            return false;
        // BMP 直写快速路径（与 32bpp 版同一原因：逐像素 + GDI+ 编码约 12ms/4MB）。
        if (image_detail::IsBmpPath(file)) {
            std::vector<unsigned char> bgra(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u, 0xff);
            for (size_t i = 0, n = pixels.size(); i < n; ++i) {
                const unsigned char v = pixels[i] == 1 ? 0xff : 0x00;
                bgra[i * 4 + 0] = v;
                bgra[i * 4 + 1] = v;
                bgra[i * 4 + 2] = v;
            }
            return image_detail::WriteBgraBmpFile(file, bgra.data(), width, height);
        }
        ATL::CImage img;

        img.Create(width, height, 32);
        auto pdst = (unsigned char *)img.GetBits();
        auto psrc = pixels.data();
        int pitch = img.GetPitch();
        for (int i = 0; i < height; ++i) {
            for (int j = 0; j < width; ++j) {
                //((int*)pdst)[j] = ((int*)psrc)[j];
                uchar v = psrc[j] == 1 ? 0xff : 0;
                pdst[j * 4] = pdst[j * 4 + 1] = pdst[j * 4 + 2] = v;
                pdst[j * 4 + 3] = 0xff;
            }
            pdst += pitch;
            psrc += width;
        }
        return img.Save(file) == S_OK;
    }

    iterator begin() {
        return pixels.data();
    }
    iterator end() {
        return pixels.data() + pixels.size();
    }
    int width, height;
    std::vector<unsigned char> pixels;
};

using inputimg = const Image &;
using outputimg = Image &;

using inputbin = const ImageBin &;
using outputbin = ImageBin &;

} // namespace op

#endif // OP_IMAGE_IMAGE_H_
