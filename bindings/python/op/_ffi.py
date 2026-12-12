from __future__ import annotations

import ctypes
import os
import struct
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable

from .errors import DllLoadError


op_handle = ctypes.c_void_p
intptr_t = ctypes.c_ssize_t

_DLL_DIR_HANDLES: list[object] = []
_PACKAGE_DIR = Path(__file__).resolve().parent


@dataclass(frozen=True)
class NativeApi:
    dll: ctypes.WinDLL
    path: Path | None


def python_bits() -> int:
    return struct.calcsize("P") * 8


def arch_dir(bits: int | None = None) -> str:
    bits = bits or python_bits()
    return "x64" if bits == 64 else "x86"


def dll_name(bits: int | None = None) -> str:
    return f"op_c_api_{arch_dir(bits)}.dll"


def _repo_root() -> Path:
    for parent in _PACKAGE_DIR.parents:
        if (parent / "include" / "op_c_api.h").is_file():
            return parent
    return _PACKAGE_DIR.parents[2]


def _candidate_paths(dll_path: str | os.PathLike[str] | None, dll_dir: str | os.PathLike[str] | None) -> Iterable[Path]:
    name = dll_name()

    if dll_path:
        yield Path(dll_path)
    if dll_dir:
        yield Path(dll_dir) / name

    yield _PACKAGE_DIR / "bin" / arch_dir() / name
    yield _repo_root() / "bin" / arch_dir() / name
    yield Path.cwd() / name
    yield Path.cwd() / "bin" / arch_dir() / name


def _add_dll_directory(path: Path) -> None:
    if hasattr(os, "add_dll_directory"):
        _DLL_DIR_HANDLES.append(os.add_dll_directory(str(path)))


def _load_from_path(path: Path) -> NativeApi:
    path = path.resolve()
    _add_dll_directory(path.parent)
    try:
        return NativeApi(_bind(ctypes.WinDLL(str(path))), path)
    except AttributeError as exc:
        raise DllLoadError(f"{path} is missing a required C API export") from exc


def load_dll(
    dll_path: str | os.PathLike[str] | None = None,
    dll_dir: str | os.PathLike[str] | None = None,
) -> NativeApi:
    if os.name != "nt":
        raise DllLoadError("op C API is only available on Windows")

    searched: list[str] = []
    for candidate in _candidate_paths(dll_path, dll_dir):
        candidate = candidate.expanduser()
        searched.append(str(candidate))
        if candidate.is_file():
            return _load_from_path(candidate)

    name = dll_name()
    try:
        return NativeApi(_bind(ctypes.WinDLL(name)), None)
    except AttributeError as exc:
        raise DllLoadError(f"{name} from PATH is missing a required C API export") from exc
    except OSError as exc:
        searched.append(f"PATH:{name}")
        joined = "\n  ".join(searched)
        raise DllLoadError(f"cannot load {name}; searched:\n  {joined}") from exc


def _signature(dll: ctypes.WinDLL, name: str, restype: object, argtypes: list[object]) -> None:
    func = getattr(dll, name)
    func.restype = restype
    func.argtypes = argtypes


def _bind(dll: ctypes.WinDLL) -> ctypes.WinDLL:
    c_int = ctypes.c_int
    c_double = ctypes.c_double
    c_float = ctypes.c_float
    c_size_t = ctypes.c_size_t
    c_uint32 = ctypes.c_uint32
    c_void_p = ctypes.c_void_p
    c_wchar_p = ctypes.c_wchar_p
    c_int_p = ctypes.POINTER(ctypes.c_int)
    c_int64_p = ctypes.POINTER(ctypes.c_int64)
    c_float_p = ctypes.POINTER(ctypes.c_float)
    c_double_p = ctypes.POINTER(ctypes.c_double)

    signatures = [
        ("OpCreate", op_handle, []),
        ("OpDestroy", None, [op_handle]),
        ("OpVer", c_wchar_p, []),
        ("OpSetPath", c_int, [op_handle, c_wchar_p]),
        ("OpGetPath", c_wchar_p, [op_handle]),
        ("OpGetBasePath", c_wchar_p, [op_handle]),
        ("OpGetID", c_int, [op_handle]),
        ("OpGetLastError", c_int, [op_handle]),
        ("OpSetShowErrorMsg", c_int, [op_handle, c_int]),
        ("OpSleep", c_int, [op_handle, c_int]),
        ("OpInjectDll", c_int, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpEnablePicCache", c_int, [op_handle, c_int]),
        ("OpClearPicCache", c_int, [op_handle]),
        ("OpSetPicCacheMax", c_int, [op_handle, c_int]),
        ("OpSetAStarMap", c_int, [op_handle, c_wchar_p, c_int, c_int, c_int]),
        ("OpSetAStarMapData", c_int, [op_handle, c_int, c_int, ctypes.c_void_p, c_int, c_int, c_int, c_int]),
        ("OpAStarFindPathBM", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int]),
        ("OpAStarFindPathWay", c_wchar_p, [op_handle, c_wchar_p]),
        ("OpSmoothPathByLOS", c_wchar_p, [op_handle, c_wchar_p]),
        ("OpSimplifyPath", c_wchar_p, [op_handle, c_wchar_p, c_double]),
        ("OpIsLineBlocked", c_int, [op_handle, c_int, c_int, c_int, c_int]),
        ("OpFindNearestPathPoint", c_int, [op_handle, c_wchar_p, c_int, c_int, c_int_p, c_int_p, c_int_p]),
        ("OpPointInPolygon", c_int, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpCapturePre", c_int, [op_handle, c_wchar_p]),
        ("OpSetScreenDataMode", c_int, [op_handle, c_int]),
        ("OpAStarFindPath", c_wchar_p, [op_handle, c_int, c_int, c_wchar_p, c_int, c_int, c_int, c_int]),
        ("OpFindNearestPos", c_wchar_p, [op_handle, c_wchar_p, c_int, c_int, c_int]),
        ("OpEnumWindow", c_wchar_p, [op_handle, intptr_t, c_wchar_p, c_wchar_p, c_int]),
        ("OpEnumWindowByProcess", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p, c_wchar_p, c_int]),
        # ---- 窗口枚举补齐（批 B 2026-12-10）----
        # EnumWindowSuper 的 spec 语法：'|' 与 '&' 均为「与」分隔；class 精确 / title 精确、
        # title=~ 为包含；level 0=顶层窗口，带 parent 时按相对 parent 的深度算（0=直接子窗口），
        # 不给 level 表示不限深度。find_type 0=逗号分隔 hwnd 列表 1=只取第一个；sort 0=Z 序 1=可见优先。
        ("OpGetWindowThreadId", c_int, [op_handle, intptr_t]),
        ("OpEnumWindowByProcessId", c_wchar_p, [op_handle, c_int, c_wchar_p, c_wchar_p, c_int]),
        ("OpEnumWindowSuper", c_wchar_p, [op_handle, c_wchar_p, c_int, c_int]),
        ("OpFindWindowSuper", c_int, [op_handle, c_wchar_p, intptr_t]),
        ("OpEnumProcess", c_wchar_p, [op_handle, c_wchar_p]),
        ("OpClientToScreen", c_int, [op_handle, intptr_t, c_int_p, c_int_p]),
        ("OpFindWindow", intptr_t, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpFindWindowByProcess", intptr_t, [op_handle, c_wchar_p, c_wchar_p, c_wchar_p]),
        ("OpFindWindowByProcessId", intptr_t, [op_handle, c_int, c_wchar_p, c_wchar_p]),
        ("OpFindWindowEx", intptr_t, [op_handle, intptr_t, c_wchar_p, c_wchar_p]),
        ("OpGetClientRect", c_int, [op_handle, intptr_t, c_int_p, c_int_p, c_int_p, c_int_p]),
        ("OpGetClientSize", c_int, [op_handle, intptr_t, c_int_p, c_int_p]),
        ("OpGetForegroundFocus", intptr_t, [op_handle]),
        ("OpGetForegroundWindow", intptr_t, [op_handle]),
        ("OpGetMousePointWindow", intptr_t, [op_handle]),
        ("OpGetPointWindow", intptr_t, [op_handle, c_int, c_int]),
        ("OpGetProcessInfo", c_wchar_p, [op_handle, c_int]),
        # 自动发现链（2026-12-09）：VNC 地址 / VMware 虚拟机
        ("OpVncFindAddr", c_wchar_p, [op_handle, intptr_t, c_int, c_wchar_p, c_int]),
        ("OpEnumVm", c_wchar_p, [op_handle, c_int]),
        ("OpGetSpecialWindow", intptr_t, [op_handle, c_int]),
        ("OpGetWindow", intptr_t, [op_handle, intptr_t, c_int]),
        ("OpGetWindowClass", c_wchar_p, [op_handle, intptr_t]),
        ("OpGetWindowProcessId", c_int, [op_handle, intptr_t]),
        ("OpGetWindowProcessPath", c_wchar_p, [op_handle, intptr_t]),
        ("OpGetWindowRect", c_int, [op_handle, intptr_t, c_int_p, c_int_p, c_int_p, c_int_p]),
        ("OpGetWindowState", c_int, [op_handle, intptr_t, c_int]),
        ("OpGetWindowTitle", c_wchar_p, [op_handle, intptr_t]),
        ("OpMoveWindow", c_int, [op_handle, intptr_t, c_int, c_int]),
        ("OpScreenToClient", c_int, [op_handle, intptr_t, c_int_p, c_int_p]),
        ("OpSendPaste", c_int, [op_handle, intptr_t]),
        ("OpSetClientSize", c_int, [op_handle, intptr_t, c_int, c_int]),
        ("OpSetWindowState", c_int, [op_handle, intptr_t, c_int]),
        ("OpSetWindowSize", c_int, [op_handle, intptr_t, c_int, c_int]),
        ("OpLayoutWindows", c_int, [op_handle, c_wchar_p, c_int, c_int, c_int, c_int, c_int, c_int, c_int, c_int, c_int, c_int]),
        ("OpSetWindowText", c_int, [op_handle, intptr_t, c_wchar_p]),
        ("OpSetWindowTransparent", c_int, [op_handle, intptr_t, c_int]),
        ("OpSendString", c_int, [op_handle, intptr_t, c_wchar_p]),
        ("OpSendStringIme", c_int, [op_handle, intptr_t, c_wchar_p]),
        ("OpRunApp", c_int, [op_handle, c_wchar_p, c_int, ctypes.POINTER(c_uint32)]),
        ("OpWinExec", c_int, [op_handle, c_wchar_p, c_int]),
        ("OpGetCmdStr", c_wchar_p, [op_handle, c_wchar_p, c_int]),
        ("OpSetClipboard", c_int, [op_handle, c_wchar_p]),
        ("OpGetClipboard", c_wchar_p, [op_handle]),
        ("OpDelay", c_int, [op_handle, c_int]),
        ("OpDelays", c_int, [op_handle, c_int, c_int]),
        ("OpGetScreenWidth", c_int, [op_handle]),
        ("OpGetScreenHeight", c_int, [op_handle]),
        ("OpGetScreenDepth", c_int, [op_handle]),
        ("OpGetDPI", c_int, [op_handle]),
        ("OpGetTime", c_wchar_p, [op_handle]),
        ("OpBeep", c_int, [op_handle, c_int, c_int]),
        ("OpGetRandomNumber", c_int, [op_handle, c_int, c_int]),
        ("OpGetRandomDouble", c_double, [op_handle, c_double, c_double]),
        ("OpGaiLu", c_int, [op_handle, c_int]),
        ("OpGetMachineCode", c_wchar_p, [op_handle]),
        ("OpIsElevated", c_int, [op_handle]),
        ("OpLockWindowPosition", c_int, [op_handle, intptr_t, c_int]),
        ("OpLockWindowSize", c_int, [op_handle, intptr_t, c_int]),
        ("OpDisableMinMax", c_int, [op_handle, intptr_t, c_int]),
        ("OpSetIme", c_int, [op_handle, intptr_t, c_int]),
        ("OpGetFPS", c_int, [op_handle]),
        ("OpDownCpu", c_int, [op_handle, c_int, c_int]),
        ("OpBindWindow", c_int, [op_handle, intptr_t, c_wchar_p, c_wchar_p, c_wchar_p, c_int]),
        ("OpBindWindowEx", c_int, [op_handle, intptr_t, intptr_t, c_wchar_p, c_wchar_p, c_wchar_p, c_int]),
        ("OpUnBindWindow", c_int, [op_handle]),
        ("OpLockInput", c_int, [op_handle, c_int]),
        ("OpSetDxAttr", c_int, [op_handle, c_int, c_int]),
        ("OpGetDxAttr", c_int, [op_handle]),
        # 窗口假激活（2026-12-09）
        ("OpSetFakeActive", c_int, [op_handle, c_int]),
        ("OpGetFakeActive", c_int, [op_handle]),
        ("OpGetBindWindow", intptr_t, [op_handle]),
        ("OpIsBind", c_int, [op_handle]),
        ("OpGetDisplayMethod", c_wchar_p, [op_handle]),
        ("OpGetCursorPos", c_int, [op_handle, c_int_p, c_int_p]),
        ("OpGetCursorShape", c_wchar_p, [op_handle]),
        ("OpMoveR", c_int, [op_handle, c_int, c_int]),
        ("OpMoveTo", c_int, [op_handle, c_int, c_int]),
        ("OpMoveToEx", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int]),
        ("OpMoveToSmooth", c_int, [op_handle, c_int, c_int, c_int]),
        ("OpMoveToExSmooth", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_int]),
        ("OpMovePath", c_int, [op_handle, c_wchar_p, c_int]),
        ("OpDragPath", c_int, [op_handle, c_wchar_p, c_int]),
        ("OpSetMouseTrajectory", c_int, [op_handle, c_int, c_int, c_int, c_int, c_int, c_int]),
        ("OpLeftClick", c_int, [op_handle]),
        ("OpLeftDoubleClick", c_int, [op_handle]),
        ("OpLeftDown", c_int, [op_handle]),
        ("OpLeftUp", c_int, [op_handle]),
        ("OpMiddleClick", c_int, [op_handle]),
        ("OpMiddleDoubleClick", c_int, [op_handle]),
        ("OpMiddleDown", c_int, [op_handle]),
        ("OpMiddleUp", c_int, [op_handle]),
        ("OpRightClick", c_int, [op_handle]),
        ("OpRightDoubleClick", c_int, [op_handle]),
        ("OpRightDown", c_int, [op_handle]),
        ("OpRightUp", c_int, [op_handle]),
        ("OpXButton1Click", c_int, [op_handle]),
        ("OpXButton1DoubleClick", c_int, [op_handle]),
        ("OpXButton1Down", c_int, [op_handle]),
        ("OpXButton1Up", c_int, [op_handle]),
        ("OpXButton2Click", c_int, [op_handle]),
        ("OpXButton2DoubleClick", c_int, [op_handle]),
        ("OpXButton2Down", c_int, [op_handle]),
        ("OpXButton2Up", c_int, [op_handle]),
        ("OpWheel", c_int, [op_handle, c_int]),
        ("OpHWheel", c_int, [op_handle, c_int]),
        ("OpWheelDown", c_int, [op_handle]),
        ("OpWheelUp", c_int, [op_handle]),
        ("OpSetMouseDelay", c_int, [op_handle, c_wchar_p, c_int]),
        # ---- 鼠标模拟方式（批 B 2026-12-10）----
        # SetSimMode 0=SendInput 硬件级（默认）1=PostMessage 消息级（不动真实光标）；
        # GetMouseSpeed 读系统指针速度 1~20（读不到 0）；EnableMouseAccuracy 1=关系统指针加速。
        ("OpSetSimMode", c_int, [op_handle, c_int]),
        ("OpGetMouseSpeed", c_int, [op_handle]),
        ("OpEnableMouseAccuracy", c_int, [op_handle, c_int]),
        ("OpGetKeyState", c_int, [op_handle, c_int]),
        ("OpKeyDown", c_int, [op_handle, c_int]),
        ("OpKeyDownChar", c_int, [op_handle, c_wchar_p]),
        ("OpKeyUp", c_int, [op_handle, c_int]),
        ("OpKeyUpChar", c_int, [op_handle, c_wchar_p]),
        ("OpWaitKey", c_int, [op_handle, c_int, c_int]),
        ("OpKeyPress", c_int, [op_handle, c_int]),
        ("OpKeyPressChar", c_int, [op_handle, c_wchar_p]),
        ("OpSetKeypadDelay", c_int, [op_handle, c_wchar_p, c_int]),
        ("OpKeyPressStr", c_int, [op_handle, c_wchar_p, c_int]),
        ("OpCapture", c_int, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p]),
        ("OpCmpColor", c_int, [op_handle, c_int, c_int, c_wchar_p, c_double]),
        ("OpFindColor", c_int, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_int, c_int_p, c_int_p]),
        ("OpFindColorEx", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_int]),
        ("OpFindMultiColor", c_int, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_wchar_p, c_double, c_int, c_int_p, c_int_p]),
        ("OpFindMultiColorEx", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_wchar_p, c_double, c_int]),
        ("OpFindPic", c_int, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_wchar_p, c_double, c_int, c_int_p, c_int_p]),
        ("OpFindPicEx", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_wchar_p, c_double, c_int]),
        ("OpFindPicExS", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_wchar_p, c_double, c_int]),
        ("OpFindColorBlock", c_int, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_int, c_int, c_int, c_int_p, c_int_p]),
        ("OpFindColorBlockEx", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_int, c_int, c_int]),
        ("OpGetColor", c_wchar_p, [op_handle, c_int, c_int]),
        # 区域平均色 / 光标热点（2026-12-09）
        ("OpGetAveRGB", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int]),
        ("OpGetAveHSV", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int]),
        ("OpGetCursorSpot", c_wchar_p, [op_handle]),
        ("OpGetColorNum", c_int, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double]),
        ("OpSetDisplayInput", c_int, [op_handle, c_wchar_p]),
        # 测试钩子（无 handle 参数）：直接驱动 BindingSession::requestCapture 的 pic/mem 路径。
        # out_pixel 是 unsigned char[4] 出参缓冲，用 POINTER(c_ubyte) 传（调用方给 create_string_buffer(4)）。
        ("OpRequestCaptureForTest", c_int,
         [ctypes.c_wchar_p, c_int, c_int, c_int, c_int, ctypes.POINTER(ctypes.c_ubyte)]),
        ("OpLoadPic", c_int, [op_handle, c_wchar_p]),
        ("OpFreePic", c_int, [op_handle, c_wchar_p]),
        ("OpLoadMemPic", c_int, [op_handle, c_wchar_p, c_void_p, c_int]),
        ("OpGetPicSize", c_int, [op_handle, c_wchar_p, c_int_p, c_int_p]),
        ("OpGetScreenData", c_size_t, [op_handle, c_int, c_int, c_int, c_int, c_int_p]),
        ("OpGetScreenDataBmp", c_size_t, [op_handle, c_int, c_int, c_int, c_int, c_int_p, c_int_p]),
        ("OpGetScreenFrameInfo", None, [op_handle, c_int_p, c_int_p]),
        ("OpMatchPicName", c_wchar_p, [op_handle, c_wchar_p]),
        ("OpCvLoadTemplate", c_int, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpCvLoadMaskedTemplate", c_int, [op_handle, c_wchar_p, c_wchar_p, c_wchar_p]),
        ("OpCvRemoveTemplate", c_int, [op_handle, c_wchar_p]),
        ("OpCvRemoveAllTemplates", c_int, [op_handle]),
        ("OpCvHasTemplate", c_int, [op_handle, c_wchar_p]),
        ("OpCvGetTemplateCount", c_int, [op_handle]),
        ("OpCvGetAllTemplateNames", c_wchar_p, [op_handle]),
        ("OpCvGetOpenCvVersion", c_wchar_p, [op_handle]),
        ("OpCvLoadTemplateList", c_int, [op_handle, c_wchar_p]),
        ("OpCvToGray", c_int, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpCvToBinary", c_int, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpCvToEdge", c_int, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpCvToOutline", c_int, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpCvDenoise", c_int, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpCvEqualize", c_int, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpCvCLAHE", c_int, [op_handle, c_wchar_p, c_wchar_p, c_double, c_int]),
        ("OpCvBlur", c_int, [op_handle, c_wchar_p, c_wchar_p, c_wchar_p, c_int]),
        ("OpCvSharpen", c_int, [op_handle, c_wchar_p, c_wchar_p, c_double]),
        ("OpCvCropValid", c_int, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpCvConnectedComponents", c_wchar_p, [op_handle, c_wchar_p, c_double]),
        ("OpCvFindContours", c_wchar_p, [op_handle, c_wchar_p, c_double]),
        ("OpCvPreprocessPipeline", c_int, [op_handle, c_wchar_p, c_wchar_p, c_wchar_p]),
        ("OpCvCrop", c_int, [op_handle, c_wchar_p, c_int, c_int, c_int, c_int, c_wchar_p]),
        ("OpCvResize", c_int, [op_handle, c_wchar_p, c_int, c_int, c_wchar_p]),
        ("OpCvThreshold", c_int, [op_handle, c_wchar_p, c_wchar_p, c_double, c_double, c_wchar_p]),
        ("OpCvInRange", c_int, [op_handle, c_wchar_p, c_wchar_p, c_wchar_p, c_wchar_p, c_wchar_p]),
        ("OpCvMorphology", c_int, [op_handle, c_wchar_p, c_wchar_p, c_wchar_p, c_int, c_int]),
        ("OpCvThin", c_int, [op_handle, c_wchar_p, c_wchar_p, c_wchar_p]),
        ("OpCvMatchTemplate", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_int, c_int, c_int, c_int]),
        ("OpCvMatchTemplateScale", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_wchar_p, c_double, c_int, c_int]),
        ("OpCvMatchAnyTemplate", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_int, c_int, c_int, c_int]),
        ("OpCvMatchAllTemplates", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_int, c_int, c_int, c_int]),
        ("OpCvFeatureMatchTemplate", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double]),
        ("OpCvEdgeMatchTemplate", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double]),
        ("OpCvShapeMatchTemplate", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double]),
        ("OpCvMatchTemplateRot", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_wchar_p, c_double, c_int, c_int]),
        ("OpSetOcrEngine", c_int, [op_handle, c_wchar_p, c_wchar_p, c_wchar_p]),
        ("OpSetYoloEngine", c_int, [op_handle, c_wchar_p, c_wchar_p, c_wchar_p]),
        ("OpYoloDetect", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_double, c_double]),
        ("OpYoloDetectFromFile", c_wchar_p, [op_handle, c_wchar_p, c_double, c_double]),
        ("OpSetDict", c_int, [op_handle, c_int, c_wchar_p]),
        ("OpEnableShareDict", c_int, [op_handle, c_wchar_p]),
        ("OpGetDict", c_wchar_p, [op_handle, c_int, c_int]),
        ("OpSetMemDict", c_int, [op_handle, c_int, c_void_p, c_int]),
        ("OpUseDict", c_int, [op_handle, c_int]),
        ("OpAddDict", c_int, [op_handle, c_int, c_wchar_p]),
        ("OpRemoveDict", c_int, [op_handle, c_int, c_wchar_p]),
        ("OpSaveDict", c_int, [op_handle, c_int, c_wchar_p]),
        ("OpClearDict", c_int, [op_handle, c_int]),
        ("OpGetDictCount", c_int, [op_handle, c_int]),
        ("OpGetNowDict", c_int, [op_handle]),
        ("OpSetBinaryPreprocess", c_int, [op_handle, c_int, c_int, c_int, c_int]),
        ("OpGetBinaryPreprocess", c_int, [op_handle, c_int_p, c_int_p, c_int_p, c_int_p]),
        ("OpFetchWord", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_wchar_p]),
        ("OpFetchWordEx", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_wchar_p]),
        ("OpExtractWordRects", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_int]),
        (
            "OpExtractWordRectsEx",
            c_wchar_p,
            [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_int, c_int, c_int],
        ),
        ("OpFetchWords", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_wchar_p, c_int]),
        (
            "OpFetchWordsEx",
            c_wchar_p,
            [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_wchar_p, c_int, c_int, c_int],
        ),
        (
            "OpFetchWordsByRects",
            c_wchar_p,
            [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_wchar_p, c_wchar_p],
        ),
        ("OpGetBinaryPreview", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_int_p]),
        ("OpGetWordPreview", c_wchar_p, [op_handle, c_wchar_p, c_int_p]),
        ("OpCheckWordDict", c_wchar_p, [op_handle, c_wchar_p, c_int_p]),
        ("OpNormalizeWordDict", c_wchar_p, [op_handle, c_wchar_p, c_int_p]),
        ("OpRenameWordDict", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p, c_int_p]),
        ("OpGetWordsNoDict", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p]),
        ("OpGetWordResultCount", c_int, [op_handle, c_wchar_p]),
        ("OpGetWordResultPos", c_int, [op_handle, c_wchar_p, c_int, c_int_p, c_int_p]),
        ("OpGetWordResultStr", c_wchar_p, [op_handle, c_wchar_p, c_int]),
        ("OpOcr", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double]),
        ("OpOcrEx", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double]),
        # 免字库 OCR 归一入口：color 为空 → 原图直识别；非空 → 按颜色二值化
        ("OpAutoOcr", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double]),
        ("OpOcrAutoColor", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double]),
        ("OpOcrAutoColorLine", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double]),
        ("OpOcrAutoColorEx", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_int_p]),
        ("OpOcrAutoColorFromFile", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p, c_double]),
        # 旧名废弃别名（C 层转发到新名），保留兼容已有脚本
        ("OpAutoOcrLine", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double]),
        ("OpAutoOcrEx", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_int_p]),
        ("OpFindStr", c_int, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_wchar_p, c_double, c_int_p, c_int_p]),
        ("OpFindStrEx", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_wchar_p, c_double]),
        ("OpOcrAuto", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_double]),
        ("OpOcrFromFile", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p, c_double]),
        ("OpOcrAutoFromFile", c_wchar_p, [op_handle, c_wchar_p, c_double]),
        ("OpFindLine", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double]),
        ("OpFindLineEx", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_int_p]),
        ("OpWriteData", c_int, [op_handle, intptr_t, c_wchar_p, c_wchar_p, c_int]),
        ("OpReadData", c_wchar_p, [op_handle, intptr_t, c_wchar_p, c_int]),
        ("OpReadInt", c_int, [op_handle, intptr_t, c_wchar_p, c_int, c_int64_p]),
        ("OpWriteInt", c_int, [op_handle, intptr_t, c_wchar_p, c_int, ctypes.c_int64]),
        ("OpReadFloat", c_int, [op_handle, intptr_t, c_wchar_p, c_float_p]),
        ("OpWriteFloat", c_int, [op_handle, intptr_t, c_wchar_p, c_float]),
        ("OpReadDouble", c_int, [op_handle, intptr_t, c_wchar_p, c_double_p]),
        ("OpWriteDouble", c_int, [op_handle, intptr_t, c_wchar_p, c_double]),
        ("OpReadString", c_wchar_p, [op_handle, intptr_t, c_wchar_p, c_int, c_int]),
        ("OpWriteString", c_int, [op_handle, intptr_t, c_wchar_p, c_int, c_wchar_p]),
        ("OpFindData", c_wchar_p, [op_handle, intptr_t, c_wchar_p, c_wchar_p]),
        ("OpFindDataEx", c_wchar_p, [op_handle, intptr_t, c_wchar_p, c_wchar_p, c_int, c_int]),
        # ---- 批次 E（2026-12-10）：内存类型化搜索 ----
        ("OpFindInt", c_wchar_p, [op_handle, intptr_t, c_wchar_p, c_int, ctypes.c_longlong, c_int, c_int]),
        ("OpFindFloat", c_wchar_p, [op_handle, intptr_t, c_wchar_p, c_double, c_int, c_int]),
        ("OpFindDouble", c_wchar_p, [op_handle, intptr_t, c_wchar_p, c_double, c_int, c_int]),
        ("OpFindString", c_wchar_p, [op_handle, intptr_t, c_wchar_p, c_wchar_p, c_int, c_int, c_int]),
        ("OpGetModuleBaseAddr", c_wchar_p, [op_handle, intptr_t, c_wchar_p]),
        ("OpFindColorBlockExS", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_int, c_int, c_int, c_int]),
        ("OpFindLineExS", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_int, c_int_p]),
        # ---- 运行时补充（2026-10-16 绑定补齐）----
        ("OpSortPosDistance", c_wchar_p, [op_handle, c_wchar_p, c_int, c_int, c_int]),
        ("OpFindNearestFeasiblePoint", c_wchar_p, [op_handle, c_int, c_int]),
        ("OpEnableDebugPrivilege", c_int, [op_handle]),
        ("OpGetLastErrorString", c_wchar_p, [op_handle]),
        ("OpMd5", c_wchar_p, [op_handle, c_wchar_p]),
        ("OpSha1", c_wchar_p, [op_handle, c_wchar_p]),
        ("OpBase64Encode", c_wchar_p, [op_handle, c_wchar_p]),
        ("OpBase64Decode", c_wchar_p, [op_handle, c_wchar_p]),
        # ---- 颜色转换 / 坐标过滤 / 哈希增强（2026-11-22）----
        ("OpExcludePos", c_wchar_p, [op_handle, c_wchar_p, c_int, c_wchar_p, c_int_p]),
        ("OpGetDenseRect", c_wchar_p, [op_handle, c_wchar_p, c_int, c_int, c_int, c_int_p]),
        ("OpHex2RGB", c_int, [op_handle, c_wchar_p, c_int_p, c_int_p, c_int_p]),
        ("OpHex2ARGB", c_int, [op_handle, c_wchar_p, c_int_p, c_int_p, c_int_p, c_int_p]),
        ("OpARGB2Hex", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int]),
        ("OpRGB2HSV", c_int, [op_handle, c_int, c_int, c_int, c_double_p, c_double_p, c_double_p]),
        ("OpHex2HSV", c_int, [op_handle, c_wchar_p, c_double_p, c_double_p, c_double_p]),
        ("OpGetColorHex", c_wchar_p, [op_handle, c_int, c_int, c_int]),
        # 红蓝互换（批 A 2026-12-10，迁移自 dx 的 RGB2BGR / BGR2RGB）：
        # 两个方向变换相同（都是 R↔B），保留两个名字只为让迁移脚本逐行对应。
        ("OpRGB2BGR", c_wchar_p, [op_handle, c_wchar_p]),
        ("OpBGR2RGB", c_wchar_p, [op_handle, c_wchar_p]),
        ("OpSha256", c_wchar_p, [op_handle, c_wchar_p]),
        ("OpHmacSha256", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpGenerateRandomBytes", c_wchar_p, [op_handle, c_int]),
        ("OpGenerateGuid", c_wchar_p, [op_handle]),
        ("OpDrawRect", c_int, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_int]),
        ("OpDrawLine", c_int, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_int]),
        ("OpDrawText", c_int, [op_handle, c_int, c_int, c_wchar_p, c_wchar_p, c_int]),
        ("OpDrawClear", c_int, [op_handle]),
        ("OpDrawSetVisible", c_int, [op_handle, c_int]),
        # ---- 绘制补齐（批 B 2026-11-22 + 批 G 2026-11-23）----
        ("OpDrawCircle", c_int, [op_handle, c_int, c_int, c_int, c_wchar_p, c_int]),
        ("OpDrawImage", c_int, [op_handle, c_int, c_int, c_wchar_p, c_int]),
        ("OpDrawRectEx", c_int, [op_handle, c_int, c_int, c_int, c_int, c_int, c_int]),
        ("OpDrawCircleEx", c_int, [op_handle, c_int, c_int, c_int, c_int]),
        ("OpDrawTextEx", c_int, [op_handle, c_int, c_int, c_wchar_p, c_int]),
        ("OpDrawClearBind", c_int, [op_handle]),
        ("OpDrawGetCount", c_int, [op_handle, c_int_p, c_int_p]),
        ("OpDrawSetColor", c_int, [op_handle, c_wchar_p]),
        ("OpDrawSetFill", c_int, [op_handle, c_int, c_wchar_p]),
        ("OpDrawImageEx", c_int, [op_handle, c_int, c_int, c_wchar_p, c_int]),
        ("OpDrawImageFromHandle", c_int, [op_handle, c_int, c_int, c_wchar_p, c_int]),
        ("OpDrawRectTag", c_int, [op_handle, c_wchar_p, c_int, c_int, c_int, c_int, c_wchar_p, c_int]),
        ("OpDrawRectExTag", c_int, [op_handle, c_wchar_p, c_int, c_int, c_int, c_int, c_int, c_int]),
        ("OpDrawRemoveTag", c_int, [op_handle, c_wchar_p]),
        # ---- UIA 元素层（批 H 2026-11-23）----
        ("OpUiaDump", c_wchar_p, [op_handle, intptr_t, c_int]),
        ("OpUiaFind", c_wchar_p, [op_handle, intptr_t, c_wchar_p, c_int]),
        ("OpUiaFromPoint", c_wchar_p, [op_handle, c_int, c_int]),
        ("OpUiaInvoke", c_int, [op_handle, c_int]),
        ("OpUiaGetValue", c_wchar_p, [op_handle, c_int]),
        ("OpUiaSetValue", c_int, [op_handle, c_int, c_wchar_p]),
        ("OpUiaRelease", c_int, [op_handle, c_int]),
        ("OpUiaReleaseAll", c_int, [op_handle]),
        # ---- 汇编模块（批 D 补齐 2026-11-23）----
        # 返回值都是 JSON 字符串（成功 {"ok":1,...}，失败 {"ok":0,"code":-1,"error":"..."}），
        # 所以统一用 c_wchar_p；int* ret 出参走 _call_string_with_int。
        ("OpAsmCall", c_wchar_p, [op_handle, intptr_t, c_wchar_p, c_int, ctypes.POINTER(c_int)]),
        ("OpAssemble", c_wchar_p, [op_handle, c_wchar_p, c_int, ctypes.POINTER(c_int)]),
        ("OpDisassemble", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p, c_int, c_int, ctypes.POINTER(c_int)]),
        # ---- 输入时间轴 + 并发自省（批 E/F；此前 ctypes 层整段漏绑，API 有导出但 Python 调不到）----
        # 返回 JSON 串的统一用 c_wchar_p；带 int* ret 的用 POINTER(c_int)。
        ("OpConcurrencyInfo", c_wchar_p, [op_handle]),
        ("OpInputSyncEnable", c_int, [op_handle, c_int, ctypes.POINTER(c_int)]),
        ("OpInputSyncLink", c_int, [op_handle, c_int, c_int, c_int, ctypes.POINTER(c_int)]),
        ("OpInputSyncStatus", c_wchar_p, [op_handle]),
        # ---- 输入监听 / 事件总线标识 ----
        # 回调是函数指针（op_input_monitor_callback），这里按 c_void_p 传：api.py 侧用
        # WINFUNCTYPE 包好后直接传入即可（ctypes 接受函数指针赋给 c_void_p），NULL 取消监听。
        ("OpSetInputMonitor", c_int, [op_handle, c_void_p, c_void_p, ctypes.POINTER(c_int)]),
        # 诊断：返回输入事件总线单例的标识指针（两个模块应拿到相同值），只排障用。
        ("OpInputBusIdentity", c_void_p, [op_handle]),
        ("OpInputRecord", c_wchar_p, [op_handle, c_int, c_wchar_p, ctypes.POINTER(c_int)]),
        ("OpInputRecordGetPath", c_wchar_p, [op_handle]),

        ("OpInputRecordSystem", c_wchar_p, [op_handle, c_int, c_wchar_p, ctypes.POINTER(c_int)]),
        ("OpInputRecordSystemEx", c_wchar_p,
         [op_handle, c_int, c_wchar_p, c_wchar_p, ctypes.POINTER(c_int)]),
        ("OpSetPlaybackSmooth", c_int, [op_handle, c_int, ctypes.POINTER(c_int)]),
        ("OpGetPlaybackSmooth", c_int, [op_handle]),
        ("OpInputPlayback", c_wchar_p,
         [op_handle, c_int, c_wchar_p, c_double, c_int, ctypes.POINTER(c_int)]),
        ("OpGetCursorImage", c_wchar_p, [op_handle]),
        ("OpIsDisplayDead", c_int, [op_handle, c_int, c_int, c_int, c_int, c_int, c_int]),
        ("OpCvRotate", c_int, [op_handle, c_wchar_p, c_wchar_p, c_double]),
        ("OpCvFlip", c_int, [op_handle, c_wchar_p, c_wchar_p, c_int]),
        # ---- 图像句柄池（批次 D 2026-12-10）：句柄是 int64 不透明值，用 op_handle（void*，
        # x64/x86 下与 int64/intptr 同宽）传递。0 一律表示失败。
        ("OpCvImread", op_handle, [op_handle, c_wchar_p, c_int]),
        ("OpCvFromBuffer", op_handle, [op_handle, c_void_p, c_int, c_int, c_int, c_int]),
        ("OpCvClone", op_handle, [op_handle, op_handle]),
        ("OpCvGetInfo", c_int,
         [op_handle, op_handle, c_int_p, c_int_p, c_int_p, c_int_p, c_int_p]),
        ("OpCvGetData", c_void_p, [op_handle, op_handle]),
        ("OpCvRelease", c_int, [op_handle, op_handle]),
        # ---- 图像句柄池运算（批次 D-2b）：输入句柄 + 输出句柄，失败时不动 out ----
        ("OpCvImwrite", c_int, [op_handle, op_handle, c_wchar_p, c_int_p]),
        ("OpCvImdecode", op_handle, [op_handle, c_void_p, c_int, c_int]),
        ("OpCvToGrayEx", c_int, [op_handle, op_handle, op_handle, c_int_p]),
        ("OpCvThresholdEx", c_int,
         [op_handle, op_handle, op_handle, c_double, c_double, c_int, c_int_p]),
        ("OpCvCvtColorEx", c_int, [op_handle, op_handle, op_handle, c_int, c_int_p]),
        ("OpCvResizeEx", c_int, [op_handle, op_handle, op_handle, c_int, c_int, c_int, c_int_p]),
        ("OpCvSplit", c_int,
         [op_handle, op_handle, op_handle, op_handle, op_handle, op_handle, c_int_p, c_int_p]),
        ("OpCvMerge", c_int,
         [op_handle, op_handle, op_handle, op_handle, op_handle, op_handle, c_int_p]),
        ("OpCvAdaptiveThreshold", c_int,
         [op_handle, op_handle, op_handle, c_double, c_int, c_int, c_int, c_double, c_int_p]),
        ("OpCvBitwise", c_int, [op_handle, op_handle, op_handle, op_handle, c_int, c_int_p]),
        ("OpCvDistanceTransform", c_int, [op_handle, op_handle, op_handle, c_int, c_int, c_int_p]),
        ("OpCvFloodFill", c_int,
         [op_handle, op_handle, c_int, c_int, c_int, c_int, c_int, c_int_p]),
        ("OpCvMinMaxLoc", c_int,
         [op_handle, op_handle, c_double_p, c_double_p, c_int_p, c_int_p, c_int_p, c_int_p, c_int_p]),
        ("OpCvDraw", c_int, [op_handle, op_handle, c_wchar_p, c_int, c_int, c_int_p]),
        ("OpOcrWarmup", c_int, [op_handle]),
        ("OpSetOcrMemoEnabled", c_int, [op_handle, c_int]),
        ("OpGetOcrMemoHits", c_int, [op_handle]),
        ("OpGetOcrMemoMisses", c_int, [op_handle]),
        # ---- 批次 F（2026-12-11）：OCR 参数微调 8 项 ----
        ("OpSetMinRowGap", c_int, [op_handle, c_int]),
        ("OpSetMinColGap", c_int, [op_handle, c_int]),
        ("OpSetWordGap", c_int, [op_handle, c_int]),
        ("OpSetWordLineHeight", c_int, [op_handle, c_int]),
        ("OpSetExactOcr", c_int, [op_handle, c_int]),
        ("OpSetRowGapNoDict", c_int, [op_handle, c_int]),
        ("OpSetColGapNoDict", c_int, [op_handle, c_int]),
        ("OpSetDictPwd", c_int, [op_handle, c_wchar_p]),
        ("OpGetModuleSize", ctypes.c_long, [op_handle, intptr_t, c_wchar_p]),
        ("OpGetModuleInfoList", c_wchar_p, [op_handle, intptr_t]),
        ("OpVirtualProtectEx", c_int, [op_handle, intptr_t, c_wchar_p, ctypes.c_long, c_int, c_int_p]),
        ("OpVirtualAllocEx", c_wchar_p, [op_handle, intptr_t, c_wchar_p, ctypes.c_long, c_int, c_int]),
        ("OpSetMemHandleCacheEnabled", c_int, [op_handle, c_int]),
        ("OpGetMemHandleCacheHits", c_int, [op_handle]),
        ("OpGetMemHandleCacheMisses", c_int, [op_handle]),
        # ---- 批次 E（2026-12-10）：进程管理侧 ----
        ("OpVirtualQueryEx", c_wchar_p, [op_handle, intptr_t, c_wchar_p]),
        ("OpFreeProcessMemory", c_int, [op_handle, intptr_t, c_wchar_p, ctypes.c_long, c_int]),
        ("OpGetRemoteApiAddress", c_wchar_p, [op_handle, intptr_t, c_wchar_p, c_wchar_p]),
        ("OpGetCommandLine", c_wchar_p, [op_handle, intptr_t]),
        ("OpOpenProcess", c_int, [op_handle, intptr_t, c_int_p]),
        # ---- 文件模块 ----
        ("OpFileExists", c_int, [op_handle, c_wchar_p]),
        ("OpCreateFolder", c_int, [op_handle, c_wchar_p]),
        ("OpDeleteFolder", c_int, [op_handle, c_wchar_p]),
        ("OpGetFileList", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpCopyFile", c_int, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpMoveFile", c_int, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpDeleteFile", c_int, [op_handle, c_wchar_p]),
        ("OpGetFileSize", intptr_t, [op_handle, c_wchar_p, c_int_p]),
        ("OpReadFileString", c_wchar_p, [op_handle, c_wchar_p]),
        ("OpWriteStringToFile", c_int, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpGetFileName", c_wchar_p, [op_handle, c_wchar_p, c_int]),
        ("OpToAbsolutePath", c_wchar_p, [op_handle, c_wchar_p]),
        # ---- INI 读写（批 A 2026-12-10）----
        # UTF-8 带 BOM 落盘；节名/键名大小写不敏感；写回保留注释与节顺序；
        # 写入是原子替换（先写 .optmp 再 MoveFileEx）；Enum* 返回 "a|b|c"，EnumIniKey 的
        # section 传空串 = 枚举全文所有键（去重保序）。
        ("OpReadIni", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p, c_wchar_p, c_wchar_p]),
        ("OpWriteIni", c_int, [op_handle, c_wchar_p, c_wchar_p, c_wchar_p, c_wchar_p]),
        ("OpDeleteIni", c_int, [op_handle, c_wchar_p, c_wchar_p, c_wchar_p]),
        ("OpDeleteIniSection", c_int, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpEnumIniSection", c_wchar_p, [op_handle, c_wchar_p]),
        ("OpEnumIniKey", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpKeyPressHotkey", c_int, [op_handle, c_wchar_p]),
        ("OpGetWindowScale", c_wchar_p, [op_handle, intptr_t]),
        ("OpTerminateProcess", c_int, [op_handle, c_int]),
        ("OpTerminateProcessTree", c_int, [op_handle, c_int]),
        # ---- 二维码 ----
        ("OpDecodeQRCode", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int]),
        ("OpDecodeQRCodeFromFile", c_wchar_p, [op_handle, c_wchar_p]),
        ("OpCreateQRCode", c_int, [op_handle, c_wchar_p, c_wchar_p, c_int]),
        # ---- JSON 族 ----
        ("OpJsonIsValid", c_int, [op_handle, c_wchar_p]),
        ("OpJsonGetString", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpJsonGetNumber", c_int, [op_handle, c_wchar_p, c_wchar_p, c_double_p]),
        ("OpJsonGetBool", c_int, [op_handle, c_wchar_p, c_wchar_p, c_int_p]),
        ("OpJsonGetSize", c_int, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpJsonGetKeys", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpJsonSetString", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p, c_wchar_p]),
        ("OpJsonSetNumber", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p, c_double]),
        ("OpJsonSetBool", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p, c_int]),
        ("OpJsonAppend", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p, c_wchar_p]),
        ("OpJsonDelete", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p]),
        # ---- HTTP 小族 ----
        ("OpHttpGet", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p, c_int]),
        ("OpHttpPost", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p, c_wchar_p, c_int]),
        ("OpHttpDownloadFile", c_int, [op_handle, c_wchar_p, c_wchar_p, c_int]),

        # ---- 2026-11 批次：图像句柄 / 内存直操作 / 音频 / OCR&FindStr 增强 / YOLO Ex2 ----
        # 图像句柄注册表（一期地基）
        ("OpLoadImageMem", c_wchar_p, [op_handle, ctypes.c_char_p, c_int, c_int, c_int, c_wchar_p]),
        ("OpLoadImageBmp", c_wchar_p, [op_handle, ctypes.c_char_p, c_int]),
        ("OpFreeImage", c_int, [op_handle, c_wchar_p]),
        ("OpFreeAllImages", c_int, [op_handle]),
        ("OpGetImageSize", c_int, [op_handle, c_wchar_p, c_int_p, c_int_p, c_int_p]),
        ("OpGetImageData", c_int, [op_handle, c_wchar_p, c_wchar_p, c_void_p, c_int]),
        ("OpGetImageCount", c_int, [op_handle]),
        ("OpCropImage", c_wchar_p, [op_handle, c_wchar_p, c_int, c_int, c_int, c_int]),
        ("OpFindStrMem", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p, c_double]),
        # OCR 结构化 / 耗时自省
        ("OpOcrEx2", c_wchar_p, [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double]),
        ("OpOcrAutoColorEx2", c_wchar_p,
         [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_int_p]),
        ("OpOcrLastProfile", c_wchar_p, [op_handle]),
        ("OpAutoOcrFromFile", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p, c_double]),
        ("OpOcrFromMemEx2", c_wchar_p,
         [op_handle, c_wchar_p, c_int, c_int, c_int, c_int, c_wchar_p, c_double]),
        ("OpOcrAutoColorFromMemEx2", c_wchar_p,
         [op_handle, c_wchar_p, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_int_p]),
        # FindStr 增强
        ("OpFindStrBatch", c_wchar_p,
         [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_wchar_p, c_double]),
        ("OpFindStrEx2", c_wchar_p,
         [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_wchar_p, c_double, c_int]),
        # 免字库找字：GDI 渲染点阵 + 现有 FindStr 引擎（2026-12-09）
        ("OpFindStrWithFont", c_wchar_p,
         [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_wchar_p, c_int, c_wchar_p, c_double]),
        ("OpFindStrWithFontEx", c_wchar_p,
         [op_handle, c_int, c_int, c_int, c_int, c_wchar_p, c_wchar_p, c_int, c_int, c_int, c_int,
          c_wchar_p, c_double]),
        # 内存直操作二期：找图/找色/取色/计数/多色/色块
        ("OpFindPicFromMem", c_int,
         [op_handle, c_wchar_p, c_int, c_int, c_int, c_int, c_wchar_p, c_wchar_p, c_double, c_int,
          c_int_p, c_int_p]),
        ("OpFindPicExFromMem", c_wchar_p,
         [op_handle, c_wchar_p, c_int, c_int, c_int, c_int, c_wchar_p, c_wchar_p, c_double, c_int]),
        ("OpFindColorFromMem", c_int,
         [op_handle, c_wchar_p, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_int, c_int_p, c_int_p]),
        ("OpFindColorExFromMem", c_wchar_p,
         [op_handle, c_wchar_p, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_int]),
        ("OpGetColorFromMem", c_wchar_p, [op_handle, c_wchar_p, c_int, c_int]),
        ("OpCmpColorFromMem", c_int, [op_handle, c_wchar_p, c_int, c_int, c_wchar_p, c_double]),
        ("OpGetColorNumFromMem", c_int,
         [op_handle, c_wchar_p, c_int, c_int, c_int, c_int, c_wchar_p, c_double]),
        ("OpFindMultiColorFromMem", c_int,
         [op_handle, c_wchar_p, c_int, c_int, c_int, c_int, c_wchar_p, c_wchar_p, c_double, c_int,
          c_int_p, c_int_p]),
        ("OpFindMultiColorExFromMem", c_wchar_p,
         [op_handle, c_wchar_p, c_int, c_int, c_int, c_int, c_wchar_p, c_wchar_p, c_double, c_int]),
        ("OpFindColorBlockExFromMem", c_wchar_p,
         [op_handle, c_wchar_p, c_int, c_int, c_int, c_int, c_wchar_p, c_double, c_int, c_int, c_int]),
        # YOLO Ex2 / 内存版
        ("OpYoloDetectEx2", c_wchar_p,
         [op_handle, c_int, c_int, c_int, c_int, c_double, c_double, c_wchar_p, c_int_p]),
        ("OpYoloDetectFromFileEx2", c_wchar_p,
         [op_handle, c_wchar_p, c_double, c_double, c_wchar_p, c_int_p]),
        ("OpYoloDetectFromMem", c_wchar_p,
         [op_handle, c_wchar_p, c_int, c_int, c_int, c_int, c_double, c_double, c_int_p]),
        ("OpYoloDetectFromMemEx2", c_wchar_p,
         [op_handle, c_wchar_p, c_int, c_int, c_int, c_int, c_double, c_double, c_wchar_p, c_int_p]),
        # YOLO 任务维度：分类 / 分割 / 姿态 / 旋转框
        ("OpYoloClassify", c_wchar_p,
         [op_handle, c_int, c_int, c_int, c_int, c_int, c_int_p]),
        ("OpYoloClassifyFromFile", c_wchar_p,
         [op_handle, c_wchar_p, c_int, c_int_p]),
        ("OpYoloSegment", c_wchar_p,
         [op_handle, c_int, c_int, c_int, c_int, c_double, c_double, c_int_p]),
        ("OpYoloSegmentFromFile", c_wchar_p,
         [op_handle, c_wchar_p, c_double, c_double, c_int_p]),
        ("OpYoloPose", c_wchar_p,
         [op_handle, c_int, c_int, c_int, c_int, c_double, c_double, c_int_p]),
        ("OpYoloPoseFromFile", c_wchar_p,
         [op_handle, c_wchar_p, c_double, c_double, c_int_p]),
        ("OpYoloObb", c_wchar_p,
         [op_handle, c_int, c_int, c_int, c_int, c_double, c_double, c_int_p]),
        ("OpYoloObbFromFile", c_wchar_p,
         [op_handle, c_wchar_p, c_double, c_double, c_int_p]),
        # YOLO 任务族 Ex2 过滤变体（2026-11-26）：class_ids/labels 并集 + max_results 降序截断
        ("OpYoloClassifyEx2", c_wchar_p,
         [op_handle, c_int, c_int, c_int, c_int, c_int, c_wchar_p, c_int_p]),
        ("OpYoloClassifyFromFileEx2", c_wchar_p,
         [op_handle, c_wchar_p, c_int, c_wchar_p, c_int_p]),
        ("OpYoloSegmentEx2", c_wchar_p,
         [op_handle, c_int, c_int, c_int, c_int, c_double, c_double, c_wchar_p, c_int_p]),
        ("OpYoloSegmentFromFileEx2", c_wchar_p,
         [op_handle, c_wchar_p, c_double, c_double, c_wchar_p, c_int_p]),
        ("OpYoloPoseEx2", c_wchar_p,
         [op_handle, c_int, c_int, c_int, c_int, c_double, c_double, c_wchar_p, c_int_p]),
        ("OpYoloPoseFromFileEx2", c_wchar_p,
         [op_handle, c_wchar_p, c_double, c_double, c_wchar_p, c_int_p]),
        ("OpYoloObbEx2", c_wchar_p,
         [op_handle, c_int, c_int, c_int, c_int, c_double, c_double, c_wchar_p, c_int_p]),
        ("OpYoloObbFromFileEx2", c_wchar_p,
         [op_handle, c_wchar_p, c_double, c_double, c_wchar_p, c_int_p]),
        ("OpYoloGetModelInfo", c_wchar_p, [op_handle]),
        # YOLO 命名模型平台：多模型注册表 / 热切换 / 设备枚举 / 加密模型包
        ("OpYoloLoadModel", c_wchar_p,
         [op_handle, c_wchar_p, c_wchar_p, c_wchar_p, c_int_p]),
        ("OpYoloUseModel", c_int, [op_handle, c_wchar_p]),
        ("OpYoloReleaseModel", c_int, [op_handle, c_wchar_p]),
        ("OpYoloListModels", c_wchar_p, [op_handle]),
        ("OpYoloListDevices", c_wchar_p, [op_handle]),
        ("OpYoloEncryptModel", c_int, [op_handle, c_wchar_p, c_wchar_p, c_wchar_p]),
        ("OpYoloDecryptModel", c_int, [op_handle, c_wchar_p, c_wchar_p, c_wchar_p]),
        # 加密补全：AES-256-GCM / PBKDF2-SHA256 / 流式文件哈希 / RSA PKCS#1 v1.5
        ("OpAesEncrypt", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpAesDecrypt", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpPbkdf2Sha256", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p, c_int, c_int]),
        ("OpMd5File", c_wchar_p, [op_handle, c_wchar_p]),
        ("OpSha1File", c_wchar_p, [op_handle, c_wchar_p]),
        ("OpSha256File", c_wchar_p, [op_handle, c_wchar_p]),
        ("OpRsaEncrypt", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p]),
        ("OpRsaDecrypt", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p]),
        # 注册表四件套（HKLM/HKCU/HKCR/HKU/HKCC，name 空 = 默认值）
        ("OpRegistryReadString", c_wchar_p, [op_handle, c_wchar_p, c_wchar_p, c_int_p]),
        ("OpRegistryWriteString", c_int, [op_handle, c_wchar_p, c_wchar_p, c_wchar_p]),
        ("OpRegistryReadDword", c_int, [op_handle, c_wchar_p, c_wchar_p, c_int_p]),
        ("OpRegistryWriteDword", c_int, [op_handle, c_wchar_p, c_wchar_p, c_int]),
        # 全局热键（注册 / 注销 / 轮询 / 全注销）
        ("OpHotkeyRegister", c_int, [op_handle, c_int, c_int, c_int]),
        ("OpHotkeyUnregister", c_int, [op_handle, c_int]),
        ("OpHotkeyPoll", c_int, [op_handle, c_int]),
        ("OpHotkeyUnregisterAll", c_int, [op_handle]),
        # 音频音量（WASAPI 会话级 + 系统级）
        ("OpAudioQueryWindow", c_wchar_p, [op_handle, ctypes.c_int64]),
        ("OpAudioQueryPid", c_wchar_p, [op_handle, c_int]),
        ("OpAudioGetPidFromHwnd", c_int, [op_handle, ctypes.c_int64]),
        ("OpAudioGetSystemVolume", c_wchar_p, [op_handle]),
        ("OpAudioSetSessionVolume", c_int, [op_handle, c_int, c_double]),
        ("OpAudioSetSessionMute", c_int, [op_handle, c_int, c_int]),
        ("OpAudioSetSystemVolume", c_int, [op_handle, c_double]),
        ("OpAudioSetSystemMute", c_int, [op_handle, c_int]),
        # ---- 系统信息（批 C 2026-12-10，对齐 dx 的"系统"分类）----
        # 约定：返回 0=失败 / 非 0=成功，细节走 *ret 出参；数值类取值失败写 -1，
        # 字符串类返回空串（真取不到时 *ret 也是 0，别用空串区分"取到空"）。
        ("OpIs64Bit", c_int, [op_handle, c_int_p]),
        ("OpGetOsType", c_int, [op_handle, c_int_p]),
        ("OpGetOsBuildNumber", c_int, [op_handle, c_int_p]),
        ("OpGetCpuUsage", c_double, [op_handle, c_int_p]),
        ("OpGetMemoryUsage", c_int, [op_handle, c_int_p, c_int_p, c_int_p, c_int_p]),
        ("OpGetCpuType", c_int, [op_handle, c_int_p]),
        ("OpGetCpuBrand", c_wchar_p, [op_handle]),
        ("OpGetCpuCount", c_int, [op_handle, c_int_p]),
        ("OpGetDiskModel", c_wchar_p, [op_handle]),
        ("OpGetDiskReversion", c_wchar_p, [op_handle]),
        ("OpGetDiskSerial", c_wchar_p, [op_handle]),
        ("OpGetDir", c_wchar_p, [op_handle, c_int]),
        ("OpGetLocale", c_wchar_p, [op_handle]),
        ("OpSetLocale", c_int, [op_handle, c_wchar_p, c_int_p]),
        ("OpGetNetTime", c_wchar_p, [op_handle]),
        ("OpGetNetTimeByTimeServer", c_wchar_p, [op_handle, c_wchar_p]),
        # 电源/屏保只对**当前线程**生效（SetThreadExecutionState 语义）
        ("OpDisablePowerSave", c_int, [op_handle, c_int_p]),
        ("OpDisableScreenSave", c_int, [op_handle, c_int_p]),
        ("OpDisableCloseDisplayAndSleep", c_int, [op_handle, c_int_p]),
        ("OpEnablePowerSave", c_int, [op_handle, c_int_p]),
        # 字体平滑：Check* 的 *ret 1=开/0=关/-1=失败，类型 1=标准 2=ClearType
        ("OpCheckFontSmooth", c_int, [op_handle, c_int_p]),
        ("OpSetFontSmooth", c_int, [op_handle, c_int, c_int_p]),
        ("OpCheckFontSmoothType", c_int, [op_handle, c_int_p]),
        ("OpIsSurrpotVt", c_int, [op_handle, c_int_p]),
        # 高危（写注册表 / 真的关机），按要求带审计日志
        ("OpSetUAC", c_int, [op_handle, c_int, c_int_p]),
        ("OpExitOs", c_int, [op_handle, c_int, c_int_p]),
        ("OpGetDmCount", c_int, [op_handle, c_int_p]),
        ("OpSetExitThread", c_int, [op_handle, c_int, c_int_p]),
        ("OpReleaseRef", c_int, [op_handle, c_int_p]),
    ]

    for name, restype, argtypes in signatures:
        _signature(dll, name, restype, argtypes)
    return dll
