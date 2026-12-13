#!/usr/bin/env python3
"""Capture Windows x64 loader/delay-import failures without an installed debugger.

Only --self-test runs by itself. To launch a target (coordinate with other tests):
  python scripts/probes/testhost_debug.py --timeout 30 -- \
    D:/AutoPro/op-master/op/build/nmake-x64-Release/tests/op_test.exe \
    --gtest_filter=CoverageProcessTest.TerminateRejectsInvalidPid

The target inherits the current environment unchanged. --cwd controls only the
child working directory. JSONL/stdout/stderr default to workbench/testhost_*.
No registry, global flags, build files, DLL files or system environment is changed.
The debugger changes exception timing; preserve an ordinary-run log as well.
"""
import argparse
import ctypes as C
from ctypes import wintypes as W
import datetime as DT
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import time

DWORD = C.c_uint32
QWORD = C.c_uint64
PTR = C.c_void_p
BOOL = C.c_int32
HANDLE = PTR
SIZE_T = C.c_size_t
REPO = Path(__file__).resolve().parents[2]
ENV_KEYS = ("PATH", "TEMP", "TMP", "SystemRoot", "WINDIR", "COMSPEC", "USERPROFILE",
            "SESSIONNAME", "MSYSTEM", "CYGWIN", "VIRTUAL_ENV", "PYTHONHOME",
            "__COMPAT_LAYER", "PYTHONIOENCODING")


class EXCEPTION_RECORD(C.Structure):
    _fields_ = [("code", DWORD), ("flags", DWORD), ("record", PTR), ("address", PTR),
                ("nparams", DWORD), ("params", QWORD * 15)]


class EXCEPTION_INFO(C.Structure):
    _fields_ = [("record", EXCEPTION_RECORD), ("first_chance", DWORD)]


class CREATE_THREAD_INFO(C.Structure):
    _fields_ = [("thread", HANDLE), ("tls", PTR), ("start", PTR)]


class CREATE_PROCESS_INFO(C.Structure):
    _fields_ = [("file", HANDLE), ("process", HANDLE), ("thread", HANDLE), ("base", PTR),
                ("debug_offset", DWORD), ("debug_size", DWORD), ("tls", PTR),
                ("start", PTR), ("image_name", PTR), ("unicode", W.WORD)]


class LOAD_DLL_INFO(C.Structure):
    _fields_ = [("file", HANDLE), ("base", PTR), ("debug_offset", DWORD),
                ("debug_size", DWORD), ("image_name", PTR), ("unicode", W.WORD)]


class DEBUG_STRING_INFO(C.Structure):
    _fields_ = [("address", PTR), ("unicode", W.WORD), ("length", W.WORD)]


class EVENT_UNION(C.Union):
    _fields_ = [("exception", EXCEPTION_INFO), ("create_thread", CREATE_THREAD_INFO),
                ("create_process", CREATE_PROCESS_INFO), ("load_dll", LOAD_DLL_INFO),
                ("debug_string", DEBUG_STRING_INFO), ("exit_code", DWORD),
                ("unload_base", PTR), ("padding", C.c_byte * 160)]


class DEBUG_EVENT(C.Structure):
    _fields_ = [("code", DWORD), ("pid", DWORD), ("tid", DWORD), ("u", EVENT_UNION)]


class STARTUPINFO(C.Structure):
    _fields_ = [("cb", DWORD), ("reserved", W.LPWSTR), ("desktop", W.LPWSTR),
                ("title", W.LPWSTR), ("x", DWORD), ("y", DWORD), ("cx", DWORD),
                ("cy", DWORD), ("xchars", DWORD), ("ychars", DWORD),
                ("fill", DWORD), ("flags", DWORD), ("show", W.WORD),
                ("reserved_bytes", W.WORD), ("reserved_data", PTR),
                ("stdin", HANDLE), ("stdout", HANDLE), ("stderr", HANDLE)]


class PROCESS_INFORMATION(C.Structure):
    _fields_ = [("process", HANDLE), ("thread", HANDLE), ("pid", DWORD), ("tid", DWORD)]


class SECURITY_ATTRIBUTES(C.Structure):
    _fields_ = [("length", DWORD), ("descriptor", PTR), ("inherit", BOOL)]


class DELAY_PROC_UNION(C.Union):
    _fields_ = [("name", PTR), ("ordinal", DWORD)]


class DELAY_PROC(C.Structure):
    _fields_ = [("by_name", BOOL), ("value", DELAY_PROC_UNION)]


class DELAY_INFO(C.Structure):
    _fields_ = [("cb", DWORD), ("descriptor", PTR), ("iat_slot", PTR), ("dll", PTR),
                ("proc", DELAY_PROC), ("module", HANDLE), ("function", PTR),
                ("last_error", DWORD)]


class ADDRESS64(C.Structure):
    _fields_ = [("offset", QWORD), ("segment", W.WORD), ("mode", DWORD)]


class KDHELP64(C.Structure):
    _fields_ = [("thread", QWORD), ("callback_stack", DWORD), ("callback_bstore", DWORD),
                ("next_callback", DWORD), ("frame_pointer", DWORD),
                ("ki_call_user", QWORD), ("callback_dispatcher", QWORD),
                ("system_start", QWORD), ("exception_dispatcher", QWORD),
                ("stack_base", QWORD), ("stack_limit", QWORD), ("build", DWORD),
                ("retpoline_count", DWORD), ("retpoline_table", QWORD),
                ("retpoline_offset", DWORD), ("retpoline_size", DWORD),
                ("reserved", QWORD * 2)]


class STACKFRAME64(C.Structure):
    _fields_ = [("pc", ADDRESS64), ("return_address", ADDRESS64), ("frame", ADDRESS64),
                ("stack", ADDRESS64), ("bstore", ADDRESS64), ("function_table", PTR),
                ("params", QWORD * 4), ("far", BOOL), ("virtual", BOOL),
                ("reserved", QWORD * 3), ("kdhelp", KDHELP64)]


def hx(value):
    return f"0x{int(value or 0):x}"


def bind(lib, name, restype, *args):
    fn = getattr(lib, name)
    fn.restype, fn.argtypes = restype, list(args)
    return fn


class Windows:
    def __init__(self):
        self.k = C.WinDLL("kernel32", use_last_error=True)
        self.a = C.WinDLL("advapi32", use_last_error=True)
        self.n = C.WinDLL("ntdll")
        self.read = bind(self.k, "ReadProcessMemory", BOOL, HANDLE, PTR, PTR, SIZE_T, C.POINTER(SIZE_T))
        self.close = bind(self.k, "CloseHandle", BOOL, HANDLE)
        self.current = bind(self.k, "GetCurrentProcess", HANDLE)
        self.pid = bind(self.k, "GetCurrentProcessId", DWORD)
        self.create = bind(self.k, "CreateProcessW", BOOL, W.LPCWSTR, W.LPWSTR, PTR, PTR,
                           BOOL, DWORD, PTR, W.LPCWSTR, C.POINTER(STARTUPINFO), C.POINTER(PROCESS_INFORMATION))
        self.wait = bind(self.k, "WaitForDebugEvent", BOOL, C.POINTER(DEBUG_EVENT), DWORD)
        self.cont = bind(self.k, "ContinueDebugEvent", BOOL, DWORD, DWORD, DWORD)
        self.terminate = bind(self.k, "TerminateProcess", BOOL, HANDLE, DWORD)
        self.context = bind(self.k, "GetThreadContext", BOOL, HANDLE, PTR)
        self.open_thread = bind(self.k, "OpenThread", HANDLE, DWORD, BOOL, DWORD)
        self.file_name = bind(self.k, "GetFinalPathNameByHandleW", DWORD, HANDLE, W.LPWSTR, DWORD, DWORD)
        self.open_file = bind(self.k, "CreateFileW", HANDLE, W.LPCWSTR, DWORD, DWORD,
                              C.POINTER(SECURITY_ATTRIBUTES), DWORD, DWORD, HANDLE)
        self.mitigation = bind(self.k, "GetProcessMitigationPolicy", BOOL, HANDLE, DWORD, PTR, SIZE_T)
        self.in_job = bind(self.k, "IsProcessInJob", BOOL, HANDLE, HANDLE, C.POINTER(BOOL))
        self.session = bind(self.k, "ProcessIdToSessionId", BOOL, DWORD, C.POINTER(DWORD))
        self.token_open = bind(self.a, "OpenProcessToken", BOOL, HANDLE, DWORD, C.POINTER(HANDLE))
        self.token_info = bind(self.a, "GetTokenInformation", BOOL, HANDLE, DWORD, PTR, DWORD, C.POINTER(DWORD))
        self.token_restricted = bind(self.a, "IsTokenRestricted", BOOL, HANDLE)
        self.nt_query = bind(self.n, "NtQueryInformationProcess", C.c_int32, HANDLE, DWORD, PTR, DWORD, PTR)
        self.modules = {}
        self.dbg = None
        self.symbols_ready = False

    def memory(self, process, address, size):
        if not address or size <= 0 or size > 2 * 1024 * 1024:
            return b""
        buf, got = C.create_string_buffer(size), SIZE_T()
        self.read(process, PTR(address), buf, size, C.byref(got))
        return buf.raw[:got.value]

    def obj(self, process, address, cls):
        data = self.memory(process, address, C.sizeof(cls))
        if len(data) != C.sizeof(cls):
            raise OSError(f"remote read {hx(address)}: {C.get_last_error()}")
        return cls.from_buffer_copy(data)

    def cstring(self, process, address):
        return self.memory(process, address, 512).split(b"\0", 1)[0].decode("ascii", "replace")

    def unicode_string(self, process, address):
        raw = self.memory(process, address, 16)
        if len(raw) != 16:
            return None
        length, _, pointer = struct.unpack("<HH4xQ", raw)
        return self.memory(process, pointer, min(length, 32768)).decode("utf-16-le", "replace")

    def describe(self, address):
        value = int(address or 0)
        for base, (size, path) in self.modules.items():
            if base <= value < base + size:
                return {"address": hx(value), "module": path, "offset": hx(value - base)}
        return {"address": hx(value)}

    def pe_size(self, process, base):
        header = self.memory(process, base, 4096)
        if header[:2] == b"MZ" and len(header) >= 64:
            nt = struct.unpack_from("<I", header, 60)[0]
            if nt + 84 <= len(header):
                return struct.unpack_from("<I", header, nt + 80)[0]
        return 1

    def path_for_file(self, handle):
        buf = C.create_unicode_buffer(32768)
        size = self.file_name(handle, buf, len(buf), 0) if handle else 0
        return buf.value.removeprefix("\\\\?\\") if 0 < size < len(buf) else ""

    def process_snapshot(self, process, pid):
        result = {"pid": pid, "policies": {}}
        for name, number in (("dynamic_code", 2), ("win32k_system_call_disable", 4),
                             ("extension_points", 6), ("binary_signature", 8), ("image_load", 10)):
            flags = DWORD()
            if self.mitigation(process, number, C.byref(flags), C.sizeof(flags)):
                result["policies"][name] = hx(flags.value)
            else:
                result["policies"][name] = {"query_error": C.get_last_error()}
        job, session = BOOL(), DWORD()
        if self.in_job(process, None, C.byref(job)):
            result["in_job"] = bool(job.value)
        if self.session(pid, C.byref(session)):
            result["session"] = session.value
        token = HANDLE()
        if self.token_open(process, 8, C.byref(token)):
            try:
                result["restricted_token"] = bool(self.token_restricted(token))
                for name, kind in (("elevated", 20), ("app_container", 29)):
                    value, length = DWORD(), DWORD()
                    if self.token_info(token, kind, C.byref(value), 4, C.byref(length)):
                        result[name] = bool(value.value)
            finally:
                self.close(token)
        basic = C.create_string_buffer(48)
        if self.nt_query(process, 0, basic, len(basic), None) >= 0:
            peb = struct.unpack_from("<Q", basic.raw, 8)[0]
            raw = self.memory(process, peb, 0x70)
            if len(raw) >= 0x70:
                params = struct.unpack_from("<Q", raw, 0x20)[0]
                result["current_directory"] = self.unicode_string(process, params + 0x38)
                result["dll_path"] = self.unicode_string(process, params + 0x50)
                result["image_path"] = self.unicode_string(process, params + 0x60)
                result["command_line"] = self.unicode_string(process, params + 0x70)
                result["ole_api_set_hosts"] = self.api_sets(process, struct.unpack_from("<Q", raw, 0x68)[0])
        return result

    def api_sets(self, process, address):
        header = self.memory(process, address, 28)
        if len(header) != 28:
            return {"read_error": C.get_last_error()}
        version, size, flags, count, entries, _, _ = struct.unpack("<7I", header)
        if version != 6 or size > 2 * 1024 * 1024 or count > 10000:
            return {"version": version, "size": size, "unparsed": True}
        data = self.memory(process, address, size)
        result = {}
        for i in range(count):
            off = entries + i * 24
            if off + 24 > len(data):
                break
            _, name_offset, name_length, _, values, value_count = struct.unpack_from("<6I", data, off)
            name = data[name_offset:name_offset + name_length].decode("utf-16-le", "replace")
            if "oleautomation" not in name and "ole32" not in name:
                continue
            hosts = []
            for j in range(min(value_count, 64)):
                off = values + j * 20
                if off + 20 > len(data):
                    break
                _, alias_off, alias_len, host_off, host_len = struct.unpack_from("<5I", data, off)
                hosts.append({"alias": data[alias_off:alias_off + alias_len].decode("utf-16-le", "replace"),
                              "host": data[host_off:host_off + host_len].decode("utf-16-le", "replace")})
            result[name] = hosts
        return result

    def start_symbols(self, process, directory):
        try:
            self.dbg = C.WinDLL(str(Path(os.environ["SystemRoot"]) / "System32" / "dbghelp.dll"), use_last_error=True)
            bind(self.dbg, "SymSetOptions", DWORD, DWORD)(0x2 | 0x4 | 0x200 | 0x80000)
            init = bind(self.dbg, "SymInitializeW", BOOL, HANDLE, W.LPCWSTR, BOOL)
            self.symbols_ready = bool(init(process, str(directory), False))
            bind(self.dbg, "SymLoadModuleExW", QWORD, HANDLE, HANDLE, W.LPCWSTR, W.LPCWSTR, QWORD, DWORD, PTR, DWORD)
            bind(self.dbg, "StackWalk64", BOOL, DWORD, HANDLE, HANDLE, C.POINTER(STACKFRAME64), PTR, PTR, PTR, PTR, PTR)
            bind(self.dbg, "SymCleanup", BOOL, HANDLE)
        except (OSError, AttributeError):
            self.symbols_ready = False

    def add_module(self, process, base, path):
        size = self.pe_size(process, base)
        self.modules[base] = (size, path)
        if self.symbols_ready and path:
            self.dbg.SymLoadModuleExW(process, None, path, None, base, size, None, 0)
        result = {"base": hx(base), "size": size, "path": path}
        selected = {"op_test.exe", "op_x64.dll", "op_c_api_x64.dll", "onnxruntime.dll",
                    "onnxruntime_providers_shared.dll", "user32.dll", "ole32.dll", "oleaut32.dll",
                    "combase.dll", "win32u.dll", "msvcp140.dll", "msvcp140_1.dll",
                    "vcruntime140.dll", "vcruntime140_1.dll"}
        if path and Path(path).name.lower() in selected:
            try:
                result["file"] = sha256(Path(path))
            except OSError as error:
                result["file_error"] = str(error)
        return result

    def stack(self, process, thread):
        # AMD64 CONTEXT is 16-byte aligned, 1232 bytes; control/integer fields.
        allocation = C.create_string_buffer(1248)
        address = (C.addressof(allocation) + 15) & ~15
        buf = (C.c_byte * 1232).from_address(address)
        struct.pack_into("<I", buf, 48, 0x0010000B)
        if not self.context(thread, address):
            return {"context_error": C.get_last_error()}
        regs = {name: struct.unpack_from("<Q", buf, offset)[0] for name, offset in
                (("rax", 120), ("rcx", 128), ("rdx", 136), ("rbx", 144), ("rsp", 152),
                 ("rbp", 160), ("rsi", 168), ("rdi", 176), ("r8", 184), ("r9", 192),
                 ("r10", 200), ("r11", 208), ("r12", 216), ("r13", 224),
                 ("r14", 232), ("r15", 240), ("rip", 248))}
        result = {"registers": {name: hx(value) for name, value in regs.items()}}
        if self.symbols_ready:
            frame = STACKFRAME64()
            for field, value in ((frame.pc, regs["rip"]), (frame.stack, regs["rsp"]), (frame.frame, regs["rbp"])):
                field.offset, field.mode = value, 3
            frames, seen = [], set()
            for _ in range(40):
                ok = self.dbg.StackWalk64(0x8664, process, thread, C.byref(frame), address, None,
                                         C.cast(self.dbg.SymFunctionTableAccess64, PTR),
                                         C.cast(self.dbg.SymGetModuleBase64, PTR), None)
                key = (frame.pc.offset, frame.stack.offset)
                if not ok or not frame.pc.offset or key in seen:
                    break
                seen.add(key)
                frames.append(dict(self.describe(frame.pc.offset), stack_pointer=hx(frame.stack.offset)))
            result["unwound_frames"] = frames
        # Explicitly named candidates: these are not a validated call stack.
        data = self.memory(process, regs["rsp"], 2048)
        candidates = []
        for off in range(0, len(data) - 7, 8):
            value = struct.unpack_from("<Q", data, off)[0]
            desc = self.describe(value)
            if "module" in desc:
                candidates.append(dict(desc, stack_offset=hx(off)))
            if len(candidates) >= 40:
                break
        result["stack_address_candidates"] = candidates
        return result

    def delay_info(self, process, address):
        info = self.obj(process, address, DELAY_INFO)
        if info.cb != C.sizeof(DELAY_INFO):
            return {"pointer": hx(address), "unexpected_size": info.cb}
        return {"pointer": hx(address), "dll": self.cstring(process, info.dll),
                "procedure": self.cstring(process, info.proc.value.name) if info.proc.by_name else
                {"ordinal": info.proc.value.ordinal}, "last_error": info.last_error,
                "error_message": C.FormatError(info.last_error).strip(),
                "descriptor": self.describe(info.descriptor), "iat_slot": self.describe(info.iat_slot),
                "loaded_module": self.describe(info.module), "function": self.describe(info.function)}


def layout_self_test():
    expected = ((EXCEPTION_RECORD, 152), (EXCEPTION_INFO, 160), (DEBUG_EVENT, 176),
                (STARTUPINFO, 104), (PROCESS_INFORMATION, 24), (DELAY_PROC, 16),
                (DELAY_INFO, 72), (KDHELP64, 112), (STACKFRAME64, 264))
    for cls, size in expected:
        if C.sizeof(cls) != size:
            raise RuntimeError(f"{cls.__name__}: {C.sizeof(cls)} != {size}")
    assert DEBUG_EVENT.u.offset == 16 and DELAY_INFO.last_error.offset == 64
    assert DELAY_INFO.proc.offset == 32 and DELAY_INFO.dll.offset == 24
    fake = DELAY_INFO()
    fake.cb, fake.proc.by_name, fake.proc.value.ordinal, fake.last_error = 72, 0, 1, 126
    restored = DELAY_INFO.from_buffer_copy(bytes(fake))
    assert restored.proc.value.ordinal == 1 and restored.last_error == 126
    return {cls.__name__: C.sizeof(cls) for cls, _ in expected}


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    stat = path.stat()
    return {"path": str(path), "size": stat.st_size, "mtime_ns": stat.st_mtime_ns, "sha256": digest.hexdigest()}


def pe_machine(path):
    with Path(path).open("rb") as stream:
        header = stream.read(64)
        if len(header) != 64 or header[:2] != b"MZ":
            return None
        stream.seek(struct.unpack_from("<I", header, 60)[0])
        raw = stream.read(6)
    if len(raw) != 6:
        return None
    signature, machine = struct.unpack("<4sH", raw)
    return machine if signature == b"PE\0\0" else None


def debug_target(args, win):
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not command:
        raise SystemExit("target command required after --, or use --self-test")
    exe = Path(command[0]).resolve(strict=True)
    command[0] = str(exe)
    if pe_machine(exe) != 0x8664:
        raise SystemExit("this probe supports AMD64 PE targets only")
    log_path = Path(args.log).resolve()
    log_path.parent.mkdir(parents=True, exist_ok=True)
    log_file = log_path.open("w", encoding="utf-8", buffering=1)

    def log(kind, **data):
        item = {"time": DT.datetime.now().astimezone().isoformat(timespec="milliseconds"), "kind": kind, **data}
        log_file.write(json.dumps(item, ensure_ascii=False) + "\n")
        if kind in ("exception", "exit", "timeout", "probe_error"):
            print(json.dumps(item, ensure_ascii=False), flush=True)

    env = {name: os.environ.get(name) for name in ENV_KEYS}
    files = [sha256(exe)]
    for name in ("op_x64.dll", "op_c_api_x64.dll", "onnxruntime.dll", "onnxruntime_providers_shared.dll"):
        candidate = exe.parent / name
        if candidate.is_file():
            files.append(sha256(candidate))
    log("start", command=command, child_cwd=str(Path(args.cwd).resolve()), environment=env,
        parent=win.process_snapshot(win.current(), win.pid()), artifacts=files,
        note="Environment inherited unchanged; debugger affects timing; no target memory is written")
    security = SECURITY_ATTRIBUTES(C.sizeof(SECURITY_ATTRIBUTES), None, True)
    handles = []
    process, pi, threads = None, PROCESS_INFORMATION(), {}
    exited = False
    try:
        for target in (args.stdout, args.stderr):
            handle = win.open_file(str(Path(target).resolve()), 0x40000000, 3, C.byref(security), 2, 0x80, None)
            if handle in (None, C.c_void_p(-1).value):
                raise C.WinError(C.get_last_error())
            handles.append(handle)
        # Supply a readable, inheritable standard input without changing console policy.
        stdin = win.open_file("NUL", 0x80000000, 3, C.byref(security), 3, 0x80, None)
        if stdin in (None, C.c_void_p(-1).value):
            raise C.WinError(C.get_last_error())
        handles.append(stdin)
        startup = STARTUPINFO()
        startup.cb, startup.flags = C.sizeof(startup), 0x100
        startup.stdin, startup.stdout, startup.stderr = stdin, handles[0], handles[1]
        text = C.create_unicode_buffer(subprocess.list2cmdline(command))
        if not win.create(str(exe), text, None, None, True, 0x2, None, str(Path(args.cwd).resolve()),
                          C.byref(startup), C.byref(pi)):
            raise C.WinError(C.get_last_error())
        process = pi.process
        win.start_symbols(process, exe.parent)
        log("created", pid=pi.pid, debugger_symbols=win.symbols_ready)
        deadline, timeout_sent, breakpoint_seen = time.monotonic() + args.timeout, False, False
        while True:
            if time.monotonic() > deadline and not timeout_sent:
                log("timeout", seconds=args.timeout)
                win.terminate(process, 0xDEAD)
                timeout_sent = True
                deadline = time.monotonic() + 5
            elif timeout_sent and time.monotonic() > deadline:
                raise TimeoutError("target did not deliver exit event after termination")
            event = DEBUG_EVENT()
            if not win.wait(C.byref(event), 200):
                error = C.get_last_error()
                if error == 121:
                    continue
                raise C.WinError(error)
            status = 0x00010002
            stop = False
            try:
                if event.code == 3:
                    info = event.u.create_process
                    threads[event.tid] = info.thread
                    path = win.path_for_file(info.file) or str(exe)
                    log("load_image", **win.add_module(process, int(info.base), path))
                    log("child_snapshot", **win.process_snapshot(process, event.pid))
                    if info.file:
                        win.close(info.file)
                elif event.code == 2:
                    threads[event.tid] = event.u.create_thread.thread
                elif event.code == 6:
                    info = event.u.load_dll
                    path = win.path_for_file(info.file)
                    log("load_image", **win.add_module(process, int(info.base), path))
                    if info.file:
                        win.close(info.file)
                elif event.code == 7:
                    base = int(event.u.unload_base or 0)
                    log("unload_image", **win.describe(base))
                    win.modules.pop(base, None)
                elif event.code == 4:
                    # Windows closes the debug-event thread handle after this event
                    # is continued. Only CreateProcess's own handles are ours to close.
                    threads.pop(event.tid, None)
                elif event.code == 8:
                    info = event.u.debug_string
                    raw = win.memory(process, info.address, min(info.length * (2 if info.unicode else 1), 16384))
                    text = raw.decode("utf-16-le" if info.unicode else "mbcs", "replace").rstrip("\0")
                    log("debug_string", tid=event.tid, text=text)
                elif event.code == 1:
                    record = event.u.exception.record
                    params = list(record.params[:min(record.nparams, 15)])
                    detail = {"code": hx(record.code), "first_chance": bool(event.u.exception.first_chance),
                              "tid": event.tid, "site": win.describe(record.address),
                              "parameters": [hx(value) for value in params]}
                    if record.code == 0x80000003 and not breakpoint_seen:
                        breakpoint_seen = True
                        log("initial_breakpoint", **detail)
                        continue
                    status = 0x80010001  # Preserve application exception handling.
                    if record.code in (0xC06D007E, 0xC06D007F) and params:
                        try:
                            detail["delay_load"] = win.delay_info(process, params[0])
                        except (OSError, ValueError) as error:
                            detail["delay_decode_error"] = str(error)
                    if record.code in (0xC06D007E, 0xC06D007F, 0xC0000142, 0xC0000135, 0xC0000139, 0xC000007B, 0xC0000005):
                        handle = threads.get(event.tid)
                        if handle:
                            try:
                                detail["stack"] = win.stack(process, handle)
                            except (OSError, ValueError) as error:
                                detail["stack_error"] = str(error)
                        detail["process"] = win.process_snapshot(process, event.pid)
                    log("exception", **detail)
                elif event.code == 5:
                    code = event.u.exit_code
                    log("exit", code=code, hex=hx(code), pid=event.pid)
                    exited, stop = True, True
            finally:
                if not win.cont(event.pid, event.tid, status):
                    raise C.WinError(C.get_last_error())
            if stop:
                return 124 if timeout_sent else int(code)
    except BaseException as error:
        log("probe_error", error=repr(error))
        raise
    finally:
        if process and not exited:
            win.terminate(process, 0xDEAD)
        if win.symbols_ready and process:
            win.dbg.SymCleanup(process)
        for handle in {*handles, pi.thread, pi.process}:
            if handle:
                win.close(handle)
        log_file.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--self-test", action="store_true", help="check ABI and current process only; launch nothing")
    parser.add_argument("--timeout", type=float, default=30)
    parser.add_argument("--cwd", default=str(REPO))
    parser.add_argument("--log", default=str(REPO / "workbench/testhost_debug.jsonl"))
    parser.add_argument("--stdout", default=str(REPO / "workbench/testhost_debug_stdout.txt"))
    parser.add_argument("--stderr", default=str(REPO / "workbench/testhost_debug_stderr.txt"))
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    if sys.platform != "win32" or C.sizeof(PTR) != 8:
        raise SystemExit("64-bit Windows Python is required")
    layouts = layout_self_test()
    win = Windows()
    if args.self_test:
        sentinel = C.create_string_buffer(b"onnxruntime.dll\0trailing")
        assert win.cstring(win.current(), C.addressof(sentinel)) == "onnxruntime.dll"
        machine = pe_machine(sys.executable)
        assert machine == 0x8664
        print(json.dumps({"layouts": layouts, "python": sys.executable,
                          "python_pe_machine": hx(machine), "cstring_round_trip": True,
                          "current_process": win.process_snapshot(win.current(), win.pid())},
                         ensure_ascii=False, indent=2))
        return 0
    if args.timeout <= 0:
        parser.error("--timeout must be positive")
    return debug_target(args, win)


if __name__ == "__main__":
    raise SystemExit(main())
