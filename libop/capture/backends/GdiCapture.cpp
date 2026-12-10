// #include "stdafx.h"
#include "GdiCapture.h"

#include <atlimage.h>

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <span>

#include "../../window/WindowService.h"
#include "../../image/Image.h"
#include "../../base/AutomationModes.h"
#include "../../base/DpiContext.h"
#include "../../base/Utils.h"
#include "../../ipc/SharedMemory.h"
#include "../../ipc/ProcessMutex.h"

#include <memory>

namespace {

void release_capture_bitmap(HDC memory_dc, HBITMAP &capture_bitmap, HBITMAP &original_bitmap) {
    if (!capture_bitmap)
        return;

    // 删除位图前先把内存 DC 恢复到原始对象，避免删除仍被选中的 GDI 对象。
    if (memory_dc && original_bitmap) {
        SelectObject(memory_dc, original_bitmap);
    }

    DeleteObject(capture_bitmap);
    capture_bitmap = NULL;
    original_bitmap = NULL;
}

void release_memory_dc(HDC &memory_dc) {
    if (!memory_dc)
        return;

    DeleteDC(memory_dc);
    memory_dc = NULL;
}

std::span<std::byte> shared_pixels(op::SharedMemory *shared_memory, int width, int height) {
    const auto pixelBytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    return {shared_memory->data<std::byte>() + sizeof(op::capture::FrameInfo), pixelBytes};
}

std::span<const std::byte> gdi_row(std::span<const std::byte> pixels, int src_width, int row, int x, int width) {
    const auto offset = (static_cast<size_t>(row) * static_cast<size_t>(src_width) + static_cast<size_t>(x)) * 4;
    return pixels.subspan(offset, static_cast<size_t>(width) * 4);
}

// PrintWindow 取图标志，Win8.1+ 提供（本项目最低支持 Win10，无需运行时判断）。
// DirectComposition 合成的窗口（UWP / Chromium 系）GDI 表面为空，只有该标志能取到已合成画面。
constexpr UINT PW_RENDER_FULL_CONTENT = 0x00000002;

// 判定 32 位 BGRA 帧是否整幅全黑。
// 合成窗口的取图失败是**静默**的：调用返回成功、尺寸正常，只是内容全黑，必须靠像素判定才能发现。
// 只查 B/G/R 三通道（忽略 GDI 常置 0 的 alpha）；遇到首个非黑像素即返回，正常帧开销可忽略，
// 仅真正全黑的帧才做整幅扫描。
bool frame_is_all_black(const std::byte *pixels, int stride, int width, int height) {
    for (int y = 0; y < height; ++y) {
        const std::byte *row = pixels + static_cast<std::ptrdiff_t>(y) * stride;
        for (int x = 0; x < width; ++x) {
            const std::byte *px = row + static_cast<std::ptrdiff_t>(x) * 4;
            if (px[0] != std::byte{0} || px[1] != std::byte{0} || px[2] != std::byte{0})
                return false;
        }
    }
    return true;
}

bool frame_is_all_black(std::span<const std::byte> pixels, int width, int height) {
    return frame_is_all_black(pixels.data(), width * 4, width, height);
}

} // namespace

namespace op::capture {

GdiCapture::GdiCapture() {
    _render_type = 0;
    dx_ = 0;
    dy_ = 0;
    // 4*2^22=16*2^20=16MB
    //_image_data = new byte[MAX_IMAGE_WIDTH*MAX_IMAGE_WIDTH * 4];
}

GdiCapture::~GdiCapture() {
    // SAFE_DELETE_ARRAY(_image_data);
}

long GdiCapture::BindEx(HWND hwnd, long render_type) {
    if (!::IsWindow(hwnd))
        return 0;
    // 客户区尺寸/边框偏移必须在窗口自身的 DPI 上下文里量：窗口 DC 的位图就是这个
    // 口径。目标 DPI 不感知而宿主 aware 时，宿主口径会大 dpi/96 倍（150% → 1.5），
    // 量出的 _width/_height 与真实帧不符、dx_/dy_ 也偏，区域整体错位。
    const win32::dpi_context_scope dpi_scope(hwnd);
    _hwnd = hwnd;
    _render_type = render_type;

    // 客户区尺寸与偏移对全部 GDI 系模式（normal/gdi/gdi2/dx2）一致，统一初始化。
    RECT rc, rc2;
    ::GetWindowRect(_hwnd, &rc);
    ::GetClientRect(hwnd, &rc2);
    _width = rc2.right - rc2.left;
    _height = rc2.bottom - rc2.top;
    POINT pt = {0};
    ::ClientToScreen(hwnd, &pt);
    dx_ = pt.x - rc.left;
    dy_ = pt.y - rc.top;

    // GDI 系各模式（gdi/gdi2/dx2 及未知回退）都取窗口 DC，仅 normal 取桌面 DC、
    // dx2 额外记录色深（BitBlt 直读窗口 DC 快路径用）。
    if (render_type == RDT_NORMAL) {
        _hdc = ::GetDC(NULL);
    } else {
        _hdc = ::GetDC(_hwnd);
        if (RDT_GDI_DX2 == render_type)
            _device_caps = GetDeviceCaps(_hdc, BITSPIXEL);
    }

    if (_hdc == NULL) {
        setlog("GdiCapture::BindEx hdc == NULL hwnd=%p", _hwnd);
        return 0;
    }

    // 创建一个与指定设备兼容的内存设备上下文环境
    _hmdc = CreateCompatibleDC(_hdc);
    if (_hmdc == NULL) {
        setlog("CreateCompatibleDC false");
        release_device_context();
        return -2;
    }

    return 1;
}

long GdiCapture::UnBindEx() {
    // setlog("bkgdi::UnBindEx()");
    release_capture_bitmap(_hmdc, _hbmpscreen, _hbmp_old);
    // 复用缓存位图：先换回原对象再删除，否则删的是仍被选中的 GDI 对象。
    if (_cached_bmp) {
        if (_hmdc && _cached_prev) {
            SelectObject(_hmdc, _cached_prev);
        }
        DeleteObject(_cached_bmp);
    }
    _cached_bmp = NULL;
    _cached_prev = NULL;
    _cached_bmp_w = 0;
    _cached_bmp_h = 0;

    // GetDC 得到的窗口/桌面 DC 必须用 ReleaseDC 归还。
    if (_hdc) {
        release_device_context();
    }
    release_memory_dc(_hmdc);

    return 1;
}

// 2026-12-10（op-perf 提效）：按需创建并复用兼容位图。
// 只在尺寸变化时重建；返回时位图已选进 _hmdc，调用方可直接 BitBlt / GetDIBits。
bool GdiCapture::acquire_capture_bitmap(int w, int h) {
    if (!_hmdc || !_hdc || w <= 0 || h <= 0) {
        return false;
    }
    if (_cached_bmp && _cached_bmp_w == w && _cached_bmp_h == h) {
        // 尺寸未变：位图仍选在 _hmdc 里，直接复用（省掉一次 Create/Select/Delete）。
        _hbmpscreen = _cached_bmp;
        _hbmp_old = (HBITMAP)_cached_prev;
        return true;
    }

    // 尺寸变了（或首次）：释放旧缓存，按新尺寸重建。
    // 注意先换回原对象，避免 DeleteObject 删掉仍被选中的位图。
    if (_cached_bmp) {
        if (_cached_prev) {
            SelectObject(_hmdc, _cached_prev);
        }
        DeleteObject(_cached_bmp);
        _cached_bmp = NULL;
        _cached_prev = NULL;
    }

    HBITMAP bmp = CreateCompatibleBitmap(_hdc, w, h);
    if (!bmp) {
        setlog("GdiCapture: CreateCompatibleBitmap(%d,%d) failed", w, h);
        return false;
    }
    HGDIOBJ prev = SelectObject(_hmdc, bmp);
    if (!prev || prev == HGDI_ERROR) {
        setlog("GdiCapture: SelectObject failed");
        DeleteObject(bmp);
        return false;
    }

    _cached_bmp = bmp;
    _cached_prev = prev;
    _cached_bmp_w = w;
    _cached_bmp_h = h;
    _hbmpscreen = bmp;
    _hbmp_old = (HBITMAP)prev;
    return true;
}

void GdiCapture::refreshMetrics() {
    if (!::IsWindow(_hwnd))
        return;
    const win32::dpi_context_scope dpi_scope(_hwnd); // 与 BindEx 同口径
    RECT rc2;
    if (::GetClientRect(_hwnd, &rc2)) {
        _width = rc2.right - rc2.left;
        _height = rc2.bottom - rc2.top;
    }
}

bool GdiCapture::requestCapture(int x1, int y1, int w, int h, Image &img) {
    // step 1.判断 窗口是否存在
    if (!::IsWindow(_hwnd))
        return 0;
    if (!_hdc || !_hmdc || !_shmem) {
        setlog("GdiCapture::requestCapture resources not initialized");
        return false;
    }
    // 本函数内全部窗口度量（窗口矩形/客户区原点/边框偏移）都在窗口自身的 DPI
    // 上下文里做：BitBlt 的源坐标 = 区域 + 窗口左上 + 边框偏移，三个量只要有一个
    // 用了宿主口径，抓到的画面就会整体平移。
    const win32::dpi_context_scope dpi_scope(_hwnd);
    // 每帧重算客户区相对窗口的偏移，避免绑定后窗口 resize / 最大化 / 去边框导致
    // 边框宽度过时，进而使 normal / gdi 模式下 FindPic 坐标整体错位。
    {
        RECT wrc;
        ::GetWindowRect(_hwnd, &wrc);
        POINT cpt = { 0 };
        ::ClientToScreen(_hwnd, &cpt);
        dx_ = cpt.x - wrc.left;
        dy_ = cpt.y - wrc.top;
    }

    img.create(w, h);

    // dx2 主路径：窗口 DC 直接 BitBlt —— 不向目标窗口发 WM_PRINT，是最轻的后台取图方式。
    // 合成窗口（DirectComposition：UWP / Chromium 系）的窗口 DC 上没有内容，这条路径会拿到
    // 全黑图，此时返回 false，交给下面的 PrintWindow 分支兜底（见该处注释）。
    auto capture_via_window_dc = [&]() -> bool {
        if (RDT_GDI_DX2 != _render_type)
            return false;

        ATL::CImage image;
        image.Create(w, h, _device_caps);
        BitBlt(image.GetDC(), 0, 0, w, h, _hdc, x1, y1, SRCCOPY);
        img.read(&image);
        image.ReleaseDC();

        // Image 的行距恒为 width*4（见 Image::ptr），可整块线性扫描。
        if (!frame_is_all_black(reinterpret_cast<const std::byte *>(img.ptr<uchar>(0)), w * 4, w, h))
            return true;

        setlog("GdiCapture: dx2 window-DC BitBlt is all black, fallback to PrintWindow");
        return false;
    };

    if (_render_type == RDT_NORMAL) { // normal 拷贝的大小为实际需要的大小
        if (!acquire_capture_bitmap(w, h)) {
            setlog("GdiCapture: acquire_capture_bitmap(%d,%d) failed", w, h);
            return false;
        }

        _bih.biBitCount = 32; // 每个像素字节大小
        _bih.biCompression = BI_RGB;
        // 负 biHeight → GetDIBits 输出 top-down（首行=位图顶行），
        // 省去逐行翻转拷贝：共享内存与 Image 行序一致，可整块 memcpy。
        _bih.biHeight = -h; // 高度（负=top-down）
        _bih.biPlanes = 1;
        _bih.biSize = sizeof(BITMAPINFOHEADER);
        _bih.biSizeImage = w * h * 4; // 图像数据大小
        _bih.biWidth = w;             // 宽度

        // 对指定的源设备环境区域中的像素进行位块（bit_block）转换

        RECT rc;
        ::GetWindowRect(_hwnd, &rc);
        // setlog("rect left =%d top =%d, dx =%d, dy = %d", rc.left, rc.top, dx_,
        // dy_);
        int src_x = x1 + rc.left + dx_;
        int src_y = y1 + rc.top + dy_;
        if (BitBlt(_hmdc, 0, 0, w, h, _hdc, src_x, src_y, SRCCOPY)) {
            // ok
        } else {
            setlog("error in bitbit");
            // 位图是复用的（_cached_bmp 持有），这里不能 release，否则下次复用会用到已删句柄。
            return false;
        }

        // 函数获取指定兼容位图的位，然后将其作一个DIB—设备无关位图（Device-Independent
        //  Bitmap）使用的指定格式复制到一个缓冲区中
        if (!ensureSharedFrameCapacity(w, h)) {
            setlog("GdiCapture: ensureSharedFrameCapacity(%d,%d) failed", w, h);
            return false; // 位图复用，不在此释放
        }
        _pmutex->lock();
        uchar *pshare = _shmem->data<byte>();
        writeFrameInfo(pshare, w, h);
        GetDIBits(_hmdc, _hbmpscreen, 0L, (DWORD)h, pshare + sizeof(FrameInfo), (LPBITMAPINFO)&_bih,
                  (DWORD)DIB_RGB_COLORS);

        // 位图由 acquire_capture_bitmap 缓存复用，此处不再释放。

        // biHeight<0 时 GetDIBits 输出 top-down（首行=位图顶行），行序已与 Image 一致，
        // 因此整块 memcpy 即可，不再逐行翻转。
        //
        // !! 前提：Image 的行跨距恰好等于 w*4，无行尾填充 !!
        // 依据 libop/image/Image.h：
        //   - Image::ptr<Tp>(int y) { return (Tp *)(pdata + y * width * 4); }  （:439-445）
        //   - Image::size() { return width * height; }                        （:293-295）
        //   - WriteBgraBmpFile 里 stride 也直接取 width * 4                  （:163）
        // 即 Image 是「紧密打包的 32bpp 顶向下缓冲」。GetDIBits 在 biBitCount=32 且
        // biWidth=w 时输出同样是 w*4 紧密打包，两者逐行对齐，故可一次拷 w*h*4 字节。
        // 若将来给 Image 引入行对齐/填充（例如 4KB 页对齐或 rowPitch>w*4），
        // 这里必须改回逐行 memcpy(img.ptr<uchar>(i), src + i*w*4, w*4)，否则静默错位。
        memcpy(img.ptr<uchar>(0), pshare + sizeof(FrameInfo), static_cast<size_t>(w) * h * 4);
        _pmutex->unlock();
    } else if (capture_via_window_dc()) {
        // dx2 快路径命中：BitBlt 结果非全黑，无需再走 PrintWindow
    } else { // PrintWindow 取图：gdi / gdi2，以及 dx2 快路径全黑时的回退
             // 截取大小为实际的窗口大小，在后续的处理中，需要转化成客户区大小
        RECT rc;
        ::GetWindowRect(_hwnd, &rc);
        int ww = rc.right - rc.left;
        int wh = rc.bottom - rc.top;
        // 位图按整窗尺寸复用（见 acquire_capture_bitmap）。
        if (!acquire_capture_bitmap(ww, wh)) {
            setlog("GdiCapture: acquire_capture_bitmap(%d,%d) failed", ww, wh);
            return false;
        }

        _bih.biBitCount = 32; // 每个像素字节大小
        _bih.biCompression = BI_RGB;
        // 负 biHeight → top-down，与 normal 分支口径一致（裁剪时行号不再需要镜像）。
        _bih.biHeight = -wh; // 高度（负=top-down）
        _bih.biPlanes = 1;
        _bih.biSize = sizeof(BITMAPINFOHEADER);
        _bih.biSizeImage = ww * wh * 4; // 图像数据大小
        _bih.biWidth = ww;              // 宽度

        if (!ensureSharedFrameCapacity(ww, wh)) {
            setlog("GdiCapture: ensureSharedFrameCapacity(%d,%d) failed", ww, wh);
            return false; // 位图复用，不在此释放
        }

        // 把一帧写进共享段（帧头 + 整窗 DIB）。共享段容量已由上方保证。
        auto render_window_frame = [&](UINT pw_flags) {
            ::PrintWindow(_hwnd, _hmdc, pw_flags);
            _pmutex->lock();
            uchar *pshare = _shmem->data<byte>();
            // 头尺寸与实际写下的整窗载荷一致（共享段已按当前整窗容量扩容）。
            writeFrameInfo(pshare, ww, wh);
            GetDIBits(_hmdc, _hbmpscreen, 0L, (DWORD)wh, pshare + sizeof(FrameInfo),
                      (LPBITMAPINFO)&_bih, (DWORD)DIB_RGB_COLORS);
            _pmutex->unlock();
        };

        // gdi2 先强制刷新再取图；dx2 回退路径刻意不走这一步（不向目标窗口发任何消息）。
        if (RDT_GDI2 == _render_type)
            ::UpdateWindow(_hwnd);
        //::RedrawWindow(_hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE |
        //: RDW_ALLCHILDREN | RDW_FRAME);

        // PrintWindow 取的是窗口真实内容：穿透遮挡、不依赖 Z 序。
        // 优先 PW_RENDER_FULL_CONTENT 拿合成窗口（UWP / Chromium 系）的画面；个别窗口在该标志下
        // 反而渲染不出内容（表现为整幅全黑），此时退回传统 flags=0 再取一次。
        render_window_frame(PW_RENDER_FULL_CONTENT);
        {
            _pmutex->lock();
            const bool blank = frame_is_all_black(shared_pixels(_shmem, ww, wh), ww, wh);
            _pmutex->unlock();
            if (blank) {
                setlog("GdiCapture: PrintWindow(PW_RENDERFULLCONTENT) all black, retry with flags=0");
                render_window_frame(0);
            }
        }

        // 位图由 acquire_capture_bitmap 缓存复用，此处不再释放。

        _pmutex->lock();
        // 共享段为 top-down 行序，行号直接按图像坐标取（不再镜像）。
        auto pixels = shared_pixels(_shmem, ww, wh);
        for (int i = 0; i < h; i++) {
            const auto row = gdi_row(pixels, ww, i + y1 + dy_, x1 + dx_, w);
            memcpy(img.ptr<uchar>(i), row.data(), row.size());
        }
        _pmutex->unlock();
    }
    return 1;
}

bool GdiCapture::ensureSharedFrameCapacity(int width, int height) {
    if (width <= 0 || height <= 0)
        return false;
    const size_t required = sizeof(FrameInfo) + static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    if (_shmem && _shmem->size() >= required)
        return true;
    if (!_pmutex)
        return false;

    // 单进程自用（GDI 帧不经远端注入进程），重建无远端句柄竞争；
    // 仍持互斥锁保护与 getFrameInfo 的并发读。
    _pmutex->lock();
    if (_shmem && _shmem->size() >= required) { // 双检：等待锁期间可能已被扩容
        _pmutex->unlock();
        return true;
    }
    SAFE_DELETE(_shmem);
    auto shmem = std::make_unique<SharedMemory>();
    const bool opened = shmem->open_create(_shared_res_name, required);
    if (!opened) {
        _pmutex->unlock();
        setlog(L"GdiCapture: rebuild shared memory failed %s size=%llu", _shared_res_name.c_str(),
               static_cast<unsigned long long>(required));
        return false;
    }
    _shmem = shmem.release();
    _pmutex->unlock();
    return true;
}

void GdiCapture::release_device_context() {
    if (!_hdc)
        return;

    ::ReleaseDC(_render_type == RDT_NORMAL ? NULL : _hwnd, _hdc);
    _hdc = NULL;
}

} // namespace op::capture
