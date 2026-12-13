#!/usr/bin/env python3
"""Prove the x64 single-DLL C API build really does OCR from an empty directory.

Unlike scripts/probes/verify_x64_onedll.py (PE structure + OpCreate/OpDestroy only,
which its own docstring says performs no OCR inference), this probe drives the DLL
in-process through ctypes from an isolated directory that contains **only a copy of
that one DLL**, and then:

  1. loads it with ctypes.WinDLL (restricted search flags), OpCreate/OpDestroy in finally,
     records DLL SHA-256/size and the isolated directory listing (must be exactly 1 file);
  2. runs ONNX OCR warmup + real recognition on workbench/dx_plugin/dict_samples/青螺山割喉者.bmp
     via OpSetOcrEngine(onnx) + OpSetDisplayInput("pic:<abs>") + OpOcrEx2,
     asserting the text really is 青螺山割喉者 and that per-character chars[] boxes exist,
     with cold (first call after warmup) and warm (second call) timings reported separately;
  3. OCRs a solid white BMP generated with struct into the isolated directory and asserts the
     text is empty -- if the engine answered blindly, this would come back non-empty;
  4. OCRs a second real image and records the raw text with asserted=false (no independent
     human truth exists for it);
  5. smokes the newer C API image-handle surface: OpLoadImageBmp / OpLoadImageMem (real export
     names, confirmed with dumpbin /exports), OpGetImageCount, OpGetImageSize, OpGetImageData,
     OpCropImage, OpGetColorFromMem, OpFindColorFromMem, OpFindPicFromMem, OpFreeImage.

Every step reports PASS/FAIL/INFO plus its key values in the JSON report; the process exits
non-zero as soon as any ASSERTED check fails. Nothing is built and op_test.exe is never run.

Examples:
    python scripts/probes/verify_x64_onedll_ocr.py
    python scripts/probes/verify_x64_onedll_ocr.py --dll build/nmake-x64-static-Release/libop/op_c_api_x64.dll \
        --json-out workbench/ondll_verify_iso_ocr.json
"""
from __future__ import annotations

import argparse
import ctypes
import hashlib
import json
import os
import shutil
import struct
import sys
import time
import traceback
from datetime import datetime, timezone
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
DEFAULT_DLL = REPO / "build" / "nmake-x64-static-Release" / "libop" / "op_c_api_x64.dll"
DEFAULT_JSON_OUT = REPO / "workbench" / "ondll_verify_iso_ocr.json"
DEFAULT_ASSET = REPO / "workbench" / "dx_plugin" / "dict_samples" / "青螺山割喉者.bmp"
DEFAULT_ASSET_SHA256 = "b35fe70decbebe279fc3dc85bff803c8edfdd3e4cbb6980ae4fe62a6b32d1618"
ASSET_SIZE = (161, 32)
SECOND_ASSET = REPO / "workbench" / "dx_plugin" / "dict_samples" / "魔化雪怪.bmp"
DICT_SAMPLES = REPO / "workbench" / "dx_plugin" / "dict_samples"
PVAL = "青螺山割喉者"

# LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32: dependencies resolve
# only beside the DLL or from System32 -- a missing sidecar fails loudly instead of being
# picked up from PATH / the build tree.
WINMODE = 0x00000100 | 0x00000800

# Anything under these roots must not be importable, so a Python-side helper of the build
# tree cannot take part in the OCR run that we claim is isolated.
BANNED_PATH_ROOTS = ("build", "bin", "libop", "bindings")


def _stdout_utf8() -> None:
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass


class Report:
    """Ordered step table plus an asserted-failure list."""

    def __init__(self) -> None:
        self.steps: list[dict] = []
        self.failures: list[str] = []
        self.checks: dict = {}

    def info(self, name: str, **values) -> None:
        self._add(name, "INFO", values)

    def recorded(self, name: str, **values) -> None:
        self._add(name, "RECORDED", values)

    def check(self, name: str, ok: bool, detail: str = "", **values) -> bool:
        if ok:
            self._add(name, "PASS", values)
        else:
            self._add(name, "FAIL", values)
            self.failures.append(f"{name}: {detail}" if detail else name)
        return bool(ok)

    def _add(self, name: str, status: str, values: dict) -> None:
        entry = {"step": name, "status": status}
        entry.update(values)
        self.steps.append(entry)
        tail = "  ".join(
            f"{k}={json.dumps(v, ensure_ascii=False)}" for k, v in values.items()
        )
        print(f"[{status:8s}] {name}" + (f"  |  {tail}" if tail else ""), flush=True)


class OpApi:
    """Minimal ctypes binding for the exact OP_CALL declarations in include/op_c_api.h."""

    def __init__(self, dll_path: Path) -> None:
        self.dll = ctypes.WinDLL(str(dll_path), winmode=WINMODE)
        self._bind()

    def _f(self, name: str, restype, argtypes):
        fn = getattr(self.dll, name)
        fn.restype = restype
        fn.argtypes = argtypes
        return fn

    def _bind(self) -> None:
        vp, i = ctypes.c_void_p, ctypes.c_int
        wstr, dbl = ctypes.c_wchar_p, ctypes.c_double
        w, h, c = ctypes.POINTER(i), ctypes.POINTER(i), ctypes.POINTER(i)
        self.OpCreate = self._f("OpCreate", vp, [])
        self.OpDestroy = self._f("OpDestroy", None, [vp])
        self.OpGetLastError = self._f("OpGetLastError", i, [vp])
        self.OpGetLastErrorString = self._f("OpGetLastErrorString", wstr, [vp])
        self.OpSetOcrEngine = self._f("OpSetOcrEngine", i, [vp, wstr, wstr, wstr])
        self.OpSetDisplayInput = self._f("OpSetDisplayInput", i, [vp, wstr])
        self.OpOcrWarmup = self._f("OpOcrWarmup", i, [vp])
        self.OpOcrEx2 = self._f("OpOcrEx2", wstr, [vp, i, i, i, i, wstr, dbl])
        self.OpLoadImageBmp = self._f("OpLoadImageBmp", wstr, [vp, vp, i])
        self.OpLoadImageMem = self._f("OpLoadImageMem", wstr, [vp, vp, i, i, i, wstr])
        self.OpFreeImage = self._f("OpFreeImage", i, [vp, wstr])
        self.OpFreeAllImages = self._f("OpFreeAllImages", i, [vp])
        self.OpGetImageCount = self._f("OpGetImageCount", i, [vp])
        self.OpGetImageSize = self._f("OpGetImageSize", i, [vp, wstr, w, h, c])
        self.OpGetImageData = self._f("OpGetImageData", i, [vp, wstr, wstr, vp, i])
        self.OpCropImage = self._f("OpCropImage", wstr, [vp, wstr, i, i, i, i])
        self.OpGetColorFromMem = self._f("OpGetColorFromMem", wstr, [vp, wstr, i, i])
        self.OpFindColorFromMem = self._f(
            "OpFindColorFromMem", i, [vp, wstr, i, i, i, i, wstr, dbl, i, w, h]
        )
        self.OpFindPicFromMem = self._f(
            "OpFindPicFromMem", i, [vp, wstr, i, i, i, i, wstr, wstr, dbl, i, w, h]
        )


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def write_solid_bmp(path: Path, width: int, height: int, bgr: tuple[int, int, int]) -> dict:
    """Write a plain 24bpp bottom-up solid-colour BMP using struct only (no Pillow)."""
    row_bytes = width * 3
    pad = (-row_bytes) % 4
    stride = row_bytes + pad
    pixels = (bytes(bgr) * width + b"\0" * pad) * height
    pixel_size = len(pixels)
    file_header = b"BM" + struct.pack("<IHHI", 54 + pixel_size, 0, 0, 54)
    info_header = struct.pack(
        "<IiiHHIIiiII", 40, width, height, 1, 24, 0, pixel_size, 2835, 2835, 0, 0
    )
    path.write_bytes(file_header + info_header + pixels)
    return {
        "path": str(path),
        "width": width,
        "height": height,
        "bpp": 24,
        "bgr": list(bgr),
        "bytes": 54 + pixel_size,
        "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
    }


def parse_ocr(raw: str | None, report: Report, label: str) -> tuple[list | None, str]:
    """Parse an OpOcrEx2 JSON payload and return (lines, concatenated text)."""
    if raw is None:
        report.check(f"{label}.returned_json", False, "OpOcrEx2 returned nullptr")
        return None, ""
    report.recorded(f"{label}.raw_json", json=raw)
    try:
        data = json.loads(raw)
    except Exception as exc:
        report.check(f"{label}.json_parses", False, f"{type(exc).__name__}: {exc}")
        return None, ""
    report.check(f"{label}.json_parses", isinstance(data, list), f"top-level type {type(data).__name__}")
    if not isinstance(data, list):
        return None, ""
    text = "".join(str(line.get("text", "")) for line in data if isinstance(line, dict))
    return data, text


def chart_summary(data: list) -> dict:
    chars = [ch for line in data if isinstance(line, dict) for ch in (line.get("chars") or [])]
    return {
        "lines": len(data),
        "text": "".join(str(line.get("text", "")) for line in data if isinstance(line, dict)),
        "char_count": len(chars),
        "line_confs": [line.get("conf") for line in data if isinstance(line, dict)],
        "char_box_ok": all(
            isinstance(ch, dict) and "ch" in ch and "conf" in ch and "x1" in ch and "x2" in ch
            for ch in chars
        ),
        "first_char": chars[0] if chars else None,
        "chars_truncated": chars[:12],
    }


def scrub_sys_path(report: Report) -> None:
    banned = [(REPO / name).resolve() for name in BANNED_PATH_ROOTS]
    kept, removed = [], []
    for entry in list(sys.path):
        try:
            resolved = Path(entry or ".").resolve()
        except OSError:
            kept.append(entry)
            continue
        if any(resolved == root or root in resolved.parents for root in banned):
            removed.append(entry)
            continue
        kept.append(entry)
    sys.path[:] = kept
    report.info("sys_path_scrubbed", removed=removed)
    leaks = [
        entry
        for entry in sys.path
        if any((REPO / name).resolve() in Path(entry or ".").resolve().parents for name in BANNED_PATH_ROOTS)
    ]
    report.check("sys_path_free_of_build_tree", not leaks, f"leaked entries: {leaks}", remaining=sys.path)


def check_ocr_environment(report: Report, dll_path: Path) -> None:
    report.check(
        "cwd_is_isolated_dir",
        Path.cwd().resolve() == dll_path.parent.resolve(),
        f"cwd={Path.cwd()} isolated={dll_path.parent}",
        cwd=str(Path.cwd()),
    )
    on_path = [p for p in os.environ.get("PATH", "").split(os.pathsep) if p]
    bad = [p for p in on_path if str(REPO / "build").lower() in p.lower() or "libop" in p.lower()]
    report.check("process_path_free_of_build_tree", not bad, f"leaked PATH entries: {bad}", path=on_path)


def ocr_pass(
    api: OpApi,
    handle: int,
    report: Report,
    label: str,
    image: Path,
    region: tuple[int, int, int, int],
    sim: float,
) -> dict:
    """SetDisplayInput(pic:) for one image and run OpOcrEx2 over a fixed region."""
    rc_display = api.OpSetDisplayInput(handle, "pic:" + str(image))
    report.check(
        f"{label}.set_display_input",
        rc_display == 1,
        f"returned {rc_display} for pic:{image}",
        rc=rc_display,
        path=str(image),
    )
    x1, y1, x2, y2 = region
    started = time.perf_counter()
    raw = api.OpOcrEx2(handle, x1, y1, x2, y2, "", sim)
    elapsed_ms = round((time.perf_counter() - started) * 1000.0, 2)
    last_error = api.OpGetLastError(handle)
    data, text = parse_ocr(raw, report, label)
    summary = chart_summary(data) if data is not None else {"lines": 0, "text": "", "char_count": 0}
    return {
        "label": label,
        "image": str(image),
        "region": list(region),
        "sim": sim,
        "json_ok": data is not None,
        "elapsed_ms": elapsed_ms,
        "last_error": last_error,
        "text": text,
        "lines": data if data is not None else [],
        "summary": summary,
    }


def run(args: argparse.Namespace) -> int:
    _stdout_utf8()
    report = Report()
    started_utc = datetime.now(timezone.utc)
    dll_src = args.dll.resolve()
    asset = args.asset.resolve()
    json_out = args.json_out.resolve()

    story: dict = {
        "probe": "scripts/probes/verify_x64_onedll_ocr.py",
        "started_utc": started_utc.strftime("%Y-%m-%dT%H:%M:%SZ"),
        "mode": "isolated single-DLL copy, in-process ctypes, no build, no op_test.exe",
        "python": sys.version,
        "python_executable": sys.executable,
        "passed": False,
        "failures": report.failures,
        "steps": report.steps,
        "checks": report.checks,
    }

    if not dll_src.is_file():
        report.check("dll_exists", False, f"missing {dll_src}", path=str(dll_src))
        return finish(report, story, json_out, args)
    report.check("dll_exists", True, path=str(dll_src))

    iso_root = args.iso_root.resolve()
    iso_dir = iso_root / f"onedll_ocr_iso_{started_utc.strftime('%Y%m%dT%H%M%SZ')}"
    iso_dir.mkdir(parents=True, exist_ok=False)
    process_temp = iso_root / f"onedll_ocr_proc_temp_{started_utc.strftime('%Y%m%dT%H%M%SZ')}"
    process_temp.mkdir(parents=True, exist_ok=True)
    story["isolated_dir"] = str(iso_dir)
    story["process_temp"] = str(process_temp)

    # Isolated runtime: cwd only holds the DLL; TEMP is redirected out of the system temp
    # (this sandbox blocks native writes to %TEMP%); PATH is System32-only.
    os.environ["TEMP"] = str(process_temp)
    os.environ["TMP"] = str(process_temp)
    windir = os.environ.get("WINDIR", r"C:\Windows")
    os.environ["PATH"] = os.pathsep.join([os.path.join(windir, "System32"), windir])
    scrub_sys_path(report)

    iso_dll = iso_dir / dll_src.name
    shutil.copy2(dll_src, iso_dll)
    report.info(
        "temp_redirected",
        TEMP=str(process_temp),
        TMP=str(process_temp),
        PATH=os.environ["PATH"],
    )

    listing = sorted(p.name for p in iso_dir.iterdir())
    story["isolated_listing"] = listing
    report.check(
        "isolated_dir_has_exactly_one_file",
        listing == [dll_src.name],
        f"isolated dir contains {listing}",
        listing=listing,
        expected=[dll_src.name],
    )

    src_sha = sha256_file(dll_src)
    iso_sha = sha256_file(iso_dll)
    story["dll"] = {
        "source": str(dll_src),
        "isolated_copy": str(iso_dll),
        "name": dll_src.name,
        "size": iso_dll.stat().st_size,
        "sha256": iso_sha,
        "source_sha256": src_sha,
        "copy_identical": src_sha == iso_sha,
    }
    report.check("dll_copy_sha256_matches_source", src_sha == iso_sha, "copy differs from source")
    report.info("dll_fingerprint", size=iso_dll.stat().st_size, sha256=iso_sha)

    os.chdir(iso_dir)

    # ---- 1. load + OpCreate/OpDestroy ----
    handle = None
    api = None
    try:
        load_started = time.perf_counter()
        api = OpApi(iso_dll)
        load_ms = round((time.perf_counter() - load_started) * 1000.0, 2)
        story["dll_load_ms"] = load_ms
        report.check("dll_loads_from_isolated_dir", True, dll=str(iso_dll), winmode=hex(WINMODE), load_ms=load_ms)

        handle = api.OpCreate()
        story["handle_created"] = bool(handle)
        if not report.check("op_create_returns_handle", bool(handle), "OpCreate returned NULL"):
            raise SystemExit(finish(report, story, json_out, args))

        check_ocr_environment(report, iso_dll)

        # ---- 2. real OCR on the paired 161x32 asset ----
        asset_sha = sha256_file(asset)
        story["asset"] = {
            "path": str(asset),
            "size": asset.stat().st_size,
            "sha256": asset_sha,
            "sha256_expected": args.asset_sha256,
        }
        report.check(
            "asset_sha256_matches_expected",
            asset_sha == args.asset_sha256.lower(),
            f"{asset_sha} != {args.asset_sha256}",
            sha256=asset_sha,
        )

        rc_engine = api.OpSetOcrEngine(handle, "onnx", "", "")
        story["ocr_engine_rc"] = rc_engine
        report.check("set_ocr_engine_onnx", rc_engine == 1, f"OpSetOcrEngine returned {rc_engine}", rc=rc_engine)

        warm_started = time.perf_counter()
        rc_warm = api.OpOcrWarmup(handle)
        warm_ms = round((time.perf_counter() - warm_started) * 1000.0, 2)
        story["ocr_warmup"] = {"rc": rc_warm, "ms": warm_ms}
        report.check("ocr_warmup_ready", rc_warm == 1, f"OpOcrWarmup returned {rc_warm}", rc=rc_warm, ms=warm_ms)

        region = (0, 0, ASSET_SIZE[0], ASSET_SIZE[1])
        cold = ocr_pass(api, handle, report, "ocr_real_cold", asset, region, args.sim)
        warm = ocr_pass(api, handle, report, "ocr_real_warm", asset, region, args.sim)
        story["ocr_real"] = {
            "cold": cold,
            "warm": warm,
            "text_identical": cold["text"] == warm["text"],
            "cold_minus_warm_ms": round(cold["elapsed_ms"] - warm["elapsed_ms"], 2),
        }

        report.check(
            "ocr_real_text_contains_expected",
            args.expected_text in cold["text"],
            f"expected {args.expected_text!r} in {cold['text']!r}",
            expected=args.expected_text,
            observed=cold["text"],
        )
        report.check(
            "ocr_real_text_exact_match",
            cold["text"] == args.expected_text,
            f"observed {cold['text']!r} != {args.expected_text!r}",
            observed=cold["text"],
        )
        report.check(
            "ocr_real_chars_present",
            cold["summary"]["char_count"] > 0,
            "no per-character chars[] entries",
            char_count=cold["summary"]["char_count"],
        )
        report.check(
            "ocr_real_char_boxes_wellformed",
            bool(cold["summary"].get("char_box_ok")),
            "chars[] entry missing ch/conf/x1/x2",
        )
        per_line = [len(line.get("chars") or []) for line in cold["lines"] if isinstance(line, dict)]
        total_chars = sum(per_line)
        report.info(
            "ocr_real_cold_vs_warm",
            cold_ms=cold["elapsed_ms"],
            warm_ms=warm["elapsed_ms"],
            delta_ms=round(cold["elapsed_ms"] - warm["elapsed_ms"], 2),
            text_identical=cold["text"] == warm["text"],
            chars_per_line=per_line,
            total_chars=total_chars,
        )
        report.check(
            "ocr_real_text_stable_across_calls",
            cold["text"] == warm["text"],
            f"cold {cold['text']!r} vs warm {warm['text']!r}",
        )

        # ---- 3. negative case: solid image must yield no text ----
        blank_info = write_solid_bmp(iso_dir / "blank_solid_24bpp.bmp", 128, 32, (0xFF, 0xFF, 0xFF))
        story["blank_image"] = blank_info
        report.info("blank_image_written", **blank_info)
        blank_region = (0, 0, blank_info["width"], blank_info["height"])
        blank = ocr_pass(
            api, handle, report, "ocr_blank_solid", Path(blank_info["path"]), blank_region, args.sim
        )
        story["ocr_blank"] = blank
        report.check(
            "ocr_blank_text_is_empty",
            blank["text"] == "",
            f"solid image produced {blank['text']!r}",
            observed=blank["text"],
        )
        report.check(
            "ocr_blank_no_chars",
            blank["summary"]["char_count"] == 0,
            f"solid image produced {blank['summary']['char_count']} chars",
        )

        # ---- 4. second real image, recorded but not asserted ----
        second = second_image(args, asset)
        story["second_image_choice"] = str(second)
        if second is None:
            report.info("second_image", note="no independent second image found; step skipped")
        else:
            second_sha = sha256_file(second)
            report.info("second_image_selected", path=str(second), sha256=second_sha)
            region2 = _bmp_size(second)
            ocr2 = ocr_pass(api, handle, report, "ocr_second_image", second, (0, 0, *region2), args.sim)
            ocr2["asserted"] = False
            ocr2["truth_note"] = (
                "No independent human truth exists for this file; the text is recorded only "
                "and nothing about its content is asserted (independence check, not accuracy)."
            )
            story["ocr_second"] = ocr2
            report.check(
                "ocr_second_image_returned_json",
                bool(ocr2["json_ok"]),
                "second image OCR did not return a parseable JSON array (content itself is not asserted)",
                asserted="false",
                text=ocr2["text"],
            )

        # ---- 5. newer C API image-handle surface ----
        image_surface(api, handle, report, story, asset)

        # ---- no sidecar appeared beside the DLL ----
        final_listing = sorted(p.name for p in iso_dir.iterdir())
        story["isolated_listing_after_ocr"] = final_listing
        expected_after = sorted([dll_src.name, "blank_solid_24bpp.bmp"])
        report.check(
            "no_sidecar_appeared_beside_dll",
            final_listing == expected_after,
            f"expected {expected_after}, got {final_listing}",
            listing=final_listing,
        )
    except SystemExit:
        raise
    except Exception as exc:  # noqa: BLE001 - the report must always be written
        report.check(
            "probe_completed_without_exception",
            False,
            f"{type(exc).__name__}: {exc}",
            traceback=traceback.format_exc(),
        )
    finally:
        if handle and api is not None:
            try:
                api.OpDestroy(handle)
                report.check("op_destroy_returned", True)
            except Exception as exc:  # noqa: BLE001
                report.check("op_destroy_returned", False, f"{type(exc).__name__}: {exc}")

    return finish(report, story, json_out, args)


def image_surface(api: OpApi, handle: int, report: Report, story: dict, asset: Path) -> None:
    """Newer C API surface: image handle registry + FromMem find/color calls."""
    story["image_surface"] = {}
    surface = story["image_surface"]

    count0 = api.OpGetImageCount(handle)
    surface["image_count_initial"] = count0
    report.info("image_count_initial", count=count0)

    bmp_bytes = asset.read_bytes()
    buffer = ctypes.create_string_buffer(bmp_bytes, len(bmp_bytes))
    started = time.perf_counter()
    loaded = api.OpLoadImageBmp(handle, ctypes.cast(buffer, ctypes.c_void_p), len(bmp_bytes))
    surface["op_load_image_bmp_ms"] = round((time.perf_counter() - started) * 1000.0, 2)
    surface["handle_from_bmp"] = loaded
    report.check(
        "op_load_image_bmp_returns_handle",
        bool(loaded) and str(loaded).startswith("img:"),
        f"OpLoadImageBmp returned {loaded!r}",
        handle=loaded,
        ms=surface["op_load_image_bmp_ms"],
    )

    count1 = api.OpGetImageCount(handle)
    surface["image_count_after_load"] = count1
    report.check(
        "image_count_incremented",
        count1 == count0 + 1,
        f"{count0} -> {count1}",
        before=count0,
        after=count1,
    )

    width, height, channels = ctypes.c_int(0), ctypes.c_int(0), ctypes.c_int(0)
    size_rc = api.OpGetImageSize(handle, loaded, ctypes.byref(width), ctypes.byref(height), ctypes.byref(channels))
    surface["image_size"] = {"rc": size_rc, "width": width.value, "height": height.value, "channels": channels.value}
    report.check(
        "op_get_image_size_matches_asset",
        size_rc == 1 and (width.value, height.value, channels.value) == (ASSET_SIZE[0], ASSET_SIZE[1], 4),
        f"rc={size_rc} size={width.value}x{height.value}x{channels.value}",
        **surface["image_size"],
    )

    capacity = ASSET_SIZE[0] * ASSET_SIZE[1] * 4
    pixel_buffer = ctypes.create_string_buffer(capacity)
    written = api.OpGetImageData(handle, loaded, "raw", ctypes.cast(pixel_buffer, ctypes.c_void_p), capacity)
    raw_pixels = pixel_buffer.raw[:written] if written > 0 else b""
    non_black = sum(1 for i in range(0, len(raw_pixels), 4) if raw_pixels[i : i + 3] != b"\0\0\0")
    surface["image_data"] = {
        "bytes": written,
        "capacity": capacity,
        "pixels": len(raw_pixels) // 4,
        "non_black_pixels": non_black,
    }
    report.check(
        "op_get_image_data_roundtrip",
        written == capacity and non_black > 0,
        f"written={written}/{capacity}, non_black={non_black}",
        **surface["image_data"],
    )

    color_rc = api.OpGetColorFromMem(handle, loaded, 5, 5)
    color_text = color_rc or ""
    story_ok = len(color_text) == 6 and all(ch in "0123456789abcdefABCDEF" for ch in color_text)
    surface["get_color_mem"] = {"at": [5, 5], "value": color_text, "ok": story_ok}
    report.check(
        "op_get_color_from_mem_hex",
        story_ok,
        f"OpGetColorFromMem returned {color_text!r}",
        value=color_text,
    )

    fx, fy = ctypes.c_int(-1), ctypes.c_int(-1)
    find_color_rc = api.OpFindColorFromMem(
        handle, loaded, 0, 0, ASSET_SIZE[0], ASSET_SIZE[1], color_text, 1.0, 0,
        ctypes.byref(fx), ctypes.byref(fy),
    )
    surface["find_color_mem"] = {
        "rc": find_color_rc,
        "x": fx.value,
        "y": fy.value,
        "color": color_text,
    }
    report.check(
        "op_find_color_from_mem_finds_pixel",
        find_color_rc == 1 and fx.value >= 0 and fy.value >= 0,
        f"rc={find_color_rc} at ({fx.value},{fy.value}) for {color_text}",
        **surface["find_color_mem"],
    )
    if find_color_rc == 1:
        cross = api.OpGetColorFromMem(handle, loaded, fx.value, fy.value)
        surface["find_color_mem"]["cross_check_color"] = cross
        report.check(
            "op_find_color_result_consistent",
            cross == color_text,
            f"{cross!r} != {color_text!r} at the reported location",
            cross_check=cross,
        )

    px, py = ctypes.c_int(-1), ctypes.c_int(-1)
    find_pic_rc = api.OpFindPicFromMem(
        handle, loaded, 0, 0, 0, 0, str(asset), "101010", 0.9, 0, ctypes.byref(px), ctypes.byref(py)
    )
    surface["find_pic_mem"] = {
        "rc": find_pic_rc,
        "x": px.value,
        "y": py.value,
        "template": str(asset),
        "semantics": "Damu index semantics: -1 = not found, >= 0 = matched template index",
    }
    report.check(
        "op_find_pic_from_mem_self_match",
        find_pic_rc >= 0,
        f"rc={find_pic_rc} (>=0 means found) at ({px.value},{py.value})",
        **surface["find_pic_mem"],
    )
    report.check(
        "op_find_pic_from_mem_coordinates",
        find_pic_rc >= 0 and px.value == 0 and py.value == 0,
        f"self-match should land at (0,0), got ({px.value},{py.value})",
        x=px.value,
        y=py.value,
    )

    cropped = api.OpCropImage(handle, loaded, 0, 0, 80, 16)
    surface["crop_handle"] = cropped
    count2 = api.OpGetImageCount(handle)
    cw, chh, cc = ctypes.c_int(0), ctypes.c_int(0), ctypes.c_int(0)
    crop_rc = 0
    if cropped:
        crop_rc = api.OpGetImageSize(handle, cropped, ctypes.byref(cw), ctypes.byref(chh), ctypes.byref(cc))
    surface["crop"] = {"handle": cropped, "rc": crop_rc, "width": cw.value, "height": chh.value, "count": count2}
    report.check(
        "op_crop_image_registers_new_handle",
        bool(cropped) and crop_rc == 1 and (cw.value, chh.value) == (80, 16) and count2 == count1 + 1,
        f"handle={cropped!r} rc={crop_rc} size={cw.value}x{chh.value} count={count2}",
        **surface["crop"],
    )

    # Raw BGRA buffer path (OpLoadImageMem) -- the "memory buffer" half of the requirement.
    raw_src = ctypes.create_string_buffer(bytes(raw_pixels), capacity)
    mem_handle = api.OpLoadImageMem(
        handle, ctypes.cast(raw_src, ctypes.c_void_p), ASSET_SIZE[0], ASSET_SIZE[1], 0, "bgra"
    )
    count3 = api.OpGetImageCount(handle)
    mw, mh, mc = ctypes.c_int(0), ctypes.c_int(0), ctypes.c_int(0)
    mem_rc = 0
    if mem_handle:
        mem_rc = api.OpGetImageSize(handle, mem_handle, ctypes.byref(mw), ctypes.byref(mh), ctypes.byref(mc))
    surface["load_image_mem"] = {
        "handle": mem_handle,
        "rc": mem_rc,
        "width": mw.value,
        "height": mh.value,
        "channels": mc.value,
        "count": count3,
    }
    report.check(
        "op_load_image_mem_from_bgra_buffer",
        bool(mem_handle)
        and mem_rc == 1
        and (mw.value, mh.value) == (ASSET_SIZE[0], ASSET_SIZE[1])
        and count3 == count2 + 1,
        f"handle={mem_handle!r} rc={mem_rc} size={mw.value}x{mh.value}x{mc.value} count={count3}",
        **surface["load_image_mem"],
    )

    free_bmp_rc = api.OpFreeImage(handle, loaded)
    free_crop_rc = api.OpFreeImage(handle, cropped) if cropped else 0
    free_mem_rc = api.OpFreeImage(handle, mem_handle) if mem_handle else 0
    count4 = api.OpGetImageCount(handle)
    surface["free"] = {
        "bmp_rc": free_bmp_rc,
        "crop_rc": free_crop_rc,
        "mem_rc": free_mem_rc,
        "count": count4,
    }
    report.check(
        "op_free_image_releases_each_handle",
        free_bmp_rc == 1 and free_crop_rc == 1 and free_mem_rc == 1 and count4 == count1 - 1,
        f"rcs={free_bmp_rc}/{free_crop_rc}/{free_mem_rc} count={count4} (expected {count1 - 1})",
        **surface["free"],
    )

    double_free = api.OpFreeImage(handle, loaded)
    surface["double_free_rc"] = double_free
    report.check(
        "op_free_image_double_free_returns_0",
        double_free == 0,
        f"second OpFreeImage returned {double_free}, expected 0 (handle no longer exists)",
        rc=double_free,
    )


def _bmp_size(path: Path) -> tuple[int, int]:
    header = path.read_bytes()[:54]
    width, height = struct.unpack_from("<ii", header, 18)
    return width, abs(height)


def second_image(args: argparse.Namespace, first: Path) -> Path | None:
    if args.second_image:
        candidate = args.second_image.resolve()
        return candidate if candidate.is_file() else None
    if SECOND_ASSET.is_file():
        return SECOND_ASSET
    if DICT_SAMPLES.is_dir():
        for candidate in sorted(DICT_SAMPLES.glob("*.bmp")):
            if candidate.resolve() != first.resolve():
                return candidate
    return None


def finish(report: Report, story: dict, json_out: Path, args: argparse.Namespace) -> int:
    story["passed"] = not report.failures
    story["step_counts"] = {
        status: sum(1 for step in report.steps if step["status"] == status)
        for status in ("PASS", "FAIL", "INFO", "RECORDED")
    }
    story["finished_utc"] = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    rendered = json.dumps(story, ensure_ascii=False, indent=2)
    json_out.parent.mkdir(parents=True, exist_ok=True)
    json_out.write_text(rendered + "\n", encoding="utf-8")
    print()
    print(f"report: {json_out}")
    print(f"steps : {story['step_counts']}")
    print(f"passed: {story['passed']}")
    if report.failures:
        for failure in report.failures:
            print(f"FAILED CHECK: {failure}")
    if getattr(args, "cleanup", False) and story.get("isolated_dir"):
        shutil.rmtree(story["isolated_dir"], ignore_errors=True)
        print(f"removed isolated dir {story['isolated_dir']}")
    return 0 if story["passed"] else 1


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("--dll", type=Path, default=DEFAULT_DLL,
                        help="x64 single-DLL C API build to verify (default: %(default)s)")
    parser.add_argument("--asset", type=Path, default=DEFAULT_ASSET,
                        help="paired 161x32 real OCR sample (default: %(default)s)")
    parser.add_argument("--asset-sha256", default=DEFAULT_ASSET_SHA256,
                        help="expected SHA-256 of --asset (default: the recorded pairing hash)")
    parser.add_argument("--expected-text", default=PVAL,
                        help="text the real OCR sample must contain (default: %(default)s)")
    parser.add_argument("--second-image", type=Path, default=None,
                        help="second real image, recorded without assertions (default: auto-pick)")
    parser.add_argument("--sim", type=float, default=0.3, help="OCR similarity passed to OpOcrEx2 (default 0.3)")
    parser.add_argument("--iso-root", type=Path, default=REPO / "workbench" / "tmp",
                        help="parent for the fresh isolated directory (default: workbench/tmp)")
    parser.add_argument("--json-out", type=Path, default=DEFAULT_JSON_OUT,
                        help="JSON report path (default: %(default)s)")
    parser.add_argument("--cleanup", action="store_true",
                        help="delete the isolated directory after writing the report")
    parser.add_argument("--print-report", action="store_true",
                        help="print the whole JSON report to stdout at the end")
    args = parser.parse_args(argv)
    code = run(args)
    if args.print_report:
        print((args.json_out.resolve()).read_text(encoding="utf-8"))
    return code


if __name__ == "__main__":
    sys.exit(main())
