# -*- coding: utf-8 -*-
"""导出符号零变化验证：dumpbin 对比 op-master 与 op-onedll 的 DLL 导出表。

用法: python compare_exports.py [master_dll_dir] [onedll_dll_dir]
默认: D:\\AutoPro\\op-master\\op\\build\\nmake-x64-Release\\libop
      D:\\AutoPro\\op-onedll\\src\\build\\nmake-x64-Release\\libop
"""
import subprocess
import sys

DUMPBIN = r"D:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Tools\MSVC\14.44.35207\bin\Hostx64\x64\dumpbin.exe"
DEFAULT_MASTER = r"D:\AutoPro\op-master\op\build\nmake-x64-Release\libop"
DEFAULT_ONEDLL = r"D:\AutoPro\op-onedll\src\build\nmake-x64-Release\libop"
DLLS = ["op_x64.dll", "op_c_api_x64.dll"]


def exports(dll):
    out = subprocess.run([DUMPBIN, "/exports", dll], capture_output=True,
                         text=True, encoding="mbcs", errors="replace").stdout
    names = []
    in_tbl = False
    for line in out.splitlines():
        if "name" in line.lower() and ("ordinal" in line.lower() or "hint" in line.lower()):
            in_tbl = True
            continue
        if in_tbl:
            parts = line.split()
            if len(parts) >= 4 and parts[0].isdigit():
                names.append(parts[-1])
            elif "Summary" in line:
                break
    # 去重保序
    seen, res = set(), []
    for n in names:
        if n not in seen:
            seen.add(n)
            res.append(n)
    return res


def main():
    master = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_MASTER
    onedll = sys.argv[2] if len(sys.argv) > 2 else DEFAULT_ONEDLL
    ok_all = True
    for dll in DLLS:
        a = exports(master + "\\" + dll)
        b = exports(onedll + "\\" + dll)
        only_a = sorted(set(a) - set(b))
        only_b = sorted(set(b) - set(a))
        same = not only_a and not only_b
        ok_all &= same
        print("%s: master=%d onedll=%d -> %s" % (dll, len(a), len(b), "完全一致" if same else "不一致!"))
        if only_a:
            print("  仅 master 有 (%d):" % len(only_a), only_a[:20])
        if only_b:
            print("  仅 onedll 有 (%d):" % len(only_b), only_b[:20])
    sys.exit(0 if ok_all else 2)


if __name__ == "__main__":
    main()
