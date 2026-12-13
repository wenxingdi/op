"""OCR 偶发空结果复现探针（跨进程）。

背景：docs/2026-12/后续提效方向与待办_20261211.md §4 记录「整图 OCR 偶尔 nchar=0 但
valid=true、boxes=8 lines=2 而非正常 8 行」，14 次跨进程观测到 1 次，而同进程连跑 12 次
0 次。也就是说**首调用**比后续调用更容易空，这条探针就是专门抓“每次新进程的首调用”。

判读两个关键量（都从 OpOcrLastProfile 取，不猜）：
  boxes —— det 阶段检出的框数。boxes 正常但 lines 塌了 ⇒ 问题在 det 后的行分组；
           boxes 本身也少 ⇒ 问题在 det 输入（预处理/放大）。
  chars —— rec 阶段成功解码的字符数。lines 正常但 chars=0 ⇒ 问题在 rec 输入裁剪或解码。

用法：
  python scripts/probes/probe_ocr_empty.py                     # 30 个新进程，各跑 1 次
  python scripts/probes/probe_ocr_empty.py -n 60 --pic <图>
  python scripts/probes/probe_ocr_empty.py --child             # 子进程模式（父进程内部用）
  python scripts/probes/probe_ocr_empty.py --same-process 30   # 对照：同进程连跑 30 次
"""
import argparse
import ctypes
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
DEFAULT_DLL = os.path.join(REPO, "build", "nmake-x64-Release", "libop", "op_c_api_x64.dll")
DEFAULT_PIC = os.path.join(REPO, "workbench", "tmp", "ocr_8lines.png")


def bind(dll_path):
    op = ctypes.WinDLL(dll_path)
    specs = [
        ("OpCreate", ctypes.c_void_p, []),
        ("OpDestroy", None, [ctypes.c_void_p]),
        ("OpSetOcrEngine", ctypes.c_int, [ctypes.c_void_p] + [ctypes.c_wchar_p] * 3),
        ("OpSetDisplayInput", ctypes.c_int, [ctypes.c_void_p, ctypes.c_wchar_p]),
        ("OpOcrWarmup", ctypes.c_int, [ctypes.c_void_p]),
        ("OpOcrEx2", ctypes.c_wchar_p, [ctypes.c_void_p] + [ctypes.c_int] * 4 + [ctypes.c_wchar_p, ctypes.c_double]),
        ("OpOcrLastProfile", ctypes.c_wchar_p, [ctypes.c_void_p]),
    ]
    for name, ret, args in specs:
        fn = getattr(op, name)
        fn.restype = ret
        fn.argtypes = args
    return op


def run_once(op, pic, w, h, warmup=True, engine_args="", prime=False):
    """一个完整 handle 生命周期：建 → 选引擎 → 设图 →（预热）→ 识别一次。"""
    handle = op.OpCreate()
    try:
        op.OpSetOcrEngine(handle, "onnx", "", engine_args)
        op.OpSetDisplayInput(handle, "pic:" + pic)
        if warmup:
            op.OpOcrWarmup(handle)
        if prime:
            # 先跑一次并丢弃：检验「坏只发生在进程内首次 rec 推理」这一假设
            op.OpOcrEx2(handle, 0, 0, w, h, "", 0.3)
        text = op.OpOcrEx2(handle, 0, 0, w, h, "", 0.3)
        # 字符串返回是共享缓冲，跨调用会被覆盖 —— 立刻拷贝
        text = text or ""
        prof = op.OpOcrLastProfile(handle) or ""
        try:
            lines = json.loads(text)
        except Exception:
            lines = []
        nchar = sum(len(ln.get("text", "")) for ln in lines)
        payload = {"lines": len(lines), "nchar": nchar, "raw_len": len(text)}
        if nchar == 0:
            # 坏样本必须留证据：区分「JSON 只有 2 个元素」与「元素存在但 text 全空」
            payload["raw_head"] = text[:600]
        if prof:
            try:
                p = json.loads(prof)
                payload.update({k: p.get(k) for k in
                                ("valid", "boxes", "lines", "chars", "det_calls", "rec_calls",
                                 "runs_failed", "upscale", "oscale")})
            except Exception:
                pass
        return payload
    finally:
        op.OpDestroy(handle)


def child_main(args):
    op = bind(args.dll)
    res = run_once(op, args.pic, args.w, args.h, warmup=not args.no_warmup,
                   engine_args=args.engine_args, prime=args.prime)
    # 引擎自身会往 stdout 打 "models loaded" 等日志，用前缀把结果行挑出来
    sys.stdout.write("RESULT:" + json.dumps(res, ensure_ascii=False) + "\n")
    sys.stdout.flush()
    return 0


def parent_main(args):
    if not os.path.isfile(args.pic):
        print("靶图不存在: %s" % args.pic)
        print("先用 PIL 生成 8 行文本图，或用 --pic 指定别的图。")
        return 2
    if not os.path.isfile(args.dll):
        print("DLL 不存在: %s" % args.dll)
        return 2

    runs = []
    if args.same_process:
        op = bind(args.dll)
        for i in range(args.n):
            res = run_once(op, args.pic, args.w, args.h, warmup=not args.no_warmup,
                   engine_args=args.engine_args, prime=args.prime)
            res["run"] = i + 1
            runs.append(res)
            print("  run %-3d lines=%-3s nchar=%-5s boxes=%-4s chars=%-5s"
                  % (i + 1, res.get("lines"), res.get("nchar"), res.get("boxes"), res.get("chars")))
    else:
        env = dict(os.environ)
        env["PYTHONIOENCODING"] = "utf-8"
        for i in range(args.n):
            cmd = [sys.executable, os.path.abspath(__file__), "--child",
                   "--dll", args.dll, "--pic", args.pic, "--w", str(args.w), "--h", str(args.h),
                   "--engine-args=" + args.engine_args]
            if args.no_warmup:
                cmd.append("--no-warmup")
            if args.prime:
                cmd.append("--prime")
            cp = subprocess.run(cmd, capture_output=True, text=True,
                                encoding="utf-8", errors="replace", env=env, timeout=300)
            line = next((ln for ln in (cp.stdout or "").splitlines() if ln.startswith("RESULT:")), None)
            if line is None:
                res = {"error": "子进程未返回结果", "exit": cp.returncode,
                       "stderr_tail": (cp.stderr or "")[-200:]}
            else:
                res = json.loads(line[len("RESULT:"):])
                # 留下引擎自报日志：坏进程若打印了不同的 tier/keys，一眼可见
                res["_log"] = (cp.stdout or "").replace(line, "").strip()
                res["_err"] = (cp.stderr or "").strip()
            res["run"] = i + 1
            runs.append(res)
            print("  proc %-3d lines=%-3s nchar=%-5s boxes=%-4s chars=%-5s raw=%-5s %s"
                  % (i + 1, res.get("lines"), res.get("nchar"), res.get("boxes"), res.get("chars"),
                     res.get("raw_len"), res.get("error", "")))

    good = [r for r in runs if not r.get("error")]
    empty = [r for r in good if r.get("nchar") == 0]
    print()
    print("=" * 78)
    print("总计 %d 次（%s），有效 %d，空结果 %d"
          % (len(runs), "同进程连跑" if args.same_process else "每进程一次", len(good), len(empty)))
    if good:
        lines_set = sorted({r.get("lines") for r in good if r.get("lines") is not None})
        boxes_set = sorted({r.get("boxes") for r in good if r.get("boxes") is not None})
        print("lines 取值集合: %s" % lines_set)
        print("boxes 取值集合: %s" % boxes_set)
    for r in empty:
        print("  ⚠ run %s: boxes=%s lines=%s chars=%s det_calls=%s rec_calls=%s runs_failed=%s"
              % (r.get("run"), r.get("boxes"), r.get("lines"), r.get("chars"),
                 r.get("det_calls"), r.get("rec_calls"), r.get("runs_failed")))
        if r.get("raw_head"):
            print("    raw: %s" % r["raw_head"])
        if r.get("_log"):
            print("    log: %s" % r["_log"].replace("\n", " | "))
        if r.get("_err"):
            print("    err: %s" % r["_err"].replace("\n", " | "))
    return 0 if not empty else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dll", default=DEFAULT_DLL)
    ap.add_argument("--pic", default=DEFAULT_PIC)
    ap.add_argument("--w", type=int, default=900)
    ap.add_argument("--h", type=int, default=312)
    ap.add_argument("-n", type=int, default=30)
    ap.add_argument("--child", action="store_true", help="子进程模式：只跑一次并打印 RESULT:")
    ap.add_argument("--same-process", action="store_true", help="对照：同一进程连跑 n 次")
    ap.add_argument("--no-warmup", action="store_true", help="跳过 OpOcrWarmup")
    ap.add_argument("--prime", action="store_true", help="先跑一次丢弃，再记录第二次（验证首次推理假设）")
    ap.add_argument("--engine-args", default="", help="传给 OpSetOcrEngine 的引擎参数，如 --threads=1")
    a = ap.parse_args()
    return child_main(a) if a.child else parent_main(a)


if __name__ == "__main__":
    sys.exit(main())
