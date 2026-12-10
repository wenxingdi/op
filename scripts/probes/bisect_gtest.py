"""bisect_gtest.py —— 用二分法定位「跨套件累积导致的堆损坏」崩溃源。

思路：全量跑会 0xC0000374 崩，单套件跑全绿 → 崩溃是前面某套件写坏堆、后面才炸。
按 `--gtest_list_tests` 的套件顺序取前后半段分别跑，崩的那半段继续二分。

用法：
    python workbench/opt2/bisect_gtest.py list          # 打印套件顺序
    python workbench/opt2/bisect_gtest.py run 0 54       # 跑 [0,54) 区间的套件
"""
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
EXE = os.path.join(ROOT, "build", "nmake-x64-Release", "tests", "op_test.exe")
LIBDIR = os.path.join(ROOT, "build", "nmake-x64-Release", "libop")
TMPDIR = os.path.join(ROOT, "workbench", "tmp")


def suites():
    out = subprocess.run(
        [EXE, "--gtest_list_tests"],
        cwd=ROOT,
        capture_output=True,
        text=True,
        errors="ignore",
        env=_env(),
    ).stdout
    names = []
    for line in out.splitlines():
        if line and not line.startswith(" ") and line.rstrip().endswith("."):
            names.append(line.strip()[:-1])
    return names


def _env():
    env = dict(os.environ)
    env["PATH"] = LIBDIR + ";" + env.get("PATH", "")
    env["TEMP"] = TMPDIR
    env["TMP"] = TMPDIR
    return env


def run(lo, hi):
    names = suites()[lo:hi]
    filt = ":".join(n + ".*" for n in names)
    p = subprocess.run(
        [EXE, "--gtest_filter=" + filt], cwd=ROOT, capture_output=True, text=True, errors="ignore", env=_env()
    )
    tail = [ln for ln in p.stdout.splitlines() if ln.startswith(("[  PASSED", "[  FAILED"))]
    print("range [%d,%d) suites=%d rc=%s" % (lo, hi, len(names), p.returncode))
    print("  " + " | ".join(tail[-2:]) if tail else "  (no summary line)")
    return p.returncode


if __name__ == "__main__":
    if sys.argv[1] == "list":
        for i, n in enumerate(suites()):
            print(i, n)
    else:
        run(int(sys.argv[2]), int(sys.argv[3]))
