"""配置 op-onedll 单 DLL 构建目录（nmake-x64-Release，静态 ORT + fp16 模型）。

用法：
    python scripts/build/_configure_onedll.py
"""
import os
import subprocess

MSVC = r"D:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Tools\MSVC\14.44.35207"
SDK = r"C:\Program Files (x86)\Windows Kits\10"
SDK_VER = "10.0.26100.0"
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BUILD = os.path.join(ROOT, "build", "nmake-x64-Release")
CMAKE = r"D:\Program Files\Microsoft Visual Studio\2022\Professional\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"

os.makedirs(BUILD, exist_ok=True)

env = dict(os.environ)
env["INCLUDE"] = ";".join([
    os.path.join(MSVC, "include"),
    os.path.join(SDK, "Include", SDK_VER, "ucrt"),
    os.path.join(SDK, "Include", SDK_VER, "um"),
    os.path.join(SDK, "Include", SDK_VER, "shared"),
    os.path.join(SDK, "Include", SDK_VER, "winrt"),
    os.path.join(SDK, "Include", SDK_VER, "cppwinrt"),
])
env["LIB"] = ";".join([
    os.path.join(MSVC, "lib", "x64"),
    os.path.join(SDK, "Lib", SDK_VER, "ucrt", "x64"),
    os.path.join(SDK, "Lib", SDK_VER, "um", "x64"),
])
env["PATH"] = os.pathsep.join([
    os.path.join(MSVC, "bin", "Hostx64", "x64"),
    os.path.join(SDK, "bin", SDK_VER, "x64"),
    env.get("PATH", ""),
])

cmd = [
    CMAKE,
    "-S", ROOT,
    "-B", BUILD,
    "-G", "NMake Makefiles",
    "-DCMAKE_BUILD_TYPE=Release",
    "-DCMAKE_C_COMPILER=" + MSVC + r"\bin\Hostx64\x64\cl.exe",
    "-DCMAKE_CXX_COMPILER=" + MSVC + r"\bin\Hostx64\x64\cl.exe",
    "-DCMAKE_LINKER=" + MSVC + r"\bin\Hostx64\x64\link.exe",
    "-DCMAKE_MAKE_PROGRAM=" + MSVC + r"\bin\Hostx64\x64\nmake.exe",
    "-DCMAKE_TOOLCHAIN_FILE=" + os.path.join(ROOT, "build", "_deps", "vcpkg", "scripts", "buildsystems", "vcpkg.cmake"),
    "-DVCPKG_TARGET_TRIPLET=x64-windows-static",
    "-DBLACKBONE_ROOT=" + os.path.join(ROOT, "build", "_deps", "BlackBone"),
    "-DBLACKBONE_INCLUDE_DIR=" + os.path.join(ROOT, "build", "_deps", "BlackBone", "src"),
    "-DBLACKBONE_LIBRARY=" + os.path.join(ROOT, "build", "_deps", "BlackBone", "build", "nmake-x64", "BlackBone", "BlackBone.lib"),
    "-DOPENCV_ROOT=" + os.path.join(ROOT, "build", "_deps", "opencv", "install", "nmake-x64"),
    "-DOPENCV_LIB_SUFFIX=500",
    "-DOP_BUILD_TESTS=ON",
    "-DOP_PYTHON_WHEEL=OFF",
    "-DOP_OCR_MODELS_DIR=" + os.path.join(ROOT, "build/_deps/ocr_models_packed"),
    "-DVCPKG_APPLOCAL_DEPS=OFF",
]

r = subprocess.run(cmd, cwd=BUILD, env=env, capture_output=True, text=True, errors="replace")
out = (r.stdout or "") + "\n=== STDERR ===\n" + (r.stderr or "")
os.makedirs(os.path.join(ROOT, "workbench"), exist_ok=True)
open(os.path.join(ROOT, "workbench", "_configure_onedll.txt"), "w", encoding="utf-8").write(out)
print("exit:", r.returncode)
print(out[-3000:])
