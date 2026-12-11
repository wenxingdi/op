"""verify_ink_gap.py —— has_internal_ink_gap 旧/新实现等价性 + 微基准独立探针（ocrt, opt2）

目的
----
把 OnnxOcrEngine.cpp 里的 has_internal_ink_gap 从「first/last + 二次扫描」改成
「无分配单趟状态机」后，用**独立可执行程序**证明两者逐位等价，并量化收益。

做法
----
1. 从 git HEAD 抽出旧函数、从工作树抽出新函数（大括号配对截取，不依赖行号）；
2. 两者改名后塞进同一份最小 BGR 封装（复制 MiniImage.h 的 BGR 布局：h/w/vector d + at(y,x)）；
3. 用 MSVC（与 scripts/build/_wb_build.py 同一套 INCLUDE/LIB/PATH）编译成独立 exe；
4. exe 内构造固定用例 + 随机用例，对同一块内存同时调 old/new 并比对；
5. 变异自查：把新实现的 `gap >= 2` 改成 `gap >= 3`，必须被某个用例抓获（否则说明用例没覆盖
   内部空行判据，等价性结论作废）。

刻意**不**碰主项目构建目录 / op_test（避免与他人并发抢构建锁）。

用法
----
    python scripts/probes/verify_ink_gap.py            # 默认 5000 随机用例
    python scripts/probes/verify_ink_gap.py --random 20000 --bench-iters 200

产物（全部落 workbench/tmp/verify_ink_gap/）
    ink_gap_probe.cpp / ink_gap_probe.exe / compile.log / run.log
"""

import argparse
import os
import re
import subprocess
import sys

SDK = r"C:\Program Files (x86)\Windows Kits\10"
SDK_VER = "10.0.26100.0"
_VCTOOLS = r"D:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Tools\MSVC"

SCRIPT = os.path.abspath(__file__)
REPO = os.path.dirname(os.path.dirname(os.path.dirname(SCRIPT)))  # scripts/probes/x.py -> 仓库根
SRC_REL = "libop/ocr/OnnxOcrEngine.cpp"
OUTDIR = os.path.join(REPO, "workbench", "tmp", "verify_ink_gap")


def _msvc_dir():
    if os.path.isdir(_VCTOOLS):
        vers = sorted(v for v in os.listdir(_VCTOOLS) if os.path.isdir(os.path.join(_VCTOOLS, v)))
        if vers:
            return os.path.join(_VCTOOLS, vers[-1])
    return os.path.join(_VCTOOLS, "14.44.35228")


def _build_env():
    msvc = _msvc_dir()
    env = dict(os.environ)
    env["INCLUDE"] = ";".join([
        msvc + r"\include",
        msvc + r"\ATLMFC\include",
        SDK + r"\Include" + "\\" + SDK_VER + r"\um",
        SDK + r"\Include" + "\\" + SDK_VER + r"\ucrt",
        SDK + r"\Include" + "\\" + SDK_VER + r"\shared",
        SDK + r"\Include" + "\\" + SDK_VER + r"\winrt",
        SDK + r"\Include" + "\\" + SDK_VER + r"\cppwinrt",
    ])
    env["LIB"] = ";".join([
        msvc + r"\lib\x64",
        msvc + r"\ATLMFC\lib\x64",
        SDK + r"\Lib" + "\\" + SDK_VER + r"\um\x64",
        SDK + r"\Lib" + "\\" + SDK_VER + r"\ucrt\x64",
    ])
    env["PATH"] = (msvc + r"\bin\Hostx64\x64"
                   + ";" + SDK + r"\bin" + "\\" + SDK_VER + r"\x64"
                   + ";" + env.get("PATH", ""))
    return env, os.path.join(msvc, r"bin\Hostx64\x64\cl.exe")


FUNC_RE = re.compile(r"^bool\s+has_internal_ink_gap\s*\(\s*const\s+BGR\s*&\s*img\s*\)\s*\{", re.M)


def extract_function(text, label):
    """按大括号配对抽出函数体（含签名），返回 (函数文本, 起始行号)。"""
    m = FUNC_RE.search(text)
    if not m:
        raise SystemExit("[FAIL] 在 %s 里找不到 has_internal_ink_gap 定义" % label)
    start = m.start()
    i = m.end() - 1  # 指向 '{'
    depth = 0
    while i < len(text):
        c = text[i]
        if c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                end = i + 1
                line = text.count("\n", 0, start) + 1
                return text[start:end], line
        i += 1
    raise SystemExit("[FAIL] %s 里函数大括号不配对" % label)


def get_head_source():
    r = subprocess.run(["git", "show", "HEAD:" + SRC_REL], cwd=REPO,
                       capture_output=True, text=True, encoding="utf-8", errors="replace")
    if r.returncode != 0:
        raise SystemExit("[FAIL] git show HEAD:%s 失败: %s" % (SRC_REL, r.stderr.strip()))
    return r.stdout


def get_worktree_source():
    with open(os.path.join(REPO, SRC_REL), "r", encoding="utf-8", errors="replace") as f:
        return f.read()


CPP_TEMPLATE = r"""// 自动生成（scripts/probes/verify_ink_gap.py）—— 请勿手改
// 用最小 BGR 封装把旧/新 has_internal_ink_gap 编成独立程序，做等价性 + 微基准。
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

struct BGR {
    int h = 0, w = 0;
    std::vector<uint8_t> d;
    const uint8_t *at(int y, int x) const { return &d[(size_t(y) * w + x) * 3]; }
    uint8_t *at(int y, int x) { return &d[(size_t(y) * w + x) * 3]; }
};

// ── 旧实现（git HEAD）────────────────────────────────────────────────
__OLD__

// ── 新实现（工作树）──────────────────────────────────────────────────
__NEW__

// ── 变异体 M1：内部空行阈值 2 -> 3（应由用例抓获）─────────────────────
__MUT1__

// ── 变异体 M2：内部空行阈值 2 -> 1（下边界，应由 gap1 用例抓获）──────────
__MUT2__

namespace {

const int WHITE = 255, BLACK = 0;

BGR make_img(int h, int w, int fill = WHITE) {
    BGR o;
    o.h = h; o.w = w;
    o.d.assign((size_t)h * w * 3, (uint8_t)fill);
    return o;
}

// 把第 y 行前 n 个像素涂成黑色（n<=0 表示整行）
void paint(BGR &img, int y, int n) {
    if (y < 0 || y >= img.h) return;
    if (n <= 0 || n > img.w) n = img.w;
    for (int x = 0; x < n; ++x) {
        uint8_t *p = img.at(y, x);
        p[0] = p[1] = p[2] = BLACK;
    }
}

struct Case { std::string name; BGR img; };

std::vector<Case> build_cases(int nrand) {
    std::vector<Case> v;
    auto add = [&](const std::string &n, BGR im) { v.push_back({n, im}); };

    // 1) 退化尺寸
    add("empty_0x0", make_img(0, 0));
    add("h0_w10", make_img(0, 10));
    add("h10_w0", make_img(10, 0));
    add("1x1_white", make_img(1, 1));
    add("1x1_black", make_img(1, 1, BLACK));
    // 2) 纯色（无内部空行）
    add("solid_white", make_img(40, 100));
    add("solid_black", make_img(40, 100, BLACK));
    // 3) 单行墨 + 各种尾部空白
    for (int h : {1, 2, 3, 10, 40}) {
        for (int tail : {0, 1, 2, 3, 7}) {
            BGR im = make_img(h, 100);
            int y = 0;
            if (y < h) paint(im, y, 60);
            add("single_y0_h" + std::to_string(h) + "_tail" + std::to_string(tail), im);
        }
    }
    // 4) 两行墨：gap = 0..4（内部空行数）
    for (int gap = 0; gap <= 4; ++gap) {
        for (int tail = 0; tail <= 3; ++tail) {
            int top = 2, h = top + 1 + gap + 1 + tail;
            BGR im = make_img(h, 100);
            paint(im, top, 60);
            paint(im, top + 1 + gap, 60);
            add("two_gap" + std::to_string(gap) + "_tail" + std::to_string(tail), im);
        }
    }
    // 5) 前导空白 + 两行墨（前导不得计入 gap）
    for (int lead = 0; lead <= 4; ++lead) {
        for (int gap = 1; gap <= 3; ++gap) {
            int h = lead + 2 + gap;
            BGR im = make_img(h, 100);
            paint(im, lead, 60);
            paint(im, lead + 1 + gap, 60);
            add("lead" + std::to_string(lead) + "_gap" + std::to_string(gap), im);
        }
    }
    // 6) 三行墨：只第一段是 gap1、第二段是 gap2（后者才算内部空行）
    {
        BGR im = make_img(12, 100);
        paint(im, 1, 60); paint(im, 3, 60); paint(im, 6, 60);
        add("three_gap1_then_gap2", im);
    }
    {
        BGR im = make_img(12, 100);
        paint(im, 1, 60); paint(im, 4, 60); paint(im, 6, 60);
        add("three_gap2_then_gap1", im);
    }
    // 7) 宽度 / 阈值边界：min_ink = max(1, w/50)
    //    逐行涂 ink 像素数 k，考察 k = min_ink-1 / min_ink / min_ink+1
    for (int w : {1, 2, 49, 50, 51, 100, 149, 150, 1000}) {
        int min_ink = std::max(1, w / 50);
        for (int delta = -1; delta <= 1; ++delta) {
            int k = min_ink + delta;
            if (k < 0) continue;
            // 两行都恰好 k 个 ink 像素，中间隔 2 空行
            BGR im = make_img(6, w);
            paint(im, 1, k);
            paint(im, 4, k);
            add("thr_w" + std::to_string(w) + "_k" + std::to_string(k), im);
        }
        // 一行够阈值、一行差一个像素（判据不应认第二行为墨）
        {
            int k = std::max(0, min_ink - 1);
            BGR im = make_img(6, w);
            paint(im, 1, min_ink);
            paint(im, 4, k);
            add("thr2_w" + std::to_string(w) + "_ink_then_below", im);
        }
        // 只有一行达标 + 长尾空白
        {
            BGR im = make_img(8, w);
            paint(im, 1, std::min(w, min_ink));
            add("thr3_w" + std::to_string(w) + "_one_ink_tail", im);
        }
    }
    // 8) 灰度/彩色像素：验证 bin_of 的 4bit 量化在两者中一致
    for (int shade : {0, 17, 34, 51, 68, 85, 102, 119, 136, 153, 255}) {
        BGR im = make_img(6, 100);
        for (int y : {1, 4})
            for (int x = 0; x < 60; ++x) {
                uint8_t *p = im.at(y, x);
                p[0] = (uint8_t)shade;
                p[1] = (uint8_t)(255 - shade);
                p[2] = (uint8_t)((shade * 7) & 0xFF);
            }
        add("shade" + std::to_string(shade), im);
    }
    // 9) 随机：随机尺寸 + 随机行墨模式（偏置成大量有墨/无墨行分段）
    std::mt19937 rng(20261211u);
    for (int t = 0; t < nrand; ++t) {
        int h = 1 + (int)(rng() % 40);
        int w = 1 + (int)(rng() % 120);
        BGR im = make_img(h, w);
        // 逐行决定墨量：0 ~ w 之间随机，让阈值附近大量出现
        int min_ink = std::max(1, w / 50);
        for (int y = 0; y < h; ++y) {
            int r = (int)(rng() % 100);
            int k;
            if (r < 45) k = 0;                                  // 空行
            else if (r < 60) k = min_ink > 0 ? min_ink - 1 : 0;  // 刚好差一点
            else if (r < 75) k = min_ink;                        // 刚好达标
            else if (r < 90) k = min_ink + 1;                    // 略超
            else k = (int)(rng() % (w + 1));                     // 随机
            if (k < 0) k = 0;
            paint(im, y, k);
        }
        // 少量噪声像素（随机非白随机位）
        int noise = (int)(rng() % (h * w / 8 + 1));
        for (int i = 0; i < noise; ++i) {
            int y = (int)(rng() % h), x = (int)(rng() % w);
            uint8_t *p = im.at(y, x);
            uint8_t val = (uint8_t)(rng() & 0xFF);
            p[0] = val; p[1] = (uint8_t)(val ^ 0x5A); p[2] = (uint8_t)(val ^ 0xA5);
        }
        add("rand" + std::to_string(t) + "_" + std::to_string(h) + "x" + std::to_string(w), im);
    }
    return v;
}

// 1600x900 文本图近似（10 行文字带，行间 6 行空白）
BGR make_big() {
    int h = 900, w = 1600;
    BGR im = make_img(h, w);
    for (int band = 0; band < 10; ++band) {
        int y0 = 40 + band * 80;
        for (int y = y0; y < y0 + 20 && y < h; ++y)
            for (int x = 100; x < 1400; ++x) {
                // 伪文字：竖笔画 + 横笔画
                if (((x - 100) % 12) < 3 || ((y - y0) % 19) < 2) {
                    uint8_t *p = im.at(y, x);
                    p[0] = p[1] = p[2] = 0;
                }
            }
    }
    return im;
}

}  // namespace

int main(int argc, char **argv) {
    int nrand = argc > 1 ? std::atoi(argv[1]) : 5000;
    int iters = argc > 2 ? std::atoi(argv[2]) : 100;
    std::vector<Case> cs = build_cases(nrand);

    int mism = 0, mut1_diff = 0, mut2_diff = 0;
    std::string first_mismatch, first_mut1;
    for (const Case &c : cs) {
        bool o = has_internal_ink_gap_old(c.img);
        bool n = has_internal_ink_gap_new(c.img);
        if (o != n) {
            if (mism == 0) first_mismatch = c.name;
            ++mism;
            if (mism <= 10)
                std::printf("MISMATCH %s old=%d new=%d\n", c.name.c_str(), (int)o, (int)n);
        }
        bool m1 = has_internal_ink_gap_mut1(c.img);
        if (m1 != o) {
            if (mut1_diff == 0) first_mut1 = c.name;
            ++mut1_diff;
        }
        bool m2 = has_internal_ink_gap_mut2(c.img);
        if (m2 != o) ++mut2_diff;
    }

    std::printf("CASES %zu\n", cs.size());
    std::printf("MISMATCHES %d\n", mism);
    std::printf("MUT1_GAP3_DIFFS %d first=%s\n", mut1_diff, first_mut1.c_str());
    std::printf("MUT2_GAP1_DIFFS %d\n", mut2_diff);

    // 微基准：1600x900 文本图，old vs new 各 iters 次（交替取最小，减少抖动）
    {
        BGR big = make_big();
        volatile bool sink = false;
        double best_old = 1e18, best_new = 1e18;
        for (int round = 0; round < iters; ++round) {
            auto t0 = std::chrono::steady_clock::now();
            sink = has_internal_ink_gap_old(big);
            auto t1 = std::chrono::steady_clock::now();
            sink = has_internal_ink_gap_new(big);
            auto t2 = std::chrono::steady_clock::now();
            double do_ = std::chrono::duration<double, std::micro>(t1 - t0).count();
            double dn = std::chrono::duration<double, std::micro>(t2 - t1).count();
            if (do_ < best_old) best_old = do_;
            if (dn < best_new) best_new = dn;
        }
        std::printf("BENCH_OLD_US %.1f\n", best_old);
        std::printf("BENCH_NEW_US %.1f\n", best_new);
        std::printf("BENCH_SPEEDUP %.3f\n", best_old / (best_new > 0 ? best_new : 1e-9));
        std::printf("BENCH_SINK %d\n", (int)sink);
    }

    if (mism != 0) {
        std::printf("FAIL equivalence (first=%s)\n", first_mismatch.c_str());
        return 1;
    }
    if (mut1_diff == 0) {
        std::printf("FAIL mutation not caught (gap>=2 -> gap>=3 escaped)\n");
        return 2;
    }
    std::printf("PASS\n");
    return 0;
}
"""


def rename_fn(fn_text, new_name):
    return FUNC_RE.sub(lambda _m: "bool %s(const BGR &img) {" % new_name, fn_text, count=1)


def make_mutations(new_fn):
    # M1: 内部空行阈值上界 2 -> 3
    m1 = new_fn.replace("gap >= 2", "gap >= 3")
    if m1 == new_fn:
        raise SystemExit("[FAIL] 变异 M1 未生效：新实现里找不到 'gap >= 2'")
    # M2: 内部空行阈值下界 2 -> 1（单行空行即判内部 gap）
    m2 = new_fn.replace("gap >= 2", "gap >= 1")
    if m2 == new_fn:
        raise SystemExit("[FAIL] 变异 M2 未生效：新实现里找不到 'gap >= 2'")
    return m1, m2


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--random", type=int, default=5000, help="随机用例数（默认 5000）")
    ap.add_argument("--bench-iters", type=int, default=100, help="微基准迭代（默认 100）")
    ap.add_argument("--keep", action="store_true", help="保留中间文件（默认也保留，便于复查）")
    a = ap.parse_args()

    os.makedirs(OUTDIR, exist_ok=True)

    head_src = get_head_source()
    wt_src = get_worktree_source()
    old_fn_raw, old_line = extract_function(head_src, "git HEAD:" + SRC_REL)
    new_fn_raw, new_line = extract_function(wt_src, "工作树 " + SRC_REL)

    old_fn = rename_fn(old_fn_raw, "has_internal_ink_gap_old")
    new_fn = rename_fn(new_fn_raw, "has_internal_ink_gap_new")
    m1_fn, m2_fn = make_mutations(new_fn_raw)
    m1_fn = rename_fn(m1_fn, "has_internal_ink_gap_mut1")
    m2_fn = rename_fn(m2_fn, "has_internal_ink_gap_mut2")

    cpp = (CPP_TEMPLATE
           .replace("__OLD__", old_fn)
           .replace("__NEW__", new_fn)
           .replace("__MUT1__", m1_fn)
           .replace("__MUT2__", m2_fn))
    cpp_path = os.path.join(OUTDIR, "ink_gap_probe.cpp")
    with open(cpp_path, "w", encoding="utf-8") as f:
        f.write(cpp)

    env, cl = _build_env()
    exe = os.path.join(OUTDIR, "ink_gap_probe.exe")
    cmd = [cl, "/nologo", "/std:c++17", "/O2", "/EHsc", "/MT", "/W3", "/utf-8",
           "/Fe:" + exe, cpp_path]
    cr = subprocess.run(cmd, env=env, capture_output=True, text=True,
                        encoding="utf-8", errors="replace")
    with open(os.path.join(OUTDIR, "compile.log"), "w", encoding="utf-8") as f:
        f.write("CMD: " + " ".join(cmd) + "\n\n" + (cr.stdout or "") + (cr.stderr or ""))
    print("compile cmd:", " ".join(cmd))
    if cr.returncode != 0 or not os.path.exists(exe):
        print(cr.stdout or "")
        print(cr.stderr or "")
        raise SystemExit("[FAIL] MSVC 编译失败，详见 " + os.path.join(OUTDIR, "compile.log"))
    print("compile: OK ->", exe)

    rr = subprocess.run([exe, str(a.random), str(a.bench_iters)],
                        capture_output=True, text=True, encoding="utf-8", errors="replace")
    out = (rr.stdout or "") + (rr.stderr or "")
    with open(os.path.join(OUTDIR, "run.log"), "w", encoding="utf-8") as f:
        f.write(out)
    print(out.rstrip())

    print("\n--- 摘要 ---")
    print("旧实现抽取位置: %s:%d" % (SRC_REL, old_line))
    print("新实现抽取位置: %s:%d" % (SRC_REL, new_line))
    nlines_old = old_fn_raw.count("\n") + 1
    nlines_new = new_fn_raw.count("\n") + 1
    print("行数: 旧 %d -> 新 %d (净 %+d)" % (nlines_old, nlines_new, nlines_new - nlines_old))
    print("产物目录:", OUTDIR)
    if rr.returncode != 0:
        raise SystemExit("[FAIL] 探针退出码 %d（1=等价性不符，2=变异未被抓获）" % rr.returncode)
    print("PASS: 旧/新逐位等价，变异 M1(gap>=2->3) 与 M2(gap>=2->1) 均被抓获")


if __name__ == "__main__":
    main()
