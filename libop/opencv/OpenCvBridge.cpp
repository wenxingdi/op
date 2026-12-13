#include "OpenCvBridge.h"

#include "../base/JsonUtils.h"
#include "../base/Utils.h"

#include <algorithm>
#include <sstream>

namespace opcv::bridge {

MatchColorMode ParseColorMode(long color_mode) {
    return color_mode == 0 ? MatchColorMode::Color : MatchColorMode::Gray;
}

std::wstring BuildMatchJson(const MatchResult &match, bool ok) {
    if (!ok) {
        return L"{\"ok\":0}";
    }

    std::wostringstream oss;
    oss << L"{\"ok\":1,\"x\":" << match.x << L",\"y\":" << match.y << L",\"width\":" << match.width
        << L",\"height\":" << match.height << L",\"score\":" << op::internal::json::FormatDouble(match.score)
        << L"}";
    return oss.str();
}

std::wstring BuildRotatedMatchJson(const MatchResult &match, double angle, bool ok) {
    if (!ok) {
        return L"{\"ok\":0}";
    }

    std::wostringstream oss;
    oss << L"{\"ok\":1,\"x\":" << match.x << L",\"y\":" << match.y << L",\"width\":" << match.width
        << L",\"height\":" << match.height << L",\"score\":" << op::internal::json::FormatDouble(match.score)
        << L",\"angle\":" << op::internal::json::FormatDouble(angle) << L"}";
    return oss.str();
}

std::wstring BuildNamedMatchJson(const NamedMatchResult &match, bool ok) {
    if (!ok) {
        return L"{\"ok\":0}";
    }

    std::wostringstream oss;
    oss << L"{\"ok\":1,\"name\":\"" << op::internal::json::EscapeString(match.name) << L"\",\"x\":"
        << match.match.x << L",\"y\":" << match.match.y << L",\"width\":" << match.match.width << L",\"height\":"
        << match.match.height << L",\"score\":" << op::internal::json::FormatDouble(match.match.score) << L"}";
    return oss.str();
}

std::wstring BuildAllMatchesJson(const std::vector<NamedMatchResult> &matches, bool ok) {
    std::wostringstream oss;
    oss << L"{\"ok\":" << (ok ? 1 : 0) << L",\"results\":[";
    for (size_t i = 0; i < matches.size(); ++i) {
        if (i != 0) {
            oss << L",";
        }
        oss << L"{\"name\":\"" << op::internal::json::EscapeString(matches[i].name) << L"\",\"x\":"
            << matches[i].match.x << L",\"y\":" << matches[i].match.y << L",\"width\":"
            << matches[i].match.width << L",\"height\":" << matches[i].match.height
            << L",\"score\":" << op::internal::json::FormatDouble(matches[i].match.score) << L"}";
    }
    oss << L"]}";
    return oss.str();
}

bool ParseTemplateNames(const wchar_t *text, std::vector<std::wstring> &names) {
    names.clear();
    if (text == nullptr || text[0] == L'\0') {
        return false;
    }

    split(text, names, L"|");
    names.erase(
        std::remove_if(names.begin(), names.end(), [](const std::wstring &value) { return value.empty(); }),
        names.end());
    return !names.empty();
}

bool ParseScaleList(const wchar_t *text, std::vector<double> &scales) {
    scales.clear();
    if (text == nullptr || text[0] == L'\0') {
        return true;
    }

    std::vector<std::wstring> parts;
    split(text, parts, L"|");
    for (const auto &part : parts) {
        if (part.empty()) {
            continue;
        }
        try {
            const double scale = std::stod(part);
            if (scale > 0.0) {
                scales.push_back(scale);
            }
        } catch (...) {
            return false;
        }
    }
    return true;
}

// 解析角度列表 "0|15|-15|30"；空串返回默认角度集（覆盖常见的小幅旋转场景）。
// 单项解析失败返回 false；越界项（|angle| > 180）被忽略；全部无效时返回 false。
bool ParseAngleList(const wchar_t *text, std::vector<double> &angles) {
    angles.clear();
    if (text == nullptr || text[0] == L'\0') {
        angles = {0.0, 15.0, -15.0, 30.0, -30.0};
        return true;
    }

    std::vector<std::wstring> parts;
    split(text, parts, L"|");
    for (const auto &part : parts) {
        if (part.empty()) {
            continue;
        }
        try {
            const double angle = std::stod(part);
            if (angle >= -180.0 && angle <= 180.0) {
                angles.push_back(angle);
            }
        } catch (...) {
            return false;
        }
    }
    return !angles.empty();
}

bool CaptureRegion(
    op::binding::BindingSession &binding_session,
    op::image::ImageSearchService &image_proc,
    long x,
    long y,
    long width,
    long height,
    ImageHandle &source,
    Region &region,
    int &origin_x,
    int &origin_y) {
    source = {};
    region = {};
    origin_x = 0;
    origin_y = 0;

    if (width <= 0 || height <= 0) {
        return false;
    }

    long x1 = x;
    long y1 = y;
    long x2 = x + width;
    long y2 = y + height;
    if (!binding_session.check_bind() || !binding_session.RectConvert(x1, y1, x2, y2)) {
        return false;
    }
    if (!binding_session.requestCapture(x1, y1, x2 - x1, y2 - y1, image_proc._src)) {
        setlog("error requestCapture");
        return false;
    }
    // 换了帧：找图的灰度/积分图缓存代次必须推进（这里与 OpCaptureHelpers 是两条
    // 独立的截屏入口，漏一处就会出现"同一实例先 find_pic 再走 OpenCV 找图，
    // 后者拿到上一帧缓存"的错。两处都要改）。
    image_proc.mark_src_dirty();

    image_proc.set_offset(x1, y1);
    auto &img = image_proc._src;
    if (img.empty() || img.pdata == nullptr || img.width <= 0 || img.height <= 0) {
        return false;
    }

    source.width = img.width;
    source.height = img.height;
    source.channels = 4;
    source.bytes.assign(img.pdata, img.pdata + static_cast<size_t>(img.size() * 4));

    region.x = 0;
    region.y = 0;
    region.width = img.width;
    region.height = img.height;
    origin_x = x1;
    origin_y = y1;
    return true;
}

} // namespace opcv::bridge
