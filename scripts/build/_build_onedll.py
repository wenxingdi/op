"""构建 onedll 单 DLL 版本（静态 ORT + fp16 模型）。

用法：
    python scripts/build/_build_onedll.py [target ...]
默认目标：op_x64 op_c_api_x64 op_test
"""
import os
import subprocess
import sys

MSVC = r"D:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Tools\MSVC\14.44.35207"
SDK = r"C:\Program Files (x86)\Windows Kits\10"
V = "10.0.26100.0"
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
B = os.path.join(ROOT, "build", "nmake-x64-Release")

env = dict(os.environ)
env["INCLUDE"] = ";".join([
    MSVC + r"\include",
    MSVC + r"\ATLMFC\include",
    SDK + r"\Include\%s\ucrt" % V,
    SDK + r"\Include\%s\shared" % V,
    SDK + r"\Include\%s\um" % V,
    SDK + r"\Include\%s\winrt" % V,
    SDK + r"\Include\%s\cppwinrt" % V,
])
# ATL/minhook/directx-headers 的导入库在 vcpkg 的 triplet 目录里（静态 triplet）
env["LIB"] = ";".join([
    MSVC + r"\lib\x64",
    MSVC + r"\ATLMFC\lib\x64",
    SDK + r"\Lib\%s\ucrt\x64" % V,
    SDK + r"\Lib\%s\um\x64" % V,
    os.path.join(ROOT, "build", "_deps", "vcpkg", "installed", "x64-windows-static", "lib"),
])
env["PATH"] = MSVC + r"\bin\Hostx64\x64;" + SDK + r"\bin\%s\x64;" % V + env.get("PATH", "")
env["VCPKG_APPLOCAL_DEPS"] = "OFF"
env["PYTHONIOENCODING"] = "utf-8"

targets = sys.argv[1:] or ["op_x64", "op_c_api_x64", "op_test"]
log = []
code = 0
for t in targets:
    r = subprocess.run([MSVC + r"\bin\Hostx64\x64\nmake.exe", "/NOLOGO", t], cwd=B, env=env,
                       capture_output=True, text=True, errors="replace")
    log.append(f"===== {t} exit {r.returncode}\n{r.stdout or ''}\n{r.stderr or ''}")
    print(f"{t}: exit {r.returncode}")
    if r.returncode:
        code = r.returncode
        print((r.stdout or "")[-6000:].encode("gbk", "replace").decode("gbk"))
        break

os.makedirs(os.path.join(ROOT, "workbench"), exist_ok=True)
open(os.path.join(ROOT, "workbench", "build_onedll.log"), "w", encoding="utf-8").write("\n".join(log))
print("log -> workbench/build_onedll.log")
sys.exit(0)
