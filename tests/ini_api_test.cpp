// INI 读写测试（批 A 新增 2026-12-10）。
//
// 覆盖点：
//   ① 写→读回环（含中文、空格、空值、等号在值里）
//   ② 键名/节名大小写不敏感（Windows 惯例）
//   ③ 覆盖写不会重复追加；未涉及内容（注释、其它节、节顺序）原样保留
//   ④ 删除键 / 删除节；不存在的键/节视为成功（幂等）
//   ⑤ 枚举节/键，顺序稳定
//   ⑥ 读不存在的文件返回 def_value（不崩、不报错）
//   ⑦ 反向断言：故意写错的文件内容必须让"期望值"判定失败，证明用例真在读文件
//
// 注意：所有落盘都走 GetTempPathW（跑测试前必须把 TEMP 指到工作区，否则伪失败）。

#include "op_c_api.h"

#include <gtest/gtest.h>

#include <Windows.h>

#include <string>

namespace {

std::wstring make_temp_root() {
    wchar_t temp[MAX_PATH] = {};
    ::GetTempPathW(MAX_PATH, temp);
    wchar_t unique[MAX_PATH] = {};
    ::GetTempFileNameW(temp, L"opin", 0, unique);
    ::DeleteFileW(unique); // 只借它拿唯一名，改作目录
    return unique;
}

class IniApiTest : public ::testing::Test {
  protected:
    void SetUp() override {
        handle = OpCreate();
        ASSERT_NE(handle, nullptr);
        root = make_temp_root();
        ASSERT_EQ(OpCreateFolder(handle, root.c_str()), 1);
        ini = root + L"\\conf.ini";
    }
    void TearDown() override {
        if (handle) {
            OpDeleteFolder(handle, root.c_str());
            OpDestroy(handle);
        }
    }
    std::wstring read(const wchar_t *section, const wchar_t *key, const wchar_t *def = L"__MISSING__") const {
        const wchar_t *v = OpReadIni(handle, ini.c_str(), section, key, def);
        return v ? v : L"";
    }
    bool write(const wchar_t *section, const wchar_t *key, const wchar_t *value) const {
        return OpWriteIni(handle, ini.c_str(), section, key, value) == 1;
    }
    // 直接读原始文件（用于验证注释保留等底层行为）
    std::wstring raw() const {
        const wchar_t *text = OpReadFileString(handle, ini.c_str());
        return text ? text : L"";
    }
    bool raw_contains(const wchar_t *needle) const { return raw().find(needle) != std::wstring::npos; }

    op_handle handle = nullptr;
    std::wstring root;
    std::wstring ini;
};

// ① 写→读回环
TEST_F(IniApiTest, WriteThenReadRoundTrip) {
    ASSERT_TRUE(write(L"Game", L"Title", L"坦克大战"));
    EXPECT_EQ(read(L"Game", L"Title"), L"坦克大战");

    // 空值也能存/取（不能与"键不存在"混淆）
    ASSERT_TRUE(write(L"Game", L"Empty", L""));
    EXPECT_EQ(read(L"Game", L"Empty", L"FALLBACK"), L"");

    // 值里含等号：只按第一个 = 切分，后面的原样保留
    ASSERT_TRUE(write(L"Game", L"Expr", L"a=b=c"));
    EXPECT_EQ(read(L"Game", L"Expr"), L"a=b=c");

    // 值两侧空白被剔除
    ASSERT_TRUE(write(L"Game", L"Pad", L"   spaced   "));
    EXPECT_EQ(read(L"Game", L"Pad"), L"spaced");
}

// ② 大小写不敏感
TEST_F(IniApiTest, SectionAndKeyAreCaseInsensitive) {
    ASSERT_TRUE(write(L"Window", L"Width", L"1024"));
    EXPECT_EQ(read(L"window", L"width"), L"1024");
    EXPECT_EQ(read(L"WINDOW", L"WIDTH"), L"1024");
    // 用不同大小写再写一次必须是**覆盖**，不能新增一条
    ASSERT_TRUE(write(L"wInDoW", L"wIdTh", L"800"));
    EXPECT_EQ(read(L"Window", L"Width"), L"800");
    const std::wstring keys = [&] {
        const wchar_t *k = OpEnumIniKey(handle, ini.c_str(), L"Window");
        return std::wstring(k ? k : L"");
    }();
    EXPECT_EQ(keys, L"Width") << L"大小写不同的键名被当成了两个键：" << keys;
    EXPECT_TRUE(raw_contains(L"Width=")) << L"覆盖时没有沿用盘上原有的键名写法";
    // 首次写入的节头是 [Window]；用 wInDoW 再写不应改写节头、也不应多出一个节
    EXPECT_EQ(raw().find(L"[Window]"), 0u) << L"原有节头被改写了";
    EXPECT_EQ(raw().find(L"[wInDoW]"), std::wstring::npos) << L"多出了一个大小写不同的节";
}

// ③ 覆盖写不重复追加；注释与其它节原样保留
TEST_F(IniApiTest, OverwriteKeepsCommentsAndOtherSections) {
    ASSERT_TRUE(write(L"A", L"k1", L"v1"));
    ASSERT_TRUE(write(L"B", L"k2", L"v2"));
    // 手工塞一条注释与一个孤立键（模拟人手编辑过的 INI）
    {
        std::wstring text = raw();
        text = L"; 这是注释\r\n" + text;
        ASSERT_EQ(OpWriteStringToFile(handle, ini.c_str(), text.c_str()), 1);
    }
    ASSERT_TRUE(write(L"A", L"k1", L"v1-new"));
    ASSERT_TRUE(write(L"A", L"k1", L"v1-new2"));

    EXPECT_EQ(read(L"A", L"k1"), L"v1-new2");
    EXPECT_EQ(read(L"B", L"k2"), L"v2") << L"改 A 节把 B 节弄丢了";
    EXPECT_TRUE(raw_contains(L"; 这是注释")) << L"注释被写没了";

    // 节内只应出现一次 k1
    const std::wstring text = raw();
    size_t first = text.find(L"k1=");
    ASSERT_NE(first, std::wstring::npos);
    EXPECT_EQ(text.find(L"k1=", first + 3), std::wstring::npos) << L"覆盖写产生了重复键";
}

// ④ 删除键 / 删除节 / 幂等
TEST_F(IniApiTest, DeleteKeyAndSectionAreIdempotent) {
    ASSERT_TRUE(write(L"S", L"a", L"1"));
    ASSERT_TRUE(write(L"S", L"b", L"2"));
    ASSERT_TRUE(write(L"T", L"c", L"3"));

    EXPECT_EQ(OpDeleteIni(handle, ini.c_str(), L"S", L"a"), 1);
    EXPECT_EQ(read(L"S", L"a"), L"__MISSING__");
    EXPECT_EQ(read(L"S", L"b"), L"2") << L"删键把同节其它键删了";

    // 再删一次（已不存在）仍应成功
    EXPECT_EQ(OpDeleteIni(handle, ini.c_str(), L"S", L"a"), 1) << L"删除不存在的键未按幂等处理";

    EXPECT_EQ(OpDeleteIniSection(handle, ini.c_str(), L"S"), 1);
    EXPECT_EQ(read(L"S", L"b"), L"__MISSING__");
    EXPECT_EQ(read(L"T", L"c"), L"3") << L"删节把别的节删了";

    // 删不存在的节也成功
    EXPECT_EQ(OpDeleteIniSection(handle, ini.c_str(), L"NoSuchSection"), 1);
}

// ⑤ 枚举
TEST_F(IniApiTest, EnumSectionAndKeyStableOrder) {
    ASSERT_TRUE(write(L"Alpha", L"p", L"1"));
    ASSERT_TRUE(write(L"Alpha", L"q", L"2"));
    ASSERT_TRUE(write(L"Beta", L"r", L"3"));

    const auto section = [&] {
        const wchar_t *s = OpEnumIniSection(handle, ini.c_str());
        return std::wstring(s ? s : L"");
    }();
    EXPECT_EQ(section, L"Alpha|Beta");

    const auto keys_alpha = [&] {
        const wchar_t *k = OpEnumIniKey(handle, ini.c_str(), L"Alpha");
        return std::wstring(k ? k : L"");
    }();
    EXPECT_EQ(keys_alpha, L"p|q");

    const auto keys_all = [&] {
        const wchar_t *k = OpEnumIniKey(handle, ini.c_str(), L"");
        return std::wstring(k ? k : L"");
    }();
    EXPECT_EQ(keys_all, L"p|q|r") << L"空 section 应枚举全文所有键";
}

// ⑥ 不存在的文件
TEST_F(IniApiTest, MissingFileReturnsDefault) {
    const std::wstring missing = root + L"\\nope.ini";
    const wchar_t *v = OpReadIni(handle, missing.c_str(), L"S", L"k", L"DEF");
    ASSERT_NE(v, nullptr);
    EXPECT_EQ(std::wstring(v), L"DEF");

    const wchar_t *s = OpEnumIniSection(handle, missing.c_str());
    ASSERT_NE(s, nullptr);
    EXPECT_EQ(std::wstring(s), L"");
}

// ⑦ 反向断言：证明用例确实在读文件（把期望值故意写错必须失败）
TEST_F(IniApiTest, ReverseCheckWrongExpectationFails) {
    ASSERT_TRUE(write(L"R", L"k", L"on-disk"));
    // 真值在盘上
    EXPECT_EQ(read(L"R", L"k"), L"on-disk");
    // 故意用一个错的值去比，必须不相等 —— 若相等说明读函数恒返回常量
    EXPECT_NE(read(L"R", L"k"), L"not-on-disk");
    // 反向再验一次：直接改盘上内容，读函数必须跟着变（真读文件，不是内存缓存）
    ASSERT_EQ(OpWriteStringToFile(handle, ini.c_str(), L"[R]\r\nk=changed-on-disk\r\n"), 1);
    EXPECT_EQ(read(L"R", L"k"), L"changed-on-disk") << L"读函数没有真的重新读文件";
}

// 多实例并发读写同一文件不应破坏文件（写入是原子替换）
TEST_F(IniApiTest, ConcurrentInstancesKeepFileReadable) {
    ASSERT_TRUE(write(L"C", L"seed", L"1"));
    op_handle other = OpCreate();
    ASSERT_NE(other, nullptr);
    for (int i = 0; i < 20; ++i) {
        const std::wstring v = std::to_wstring(i);
        OpWriteIni(handle, ini.c_str(), L"C", L"a", v.c_str());
        OpWriteIni(other, ini.c_str(), L"C", L"b", v.c_str());
    }
    OpDestroy(other);
    // 文件仍是合法 INI：两个键都能读出来
    EXPECT_EQ(read(L"C", L"seed"), L"1");
    EXPECT_NE(read(L"C", L"a"), L"__MISSING__");
    EXPECT_NE(read(L"C", L"b"), L"__MISSING__");
}

} // namespace
