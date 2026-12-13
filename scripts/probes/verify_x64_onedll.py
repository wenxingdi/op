#!/usr/bin/env python3
"""Verify a built x64 single-DLL C API image without invoking it by default.

This standard-library-only verifier reads PE headers, import/delay-import tables,
exports, sections, and OCRMODEL resources. It requires an explicit baseline DLL,
checks that all 474 baseline named exports remain, and compares each OCR resource
with the raw FP32 file after optional XPHU decoding. JSON is printed to stdout and
can also be saved with --json-out. The optional --load-check copies only the target
DLL into a fresh temporary directory and starts an isolated Python child which
calls OpCreate/OpDestroy using restricted DLL search flags. OCR inference is not
performed here.

Examples:
    python scripts/probes/verify_x64_onedll.py --dll build/nmake-x64-static-Release/libop/op_c_api_x64.dll --baseline bin/x64/op_c_api_x64.dll
    python scripts/probes/verify_x64_onedll.py --dll PATH --baseline PATH --load-check --json-out workbench/onedll_verify.json
"""
from __future__ import annotations

import argparse
import ctypes
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

OCRMODEL_RESOURCE_TYPE = "OCRMODEL"
RESOURCE_IDS = {
    101: "PP-OCRv6_small_det.onnx",
    102: "PP-OCRv6_small_rec.onnx",
    103: "PP-LCNet_x0.25_textline_ori.onnx",
    104: "ppocrv6small_dict.txt",
}
XPHU_MAGIC = b"XPHU"
XPRESS_HUFF = 0x0004
EXPECTED_BASELINE_EXPORTS = 474
MAX_RESOURCE_SIZE = 1 << 30

# Closed allowlist: anything outside the Windows system/API-set namespaces is a
# packaging dependency and causes verification failure (including ORT/VC runtime).
SYSTEM_DLLS = frozenset("""
advapi32.dll bcrypt.dll bcryptprimitives.dll cfgmgr32.dll combase.dll comctl32.dll
comdlg32.dll crypt32.dll d2d1.dll d3d11.dll d3d9.dll d3dcompiler_47.dll dbghelp.dll
dcomp.dll dnsapi.dll dwmapi.dll dxgi.dll gdi32.dll gdi32full.dll gdiplus.dll
imm32.dll iphlpapi.dll kernel32.dll kernelbase.dll mpr.dll msimg32.dll mswsock.dll
netapi32.dll ntdll.dll ole32.dll oleacc.dll oleaut32.dll opengl32.dll psapi.dll
rpcrt4.dll secur32.dll setupapi.dll shell32.dll shcore.dll shlwapi.dll user32.dll
userenv.dll uxtheme.dll version.dll win32u.dll windowscodecs.dll winhttp.dll
wininet.dll winmm.dll winspool.drv wintrust.dll wldap32.dll ws2_32.dll
wtsapi32.dll normaliz.dll propsys.dll wer.dll wevtapi.dll powrprof.dll
""".split())


class PEError(ValueError):
    """Malformed or unsupported PE image."""


def _need(data: bytes, offset: int, size: int, what: str) -> None:
    if offset < 0 or size < 0 or offset + size > len(data):
        raise PEError(f"out-of-bounds {what}: offset={offset}, size={size}, file={len(data)}")


def _u16(data: bytes, offset: int) -> int:
    _need(data, offset, 2, "uint16")
    return struct.unpack_from("<H", data, offset)[0]


def _u32(data: bytes, offset: int) -> int:
    _need(data, offset, 4, "uint32")
    return struct.unpack_from("<I", data, offset)[0]


def _u64(data: bytes, offset: int) -> int:
    _need(data, offset, 8, "uint64")
    return struct.unpack_from("<Q", data, offset)[0]


def _cstring(data: bytes, offset: int, limit: int = 4096) -> str:
    _need(data, offset, 1, "string")
    end = data.find(b"\0", offset, min(len(data), offset + limit))
    if end < 0:
        raise PEError(f"unterminated PE string at file offset {offset}")
    return data[offset:end].decode("ascii", errors="replace")


class PEImage:
    def __init__(self, path: Path):
        self.path = path
        self.data = path.read_bytes()
        _need(self.data, 0, 64, "DOS header")
        if self.data[:2] != b"MZ":
            raise PEError(f"{path} is missing MZ signature")
        pe = _u32(self.data, 0x3C)
        _need(self.data, pe, 24, "PE/COFF headers")
        if self.data[pe:pe + 4] != b"PE\0\0":
            raise PEError(f"{path} is missing PE signature")
        coff = pe + 4
        self.machine = _u16(self.data, coff)
        self.section_count = _u16(self.data, coff + 2)
        optional_size = _u16(self.data, coff + 16)
        self.optional = coff + 20
        _need(self.data, self.optional, optional_size, "optional header")
        self.optional_magic = _u16(self.data, self.optional)
        if self.optional_magic != 0x20B:
            raise PEError(f"expected PE32+ image (0x20b), got 0x{self.optional_magic:x}")
        self.entry_point = _u32(self.data, self.optional + 16)
        self.image_base = _u64(self.data, self.optional + 24)
        self.size_of_headers = _u32(self.data, self.optional + 60)
        self.directory_count = _u32(self.data, self.optional + 108)
        self.directories = self.optional + 112
        if self.directory_count > (optional_size - 112) // 8:
            raise PEError("data-directory table exceeds optional header")
        section_table = self.optional + optional_size
        _need(self.data, section_table, self.section_count * 40, "section table")
        self.sections = []
        for i in range(self.section_count):
            off = section_table + i * 40
            name = self.data[off:off + 8].split(b"\0", 1)[0].decode("ascii", "replace")
            virtual_size, virtual_address, raw_size, raw_offset = struct.unpack_from("<IIII", self.data, off + 8)
            _need(self.data, raw_offset, raw_size, f"section {name} raw data")
            self.sections.append({
                "name": name,
                "virtual_address": virtual_address,
                "virtual_size": virtual_size,
                "raw_size": raw_size,
                "raw_offset": raw_offset,
            })

    def directory(self, index: int) -> tuple[int, int]:
        if index >= self.directory_count:
            return 0, 0
        return struct.unpack_from("<II", self.data, self.directories + index * 8)

    def rva_offset(self, rva: int, size: int = 1) -> int:
        if rva < self.size_of_headers and rva + size <= self.size_of_headers:
            _need(self.data, rva, size, "header RVA")
            return rva
        for section in self.sections:
            start = section["virtual_address"]
            raw_size = section["raw_size"]
            extent = max(section["virtual_size"], raw_size)
            if start <= rva and rva + size <= start + extent:
                delta = rva - start
                if delta + size > raw_size:
                    raise PEError(f"RVA 0x{rva:x} points into zero-fill of {section['name']}")
                off = section["raw_offset"] + delta
                _need(self.data, off, size, "section RVA")
                return off
        raise PEError(f"RVA 0x{rva:x} (size {size}) is not backed by section data")

    def read_rva(self, rva: int, size: int) -> bytes:
        off = self.rva_offset(rva, size)
        return self.data[off:off + size]

    def read_rva_string(self, rva: int) -> str:
        return _cstring(self.data, self.rva_offset(rva))

    def imports(self) -> list[dict]:
        return self._thunk_imports(1, delay=False)

    def delay_imports(self) -> list[dict]:
        return self._thunk_imports(13, delay=True)

    def _thunk_imports(self, directory_index: int, delay: bool) -> list[dict]:
        rva, size = self.directory(directory_index)
        if not rva or not size:
            return []
        descriptor_size = 32 if delay else 20
        maximum = min(size // descriptor_size + 1, 65536)
        result = []
        for i in range(maximum):
            descriptor_rva = rva + i * descriptor_size
            raw = self.read_rva(descriptor_rva, descriptor_size)
            fields = struct.unpack("<" + ("I" * (descriptor_size // 4)), raw)
            if not any(fields):
                break
            if delay:
                attrs, name_ref, _module, _iat_ref, int_ref = fields[:5]
                name_rva = self._delay_ref_to_rva(name_ref, attrs)
                thunk_rva = self._delay_ref_to_rva(int_ref or fields[3], attrs)
                module = self.read_rva_string(name_rva)
            else:
                original_thunk, _timestamp, _forwarder, name_rva, first_thunk = fields
                module = self.read_rva_string(name_rva)
                thunk_rva = original_thunk or first_thunk
            symbols = self._read_thunks(thunk_rva)
            result.append({"dll": module, "symbols": symbols})
        else:
            raise PEError("import descriptor table has no terminator")
        return result

    def _delay_ref_to_rva(self, value: int, attrs: int) -> int:
        if not value:
            return 0
        if attrs & 1:
            return value
        rva = value - self.image_base
        if rva < 0 or rva > 0xFFFFFFFF:
            raise PEError(f"invalid VA in delay-import descriptor: 0x{value:x}")
        return rva

    def _read_thunks(self, thunk_rva: int) -> list[str]:
        if not thunk_rva:
            return []
        values = []
        ordinal_flag = 1 << 63
        for i in range(1_000_000):
            value = _u64(self.data, self.rva_offset(thunk_rva + i * 8, 8))
            if value == 0:
                return values
            if value & ordinal_flag:
                values.append(f"ordinal:{value & 0xffff}")
            else:
                if value > 0xFFFFFFFF:
                    raise PEError(f"invalid import name RVA 0x{value:x}")
                hint_name = self.rva_offset(value, 2)
                values.append(_cstring(self.data, hint_name + 2))
        raise PEError("import thunk table has no terminator")

    def exports(self) -> dict:
        rva, size = self.directory(0)
        if not rva or size < 40:
            raise PEError("export directory is missing or truncated")
        off = self.rva_offset(rva, 40)
        fields = struct.unpack_from("<IIHHIIIIIII", self.data, off)
        _characteristics, _timestamp, _major, _minor, _name, ordinal_base, fn_count, name_count, fn_rva, names_rva, ordinals_rva = fields
        if fn_count > 2_000_000 or name_count > 2_000_000:
            raise PEError("unreasonable export table count")
        names = []
        name_ordinals = []
        for i in range(name_count):
            name_rva = _u32(self.data, self.rva_offset(names_rva + i * 4, 4))
            ordinal_index = _u16(self.data, self.rva_offset(ordinals_rva + i * 2, 2))
            if ordinal_index >= fn_count:
                raise PEError("export name ordinal index outside function table")
            names.append(self.read_rva_string(name_rva))
            name_ordinals.append(ordinal_base + ordinal_index)
        ordinals = []
        for i in range(fn_count):
            fn = _u32(self.data, self.rva_offset(fn_rva + i * 4, 4))
            if fn:
                ordinals.append(ordinal_base + i)
        return {
            "names": sorted(set(names)),
            "name_ordinals": dict(sorted(zip(names, name_ordinals))),
            "ordinals": ordinals,
            "function_count": fn_count,
        }

    def ocrmodel_resources(self) -> dict[int | str, list[dict]]:
        rva, size = self.directory(2)
        if not rva or not size:
            return {}
        root = rva
        result: dict[int | str, list[dict]] = {}
        for type_name, type_subdir in self._resource_entries(root, root):
            if type_name != OCRMODEL_RESOURCE_TYPE or type_subdir is None:
                continue
            for resource_id, name_subdir in self._resource_entries(root, type_subdir):
                if name_subdir is None:
                    continue
                for language, data_entry_rva in self._resource_entries(root, name_subdir):
                    if data_entry_rva is None:
                        continue
                    data_off = self.rva_offset(data_entry_rva, 16)
                    data_rva, data_size, code_page, _reserved = struct.unpack_from("<IIII", self.data, data_off)
                    if data_size > MAX_RESOURCE_SIZE:
                        raise PEError(f"resource {resource_id} exceeds safety limit: {data_size} bytes")
                    payload = self.read_rva(data_rva, data_size)
                    result.setdefault(resource_id, []).append({
                        "language": language,
                        "size": data_size,
                        "sha256": hashlib.sha256(payload).hexdigest(),
                        "code_page": code_page,
                        "data": payload,
                    })
        return result

    def _resource_entries(self, root_rva: int, directory_rva: int) -> list[tuple[int | str, int | None]]:
        off = self.rva_offset(directory_rva, 16)
        _characteristics, _timestamp, _major, _minor, named_count, id_count = struct.unpack_from("<IIHHHH", self.data, off)
        count = named_count + id_count
        if count > 65536:
            raise PEError("unreasonable resource directory entry count")
        entries_off = self.rva_offset(directory_rva + 16, count * 8)
        result = []
        for i in range(count):
            name_field, target_field = struct.unpack_from("<II", self.data, entries_off + i * 8)
            if name_field & 0x80000000:
                name_rva = root_rva + (name_field & 0x7FFFFFFF)
                name_off = self.rva_offset(name_rva, 2)
                length = _u16(self.data, name_off)
                _need(self.data, name_off + 2, length * 2, "resource Unicode name")
                key: int | str = self.data[name_off + 2:name_off + 2 + length * 2].decode("utf-16le")
            else:
                key = name_field & 0xFFFF
            if target_field & 0x80000000:
                target_rva = root_rva + (target_field & 0x7FFFFFFF)
                child: int | None = target_rva
            else:
                child = root_rva + (target_field & 0x7FFFFFFF)
            result.append((key, child))
        return result

    def summary(self) -> dict:
        return {
            "path": str(self.path.resolve()),
            "file_size": len(self.data),
            "sha256": hashlib.sha256(self.data).hexdigest(),
            "machine": f"0x{self.machine:04x}",
            "optional_header": f"0x{self.optional_magic:04x}",
            "entry_point_rva": f"0x{self.entry_point:x}",
            "image_base": f"0x{self.image_base:x}",
            "sections": [
                {"name": s["name"], "virtual_address": f"0x{s['virtual_address']:x}",
                 "virtual_size": s["virtual_size"], "raw_size": s["raw_size"]}
                for s in self.sections
            ],
        }


def _decompress_xphu(blob: bytes) -> tuple[bytes, bool]:
    if not blob.startswith(XPHU_MAGIC):
        return blob, False
    if len(blob) < 8:
        raise ValueError("truncated XPHU header")
    expected = struct.unpack_from("<I", blob, 4)[0]
    if not expected or expected > MAX_RESOURCE_SIZE:
        raise ValueError(f"invalid XPHU original length: {expected}")
    if os.name != "nt":
        raise OSError("XPRESS-HUFF decoding requires Windows ntdll")
    ntdll = ctypes.WinDLL("ntdll")
    ULONG = ctypes.c_uint32
    USHORT = ctypes.c_uint16
    comp_workspace = ULONG()
    decomp_workspace = ULONG()
    ntdll.RtlGetCompressionWorkSpaceSize.argtypes = [USHORT, ctypes.POINTER(ULONG), ctypes.POINTER(ULONG)]
    ntdll.RtlGetCompressionWorkSpaceSize.restype = ctypes.c_long
    status = ntdll.RtlGetCompressionWorkSpaceSize(XPRESS_HUFF, ctypes.byref(comp_workspace), ctypes.byref(decomp_workspace))
    if status != 0:
        raise OSError(f"RtlGetCompressionWorkSpaceSize failed: 0x{status & 0xffffffff:08x}")
    compressed = ctypes.create_string_buffer(blob[8:])
    output = ctypes.create_string_buffer(expected)
    workspace = ctypes.create_string_buffer(decomp_workspace.value)
    produced = ULONG()
    ntdll.RtlDecompressBufferEx.argtypes = [
        USHORT, ctypes.c_void_p, ULONG, ctypes.c_void_p, ULONG,
        ctypes.POINTER(ULONG), ctypes.c_void_p,
    ]
    ntdll.RtlDecompressBufferEx.restype = ctypes.c_long
    status = ntdll.RtlDecompressBufferEx(
        XPRESS_HUFF, output, expected, compressed, len(blob) - 8,
        ctypes.byref(produced), workspace,
    )
    if status != 0:
        raise OSError(f"RtlDecompressBufferEx failed: 0x{status & 0xffffffff:08x}")
    if produced.value != expected:
        raise ValueError(f"XPHU decoded {produced.value} bytes, expected {expected}")
    return output.raw[:produced.value], True


def _check_imports(imports: list[dict], failures: list[str], label: str) -> list[str]:
    modules = sorted({entry["dll"].lower() for entry in imports})
    rejected = []
    forbidden_runtime_prefixes = (
        "api-ms-win-crt-", "ext-ms-win-crt-", "msvcp", "msvcr", "vcruntime",
        "ucrtbase", "concrt", "onnxruntime", "minhook",
    )
    for name in modules:
        if name.startswith(forbidden_runtime_prefixes):
            rejected.append(name)
            continue
        if name.startswith(("api-ms-win-", "ext-ms-win-")):
            continue
        if name not in SYSTEM_DLLS:
            rejected.append(name)
    if rejected:
        failures.append(f"{label} imports non-system/ORT/VC-runtime DLLs: {', '.join(rejected)}")
    return rejected


def _check_resource_payloads(pe: PEImage, models_dir: Path, failures: list[str]) -> tuple[list[dict], list[int | str]]:
    tree = pe.ocrmodel_resources()
    unexpected = sorted(set(tree) - set(RESOURCE_IDS), key=lambda value: (isinstance(value, str), str(value)))
    if unexpected:
        failures.append(f"unexpected OCRMODEL resource ids: {unexpected}")
    result = []
    for resource_id, filename in RESOURCE_IDS.items():
        entries = tree.get(resource_id, [])
        if not entries:
            failures.append(f"missing OCRMODEL resource id {resource_id} ({filename})")
            continue
        model_path = models_dir / filename
        if not model_path.is_file():
            failures.append(f"raw FP32 model missing: {model_path}")
            continue
        raw = model_path.read_bytes()
        decoded_entries = []
        for entry in entries:
            try:
                decoded, was_xphu = _decompress_xphu(entry["data"])
                exact = decoded == raw
                if not exact:
                    failures.append(
                        f"resource {resource_id} ({filename}) language {entry['language']} "
                        f"does not byte-match raw FP32 model (resource={len(decoded)}, raw={len(raw)})"
                    )
                decoded_entries.append({
                    "language": entry["language"],
                    "resource_size": entry["size"],
                    "resource_sha256": entry["sha256"],
                    "xphu": was_xphu,
                    "decoded_size": len(decoded),
                    "decoded_sha256": hashlib.sha256(decoded).hexdigest(),
                    "raw_size": len(raw),
                    "raw_sha256": hashlib.sha256(raw).hexdigest(),
                    "byte_identical": exact,
                })
            except Exception as exc:
                failures.append(f"resource {resource_id} ({filename}) decode failed: {exc}")
        result.append({"id": resource_id, "type": OCRMODEL_RESOURCE_TYPE, "model": filename, "variants": decoded_entries})
    return result, unexpected


def _load_worker(dll_path: Path) -> int:
    if os.name != "nt":
        print("load check is Windows-only", file=sys.stderr)
        return 2
    try:
        # LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32:
        # dependencies may resolve beside the DLL or from System32 only.
        dll = ctypes.WinDLL(str(dll_path), winmode=0x00000100 | 0x00000800)
        create = dll.OpCreate
        create.argtypes = []
        create.restype = ctypes.c_void_p
        destroy = dll.OpDestroy
        destroy.argtypes = [ctypes.c_void_p]
        destroy.restype = None
        handle = create()
        if not handle:
            raise RuntimeError("OpCreate returned NULL")
        destroy(handle)
        print(json.dumps({"load": True, "OpCreate": "non-null", "OpDestroy": "returned"}))
        return 0
    except Exception as exc:
        print(f"isolated DLL load/Create/Destroy failed: {exc}", file=sys.stderr)
        return 1


def main(argv: list[str] | None = None) -> int:
    if argv is None:
        argv = sys.argv[1:]
    if len(argv) == 2 and argv[0] == "--_load-worker":
        return _load_worker(Path(argv[1]))

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dll", required=True, type=Path, help="built op_c_api_x64.dll to verify")
    parser.add_argument("--baseline", required=True, type=Path,
                        help="explicit baseline DLL; must expose the original 474 named exports")
    parser.add_argument("--models-dir", type=Path,
                        help="raw FP32 OCR model directory (default: repository build/_deps/ocr_models)")
    parser.add_argument("--json-out", type=Path, help="also write the JSON report to this path")
    parser.add_argument("--load-check", action="store_true",
                        help="copy only the DLL into an empty temp directory and test OpCreate/OpDestroy in a child process")
    args = parser.parse_args(argv)
    dll_path = args.dll.resolve()
    baseline_path = args.baseline.resolve()
    repo = Path(__file__).resolve().parents[2]
    models_dir = (args.models_dir or (repo / "build" / "_deps" / "ocr_models")).resolve()
    failures: list[str] = []
    report: dict = {"passed": False, "failures": failures, "checks": {}}

    if not dll_path.is_file():
        parser.error(f"DLL does not exist: {dll_path}")
    if not baseline_path.is_file():
        parser.error(f"baseline DLL does not exist: {baseline_path}")
    try:
        pe = PEImage(dll_path)
        baseline = PEImage(baseline_path)
        report["dll"] = pe.summary()
        report["baseline"] = baseline.summary()
        if pe.machine != 0x8664:
            failures.append(f"DLL machine is 0x{pe.machine:04x}, expected x64 0x8664")
        if baseline.machine != 0x8664:
            failures.append(f"baseline machine is 0x{baseline.machine:04x}, expected x64 0x8664")

        all_imports = []
        for kind, imports in (("normal", pe.imports()), ("delay", pe.delay_imports())):
            report["checks"][kind + "_imports"] = imports
            report["checks"][kind + "_non_system"] = _check_imports(imports, failures, kind)
            all_imports.extend(imports)
        report["checks"]["imports_pass"] = not any(report["checks"][k + "_non_system"] for k in ("normal", "delay"))

        exports = pe.exports()
        base_exports = baseline.exports()
        baseline_names = base_exports["names"]
        actual_names = exports["names"]
        missing = sorted(set(baseline_names) - set(actual_names))
        if len(baseline_names) != EXPECTED_BASELINE_EXPORTS:
            failures.append(
                f"explicit baseline has {len(baseline_names)} named exports; expected {EXPECTED_BASELINE_EXPORTS}"
            )
        if missing:
            failures.append(f"DLL is missing {len(missing)} baseline exports: {', '.join(missing[:30])}")
        report["checks"]["exports"] = {
            "baseline_path": str(baseline_path),
            "baseline_named_count": len(baseline_names),
            "current_named_count": len(actual_names),
            "baseline_preserved": len(missing) == 0,
            "missing_baseline_names": missing,
            "current_ordinals_count": len(exports["ordinals"]),
        }

        ocr_resources, unexpected_ids = _check_resource_payloads(pe, models_dir, failures)
        report["checks"]["ocr_resources"] = ocr_resources
        report["checks"]["unexpected_ocrmodel_ids"] = unexpected_ids
        if args.load_check:
            load_result = {}
            with tempfile.TemporaryDirectory(prefix="op-onedll-isolated-") as temp_dir:
                isolated = Path(temp_dir)
                isolated_dll = isolated / dll_path.name
                shutil.copy2(dll_path, isolated_dll)
                entries = sorted(p.name for p in isolated.iterdir())
                if entries != [dll_path.name]:
                    failures.append(f"isolated directory contains unexpected entries: {entries}")
                env = dict(os.environ)
                env["PATH"] = os.path.join(os.environ.get("WINDIR", r"C:\Windows"), "System32")
                child = subprocess.run(
                    [sys.executable, str(Path(__file__).resolve()), "--_load-worker", str(isolated_dll)],
                    cwd=isolated, env=env, capture_output=True, text=True,
                    encoding="utf-8", errors="replace", timeout=90,
                )
                load_result = {
                    "directory_entries": entries,
                    "returncode": child.returncode,
                    "stdout": child.stdout,
                    "stderr": child.stderr,
                }
                if child.returncode:
                    failures.append(f"isolated LoadLibrary/OpCreate/OpDestroy failed with exit {child.returncode}")
            report["checks"]["isolated_load"] = load_result
        report["passed"] = not failures
    except Exception as exc:
        failures.append(f"PE verification error: {type(exc).__name__}: {exc}")

    rendered = json.dumps(report, ensure_ascii=False, indent=2)
    print(rendered)
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(rendered + "\n", encoding="utf-8")
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
