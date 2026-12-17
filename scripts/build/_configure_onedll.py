"""配置本仓库独立的 x64 单 DLL 构建（静态 ORT + FP32 OCR 资源）。

用法：
    python scripts/build/_configure_onedll.py
    python scripts/build/_configure_onedll.py --unpacked
    python scripts/build/_configure_onedll.py --build-dir build/custom-static --ort-dir D:/deps/onnxruntime-win-x64-1.19.2-static

默认输出 build/nmake-x64-static-Release；--unpacked 仅关闭资源压缩，默认输出
build/nmake-x64-static-unpacked-Release，便于与同功能压缩版并存比较。--build-dir
可覆盖两者；相对路径按本脚本所在仓库根解析，不复用日常 nmake-x64-Release。
默认 ORT 包为本仓库 build/_deps/onnxruntime/onnxruntime-win-x64-1.19.2-static，
显式传 OP_ONNXRUNTIME_DIR 和 STATIC_ONLY=ON，缺少静态依赖时由 CMake 拒绝共享回退。
始终从 build/_deps/ocr_models 的原始 FP32 文件生成资源，压缩版使用无损 XPHU；
模型路径绝不指向 packed 输出目录。与 _wb_build.py 复用最高已安装 MSVC x64 和 SDK
环境，保留静态 vcpkg、BlackBone、OpenCV 配置；不复制依赖或同步发布件。
配置输出和完整命令写入所选 build 目录的 _configure_onedll.txt；返回 CMake 原始
退出码。--help 在任何目录创建、工具链探测和 CMake 调用之前退出。
"""
import argparse
import os
import shutil
import subprocess
import sys

from _wb_build import REPO, VS, _find_msvc, _finish, _pin_console_codepage, _repo_path, _tool_env


DEFAULT_BUILD = os.path.join(REPO, "build", "nmake-x64-static-Release")
UNPACKED_BUILD = os.path.join(REPO, "build", "nmake-x64-static-unpacked-Release")
DEFAULT_ORT = os.path.join(REPO, "build", "_deps", "onnxruntime",
                           "onnxruntime-win-x64-1.19.2-static")
VS_CMAKE = os.path.join(VS, "Common7", "IDE", "CommonExtensions", "Microsoft",
                        "CMake", "CMake", "bin", "cmake.exe")


def main(argv=None):
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except (AttributeError, ValueError):
        pass
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--build-dir",
                        help="output directory, relative to repository root (default: build/nmake-x64-static-Release; --unpacked uses build/nmake-x64-static-unpacked-Release)")
    parser.add_argument("--ort-dir", default=DEFAULT_ORT,
                        help="static x64 ORT package root with include/ and lib/ (default: %(default)s)")
    parser.add_argument("--unpacked", action="store_true",
                        help="embed raw FP32 resources instead of losslessly packed resources")
    args = parser.parse_args(argv)
    _pin_console_codepage()
    build_dir = _repo_path(args.build_dir or (UNPACKED_BUILD if args.unpacked else DEFAULT_BUILD))
    ort_dir = _repo_path(args.ort_dir)
    os.makedirs(build_dir, exist_ok=True)
    log_path = os.path.join(build_dir, "_configure_onedll.txt")
    output = ""
    try:
        msvc = _find_msvc()
        env = _tool_env(msvc)
        cmake = VS_CMAKE if os.path.isfile(VS_CMAKE) else shutil.which("cmake", path=env["PATH"])
        if not cmake:
            raise FileNotFoundError("CMake executable not found in Visual Studio or PATH")
        tools = os.path.join(msvc, "bin", "Hostx64", "x64")
        deps = os.path.join(REPO, "build", "_deps")
        packed = "OFF" if args.unpacked else "ON"
        cmd = [
            cmake, "-S", REPO, "-B", build_dir, "-G", "NMake Makefiles",
            "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_C_COMPILER=" + os.path.join(tools, "cl.exe"),
            "-DCMAKE_CXX_COMPILER=" + os.path.join(tools, "cl.exe"),
            "-DCMAKE_LINKER=" + os.path.join(tools, "link.exe"),
            "-DCMAKE_MAKE_PROGRAM=" + os.path.join(tools, "nmake.exe"),
            "-DCMAKE_TOOLCHAIN_FILE=" + os.path.join(deps, "vcpkg", "scripts", "buildsystems", "vcpkg.cmake"),
            "-DVCPKG_TARGET_TRIPLET=x64-windows-static",
            "-DVCPKG_APPLOCAL_DEPS=OFF",
            "-DBLACKBONE_ROOT=" + os.path.join(deps, "BlackBone"),
            "-DBLACKBONE_INCLUDE_DIR=" + os.path.join(deps, "BlackBone", "src"),
            "-DBLACKBONE_LIBRARY=" + os.path.join(deps, "BlackBone", "build", "nmake-x64", "BlackBone", "BlackBone.lib"),
            "-DOPENCV_ROOT=" + os.path.join(deps, "opencv", "install", "nmake-x64"),
            "-DOPENCV_LIB_SUFFIX=500",
            "-DOP_BUILD_TESTS=ON",
            "-DOP_PYTHON_WHEEL=OFF",
            "-DOP_ONNXRUNTIME_DIR:PATH=" + ort_dir,
            "-DOP_ONNXRUNTIME_STATIC_ONLY:BOOL=ON",
            "-DOP_OCR_MODELS_DIR:PATH=" + os.path.join(deps, "ocr_models"),
            "-DOP_OCR_EMBED_PACKED:BOOL=" + packed,
            "-DOP_PACK_PYTHON:FILEPATH=" + sys.executable,
        ]
        output = ("MSVC: " + msvc + "\nBuild directory: " + build_dir
                  + "\nORT package: " + ort_dir + "\nPacked FP32 resources: " + packed
                  + "\nCommand: " + subprocess.list2cmdline(cmd) + "\n")
        print(output, end="")
        result = subprocess.run(cmd, cwd=build_dir, env=env, capture_output=True,
                                text=True, encoding="utf-8", errors="replace")
        output += ("\n=== STDOUT ===\n" + (result.stdout or "")
                   + "\n=== STDERR ===\n" + (result.stderr or ""))
        return _finish(result.returncode, output, log_path)
    except OSError as error:
        return _finish(1, output + "\nerror: " + str(error) + "\n", log_path)


if __name__ == "__main__":
    sys.exit(main())
