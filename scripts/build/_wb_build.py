"""统一的本机 x64 NMake 构建入口，保留日常构建目录和位置参数 target 用法。

用法：
    python scripts/build/_wb_build.py [target ...]
    python scripts/build/_wb_build.py --build-dir build/nmake-x64-static-Release op_c_api_x64

默认目录仍为 build/nmake-x64-Release，默认目标仍为 op_x64、op_c_api_x64、op_test。
--build-dir 的相对路径按本脚本所在仓库根解析，与调用者 cwd 无关。先解析参数，
所以 --help 不探测工具链、不运行 dep-guard，也不调用 CMake/NMake。实际构建使用
本机已安装的最高 MSVC x64 版本；工具链选择和环境函数也供 _configure_onedll.py 复用。
保留头文件 dep-guard，先执行 cmake_check_build_system，再构建所选目标；任一步失败
立即返回真实退出码。完整输出写入所选构建目录的 _wb_build_out.txt，不同步发布件。
"""
import argparse
import ctypes
import os
import subprocess
import sys

SDK = r"C:\Program Files (x86)\Windows Kits\10"
SDK_VER = "10.0.26100.0"

# 始终使用本脚本所在仓库，避免在工作树中静默构建其他目录的源码。
REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BUILD = os.path.join(REPO, "build", "nmake-x64-Release")
VS = r"D:\Program Files\Microsoft Visual Studio\2022\Professional"
_VCTOOLS = os.path.join(VS, "VC", "Tools", "MSVC")


def _pin_console_codepage(codepage=936):
    """把控制台输出代码页钉死为 936：cl 的 /showIncludes 输出编码跟随它。

    build.make 中 cmake_cl_compile_depends 的 --filter-prefix 是配置时的中文
    前缀编码（CP936/GBK）。若在 UTF-8 控制台（CP65001）下构建，cl 输出 UTF-8
    的“注意: 包含文件:”，匹配不到 GBK 前缀 ⇒ .obj.d 全为 0 字节 ⇒ 下次
    dep-guard 判定依赖图损坏并强删全部 .obj 重编。配置和构建都必须走这里。
    无控制台（pythonw 等）时 SetConsoleOutputCP 失败，静默忽略。
    """
    if os.name != "nt":
        return
    try:
        ctypes.windll.kernel32.SetConsoleOutputCP(codepage)
    except Exception:
        pass


def _find_msvc():
    """按数字版本选择完整的 Hostx64/x64 工具链，不回退到猜测的小版本。"""
    versions = []
    if os.path.isdir(_VCTOOLS):
        for name in os.listdir(_VCTOOLS):
            try:
                version = tuple(int(part) for part in name.split("."))
            except ValueError:
                continue
            root = os.path.join(_VCTOOLS, name)
            tools = os.path.join(root, "bin", "Hostx64", "x64")
            if (os.path.isdir(os.path.join(root, "include"))
                    and all(os.path.isfile(os.path.join(tools, tool))
                            for tool in ("cl.exe", "link.exe", "nmake.exe"))):
                versions.append((version, root))
    if not versions:
        raise FileNotFoundError("No complete MSVC x64 toolchain found under " + _VCTOOLS)
    return max(versions)[1]


def _repo_path(path):
    path = os.path.expanduser(os.fspath(path))
    return os.path.abspath(path if os.path.isabs(path) else os.path.join(REPO, path))


def _tool_env(msvc):
    """配置和构建复用同一套 MSVC/SDK x64 环境（包括 ATL）。"""
    env = dict(os.environ)
    env["INCLUDE"] = ";".join([
        os.path.join(msvc, "include"),
        os.path.join(msvc, "ATLMFC", "include"),
        *(os.path.join(SDK, "Include", SDK_VER, name)
          for name in ("um", "ucrt", "shared", "winrt", "cppwinrt")),
    ])
    env["LIB"] = ";".join([
        os.path.join(msvc, "lib", "x64"),
        os.path.join(msvc, "ATLMFC", "lib", "x64"),
        os.path.join(SDK, "Lib", SDK_VER, "um", "x64"),
        os.path.join(SDK, "Lib", SDK_VER, "ucrt", "x64"),
    ])
    env["PATH"] = os.pathsep.join([
        os.path.join(msvc, "bin", "Hostx64", "x64"),
        os.path.join(SDK, "bin", SDK_VER, "x64"),
        env.get("PATH", ""),
    ])
    env["VCPKG_APPLOCAL_DEPS"] = "OFF"
    env["PYTHONIOENCODING"] = "utf-8"
    return env


def _finish(returncode, output, log_path):
    with open(log_path, "w", encoding="utf-8") as log:
        log.write(output)
    try:
        sys.stdout.reconfigure(errors="replace")
    except (AttributeError, ValueError):
        pass
    print("exit:", returncode)
    print("log:", log_path)
    print(output[-3000:])
    return returncode

# 头文件依赖跟踪失效的补偿（2026-11-21，详见
# docs/2026-11/构建缺陷_改头文件不触发重编译_20261121.md）：
# cl 的 /showIncludes 输出是 UTF-8，而 CMake 写进 build.make 的 --filter-prefix
# 是 GBK（"注意:  包含文件:  "），字节都不同 -> cmake_cl_compile_depends 过滤不到任何行
# -> .obj.d 恒为 0 字节 -> 头文件不在依赖图里 -> **改 .h 不触发重编译**。
#
# 因此这里做两件事：
#   1) 扫描 .obj.d：凡是 0 字节的，删掉它对应的 .obj，强制重编（一次生效，之后正常）；
#   2) 额外保险：任何 .h 比某 .obj 新，就删该 .obj（补偿已失效的依赖图）。
# 设 OP_NO_DEP_GUARD=1 可关闭（调试构建系统本身时用）。
#
# ⚠ 2026-11-21 18:20 修正：第 2 条**只在依赖图确实坏了**（存在 0 字节 .obj.d）时才跑。
# 实测（17:20 那次全量重建之后）244 个 .obj.d 全部有内容（单个 40KB+），说明
# `cmake_cl_compile_depends` 在管道场景下是能匹配上 GBK 前缀的 —— 依赖图正常，
# nmake 自己就会因为头文件变化重编依赖它的 TU。这时再无条件按"最新头文件"删 obj，
# 等于把 233 个 TU 全重编一遍（10~25 分钟），纯浪费。
# 判据：只要有一个 .obj.d 是空的，就说明这套依赖跟踪不可信 -> 退回全量补偿。
def _guard_stale_objects(build_dir):
    if os.environ.get("OP_NO_DEP_GUARD") == "1":
        return [], []
    depfiles = []
    for dirpath, _dirnames, filenames in os.walk(build_dir):
        for fn in filenames:
            if fn.endswith(".obj.d"):
                depfiles.append(os.path.join(dirpath, fn))

    empty = [p for p in depfiles if os.path.getsize(p) == 0]
    # 依赖图健康 -> 只清空依赖的 obj（通常 0 个），不做按头文件时间的全量补偿
    graph_broken = bool(empty)
    newest_hdr = 0.0
    if graph_broken:
        hdr_roots = [os.path.join(REPO, name) for name in ("libop", "include", "tests")]
        for root in hdr_roots:
            for dirpath, _dirnames, filenames in os.walk(root):
                if os.sep + "build" + os.sep in dirpath + os.sep:
                    continue
                for fn in filenames:
                    if fn.endswith((".h", ".hpp", ".idl")):
                        try:
                            newest_hdr = max(newest_hdr, os.path.getmtime(os.path.join(dirpath, fn)))
                        except OSError:
                            pass

    removed_zero, removed_hdr = [], []
    for dp in depfiles:
        obj = dp[:-2]  # "x.obj.d" -> "x.obj"
        try:
            if os.path.getsize(dp) == 0:
                if os.path.exists(obj):
                    os.remove(obj)
                    removed_zero.append(os.path.basename(dp))
            elif graph_broken and newest_hdr and os.path.exists(obj) and os.path.getmtime(obj) < newest_hdr:
                os.remove(obj)
                removed_hdr.append(os.path.basename(dp))
        except OSError:
            pass
    return removed_zero, removed_hdr


def main(argv=None, *, default_build_dir=BUILD, description=__doc__):
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except (AttributeError, ValueError):
        pass
    parser = argparse.ArgumentParser(description=description,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--build-dir", default=default_build_dir,
                        help="NMake build directory, relative to repository root (default: %(default)s)")
    parser.add_argument("targets", nargs="*", metavar="target",
                        help="NMake targets (default: op_x64 op_c_api_x64 op_test)")
    args = parser.parse_args(argv)
    _pin_console_codepage()
    build_dir = _repo_path(args.build_dir)
    targets = args.targets or ["op_x64", "op_c_api_x64", "op_test"]
    if not os.path.isfile(os.path.join(build_dir, "Makefile")):
        print("error: no configured NMake Makefile in " + build_dir, file=sys.stderr)
        return 2

    log_path = os.path.join(build_dir, "_wb_build_out.txt")
    output = ""
    try:
        msvc = _find_msvc()
        env = _tool_env(msvc)
        nmake = os.path.join(msvc, "bin", "Hostx64", "x64", "nmake.exe")
        output = "MSVC: " + msvc + "\nBuild directory: " + build_dir + "\n"
        print(output, end="")

        guard_zero, guard_hdr = _guard_stale_objects(build_dir)
        if guard_zero or guard_hdr:
            message = ("dep-guard: forced rebuild of %d obj with empty .obj.d, "
                       "%d obj older than newest header"
                       % (len(guard_zero), len(guard_hdr)))
            print(message)
            output += message + "\n"

        configure = subprocess.run(
            [nmake, "cmake_check_build_system"], cwd=build_dir, env=env,
            capture_output=True, text=True, encoding="utf-8", errors="replace",
        )
        output += ("=== CMake regeneration ===\n" + (configure.stdout or "")
                   + "\n=== STDERR ===\n" + (configure.stderr or ""))
        if configure.returncode:
            print("CMake regeneration failed:", configure.returncode)
            return _finish(configure.returncode, output, log_path)

        result = subprocess.run(
            [nmake] + targets, cwd=build_dir, env=env,
            capture_output=True, text=True, encoding="utf-8", errors="replace",
        )
        output += ("\n=== NMake build ===\n" + (result.stdout or "")
                   + "\n=== STDERR ===\n" + (result.stderr or ""))
        return _finish(result.returncode, output, log_path)
    except OSError as error:
        return _finish(1, output + "\nerror: " + str(error) + "\n", log_path)


if __name__ == "__main__":
    sys.exit(main())
