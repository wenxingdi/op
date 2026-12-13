# -*- coding: utf-8 -*-
"""键鼠绑定模式矩阵探针 —— 单目标 × (mouse mode × keypad mode)。

安全性：只做 1 次 mouse move（不点击）+ 一次 Shift 按下抬起（无副作用按键），
测完把物理光标恢复到测试前的屏幕位置。目标进程每组合前检查存活。

判据：
  1. bind / move / keydown / keyup / unbind 返回值
  2. 物理光标是否移动（Win32 GetCursorPos 独立取值）——区分 normal(物理) 与 windows(消息式)
  3. 绑定态 OpGetCursorPos 返回的是屏幕坐标还是客户区坐标
  4. 目标进程存活

模式取值（BindingSession.cpp:334-377）：
  mouse  : normal / windows / dx[.dinput|.raw|.win][+...]
  keypad : normal / normal.hd / windows / dx[...]
  dx 输入对 32 位目标需要 x86 payload，x64 交付件下未验证，默认不测。

用法：
  python scripts/probes/input_mode_matrix.py --tag 蜀门登录 --hwnd 17108218 --pid 24952
  python scripts/probes/input_mode_matrix.py --tag 蜀门登录 --hwnd 17108218 --pid 24952 --with-dx
"""
from __future__ import annotations

import argparse
import ctypes
import ctypes.wintypes as wt
import hashlib
import json
import os
import time

REPO = r"D:\AutoPro\op-master\op"
DLL = os.path.join(REPO, "bin", "x64", "op_c_api_x64.dll")
OUT = os.path.join(REPO, "workbench", "input_matrix_json")

MOUSE_MODES = ["normal", "windows"]
KEYPAD_MODES = ["normal", "normal.hd", "windows"]
DX_MODES = ["dx", "dx.dinput", "dx.raw", "dx.win"]

k32 = ctypes.windll.kernel32
u32 = ctypes.windll.user32


def enable_dpi():
    try:
        u32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    except Exception:
        pass


def pid_alive(pid):
    h = k32.OpenProcess(0x1000, False, pid)
    if not h:
        return False
    c = wt.DWORD()
    ok = k32.GetExitCodeProcess(h, ctypes.byref(c))
    k32.CloseHandle(h)
    return bool(ok) and c.value == 259


def real_cursor():
    p = wt.POINT()
    u32.GetCursorPos(ctypes.byref(p))
    return p.x, p.y


class Op:
    def __init__(self):
        os.add_dll_directory(os.path.dirname(DLL))
        d = ctypes.CDLL(DLL)
        d.OpCreate.restype = ctypes.c_void_p
        d.OpDestroy.argtypes = [ctypes.c_void_p]
        d.OpSetPath.argtypes = [ctypes.c_void_p, ctypes.c_wchar_p]
        d.OpSetShowErrorMsg.argtypes = [ctypes.c_void_p, ctypes.c_int]
        d.OpGetClientSize.argtypes = [ctypes.c_void_p, ctypes.c_void_p,
                                      ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int)]
        d.OpBindWindow.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_wchar_p,
                                   ctypes.c_wchar_p, ctypes.c_wchar_p, ctypes.c_int]
        d.OpUnBindWindow.argtypes = [ctypes.c_void_p]
        d.OpIsBind.argtypes = [ctypes.c_void_p]
        d.OpGetLastError.argtypes = [ctypes.c_void_p]
        d.OpMoveTo.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int]
        d.OpKeyDown.argtypes = [ctypes.c_void_p, ctypes.c_int]
        d.OpKeyUp.argtypes = [ctypes.c_void_p, ctypes.c_int]
        d.OpGetCursorPos.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_int),
                                     ctypes.POINTER(ctypes.c_int)]
        d.OpClientToScreen.argtypes = [ctypes.c_void_p, ctypes.c_void_p,
                                       ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int)]
        self.d = d
        self.h = d.OpCreate()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tag", required=True)
    ap.add_argument("--hwnd", required=True, type=lambda s: int(s, 0))
    ap.add_argument("--pid", type=int, default=0)
    ap.add_argument("--display", default="gdi", help="固定 display 模式（gdi 对游戏已验证最快）")
    ap.add_argument("--with-dx", action="store_true", help="追加 dx 注入类输入模式（有崩目标风险）")
    args = ap.parse_args()

    enable_dpi()
    os.makedirs(OUT, exist_ok=True)
    dll_sha = hashlib.sha1(open(DLL, "rb").read()).hexdigest()[:12]

    op = Op()
    d = op.d
    d.OpSetPath(op.h, os.path.join(REPO, "workbench", "_capture_tmp"))
    d.OpSetShowErrorMsg(op.h, 3)

    cw, ch = ctypes.c_int(0), ctypes.c_int(0)
    d.OpGetClientSize(op.h, ctypes.c_void_p(args.hwnd), ctypes.byref(cw), ctypes.byref(ch))
    # 客户区 (60,60) 对应的屏幕坐标，用于判断 normal 模式是否真移物理光标
    tx, ty = ctypes.c_int(60), ctypes.c_int(60)
    d.OpClientToScreen(op.h, ctypes.c_void_p(args.hwnd), ctypes.byref(tx), ctypes.byref(ty))

    print("=" * 104)
    print("[%s] hwnd=%d pid=%s client=%dx%d display=%s target_screen=(%d,%d)"
          % (args.tag, args.hwnd, args.pid or "?", cw.value, ch.value, args.display, tx.value, ty.value))
    print("=" * 104)

    orig = real_cursor()
    print("物理光标（测试前）= (%d, %d)" % orig)

    rows = []
    combos = [(m, k) for m in MOUSE_MODES for k in KEYPAD_MODES]
    if args.with_dx:
        combos += [("dx", "dx"), ("dx.dinput", "dx.dinput"), ("dx.raw", "dx.raw"), ("dx.win", "dx.win")]

    aborted = None
    for mouse, keypad in combos:
        if args.pid and not pid_alive(args.pid):
            aborted = "目标进程已退出"
            print("!! 目标进程已退出，中止")
            break
        u32.SetCursorPos(orig[0], orig[1])
        time.sleep(0.05)
        before = real_cursor()
        row = {"mouse": mouse, "keypad": keypad, "cursor_before": before}
        b = d.OpBindWindow(op.h, ctypes.c_void_p(args.hwnd), args.display, mouse, keypad, 0)
        row["bind"] = b
        if not b:
            row["last_error"] = d.OpGetLastError(op.h)
            d.OpUnBindWindow(op.h)
            print("  mouse=%-10s keypad=%-10s bind=0  last_error=%s" % (mouse, keypad, row["last_error"]))
            rows.append(row)
            continue
        row["isbind"] = d.OpIsBind(op.h)
        # 1 像素级移动（不点击）
        row["move"] = d.OpMoveTo(op.h, 60, 60)
        time.sleep(0.08)
        row["cursor_after_move"] = real_cursor()
        cx, cy = ctypes.c_int(0), ctypes.c_int(0)
        row["op_cursor"] = (d.OpGetCursorPos(op.h, ctypes.byref(cx), ctypes.byref(cy)),
                            cx.value, cy.value)
        # 无害按键：Shift 按下/抬起
        row["kdown"] = d.OpKeyDown(op.h, 0x10)
        row["kup"] = d.OpKeyUp(op.h, 0x10)
        row["unbind"] = d.OpUnBindWindow(op.h)
        moved = row["cursor_after_move"] != before
        dx_ = abs(row["cursor_after_move"][0] - tx.value) <= 3 and abs(row["cursor_after_move"][1] - ty.value) <= 3
        print("  mouse=%-10s keypad=%-10s bind=%d move=%d 物理光标%s(到目标点=%s) opCur=%s key=%d/%d unbind=%d"
              % (mouse, keypad, b, row["move"], "移动" if moved else "不动",
                 "是" if dx_ else "否", row["op_cursor"][1:], row["kdown"], row["kup"], row["unbind"]))
        rows.append(row)

    # 恢复物理光标
    u32.SetCursorPos(orig[0], orig[1])
    op.d.OpDestroy(op.h)
    alive = pid_alive(args.pid) if args.pid else None
    print("恢复物理光标 -> (%d, %d)；目标进程存活=%s" % (orig[0], orig[1], alive))

    out = {"tag": args.tag, "hwnd": args.hwnd, "pid": args.pid, "display": args.display,
           "dll_sha1_head": dll_sha, "client": [cw.value, ch.value],
           "target_screen": [tx.value, ty.value], "orig_cursor": orig,
           "rows": rows, "aborted": aborted, "pid_alive_after": alive,
           "time": time.strftime("%Y-%m-%dT%H:%M:%S")}
    p = os.path.join(OUT, "input_%s_%s.json" % (args.tag, time.strftime("%H%M%S")))
    open(p, "w", encoding="utf-8").write(json.dumps(out, ensure_ascii=False, indent=2))
    print("JSON:", p)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
