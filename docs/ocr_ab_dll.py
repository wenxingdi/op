# -*- coding: utf-8 -*-
"""op-master(FP32+shared ORT) vs op-onedll(FP16+static ORT) DLL 级 OCR A/B。

逐图跑 ocr_auto_from_file，对比识别文本与耗时。
用法: python ocr_ab_dll.py [--only onedll|master]
输出: D:\\AutoPro\\op-onedll\\docs\\ocr_ab_dll_<ts>.json / .md
"""
import argparse
import ctypes
import json
import sys
import time
from pathlib import Path

DICT_DIR = Path(r"D:\GMPLUG\DmTools\Dict")
OUT = Path(r"D:\AutoPro\op-onedll\docs")

DLLS = {
    "master": Path(r"D:\AutoPro\op-master\op\build\nmake-x64-Release\libop"),
    "onedll": Path(r"D:\AutoPro\op-onedll\src\build\nmake-x64-Release\libop"),
}


def load_op(dll_dir):
    sys.path.insert(0, r"D:\AutoPro\op-onedll\src\bindings\python")
    for m in list(sys.modules):
        if m == "op" or m.startswith("op."):
            del sys.modules[m]
    import importlib
    import op as op_mod
    importlib.reload(op_mod)
    o = op_mod.Op(dll_dir=str(dll_dir), raise_on_error=False)
    o.set_show_error_msg(2)
    return o


def bench(tag, images):
    dll_dir = DLLS[tag]
    if not (dll_dir / "op_c_api_x64.dll").exists():
        print("[%s] 缺 DLL: %s" % (tag, dll_dir))
        return None
    op = load_op(dll_dir)
    print("[%s] dll=%s" % (tag, op.dll_path))
    rows = []
    for img in images:
        t0 = time.perf_counter()
        txt = op.ocr_auto_from_file(str(img), 0.8)
        dt = (time.perf_counter() - t0) * 1000.0
        rows.append({"img": img.name, "text": txt or "", "ms": round(dt, 1)})
        print("  %-32s %7.1fms  %r" % (img.name, dt, (txt or "")[:40]))
    try:
        op.close()
    except Exception:
        pass
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="")
    a = ap.parse_args()

    try:
        ctypes.windll.user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    except Exception:
        pass

    images = sorted(DICT_DIR.glob("*.bmp"))
    ts = time.strftime("%Y%m%d_%H%M%S")
    result = {"ts": ts, "engines": {}}
    tags = [a.only] if a.only else ["master", "onedll"]
    for tag in tags:
        rows = bench(tag, images)
        if rows:
            result["engines"][tag] = rows

    (OUT / ("ocr_ab_dll_%s.json" % ts)).write_text(
        json.dumps(result, ensure_ascii=False, indent=1), encoding="utf-8")

    if len(result["engines"]) == 2:
        m = {r["img"]: r for r in result["engines"]["master"]}
        o = {r["img"]: r for r in result["engines"]["onedll"]}
        same = sum(1 for k in m if m[k]["text"] == o.get(k, {}).get("text"))
        tm = sum(r["ms"] for r in result["engines"]["master"])
        to = sum(r["ms"] for r in result["engines"]["onedll"])
        lines = [
            "# DLL 级 OCR A/B（%s）" % ts, "",
            "- master = op-master build/nmake-x64-Release（FP32 模型 + shared ORT）",
            "- onedll = op-onedll worktree（FP16 模型 + static ORT）", "",
            "| 指标 | master | onedll |", "|---|---|---|",
            "| 总耗时 ms | %.0f | %.0f |" % (tm, to),
            "| 逐字一致图数 | %d/%d |  |" % (same, len(m)), "",
            "## 逐图对比", "",
            "| 图 | master 文本 | onedll 文本 | 一致 | master ms | onedll ms |", "|---|---|---|---|---|---|",
        ]
        for k in m:
            t1, t2 = m[k]["text"], o.get(k, {}).get("text", "")
            lines.append("| %s | %s | %s | %s | %.0f | %.0f |" % (
                k, t1[:30].replace("|", "\\|"), t2[:30].replace("|", "\\|"),
                "✓" if t1 == t2 else "✗", m[k]["ms"], o.get(k, {}).get("ms", 0)))
        (OUT / ("ocr_ab_dll_%s.md" % ts)).write_text("\n".join(lines), encoding="utf-8")
        print("一致 %d/%d  耗时 master=%.0fms onedll=%.0fms" % (same, len(m), tm, to))
        print("报告: %s" % (OUT / ("ocr_ab_dll_%s.md" % ts)))


if __name__ == "__main__":
    sys.exit(main())
