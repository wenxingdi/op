#ifndef OP_NET_VNC_CRYPTO_H_
#define OP_NET_VNC_CRYPTO_H_

// VNC 客户端需要、而 libop 现有 crypto 里没有的两块原语（2026-12-09，阶段三 #6）。
//
// 1) DES-ECB 单块加密：RFB 3.3/3.7/3.8 的 "VNC Authentication"（安全类型 2）
//    就是用 DES 加密服务端下发的 16 字节 challenge。这条路径**没有**替代方案：
//    不支持它就只能连"无认证"服务端，而真实 VNC（TightVNC/UltraVNC/RealVNC）默认都带密码。
// 2) SHA1：WebSocket 握手（Sec-WebSocket-Accept = base64(sha1(key + GUID))）。
//    libop 现有 CryptoBox 只有 AES-GCM / PBKDF2-SHA256，没有 SHA1，也没有 DES。
//
// 为什么自己写而不是引入依赖：这两个原语各百来行、有公开测试向量可钉死，
// 而引入 OpenSSL/mbedTLS 会让这个 COM 插件的体积与部署面多一个数量级的负担。

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace op::net::vnc {

// 单块 DES ECB 加密（8 字节 in → 8 字节 out）。key 亦是 8 字节。
// 只做加密：VNC 认证不需要解密。
void DesEncryptBlock(const uint8_t key[8], const uint8_t in[8], uint8_t out[8]);

// VNC Authentication：按 RFB 规范把密码整理成 8 字节 DES key，
// 每个字节的位序反转（MSB↔LSB）—— 这一步漏掉就会出现"密码对但服务端拒绝"。
// 密码不足 8 字节补 0，超过取前 8 字节。返回 16 字节应答。
std::array<uint8_t, 16> VncAuthResponse(const std::string &password, const uint8_t challenge[16]);

// 标准 SHA1 摘要。
std::array<uint8_t, 20> Sha1(const uint8_t *data, size_t len);
inline std::array<uint8_t, 20> Sha1(const std::string &s) {
    return Sha1(reinterpret_cast<const uint8_t *>(s.data()), s.size());
}

} // namespace op::net::vnc

#endif // OP_NET_VNC_CRYPTO_H_
