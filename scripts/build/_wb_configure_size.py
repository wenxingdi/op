"""配置 op-min 的体积优化构建目录（nmake-x64-Size）。

为什么不用 vcvars64.bat：本机 MSYS bash -> cmd 的调用会把批处理吞掉（只打印 banner），
所以沿用 _wb_build.py 的做法——直接用 Python 拼 INCLUDE/LIB/PATH 再调 cmake/nmake。

用法：
    python scripts/build/_wb_configure_size.py [build_dir] [extra cmake args...]

默认构建目录 build/nmake-x64-Size，编译选项 /MT /O2 /EHa /Gy /Gw（函数/数据分段，
让链接器能把没用到的函数和常量逐个丢掉），链接阶段再由 libop/CMakeLists.txt 里的
SIZE_EXPERIMENT 选项追加 /LTCG /OPT:REF /OPT:ICF。
"""
import os
import subprocess
import sys

SDK = r"C:\Program Files (x86)\Windows Kits\10"
SDK_VER = "10.0.26100.0"
REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

_VCTOOLS = r"D:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Tools\MSVC"
_vers = sorted((v for v in os.listdir(_VCTOOLS) if os.path.isdir(os.path.join(_VCTOOLS, v))), reverse=True)
MSVC = os.path.join(_VCTOOLS, _vers[0]) if _vers else os.path.join(_VCTOOLS, "14.44.35228")

build_name = (sys.argv[1] if len(sys.argv) > 1 and sys.argv[1].strip() else "nmake-x64-Size")
extra = sys.argv[2:]
BUILD = os.path.join(REPO, "build", build_name)

env = dict(os.environ)
env["INCLUDE"] = ";".join([
    MSVC + r"\include",
    MSVC + r"\ATLMFC\include",
    SDK + r"\Include" + "\\" + SDK_VER + r"\um",
    SDK + r"\Include" + "\\" + SDK_VER + r"\ucrt",
    SDK + r"\Include" + "\\" + SDK_VER + r"\shared",
    SDK + r"\Include" + "\\" + SDK_VER + r"\winrt",
    SDK + r"\Include" + "\\" + SDK_VER + r"\cppwinrt",
])
env["LIB"] = ";".join([
    MSVC + r"\lib\x64",
    MSVC + r"\ATLMFC\lib\x64",
    SDK + r"\Lib" + "\\" + SDK_VER + r"\um\x64",
    SDK + r"\Lib" + "\\" + SDK_VER + r"\ucrt\x64",
])
env["PATH"] = (MSVC + r"\bin\Hostx64\x64" + ";" + SDK + r"\bin" + "\\" + SDK_VER + r"\x64"
               + ";" + env.get("PATH", ""))
env["VCPKG_APPLOCAL_DEPS"] = "OFF"

deps = os.environ.get("OP_DEPS", r"D:/AutoPro/op-master/op/build/_deps")
cmd = [
    "cmake", "-S", REPO, "-B", BUILD, "-G", "NMake Makefiles",
    "-DCMAKE_BUILD_TYPE=Release",
    "-DCMAKE_TOOLCHAIN_FILE=" + os.path.join(deps, "vcpkg/scripts/buildsystems/vcpkg.cmake").replace("\\", "/"),
    "-DVCPKG_TARGET_TRIPLET=x64-windows-static",
    "-DBLACKBONE_ROOT=" + os.path.join(deps, "BlackBone").replace("\\", "/"),
    "-DBLACKBONE_INCLUDE_DIR=" + os.path.join(deps, "BlackBone/src").replace("\\", "/"),
    "-DBLACKBONE_LIBRARY=" + os.path.join(deps, "BlackBone/build/nmake-x64/BlackBone/BlackBone.lib").replace("\\", "/"),
    "-DOPENCV_ROOT=" + os.path.join(deps, "opencv/install/nmake-x64").replace("\\", "/"),
    "-DOPENCV_LIB_SUFFIX=500",
    '-DCMAKE_CXX_FLAGS_RELEASE=/MT /O2 /EHa /Gy /Gw',
    '-DCMAKE_C_FLAGS_RELEASE=/MT /O2 /EHa /Gy /Gw',
] + extra
r = subprocess.run(cmd, env=env, capture_output=True, text=True, encoding="utf-8", errors="replace")
out = (r.stdout or "") + "\n=== STDERR ===\n" + (r.stderr or "")
os.makedirs(BUILD, exist_ok=True)
open(os.path.join(BUILD, "_wb_cfg_out.txt"), "w", encoding="utf-8").write(out)
print("exit:", r.returncode)
print("\n".join(out.strip().splitlines()[-12:]))
