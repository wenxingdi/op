"""批次 D-2a 探针：Python 侧图像句柄 + numpy 零拷贝桥（to_numpy / from_numpy）。

用法（必须用真 Python，本机 `python` 是 Store 占位）：
    "D:/Program Files/Python312/python.exe" onedll/scripts/probes/py_cv_handle_smoke.py

覆盖：imread 进池、零拷贝可写视图、from_numpy 往返、float32/单通道口径、
句柄托管自动释放、陈旧/重复释放返回 False、以及 5 条**反向断言**（非法入参必须失败）。
全部判定直接打印 PASS/FAIL，任何一条 FAIL 退出码为 1。
"""

from __future__ import annotations

import gc
import sys
from pathlib import Path

import numpy as np

REPO = Path(r"D:\AutoPro\op-master\onedll")
DLL_DIR = REPO / "build" / "nmake-x64-Release" / "libop"
BMP = REPO / "tests" / "testdata" / "yolo_task_input_320x160.bmp"
sys.path.insert(0, str(REPO / "bindings" / "python"))

from op import Op  # noqa: E402

RESULTS: list[tuple[str, bool, str]] = []

BREAK = ""
for _arg in sys.argv[1:]:
    if _arg.startswith("--break="):
        BREAK = _arg.split("=", 1)[1]


def check(name: str, cond: object, detail: str = "") -> bool:
    ok = bool(cond)
    RESULTS.append((name, ok, detail))
    print(f"{'PASS' if ok else 'FAIL'} {name}" + (f" | {detail}" if detail else ""))
    return ok


def find_guard(obj: object):
    """沿 numpy 的 base 链找托管令牌（to_numpy 挂在承载像素的 ctypes 数组上）。"""
    seen = 0
    cur = obj
    while cur is not None and seen < 10:
        guard = getattr(cur, "_op_cv_guard", None)
        if guard is not None:
            return guard
        cur = getattr(cur, "base", None)
        if isinstance(cur, memoryview):
            cur = cur.obj
        seen += 1
    return None


def handle_ops(op: Op) -> None:
    """批次 D-2b：14 个句柄化运算的 Python 侧端到端（含反向断言）。"""
    print("\n==== 句柄化运算（cv_*_h）====")
    gray = np.full((6, 8, 3), 100, dtype=np.uint8)
    hg = op.from_numpy(gray)
    h_gray = op.cv_gray_h(hg)
    check("cv_gray_h 输出单通道", op.cv_info(h_gray) == (8, 6, 1, 0), f"info={op.cv_info(h_gray)}")
    check("cv_gray_h 灰阶值正确(100)", int(op.to_numpy(h_gray)[3, 3]) == 100)

    ramp = np.zeros((8, 8), dtype=np.uint8)
    ramp[:, :4] = 255
    hr = op.from_numpy(ramp)
    h_th = op.cv_threshold_h(hr, 127, 255, 0)
    th = op.to_numpy(h_th)
    check("cv_threshold_h 二值正确", int(th[0, 0]) == 255 and int(th[0, 7]) == 0, f"{int(th[0,0])}/{int(th[0,7])}")
    h_rs = op.cv_resize_h(hg, 16, 12, 0)
    check("cv_resize_h 尺寸", op.cv_info(h_rs) == (16, 12, 3, 0), f"info={op.cv_info(h_rs)}")
    h_cv = op.cv_cvt_color_h(hg, 6)  # COLOR_BGR2GRAY
    check("cv_cvt_color_h BGR2GRAY", op.cv_info(h_cv) == (8, 6, 1, 0), f"info={op.cv_info(h_cv)}")

    rgb = np.zeros((2, 2, 3), dtype=np.uint8)
    rgb[:, :, 0] = 10
    rgb[:, :, 1] = 20
    rgb[:, :, 2] = 30
    h_rgb = op.from_numpy(rgb)
    parts = op.cv_split_h(h_rgb)
    check("cv_split_h 拆出 3 路", len(parts) == 3, f"n={len(parts)}")
    vals = [int(op.to_numpy(p)[0, 0]) for p in parts]
    check("cv_split_h 每路值正确", vals == [10, 20, 30], f"vals={vals}")
    merged = op.cv_merge_h(parts)
    check("cv_merge_h 往返一致", np.array_equal(op.to_numpy(merged), rgb))

    a = op.from_numpy(np.full((2, 2), 0xF0, dtype=np.uint8))
    b = op.from_numpy(np.full((2, 2), 0x0F, dtype=np.uint8))
    check("cv_bitwise_h and", int(op.to_numpy(op.cv_bitwise_h(a, b, 0))[0, 0]) == 0x00)
    check("cv_bitwise_h or", int(op.to_numpy(op.cv_bitwise_h(a, b, 1))[0, 0]) == 0xFF)
    check("cv_bitwise_h not", int(op.to_numpy(op.cv_bitwise_h(a, 0, 3))[0, 0]) == 0x0F)

    grad = np.tile(np.arange(16, dtype=np.uint8), (16, 1))
    h_ad = op.cv_adaptive_threshold_h(op.from_numpy(grad), 255, 0, 0, 3, 0.0)
    check("cv_adaptive_threshold_h 出图", op.cv_info(h_ad) == (16, 16, 1, 0), f"info={op.cv_info(h_ad)}")
    check("cv_adaptive_threshold_h 偶数 block 必须失败", op.cv_adaptive_threshold_h(op.from_numpy(grad), 255, 0, 0, 2, 0) == 0)

    dot = np.full((5, 5), 255, dtype=np.uint8)
    dot[2, 2] = 0
    h_dt = op.cv_distance_transform_h(op.from_numpy(dot), 2, 3)
    dt = op.to_numpy(h_dt)
    check("cv_distance_transform_h 中心为 0 且邻域 >0", float(dt[2, 2]) == 0.0 and float(dt[2, 1]) > 0.9, f"{dt[2,2]}/{dt[2,1]:.3f}")

    blank = np.zeros((4, 4, 3), dtype=np.uint8)
    h_ff = op.from_numpy(blank)
    ok_ff = op.cv_flood_fill_h(h_ff, 0, 0, 0xFF0000)
    filled = op.to_numpy(h_ff)
    check("cv_flood_fill_h 就地填充成功", ok_ff is True)
    check("cv_flood_fill_h RGB→BGR 正确", tuple(int(v) for v in filled[3, 3]) == (0, 0, 255), f"{tuple(int(v) for v in filled[3,3])}")

    mm = op.cv_min_max_loc_h(op.from_numpy(grad))
    check("cv_min_max_loc_h 最值与坐标", mm is not None and mm[0] == 0 and mm[1] == 15 and mm[4] == 15, f"{mm}")

    canvas = op.from_numpy(np.zeros((8, 8, 3), dtype=np.uint8))
    check("cv_draw_h rect 成功", op.cv_draw_h(canvas, "rect=1,1,5,5", 0xFF0000, 1) is True)
    px = tuple(int(v) for v in op.to_numpy(canvas)[1, 1])
    check("cv_draw_h 画到了 (1,1)", px != (0, 0, 0), f"px={px}")
    check("cv_draw_h 坏 spec 必须失败", op.cv_draw_h(canvas, "rect=坏", 0xFFFFFF, 1) is False)

    tmp = REPO / "workbench" / "tmp"
    tmp.mkdir(parents=True, exist_ok=True)
    out_bmp = tmp / "cv_handle_roundtrip.bmp"
    check("cv_imwrite_h 落盘", op.cv_imwrite_h(hg, out_bmp) is True, str(out_bmp))
    check("cv_imwrite_h 文件真的写出来了", out_bmp.is_file() and out_bmp.stat().st_size > 0, f"size={out_bmp.stat().st_size if out_bmp.is_file() else -1}")
    back_h = op.cv_imread(out_bmp)
    check("落盘→imread 逐像素一致", np.array_equal(op.to_numpy(back_h), gray))
    h_dec = op.cv_imdecode_h(out_bmp.read_bytes())
    check("cv_imdecode_h 内存解码一致", np.array_equal(op.to_numpy(h_dec), gray))
    check("cv_imdecode_h 坏字节必须失败", op.cv_imdecode_h(b"not an image") == 0)

    # 反向断言：非法句柄/非法参数一律失败
    check("cv_gray_h(0) 失败", op.cv_gray_h(0) == 0)
    check("cv_threshold_h 多通道必须失败", op.cv_threshold_h(hg, 127, 255, 0) == 0)
    check("cv_split_h(0) 返回空", op.cv_split_h(0) == [])
    check("cv_merge_h([]) 失败", op.cv_merge_h([]) == 0)
    check("cv_flood_fill_h 越界种子必须失败", op.cv_flood_fill_h(op.from_numpy(blank), 99, 99, 0xFFFFFF) is False)
    check("cv_min_max_loc_h 多通道必须失败", op.cv_min_max_loc_h(hg) is None)

    for hh in [hg, h_gray, hr, h_th, h_rs, h_cv, h_rgb, merged, a, b, h_ad, h_dt, h_ff, canvas, back_h, h_dec]:
        op.cv_release(hh)
    for p in parts:
        op.cv_release(p)


def main() -> int:
    op = Op(dll_dir=DLL_DIR)
    print(f"DLL dir = {DLL_DIR}")
    print(f"图片     = {BMP} (存在={BMP.is_file()})")

    # 反证模式：故意把实现改坏，确认对应断言真的会变红（不是恒真断言）。
    if BREAK == "copy":
        _orig = op.to_numpy

        def _copying(source, flags=0, copy=False):
            return _orig(source, flags, copy=True)

        op.to_numpy = _copying
        print("[反证模式 copy] to_numpy 强制拷贝 —— 期望「改视图即改池内图」变红")
    elif BREAK == "leak":
        op.cv_release = lambda img: True  # 假装释放成功，其实什么都没做
        print("[反证模式 leak] cv_release 变空转 —— 期望「数组回收后句柄自动释放」变红")

    # ---- 1. imread 进池 ----
    h = op.cv_imread(BMP)
    check("imread 返回有效句柄", h > 0, f"h={h}")
    info = op.cv_info(h)
    check(
        "cv_info 尺寸/通道与文件一致",
        info == (320, 160, 3, 0),
        f"info={info}（期望 (320,160,3,0)）",
    )

    # ---- 2. to_numpy 零拷贝 + 可写视图 ----
    arr = op.to_numpy(h)
    check("to_numpy 形状", arr.shape == (160, 320, 3), f"shape={arr.shape}")
    check("to_numpy dtype", arr.dtype == np.uint8, f"dtype={arr.dtype}")
    check("to_numpy 可写（零拷贝视图）", arr.flags.writeable)
    probe = (7, 9)
    before = tuple(int(v) for v in arr[probe])
    arr[probe] = (1, 2, 3)
    again = op.to_numpy(h)
    check(
        "改视图即改池内图（真零拷贝）",
        tuple(int(v) for v in again[probe]) == (1, 2, 3),
        f"{probe}: 原={before} 改后={tuple(int(v) for v in again[probe])}",
    )
    del again
    check(
        "视图地址与池内裸指针一致（不是拷贝）",
        arr.ctypes.data == op.cv_data_ptr(h),
        f"view={hex(arr.ctypes.data)} dll={hex(op.cv_data_ptr(h))}",
    )
    check("cv_data_ptr 非空", op.cv_data_ptr(h) > 0, hex(op.cv_data_ptr(h)))
    del arr

    # ---- 3. from_numpy → 句柄 → 回读逐像素一致 ----
    src = np.zeros((6, 8, 3), dtype=np.uint8)
    src[:, :, 0] = 10  # B
    src[:, :, 1] = 20  # G
    src[:, :, 2] = 30  # R
    src[2, 3] = (0, 0, 255)
    h2 = op.from_numpy(src)
    check("from_numpy 返回有效句柄", h2 > 0, f"h2={h2}")
    check("from_numpy 尺寸/通道", op.cv_info(h2) == (8, 6, 3, 0), f"info={op.cv_info(h2)}")
    back = op.to_numpy(h2)
    check("from_numpy → to_numpy 逐像素一致", np.array_equal(back, src))
    back[2, 3] = (9, 9, 9)
    check("句柄内是深拷贝（改原数组不影响池）", tuple(int(v) for v in op.to_numpy(h2)[2, 3]) == (9, 9, 9))
    src[0, 0] = (77, 77, 77)
    check("改原数组不影响池内图", tuple(int(v) for v in op.to_numpy(h2)[0, 0]) == (10, 20, 30))
    del back

    # ---- 4. float32 单通道口径 ----
    f = np.linspace(0.0, 1.0, 12, dtype=np.float32).reshape(3, 4)
    h3 = op.from_numpy(f)
    check("float32 单通道 info", op.cv_info(h3) == (4, 3, 1, 2), f"info={op.cv_info(h3)}")
    fback = op.to_numpy(h3)
    check("float32 单通道 2 维形状", fback.shape == (3, 4), f"shape={fback.shape}")
    check("float32 值往返一致", np.allclose(fback, f), f"maxdiff={np.abs(fback - f).max()}")

    # ---- 5. 托管释放：数组回收 → 句柄自动失效 ----
    owned = op.to_numpy(BMP)
    guard = find_guard(owned)
    check("to_numpy(路径) 挂了托管令牌", guard is not None, f"guard={guard}")
    gh = guard.handle if guard is not None else 0
    check("托管句柄此刻有效", op.cv_info(gh) is not None, f"handle={gh}")
    del owned
    del guard
    gc.collect()
    check("数组回收后句柄自动释放", op.cv_info(gh) is None, f"handle={gh}")

    # ---- 6. 重复释放 / 陈旧句柄 ----
    check("首次 release 成功", op.cv_release(h3) is True)
    check("重复 release 返回 False", op.cv_release(h3) is False)
    check("陈旧句柄 cv_info 为 None", op.cv_info(h3) is None)

    # ---- 7. 反向断言：非法入参必须失败（不是静默成功） ----
    check("cv_info(0) 为 None", op.cv_info(0) is None)
    check("cv_info(巨大值) 为 None", op.cv_info(999999) is None)
    try:
        op.from_numpy(np.zeros((4, 4), dtype=np.int8))
        check("from_numpy 拒绝 int8", False, "竟然没抛异常")
    except TypeError as exc:
        check("from_numpy 拒绝 int8", True, str(exc))
    try:
        op.from_numpy(np.zeros((2, 2, 2, 2), dtype=np.uint8))
        check("from_numpy 拒绝 4 维", False, "竟然没抛异常")
    except ValueError as exc:
        check("from_numpy 拒绝 4 维", True, str(exc))
    try:
        op.to_numpy(REPO / "workbench" / "不存在的图.png")
        check("to_numpy 不存在的文件抛错", False, "竟然没抛异常")
    except RuntimeError as exc:
        check("to_numpy 不存在的文件抛错", True, str(exc))
    check(
        "cv_from_buffer 拒绝 channels=2",
        op.cv_from_buffer(np.zeros((4, 4, 2), dtype=np.uint8), 4, 4, 2, 0) == 0,
    )

    handle_ops(op)

    # ---- 收尾 ----
    for hh in (h, h2):
        op.cv_release(hh)
    check("清理后原句柄失效", op.cv_info(h) is None and op.cv_info(h2) is None)

    failed = [n for n, ok, _ in RESULTS if not ok]
    print()
    print(f"总用例 {len(RESULTS)}，PASS {len(RESULTS) - len(failed)}，FAIL {len(failed)}")
    if failed:
        print("FAIL 列表：" + "; ".join(failed))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
