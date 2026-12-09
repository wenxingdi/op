#include "DisplayBindOptions.h"

#include <vector>

namespace op::hook {
namespace {

std::wstring trim(const std::wstring &s) {
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == L' ' || s[b] == L'\t' || s[b] == L'\r' || s[b] == L'\n'))
        ++b;
    while (e > b && (s[e - 1] == L' ' || s[e - 1] == L'\t' || s[e - 1] == L'\r' || s[e - 1] == L'\n'))
        --e;
    return s.substr(b, e - b);
}

std::wstring lower(const std::wstring &s) {
    std::wstring r = s;
    for (auto &c : r) {
        if (c >= L'A' && c <= L'Z')
            c = wchar_t(c - L'A' + L'a');
    }
    return r;
}

std::vector<std::wstring> split(const std::wstring &text, wchar_t a, wchar_t b) {
    std::vector<std::wstring> out;
    std::wstring cur;
    for (wchar_t c : text) {
        if (c == a || c == b) {
            out.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    out.push_back(cur);
    return out;
}

// UTF-16 → 窄串只用于错误信息，ASCII 足够；非 ASCII 一律替换为 '?'，
// 避免在 GBK 环境的 setlog 里出现半截多字节。
std::string narrow(const std::wstring &s) {
    std::string out;
    out.reserve(s.size());
    for (wchar_t c : s)
        out.push_back(c < 0x80 ? char(c) : '?');
    return out;
}

} // namespace

bool SplitDisplaySpec(const std::wstring &spec, std::wstring &name, std::wstring &options_text) {
    options_text.clear();
    size_t cut = std::wstring::npos;
    for (size_t i = 0; i < spec.size(); ++i) {
        if (spec[i] == L'|' || spec[i] == L';') {
            cut = i;
            break;
        }
    }
    name = trim(cut == std::wstring::npos ? spec : spec.substr(0, cut));
    if (cut != std::wstring::npos)
        options_text = trim(spec.substr(cut + 1));
    return !name.empty();
}

bool ParseInjectMode(const std::wstring &value, InjectMode &mode) {
    const std::wstring v = lower(trim(value));
    if (v == L"auto") {
        mode = InjectMode::Auto;
        return true;
    }
    if (v == L"remote") {
        mode = InjectMode::Remote;
        return true;
    }
    if (v == L"winhook" || v == L"hook") {
        mode = InjectMode::WindowHook;
        return true;
    }
    return false;
}

const wchar_t *InjectModeName(InjectMode mode) {
    switch (mode) {
    case InjectMode::Remote:
        return L"remote";
    case InjectMode::WindowHook:
        return L"winhook";
    case InjectMode::Auto:
    default:
        return L"auto";
    }
}

bool ParseDisplayBindOptions(const std::wstring &options_text, DisplayBindOptions &out, std::string *err) {
    DisplayBindOptions parsed;
    const std::wstring text = trim(options_text);
    if (!text.empty()) {
        for (const std::wstring &piece_raw : split(text, L'|', L';')) {
            const std::wstring piece = trim(piece_raw);
            if (piece.empty())
                continue; // 允许 "a;;b" 这种手写冗余
            const size_t eq = piece.find(L'=');
            if (eq == std::wstring::npos) {
                if (err)
                    *err = "display option without '=': " + narrow(piece);
                return false;
            }
            const std::wstring key = lower(trim(piece.substr(0, eq)));
            const std::wstring value = trim(piece.substr(eq + 1));
            if (key == L"dx.inject" || key == L"inject") {
                InjectMode mode = InjectMode::Auto;
                if (!ParseInjectMode(value, mode)) {
                    if (err)
                        *err = "unknown dx.inject value: " + narrow(value) +
                               " (expect auto|remote|winhook)";
                    return false;
                }
                parsed.inject = mode;
                parsed.inject_specified = true;
            } else {
                // 未知键必须报错：见头文件注释里的 `wndhook` 拼写事故。
                if (err)
                    *err = "unknown display option: " + narrow(piece);
                return false;
            }
        }
    }
    out = parsed;
    return true;
}

} // namespace op::hook
