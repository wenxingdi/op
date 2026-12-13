#!/usr/bin/env python3
"""On-machine VMware acceptance probe for a final x64 OP C-API DLL.

The probe never starts/stops a VM, changes foreground state, clicks, types text,
or uses the network. Optional --input performs one reversible one-pixel mouse
move through the bound C API, and only when the host cursor is over the selected
VMware client area so the original client coordinates can be restored.
"""
from __future__ import annotations

import argparse
import ctypes as C
from ctypes import wintypes as W
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import struct
import sys
import time
import traceback

SCHEMA_VERSION = 1
LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR_AND_DEFAULT_DIRS = 0x1100
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010
GA_ROOT = 2

# 同帧找图用的模板边长（像素）。必须足够大才"有内容"：8x8 的桌面贴角块只有
# 4 种颜色，8x8 纯色块还会被库的透明检测当成背景色（见 ImageSearchAlgorithms.cpp
# check_transparent），32x32 才能拿到有纹理、可与整帧唯一对应的模板。
MATCH_PATCH_SIZE = 32
# 透明检测（ImageSearchAlgorithms.cpp:291-306）的镜像常量：四角同色且该色占比
# >= 50% 但未占满全图时，模板按"透明图"只比对前景点。
TRANSPARENT_BACKGROUND_RATIO = 0.5


class ProbeError(RuntimeError):
    pass


def now_utc() -> str:
    return datetime.now(timezone.utc).isoformat()


def add_check(report: dict, name: str, status: str, **details) -> None:
    item = {"name": name, "status": status}
    item.update(details)
    report.setdefault("checks", []).append(item)
    brief = details.get("message") or details.get("result") or ""
    print(f"[{status}] {name}" + (f": {brief}" if brief else ""))


def must(report: dict, name: str, condition: bool, **details) -> None:
    add_check(report, name, "PASS" if condition else "FAIL", **details)
    if not condition:
        raise ProbeError(details.get("message", f"{name} failed"))


def copy_wide(pointer) -> str | None:
    """Copy a C API shared-buffer wchar_t* before making another API call."""
    if not pointer:
        return None
    return C.wstring_at(pointer)


def parse_int(value: str) -> int:
    return int(value, 0)


def parse_args(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dll", required=True, type=Path, help="final x64 op_c_api DLL")
    parser.add_argument("--out-dir", required=True, type=Path, help="directory for JSON and BMP evidence")
    parser.add_argument("--hwnd", type=parse_int, help="select a listed VMware window or child HWND (decimal or 0x...) ")
    parser.add_argument("--iterations", type=int, default=10, help="capture/load/free loop count (default: 10; range 1..500)")
    parser.add_argument("--input", action="store_true", help="also try a reversible one-pixel VMware mouse move")
    args = parser.parse_args(argv)
    if not 1 <= args.iterations <= 500:
        parser.error("--iterations must be in 1..500")
    return args


def file_record(path: Path) -> dict:
    path = path.resolve(strict=True)
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return {"path": str(path), "size_bytes": path.stat().st_size, "sha256": digest.hexdigest()}


def pe_record(path: Path) -> dict:
    with path.open("rb") as stream:
        dos = stream.read(64)
        if len(dos) < 64 or dos[:2] != b"MZ":
            raise ProbeError("DLL is not a valid PE image (missing MZ header)")
        pe_offset = struct.unpack_from("<I", dos, 0x3C)[0]
        stream.seek(pe_offset)
        header = stream.read(26)
    if len(header) < 26 or header[:4] != b"PE\0\0":
        raise ProbeError("DLL is not a valid PE image (missing PE signature)")
    machine = struct.unpack_from("<H", header, 4)[0]
    optional_magic = struct.unpack_from("<H", header, 24)[0]
    names = {0x014C: "I386", 0x8664: "AMD64", 0xAA64: "ARM64"}
    return {
        "machine": names.get(machine, f"UNKNOWN_0x{machine:04X}"),
        "machine_id": f"0x{machine:04X}",
        "optional_header": "PE32+" if optional_magic == 0x20B else ("PE32" if optional_magic == 0x10B else f"0x{optional_magic:04X}"),
    }


def _native_architecture(kernel32) -> int | None:
    try:
        raw = (C.c_ubyte * 64)()
        kernel32.GetNativeSystemInfo(C.byref(raw))
        return C.cast(raw, C.POINTER(W.WORD))[0]
    except Exception:
        return None


def process_bitness(kernel32, process_handle) -> dict:
    get_info = getattr(kernel32, "IsWow64Process2", None)
    if get_info is not None:
        process_machine = W.WORD()
        native_machine = W.WORD()
        get_info.argtypes = [W.HANDLE, C.POINTER(W.WORD), C.POINTER(W.WORD)]
        get_info.restype = W.BOOL
        if get_info(process_handle, C.byref(process_machine), C.byref(native_machine)):
            machine = process_machine.value or native_machine.value
            machines_32 = {0x014C, 0x01C0, 0x01C2, 0x01C4}
            machines_64 = {0x0200, 0x8664, 0xAA64, 0xA641, 0xA64E}
            bits = 32 if machine in machines_32 else (64 if machine in machines_64 else None)
            return {"bits": bits, "process_machine": f"0x{process_machine.value:04X}",
                    "native_machine": f"0x{native_machine.value:04X}", "source": "IsWow64Process2"}
    is_wow64 = W.BOOL()
    kernel32.IsWow64Process.argtypes = [W.HANDLE, C.POINTER(W.BOOL)]
    kernel32.IsWow64Process.restype = W.BOOL
    if kernel32.IsWow64Process(process_handle, C.byref(is_wow64)):
        native = _native_architecture(kernel32)
        bits = 32 if is_wow64.value else (64 if native in (9, 12) else 32)
        return {"bits": bits, "wow64": bool(is_wow64.value),
                "native_architecture_id": native, "source": "IsWow64Process/GetNativeSystemInfo"}
    return {"bits": None, "source": "unavailable", "winerror": C.get_last_error()}


def process_info(kernel32, pid: int) -> dict:
    kernel32.OpenProcess.argtypes = [W.DWORD, W.BOOL, W.DWORD]
    kernel32.OpenProcess.restype = W.HANDLE
    kernel32.QueryFullProcessImageNameW.argtypes = [W.HANDLE, W.DWORD, W.LPWSTR, C.POINTER(W.DWORD)]
    kernel32.QueryFullProcessImageNameW.restype = W.BOOL
    kernel32.CloseHandle.argtypes = [W.HANDLE]
    kernel32.CloseHandle.restype = W.BOOL
    handle = kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
    if not handle:
        return {"pid": pid, "path": None, "bitness": {"bits": None, "source": "OpenProcess failed",
                                                           "winerror": C.get_last_error()}}
    try:
        buffer = C.create_unicode_buffer(32768)
        length = W.DWORD(len(buffer))
        path = None
        if kernel32.QueryFullProcessImageNameW(handle, 0, buffer, C.byref(length)):
            path = buffer.value
        return {"pid": pid, "path": path, "bitness": process_bitness(kernel32, handle)}
    finally:
        kernel32.CloseHandle(handle)


def _rect_record(rect) -> list[int]:
    return [int(rect.left), int(rect.top), int(rect.right), int(rect.bottom)]


def _window_text(user32, hwnd: int) -> tuple[str, str]:
    title_buf = C.create_unicode_buffer(1024)
    class_buf = C.create_unicode_buffer(512)
    user32.GetWindowTextW(hwnd, title_buf, len(title_buf))
    user32.GetClassNameW(hwnd, class_buf, len(class_buf))
    return title_buf.value, class_buf.value


def is_vmware_mks_class(class_name: str | None) -> bool:
    """Mirror of op::net::vmware::IsVmwareMksClass (libop/net/VmwareBind.cpp:74-82)."""
    if not class_name:
        return False
    name = class_name.casefold()
    return name.startswith("mks") or "mksext" in name or "vmwaremks" in name


def dpi_scoped_client_size(user32, hwnd: int) -> list[int] | None:
    """GetClientRect() measured in the target window's own DPI awareness context.

    Mirrors op::win32::dpi_context_scope (libop/base/DpiContext.cpp:60-76): the
    library measures every window rect inside the target window's context. A
    DPI-unaware child (the vmware-vmx.exe guest surface) reports DPI-virtualized
    logical pixels when queried from a DPI-aware host thread, while the frames it
    BitBlts are physical pixels, so measuring in the wrong context makes the
    expected capture size wrong by dpi/96.
    """
    get_context = getattr(user32, "GetWindowDpiAwarenessContext", None)
    set_context = getattr(user32, "SetThreadDpiAwarenessContext", None)
    previous = None
    if get_context is not None and set_context is not None:
        get_context.argtypes = [W.HWND]
        get_context.restype = C.c_void_p
        set_context.argtypes = [C.c_void_p]
        set_context.restype = C.c_void_p
        target = get_context(hwnd)
        if target:
            previous = set_context(target)
    try:
        rect = W.RECT()
        if not user32.GetClientRect(hwnd, C.byref(rect)):
            return None
        return [max(0, int(rect.right - rect.left)), max(0, int(rect.bottom - rect.top))]
    finally:
        if previous:
            set_context(previous)


def resolve_guest_surface(root_hwnd: int) -> dict:
    """Resolve the window the library actually BitBlts in `vmware` display mode.

    op::net::vmware::ResolveCaptureWindow (libop/net/VmwareBind.cpp:134-152):
      * the root window itself when its class is an mks class,
      * else the FIRST mks-class descendant,
      * else the visually largest visible descendant (newer VMware builds host
        the guest frame in a differently named class).
    BindingSession uses that window to create the capture backend
    (libop/binding/BindingSession.cpp:536) and clamps requested regions to its
    client size (RectConvert, libop/binding/BindingSession.cpp:790-803), while
    GdiCapture derives width/height from GetClientRect of that same window
    (libop/capture/backends/GdiCapture.cpp:212-221).
    """
    user32 = C.WinDLL("user32", use_last_error=True)
    kernel32 = C.WinDLL("kernel32", use_last_error=True)
    user32.GetClassNameW.argtypes = [W.HWND, W.LPWSTR, C.c_int]
    user32.GetClassNameW.restype = C.c_int
    user32.GetClientRect.argtypes = [W.HWND, C.POINTER(W.RECT)]
    user32.GetClientRect.restype = W.BOOL
    user32.GetWindowRect.argtypes = [W.HWND, C.POINTER(W.RECT)]
    user32.GetWindowRect.restype = W.BOOL
    user32.IsWindowVisible.argtypes = [W.HWND]
    user32.IsWindowVisible.restype = W.BOOL
    user32.GetWindowThreadProcessId.argtypes = [W.HWND, C.POINTER(W.DWORD)]
    user32.GetWindowThreadProcessId.restype = W.DWORD
    enum_proc = C.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM)
    user32.EnumChildWindows.argtypes = [W.HWND, enum_proc, W.LPARAM]
    user32.EnumChildWindows.restype = W.BOOL

    info_cache: dict[int, dict] = {}

    def describe(hwnd: int) -> dict:
        pid = W.DWORD()
        user32.GetWindowThreadProcessId(hwnd, C.byref(pid))
        info = info_cache.get(int(pid.value))
        if info is None:
            info = process_info(kernel32, int(pid.value))
            info_cache[int(pid.value)] = info
        class_buf = C.create_unicode_buffer(256)
        user32.GetClassNameW(hwnd, class_buf, len(class_buf))
        rect = W.RECT()
        window_rect = _rect_record(rect) if user32.GetWindowRect(hwnd, C.byref(rect)) else None
        area = ((window_rect[2] - window_rect[0]) * (window_rect[3] - window_rect[1])
                if window_rect else -1)
        path = info.get("path")
        return {
            "hwnd": f"0x{hwnd:X}", "class": class_buf.value, "pid": int(pid.value),
            "process_name": Path(path).name if path else None, "process_path": path,
            "visible": bool(user32.IsWindowVisible(hwnd)), "window_rect": window_rect,
            "client_size": dpi_scoped_client_size(user32, hwnd), "window_area": area,
            "is_mks_class": is_vmware_mks_class(class_buf.value),
        }

    descendants: list[dict] = []

    @enum_proc
    def collect(child, _lparam):
        hwnd = int(child or 0)
        if hwnd:
            descendants.append(describe(hwnd))
        return True

    user32.EnumChildWindows(root_hwnd, collect, 0)
    root = describe(root_hwnd)
    resolved, method = root, "root_fallback"
    if not root["is_mks_class"]:
        mks_child = next((item for item in descendants if item["is_mks_class"]), None)
        if mks_child is not None:
            resolved, method = mks_child, "first_mks_child"
        else:
            visible = [item for item in descendants if item["visible"] and item["window_area"] > 0]
            if visible:
                resolved, method = max(visible, key=lambda item: item["window_area"]), "largest_visible_child"
    return {"root": root, "resolved": resolved, "resolution": method,
            "descendant_count": len(descendants), "descendants": descendants}


def enumerate_vmware_windows() -> tuple[list[dict], list[str]]:
    if os.name != "nt":
        raise ProbeError("VMware window enumeration is available only on Windows")
    user32 = C.WinDLL("user32", use_last_error=True)
    kernel32 = C.WinDLL("kernel32", use_last_error=True)
    user32.GetWindowThreadProcessId.argtypes = [W.HWND, C.POINTER(W.DWORD)]
    user32.GetWindowThreadProcessId.restype = W.DWORD
    user32.GetWindowTextW.argtypes = [W.HWND, W.LPWSTR, C.c_int]
    user32.GetWindowTextW.restype = C.c_int
    user32.GetClassNameW.argtypes = [W.HWND, W.LPWSTR, C.c_int]
    user32.GetClassNameW.restype = C.c_int
    user32.IsWindowVisible.argtypes = [W.HWND]
    user32.IsWindowVisible.restype = W.BOOL
    user32.GetWindowRect.argtypes = [W.HWND, C.POINTER(W.RECT)]
    user32.GetWindowRect.restype = W.BOOL
    user32.GetClientRect.argtypes = [W.HWND, C.POINTER(W.RECT)]
    user32.GetClientRect.restype = W.BOOL
    user32.GetAncestor.argtypes = [W.HWND, W.UINT]
    user32.GetAncestor.restype = W.HWND
    get_dpi = getattr(user32, "GetDpiForWindow", None)
    if get_dpi is not None:
        get_dpi.argtypes = [W.HWND]
        get_dpi.restype = W.UINT
    enum_proc = C.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM)
    user32.EnumWindows.argtypes = [enum_proc, W.LPARAM]
    user32.EnumWindows.restype = W.BOOL
    user32.EnumChildWindows.argtypes = [W.HWND, enum_proc, W.LPARAM]
    user32.EnumChildWindows.restype = W.BOOL

    info_cache = {}
    candidates = []
    errors = []
    seen = set()

    def get_pid(hwnd: int) -> int:
        pid = W.DWORD()
        user32.GetWindowThreadProcessId(hwnd, C.byref(pid))
        return int(pid.value)

    def describe(hwnd: int, root: int, is_child: bool) -> dict | None:
        if hwnd in seen:
            return None
        seen.add(hwnd)
        pid = get_pid(hwnd)
        if not pid:
            return None
        info = info_cache.get(pid)
        if info is None:
            info = process_info(kernel32, pid)
            info_cache[pid] = info
        image_path = info.get("path")
        if not image_path or Path(image_path).name.casefold() != "vmware.exe":
            return None
        title, class_name = _window_text(user32, hwnd)
        client = W.RECT()
        client_size = None
        if user32.GetClientRect(hwnd, C.byref(client)):
            client_size = [max(0, int(client.right - client.left)), max(0, int(client.bottom - client.top))]
        rect = W.RECT()
        window_rect = _rect_record(rect) if user32.GetWindowRect(hwnd, C.byref(rect)) else None
        dpi = int(get_dpi(hwnd)) if get_dpi is not None else None
        return {
            "hwnd": f"0x{hwnd:X}", "_hwnd": hwnd,
            "root_hwnd": f"0x{root:X}", "_root_hwnd": root,
            "is_child": is_child, "pid": pid, "process_path": image_path,
            "process_bitness": info["bitness"], "title": title, "class": class_name,
            "visible": bool(user32.IsWindowVisible(hwnd)), "window_rect": window_rect,
            "client_size": client_size, "dpi": dpi,
        }

    @enum_proc
    def top_callback(hwnd, _lparam):
        hwnd_value = int(hwnd or 0)
        if not hwnd_value:
            return True
        top = describe(hwnd_value, hwnd_value, False)
        if top is None:
            return True
        candidates.append(top)

        @enum_proc
        def child_callback(child, _child_lparam):
            child_value = int(child or 0)
            child_info = describe(child_value, hwnd_value, True) if child_value else None
            if child_info is not None:
                candidates.append(child_info)
            return True

        user32.EnumChildWindows(hwnd_value, child_callback, 0)
        return True

    if not user32.EnumWindows(top_callback, 0):
        errors.append(f"EnumWindows failed: winerror={C.get_last_error()}")
    return candidates, errors


def public_window(record: dict) -> dict:
    return {key: value for key, value in record.items() if not key.startswith("_")}


def choose_window(candidates: list[dict], requested_hwnd: int | None) -> dict:
    print("VMware windows (top-level and child windows):")
    for index, item in enumerate(candidates):
        kind = "child" if item["is_child"] else "top"
        size = item.get("client_size")
        print(f"  [{index}] {kind} hwnd={item['hwnd']} root={item['root_hwnd']} pid={item['pid']} "
              f"client={size} visible={item['visible']} class={item['class']!r} title={item['title']!r}")
    if requested_hwnd is not None:
        for item in candidates:
            if item["_hwnd"] == requested_hwnd:
                return item
        raise ProbeError(f"--hwnd 0x{requested_hwnd:X} is not a listed vmware.exe window/child")
    top_level = [item for item in candidates if not item["is_child"]]
    if len(top_level) == 1:
        print(f"Selecting the only vmware.exe top-level window: {top_level[0]['hwnd']}")
        return top_level[0]
    if not sys.stdin.isatty():
        raise ProbeError("multiple VMware windows found; pass --hwnd to select one")
    while True:
        raw = input(f"Select window index [0..{len(candidates) - 1}]: ").strip()
        try:
            index = int(raw, 10)
        except ValueError:
            print("Enter one of the listed numeric indices.")
            continue
        if 0 <= index < len(candidates):
            return candidates[index]
        print("Index is outside the listed range.")


class PROCESS_MEMORY_COUNTERS_EX(C.Structure):
    _fields_ = [
        ("cb", W.DWORD), ("PageFaultCount", W.DWORD),
        ("PeakWorkingSetSize", C.c_size_t), ("WorkingSetSize", C.c_size_t),
        ("QuotaPeakPagedPoolUsage", C.c_size_t), ("QuotaPagedPoolUsage", C.c_size_t),
        ("QuotaPeakNonPagedPoolUsage", C.c_size_t), ("QuotaNonPagedPoolUsage", C.c_size_t),
        ("PagefileUsage", C.c_size_t), ("PeakPagefileUsage", C.c_size_t),
        ("PrivateUsage", C.c_size_t),
    ]


def current_process_snapshot() -> dict:
    kernel32 = C.WinDLL("kernel32", use_last_error=True)
    psapi = C.WinDLL("psapi", use_last_error=True)
    kernel32.GetCurrentProcess.argtypes = []
    kernel32.GetCurrentProcess.restype = W.HANDLE
    kernel32.GetProcessHandleCount.argtypes = [W.HANDLE, C.POINTER(W.DWORD)]
    kernel32.GetProcessHandleCount.restype = W.BOOL
    psapi.GetProcessMemoryInfo.argtypes = [W.HANDLE, C.POINTER(PROCESS_MEMORY_COUNTERS_EX), W.DWORD]
    psapi.GetProcessMemoryInfo.restype = W.BOOL
    process = kernel32.GetCurrentProcess()
    handle_count = W.DWORD()
    handle_ok = bool(kernel32.GetProcessHandleCount(process, C.byref(handle_count)))
    counters = PROCESS_MEMORY_COUNTERS_EX()
    counters.cb = C.sizeof(counters)
    memory_ok = bool(psapi.GetProcessMemoryInfo(process, C.byref(counters), counters.cb))
    return {
        "handle_count": int(handle_count.value) if handle_ok else None,
        "working_set_bytes": int(counters.WorkingSetSize) if memory_ok else None,
        "private_bytes": int(counters.PrivateUsage) if memory_ok else None,
        "memory_query_ok": memory_ok,
        "handle_query_ok": handle_ok,
        "winerror": None if memory_ok and handle_ok else C.get_last_error(),
    }


class CApi:
    def __init__(self, dll_path: Path):
        self.dll_directory = os.add_dll_directory(str(dll_path.parent))
        self.lib = None
        self.handle = None
        self.bound = False
        self.image_handles: set[str] = set()
        try:
            self.lib = C.WinDLL(str(dll_path), winmode=LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR_AND_DEFAULT_DIRS)
            pointer = C.c_void_p
            wide = C.c_wchar_p
            integer = C.c_int
            int_pointer = C.POINTER(integer)

            def bind(name, restype, *argtypes):
                function = getattr(self.lib, name)
                function.restype = restype
                function.argtypes = list(argtypes)
                return function

            self.destroy = bind("OpDestroy", None, pointer)
            self.create = bind("OpCreate", pointer)
            self.get_last_error = bind("OpGetLastError", integer, pointer)
            self.get_last_error_string = bind("OpGetLastErrorString", pointer, pointer)
            self.bind_window = bind("OpBindWindow", integer, pointer, C.c_size_t, wide, wide, wide, integer)
            self.unbind_window = bind("OpUnBindWindow", integer, pointer)
            self.is_bind = bind("OpIsBind", integer, pointer)
            self.get_display_method = bind("OpGetDisplayMethod", pointer, pointer)
            self.get_client_size = bind("OpGetClientSize", integer, pointer, C.c_size_t, int_pointer, int_pointer)
            self.get_dpi = bind("OpGetDPI", integer, pointer)
            self.get_screen_width = bind("OpGetScreenWidth", integer, pointer)
            self.get_screen_height = bind("OpGetScreenHeight", integer, pointer)
            self.capture = bind("OpCapture", integer, pointer, integer, integer, integer, integer, wide)
            self.load_bmp = bind("OpLoadImageBmp", pointer, pointer, pointer, integer)
            self.free_image = bind("OpFreeImage", integer, pointer, wide)
            self.free_all_images = bind("OpFreeAllImages", integer, pointer)
            self.get_image_size = bind("OpGetImageSize", integer, pointer, wide, int_pointer, int_pointer, int_pointer)
            self.get_image_data = bind("OpGetImageData", integer, pointer, wide, wide, pointer, integer)
            self.crop_image = bind("OpCropImage", pointer, pointer, wide, integer, integer, integer, integer)
            self.get_image_count = bind("OpGetImageCount", integer, pointer)
            self.find_pic_mem = bind("OpFindPicFromMem", integer, pointer, wide, integer, integer, integer, integer,
                                     wide, wide, C.c_double, integer, int_pointer, int_pointer)
            self.find_pic_ex_mem = bind("OpFindPicExFromMem", wide, pointer, wide, integer, integer, integer,
                                        integer, wide, wide, C.c_double, integer)
            self.find_color_mem = bind("OpFindColorFromMem", integer, pointer, wide, integer, integer, integer, integer,
                                       wide, C.c_double, integer, int_pointer, int_pointer)
            self.get_color_mem = bind("OpGetColorFromMem", pointer, pointer, wide, integer, integer)
            self.ocr_mem = bind("OpOcrFromMemEx2", pointer, pointer, wide, integer, integer, integer, integer,
                                wide, C.c_double)
            self.get_cursor_pos = bind("OpGetCursorPos", integer, pointer, int_pointer, int_pointer)
            self.move_to = bind("OpMoveTo", integer, pointer, integer, integer)
            self.handle = self.create()
            if not self.handle:
                raise ProbeError("OpCreate returned a null handle")
        except Exception:
            if self.handle and self.lib is not None:
                try:
                    self.destroy(self.handle)
                except Exception:
                    pass
            self.dll_directory.close()
            raise

    def error_info(self) -> dict:
        code = int(self.get_last_error(self.handle))
        text = copy_wide(self.get_last_error_string(self.handle))
        return {"last_error": code, "last_error_string": text}

    def load_image(self, data: bytes) -> str | None:
        buffer = C.create_string_buffer(data)
        # Copy the shared C API return buffer immediately, before another C API call.
        image_handle = copy_wide(self.load_bmp(self.handle, C.cast(buffer, C.c_void_p), len(data)))
        if image_handle:
            self.image_handles.add(image_handle)
        return image_handle

    def image_size(self, image_handle: str) -> tuple[int, int, int] | None:
        width, height, channels = C.c_int(), C.c_int(), C.c_int()
        ret = self.get_image_size(self.handle, image_handle, C.byref(width), C.byref(height), C.byref(channels))
        return (width.value, height.value, channels.value) if ret == 1 else None

    def image_data(self, image_handle: str, fmt: str, capacity: int) -> bytes:
        buffer = C.create_string_buffer(capacity)
        written = int(self.get_image_data(self.handle, image_handle, fmt, C.cast(buffer, C.c_void_p), capacity))
        if written <= 0 or written > capacity:
            raise ProbeError(f"OpGetImageData({fmt}) returned invalid byte count {written}/{capacity}")
        return buffer.raw[:written]

    def free_one(self, image_handle: str) -> int:
        ret = int(self.free_image(self.handle, image_handle))
        if ret == 1:
            self.image_handles.discard(image_handle)
        return ret

    def close(self) -> list[dict]:
        results = []
        if self.handle:
            for image_handle in list(self.image_handles):
                try:
                    ret = int(self.free_image(self.handle, image_handle))
                    results.append({"operation": "OpFreeImage", "image_handle": image_handle, "ret": ret,
                                    "status": "PASS" if ret == 1 else "FAIL"})
                    if ret == 1:
                        self.image_handles.discard(image_handle)
                except Exception as exc:
                    results.append({"operation": "OpFreeImage", "image_handle": image_handle,
                                    "status": "FAIL", "error": str(exc)})
            if self.bound:
                try:
                    ret = int(self.unbind_window(self.handle))
                    results.append({"operation": "OpUnBindWindow", "ret": ret,
                                    "status": "PASS" if ret == 1 else "FAIL"})
                except Exception as exc:
                    results.append({"operation": "OpUnBindWindow", "status": "FAIL", "error": str(exc)})
            try:
                self.destroy(self.handle)
                results.append({"operation": "OpDestroy", "status": "PASS"})
            except Exception as exc:
                results.append({"operation": "OpDestroy", "status": "FAIL", "error": str(exc)})
            self.handle = None
        try:
            self.dll_directory.close()
            results.append({"operation": "close_dll_directory", "status": "PASS"})
        except Exception as exc:
            results.append({"operation": "close_dll_directory", "status": "FAIL", "error": str(exc)})
        return results


def bmp_info(data: bytes) -> dict:
    if len(data) < 54 or data[:2] != b"BM":
        raise ProbeError("capture output is not a BMP file")
    pixel_offset = struct.unpack_from("<I", data, 10)[0]
    dib_size = struct.unpack_from("<I", data, 14)[0]
    if dib_size < 40 or 14 + dib_size > len(data):
        raise ProbeError(f"unsupported/truncated BMP DIB header ({dib_size} bytes)")
    width, signed_height = struct.unpack_from("<ii", data, 18)
    planes, bits_per_pixel = struct.unpack_from("<HH", data, 26)
    compression = struct.unpack_from("<I", data, 30)[0]
    if width <= 0 or signed_height == 0 or planes != 1:
        raise ProbeError("BMP has invalid dimensions or planes")
    return {
        "width": width, "height": abs(signed_height), "top_down": signed_height < 0,
        "bits_per_pixel": bits_per_pixel, "compression": compression,
        "pixel_offset": pixel_offset, "file_size_bytes": len(data),
        "sha256": hashlib.sha256(data).hexdigest(),
    }


def pixel_statistics(raw_bgra: bytes, width: int, height: int) -> dict:
    expected = width * height * 4
    if len(raw_bgra) != expected:
        raise ProbeError(f"raw BGRA length mismatch: {len(raw_bgra)} != {expected}")
    count = width * height
    sums = [0, 0, 0]
    non_black = 0
    sample_stride = max(1, count // 100_000)
    unique_sample = set()
    sample_count = 0
    for pixel_index in range(count):
        offset = pixel_index * 4
        b, g, r = raw_bgra[offset], raw_bgra[offset + 1], raw_bgra[offset + 2]
        sums[0] += r
        sums[1] += g
        sums[2] += b
        if r or g or b:
            non_black += 1
        if pixel_index % sample_stride == 0:
            unique_sample.add((r, g, b))
            sample_count += 1
    return {
        "pixels": count,
        "non_black_pixels": non_black,
        "non_black_ratio": non_black / count,
        "mean_rgb": [round(channel / count, 3) for channel in sums],
        "sample_stride_pixels": sample_stride,
        "sampled_pixels": sample_count,
        "sampled_unique_rgb": len(unique_sample),
        "raw_bgra_sha256": hashlib.sha256(raw_bgra).hexdigest(),
        "top_left_rgb": [raw_bgra[2], raw_bgra[1], raw_bgra[0]],
    }


def export_bmp(api: CApi, image_handle: str, width: int, height: int, path: Path) -> dict:
    capacity = width * height * 4 + 54
    data = api.image_data(image_handle, "bmp", capacity)
    info = bmp_info(data)
    if info["width"] != width or info["height"] != height:
        raise ProbeError(f"exported BMP size {info['width']}x{info['height']} != {width}x{height}")
    path.write_bytes(data)
    return {"path": str(path.resolve()), "size_bytes": len(data), "sha256": hashlib.sha256(data).hexdigest(),
            "bmp": info}


def bmp_alpha_report(path: Path) -> dict:
    """Report the alpha bytes of a 32bpp BMP exported through the C API.

    GDI/BitBlt leaves the destination alpha byte untouched, so a raw screen grab
    can carry alpha 0. The library normalises images to 4-channel BGRA and its
    find-pic template builder inspects the alpha channel, so the probe must
    prove what alpha the template actually has instead of assuming it (the
    earlier "alpha 0 makes the template transparent" hypothesis is testable
    this way: alpha alone does not trigger the transparent path, corner colours
    do - see library_transparency_heuristic below).
    """
    data = path.read_bytes()
    info = bmp_info(data)
    if info["bits_per_pixel"] != 32:
        return {"bits_per_pixel": info["bits_per_pixel"], "decoded": False,
                "note": "only 32bpp templates are alpha-inspected"}
    offset = info["pixel_offset"]
    stride = info["width"] * 4
    total = 0
    opaque = 0
    alpha_values = set()
    for row in range(info["height"]):
        start = offset + row * stride
        line = data[start:start + stride]
        for index in range(3, len(line), 4):
            value = line[index]
            alpha_values.add(value)
            total += 1
            if value == 255:
                opaque += 1
    return {"bits_per_pixel": 32, "decoded": True, "pixels": total,
            "alpha_values": sorted(alpha_values)[:8],
            "alpha_min": min(alpha_values) if alpha_values else None,
            "alpha_max": max(alpha_values) if alpha_values else None,
            "opaque_ratio": round(opaque / total, 6) if total else None,
            "fully_opaque": alpha_values == {255},
            "top_down": info["top_down"]}


def library_transparency_heuristic(raw_bgra: bytes, width: int, ox: int, oy: int,
                                   pw: int, ph: int) -> dict:
    """Replicate the library's template transparency detection for diagnosis.

    op/libop/image/ImageSearchAlgorithms.cpp:291-306 check_transparent():
    the four corners must be the same colour AND that colour must cover at
    least half (but not all) of the template; only then is the template treated
    as a transparent image and matched on foreground points alone. Recording the
    verdict tells the report which matching path the library took.
    """
    if pw < 2 or ph < 2:
        return {"transparent_count": 0, "reason": "template smaller than 2x2"}

    def pixel(x: int, y: int) -> bytes:
        offset = (y * width + x) * 4
        return raw_bgra[offset:offset + 4]

    corners = [pixel(ox, oy), pixel(ox + pw - 1, oy), pixel(ox, oy + ph - 1),
               pixel(ox + pw - 1, oy + ph - 1)]
    if len(set(corners)) != 1:
        return {"transparent_count": 0, "reason": "corners differ",
                "corner_bgra": [list(corner) for corner in corners]}
    background = corners[0]
    same = 0
    for y in range(oy, oy + ph):
        base = y * width * 4
        for x in range(ox, ox + pw):
            offset = base + x * 4
            if raw_bgra[offset:offset + 4] == background:
                same += 1
    total = pw * ph
    transparent = same if total * TRANSPARENT_BACKGROUND_RATIO <= same < total else 0
    return {"transparent_count": transparent, "background_bgra": list(background),
            "background_ratio": round(same / total, 4),
            "path": "transparent_point_match" if transparent else "gray_template_match",
            "rule": "libop/image/ImageSearchAlgorithms.cpp:291-306"}


def patch_candidates(raw_bgra: bytes, width: int, height: int, patch: int,
                     min_distinct: int = 16, limit: int = 6) -> list[dict]:
    """Rank textured patch origins for the same-frame find-pic template.

    Row-major scan with a coarse step; a block qualifies only when it has enough
    distinct colours, so the template is never a flat colour (a uniform template
    is both unrepresentative and prone to the transparent-image path). Origin
    (0,0) wins ties because it is the first position in the library's own scan
    order (dir=0), which keeps the expected coordinate deterministic even when
    the pattern also occurs later in the frame.
    """
    pw, ph = min(patch, width), min(patch, height)
    if pw < 2 or ph < 2:
        return []
    step = max(8, patch // 2)
    candidates = []
    for oy in range(0, max(1, height - ph + 1), step):
        for ox in range(0, max(1, width - pw + 1), step):
            distinct = set()
            for y in range(oy, oy + ph, 2):
                base = y * width * 4
                for x in range(ox, ox + pw, 2):
                    offset = base + x * 4
                    distinct.add(raw_bgra[offset:offset + 3])
                    if len(distinct) >= min_distinct:
                        break
                if len(distinct) >= min_distinct:
                    break
            if len(distinct) < min_distinct:
                continue
            verdict = library_transparency_heuristic(raw_bgra, width, ox, oy, pw, ph)
            score = len(distinct) + (0 if verdict.get("transparent_count") else 1000)
            candidates.append({"origin": [ox, oy], "patch_size": [pw, ph],
                               "sampled_distinct_rgb": len(distinct), "score": score,
                               "transparency": verdict})
            if len(candidates) >= limit:
                return candidates
    return candidates


def find_pic_ex_hits(api: CApi, image_handle: str, width: int, height: int,
                     template_path: Path, sim: float = 1.0, delta_color: str = "000000",
                     direction: int = 0) -> list[list[int]]:
    """All hit coordinates reported by OpFindPicExFromMem ("name,x,y|name,x,y")."""
    raw = copy_wide(api.find_pic_ex_mem(api.handle, image_handle, 0, 0, width, height,
                                        str(template_path.resolve()), delta_color, sim, direction))
    hits = []
    if not raw:
        return hits
    for part in raw.split("|"):
        fields = [field for field in part.split(",") if field != ""]
        if len(fields) >= 3:
            try:
                hits.append([int(fields[-2]), int(fields[-1])])
            except ValueError:
                continue
    return hits


def _record_free(report: dict, api: CApi, image_handle: str, label: str) -> None:
    ret = api.free_one(image_handle)
    add_check(report, label, "PASS" if ret == 1 else "FAIL", ret=ret, image_handle=image_handle)


def capture_file(api: CApi, path: Path, width: int, height: int) -> tuple[float, bytes, dict]:
    started = time.perf_counter()
    ret = int(api.capture(api.handle, 0, 0, width, height, str(path)))
    elapsed_ms = (time.perf_counter() - started) * 1000.0
    if ret != 1:
        raise ProbeError(f"OpCapture returned {ret}: {api.error_info()}")
    if not path.is_file():
        raise ProbeError("OpCapture returned success but did not create the BMP")
    data = path.read_bytes()
    info = bmp_info(data)
    return elapsed_ms, data, info


def capture_size_stability(report: dict, loop: list[dict]) -> dict:
    """Every captured frame must be non-empty and keep the initial capture's size.

    A capture path that silently returns a zero-sized or wobbling frame still
    satisfies every "ret == 1" check, so the loop samples are compared with the
    initial capture AND with the resolved guest-surface size.
    """
    expectation = report.get("capture_size_expectation", {})
    expected = expectation.get("resolved_client_size")
    initial = report.get("primary_capture", {}).get("capture_bmp")
    initial_size = [initial["width"], initial["height"]] if initial else None
    sizes = [[item["bmp"]["width"], item["bmp"]["height"]] for item in loop if item.get("bmp")]
    zero_sized = [size for size in sizes if size[0] <= 0 or size[1] <= 0]
    mismatched = [size for size in sizes if size != initial_size]
    distinct = sorted({tuple(size) for size in sizes})
    ok = (bool(sizes) and not zero_sized and not mismatched
          and (expected is None or initial_size == list(expected)))
    result = {"status": "PASS" if ok else "FAIL",
              "expected_capture_size": expected,
              "initial_capture_size": initial_size,
              "iterations_sampled": len(sizes),
              "distinct_sizes": [list(size) for size in distinct],
              "zero_sized_samples": zero_sized[:5],
              "size_mismatches": mismatched[:5]}
    add_check(report, "capture_size_stable_across_iterations", result["status"],
              **{key: value for key, value in result.items() if key != "status"})
    return result


def run_memory_checks(api: CApi, report: dict, capture_path: Path, template_path: Path,
                      capture_width: int, capture_height: int) -> dict:
    expectation = report.get("capture_size_expectation", {})
    expected_size = expectation.get("resolved_client_size")
    expected_source = expectation.get("source")
    capture_ms, bmp_bytes, file_bmp = capture_file(api, capture_path, capture_width, capture_height)
    add_check(report, "initial_capture", "PASS", ret=1, elapsed_ms=round(capture_ms, 3),
              path=str(capture_path.resolve()), bmp=file_bmp)
    captured_size = [file_bmp["width"], file_bmp["height"]]
    # 期望尺寸是"库实际抓取的那个窗口"的 client 尺寸，不是宿主窗口客户区：
    # vmware 显示模式下 BindingSession 在 ResolveCaptureWindow() 解析出的客户机画面
    # 窗口上建 capture 后端（libop/net/VmwareBind.cpp:134-152、
    # libop/binding/BindingSession.cpp:536），RectConvert 再把请求区域 clamp 到它的
    # get_width()/height()（BindingSession.cpp:790-803），而 GdiCapture 的宽高来自该
    # 窗口的 GetClientRect（libop/capture/backends/GdiCapture.cpp:212-221）。
    # 于是"请求 1368x902 得到 1366x768"= 客户机桌面分辨率，属预期。
    expected_ok = bool(expected_size) and expected_size[0] > 0 and expected_size[1] > 0
    capture_size_ok = expected_ok and captured_size == list(expected_size)
    add_check(report, "capture_matches_client_dimensions", "PASS" if capture_size_ok else "FAIL",
              captured_bmp_size=captured_size,
              expected_capture_size=expected_size,
              expected_capture_source=expected_source,
              requested_client_size=[capture_width, capture_height],
              c_api_client_size=expectation.get("c_api_client_size"),
              bound_window_client_size=expectation.get("bound_window_client_size"),
              host_window_client_size=expectation.get("host_window_client_size"),
              note=("expected size is the resolved VMware guest-surface window client size; in "
                    "vmware display mode the library BitBlts the guest desktop window, not the "
                    "host window frame"))
    add_check(report, "host_window_client_size", "INFO",
              host_window_client_size=expectation.get("host_window_client_size"),
              bound_window_client_size=expectation.get("bound_window_client_size"),
              requested_client_size=[capture_width, capture_height],
              captured_bmp_size=captured_size,
              note=("host-side client rect of the bound VMware window, recorded for context; it "
                    "differs from the captured guest desktop by design in vmware display mode"))
    image = api.load_image(bmp_bytes)
    if not image:
        info = api.error_info()
        add_check(report, "load_capture_to_memory", "FAIL", **info)
        raise ProbeError(f"OpLoadImageBmp failed: {info}")
    add_check(report, "load_capture_to_memory", "PASS", image_handle=image, input_bytes=len(bmp_bytes))
    crop = None
    image_size = api.image_size(image)
    if image_size is None:
        add_check(report, "memory_image_size", "FAIL", image_handle=image)
        raise ProbeError("OpGetImageSize failed for captured BMP")
    width, height, channels = image_size
    size_ok = width == file_bmp["width"] and height == file_bmp["height"] and channels == 4
    add_check(report, "memory_image_size", "PASS" if size_ok else "FAIL", width=width, height=height,
              channels=channels, bmp_width=file_bmp["width"], bmp_height=file_bmp["height"])
    if width <= 0 or height <= 0:
        raise ProbeError("captured image has empty dimensions")
    raw = api.image_data(image, "raw", width * height * 4)
    stats = pixel_statistics(raw, width, height)
    add_check(report, "capture_pixel_statistics", "PASS", **stats)
    # "ret == 1" 不等于截到了内容：Blank/黑帧也会返回成功，所以这里对内容本身断言。
    content_ok = stats["non_black_ratio"] >= 0.5 and stats["sampled_unique_rgb"] >= 128
    add_check(report, "capture_content_non_empty", "PASS" if content_ok else "FAIL",
              non_black_ratio=stats["non_black_ratio"], sampled_unique_rgb=stats["sampled_unique_rgb"],
              thresholds={"non_black_ratio_min": 0.5, "sampled_unique_rgb_min": 128},
              note=("a black/blank frame or a frame with a handful of colours means the capture did "
                    "not reach the guest desktop even though OpCapture returned 1"))

    pic_result = {"status": "INFO", "skipped": True}
    patch_width, patch_height = min(MATCH_PATCH_SIZE, width), min(MATCH_PATCH_SIZE, height)
    try:
        candidates = patch_candidates(raw, width, height, MATCH_PATCH_SIZE)
        if not candidates:
            candidates = patch_candidates(raw, width, height, MATCH_PATCH_SIZE, min_distinct=4)
        if not candidates:
            raise ProbeError("no textured patch candidate found in the captured frame")
        # 先挑一个"在整帧里只命中一次"的纹理块，这样同帧比对既有唯一解、又不是纯色：
        # 纯色模板既代表不了真实画面，也容易落进库的透明图匹配分支。
        chosen = None
        selection_attempts = []
        for candidate in candidates[:5]:
            attempt_ox, attempt_oy = candidate["origin"]
            probe_crop = copy_wide(api.crop_image(api.handle, image, attempt_ox, attempt_oy,
                                                  attempt_ox + patch_width, attempt_oy + patch_height))
            if not probe_crop:
                selection_attempts.append({"origin": candidate["origin"], "error": "OpCropImage failed"})
                continue
            api.image_handles.add(probe_crop)
            try:
                export_bmp(api, probe_crop, patch_width, patch_height, template_path)
                attempt_hits = find_pic_ex_hits(api, image, width, height, template_path)
                selection_attempts.append({"origin": candidate["origin"],
                                           "hit_count": len(attempt_hits), "hits": attempt_hits[:8],
                                           "sampled_distinct_rgb": candidate["sampled_distinct_rgb"]})
                if len(attempt_hits) == 1:
                    chosen = candidate
                    break
            except Exception as exc:
                selection_attempts.append({"origin": candidate["origin"], "error": str(exc)})
            finally:
                try:
                    api.free_one(probe_crop)
                except Exception:
                    api.image_handles.discard(probe_crop)
        if chosen is None:
            chosen = candidates[0]
        patch_x, patch_y = chosen["origin"]
        crop = copy_wide(api.crop_image(api.handle, image, patch_x, patch_y,
                                        patch_x + patch_width, patch_y + patch_height))
        if not crop:
            raise ProbeError("OpCropImage returned an empty handle")
        api.image_handles.add(crop)
        try:
            template = export_bmp(api, crop, patch_width, patch_height, template_path)
            template_alpha = bmp_alpha_report(template_path)
            x, y = C.c_int(-1), C.c_int(-1)
            # OpFindPicFromMem 返回的是"命中模板的序号"，不是布尔：
            # op_c_api.cpp:146-152 的 ret 取 op.FindPicFromMem(...) 的返回值，
            # 而 OpMemImage.cpp:63-89 的注释写明这是大漠索引语义 —— 命中第 0 个模板
            # ret==0，未命中才是 -1。旧断言 `ret == 1` 把成功当成失败。
            ret = int(api.find_pic_mem(api.handle, image, 0, 0, width, height, str(template_path.resolve()),
                                       "000000", 1.0, 0, C.byref(x), C.byref(y)))
            matched = ret >= 0
            hits = []
            hit_error = None
            try:
                hits = find_pic_ex_hits(api, image, width, height, template_path)
            except Exception as exc:
                hit_error = str(exc)
            coordinate_ok = matched and [x.value, y.value] == [patch_x, patch_y]
            pic_result = {"status": "PASS" if coordinate_ok else "FAIL",
                          "ret": ret, "matched_template_index": ret, "found": matched,
                          "x": x.value, "y": y.value, "expected": [patch_x, patch_y],
                          "template": template, "region": [0, 0, width, height], "sim": 1.0,
                          "dir": 0, "same_frame_source": True,
                          "ret_contract": ("OpFindPicFromMem returns the matched template index "
                                           "(-1 = not found), not a boolean; 0 = first template"),
                          "patch": {"origin": [patch_x, patch_y],
                                    "size": [patch_width, patch_height],
                                    "sampled_distinct_rgb": chosen["sampled_distinct_rgb"],
                                    "library_transparency": chosen["transparency"],
                                    "selection_attempts": selection_attempts},
                          "template_alpha": template_alpha,
                          "hit_count": None if hit_error else len(hits),
                          "hits_sample": None if hit_error else hits[:8],
                          "hit_query_error": hit_error}
            add_check(report, "same_frame_memory_findpic", pic_result["status"],
                      **{key: value for key, value in pic_result.items() if key != "status"})
            add_check(report, "same_frame_findpic_hits", "INFO",
                      hit_count=pic_result["hit_count"], hits=pic_result["hits_sample"],
                      expected_origin=[patch_x, patch_y], unique_match=pic_result["hit_count"] == 1,
                      error=hit_error,
                      note=("OpFindPicExFromMem enumerates every hit; exactly one hit means the "
                            "chosen patch content is unique in the frame"))
        except Exception as exc:
            pic_result = {"status": "FAIL", "error": str(exc)}
            add_check(report, "same_frame_memory_findpic", "FAIL", error=str(exc))

        try:
            color = copy_wide(api.get_color_mem(api.handle, crop, 0, 0))
            if not color:
                raise ProbeError("OpGetColorFromMem returned an empty color for the same-frame crop")
            x, y = C.c_int(-1), C.c_int(-1)
            ret = int(api.find_color_mem(api.handle, crop, 0, 0, 0, 0, color, 1.0, 0,
                                         C.byref(x), C.byref(y)))
            passed = ret == 1 and x.value == 0 and y.value == 0
            add_check(report, "same_frame_memory_findcolor", "PASS" if passed else "FAIL", ret=ret,
                      color=color, x=x.value, y=y.value, expected=[0, 0], region=[0, 0, 0, 0],
                      search_image="same_frame_crop", crop_size=[patch_width, patch_height],
                      crop_origin=[patch_x, patch_y],
                      sim=1.0, dir=0, same_frame_source=True)
        except Exception as exc:
            add_check(report, "same_frame_memory_findcolor", "FAIL", error=str(exc))
    except Exception as exc:
        pic_result = {"status": "FAIL", "error": str(exc)}
        add_check(report, "same_frame_memory_findpic", "FAIL", error=str(exc))
        add_check(report, "same_frame_memory_findcolor", "FAIL", error=str(exc))
    finally:
        if crop:
            try:
                _record_free(report, api, crop, "free_crop_image")
            except Exception as exc:
                add_check(report, "free_crop_image", "FAIL", error=str(exc))

    try:
        ocr = copy_wide(api.ocr_mem(api.handle, image, 0, 0, 0, 0, "000000", 0.9))
        add_check(report, "onnx_ocr_raw_output", "INFO", raw_output=ocr,
                  region=[0, 0, 0, 0], color="000000", sim=0.9,
                  note="recorded actual C-API output; no expected OCR text was asserted")
    except Exception as exc:
        add_check(report, "onnx_ocr_raw_output", "INFO", raw_output=None, error=str(exc),
                  note="OCR was attempted; output unavailable and no expected text was asserted")

    try:
        _record_free(report, api, image, "free_capture_image")
    except Exception as exc:
        add_check(report, "free_capture_image", "FAIL", error=str(exc))
    return {"capture_ms": round(capture_ms, 3), "capture_file": str(capture_path.resolve()),
            "capture_bmp": file_bmp, "memory_image": {"handle": image, "width": width, "height": height,
                                                       "channels": channels},
            "pixel_statistics": stats, "findpic": pic_result}


def run_capture_loop(api: CApi, report: dict, captures_dir: Path, iterations: int,
                     width: int, height: int) -> list[dict]:
    results = []
    baseline_count = int(api.get_image_count(api.handle))
    report["loop_baseline_image_count"] = baseline_count
    for index in range(1, iterations + 1):
        path = captures_dir / f"loop_{index:03d}.bmp"
        before_count = int(api.get_image_count(api.handle))
        before_process = current_process_snapshot()
        item = {"iteration": index, "image_count_before": before_count, "process_before": before_process}
        status = "PASS"
        try:
            capture_ms, bmp_bytes, info = capture_file(api, path, width, height)
            item.update(capture_ms=round(capture_ms, 3), bmp=info, bmp_size_bytes=len(bmp_bytes))
            load_started = time.perf_counter()
            image = api.load_image(bmp_bytes)
            item["load_ms"] = round((time.perf_counter() - load_started) * 1000.0, 3)
            if not image:
                raise ProbeError(f"OpLoadImageBmp failed: {api.error_info()}")
            item["image_handle"] = image
            item["image_count_after_load"] = int(api.get_image_count(api.handle))
            item["image_count_incremented_by_one"] = item["image_count_after_load"] == before_count + 1
            if not item["image_count_incremented_by_one"]:
                raise ProbeError("image registry count did not increase by one after image load")
            image_size = api.image_size(image)
            if not image_size or image_size[0] != info["width"] or image_size[1] != info["height"]:
                raise ProbeError(f"loop image size mismatch: {image_size} vs {info}")
            free_started = time.perf_counter()
            free_ret = api.free_one(image)
            item["free_ms"] = round((time.perf_counter() - free_started) * 1000.0, 3)
            item["free_ret"] = free_ret
            item["image_count_after_free"] = int(api.get_image_count(api.handle))
            if free_ret != 1:
                raise ProbeError(f"OpFreeImage returned {free_ret}")
            if item["image_count_after_free"] != before_count:
                raise ProbeError("image registry count did not return to its pre-iteration value")
        except Exception as exc:
            status = "FAIL"
            item["error"] = str(exc)
            for image in list(api.image_handles):
                try:
                    api.free_one(image)
                except Exception:
                    pass
        item["process_after"] = current_process_snapshot()
        item["status"] = status
        results.append(item)
        add_check(report, f"capture_loop_{index:03d}", status,
                  capture_ms=item.get("capture_ms"), image_count_after_free=item.get("image_count_after_free"),
                  error=item.get("error"))
    final_count = int(api.get_image_count(api.handle))
    report["loop_final_image_count"] = final_count
    add_check(report, "image_registry_loop_stability", "PASS" if final_count == baseline_count else "FAIL",
              baseline=baseline_count, final=final_count)
    return results


def reversible_mouse_test(api: CApi, report: dict, hwnd: int, width: int, height: int) -> None:
    if not report["options"].get("input_enabled"):
        add_check(report, "optional_mouse_input", "INFO", performed=False, message="disabled by default")
        return
    user32 = C.WinDLL("user32", use_last_error=True)

    class POINT(C.Structure):
        _fields_ = [("x", W.LONG), ("y", W.LONG)]

    user32.GetCursorPos.argtypes = [C.POINTER(POINT)]
    user32.GetCursorPos.restype = W.BOOL
    user32.ScreenToClient.argtypes = [W.HWND, C.POINTER(POINT)]
    user32.ScreenToClient.restype = W.BOOL
    point = POINT()
    if not user32.GetCursorPos(C.byref(point)) or not user32.ScreenToClient(hwnd, C.byref(point)):
        add_check(report, "optional_mouse_input", "INFO", performed=False,
                  message="host cursor is not addressable in the selected client; skipped for reversibility",
                  winerror=C.get_last_error())
        return
    original = (int(point.x), int(point.y))
    if not (0 <= original[0] < width and 0 <= original[1] < height):
        add_check(report, "optional_mouse_input", "INFO", performed=False,
                  message="cursor is outside the selected client; skipped for reversibility", original=original)
        return
    if width < 2:
        add_check(report, "optional_mouse_input", "INFO", performed=False,
                  message="client is too narrow for a reversible one-pixel move", original=original)
        return
    target = (original[0] + 1, original[1]) if original[0] + 1 < width else (original[0] - 1, original[1])
    move_ret = None
    restore_ret = None
    error = None
    try:
        move_ret = int(api.move_to(api.handle, target[0], target[1]))
    except Exception as exc:
        error = str(exc)
    finally:
        try:
            restore_ret = int(api.move_to(api.handle, original[0], original[1]))
        except Exception as exc:
            error = (error + "; " if error else "") + f"restore failed: {exc}"
    passed = move_ret == 1 and restore_ret == 1 and error is None
    add_check(report, "optional_mouse_input", "PASS" if passed else "FAIL", performed=True,
              original_client_xy=original, moved_to_client_xy=target, move_ret=move_ret,
              restore_ret=restore_ret, error=error,
              note="no clicks, keys, or text were sent; the mouse move and restore are both attempted")


def write_report(path: Path, report: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    report["finished_utc"] = now_utc()
    failed = sum(1 for check in report.get("checks", []) if check.get("status") == "FAIL")
    report["summary"] = {
        "status": "FAIL" if failed else "PASS",
        "pass_checks": sum(1 for check in report.get("checks", []) if check.get("status") == "PASS"),
        "fail_checks": failed,
        "info_checks": sum(1 for check in report.get("checks", []) if check.get("status") == "INFO"),
    }
    path.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def main(argv=None) -> int:
    args = parse_args(argv)
    out_dir = args.out_dir.expanduser().resolve()
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    report_path = out_dir / f"verify_vmware_static_{stamp}_{os.getpid()}.json"
    captures_dir = out_dir / "captures"
    report = {
        "schema_version": SCHEMA_VERSION,
        "started_utc": now_utc(),
        "script": str(Path(__file__).resolve()),
        "options": {"dll_argument": str(args.dll), "out_dir": str(out_dir), "hwnd_argument": args.hwnd,
                    "iterations": args.iterations, "input_enabled": bool(args.input)},
        "checks": [], "windows": [], "capture_samples": [],
    }
    api = None
    try:
        out_dir.mkdir(parents=True, exist_ok=True)
        captures_dir.mkdir(parents=True, exist_ok=True)
        must(report, "windows_x64_python", os.name == "nt" and C.sizeof(C.c_void_p) == 8,
             message="requires 64-bit Windows Python")
        dll_path = args.dll.expanduser().resolve(strict=True)
        dll_info = file_record(dll_path)
        dll_pe = pe_record(dll_path)
        report["dll"] = {**dll_info, "pe": dll_pe}
        must(report, "dll_amd64_pe32_plus", dll_pe["machine"] == "AMD64" and dll_pe["optional_header"] == "PE32+",
             message=f"expected AMD64 PE32+ DLL, got {dll_pe}")

        candidates, scan_errors = enumerate_vmware_windows()
        report["windows"] = [public_window(item) for item in candidates]
        report["window_scan_errors"] = scan_errors
        if not candidates:
            add_check(report, "vmware_window_discovery", "FAIL",
                      message="no open vmware.exe window or child window was found")
            raise ProbeError("no open vmware.exe window or child window was found")
        add_check(report, "vmware_window_discovery", "PASS", candidates=len(candidates))
        selected = choose_window(candidates, args.hwnd)
        selected_hwnd = int(selected["_hwnd"])
        bind_hwnd = int(selected["_root_hwnd"])
        process_bits = selected["process_bitness"].get("bits")
        report["target"] = {
            "selected_window": public_window(selected),
            "selected_hwnd": selected["hwnd"],
            "bind_hwnd": f"0x{bind_hwnd:X}",
            "pid": selected["pid"], "process_path": selected["process_path"],
            "process_bitness": selected["process_bitness"],
            "win32_client_size": selected["client_size"], "window_dpi": selected["dpi"],
        }
        add_check(
            report,
            "vmware_process_bitness",
            "INFO",
            bits=process_bits,
            process_bitness=selected["process_bitness"],
            rationale=(
                "The probe uses cross-process GDI capture and sends no input by default, "
                "so the target process bitness need not match the x64 C API DLL."
            ),
        )

        api = CApi(dll_path)
        bind_ret = int(api.bind_window(api.handle, bind_hwnd, "vmware", "vmware.grab=none", "vmware.grab=none", 0))
        bind_error = api.error_info() if bind_ret != 1 else {}
        api.bound = bind_ret == 1
        add_check(report, "bind_vmware", "PASS" if api.bound else "FAIL", hwnd=f"0x{bind_hwnd:X}",
                  display="vmware", mouse="vmware.grab=none", keypad="vmware.grab=none", mode=0,
                  ret=bind_ret, **bind_error)
        if not api.bound:
            raise ProbeError(f"OpBindWindow failed: {bind_error}")
        is_bound = int(api.is_bind(api.handle)) == 1
        display_method = copy_wide(api.get_display_method(api.handle))
        add_check(report, "binding_state", "PASS" if is_bound else "FAIL",
                  is_bound=is_bound, display_method=display_method)
        if not is_bound:
            raise ProbeError("OpIsBind did not confirm the VMware binding")

        client_w, client_h = C.c_int(), C.c_int()
        client_ret = int(api.get_client_size(api.handle, bind_hwnd, C.byref(client_w), C.byref(client_h)))
        api_client = [client_w.value, client_h.value] if client_ret == 1 else None
        report["target"]["c_api_client_size"] = api_client
        report["target"]["c_api_dpi"] = int(api.get_dpi(api.handle))
        report["target"]["api_screen_size"] = [int(api.get_screen_width(api.handle)), int(api.get_screen_height(api.handle))]
        positive_sizes = [size for size in (api_client, selected.get("client_size"))
                          if size and len(size) == 2 and size[0] > 0 and size[1] > 0]
        must(report, "client_size_available", bool(positive_sizes),
             api_client=api_client, win32_client=selected.get("client_size"))
        if selected.get("dpi") is None:
            add_check(report, "window_dpi", "INFO", dpi=None, message="GetDpiForWindow unavailable")
        else:
            add_check(report, "window_dpi", "PASS", dpi=selected["dpi"])
        add_check(report, "c_api_dpi", "INFO", dpi=report["target"]["c_api_dpi"],
                  note="OpGetDPI result recorded; window DPI is reported separately")

        # vmware 显示模式抓的是"客户机画面窗口"，不是宿主窗口框：
        #   libop/net/VmwareBind.cpp:134-152 ResolveCaptureWindow() 选窗口（mks 类根 /
        #     首个 mks 类子窗口 / 面积最大的可见子窗口）
        #   libop/binding/BindingSession.cpp:536 用它建 capture 后端
        #   libop/binding/BindingSession.cpp:790-803 RectConvert() 把请求 clamp 到它的宽高
        #   libop/capture/backends/GdiCapture.cpp:212-221 宽高取自该窗口 GetClientRect
        # 所以尺寸期望值是"解析出的那个窗口"的客户区（在窗口自身 DPI 上下文里量，等价
        # win32::dpi_context_scope），宿主窗口客户区只作 INFO 记录。
        guest = resolve_guest_surface(bind_hwnd)
        report["guest_surface"] = guest
        resolved = guest["resolved"]
        resolved_size = resolved.get("client_size")
        guest_ok = bool(resolved_size) and resolved_size[0] > 0 and resolved_size[1] > 0
        report["target"]["guest_surface"] = {
            "resolution": guest["resolution"], "hwnd": resolved["hwnd"],
            "class": resolved["class"], "process_name": resolved["process_name"],
            "client_size": resolved_size, "visible": resolved["visible"],
            "window_rect": resolved["window_rect"],
            "root_class": guest["root"]["class"],
            "root_client_size": guest["root"].get("client_size"),
            "descendant_count": guest["descendant_count"],
        }
        add_check(report, "guest_surface_resolution", "PASS" if guest_ok else "FAIL",
                  resolution=guest["resolution"], hwnd=resolved["hwnd"], window_class=resolved["class"],
                  process_name=resolved["process_name"], child_client_size=resolved_size,
                  root_hwnd=guest["root"]["hwnd"], root_class=guest["root"]["class"],
                  root_client_size=guest["root"].get("client_size"),
                  descendant_count=guest["descendant_count"],
                  note=("mirrors op::net::vmware::ResolveCaptureWindow "
                        "(libop/net/VmwareBind.cpp:134-152); this is the window the library BitBlts, "
                        "so its client size is the expected capture size"))

        if guest_ok:
            capture_width, capture_height = resolved_size
            expectation_source = f'{guest["resolution"]}:{resolved["class"]}@{resolved["hwnd"]}'
        else:
            capture_width, capture_height = (api_client if api_client and api_client[0] > 0 and api_client[1] > 0
                                             else positive_sizes[0])
            expectation_source = "unresolved_guest_surface:bound_window_client_size_fallback"
        report["capture_size_expectation"] = {
            "resolved_client_size": [capture_width, capture_height] if guest_ok else None,
            "source": expectation_source,
            "resolution": guest["resolution"],
            "guest_surface_hwnd": resolved["hwnd"],
            "guest_surface_class": resolved["class"],
            "bound_window_client_size": guest["root"].get("client_size"),
            "host_window_client_size": selected.get("client_size"),
            "c_api_client_size": api_client,
            "window_dpi": selected.get("dpi"),
        }

        primary_path = captures_dir / "capture_initial.bmp"
        template_path = captures_dir / "same_frame_patch.bmp"
        report["primary_capture"] = run_memory_checks(api, report, primary_path, template_path,
                                                       capture_width, capture_height)
        loop = run_capture_loop(api, report, captures_dir, args.iterations, capture_width, capture_height)
        report["capture_samples"] = loop
        report["capture_size_stability"] = capture_size_stability(report, loop)
        reversible_mouse_test(api, report, bind_hwnd, capture_width, capture_height)
        report["process_snapshot_after_probe"] = current_process_snapshot()
    except KeyboardInterrupt:
        report["error"] = "interrupted by user"
        add_check(report, "probe_execution", "FAIL", message="interrupted by user")
    except Exception as exc:
        report["error"] = str(exc)
        report["traceback"] = traceback.format_exc()
        if not any(check.get("status") == "FAIL" for check in report.get("checks", [])):
            add_check(report, "probe_execution", "FAIL", message=str(exc))
        else:
            report.setdefault("execution_notes", []).append(str(exc))
    finally:
        if api is not None:
            for item in api.close():
                add_check(report, f"cleanup_{item['operation']}", item.pop("status"), **item)
        try:
            write_report(report_path, report)
        except Exception as exc:
            print(f"[FAIL] write_json_report: {exc}")
            print(f"FINAL STATUS: FAIL (exit=2); report could not be written to {report_path}")
            return 2

    summary = report["summary"]
    print(f"JSON report: {report_path}")
    print(f"FINAL STATUS: {summary['status']} (exit={0 if summary['status'] == 'PASS' else 2}); "
          f"PASS={summary['pass_checks']} FAIL={summary['fail_checks']} INFO={summary['info_checks']}")
    return 0 if summary["status"] == "PASS" else 2


if __name__ == "__main__":
    raise SystemExit(main())
