#pragma once
#ifndef OP_CAPTURE_BACKENDS_GDI_CAPTURE_H_
#define OP_CAPTURE_BACKENDS_GDI_CAPTURE_H_
#include "../ICaptureBackend.h"
#include "../../base/Types.h"
#include <thread>
namespace op {
struct Image;
}

namespace op::capture {

class GdiCapture : public ICaptureBackend {
  public:
    GdiCapture();
    ~GdiCapture();
    // 绑定
    long BindEx(HWND _hwnd, long render_type) override;
    // 解绑
    long UnBindEx() override;

    virtual bool requestCapture(int x1, int y1, int w, int h, Image &img) override;
    // 绑定后窗口 resize/最大化/去边框会改变客户区尺寸；RectConvert 用 get_width()/get_height()
    // 钳制请求区域上限，故每次截图前刷新一次，避免放大后被钳到绑定时刻的旧尺寸。
    void refreshMetrics() override;

  private:
    // 设备句柄
    HDC _hdc = NULL;
    int _device_caps = 0;
    HDC _hmdc = NULL;
    // 位图句柄
    HBITMAP _hbmpscreen = NULL;
    HBITMAP _hbmp_old = NULL;
    BITMAPINFOHEADER _bih = {0}; // 位图信息头（GetDIBits 用；原 _bfh 文件头无消费者，已删）
    int dx_, dy_;                // 去除标题栏
    // 2026-12-10（op-perf 提效）：复用的 DIB 位图缓存。
    // 原实现在每次抓图时 CreateCompatibleBitmap + SelectObject + DeleteObject，
    // 1366x768 下这一组调用约占单帧 3~5ms；同一窗口连续抓图尺寸不变，可以复用。
    HBITMAP _cached_bmp = NULL;  // 已选进 _hmdc 的位图
    HGDIOBJ _cached_prev = NULL; // 选缓存位图前 _hmdc 里的原对象（销毁时换回）
    int _cached_bmp_w = 0;       // 缓存位图尺寸，尺寸变化才重建
    int _cached_bmp_h = 0;
    // 取一张 w*h 的兼容位图并选进 _hmdc；尺寸与缓存一致时直接复用。
    bool acquire_capture_bitmap(int w, int h);
    // 说明（2026-12-11 opt2）：曾试验过「BitBlt 直接落进顶向下 DIB 节」以省掉 GetDIBits。
    // 实测 1366x768：BitBlt->兼容位图 13.65ms + GetDIBits 0.39ms = 14.04ms，
    // 而 BitBlt->DIBSection 单步就要 14.08ms —— 并不更优，故整条 DIB 节分支连同
    // acquire_dib_section/release_dib_section 已删除，避免几百行死代码。
    // bytearray temp_src;
    void release_device_context();
    // 帧头写入已收拢到基类 writeFrameInfo（原私有 fmtFrameInfo 三后端重复实现）。
    // 帧写共享段前确保容量（绑定后窗口 resize 放大时按需重建，防越界写）。
    bool ensureSharedFrameCapacity(int width, int height);
};

} // namespace op::capture

#endif // OP_CAPTURE_BACKENDS_GDI_CAPTURE_H_
