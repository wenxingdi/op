"""在新 worktree 里建立 build/_deps 目录联接（MSYS bash 下 cmd /c 不可靠，改用 subprocess）。"""
import os
import subprocess

WT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DEPS = os.path.join(WT, "build", "_deps")
os.makedirs(DEPS, exist_ok=True)

MASTER = os.path.join(os.path.dirname(os.path.dirname(WT)), "op", "build", "_deps")
LINKS = {
    "BlackBone": os.path.join(MASTER, "BlackBone"),
    "asm_libs": os.path.join(MASTER, "asm_libs"),
    "opencv": os.path.join(MASTER, "opencv"),
    "vcpkg": os.path.join(MASTER, "vcpkg"),
    "sqlite_measure": os.path.join(MASTER, "sqlite_measure"),
    "onnxruntime_dl": os.path.join(MASTER, "onnxruntime_dl"),
    # 这两个原本放在独立 src worktree，已并入本 worktree 的 _deps 下（_xxx_real 目录）
    "onnxruntime": os.path.join(DEPS, "_onnxruntime_real"),
    "ocr_models": os.path.join(DEPS, "_ocr_models_real"),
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
