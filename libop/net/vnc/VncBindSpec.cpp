#include "VncBindSpec.h"

#define NOMINMAX
#include <windows.h>

#include <cstdlib>
#include <vector>

namespace op::net::vnc {

namespace {

std::wstring lower(const std::wstring &s) {
    std::wstring out = s;
    for (auto &c : out)
        if (c >= L'A' && c <= L'Z')
            c = wchar_t(c - L'A' + L'a');
    return out;
}

std::wstring trim(const std::wstring &s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && (s[b] == L' ' || s[b] == L'\t'))
        ++b;
    while (e > b && (s[e - 1] == L' ' || s[e - 1] == L'\t'))
        --e;
    return s.substr(b, e - b);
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

std::vector<std::wstring> split(const std::wstring &s, wchar_t sep) {
    std::vector<std::wstring> parts;
    std::wstring cur;
    for (wchar_t c : s) {
        if (c == sep) {
            parts.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    parts.push_back(cur);
    return parts;
}

} // namespace

bool IsVncSpec(const std::wstring &sdisplay) {
    const std::wstring s = lower(trim(sdisplay));
    return s.rfind(L"vnc:", 0) == 0 || s.rfind(L"vnc://", 0) == 0 || s.rfind(L"vnc+ws://", 0) == 0 ||
           s.rfind(L"vnc+pipe://", 0) == 0;
}

bool ParseVncBindSpec(const std::wstring &sdisplay, VncBindSpec &out, std::string *err) {
    VncBindSpec spec;

    // 1) 拆端点与选项：第一个 '|' 之后全是 k=v 列表（';' 或 ',' 分隔）。
    std::wstring text = trim(sdisplay);
    std::wstring option_text;
    const size_t bar = text.find(L'|');
    if (bar != std::wstring::npos) {
        option_text = text.substr(bar + 1);
        text = trim(text.substr(0, bar));
    }

    // 2) URL userinfo（`:pass@host`）：口令先取这里，后面可用 pwd= 覆盖。
    //    只在 host 部分找 '@'，避免 ws 的 path 里出现 '@' 时误判。
    {
        const size_t scheme_end = text.find(L"://");
        const size_t host_begin = scheme_end == std::wstring::npos ? 0 : scheme_end + 3;
        const size_t slash = text.find(L'/', host_begin);
        const size_t at = text.find(L'@', host_begin);
        if (at != std::wstring::npos && (slash == std::wstring::npos || at < slash)) {
            const std::wstring userinfo = text.substr(host_begin, at - host_begin);
            const size_t colon = userinfo.find(L':');
            if (colon != std::wstring::npos)
                spec.password = userinfo.substr(colon + 1);
            text = text.substr(0, host_begin) + text.substr(at + 1);
        }
    }

    if (!ParseEndpoint(text, spec.endpoint, err))
        return false;
    spec.endpoint_text = text;

    // 3) 选项。
    for (auto raw : split(option_text, L';')) {
        for (auto piece : split(raw, L',')) {
            piece = trim(piece);
            if (piece.empty())
                continue;
            const size_t eq = piece.find(L'=');
            if (eq == std::wstring::npos) {
                if (err)
                    *err = "vnc option must be key=value: " + to_u8(piece);
                return false;
            }
            const std::wstring key = lower(trim(piece.substr(0, eq)));
            const std::wstring value = trim(piece.substr(eq + 1));

            if (key == L"pwd" || key == L"password") {
                spec.password = value;
            } else if (key == L"enc" || key == L"encoding") {
                const std::wstring v = lower(value);
                // 只接受本客户端已实现的编码；auto 表示由服务端在四种里挑。
                // 写错值必须报错：静默回落 auto 会让"配了 zrle 却没生效"变成悬案。
                if (v != L"auto" && v != L"raw" && v != L"hextile" && v != L"zrle") {
                    if (err)
                        *err = "unsupported vnc encoding: " + to_u8(value) + " (auto|raw|hextile|zrle)";
                    return false;
                }
                spec.encoding = to_u8(v);
                // auto 交给默认顺序（zrle>hextile>copyrect>raw）；其余把选中项排表头。
                // VNC 编码号：raw=0 / copyrect=1 / hextile=5 / zrle=16。
                spec.options.preferred_encoding = v == L"raw"      ? 0
                                                  : v == L"hextile" ? 5
                                                  : v == L"zrle"    ? 16
                                                                    : -1;
            } else if (key == L"timeout" || key == L"io_timeout") {
                const long v = ::wcstol(value.c_str(), nullptr, 10);
                if (v < 200 || v > 120000) {
                    if (err)
                        *err = "vnc timeout out of range (200..120000): " + to_u8(value);
                    return false;
                }
                spec.options.io_timeout_ms = int(v);
            } else if (key == L"fps") {
                const long v = ::wcstol(value.c_str(), nullptr, 10);
                if (v < 0 || v > 120) {
                    if (err)
                        *err = "vnc fps out of range (0..120): " + to_u8(value);
                    return false;
                }
                spec.fps = int(v);
            } else if (key == L"pull") {
                spec.pull = value == L"1" || lower(value) == L"true";
            } else {
                // 未知键直接报错：拼错的 `vnc.pwd` 被静默忽略，用户只会看到
                // "密码错误"，排查成本远高于这里直接拒绝。
                if (err)
                    *err = "unknown vnc option: " + to_u8(key);
                return false;
            }
        }
    }

    spec.options.password = to_u8(spec.password);
    out = spec;
    return true;
}

} // namespace op::net::vnc
