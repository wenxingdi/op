"""把 OP 构建产物同步到 GMAJ 与 OPTool，带"禁止回退"保护。

背景（2026-12-12 事故）：原脚本 `onedll/workbench/sync_to_projects.py` 把源路径写死成
`onedll/build/...`，而 `onedll` 的产物停在 10:01（不含 XPRESS-HUFF 模型压缩，61.8MB），
`op` 的产物是 17:59（49.1MB，含压缩）。照着旧脚本跑会把没有压缩优化的旧 DLL 推出去，
等于静默撤销 −8.19% 的体积成果，且 sha1 校验只会证明"推的是旧文件"。

本脚本的三条防线：
1. 源默认取 `op` 仓库（可用 --src 覆盖），不再指向 onedll。
2. 每个目标复制前比较**产物时间戳**：源比目标旧就拒写并报错，而不是盲目覆盖。
3. 复制后逐文件 sha1 复核，不一致立即非零退出。

用法：
  python scripts/build/sync_release.py                 # 同步
  python scripts/build/sync_release.py --dry-run       # 只看会改什么
  python scripts/build/sync_release.py --src <libop目录>
"""
import hashlib
import io
import os
import shutil
import sys
import time

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8", errors="replace")

DRY = "--dry-run" in sys.argv
SRC = r"D:\AutoPro\op-master\op\build\nmake-x64-Release\libop"
if "--src" in sys.argv:
    SRC = sys.argv[sys.argv.index("--src") + 1]
PY_SRC = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))),
                      "bindings", "python", "op")
GMAJ = r"D:\GMPLUG\GMAJ"
OPT = r"D:\AutoPro\OPTool"
TS = time.strftime("%Y%m%d_%H%M")
BK = os.path.join(r"D:\AutoPro\op-master\workbench", "sync_backup_" + TS)

PY_FILES = ["__init__.py", "types.py", "errors.py", "constants.py", "_ffi.py", "api.py"]

_fail = []


def sha1(path):
    h = hashlib.sha1()
    with open(path, "rb") as f:
        for c in iter(lambda: f.read(1 << 20), b""):
            h.update(c)
    return h.hexdigest()


def copy(src, dst, tag, guard_mtime=False):
    """复制并校验。

    guard_mtime=True（用于 DLL）：源 mtime 明显早于目标时拒绝覆盖并记失败——
    这正是 2026-12-12 事故的形态（onedll 的 10:01 旧 DLL 覆盖了 op 的 17:59 新 DLL）。
    guard_mtime=False（用于 Python 源文件）：时间戳不反映"新旧"，只提示不回退。
    """
    if not os.path.isfile(src):
        print("  [跳过] 源不存在: %s" % src)
        return
    new = sha1(src)
    if not os.path.isfile(dst):
        old, old_t = "(无)", 0
    else:
        old, old_t = sha1(dst), os.path.getmtime(dst)
    if old == new:
        print("  [已一致] %-58s %s" % (tag, new[:12]))
        return
    src_t = os.path.getmtime(src)
    older = old_t and src_t < old_t - 1  # 容 1s 文件系统粒度
    if guard_mtime and older:
        print("  [拒绝] %-50s 源(%s) 早于目标(%s)，疑似回退；用 --src 指定正确产物目录"
              % (tag, time.strftime("%m-%d %H:%M", time.localtime(src_t)),
                 time.strftime("%m-%d %H:%M", time.localtime(old_t))))
        _fail.append(tag)
        return
    if older:
        print("  [注意] %-50s 源时间戳早于目标（内容仍不同，按内容覆盖）" % tag)
    if DRY:
        print("  [DRY] %-52s %s -> %s" % (tag, old[:12], new[:12]))
        return
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    if os.path.isfile(dst):
        b = os.path.join(BK, tag)
        os.makedirs(os.path.dirname(b), exist_ok=True)
        shutil.copy2(dst, b)
    shutil.copy2(src, dst)
    got = sha1(dst)
    if got == new:
        print("  [OK] %-54s %s -> %s" % (tag, old[:12], got[:12]))
    else:
        print("  [校验失败] %-48s %s -> %s" % (tag, old[:12], got[:12]))
        _fail.append(tag)


print("源: %s" % SRC)
for _n in ("op_c_api_x64.dll", "op_x64.dll"):
    _p = os.path.join(SRC, _n)
    if os.path.isfile(_p):
        print("    %-20s %12d B  %s" %
              (_n, os.path.getsize(_p), time.strftime("%m-%d %H:%M", time.localtime(os.path.getmtime(_p)))))
    else:
        print("    %-20s 缺失！" % _n)

print()
print("=" * 78)
print("GMAJ  ->  %s\\resource\\op_runtime" % GMAJ)
print("=" * 78)
copy(os.path.join(SRC, "op_c_api_x64.dll"),
     os.path.join(GMAJ, "resource", "op_runtime", "dll", "op_c_api_x64.dll"),
     "dll/op_c_api_x64.dll", guard_mtime=True)
for fn in PY_FILES:
    copy(os.path.join(PY_SRC, fn),
         os.path.join(GMAJ, "resource", "op_runtime", "python", "op", fn),
         "python/op/" + fn)

print()
print("=" * 78)
print("OPTool  ->  %s" % OPT)
print("=" * 78)
opt_targets = [
    ("Common/Dll", os.path.join(OPT, "Common", "Dll")),
    ("OPTestTool/bin/Release/net10.0-windows7.0/Dll",
     os.path.join(OPT, "OPTestTool", "bin", "Release", "net10.0-windows7.0", "Dll")),
    ("WordDictTool/bin/Release/net10.0-windows7.0/Dll",
     os.path.join(OPT, "WordDictTool", "bin", "Release", "net10.0-windows7.0", "Dll")),
    ("_smoke_extra/out/Dll", os.path.join(OPT, "_smoke_extra", "out", "Dll")),
    ("Common/bin/Release/net10.0-windows7.0/Dll",
     os.path.join(OPT, "Common", "bin", "Release", "net10.0-windows7.0", "Dll")),
]
for label, d in opt_targets:
    if not os.path.isdir(d):
        print("  [跳过] 目录不存在: %s" % label)
        continue
    for fn in ("op_c_api_x64.dll", "op_x64.dll"):
        copy(os.path.join(SRC, fn), os.path.join(d, fn), label + "/" + fn, guard_mtime=True)

print()
print("=" * 78)
print("op 仓库自身发布目录")
print("=" * 78)
for label, d in [("bin/x64", r"D:\AutoPro\op-master\op\bin\x64"),
                 ("bindings/python/op/bin/x64",
                  r"D:\AutoPro\op-master\op\bindings\python\op\bin\x64")]:
    if not os.path.isdir(d):
        print("  [跳过] 目录不存在: %s" % label)
        continue
    for fn in ("op_c_api_x64.dll", "op_x64.dll"):
        copy(os.path.join(SRC, fn), os.path.join(d, fn), label + "/" + fn, guard_mtime=True)

print()
if _fail:
    print("!! 有 %d 个目标未同步成功: %s" % (len(_fail), ", ".join(_fail)))
    sys.exit(1)
print("全部同步完成。备份目录: %s" % (BK if not DRY else "(dry-run 未写)"))
