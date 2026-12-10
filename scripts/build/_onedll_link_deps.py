"""在新 worktree 里建立 build/_deps 目录联接（MSYS bash 下 cmd /c 不可靠，改用 subprocess）。"""
import os
import subprocess

WT = r"D:\AutoPro\op-onedll\work-2026-12"
DEPS = os.path.join(WT, "build", "_deps")
os.makedirs(DEPS, exist_ok=True)

MASTER = r"D:\AutoPro\op-master\op\build\_deps"
LINKS = {
    "BlackBone": os.path.join(MASTER, "BlackBone"),
    "asm_libs": os.path.join(MASTER, "asm_libs"),
    "opencv": os.path.join(MASTER, "opencv"),
    "vcpkg": os.path.join(MASTER, "vcpkg"),
    "sqlite_measure": os.path.join(MASTER, "sqlite_measure"),
    "onnxruntime_dl": os.path.join(MASTER, "onnxruntime_dl"),
    "onnxruntime": r"D:\AutoPro\op-onedll\src\build\_deps\onnxruntime",
    "ocr_models": r"D:\AutoPro\op-onedll\src\build\_deps\ocr_models",
}

for name, target in LINKS.items():
    link = os.path.join(DEPS, name)
    if os.path.exists(link) or os.path.islink(link):
        print(f"skip {name} (exists)")
        continue
    if not os.path.exists(target):
        print(f"MISSING TARGET {name} -> {target}")
        continue
    r = subprocess.run(["cmd", "/c", "mklink", "/J", link, target], capture_output=True, text=True)
    ok = os.path.isdir(link) and os.listdir(link)
    print(f"{'OK ' if ok else 'FAIL'} {name}: {(r.stdout or r.stderr).strip()[:90]}")
