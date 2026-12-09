#ifndef OP_NET_VNC_CODEC_H_
#define OP_NET_VNC_CODEC_H_

// RFB 帧解码（2026-12-09，阶段三 #6）。
//
// 支持集合按"实际会遇到"取舍：
//   raw(0)       —— 必须有：唯一所有服务端都支持的编码，也是兜底
//   copyRect(1)  —— 必须有：滚动/拖拽场景下服务端只发偏移，不自己实现就等于每帧全量
//   hextile(5)   —— 必须有：老服务端（TightVNC/RealVNC 老版本）的默认编码
//   zrle(16)     —— 应该有：现代服务端在慢链路上的默认编码，带宽比 raw 低一个数量级
//   tight(7)/JPEG —— 不做：需要 JPEG 解码器与服务端专有扩展；SetEncodings 不声明它，
//                    服务端就不会发（编码是协商的，不是强制的）
//
// 全部解码器都写成"纯函数 + 显式 consumed"：不碰 socket、不抛异常，
// 这样可以用构造好的字节流做确定性单测，也能在拉流线程里按返回值判断
// "数据不够 → 等下一批"还是"协议错 → 断开重连"。

#include <cstddef>
#include <cstdint>
#include <vector>

#include "VncTypes.h"

namespace op::net::vnc {

// zlib 流解压（RFC1950 包装：2 字节头 + DEFLATE + 4 字节 adler32）。
// RFB 的 ZRLE 里**每个矩形**都是一段独立 zlib 流，所以接口是一次性解整段，
// 不做跨矩形复用的流式状态（服务端会重置，复用反而错）。
//
// 签名为什么多了一个出参 `consumed_in`（2026-12-09，本文件唯一一处改动）：
// ZRLE 矩形在线上是「4 字节长度 + 该长度的压缩数据」，而压缩流本身什么时候结束
// 只有 DEFLATE 位流自己知道（BFINAL 位 + 4 字节 adler32 尾）。调用方若要精确推进
// TCP 游标，就必须知道"这段输入里到底有几个字节属于这条 zlib 流"——只看解压结果
// 推不出来（输出的字节数与输入消耗无关）。因此由解压器回报实际吃掉的输入字节数
// （含 2 字节头与 4 字节 adler32 尾）。注意它不重载原有三参形式：多一个"要不要精确
// 游标"的隐形默认参数，正是那种"某个调用点忘了传、整条流从此错位"的坑。
class ZlibInflater {
public:
    // 成功时 out 是完整解压结果，consumed_in = 本条 zlib 流占用的输入字节数。
    // 失败时返回 false，consumed_in 被写成"已经消费掉的字节数"（仅作诊断/催数据用，
    // 调用方不得据此推进游标）。
    bool InflateAll(const uint8_t *in, size_t in_len, std::vector<uint8_t> &out, size_t &consumed_in);
};

// 解码器统一契约：
//   输入 data/len 是"该矩形紧随头部之后的数据"，可能一次给了多个矩形（TCP 合包），
//   所以返回 consumed 表示本矩形吃掉的字节数，调用方据此推进游标。
//   返回 false 表示数据不足或格式非法（此时 consumed 无意义）。
bool DecodeRaw(Framebuffer &fb, const Rect &rect, const PixelSpec &pf, const uint8_t *data, size_t len,
               size_t &consumed);

bool DecodeHextile(Framebuffer &fb, const Rect &rect, const PixelSpec &pf, const uint8_t *data, size_t len,
                   size_t &consumed);

bool DecodeZrle(Framebuffer &fb, const Rect &rect, const PixelSpec &pf, const uint8_t *data, size_t len,
                size_t &consumed);

} // namespace op::net::vnc

#endif // OP_NET_VNC_CODEC_H_
