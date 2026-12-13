# -*- coding: utf-8 -*-
"""绑定模式全矩阵探针 —— 单目标 × 多 display 模式，逐组合 bind/capture/目视素材。

判据（不是"返回 1 就算过"）：
  1. bind / isbind / capture 返回值
  2. 落盘 BMP 的像素统计：全黑、唯一色数、亮度
  3. 目标进程存活（注入类模式可能把目标搞崩，崩了立即中止）
  4. 同目标多模式的 md5 相同 => 走同一条回退路径（例如 dx2 全黑回退 PrintWindow）

VNC 模式约束（BindingSession.cpp:389）：display 为 vnc 时 mouse/keypad 必须也是 "vnc"，
写 normal 会直接被拒（last_error），所以脚本按模式自动配对。

用法：
  python scripts/probes/bind_mode_matrix.py --tag 蜀门A --hwnd 25629074 --group base
  python scripts/probes/bind_mode_matrix.py --tag VMware --hwnd 1776418 --group vnc
  python scripts/probes/bind_mode_matrix.py --tag 蜀门A --hwnd 25629074 --group inject
"""
from __future__ import annotations

import argparse
import collections
import ctypes
import ctypes.wintypes as wt
import hashlib
import json
import os
import struct
import sys
import time

REPO = r"D:\AutoPro\op-master\op"
DLL = os.path.join(REPO, "bin", "x64", "op_c_api_x64.dll")
SHOT_DIR = os.path.join(REPO, "workbench", "bind_matrix_shots")
JSON_DIR = os.path.join(REPO, "workbench", "bind_matrix_json")

GROUPS = {
    # 非注入：纯抓屏，最安全，优先跑
    "base": ["normal", "normal.dxgi", "normal.wgc", "gdi", "gdi2", "dx2"],
    # 注入：dx hook / opengl hook。x64 DLL 绑 32 位目标必然注入失败，用于取证
    "inject": ["dx", "dx.d3d9", "dx.d3d10", "dx.d3d11", "dx.d3d12",
               "opengl", "opengl.std", "opengl.nox", "opengl.es", "opengl.fi"],
    # VMware 专有通道 + VNC 远程通道
    "vm": ["vmware", "vnc"],
}

VNC_SPEC = "vnc://127.0.0.1:5900"

k32 = ctypes.windll.kernel32
u32 = ctypes.windll.user32


def enable_dpi():
    try:
        ctypes.windll.user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    except Exception:
        try:
            ctypes.windll.shell32.SetProcessDPIAware()
        except Exception:
            pass


def pid_alive(pid: int) -> bool:
    h = k32.OpenProcess(0x1000, False, pid)
    if not h:
        return False
    code = wt.DWORD()
    ok = k32.GetExitCodeProcess(h, ctypes.byref(code))
    k32.CloseHandle(h)
    return bool(ok) and code.value == 259  # STILL_ACTIVE


def bmp_stats(path: str):
    if not os.path.isfile(path):
        return None
    b = open(path, "rb").read()
    if len(b) < 54:
        return None
    off = struct.unpack_from("<I", b, 10)[0]
    w, hh = struct.unpack_from("<ii", b, 18)
    bpp = struct.unpack_from("<H", b, 28)[0]
    stride = ((w * bpp // 8) + 3) // 4 * 4
    total = min(abs(hh) * stride, len(b) - off)
    px = b[off:off + total]
    step = max(3, (len(px) // 4000) // 3 * 3)
    cnt = collections.Counter()
    nz = lum = 0.0
    n = 0
    for i in range(0, len(px) - 2, step):
        p = px[i:i + 3]
        cnt[p] += 1
        if p != b"\x00\x00\x00":
            nz += 1
        lum += (p[0] + p[1] + p[2]) / 3.0
        n += 1
    return {"w": w, "h": abs(hh), "size": len(b),
            "nonblack": round(nz * 100.0 / n, 2), "lum": round(lum / n, 1),
            "uniq": len(cnt), "md5": hashlib.md5(px).hexdigest()[:12]}


class Op:
    def __init__(self):
        os.add_dll_directory(os.path.dirname(DLL))
        self.d = ctypes.CDLL(DLL)
        d = self.d
        d.OpCreate.restype = ctypes.c_void_p
        d.OpDestroy.argtypes = [ctypes.c_void_p]
        d.OpSetPath.argtypes = [ctypes.c_void_p, ctypes.c_wchar_p]
        d.OpSetShowErrorMsg.argtypes = [ctypes.c_void_p, ctypes.c_int]
        d.OpGetClientSize.argtypes = [ctypes.c_void_p, ctypes.c_void_p,
                                      ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int)]
        d.OpBindWindow.restype = ctypes.c_int
        d.OpBindWindow.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_wchar_p,
                                   ctypes.c_wchar_p, ctypes.c_wchar_p, ctypes.c_int]
        d.OpUnBindWindow.restype = ctypes.c_int
        d.OpUnBindWindow.argtypes = [ctypes.c_void_p]
        d.OpIsBind.restype = ctypes.c_int
        d.OpIsBind.argtypes = [ctypes.c_void_p]
        d.OpGetBindWindow.restype = ctypes.c_void_p
        d.OpGetBindWindow.argtypes = [ctypes.c_void_p]
        d.OpCapture.restype = ctypes.c_int
        d.OpCapture.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int,
                                ctypes.c_int, ctypes.c_int, ctypes.c_wchar_p]
        d.OpGetLastError.restype = ctypes.c_long
        d.OpGetLastError.argtypes = [ctypes.c_void_p]
        self.h = d.OpCreate()

    def close(self):
        try:
            self.d.OpDestroy(self.h)
        except Exception:
            pass

    def display_name(self):
        # C ABI 无 OpGetDisplayMethodName（仅 C++/COM 面），矩阵里不需要该字段
        return "?"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tag", required=True)
    ap.add_argument("--hwnd", required=True, type=lambda s: int(s, 0))
    ap.add_argument("--pid", type=int, default=0)
    ap.add_argument("--group", default="base", choices=sorted(GROUPS))
    ap.add_argument("--modes", nargs="*")
    args = ap.parse_args()

    enable_dpi()
    os.makedirs(SHOT_DIR, exist_ok=True)
    os.makedirs(JSON_DIR, exist_ok=True)
    modes = args.modes or GROUPS[args.group]

    op = Op()
    d = op.d
    d.OpSetPath(op.h, os.path.join(REPO, "workbench", "_capture_tmp"))
    d.OpSetShowErrorMsg(op.h, 3)

    cw, ch = ctypes.c_int(0), ctypes.c_int(0)
    gr = d.OpGetClientSize(op.h, ctypes.c_void_p(args.hwnd), ctypes.byref(cw), ctypes.byref(ch))
    print("=" * 108)
    print("[%s] hwnd=%d pid=%s GetClientSize=%d client=%dx%d group=%s"
          % (args.tag, args.hwnd, args.pid or "?", gr, cw.value, ch.value, args.group))
    print("=" * 108)

    rows = []
    aborted = None
    for mode in modes:
        if args.pid and not pid_alive(args.pid):
            aborted = "目标进程已退出（前一模式导致）"
            print("!! 目标进程 %d 已退出，中止" % args.pid)
            break
        mouse = keypad = "vnc" if mode == "vnc" else "normal"
        disp = VNC_SPEC if mode == "vnc" else mode
        shot = os.path.join(SHOT_DIR, "shot_%s_%s.bmp" % (args.tag, mode.replace(".", "_")))
        if os.path.isfile(shot):
            os.remove(shot)
        row = {"tag": args.tag, "hwnd": args.hwnd, "mode": mode, "disp": disp}
        t0 = time.time()
        try:
            bret = d.OpBindWindow(op.h, ctypes.c_void_p(args.hwnd), disp, mouse, keypad, 0)
        except Exception as e:  # noqa: BLE001
            row.update({"bind": None, "exc": repr(e)})
            print("   %-14s 异常 %r" % (mode, e))
            rows.append(row)
            continue
        row["bind"] = bret
        row["bind_ms"] = round((time.time() - t0) * 1000, 1)
        if bret:
            row["isbind"] = d.OpIsBind(op.h)
            row["bindw"] = d.OpGetBindWindow(op.h)
            row["disp_name"] = op.display_name()
            t1 = time.time()
            cret = d.OpCapture(op.h, 0, 0, max(1, cw.value - 1), max(1, ch.value - 1), shot)
            row["cap"] = cret
            row["cap_ms"] = round((time.time() - t1) * 1000, 1)
            st = bmp_stats(shot)
            row["st"] = st
            if not cret:
                row["last_error"] = d.OpGetLastError(op.h)
            d.OpUnBindWindow(op.h)
            if st is None:
                verdict = "无文件"
            elif st["uniq"] <= 1 and st["lum"] == 0:
                verdict = "全黑"
            elif st["uniq"] < 20:
                verdict = "可疑少色"
            else:
                verdict = "有内容"
            print("   %-14s bind=%d(%5.1fms) isbind=%s name=%-12s cap=%d(%5.1fms) %sx%s 非黑%5.1f%% 色%-5d %s"
                  % (mode, bret, row["bind_ms"], row.get("isbind"), row.get("disp_name", "")[:12],
                     cret, row["cap_ms"], st["w"] if st else "?", st["h"] if st else "?",
                     st["nonblack"] if st else -1, st["uniq"] if st else -1, verdict))
            row["verdict"] = verdict
        else:
            row["last_error"] = d.OpGetLastError(op.h)
            d.OpUnBindWindow(op.h)
            print("   %-14s bind=0(%5.1fms) 失败 last_error=%s"
                  % (mode, row["bind_ms"], row["last_error"]))
            row["verdict"] = "绑定失败"
        rows.append(row)

    op.close()
    if args.pid:
        alive = pid_alive(args.pid)
        print("目标进程存活: %s" % alive)
    out = {"tag": args.tag, "hwnd": args.hwnd, "pid": args.pid, "group": args.group,
           "dll": DLL, "dll_sha1_head": hashlib.sha1(open(DLL, "rb").read()).hexdigest()[:12],
           "client": [cw.value, ch.value], "rows": rows, "aborted": aborted,
           "time": time.strftime("%Y-%m-%dT%H:%M:%S")}
    path = os.path.join(JSON_DIR, "matrix_%s_%s_%s.json"
                        % (args.tag, args.group, time.strftime("%H%M%S")))
    open(path, "w", encoding="utf-8").write(json.dumps(out, ensure_ascii=False, indent=2))
    print("JSON:", path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
