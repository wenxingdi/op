#include "SharedDict.h"

#include "base/Utils.h"
#include "base/WindowsHandle.h"

#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <windows.h>

namespace op {
namespace ocr {

namespace {

// 名字 → 映射句柄 + 视图。保留句柄是为了让段在所有持有者释放后**不立刻消失**：
// 若发布者进程退出、消费者还没映射，段的生命周期由内核按"最后关闭"决定 ——
// 留一份本进程句柄就没这个竞态。
struct MappingEntry {
    op::win32::unique_handle handle;
    void *view = nullptr;
    size_t size = 0;
};

std::mutex g_shared_dict_mutex;
std::unordered_map<std::wstring, MappingEntry> g_shared_dict_maps;

bool is_name_char_valid(wchar_t ch) {
    // 命名对象的合法字符：除反斜杠（用于 Local\/Global\ 分隔）外不能出现控制字符。
    return ch >= 0x20 && ch != L'/';
}

std::wstring normalize_name(const std::wstring &name) {
    std::wstring trimmed = name;
    // 去掉首尾空白，用户从文本配置里拷来的名字常带 \r\n。
    while (!trimmed.empty() && (trimmed.front() == L' ' || trimmed.front() == L'\t'))
        trimmed.erase(trimmed.begin());
    while (!trimmed.empty() && (trimmed.back() == L' ' || trimmed.back() == L'\t' || trimmed.back() == L'\r' ||
                                trimmed.back() == L'\n'))
        trimmed.pop_back();
    if (trimmed.empty())
        return L"";

    // 已带命名空间前缀时不重复加。
    if (trimmed.rfind(L"Local\\", 0) == 0 || trimmed.rfind(L"Global\\", 0) == 0)
        return trimmed;

    for (wchar_t ch : trimmed) {
        if (!is_name_char_valid(ch))
            return L"";
    }
    return L"Local\\" + trimmed;
}

size_t total_mapping_size(size_t payload_size) {
    // 头部 + 负载，按 64KB 向上取整（映射粒度是 64KB，取整后消费者看到的
    // 区域大小与实际申请一致，避免 VirtualQuery 报出的 RegionSize 比预期小）。
    const size_t needed = sizeof(SharedDictHeader) + payload_size;
    const size_t grain = 64u * 1024u;
    return ((needed + grain - 1u) / grain) * grain;
}

} // namespace

std::wstring NormalizeSharedDictName(const std::wstring &name) {
    return normalize_name(name);
}

uint64_t SharedDictChecksum(const void *data, size_t size) {
    // FNV-1a 64：无查表、实现极短，发布端与校验端必须用同一份代码。
    constexpr uint64_t kOffset = 1469598103934665603ull;
    constexpr uint64_t kPrime = 1099511628211ull;
    uint64_t hash = kOffset;
    const auto *bytes = static_cast<const unsigned char *>(data);
    for (size_t i = 0; i < size; ++i) {
        hash ^= static_cast<uint64_t>(bytes[i]);
        hash *= kPrime;
    }
    return hash;
}

bool PublishSharedDict(const std::wstring &name, const void *payload, size_t payload_size) {
    if (!payload || payload_size == 0 || payload_size > kSharedDictMaxPayload)
        return false;

    const std::wstring key = normalize_name(name);
    if (key.empty())
        return false;

    std::lock_guard<std::mutex> lock(g_shared_dict_mutex);

    // 旧映射先拆掉：同名覆盖时若不拆，本进程还看着老视图。
    auto existing = g_shared_dict_maps.find(key);
    if (existing != g_shared_dict_maps.end()) {
        if (existing->second.view)
            ::UnmapViewOfFile(existing->second.view);
        g_shared_dict_maps.erase(existing);
    }

    const size_t mapping_size = total_mapping_size(payload_size);
    HANDLE raw = ::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                      static_cast<DWORD>(mapping_size >> 32),
                                      static_cast<DWORD>(mapping_size & 0xffffffffu), key.c_str());
    if (!raw)
        return false;

    MappingEntry entry;
    entry.handle.reset(raw);
    entry.view = ::MapViewOfFile(raw, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    if (!entry.view) {
        ::CloseHandle(raw);
        return false;
    }
    entry.size = mapping_size;

    auto *header = static_cast<SharedDictHeader *>(entry.view);
    header->magic = kSharedDictMagic;
    header->version = kSharedDictVersion;
    header->payload = static_cast<uint32_t>(payload_size);
    header->reserved = 0;
    header->checksum = SharedDictChecksum(payload, payload_size);
    std::memcpy(static_cast<unsigned char *>(entry.view) + sizeof(SharedDictHeader), payload, payload_size);

    // FlushViewOfFile：消费者可能在另一个会话/进程立刻读取，先落一次对页文件映射
    // 不是必须的（它本来就在物理内存里），但能保证写者在返回前对其它进程可见。
    ::FlushViewOfFile(entry.view, sizeof(SharedDictHeader) + payload_size);

    g_shared_dict_maps.emplace(key, std::move(entry));
    return true;
}

bool FetchSharedDict(const std::wstring &name, std::vector<uint8_t> &out) {
    out.clear();
    const std::wstring key = normalize_name(name);
    if (key.empty())
        return false;

    {
        std::lock_guard<std::mutex> lock(g_shared_dict_mutex);
        // 本进程已发布过同名段：直接读自己的视图，省一次 OpenFileMapping。
        auto it = g_shared_dict_maps.find(key);
        if (it != g_shared_dict_maps.end() && it->second.view) {
            const auto *header = static_cast<const SharedDictHeader *>(it->second.view);
            if (header->magic != kSharedDictMagic || header->version != kSharedDictVersion ||
                header->payload == 0 || header->payload > kSharedDictMaxPayload)
                return false;
            const auto *bytes = static_cast<const unsigned char *>(it->second.view) + sizeof(SharedDictHeader);
            if (SharedDictChecksum(bytes, header->payload) != header->checksum)
                return false;
            out.assign(bytes, bytes + header->payload);
            return true;
        }
    }

    // 跨进程读取：单独开句柄、映射、拷出、立刻释放，不缓存 —— 消费者拿到的是
    // 字节拷贝，之后发布者覆盖同名字段也不会影响已取到的数据。
    HANDLE raw = ::OpenFileMappingW(FILE_MAP_READ, FALSE, key.c_str());
    if (!raw)
        return false;
    op::win32::unique_handle handle(raw);

    const void *view = ::MapViewOfFile(raw, FILE_MAP_READ, 0, 0, 0);
    if (!view)
        return false;

    bool ok = false;
    auto *header = static_cast<const SharedDictHeader *>(view);
    if (header->magic == kSharedDictMagic && header->version == kSharedDictVersion && header->payload > 0 &&
        header->payload <= kSharedDictMaxPayload) {
        const auto *bytes = static_cast<const unsigned char *>(view) + sizeof(SharedDictHeader);
        if (SharedDictChecksum(bytes, header->payload) == header->checksum) {
            out.assign(bytes, bytes + header->payload);
            ok = true;
        }
    }

    ::UnmapViewOfFile(view);
    return ok;
}

void ReleaseSharedDict(const std::wstring &name) {
    const std::wstring key = normalize_name(name);
    if (key.empty())
        return;

    std::lock_guard<std::mutex> lock(g_shared_dict_mutex);
    auto it = g_shared_dict_maps.find(key);
    if (it == g_shared_dict_maps.end())
        return;
    if (it->second.view)
        ::UnmapViewOfFile(it->second.view);
    g_shared_dict_maps.erase(it);
}

} // namespace ocr
} // namespace op
