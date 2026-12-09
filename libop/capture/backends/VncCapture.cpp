// windows.h 的 min/max 宏会把 std::min/std::max 撑坏（越界裁剪处要用）。
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "VncCapture.h"

#include <algorithm>
#include <cstring>

#include "../../base/AutomationModes.h"
#include "../../base/Utils.h"
#include "../../image/Image.h"
#include "../../ipc/ProcessMutex.h"
#include "../../ipc/SharedMemory.h"
#include "../FrameInfo.h"

namespace {

// 共享帧载荷起点（帧头之后紧接 BGRA 像素），与 GdiCapture 的布局一致：
// 任何消费共享帧的组件都按这个偏移读，不能为 VNC 另立一种布局。
std::byte *shared_pixels_of(op::SharedMemory *shmem) {
    return shmem->data<std::byte>() + sizeof(op::capture::FrameInfo);
}

std::string to_u8(const std::wstring &w) {
    if (w.empty())
        return std::string();
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0)
        return std::string();
    std::string out(size_t(n), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), &out[0], n, nullptr, nullptr);
    return out;
}

} // namespace

namespace op::capture {

VncCapture::VncCapture() {
    _render_type = RDT_VNC;
}

VncCapture::~VncCapture() {
    if (client_)
        client_->Close();
}

void VncCapture::set_endpoint(std::wstring spec, std::wstring password) {
    endpoint_ = std::move(spec);
    password_ = std::move(password);
}

void VncCapture::set_client(std::shared_ptr<op::net::vnc::RfbClient> client) {
    client_ = std::move(client);
}

long VncCapture::BindEx(HWND hwnd, long render_type) {
    _hwnd = hwnd;
    _render_type = render_type;
    if (endpoint_.empty()) {
        setlog("VncCapture::BindEx: endpoint not set (display mode must be vnc://host:port)");
        return 0;
    }
    if (!client_)
        client_ = std::make_shared<op::net::vnc::RfbClient>();
    // 共用会话时可能已被别处连上（Bind 顺序：输入后端先 Bind），此时不再重连。
    if (client_->connected()) {
        _width = client_->width();
        _height = client_->height();
        _client_x = _client_y = 0;
        first_frame_done_ = false;
        return 1;
    }
    op::net::vnc::RfbOptions opts = options_;
    if (!password_.empty())
        opts.password = to_u8(password_); // display 串里的口令优先于选项默认值
    std::string err;
    if (!client_->Connect(endpoint_, opts, &err)) {
        setlog("VncCapture::BindEx: connect %ls failed: %s", endpoint_.c_str(), err.c_str());
        return 0;
    }
    // 尺寸以服务端为准：绑定窗口（通常是桌面）的尺寸和远端桌面无关，
    // 后续 RectConvert 会拿这里的值钳制请求区域。
    _width = client_->width();
    _height = client_->height();
    _client_x = 0;
    _client_y = 0;
    first_frame_done_ = false;
    setlog("VncCapture: connected via %s, remote desktop %dx%d name=%s", client_->transport_desc().c_str(),
           client_->width(), client_->height(), client_->desktop_name().c_str());
    return 1;
}

long VncCapture::UnBindEx() {
    if (client_)
        client_->Close();
    first_frame_done_ = false;
    return 1;
}

void VncCapture::refreshMetrics() {
    if (!client_ || !client_->connected())
        return;
    // DesktopSize 伪编码会改远端尺寸；这里只是把已解析到的最新值同步出去，
    // 真正的解析发生在 RequestUpdate 里。
    _width = client_->width();
    _height = client_->height();
}

void VncCapture::waitForBindReady() {
    if (!client_ || !client_->connected())
        return;
    std::string err;
    // 绑定时先要一帧全量：之后所有截图都能只拿增量。
    if (!client_->RequestUpdate(false, &err)) {
        setlog("VncCapture::waitForBindReady: initial full update failed: %s", err.c_str());
        return;
    }
    first_frame_done_ = true;
    _width = client_->width();
    _height = client_->height();
}

bool VncCapture::ensureSharedFrameCapacity(int width, int height) {
    if (width <= 0 || height <= 0)
        return false;
    const size_t required = sizeof(FrameInfo) + static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    if (_shmem && _shmem->size() >= required)
        return true;
    if (!_pmutex)
        return false;
    _pmutex->lock();
    if (_shmem && _shmem->size() >= required) { // 双检：等锁期间可能已被扩容
        _pmutex->unlock();
        return true;
    }
    delete _shmem; // SharedMemory 析构里关句柄，与 GdiCapture 的扩容路径一致
    _shmem = nullptr;
    auto shmem = std::make_unique<SharedMemory>();
    if (!shmem->open_create(_shared_res_name, required)) {
        _pmutex->unlock();
        setlog(L"VncCapture: rebuild shared memory failed %s size=%llu", _shared_res_name.c_str(),
               static_cast<unsigned long long>(required));
        return false;
    }
    _shmem = shmem.release();
    _pmutex->unlock();
    return true;
}

bool VncCapture::requestCapture(int x1, int y1, int w, int h, Image &img) {
    if (w <= 0 || h <= 0)
        return false;
    if (!client_ || !client_->connected()) {
        setlog("VncCapture::requestCapture: not connected");
        return false;
    }
    std::string err;
    if (!client_->RequestUpdate(true, &err)) {
        setlog("VncCapture::requestCapture: update failed: %s", err.c_str());
        return false;
    }
    const auto *fb = client_->framebuffer();
    if (!fb || fb->width() <= 0 || fb->height() <= 0)
        return false;
    const int fw = fb->width(), fh = fb->height();
    // 远端尺寸可能刚被 DesktopSize 改过，基类里的 _width/_height 要跟着走，
    // 否则 RectConvert 会用旧尺寸钳制请求区域。
    _width = fw;
    _height = fh;

    img.create(w, h);

    // 请求区域可能落在远端桌面之外（本地窗口比远端大 / 拖到边界外）：
    // 越界部分补黑，与 GDI 后端"截不到就是黑"的行为一致。
    std::memset(img.pdata, 0, size_t(w) * size_t(h) * 4);
    const int copy_w = std::min(w, std::max(0, fw - x1));
    if (copy_w > 0) {
        const uint8_t *src = fb->data();
        for (int row = 0; row < h; ++row) {
            const int src_y = y1 + row;
            if (src_y < 0 || src_y >= fh)
                continue;
            std::memcpy(img.ptr<unsigned char>(row), src + (size_t(src_y) * size_t(fw) + size_t(x1)) * 4,
                        size_t(copy_w) * 4);
        }
    }

    // 同步一份到共享帧（帧头 + 整幅远端画面），与 GDI/Hook 后端保持同一种消费口径。
    // 共享段容量按绑定时本地窗口尺寸建，远端更大时按需扩容；失败不影响截图本身。
    if (_pmutex && ensureSharedFrameCapacity(fw, fh)) {
        _pmutex->lock();
        std::byte *pshare = _shmem->data<std::byte>();
        writeFrameInfo(pshare, fw, fh);
        std::memcpy(shared_pixels_of(_shmem), fb->data(), size_t(fw) * size_t(fh) * 4);
        _pmutex->unlock();
    }
    return true;
}

} // namespace op::capture
