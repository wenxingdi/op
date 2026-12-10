// OpFile.cpp: 文件模块实现（P1 新增 2026-10-15，参考 OLA 文件模块常用子集）。
// 全部为无状态纯 Win32/STD 操作，不依赖 OpContext。
#include "OpResult.h"

#include "../base/WindowsHandle.h"

#include <libop.h>

#include <Windows.h>

// Windows.h 宏会把 Op::CopyFile/MoveFile/DeleteFile 的定义名改写为 *W 后缀，
// 导致与 libop.h 中的声明不匹配（C2888），此处局部取消映射。
#undef CopyFile
#undef MoveFile
#undef DeleteFile

#include <algorithm>
#include <string>
#include <vector>

namespace {

// CP_UTF8 双向转换（Utils 只有 utf8_to_ansi（经 CP_ACP），无 wstring 版；
// MiniImage.h 的 utf8_to_wstring 属图像模块命名空间，文件模块自含一份）。
std::wstring utf8_to_wstring(const std::string &s) {
    if (s.empty())
        return L"";
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0)
        return L"";
    std::wstring out(n, L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string wstring_to_utf8(const std::wstring &s) {
    if (s.empty())
        return "";
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0)
        return "";
    std::string out(n, '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), n, nullptr, nullptr);
    return out;
}

// 规范化路径中的正斜杠并剔除首尾空白；空输入返回 false。
bool normalize_path(const wchar_t *path, std::wstring &out) {
    if (!path)
        return false;
    out = path;
    const auto first = out.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos) {
        out.clear();
        return false;
    }
    const auto last = out.find_last_not_of(L" \t\r\n");
    out = out.substr(first, last - first + 1);
    std::replace(out.begin(), out.end(), L'/', L'\\');
    return !out.empty();
}

// 逐级创建目录（已存在视为成功）。
bool create_folder_recursive(const std::wstring &folder) {
    if (folder.empty())
        return false;
    if (::CreateDirectoryW(folder.c_str(), nullptr))
        return true;
    if (::GetLastError() == ERROR_ALREADY_EXISTS) {
        // 已存在但须确认它是目录（同名文件应判失败）
        const DWORD attr = ::GetFileAttributesW(folder.c_str());
        return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
    }
    if (::GetLastError() != ERROR_PATH_NOT_FOUND)
        return false;
    // 父目录不存在：递归创建父级后重试
    const auto pos = folder.find_last_of(L'\\');
    if (pos == std::wstring::npos || pos == 0)
        return false;
    if (!create_folder_recursive(folder.substr(0, pos)))
        return false;
    return ::CreateDirectoryW(folder.c_str(), nullptr) != FALSE || ::GetLastError() == ERROR_ALREADY_EXISTS;
}

// 深度优先递归删除目录树（文件 + 子目录）。
bool delete_folder_recursive(const std::wstring &folder) {
    const std::wstring search = folder + L"\\*";
    WIN32_FIND_DATAW fd = {};
    HANDLE find = ::FindFirstFileW(search.c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE)
        return ::RemoveDirectoryW(folder.c_str()) != FALSE;
    bool ok = true;
    do {
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..")
            continue;
        const std::wstring full = folder + L"\\" + name;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!delete_folder_recursive(full))
                ok = false;
        } else if (::DeleteFileW(full.c_str()) == FALSE) {
            ok = false;
        }
    } while (::FindNextFileW(find, &fd));
    ::FindClose(find);
    if (::RemoveDirectoryW(folder.c_str()) == FALSE)
        ok = false;
    return ok;
}

// UTF-8 文本读取：带 BOM 则剔除，按 CP_UTF8 解码。
bool read_utf8_file(const std::wstring &path, std::wstring &out) {
    const op::win32::unique_handle file(::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file)
        return false;
    const DWORD file_size = ::GetFileSize(file.get(), nullptr);
    if (file_size == INVALID_FILE_SIZE)
        return false;
    if (file_size == 0) {
        out.clear();
        return true;
    }
    std::string raw(file_size, '\0');
    DWORD read = 0;
    if (::ReadFile(file.get(), raw.data(), file_size, &read, nullptr) == FALSE)
        return false;
    raw.resize(read);
    // 剔除 UTF-8 BOM
    if (raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF && static_cast<unsigned char>(raw[1]) == 0xBB &&
        static_cast<unsigned char>(raw[2]) == 0xBF)
        raw.erase(0, 3);
    out = utf8_to_wstring(raw);
    return true;
}

// UTF-8 文本写入：带 BOM，**先写同目录临时文件再原子替换**（与 ReadFileString 配对）。
// 旧实现直接 CREATE_ALWAYS 截断目标文件，两个真实风险：
//   ① 写到一半失败（磁盘满 / 进程被杀）会把原文件毁成半截甚至 0 字节，配置类文件不可恢复；
//   ② 没有 FlushFileBuffers ⇒ 返回成功但内容仍在系统缓存，断电/蓝屏即丢（与 SaveDict 的
//      "假成功" 同类）。改为 tmp + 落盘 + MoveFileEx 替换后，失败时原文件原样保留。
bool write_utf8_file(const std::wstring &path, const std::wstring &content) {
    const std::wstring tmp = path + L".optmp"; // 同目录 ⇒ 同卷，MoveFileEx 才能原子替换
    bool ok = false;
    {
        const op::win32::unique_handle file(::CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                                          FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!file)
            return false;
        const std::string utf8 = wstring_to_utf8(content);
        const char bom[] = {'\xEF', '\xBB', '\xBF'};
        DWORD written = 0;
        ok = ::WriteFile(file.get(), bom, sizeof(bom), &written, nullptr) != FALSE && written == sizeof(bom);
        if (ok && !utf8.empty()) {
            ok = ::WriteFile(file.get(), utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr) != FALSE &&
                 written == static_cast<DWORD>(utf8.size());
        }
        if (ok)
            ok = ::FlushFileBuffers(file.get()) != FALSE; // 落盘后才允许替换
    } // 句柄必须先关闭，否则 MoveFileEx 因被占用失败
    if (!ok) {
        ::DeleteFileW(tmp.c_str());
        return false;
    }
    // 目标文件若正被其它进程/线程打开（编辑器、日志查看器、脚本读循环），Windows 上替换会
    // 间歇返回 ERROR_ACCESS_DENIED —— 实测并发读下 300 次替换失败 65 次（22%），且读者带了
    // FILE_SHARE_DELETE 也一样。所以必须重试，否则"写配置文件"会莫名失败。只对可恢复错误
    // 重试；只读目标/路径非法等立即失败（原文件保持不动）。
    for (int attempt = 0;; ++attempt) {
        if (::MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE)
            return true;
        const DWORD err = ::GetLastError();
        const bool retryable =
            err == ERROR_ACCESS_DENIED || err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION;
        if (!retryable || attempt >= 7) {
            ::SetLastError(err);
            ::DeleteFileW(tmp.c_str()); // 替换失败：清临时件，原文件保持不动
            return false;
        }
        ::Sleep(4);
    }
}

// ---- INI 读写（批 A 2026-12-10）----
//
// 不用 Win32 的 GetPrivateProfileStringW/WritePrivateProfileStringW，原因有三：
//   ① 它们是**逐键读写**，一次读全量需要先 EnumSections 再 EnumKeys，累计开销远大于读一次文件；
//   ② 它们的返回值语义含混（缓存、0 长度、默认值三种情况分不开），且不做 UTF-8；
//   ③ 用户要求"OP 自己的格式、用标准的即可"——格式仍是标准 INI 文本，
//      但读写走本文件已有的 read_utf8_file/write_utf8_file（UTF-8 + 原子替换），
//      跨语言直接看文件即可，不引入私有编码。
//
// 兼容目标：节名/键名**大小写不敏感**（Windows 惯例）；值两侧空白剔除；
// 支持 `;` 与 `#` 整行注释；支持 `[section]` 前有空白；保留文件原有的其它节与注释。

struct IniEntry {
    std::wstring section;
    std::wstring key;
    std::wstring value;
};

struct IniSection {
    std::wstring name;
    std::vector<std::pair<std::wstring, std::wstring>> keys;
};

std::wstring trim_ws(const std::wstring &s) {
    const auto first = s.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos)
        return L"";
    const auto last = s.find_last_not_of(L" \t\r\n");
    return s.substr(first, last - first + 1);
}

bool iequals(const std::wstring &a, const std::wstring &b) {
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (::towlower(a[i]) != ::towlower(b[i]))
            return false;
    }
    return true;
}

// 把整个 INI 文本解析成 [(section, key, value)]，**丢弃**节外的孤立键与注释。
// 节名为空（第一个 [xxx] 之前）的键不收，写回时也不会动它们——那部分属于"注释区"，
// 而被丢弃意味着直接改写会**丢掉注释**。所以写回走 update_ini_file 的逐行改写路径。
void parse_ini(const std::wstring &text, std::vector<IniEntry> &out) {
    out.clear();
    std::wstring section;
    size_t pos = 0;
    while (pos <= text.size()) {
        auto eol = text.find(L'\n', pos);
        if (eol == std::wstring::npos)
            eol = text.size();
        std::wstring line = text.substr(pos, eol - pos);
        pos = eol + 1;
        if (!line.empty() && line.back() == L'\r')
            line.pop_back();
        const std::wstring trimmed = trim_ws(line);
        if (trimmed.empty() || trimmed[0] == L';' || trimmed[0] == L'#')
            continue;
        if (trimmed.front() == L'[') {
            const auto close = trimmed.find(L']');
            if (close != std::wstring::npos) {
                section = trim_ws(trimmed.substr(1, close - 1));
                continue;
            }
        }
        const auto eq = trimmed.find(L'=');
        if (eq == std::wstring::npos || section.empty())
            continue;
        out.push_back({section, trim_ws(trimmed.substr(0, eq)), trim_ws(trimmed.substr(eq + 1))});
    }
}

// 在已解析条目里按 (section, key) 找值；找不到返回 false。
bool find_ini_value(const std::vector<IniEntry> &entries, const std::wstring &section, const std::wstring &key,
                    std::wstring &value) {
    for (const auto &e : entries) {
        if (iequals(e.section, section) && iequals(e.key, key)) {
            value = e.value;
            return true;
        }
    }
    return false;
}

// 逐行改写 INI：只动目标节里的目标键，其余内容（含注释、节顺序、其它键）原样保留。
//   mode 0 = 设置/覆盖（不存在则追加到该节末尾；节不存在则新建在文件末尾）
//   mode 1 = 删除（不存在视为成功）
// 返回是否发生了变更（用于决定要不要落盘）。
bool update_ini_text(std::wstring &text, const std::wstring &section, const std::wstring &key, const std::wstring &value,
                     bool remove_only) {
    std::vector<std::wstring> lines;
    { // 保留换行风格：统一用 CRLF（Windows INI 惯例，且 Notepad 老版本只认 CRLF）
        size_t pos = 0;
        while (pos <= text.size()) {
            auto eol = text.find(L'\n', pos);
            if (eol == std::wstring::npos)
                eol = text.size();
            std::wstring line = text.substr(pos, eol - pos);
            pos = eol + 1;
            if (!line.empty() && line.back() == L'\r')
                line.pop_back();
            lines.push_back(line);
            if (eol == text.size())
                break;
        }
    }
    // 去掉末尾的空行尾巴（最后一段常常是 ""）
    while (!lines.empty() && lines.back().empty())
        lines.pop_back();

    std::wstring cur_section;
    size_t section_start = std::wstring::npos; // 目标节 '[' 行下标
    size_t section_end = std::wstring::npos;   // 目标节最后一个内容行的下标（含）
    size_t key_line = std::wstring::npos;
    std::wstring original_key; // 盘上原有的键名写法（覆盖时沿用，见下）

    for (size_t i = 0; i < lines.size(); ++i) {
        const std::wstring t = trim_ws(lines[i]);
        if (t.empty() || t[0] == L';' || t[0] == L'#')
            continue;
        if (t.front() == L'[') {
            const auto close = t.find(L']');
            if (close != std::wstring::npos) {
                cur_section = trim_ws(t.substr(1, close - 1));
                if (iequals(cur_section, section))
                    section_start = i;
                else if (section_start != std::wstring::npos && section_end == std::wstring::npos)
                    section_end = i - 1; // 目标节到此结束
                continue;
            }
        }
        if (section_start != std::wstring::npos && section_end == std::wstring::npos) {
            const auto eq = t.find(L'=');
            if (eq != std::wstring::npos && iequals(trim_ws(t.substr(0, eq)), key)) {
                key_line = i;
                original_key = trim_ws(t.substr(0, eq));
            }
        }
    }
    if (section_start != std::wstring::npos && section_end == std::wstring::npos)
        section_end = lines.size() - 1;

    if (key_line != std::wstring::npos) {
        if (remove_only) {
            lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(key_line));
        } else {
            // 沿用盘上原有的键名大小写，只换值 —— 否则 `write("Window","WIDTH",v)`
            // 会把用户的 `Width=` 改写成 `WIDTH=`，git diff 里看着像新增了一条键。
            lines[key_line] = original_key + L"=" + value;
        }
    } else if (remove_only) {
        return false; // 删除不存在的键：无变更
    } else if (section_start != std::wstring::npos) {
        lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(section_end) + 1, key + L"=" + value);
    } else {
        // 节不存在：末尾追加空行 + 节头 + 键（已有内容时补一个空行分隔，可读性）
        if (!lines.empty())
            lines.push_back(L"");
        lines.push_back(L"[" + section + L"]");
        lines.push_back(key + L"=" + value);
    }

    std::wstring rebuilt;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i)
            rebuilt += L"\r\n";
        rebuilt += lines[i];
    }
    if (!rebuilt.empty())
        rebuilt += L"\r\n";
    text = rebuilt;
    return true;
}

// 读 INI（找不到文件/解析失败 → 空表，不报错：与 ReadFileString 的容错语义一致）。
bool load_ini(const wchar_t *file_name, std::wstring &path, std::vector<IniEntry> &entries) {
    if (!normalize_path(file_name, path))
        return false;
    std::wstring text;
    if (!read_utf8_file(path, text)) {
        entries.clear();
        return false;
    }
    parse_ini(text, entries);
    return true;
}

// 写 INI：整份重读 → 逐行改 → 原子落盘。不用"解析后整份重排"，就是为了保住注释。
bool save_ini_value(const wchar_t *file_name, const wchar_t *section, const wchar_t *key, const wchar_t *value,
                    bool remove_only) {
    std::wstring path;
    if (!normalize_path(file_name, path))
        return false;
    const std::wstring sec = section ? section : L"";
    if (sec.empty() || !key || !*key)
        return false;
    std::wstring text;
    read_utf8_file(path, text); // 文件不存在时 text 为空串 → 当作空文件新建
    if (!update_ini_text(text, sec, key, value ? value : L"", remove_only))
        return true; // 删除不存在的键：视作成功且不写盘
    return write_utf8_file(path, text);
}

} // namespace

void op::Op::FileExists(const wchar_t *file_name, long *ret) {
    internal::set_result(ret, 0L);
    std::wstring path;
    if (!normalize_path(file_name, path))
        return;
    const DWORD attr = ::GetFileAttributesW(path.c_str());
    internal::set_result(ret, attr != INVALID_FILE_ATTRIBUTES ? 1L : 0L);
}

void op::Op::CreateFolder(const wchar_t *folder_name, long *ret) {
    internal::set_result(ret, 0L);
    std::wstring path;
    if (!normalize_path(folder_name, path))
        return;
    internal::set_result(ret, create_folder_recursive(path) ? 1L : 0L);
}

void op::Op::DeleteFolder(const wchar_t *folder_name, long *ret) {
    internal::set_result(ret, 0L);
    std::wstring path;
    if (!normalize_path(folder_name, path))
        return;
    const DWORD attr = ::GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY))
        return;
    internal::set_result(ret, delete_folder_recursive(path) ? 1L : 0L);
}

void op::Op::GetFileList(const wchar_t *folder, const wchar_t *wildcard, std::wstring &retstr) {
    retstr.clear();
    std::wstring dir;
    if (!normalize_path(folder, dir))
        return;
    const std::wstring pattern = dir + L"\\" + (wildcard && wildcard[0] ? wildcard : L"*");
    WIN32_FIND_DATAW fd = {};
    HANDLE find = ::FindFirstFileW(pattern.c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE)
        return;
    std::wstring result;
    do {
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..")
            continue;
        if (!result.empty())
            result.push_back(L'|');
        result += dir + L"\\" + name;
    } while (::FindNextFileW(find, &fd));
    ::FindClose(find);
    retstr = result;
}

void op::Op::CopyFile(const wchar_t *src_file, const wchar_t *dst_file, long *ret) {
    internal::set_result(ret, 0L);
    std::wstring src, dst;
    if (!normalize_path(src_file, src) || !normalize_path(dst_file, dst))
        return;
    internal::set_result(ret, ::CopyFileW(src.c_str(), dst.c_str(), FALSE) != FALSE ? 1L : 0L);
}

void op::Op::MoveFile(const wchar_t *src_file, const wchar_t *dst_file, long *ret) {
    internal::set_result(ret, 0L);
    std::wstring src, dst;
    if (!normalize_path(src_file, src) || !normalize_path(dst_file, dst))
        return;
    internal::set_result(ret, ::MoveFileW(src.c_str(), dst.c_str()) != FALSE ? 1L : 0L);
}

void op::Op::DeleteFile(const wchar_t *file_name, long *ret) {
    internal::set_result(ret, 0L);
    std::wstring path;
    if (!normalize_path(file_name, path))
        return;
    internal::set_result(ret, ::DeleteFileW(path.c_str()) != FALSE ? 1L : 0L);
}

void op::Op::GetFileSize(const wchar_t *file_name, int64_t *size, long *ret) {
    internal::set_result(ret, 0L);
    if (size)
        *size = 0;
    std::wstring path;
    if (!normalize_path(file_name, path) || !size)
        return;
    const op::win32::unique_handle file(::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file)
        return;
    LARGE_INTEGER file_size = {};
    if (::GetFileSizeEx(file.get(), &file_size) == FALSE)
        return;
    *size = static_cast<int64_t>(file_size.QuadPart);
    internal::set_result(ret, 1L);
}

void op::Op::ReadFileString(const wchar_t *file_name, std::wstring &retstr) {
    retstr.clear();
    std::wstring path;
    if (!normalize_path(file_name, path))
        return;
    read_utf8_file(path, retstr);
}

void op::Op::WriteStringToFile(const wchar_t *file_name, const wchar_t *content, long *ret) {
    internal::set_result(ret, 0L);
    std::wstring path;
    if (!normalize_path(file_name, path))
        return;
    internal::set_result(ret, write_utf8_file(path, content ? content : L"") ? 1L : 0L);
}

// ---- INI（批 A 2026-12-10）----
//
// 语义对齐 dx 的 ReadIni/WriteIni 系，但键名/节名大小写不敏感（Windows 惯例，
// dx 是大写敏感）。读失败一律返回默认值，不抛错、不写日志噪音。

void op::Op::ReadIni(const wchar_t *file_name, const wchar_t *section, const wchar_t *key, const wchar_t *def_value,
                     std::wstring &retstr) {
    retstr = def_value ? def_value : L"";
    std::wstring path;
    std::vector<IniEntry> entries;
    if (!load_ini(file_name, path, entries))
        return;
    std::wstring value;
    if (find_ini_value(entries, section ? section : L"", key ? key : L"", value))
        retstr = value;
}

void op::Op::WriteIni(const wchar_t *file_name, const wchar_t *section, const wchar_t *key, const wchar_t *value,
                      long *ret) {
    internal::set_result(ret, save_ini_value(file_name, section, key, value, false) ? 1L : 0L);
}

void op::Op::DeleteIni(const wchar_t *file_name, const wchar_t *section, const wchar_t *key, long *ret) {
    internal::set_result(ret, save_ini_value(file_name, section, key, L"", true) ? 1L : 0L);
}

// 枚举节名，返回 "s1|s2|..."（与 GetFileList 同风格）。文件不存在返回空串。
void op::Op::EnumIniSection(const wchar_t *file_name, std::wstring &retstr) {
    retstr.clear();
    std::wstring path;
    std::vector<IniEntry> entries;
    if (!load_ini(file_name, path, entries))
        return;
    std::vector<std::wstring> seen;
    for (const auto &e : entries) {
        bool dup = false;
        for (const auto &s : seen) {
            if (iequals(s, e.section)) {
                dup = true;
                break;
            }
        }
        if (dup)
            continue;
        seen.push_back(e.section);
        if (!retstr.empty())
            retstr += L"|";
        retstr += e.section;
    }
}

// 枚举某节的键名，返回 "k1|k2|..."。section 为空时枚举所有节的全部键（去重保序）。
void op::Op::EnumIniKey(const wchar_t *file_name, const wchar_t *section, std::wstring &retstr) {
    retstr.clear();
    std::wstring path;
    std::vector<IniEntry> entries;
    if (!load_ini(file_name, path, entries))
        return;
    const std::wstring want = section ? section : L"";
    std::vector<std::wstring> seen;
    for (const auto &e : entries) {
        if (!want.empty() && !iequals(e.section, want))
            continue;
        bool dup = false;
        for (const auto &k : seen) {
            if (iequals(k, e.key)) {
                dup = true;
                break;
            }
        }
        if (dup)
            continue;
        seen.push_back(e.key);
        if (!retstr.empty())
            retstr += L"|";
        retstr += e.key;
    }
}

// 删除整节（连同节内全部键）。节不存在返回 1（幂等），文件不存在也返回 1。
void op::Op::DeleteIniSection(const wchar_t *file_name, const wchar_t *section, long *ret) {
    internal::set_result(ret, 0L);
    std::wstring path;
    if (!normalize_path(file_name, path))
        return;
    std::wstring text;
    if (!read_utf8_file(path, text)) {
        internal::set_result(ret, 1L); // 没有文件 = 没有这一节，视作已删除
        return;
    }
    const std::wstring want = section ? section : L"";
    if (want.empty()) {
        internal::set_result(ret, 0L);
        return;
    }
    std::vector<std::wstring> lines;
    size_t pos = 0;
    while (pos <= text.size()) {
        auto eol = text.find(L'\n', pos);
        if (eol == std::wstring::npos)
            eol = text.size();
        std::wstring line = text.substr(pos, eol - pos);
        pos = eol + 1;
        if (!line.empty() && line.back() == L'\r')
            line.pop_back();
        lines.push_back(line);
        if (eol == text.size())
            break;
    }
    while (!lines.empty() && lines.back().empty())
        lines.pop_back();

    // 定位目标节的 [start, end]（含节头行），删掉整段
    size_t start = std::wstring::npos;
    size_t end = std::wstring::npos;
    bool in_target = false;
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::wstring t = trim_ws(lines[i]);
        if (t.empty() || t[0] == L';' || t[0] == L'#')
            continue;
        if (t.front() == L'[') {
            const auto close = t.find(L']');
            if (close == std::wstring::npos)
                continue;
            const std::wstring name = trim_ws(t.substr(1, close - 1));
            if (in_target) {
                end = i - 1;
                break;
            }
            if (iequals(name, want)) {
                in_target = true;
                start = i;
            }
        }
    }
    if (!in_target) {
        internal::set_result(ret, 1L); // 没有这一节
        return;
    }
    if (end == std::wstring::npos)
        end = lines.size() - 1;
    lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(start),
                lines.begin() + static_cast<std::ptrdiff_t>(end) + 1);

    std::wstring rebuilt;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i)
            rebuilt += L"\r\n";
        rebuilt += lines[i];
    }
    if (!rebuilt.empty())
        rebuilt += L"\r\n";
    internal::set_result(ret, write_utf8_file(path, rebuilt) ? 1L : 0L);
}

void op::Op::GetFileName(const wchar_t *file_path, long flag, std::wstring &retstr) {
    retstr.clear();
    std::wstring path;
    if (!normalize_path(file_path, path))
        return;
    // 去掉结尾斜杠后再拆目录与文件名
    while (path.size() > 1 && path.back() == L'\\')
        path.pop_back();
    const auto slash = path.find_last_of(L'\\');
    const std::wstring dir = slash == std::wstring::npos ? L"" : path.substr(0, slash);
    const std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
    const auto dot = name.find_last_of(L'.');
    const bool has_ext = dot != std::wstring::npos && dot != 0; // ".gitignore" 视为无扩展名
    switch (flag) {
    case 0:
        retstr = name;
        break;
    case 1:
        retstr = has_ext ? name.substr(0, dot) : name;
        break;
    case 2:
        retstr = has_ext ? name.substr(dot) : L"";
        break;
    case 3:
        retstr = dir;
        break;
    default:
        break;
    }
}

void op::Op::ToAbsolutePath(const wchar_t *path, std::wstring &retstr) {
    retstr.clear();
    std::wstring input;
    if (!normalize_path(path, input))
        return;
    const DWORD needed = ::GetFullPathNameW(input.c_str(), 0, nullptr, nullptr);
    if (needed == 0)
        return;
    std::wstring buffer(needed - 1, L'\0');
    if (::GetFullPathNameW(input.c_str(), needed, buffer.data(), nullptr) == 0)
        return;
    retstr = buffer;
}
