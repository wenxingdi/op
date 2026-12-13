"""Real Shumen BMP A/B benchmark for x64 C-API DLLs.

Each DLL is loaded in a fresh child process so same-named runtime DLLs cannot
collide. Correctness is checked for both DLLs before any timed call is made.

For a same-frame crop workload, --manifest accepts schema 1 JSON with
workload="same_frame_crop_derived", an explicit complete expected_raw_output
(index,x,y triples separated by '|', in template-index order), and templates
entries containing ordered index, path, and crop-origin x/y fields. The script
verifies each template equals that source crop and occurs exactly once in the
source pixels. Similarity is fixed at 0.9. This workload is not independent
generalization evidence.
"""
from __future__ import annotations

import argparse
import ctypes as C
from datetime import datetime, timezone
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import statistics
import struct
import subprocess
import sys
import tempfile
import time
import traceback


class ProbeError(RuntimeError):
    pass


SIMILARITY = 0.9


def require(condition: bool, message: str) -> None:
    if not condition:
        raise ProbeError(message)


def json_text(value: object) -> str:
    return json.dumps(value, indent=2, ensure_ascii=False) + chr(10)


def write_json(path: Path, value: object) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json_text(value), encoding="utf-8")


def file_record(path: Path) -> dict:
    path = path.resolve(strict=True)
    require(path.is_file(), f"not a file: {path}")
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return {"path": str(path), "size": path.stat().st_size, "sha256": digest.hexdigest()}


def bmp_dimensions(path: Path) -> dict:
    """Read BMP dimensions from its header without image-library dependencies."""
    with path.open("rb") as stream:
        header = stream.read(64)
    require(len(header) >= 26 and header[:2] == b"BM", f"{path}: invalid or truncated BMP")
    dib_size = struct.unpack_from("<I", header, 14)[0]
    if dib_size == 12:  # OS/2 BITMAPCOREHEADER
        require(len(header) >= 26, f"{path}: truncated BITMAPCOREHEADER")
        width, height = struct.unpack_from("<HH", header, 18)
    elif dib_size >= 40:  # Windows BITMAPINFOHEADER and later
        require(len(header) >= 26, f"{path}: truncated BITMAPINFOHEADER")
        width, signed_height = struct.unpack_from("<ii", header, 18)
        height = abs(signed_height)
    else:
        raise ProbeError(f"{path}: unsupported BMP DIB header size {dib_size}")
    require(width > 0 and height > 0, f"{path}: invalid BMP dimensions {width}x{height}")
    return {"width": width, "height": height}


def decode_bmp_rgb(path: Path) -> tuple[int, int, list[bytes]]:
    """Decode uncompressed 24/32-bit BMP pixels to top-down packed RGB rows."""
    data = path.read_bytes()
    require(len(data) >= 54 and data[:2] == b"BM", f"{path}: invalid or truncated BMP")
    pixel_offset = struct.unpack_from("<I", data, 10)[0]
    dib_size = struct.unpack_from("<I", data, 14)[0]
    require(dib_size >= 40 and len(data) >= 14 + dib_size,
            f"{path}: crop verification requires BITMAPINFOHEADER or later")
    width, signed_height = struct.unpack_from("<ii", data, 18)
    planes, bits_per_pixel, compression = struct.unpack_from("<HHI", data, 26)
    require(planes == 1 and bits_per_pixel in (24, 32) and compression == 0,
            f"{path}: crop verification requires uncompressed 24/32-bit BMP")
    height = abs(signed_height)
    require(width > 0 and height > 0, f"{path}: invalid BMP dimensions {width}x{height}")
    bytes_per_pixel = bits_per_pixel // 8
    stride = ((width * bits_per_pixel + 31) // 32) * 4
    require(pixel_offset + stride * height <= len(data), f"{path}: truncated BMP pixel data")

    rows = []
    for y in range(height):
        stored_y = y if signed_height < 0 else height - 1 - y
        start = pixel_offset + stored_y * stride
        native = data[start:start + width * bytes_per_pixel]
        rgb = bytearray(width * 3)
        for x in range(width):
            source_offset = x * bytes_per_pixel
            target_offset = x * 3
            rgb[target_offset:target_offset + 3] = bytes((
                native[source_offset + 2], native[source_offset + 1], native[source_offset],
            ))
        rows.append(bytes(rgb))
    return width, height, rows


def parse_raw_triples(raw: str, label: str) -> list[tuple[int, int, int]]:
    require(isinstance(raw, str) and raw != "", f"{label} must be a nonempty raw output")
    triples = []
    for entry in raw.split("|"):
        fields = entry.split(",")
        require(len(fields) == 3, f"{label} must use index,x,y triples separated by '|'")
        try:
            index, x, y = (int(field) for field in fields)
        except ValueError as exc:
            raise ProbeError(f"{label} contains a non-integer triple: {entry!r}") from exc
        require(index >= 0 and x >= 0 and y >= 0, f"{label} contains a negative index or coordinate")
        triples.append((index, x, y))
    require(len(set(triples)) == len(triples), f"{label} contains duplicate triples")
    return triples


def load_crop_manifest(path: Path) -> dict:
    manifest_path = path.resolve(strict=True)
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    require(isinstance(manifest, dict), "template manifest must be a JSON object")
    require(type(manifest.get("schema")) is int and manifest["schema"] == 1,
            "template manifest schema must be integer 1")
    require(manifest.get("workload") == "same_frame_crop_derived",
            "template manifest workload must be same_frame_crop_derived")
    templates = manifest.get("templates")
    require(isinstance(templates, list) and len(templates) >= 2,
            "same-frame crop manifest must contain at least two templates")
    expected_raw = manifest.get("expected_raw_output")
    expected_triples = parse_raw_triples(expected_raw, "manifest expected_raw_output")

    normalized = []
    expected_locations = []
    for position, item in enumerate(templates):
        require(isinstance(item, dict), f"manifest template {position} must be an object")
        require(type(item.get("index")) is int and item["index"] == position,
                f"manifest template {position} index/order")
        require(isinstance(item.get("path"), str) and item["path"],
                f"manifest template {position} needs a path")
        resolved = Path(item["path"])
        if not resolved.is_absolute():
            resolved = manifest_path.parent / resolved
        resolved = resolved.resolve(strict=True)
        require("|" not in str(resolved), "template paths cannot contain '|' because it separates templates")
        x, y = item.get("x"), item.get("y")
        require(type(x) is int and type(y) is int and x >= 0 and y >= 0,
                f"manifest template {position} needs nonnegative integer x/y coordinates")
        normalized.append({"index": position, "path": str(resolved), "x": x, "y": y})
        expected_locations.append((position, x, y))

    require(len(expected_triples) == len(normalized),
            "manifest expected_raw_output must contain exactly one result per template")
    equal(expected_triples, expected_locations,
          "manifest complete oracle order/index/locations")
    return {"path": str(manifest_path), "manifest": manifest,
            "expected_raw_output": expected_raw, "templates": normalized}


def verify_crop_manifest(source_path: Path, template_specs: list[dict]) -> list[dict]:
    source_width, source_height, source_rows = decode_bmp_rgb(source_path)
    verified = []
    seen_signatures = set()
    seen_locations = set()
    for spec in template_specs:
        template_path = Path(spec["path"])
        width, height, template_rows = decode_bmp_rgb(template_path)
        x, y = spec["x"], spec["y"]
        require(x + width <= source_width and y + height <= source_height,
                f"template {spec['index']} crop rectangle exceeds source BMP")
        source_crop = [row[x * 3:(x + width) * 3]
                       for row in source_rows[y:y + height]]
        equal(source_crop, template_rows,
              f"template {spec['index']} RGB pixels equal declared source crop")

        exact_locations = []
        first_row = template_rows[0]
        for source_y in range(source_height - height + 1):
            source_row = source_rows[source_y]
            search_from = 0
            while True:
                found = source_row.find(first_row, search_from)
                if found < 0:
                    break
                if found % 3 == 0:
                    source_x = found // 3
                    if all(source_rows[source_y + row_index][found:found + len(template_rows[row_index])]
                           == template_rows[row_index]
                           for row_index in range(1, height)):
                        exact_locations.append((source_x, source_y))
                        if len(exact_locations) > 1:
                            break
                search_from = found + 1
            if len(exact_locations) > 1:
                break
        equal(exact_locations, [(x, y)],
              f"template {spec['index']} unique exact source location")
        signature = (width, height, tuple(template_rows))
        require(signature not in seen_signatures,
                f"template {spec['index']} duplicates an earlier crop")
        require((x, y) not in seen_locations,
                f"template {spec['index']} repeats an earlier crop location")
        seen_signatures.add(signature)
        seen_locations.add((x, y))
        verified.append({"index": spec["index"], "path": str(template_path),
                         "x": x, "y": y, "width": width, "height": height,
                         "exact_source_occurrences": 1})
    return verified


def known_single_fixture_expected(source_path: Path, template_paths: list[Path]) -> str | None:
    fixture_dir = Path(__file__).resolve().parents[2] / "workbench" / "probes" / "shumen_fulltest_20260928"
    if (len(template_paths) == 1
            and source_path.resolve() == (fixture_dir / "capture_full.bmp").resolve()
            and template_paths[0].resolve() == (fixture_dir / "tpl_patch.bmp").resolve()):
        return "0,640,354"
    return None


def input_record(path: Path) -> dict:
    record = file_record(path)
    record["bmp_dimensions"] = bmp_dimensions(Path(record["path"]))
    return record


def validate_file_snapshot(expected: dict, label: str = "input") -> None:
    path = Path(expected["path"])
    current = file_record(path)
    equal(current, {key: expected[key] for key in ("path", "size", "sha256")},
          f"{label} changed during benchmark: {path}")


def validate_input_snapshot(expected: dict) -> None:
    path = Path(expected["path"])
    validate_file_snapshot(expected)
    equal(bmp_dimensions(path), expected["bmp_dimensions"], f"BMP dimensions changed: {path}")


def equal(actual: object, expected: object, label: str) -> None:
    if actual != expected:
        raise ProbeError(f"{label}: expected {expected!r}, got {actual!r}")


class Session:
    """One DLL/API instance; its DLL search directory stays alive until close."""

    def __init__(self, dll_path: Path, source_path: Path) -> None:
        require(os.name == "nt" and C.sizeof(C.c_void_p) == 8,
                "64-bit Windows Python is required")
        self.directory = None
        self.handle = None
        self.images: list[str] = []
        self.source_buffer = None
        self.lib = None
        self.destroy = None
        self.free = None
        try:
            self.directory = os.add_dll_directory(str(dll_path.parent))
            self.lib = C.WinDLL(str(dll_path), winmode=0x1100)
            pointer, integer, wide = C.c_void_p, C.c_int, C.c_wchar_p

            def bind(name: str, result, *arguments):
                function = getattr(self.lib, name)
                function.restype = result
                function.argtypes = list(arguments)
                return function

            self.destroy = bind("OpDestroy", None, pointer)
            self.free = bind("OpFreeImage", integer, pointer, wide)
            create = bind("OpCreate", pointer)
            self.load = bind("OpLoadImageBmp", wide, pointer, pointer, integer)
            # c_wchar_p materializes a Python str as the call returns, copying the
            # C API's shared result buffer before any subsequent API call.
            self.find_pic_ex = bind(
                "OpFindPicExFromMem", wide, pointer, wide, integer, integer, integer,
                integer, wide, wide, C.c_double, integer,
            )

            self.handle = create()
            require(bool(self.handle), "OpCreate failed")
            source_data = source_path.read_bytes()
            self.source_buffer = C.create_string_buffer(source_data)
            source_image = self.load(self.handle, self.source_buffer, len(source_data))
            require(source_image is not None and source_image != "", "OpLoadImageBmp failed")
            self.images.append(source_image)
            self.source_image = source_image
        except BaseException:
            try:
                self.close()
            except BaseException:
                pass
            raise

    def find(self, template_list: str) -> str:
        raw = self.find_pic_ex(
            self.handle, self.source_image, 0, 0, 0, 0,
            template_list, "000000", SIMILARITY, 0,
        )
        require(raw is not None, "OpFindPicExFromMem returned a null string")
        return raw

    def close(self) -> None:
        first_error = None
        if self.handle:
            try:
                for image in self.images:
                    try:
                        require(self.free(self.handle, image) == 1, "OpFreeImage failed")
                    except BaseException as exc:
                        if first_error is None:
                            first_error = exc
            finally:
                try:
                    self.destroy(self.handle)
                except BaseException as exc:
                    if first_error is None:
                        first_error = exc
                self.handle = None
        if self.directory is not None:
            try:
                self.directory.close()
            except BaseException as exc:
                if first_error is None:
                    first_error = exc
            self.directory = None
        if first_error is not None:
            raise first_error


def summarize(samples: list[float]) -> dict:
    require(bool(samples) and all(math.isfinite(x) and x >= 0 for x in samples),
            "invalid timing samples")
    ordered = sorted(samples)
    return {
        "count": len(samples),
        "samples_ms": samples,
        "median_ms": statistics.median(samples),
        "p95_ms": ordered[max(0, math.ceil(0.95 * len(ordered)) - 1)],
        "min_ms": ordered[0],
        "max_ms": ordered[-1],
    }


def worker(config_path: Path, side: str, phase: str, round_index: int, output_path: Path) -> int:
    report = {"status": "rejected", "side": side, "phase": phase, "round": round_index}
    try:
        config = json.loads(config_path.read_text(encoding="utf-8"))
        for record in config["inputs"]:
            validate_input_snapshot(record)
        if config.get("manifest_snapshot") is not None:
            validate_file_snapshot(config["manifest_snapshot"], "template manifest")
        dll = Path(config["dlls"][side]["path"])
        equal(file_record(dll), config["dlls"][side], f"{side} DLL changed before load")
        template_list = "|".join(config["template_paths"])
        session = Session(dll, Path(config["inputs"][0]["path"]))
        try:
            raw_output = session.find(template_list)
            expected_cli = config.get("expected")
            if expected_cli is not None:
                equal(raw_output, expected_cli, "--expected raw output")
            stable_output = config.get("stable_output")
            if stable_output is not None:
                equal(raw_output, stable_output, "stable A/B raw output")
            report["raw_output"] = raw_output
            if phase == "measure":
                find_args = (
                    session.handle, session.source_image, 0, 0, 0, 0,
                    template_list, "000000", SIMILARITY, 0,
                )
                for _ in range(config["warmup"]):
                    equal(session.find_pic_ex(*find_args), stable_output, "warmup raw output")
                samples = []
                for _ in range(config["iterations"]):
                    start = time.perf_counter_ns()
                    current = session.find_pic_ex(*find_args)
                    elapsed_ms = (time.perf_counter_ns() - start) / 1_000_000
                    require(current is not None, "OpFindPicExFromMem returned a null string")
                    equal(current, stable_output, "timed raw output")
                    samples.append(elapsed_ms)
                report["samples_ms"] = samples
        finally:
            session.close()
        for record in config["inputs"]:
            validate_input_snapshot(record)
        if config.get("manifest_snapshot") is not None:
            validate_file_snapshot(config["manifest_snapshot"], "template manifest")
        equal(file_record(dll), config["dlls"][side], f"{side} DLL changed after run")
        report["status"] = "ok"
    except Exception as exc:
        report.update(error=str(exc), traceback=traceback.format_exc())
    try:
        write_json(output_path, report)
    except Exception as exc:
        print(f"worker could not write its result: {exc}", file=sys.stderr)
        return 3
    return 0 if report["status"] == "ok" else 2


def run_worker(script: Path, config_path: Path, side: str, phase: str,
               round_index: int, output_path: Path) -> dict:
    command = [sys.executable, str(script), "_worker", "--config", str(config_path),
               "--side", side, "--phase", phase, "--round", str(round_index),
               "--out", str(output_path)]
    result = subprocess.run(command, cwd=Path.cwd(), capture_output=True,
                            text=True, encoding="utf-8", errors="replace", check=False)
    require(output_path.exists(),
            f"{side}/{phase}/{round_index}: worker exited {result.returncode} without a report; "
            f"stderr={result.stderr.strip()!r}")
    report = json.loads(output_path.read_text(encoding="utf-8"))
    require(result.returncode == 0 and report.get("status") == "ok",
            f"{side}/{phase}/{round_index}: worker rejected: "
            f"{report.get('error', result.stderr.strip())}")
    equal([report.get("side"), report.get("phase"), report.get("round")],
          [side, phase, round_index], "worker identity")
    return report


def build_report(args: argparse.Namespace) -> dict:
    require(os.name == "nt" and C.sizeof(C.c_void_p) == 8,
            "64-bit Windows Python is required")
    require(args.warmup >= 0 and args.iterations > 0 and args.rounds > 0,
            "warmup must be nonnegative; iterations and rounds must be positive")

    baseline = file_record(args.baseline)
    candidate = file_record(args.candidate)
    source = input_record(args.source)
    manifest_snapshot = None
    crop_validation = None
    manifest_path = None
    if args.manifest is not None:
        manifest_snapshot = file_record(args.manifest)
        manifest_data = load_crop_manifest(args.manifest)
        validate_file_snapshot(manifest_snapshot, "template manifest")
        manifest_path = manifest_data["path"]
        template_paths = [Path(item["path"]) for item in manifest_data["templates"]]
        effective_expected = manifest_data["expected_raw_output"]
        if args.expected is not None:
            equal(args.expected, effective_expected,
                  "--expected and manifest expected_raw_output")
        expected_source = "manifest.expected_raw_output"
        crop_validation = verify_crop_manifest(Path(source["path"]),
                                               manifest_data["templates"])
        workload = {
            "kind": "same_frame_crop_derived",
            "template_count": len(template_paths),
            "independent_generalization_evidence": False,
            "note": "Templates are exact crops from this source capture; this workload is not independent generalization evidence.",
        }
    else:
        require(args.templates is not None and bool(args.templates),
                "provide --templates or --manifest")
        template_paths = list(args.templates)
        fixture_expected = known_single_fixture_expected(Path(source["path"]), template_paths)
        effective_expected = args.expected
        expected_source = "--expected" if args.expected is not None else None
        if fixture_expected is not None:
            if effective_expected is not None:
                equal(effective_expected, fixture_expected,
                      "known tpl_patch.bmp fixture oracle")
            else:
                effective_expected = fixture_expected
                expected_source = "known tpl_patch.bmp fixture default"
        if len(template_paths) > 1:
            require(args.expected is not None,
                    "multiple --templates require explicit complete --expected raw output; use --manifest for verified same-frame crops")
            oracle_triples = parse_raw_triples(args.expected, "--expected")
            equal([item[0] for item in oracle_triples], list(range(len(template_paths))),
                  "multi-template --expected must contain one ordered result per template")
        workload = {
            "kind": "known_single_template_fixture" if fixture_expected is not None
                    else ("single_template" if len(template_paths) == 1
                          else "multi_template_explicit_oracle"),
            "template_count": len(template_paths),
            "independent_generalization_evidence": None,
        }

    templates = [input_record(path) for path in template_paths]
    template_paths = [record["path"] for record in templates]
    require(all("|" not in path for path in template_paths),
            "template paths cannot contain '|' because that character separates templates")
    inputs = [source, *templates]

    report = {
        "schema": 1,
        "status": "rejected",
        "started_utc": datetime.now(timezone.utc).isoformat(),
        "environment": {
            "python": sys.version,
            "executable": sys.executable,
            "platform": platform.platform(),
        },
        "dlls": {"baseline": baseline, "candidate": candidate},
        "inputs": {"source": source, "templates": templates,
                   "template_manifest": manifest_snapshot},
        "workload": dict(workload, manifest_path=manifest_path,
                          crop_validation=crop_validation),
        "settings": {"warmup": args.warmup, "iterations": args.iterations,
                     "rounds": args.rounds, "similarity": SIMILARITY, "delta": "000000",
                     "direction": 0, "image_range": [0, 0, 0, 0]},
        "timing_scope": "OpFindPicExFromMem invocation; process startup, DLL load, setup, and output validation excluded",
        "correctness": {"expected_argument": args.expected,
                        "effective_expected_raw_output": effective_expected,
                        "expected_source": expected_source, "passed": False},
    }

    script = Path(__file__).resolve()
    config = {
        "dlls": {"baseline": baseline, "candidate": candidate},
        "inputs": inputs,
        "manifest_snapshot": manifest_snapshot,
        "template_paths": template_paths,
        "warmup": args.warmup,
        "iterations": args.iterations,
        "expected": effective_expected,
    }

    with tempfile.TemporaryDirectory(prefix="bench_shumen_real_") as temp_name:
        temp_dir = Path(temp_name)
        config_path = temp_dir / "config.json"
        write_json(config_path, config)

        preflight = {}
        for side in ("baseline", "candidate"):
            output_path = temp_dir / f"preflight_{side}.json"
            preflight[side] = run_worker(script, config_path, side, "validate", -1, output_path)
        equal(preflight["baseline"]["raw_output"], preflight["candidate"]["raw_output"],
              "baseline/candidate OpFindPicExFromMem raw output")
        stable_output = preflight["baseline"]["raw_output"]
        if effective_expected is not None:
            equal(stable_output, effective_expected, "expected raw output")
        if manifest_snapshot is not None:
            validate_file_snapshot(manifest_snapshot, "template manifest")
        config["stable_output"] = stable_output
        write_json(config_path, config)
        report["correctness"] = {
            "expected_argument": args.expected,
            "effective_expected_raw_output": effective_expected,
            "expected_source": expected_source,
            "raw_output": stable_output,
            "passed": True,
            "preflight": {
                side: {"raw_output": preflight[side]["raw_output"]}
                for side in ("baseline", "candidate")
            },
        }

        completed_rounds = []
        all_samples = {"baseline": [], "candidate": []}
        for round_index in range(args.rounds):
            order = (("baseline", "candidate") if round_index % 2 == 0
                     else ("candidate", "baseline"))
            measured = {}
            for side in order:
                output_path = temp_dir / f"round_{round_index + 1}_{side}.json"
                measured[side] = run_worker(
                    script, config_path, side, "measure", round_index, output_path)
            equal(measured["baseline"]["raw_output"], stable_output,
                  f"round {round_index + 1} baseline raw output")
            equal(measured["candidate"]["raw_output"], stable_output,
                  f"round {round_index + 1} candidate raw output")

            baseline_stats = summarize(measured["baseline"]["samples_ms"])
            candidate_stats = summarize(measured["candidate"]["samples_ms"])
            require(candidate_stats["median_ms"] > 0,
                    "candidate median duration is zero; speedup cannot be calculated")
            round_result = {
                "round": round_index + 1,
                "first": order[0],
                "raw_output": {
                    "baseline": measured["baseline"]["raw_output"],
                    "candidate": measured["candidate"]["raw_output"],
                },
                "samples_ms": {
                    "baseline": measured["baseline"]["samples_ms"],
                    "candidate": measured["candidate"]["samples_ms"],
                },
                "baseline": {key: value for key, value in baseline_stats.items()
                             if key != "samples_ms"},
                "candidate": {key: value for key, value in candidate_stats.items()
                              if key != "samples_ms"},
                "speedup": baseline_stats["median_ms"] / candidate_stats["median_ms"],
            }
            completed_rounds.append(round_result)
            for side in ("baseline", "candidate"):
                all_samples[side].extend(measured[side]["samples_ms"])

        overall = {side: summarize(all_samples[side]) for side in ("baseline", "candidate")}
        require(overall["candidate"]["median_ms"] > 0,
                "candidate median duration is zero; speedup cannot be calculated")
        if manifest_snapshot is not None:
            validate_file_snapshot(manifest_snapshot, "template manifest")
        report["correctness"]["passed"] = True
        report.update(
            status="success",
            rounds=completed_rounds,
            summary={
                "baseline": overall["baseline"],
                "candidate": overall["candidate"],
                "speedup": overall["baseline"]["median_ms"] / overall["candidate"]["median_ms"],
                "speedup_definition": "baseline median_ms / candidate median_ms",
            },
        )
    report["finished_utc"] = datetime.now(timezone.utc).isoformat()
    return report


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", required=True, type=Path, help="baseline x64 C-API DLL")
    parser.add_argument("--candidate", required=True, type=Path, help="candidate x64 C-API DLL")
    parser.add_argument("--source", required=True, type=Path, help="source BMP loaded into memory")
    inputs = parser.add_mutually_exclusive_group(required=True)
    inputs.add_argument("--templates", nargs="+", type=Path,
                         help="one or more template BMP paths")
    inputs.add_argument("--manifest", type=Path,
                         help="verified same-frame crop-derived multi-template JSON manifest")
    parser.add_argument("--expected", help="optional exact OpFindPicExFromMem raw output; required for multiple --templates")
    parser.add_argument("--out", type=Path, help="optional JSON report path")
    parser.add_argument("--warmup", type=int, default=3)
    parser.add_argument("--iterations", type=int, default=12)
    parser.add_argument("--rounds", type=int, default=6)
    return parser.parse_args()


def parse_worker_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser()
    parser.add_argument("--config", required=True, type=Path)
    parser.add_argument("--side", required=True, choices=("baseline", "candidate"))
    parser.add_argument("--phase", required=True, choices=("validate", "measure"))
    parser.add_argument("--round", required=True, type=int)
    parser.add_argument("--out", required=True, type=Path)
    return parser.parse_args(sys.argv[2:])


def main(args: argparse.Namespace) -> int:
    report = {
        "schema": 1,
        "status": "rejected",
        "started_utc": datetime.now(timezone.utc).isoformat(),
    }
    try:
        report = build_report(args)
    except Exception as exc:
        report.update(error=str(exc), traceback=traceback.format_exc())
        report.setdefault("finished_utc", datetime.now(timezone.utc).isoformat())
        if args.out is not None:
            try:
                write_json(args.out.resolve(), report)
            except Exception as write_exc:
                print(f"Could not write failure JSON: {write_exc}", file=sys.stderr)
        print(json_text(report), file=sys.stderr, end="")
        print(f"STATUS: rejected ({exc})", file=sys.stderr)
        return 2

    if args.out is not None:
        try:
            write_json(args.out.resolve(), report)
        except Exception as exc:
            report["status"] = "rejected"
            report["error"] = f"could not write JSON report: {exc}"
            report["traceback"] = traceback.format_exc()
            print(json_text(report), file=sys.stderr, end="")
            print(f"STATUS: rejected ({report['error']})", file=sys.stderr)
            return 2
    print(json_text(report), end="")
    print(f"STATUS: success{f' ({args.out.resolve()})' if args.out else ''}", file=sys.stderr)
    return 0


def worker_main() -> int:
    args = parse_worker_args()
    return worker(args.config, args.side, args.phase, args.round, args.out)


if __name__ == "__main__":
    if sys.argv[1:2] == ["_worker"]:
        raise SystemExit(worker_main())
    raise SystemExit(main(parse_args()))
