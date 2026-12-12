// OpAutomation.cpp: OpAutomation 的实现

#include "OpAutomation.h"
#include "stdafx.h"

#include "../base/AutomationModes.h"
#include "../base/Utils.h"
// late-binding 出参封送的纯函数（InLong/OutLong/SetOutValue/RunCvRetOnly）住在
// ComVariant.h（header-only）里 —— 测试链接不进本文件（依赖 ATL/COM 运行时），
// 抽出去才能给「VT_BYREF|VT_I4 要写穿、VT_BYREF|VT_VARIANT 要解一层」挂回归网。
#include "ComVariant.h"
#include <cstdint>
#include <exception>
#include <filesystem>
#include <string>
// OpAutomation
using std::wstring;

using op::com::InLong;
using op::com::OutLong;
using op::com::RunCvRetOnly;
using op::com::SetOutValue;

namespace {

HRESULT CopyOutBstr(BSTR *target, const std::wstring &value) {
    if (!target)
        return E_POINTER;
    *target = nullptr;
    CComBSTR out(value.c_str());
    return out.CopyTo(target);
}

// SAFEARRAY(BYTE) 入参的统一读取（2026-12-12 结构收敛）。
//
// COM 侧"把易语言字节数组当参数"的入口（SetMemDict / SetAStarMapData）此前各写了
// 一遍「检查维数 → 检查元素类型 → 取上下界 → AccessData → 用完 UnaccessData」，
// 20 行逐字重复。其中 UnaccessData 一旦漏掉就是锁泄漏——重复的样板本身也是缺陷来源。
//
// 语义保持完全不变：任何一项校验不过都视为「空入参」返回 Ok=false 且 hr 为 S_OK，
// 调用方按既有的 `if (!ok) return S_OK;` 提前返回；只有 AccessData 真失败才向外抛 HRESULT。
class SafeByteArray {
  public:
    explicit SafeByteArray(SAFEARRAY *data) {
        if (!data)
            return;
        if (SafeArrayGetDim(data) != 1)
            return;

        VARTYPE vt = VT_EMPTY;
        if (FAILED(SafeArrayGetVartype(data, &vt)) || vt != VT_UI1)
            return;

        LONG lower = 0;
        LONG upper = -1;
        if (FAILED(SafeArrayGetLBound(data, 1, &lower)) || FAILED(SafeArrayGetUBound(data, 1, &upper)) ||
            upper < lower)
            return;

        void *bytes = nullptr;
        const HRESULT hr = SafeArrayAccessData(data, &bytes);
        if (FAILED(hr)) {
            hr_ = hr;
            return;
        }
        array_ = data;
        bytes_ = bytes;
        count_ = upper - lower + 1;
    }

    ~SafeByteArray() {
        if (array_)
            SafeArrayUnaccessData(array_);
    }

    SafeByteArray(const SafeByteArray &) = delete;
    SafeByteArray &operator=(const SafeByteArray &) = delete;

    // 数据可用。false 时 hr() 为 S_OK 表示「当空入参处理」，否则是 AccessData 的失败码。
    bool ok() const { return bytes_ != nullptr; }
    HRESULT hr() const { return hr_; }
    void *bytes() const { return bytes_; }
    LONG count() const { return count_; }

  private:
    SAFEARRAY *array_ = nullptr;
    void *bytes_ = nullptr;
    LONG count_ = 0;
    HRESULT hr_ = S_OK;
};

} // namespace

OpAutomation::OpAutomation() {
}

STDMETHODIMP OpAutomation::Invoke(DISPID dispIdMember, REFIID riid, LCID lcid,
                                  WORD wFlags, DISPPARAMS *pDispParams,
                                  VARIANT *pVarResult, EXCEPINFO *pExcepInfo,
                                  UINT *puArgErr) {
    try {
        return IDispatchImpl<IOpAutomation, &IID_IOpAutomation, &LIBID_opLib,
                             1, 0>::Invoke(dispIdMember, riid, lcid, wFlags,
                                           pDispParams, pVarResult,
                                           pExcepInfo, puArgErr);
    } catch (const std::exception &e) {
        if (pExcepInfo) {
            pExcepInfo->scode = E_FAIL;
            pExcepInfo->bstrDescription = CComBSTR(e.what()).Detach();
        }
        return E_FAIL;
    } catch (...) {
        if (pExcepInfo)
            pExcepInfo->scode = E_FAIL;
        return E_FAIL;
    }
}

STDMETHODIMP OpAutomation::Ver(BSTR *ret) {

    // Tool::setlog("address=%d,str=%s", ver, ver);
    wstring s = obj.Ver();
    return CopyOutBstr(ret, s);
}

STDMETHODIMP OpAutomation::SetPath(BSTR path, LONG *ret) {

    obj.SetPath(path, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetPath(BSTR *path) {
    wstring s;
    obj.GetPath(s);

    return CopyOutBstr(path, s);
}

STDMETHODIMP OpAutomation::GetBasePath(BSTR *path) {

    wstring s;
    obj.GetBasePath(s);

    return CopyOutBstr(path, s);
}

STDMETHODIMP OpAutomation::GetID(LONG *ret) {
    obj.GetID(ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetLastError(LONG *ret) {
    obj.GetLastError(ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::SetShowErrorMsg(LONG show_type, LONG *ret) {
    obj.SetShowErrorMsg(show_type, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::Sleep(LONG millseconds, LONG *ret) {

    obj.Sleep(millseconds, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::InjectDll(BSTR process_name, BSTR dll_name, LONG *ret) {
    // auto proc = _wsto_string(process_name);
    // auto dll = _wsto_string(dll_name);
    // DllInjector::EnablePrivilege(TRUE);
    // auto h = DllInjector::InjectDll(process_name, dll_name);
    obj.InjectDll(process_name, dll_name, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::EnablePicCache(LONG enable, LONG *ret) {

    obj.EnablePicCache(enable, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::ClearPicCache(LONG *ret) {
    obj.ClearPicCache(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::SetPicCacheMax(LONG max_count, LONG *ret) {
    obj.SetPicCacheMax(max_count, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::SetAStarMap(BSTR bitmap_file, LONG scale, LONG offset_x, LONG offset_y, LONG *ret) {
    obj.SetAStarMap(bitmap_file, scale, offset_x, offset_y, ret);

    return S_OK;
}

// 内存版障碍地图（BGRA 字节流）。DISPID 478，补齐 C API 侧的 OpSetAStarMapData ——
// 此前 COM 只有文件版 SetAStarMap，易语言拿不到"内存里的障碍位图"这条路径。
// 数据用 SAFEARRAY(BYTE) 送，与 SetMemDict 同一套约定（易语言侧就是字节数组）。
STDMETHODIMP OpAutomation::SetAStarMapData(LONG width, LONG height, SAFEARRAY *data, LONG scale, LONG offset_x,
                                          LONG offset_y, LONG *ret) {
    if (!ret)
        return E_POINTER;

    *ret = 0;
    if (!data)
        return S_OK;

    SafeByteArray bytes(data);
    if (!bytes.ok())
        return bytes.hr();

    obj.SetAStarMapData(width, height, bytes.bytes(), bytes.count(), scale, offset_x, offset_y, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::AStarFindPathBM(LONG beginX, LONG beginY, LONG endX, LONG endY, BSTR *path) {
    wstring s;
    obj.AStarFindPathBM(beginX, beginY, endX, endY, s);

    return CopyOutBstr(path, s);
}

STDMETHODIMP OpAutomation::AStarFindPathWay(BSTR points, BSTR *path) {
    wstring s;
    obj.AStarFindPathWay(points, s);

    return CopyOutBstr(path, s);
}

STDMETHODIMP OpAutomation::SmoothPathByLOS(BSTR path, BSTR *retstr) {
    wstring s;
    obj.SmoothPathByLOS(path, s);

    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::SimplifyPath(BSTR path, DOUBLE epsilon, BSTR *retstr) {
    wstring s;
    obj.SimplifyPath(path, epsilon, s);

    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::IsLineBlocked(LONG x1, LONG y1, LONG x2, LONG y2, LONG *ret) {
    obj.IsLineBlocked(x1, y1, x2, y2, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::FindNearestPathPoint(BSTR path, LONG x, LONG y, VARIANT *index, VARIANT *nx, VARIANT *ny,
                                                LONG *ret) {
    if (!index || !nx || !ny || !ret)
        return E_POINTER;
    LONG vindex = 0, vnx = 0, vny = 0;
    obj.FindNearestPathPoint(path, x, y, &vindex, &vnx, &vny, ret);
    OutLong(index, vindex);
    OutLong(nx, vnx);
    OutLong(ny, vny);

    return S_OK;
}

STDMETHODIMP OpAutomation::PointInPolygon(BSTR point, BSTR polygon, LONG *ret) {
    obj.PointInPolygon(point, polygon, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::CapturePre(BSTR file, LONG *ret) {

    obj.CapturePre(file, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::SetScreenDataMode(LONG mode, LONG *ret) {
    obj.SetScreenDataMode(mode, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::AStarFindPath(LONG mapWidth, LONG mapHeight, BSTR disable_points, LONG beginX, LONG beginY,
                                        LONG endX, LONG endY, BSTR *path) {
    wstring s;
    obj.AStarFindPath(mapWidth, mapHeight, disable_points, beginX, beginY, endX, endY, s);

    return CopyOutBstr(path, s);
}

// 根据部分Ex接口的返回值，然后在所有坐标里找出距离指定坐标最近的那个坐标.
STDMETHODIMP OpAutomation::FindNearestPos(BSTR all_pos, LONG type, LONG x, LONG y, BSTR *retstr) {
    std::wstring s;
    obj.FindNearestPos(all_pos, type, x, y, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::EnumWindow(LONGLONG parent, BSTR title, BSTR class_name, LONG filter, BSTR *retstr) {
    wstring s;
    obj.EnumWindow(static_cast<LONG_PTR>(parent), title, class_name, filter, s);

    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::EnumWindowByProcess(BSTR process_name, BSTR title, BSTR class_name, LONG filter,
                                              BSTR *retstring) {
    wstring s;
    obj.EnumWindowByProcess(process_name, title, class_name, filter, s);

    return CopyOutBstr(retstring, s);
}

STDMETHODIMP OpAutomation::EnumProcess(BSTR name, BSTR *retstring) {
    wstring s;
    obj.EnumProcess(name, s);

    return CopyOutBstr(retstring, s);
}

STDMETHODIMP OpAutomation::ClientToScreen(LONGLONG hwnd, VARIANT *x, VARIANT *y, LONG *bret) {
    if (!x || !y || !bret)
        return E_POINTER;
    long lx = InLong(x);
    long ly = InLong(y);
    obj.ClientToScreen(static_cast<LONG_PTR>(hwnd), &lx, &ly, bret);
    OutLong(x, lx);
    OutLong(y, ly);
    return S_OK;
}

STDMETHODIMP OpAutomation::FindWindow(BSTR class_name, BSTR title, LONGLONG *rethwnd) {
    LONG_PTR hwnd = 0;
    obj.FindWindow(class_name, title, &hwnd);
    return SetOutValue(rethwnd, hwnd);
}

STDMETHODIMP OpAutomation::FindWindowByProcess(BSTR process_name, BSTR class_name, BSTR title, LONGLONG *rethwnd) {
    LONG_PTR hwnd = 0;
    obj.FindWindowByProcess(process_name, class_name, title, &hwnd);
    return SetOutValue(rethwnd, hwnd);
}

STDMETHODIMP OpAutomation::FindWindowByProcessId(LONG process_id, BSTR class_name, BSTR title, LONGLONG *rethwnd) {
    LONG_PTR hwnd = 0;
    obj.FindWindowByProcessId(process_id, class_name, title, &hwnd);
    return SetOutValue(rethwnd, hwnd);
}

STDMETHODIMP OpAutomation::FindWindowEx(LONGLONG parent, BSTR class_name, BSTR title, LONGLONG *rethwnd) {
    LONG_PTR hwnd = 0;
    obj.FindWindowEx(static_cast<LONG_PTR>(parent), class_name, title, &hwnd);
    return SetOutValue(rethwnd, hwnd);
}

STDMETHODIMP OpAutomation::GetClientRect(LONGLONG hwnd, VARIANT *x1, VARIANT *y1, VARIANT *x2, VARIANT *y2, LONG *nret) {
    if (!x1 || !y1 || !x2 || !y2 || !nret)
        return E_POINTER;
    LONG vx1 = 0, vy1 = 0, vx2 = 0, vy2 = 0;
    obj.GetClientRect(static_cast<LONG_PTR>(hwnd), &vx1, &vy1, &vx2, &vy2, nret);
    OutLong(x1, vx1);
    OutLong(y1, vy1);
    OutLong(x2, vx2);
    OutLong(y2, vy2);

    return S_OK;
}

STDMETHODIMP OpAutomation::GetClientSize(LONGLONG hwnd, VARIANT *width, VARIANT *height, LONG *nret) {
    if (!width || !height || !nret)
        return E_POINTER;
    LONG w = 0, h = 0;
    obj.GetClientSize(static_cast<LONG_PTR>(hwnd), &w, &h, nret);
    OutLong(width, w);
    OutLong(height, h);

    return S_OK;
}

STDMETHODIMP OpAutomation::GetForegroundFocus(LONGLONG *rethwnd) {
    LONG_PTR hwnd = 0;
    obj.GetForegroundFocus(&hwnd);
    return SetOutValue(rethwnd, hwnd);
}

STDMETHODIMP OpAutomation::GetForegroundWindow(LONGLONG *rethwnd) {
    LONG_PTR hwnd = 0;
    obj.GetForegroundWindow(&hwnd);
    return SetOutValue(rethwnd, hwnd);
}

STDMETHODIMP OpAutomation::GetMousePointWindow(LONGLONG *rethwnd) {
    //::Sleep(2000);
    LONG_PTR hwnd = 0;
    obj.GetMousePointWindow(&hwnd);
    return SetOutValue(rethwnd, hwnd);
}

STDMETHODIMP OpAutomation::GetPointWindow(LONG x, LONG y, LONGLONG *rethwnd) {
    LONG_PTR hwnd = 0;
    obj.GetPointWindow(x, y, &hwnd);
    return SetOutValue(rethwnd, hwnd);
}

STDMETHODIMP OpAutomation::GetProcessInfo(LONG pid, BSTR *retstring) {
    wstring s;
    obj.GetProcessInfo(pid, s);

    return CopyOutBstr(retstring, s);
}

STDMETHODIMP OpAutomation::VncFindAddr(LONGLONG hwnd, LONG pid, BSTR ports, LONG prefer, VARIANT_BOOL *retbool,
                                       BSTR *retstring) {
    wstring s;
    const bool found = obj.VncFindAddr(static_cast<LONG_PTR>(hwnd), pid, ports ? ports : L"", prefer, s);
    if (retbool)
        *retbool = found ? VARIANT_TRUE : VARIANT_FALSE;
    return CopyOutBstr(retstring, s);
}

STDMETHODIMP OpAutomation::EnumVm(LONG with_config, BSTR *retstring) {
    wstring s;
    obj.EnumVm(with_config, s);

    return CopyOutBstr(retstring, s);
}

STDMETHODIMP OpAutomation::GetSpecialWindow(LONG flag, LONGLONG *rethwnd) {
    LONG_PTR hwnd = 0;
    obj.GetSpecialWindow(flag, &hwnd);
    return SetOutValue(rethwnd, hwnd);
}

STDMETHODIMP OpAutomation::GetWindow(LONGLONG hwnd, LONG flag, LONGLONG *nret) {
    LONG_PTR target = 0;
    obj.GetWindow(static_cast<LONG_PTR>(hwnd), flag, &target);
    return SetOutValue(nret, target);
}

STDMETHODIMP OpAutomation::GetWindowClass(LONGLONG hwnd, BSTR *retstring) {
    wstring s;
    obj.GetWindowClass(static_cast<LONG_PTR>(hwnd), s);

    return CopyOutBstr(retstring, s);
}

STDMETHODIMP OpAutomation::GetWindowProcessId(LONGLONG hwnd, LONG *nretpid) {
    obj.GetWindowProcessId(static_cast<LONG_PTR>(hwnd), nretpid);

    return S_OK;
}

STDMETHODIMP OpAutomation::GetWindowProcessPath(LONGLONG hwnd, BSTR *retstring) {
    wstring s;
    obj.GetWindowProcessPath(static_cast<LONG_PTR>(hwnd), s);

    return CopyOutBstr(retstring, s);
}

STDMETHODIMP OpAutomation::GetWindowRect(LONGLONG hwnd, VARIANT *x1, VARIANT *y1, VARIANT *x2, VARIANT *y2, LONG *nret) {
    if (!x1 || !y1 || !x2 || !y2 || !nret)
        return E_POINTER;
    LONG vx1 = 0, vy1 = 0, vx2 = 0, vy2 = 0;
    obj.GetWindowRect(static_cast<LONG_PTR>(hwnd), &vx1, &vy1, &vx2, &vy2, nret);
    OutLong(x1, vx1);
    OutLong(y1, vy1);
    OutLong(x2, vx2);
    OutLong(y2, vy2);

    return S_OK;
}

STDMETHODIMP OpAutomation::GetWindowState(LONGLONG hwnd, LONG flag, LONG *rethwnd) {
    obj.GetWindowState(static_cast<LONG_PTR>(hwnd), flag, rethwnd);

    return S_OK;
}

STDMETHODIMP OpAutomation::GetWindowTitle(LONGLONG hwnd, BSTR *rettitle) {
    wstring s;
    obj.GetWindowTitle(static_cast<LONG_PTR>(hwnd), s);

    return CopyOutBstr(rettitle, s);
}

STDMETHODIMP OpAutomation::MoveWindow(LONGLONG hwnd, LONG x, LONG y, LONG *nret) {
    obj.MoveWindow(static_cast<LONG_PTR>(hwnd), x, y, nret);

    return S_OK;
}

STDMETHODIMP OpAutomation::ScreenToClient(LONGLONG hwnd, VARIANT *x, VARIANT *y, LONG *nret) {
    if (!x || !y || !nret)
        return E_POINTER;
    LONG vx = InLong(x), vy = InLong(y);
    obj.ScreenToClient(static_cast<LONG_PTR>(hwnd), &vx, &vy, nret);
    OutLong(x, vx);
    OutLong(y, vy);

    return S_OK;
}

STDMETHODIMP OpAutomation::SendPaste(LONGLONG hwnd, LONG *nret) {
    obj.SendPaste(static_cast<LONG_PTR>(hwnd), nret);

    return S_OK;
}

STDMETHODIMP OpAutomation::SetClientSize(LONGLONG hwnd, LONG width, LONG hight, LONG *nret) {
    obj.SetClientSize(static_cast<LONG_PTR>(hwnd), width, hight, nret);

    return S_OK;
}

STDMETHODIMP OpAutomation::SetWindowState(LONGLONG hwnd, LONG flag, LONG *nret) {
    obj.SetWindowState(static_cast<LONG_PTR>(hwnd), flag, nret);

    return S_OK;
}

STDMETHODIMP OpAutomation::SetWindowSize(LONGLONG hwnd, LONG width, LONG height, LONG *nret) {
    obj.SetWindowSize(static_cast<LONG_PTR>(hwnd), width, height, nret);

    return S_OK;
}

STDMETHODIMP OpAutomation::SetWindowText(LONGLONG hwnd, BSTR title, LONG *nret) {
    obj.SetWindowText(static_cast<LONG_PTR>(hwnd), title, nret);

    return S_OK;
}

STDMETHODIMP OpAutomation::SetWindowTransparent(LONGLONG hwnd, LONG trans, LONG *nret) {
    obj.SetWindowTransparent(static_cast<LONG_PTR>(hwnd), trans, nret);

    return S_OK;
}

STDMETHODIMP OpAutomation::SendString(LONGLONG hwnd, BSTR str, LONG *ret) {
    obj.SendString(static_cast<LONG_PTR>(hwnd), str, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::SendStringIme(LONGLONG hwnd, BSTR str, LONG *ret) {
    obj.SendStringIme(static_cast<LONG_PTR>(hwnd), str, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::RunApp(BSTR cmdline, LONG mode, ULONG *pid, LONG *ret) {
    obj.RunApp(cmdline, mode, pid, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::LayoutWindows(BSTR hwnds, LONG layout_type, LONG columns, LONG start_x, LONG start_y, LONG gap_x,
                                        LONG gap_y, LONG size_mode, LONG window_width, LONG window_height, LONG anchor_mode,
                                        LONG *ret) {
    obj.LayoutWindows(hwnds, layout_type, columns, start_x, start_y, gap_x, gap_y, size_mode, window_width,
                      window_height, anchor_mode, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::WinExec(BSTR cmdline, LONG cmdshow, LONG *ret) {
    obj.WinExec(cmdline, cmdshow, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::GetCmdStr(BSTR cmd, LONG millseconds, BSTR *retstr) {
    wstring s;
    obj.GetCmdStr(cmd, millseconds, s);

    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::SetClipboard(BSTR str, LONG *ret) {
    obj.SetClipboard(str, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetClipboard(BSTR *ret) {
    wstring s;
    obj.GetClipboard(s);

    return CopyOutBstr(ret, s);
}

STDMETHODIMP OpAutomation::Delay(LONG mis, LONG *ret) {
    obj.Delay(mis, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::Delays(LONG mis_min, LONG mis_max, LONG *ret) {
    obj.Delays(mis_min, mis_max, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetScreenWidth(LONG *ret) {
    obj.GetScreenWidth(ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetScreenHeight(LONG *ret) {
    obj.GetScreenHeight(ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetScreenDepth(LONG *ret) {
    obj.GetScreenDepth(ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetDPI(LONG *ret) {
    obj.GetDPI(ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetTime(BSTR *ret) {
    wstring s;
    obj.GetTime(s);
    return CopyOutBstr(ret, s);
}

STDMETHODIMP OpAutomation::Beep(LONG freq, LONG dur, LONG *ret) {
    obj.Beep(freq, dur, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetRandomNumber(LONG min, LONG max, LONG *ret) {
    obj.GetRandomNumber(min, max, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetRandomDouble(DOUBLE min, DOUBLE max, DOUBLE *ret) {
    obj.GetRandomDouble(min, max, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GaiLu(LONG p, LONG *ret) {
    obj.GaiLu(p, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetMachineCode(BSTR *ret) {
    wstring s;
    obj.GetMachineCode(s);
    return CopyOutBstr(ret, s);
}

STDMETHODIMP OpAutomation::IsElevated(LONG *ret) {
    obj.IsElevated(ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::LockWindowPosition(LONGLONG hwnd, LONG enable, LONG *ret) {
    obj.LockWindowPosition(static_cast<LONG_PTR>(hwnd), enable, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::LockWindowSize(LONGLONG hwnd, LONG enable, LONG *ret) {
    obj.LockWindowSize(static_cast<LONG_PTR>(hwnd), enable, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::DisableMinMax(LONGLONG hwnd, LONG enable, LONG *ret) {
    obj.DisableMinMax(static_cast<LONG_PTR>(hwnd), enable, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::SetIme(LONGLONG hwnd, LONG enable, LONG *ret) {
    obj.SetIme(static_cast<LONG_PTR>(hwnd), enable, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetFPS(LONG *ret) {
    obj.GetFPS(ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::IsDisplayDead(LONG x1, LONG y1, LONG x2, LONG y2, LONG check_times, LONG interval_ms,
                                         LONG *ret) {
    obj.IsDisplayDead(x1, y1, x2, y2, check_times, interval_ms, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::DownCpu(LONG type, LONG rate, LONG *ret) {
    obj.DownCpu(type, rate, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::BindWindow(LONGLONG hwnd, BSTR display, BSTR mouse, BSTR keypad, LONG mode, LONG *ret) {
    obj.BindWindow(static_cast<LONG_PTR>(hwnd), display, mouse, keypad, mode, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::BindWindowEx(LONGLONG display_hwnd, LONGLONG input_hwnd, BSTR display, BSTR mouse, BSTR keypad,
                                       LONG mode, LONG *ret) {
    obj.BindWindowEx(static_cast<LONG_PTR>(display_hwnd), static_cast<LONG_PTR>(input_hwnd), display, mouse, keypad, mode, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::UnBindWindow(LONG *ret) {
    obj.UnBindWindow(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::LockInput(LONG lock, LONG *ret) {
    obj.LockInput(lock, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::SetDxAttr(LONG attr, LONG value, LONG *ret) {
    obj.SetDxAttr(attr, value, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetDxAttr(LONG *ret) {
    obj.GetDxAttr(ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetBindWindow(LONGLONG *ret) {
    LONG_PTR hwnd = 0;
    obj.GetBindWindow(&hwnd);
    return SetOutValue(ret, hwnd);
}

STDMETHODIMP OpAutomation::IsBind(LONG *ret) {
    obj.IsBind(ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetDisplayMethod(BSTR *retstr) {
    std::wstring s;
    obj.GetDisplayMethod(s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::GetCursorPos(VARIANT *x, VARIANT *y, LONG *ret) {
    if (!x || !y || !ret)
        return E_POINTER;
    long vx = 0, vy = 0;
    obj.GetCursorPos(&vx, &vy, ret);
    OutLong(x, vx);
    OutLong(y, vy);

    return S_OK;
}

STDMETHODIMP OpAutomation::GetCursorShape(BSTR *ret) {
    if (!ret)
        return E_POINTER;

    std::wstring value;
    obj.GetCursorShape(value);
    return CopyOutBstr(ret, value);
}

STDMETHODIMP OpAutomation::GetCursorImage(BSTR *retstr) {
    if (!retstr)
        return E_POINTER;

    std::wstring value;
    obj.GetCursorImage(value);
    return CopyOutBstr(retstr, value);
}

STDMETHODIMP OpAutomation::MoveR(LONG x, LONG y, LONG *ret) {
    obj.MoveR(x, y, ret);

    return S_OK;
}
// 把鼠标移动到目的点(x,y)
STDMETHODIMP OpAutomation::MoveTo(LONG x, LONG y, LONG *ret) {
    obj.MoveTo(x, y, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::MoveToEx(LONG x, LONG y, LONG w, LONG h, BSTR *ret) {
    if (!ret)
        return E_POINTER;

    std::wstring s;
    obj.MoveToEx(x, y, w, h, s);
    return CopyOutBstr(ret, s);
}

STDMETHODIMP OpAutomation::MoveToSmooth(LONG x, LONG y, LONG duration, LONG *ret) {
    obj.MoveToSmooth(x, y, duration, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::MoveToExSmooth(LONG x, LONG y, LONG w, LONG h, LONG duration, BSTR *ret) {
    if (!ret)
        return E_POINTER;

    std::wstring s;
    obj.MoveToExSmooth(x, y, w, h, duration, s);
    return CopyOutBstr(ret, s);
}

STDMETHODIMP OpAutomation::MovePath(BSTR path, LONG duration, LONG *ret) {
    obj.MovePath(path, duration, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::DragPath(BSTR path, LONG duration, LONG *ret) {
    obj.DragPath(path, duration, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::SetMouseTrajectory(LONG mode, LONG min_duration, LONG max_duration, LONG jitter,
                                              LONG start_delay, LONG end_delay, LONG *ret) {
    obj.SetMouseTrajectory(mode, min_duration, max_duration, jitter, start_delay, end_delay, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::LeftClick(LONG *ret) {
    obj.LeftClick(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::LeftDoubleClick(LONG *ret) {
    obj.LeftDoubleClick(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::LeftDown(LONG *ret) {
    obj.LeftDown(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::LeftUp(LONG *ret) {
    obj.LeftUp(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::MiddleClick(LONG *ret) {
    obj.MiddleClick(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::MiddleDoubleClick(LONG *ret) {
    obj.MiddleDoubleClick(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::MiddleDown(LONG *ret) {
    obj.MiddleDown(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::MiddleUp(LONG *ret) {
    obj.MiddleUp(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::RightClick(LONG *ret) {
    obj.RightClick(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::RightDoubleClick(LONG *ret) {
    obj.RightDoubleClick(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::RightDown(LONG *ret) {
    obj.RightDown(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::RightUp(LONG *ret) {
    obj.RightUp(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::XButton1Click(LONG *ret) {
    obj.XButton1Click(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::XButton1DoubleClick(LONG *ret) {
    obj.XButton1DoubleClick(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::XButton1Down(LONG *ret) {
    obj.XButton1Down(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::XButton1Up(LONG *ret) {
    obj.XButton1Up(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::XButton2Click(LONG *ret) {
    obj.XButton2Click(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::XButton2DoubleClick(LONG *ret) {
    obj.XButton2DoubleClick(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::XButton2Down(LONG *ret) {
    obj.XButton2Down(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::XButton2Up(LONG *ret) {
    obj.XButton2Up(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::WheelDown(LONG *ret) {
    obj.WheelDown(ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::WheelUp(LONG *ret) {
    obj.WheelUp(ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::Wheel(LONG delta, LONG *ret) {
    obj.Wheel(delta, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::HWheel(LONG delta, LONG *ret) {
    obj.HWheel(delta, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::SetMouseDelay(BSTR type, LONG delay, LONG *ret) {
    obj.SetMouseDelay(type, delay, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetKeyState(LONG vk_code, LONG *ret) {
    obj.GetKeyState(vk_code, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::KeyDown(LONG vk_code, LONG *ret) {
    obj.KeyDown(vk_code, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::KeyDownChar(BSTR vk_code, LONG *ret) {
    obj.KeyDownChar(vk_code, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::KeyUp(LONG vk_code, LONG *ret) {
    obj.KeyUp(vk_code, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::KeyUpChar(BSTR vk_code, LONG *ret) {
    obj.KeyUpChar(vk_code, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::WaitKey(LONG vk_code, LONG time_out, LONG *ret) {
    obj.WaitKey(vk_code, time_out, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::KeyPress(LONG vk_code, LONG *ret) {

    obj.KeyPress(vk_code, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::KeyPressChar(BSTR vk_code, LONG *ret) {
    obj.KeyPressChar(vk_code, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::SetKeypadDelay(BSTR type, LONG delay, LONG *ret) {
    obj.SetKeypadDelay(type, delay, ret);
    return S_OK;
}
STDMETHODIMP OpAutomation::KeyPressStr(BSTR key_str, LONG delay, LONG *ret) {
    obj.KeyPressStr(key_str, delay, ret);
    return S_OK;
}

// 抓取指定区域(x1, y1, x2, y2)的图像, 保存为file
STDMETHODIMP OpAutomation::Capture(LONG x1, LONG y1, LONG x2, LONG y2, BSTR file_name, LONG *ret) {

    obj.Capture(x1, y1, x2, y2, file_name, ret);

    return S_OK;
}
// 比较指定坐标点(x,y)的颜色
STDMETHODIMP OpAutomation::CmpColor(LONG x, LONG y, BSTR color, DOUBLE sim, LONG *ret) {
    obj.CmpColor(x, y, color, sim, ret);

    return S_OK;
}
// 查找指定区域内的颜色
STDMETHODIMP OpAutomation::FindColor(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, LONG dir, VARIANT *x,
                                    VARIANT *y, LONG *ret) {

    if (!x || !y || !ret)
        return E_POINTER;
    long vx = 0, vy = 0;
    obj.FindColor(x1, y1, x2, y2, color, sim, dir, &vx, &vy, ret);
    OutLong(x, vx);
    OutLong(y, vy);

    return S_OK;
}
// 查找指定区域内的所有颜色
STDMETHODIMP OpAutomation::FindColorEx(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, LONG dir,
                                      BSTR *retstr) {
    wstring s;
    obj.FindColorEx(x1, y1, x2, y2, color, sim, dir, s);

    return CopyOutBstr(retstr, s);
}
// 查找指定区域内的颜色数量
STDMETHODIMP OpAutomation::GetColorNum(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, LONG *ret) {
    wstring s;
    obj.GetColorNum(x1, y1, x2, y2, color, sim, ret);

    return S_OK;
}
// 根据指定的多点查找颜色坐标
STDMETHODIMP OpAutomation::FindMultiColor(LONG x1, LONG y1, LONG x2, LONG y2, BSTR first_color, BSTR offset_color,
                                         DOUBLE sim, LONG dir, VARIANT *x, VARIANT *y, LONG *ret) {
    if (!x || !y || !ret)
        return E_POINTER;

    SetOutValue(ret, 0L);
    long vx = 0, vy = 0;
    obj.FindMultiColor(x1, y1, x2, y2, first_color, offset_color, sim, dir, &vx, &vy, ret);
    OutLong(x, vx);
    OutLong(y, vy);

    return S_OK;
}
// 根据指定的多点查找所有颜色坐标
STDMETHODIMP OpAutomation::FindMultiColorEx(LONG x1, LONG y1, LONG x2, LONG y2, BSTR first_color, BSTR offset_color,
                                           DOUBLE sim, LONG dir, BSTR *retstr) {
    wstring s;
    obj.FindMultiColorEx(x1, y1, x2, y2, first_color, offset_color, sim, dir, s);

    return CopyOutBstr(retstr, s);
}
// 查找指定区域内的图片
STDMETHODIMP OpAutomation::FindPic(LONG x1, LONG y1, LONG x2, LONG y2, BSTR files, BSTR delta_color, DOUBLE sim,
                                  LONG dir, VARIANT *x, VARIANT *y, LONG *ret) {

    if (!x || !y || !ret)
        return E_POINTER;
    long vx = 0, vy = 0;
    obj.FindPic(x1, y1, x2, y2, files, delta_color, sim, dir, &vx, &vy, ret);
    OutLong(x, vx);
    OutLong(y, vy);

    return S_OK;
}
// 查找多个图片
STDMETHODIMP OpAutomation::FindPicEx(LONG x1, LONG y1, LONG x2, LONG y2, BSTR files, BSTR delta_color, DOUBLE sim,
                                    LONG dir, BSTR *retstr) {
    wstring s;
    obj.FindPicEx(x1, y1, x2, y2, files, delta_color, sim, dir, s);

    return CopyOutBstr(retstr, s);
}
// 这个函数可以查找多个图片, 并且返回所有找到的图像的坐标.此函数同FindPicEx.只是返回值不同.(file1, x, y | file2, x, y |
// ...)
STDMETHODIMP OpAutomation::FindPicExS(LONG x1, LONG y1, LONG x2, LONG y2, BSTR files, BSTR delta_color, DOUBLE sim,
                                     LONG dir, BSTR *retstr) {

    wstring s;
    obj.FindPicExS(x1, y1, x2, y2, files, delta_color, sim, dir, s);
    return CopyOutBstr(retstr, s);
}
// 查找指定区域内的颜色块,颜色格式"RRGGBB-DRDGDB",注意,和按键的颜色格式相反
STDMETHODIMP OpAutomation::FindColorBlock(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, LONG count,
                                         LONG height, LONG width, VARIANT *x, VARIANT *y, LONG *ret) {
    if (!x || !y || !ret)
        return E_POINTER;
    long vx = 0, vy = 0;
    obj.FindColorBlock(x1, y1, x2, y2, color, sim, count, height, width, &vx, &vy, ret);
    OutLong(x, vx);
    OutLong(y, vy);
    return S_OK;
}
// 查找指定区域内的所有颜色块, 颜色格式"RRGGBB-DRDGDB", 注意, 和按键的颜色格式相反
STDMETHODIMP OpAutomation::FindColorBlockEx(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, LONG count,
                                           LONG height, LONG width, BSTR *retstr) {
    std::wstring s;
    obj.FindColorBlockEx(x1, y1, x2, y2, color, sim, count, height, width, s);
    return CopyOutBstr(retstr, s);
}
// 获取(x,y)的颜色
STDMETHODIMP OpAutomation::GetColor(LONG x, LONG y, BSTR *ret) {
    wstring s;
    obj.GetColor(x, y, s);

    return CopyOutBstr(ret, s);
}

STDMETHODIMP OpAutomation::SetDisplayInput(BSTR mode, LONG *ret) {
    obj.SetDisplayInput(mode, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::LoadPic(BSTR pic_name, LONG *ret) {
    // to do;
    obj.LoadPic(pic_name, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::FreePic(BSTR pic_name, LONG *ret) {
    obj.FreePic(pic_name, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::LoadMemPic(BSTR pic_name, long long data, LONG size, LONG *ret) {
    obj.LoadMemPic(pic_name, (void *)data, size, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetPicSize(BSTR pic_name, VARIANT *width, VARIANT *height, LONG *ret) {
    if (!width || !height || !ret)
        return E_POINTER;
    long vw = 0, vh = 0;
    obj.GetPicSize(pic_name, &vw, &vh, ret);
    OutLong(width, vw);
    OutLong(height, vh);
    return S_OK;
}

// 返回截图内存地址，x64 下不能用 LONG，否则高位会被截断。
STDMETHODIMP OpAutomation::GetScreenData(LONG x1, LONG y1, LONG x2, LONG y2, LONGLONG *ret) {
    if (!ret)
        return E_POINTER;
    SetOutValue(ret, 0LL);
    size_t data_ = 0;
    long capture_ret = 0;
    obj.GetScreenData(x1, y1, x2, y2, &data_, &capture_ret);
    if (!capture_ret)
        return S_OK;
    return SetOutValue(ret, static_cast<LONGLONG>(data_));
}

STDMETHODIMP OpAutomation::GetScreenDataBmp(LONG x1, LONG y1, LONG x2, LONG y2, VARIANT *data, VARIANT *size,
                                           LONG *ret) {
    // CB1: 空指针校验原先只在 OP64 分支里，x86 分支直接解引用 —— 调用方传 null
    // VARIANT* 即在目标进程 AV。移到条件编译之前（与 GetScreenData L1082 对齐），
    // 非空路径逐字节不变。
    if (!data || !size || !ret)
        return E_POINTER;
#if OP64
    data->vt = VT_I8;
    size->vt = VT_I8;
    data->llVal = 0;
    size->llVal = 0;
#else
    data->vt = VT_I4;
    size->vt = VT_I4;
    data->lVal = 0;
    size->lVal = 0;
#endif
    size_t data_ = 0;
    long size_ = 0;

    obj.GetScreenDataBmp(x1, y1, x2, y2, &data_, &size_, ret);
#if OP64
    data->llVal = (long long)data_;
    size->llVal = size_;
#else
    data->lVal = (long)data_;
    size->lVal = size_;
#endif
    // size->lVal = bfh.bfSize;

    return S_OK;
}

STDMETHODIMP OpAutomation::GetScreenFrameInfo(LONG *frame_id, LONG *time) {
    if (!frame_id || !time)
        return E_POINTER;
    obj.GetScreenFrameInfo(frame_id, time);
    return S_OK;
}

// 根据通配符获取文件集合. 方便用于FindPic和FindPicEx
STDMETHODIMP OpAutomation::MatchPicName(BSTR pic_name, BSTR *ret) {
    wstring s;
    obj.MatchPicName(pic_name, s);
    return CopyOutBstr(ret, s);
}

// 设置字库文件
STDMETHODIMP OpAutomation::SetDict(LONG idx, BSTR file_name, LONG *ret) {
    obj.SetDict(idx, file_name, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::EnableShareDict(BSTR name, LONG *ret) {
    obj.EnableShareDict(name ? name : L"", ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::SetFakeActive(LONG mode, LONG *ret) {
    obj.SetFakeActive(mode, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetFakeActive(LONG *ret) {
    obj.GetFakeActive(ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetDict(LONG idx, LONG font_index, BSTR *retstr) {
    std::wstring s;
    obj.GetDict(idx, font_index, s);
    return CopyOutBstr(retstr, s);
}

// 从内存字节设置全局字库槽，支持 OP 二进制 .dict 和文本字库内容。
STDMETHODIMP OpAutomation::SetMemDict(LONG idx, SAFEARRAY *data, LONG *ret) {
    if (!ret)
        return E_POINTER;

    *ret = 0;
    if (!data)
        return S_OK;

    SafeByteArray bytes(data);
    if (!bytes.ok())
        return bytes.hr();

    obj.SetMemDict(idx, bytes.bytes(), bytes.count(), ret);

    return S_OK;
}

// 使用哪个字库文件进行识别
STDMETHODIMP OpAutomation::UseDict(LONG idx, LONG *ret) {
    obj.UseDict(idx, ret);

    return S_OK;
}

// 给指定的字库中添加一条字库信息
STDMETHODIMP OpAutomation::AddDict(LONG idx, BSTR dict_info, LONG *ret) {
    obj.AddDict(idx, dict_info, ret);
    return S_OK;
}

// 从指定字库中删除字条（按点阵唯一匹配）
STDMETHODIMP OpAutomation::RemoveDict(LONG idx, BSTR dict_info, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.RemoveDict(idx, dict_info, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::SaveDict(LONG idx, BSTR file_name, LONG *ret) {
    obj.SaveDict(idx, file_name, ret);
    return S_OK;
}

// 清空指定的字库
STDMETHODIMP OpAutomation::ClearDict(LONG idx, LONG *ret) {
    obj.ClearDict(idx, ret);
    return S_OK;
}

// 获取指定的字库中的字符数量
STDMETHODIMP OpAutomation::GetDictCount(LONG idx, LONG *ret) {
    obj.GetDictCount(idx, ret);
    return S_OK;
}

// 获取当前使用的字库序号
STDMETHODIMP OpAutomation::GetNowDict(LONG *ret) {
    obj.GetNowDict(ret);
    return S_OK;
}

// 根据指定的范围,以及指定的颜色描述，提取点阵信息，类似于大漠工具里的单独提取
STDMETHODIMP OpAutomation::FetchWord(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, BSTR word, BSTR *ret_str) {
    wstring s;
    obj.FetchWord(x1, y1, x2, y2, color, word, s);
    return CopyOutBstr(ret_str, s);
}

STDMETHODIMP OpAutomation::FetchWordEx(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR word,
                                       BSTR *ret_str) {
    if (!ret_str)
        return E_POINTER;

    wstring s;
    obj.FetchWordEx(x1, y1, x2, y2, color, sim, word, s);
    return CopyOutBstr(ret_str, s);
}

STDMETHODIMP OpAutomation::ExtractWordRects(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim,
                                            LONG min_word_h, BSTR *ret_str) {
    if (!ret_str)
        return E_POINTER;

    wstring s;
    obj.ExtractWordRects(x1, y1, x2, y2, color, sim, min_word_h, s);
    return CopyOutBstr(ret_str, s);
}

STDMETHODIMP OpAutomation::ExtractWordRectsEx(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim,
                                              LONG min_word_w, LONG min_word_h, LONG padding, BSTR *ret_str) {
    if (!ret_str)
        return E_POINTER;

    wstring s;
    obj.ExtractWordRectsEx(x1, y1, x2, y2, color, sim, min_word_w, min_word_h, padding, s);
    return CopyOutBstr(ret_str, s);
}

STDMETHODIMP OpAutomation::FetchWords(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR words,
                                      LONG min_word_h, BSTR *ret_str) {
    if (!ret_str)
        return E_POINTER;

    wstring s;
    obj.FetchWords(x1, y1, x2, y2, color, sim, words, min_word_h, s);
    return CopyOutBstr(ret_str, s);
}

STDMETHODIMP OpAutomation::FetchWordsEx(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR words,
                                        LONG min_word_w, LONG min_word_h, LONG padding, BSTR *ret_str) {
    if (!ret_str)
        return E_POINTER;

    wstring s;
    obj.FetchWordsEx(x1, y1, x2, y2, color, sim, words, min_word_w, min_word_h, padding, s);
    return CopyOutBstr(ret_str, s);
}

STDMETHODIMP OpAutomation::FetchWordsByRects(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR words,
                                             BSTR rects, BSTR *ret_str) {
    if (!ret_str)
        return E_POINTER;

    wstring s;
    obj.FetchWordsByRects(x1, y1, x2, y2, color, sim, words, rects, s);
    return CopyOutBstr(ret_str, s);
}

STDMETHODIMP OpAutomation::GetBinaryPreview(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim,
                                            BSTR *ret_str, LONG *ret) {
    if (!ret_str || !ret)
        return E_POINTER;

    wstring s;
    obj.GetBinaryPreview(x1, y1, x2, y2, color, sim, s, ret);
    return CopyOutBstr(ret_str, s);
}

STDMETHODIMP OpAutomation::GetWordPreview(BSTR dict_info, BSTR *ret_str, LONG *ret) {
    if (!ret_str || !ret)
        return E_POINTER;

    wstring s;
    obj.GetWordPreview(dict_info, s, ret);
    return CopyOutBstr(ret_str, s);
}

STDMETHODIMP OpAutomation::CheckWordDict(BSTR dict_info, BSTR *ret_str, LONG *ret) {
    if (!ret_str || !ret)
        return E_POINTER;

    wstring s;
    obj.CheckWordDict(dict_info, s, ret);
    return CopyOutBstr(ret_str, s);
}

STDMETHODIMP OpAutomation::NormalizeWordDict(BSTR dict_info, BSTR *ret_str, LONG *ret) {
    if (!ret_str || !ret)
        return E_POINTER;

    wstring s;
    obj.NormalizeWordDict(dict_info, s, ret);
    return CopyOutBstr(ret_str, s);
}

STDMETHODIMP OpAutomation::RenameWordDict(BSTR dict_info, BSTR words, BSTR *ret_str, LONG *ret) {
    if (!ret_str || !ret)
        return E_POINTER;

    wstring s;
    obj.RenameWordDict(dict_info, words, s, ret);
    return CopyOutBstr(ret_str, s);
}

STDMETHODIMP OpAutomation::SetBinaryPreprocess(LONG mode, LONG isolated_threshold, LONG min_component_area,
                                               LONG bridge_gap, LONG *ret) {
    if (!ret)
        return E_POINTER;

    obj.SetBinaryPreprocess(mode, isolated_threshold, min_component_area, bridge_gap, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetBinaryPreprocess(LONG *mode, LONG *isolated_threshold, LONG *min_component_area,
                                               LONG *bridge_gap, LONG *ret) {
    if (!mode || !isolated_threshold || !min_component_area || !bridge_gap || !ret)
        return E_POINTER;

    obj.GetBinaryPreprocess(mode, isolated_threshold, min_component_area, bridge_gap, ret);
    return S_OK;
}

// 识别这个范围内所有满足条件的词组，这个识别函数不会用到字库. 只是识别大概形状的位置
STDMETHODIMP OpAutomation::GetWordsNoDict(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, BSTR *ret_str) {
    if (!ret_str)
        return E_POINTER;

    wstring s;
    obj.GetWordsNoDict(x1, y1, x2, y2, color, s);
    return CopyOutBstr(ret_str, s);
}
// 在使用GetWords进行词组识别以后,可以用此接口进行识别词组数量的计算
STDMETHODIMP OpAutomation::GetWordResultCount(BSTR result, LONG *ret) {
    if (!ret)
        return E_POINTER;

    SetOutValue(ret, 0L);
    obj.GetWordResultCount(result, ret);
    return S_OK;
}
// 在使用GetWords进行词组识别以后,可以用此接口进行识别各个词组的坐标
STDMETHODIMP OpAutomation::GetWordResultPos(BSTR result, LONG index, VARIANT *x, VARIANT *y, LONG *ret) {
    if (!x || !y || !ret)
        return E_POINTER;

    long vx = 0, vy = 0;
    SetOutValue(ret, 0L);
    obj.GetWordResultPos(result, index, &vx, &vy, ret);
    OutLong(x, vx);
    OutLong(y, vy);
    return S_OK;
}
// 在使用GetWords进行词组识别以后,可以用此接口进行识别各个词组的内容
STDMETHODIMP OpAutomation::GetWordResultStr(BSTR result, LONG index, BSTR *ret_str) {
    if (!ret_str)
        return E_POINTER;

    wstring s;
    obj.GetWordResultStr(result, index, s);
    return CopyOutBstr(ret_str, s);
}

// 识别屏幕范围(x1,y1,x2,y2)内符合color_format的字符串,并且相似度为sim,sim取值范围(0.1-1.0),
STDMETHODIMP OpAutomation::Ocr(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *ret_str) {
    wstring s;
    obj.Ocr(x1, y1, x2, y2, color, sim, s);

    return CopyOutBstr(ret_str, s);
}
// 回识别到的字符串，以及每个字符的坐标.
STDMETHODIMP OpAutomation::OcrEx(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *ret_str) {
    wstring s;
    obj.OcrEx(x1, y1, x2, y2, color, sim, s);

    return CopyOutBstr(ret_str, s);
}
// 在屏幕范围(x1,y1,x2,y2)内,查找string(可以是任意个字符串的组合),并返回符合color_format的坐标位置
STDMETHODIMP OpAutomation::FindStr(LONG x1, LONG y1, LONG x2, LONG y2, BSTR strs, BSTR color, DOUBLE sim, VARIANT *retx,
                                  VARIANT *rety, LONG *ret) {
    if (!retx || !rety || !ret)
        return E_POINTER;
    long vx = 0, vy = 0;
    obj.FindStr(x1, y1, x2, y2, strs, color, sim, &vx, &vy, ret);
    OutLong(retx, vx);
    OutLong(rety, vy);

    return S_OK;
}
// 返回符合color_format的所有坐标位置
STDMETHODIMP OpAutomation::FindStrEx(LONG x1, LONG y1, LONG x2, LONG y2, BSTR strs, BSTR color, DOUBLE sim,
                                    BSTR *retstr) {
    wstring s;
    obj.FindStrEx(x1, y1, x2, y2, strs, color, sim, s);

    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::OcrAuto(LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE sim, BSTR *retstr) {
    wstring s;
    obj.OcrAuto(x1, y1, x2, y2, sim, s);

    return CopyOutBstr(retstr, s);
}

// 从文件中识别图片
STDMETHODIMP OpAutomation::OcrFromFile(BSTR file_name, BSTR color_format, DOUBLE sim, BSTR *retstr) {
    wstring s;
    obj.OcrFromFile(file_name, color_format, sim, s);

    return CopyOutBstr(retstr, s);
}
// 从文件中识别图片,无需指定颜色
STDMETHODIMP OpAutomation::OcrAutoFromFile(BSTR file_name, DOUBLE sim, BSTR *retstr) {
    wstring s;
    obj.OcrAutoFromFile(file_name, sim, s);

    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::FindLine(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *retstr) {
    wstring s;
    obj.FindLine(x1, y1, x2, y2, color, sim, s);

    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::FindLineEx(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *retstr,
                                      LONG *ret) {
    if (!ret)
        return E_POINTER;
    wstring s;
    obj.FindLineEx(x1, y1, x2, y2, color, sim, s, ret);

    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::SetOcrEngine(BSTR path_of_engine, BSTR dll_name, BSTR argv, LONG *ret) {
    return SetOutValue(ret, obj.SetOcrEngine(path_of_engine, dll_name, argv));
}

STDMETHODIMP OpAutomation::OcrWarmup(LONG *ret) {
    obj.OcrWarmup(ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::SetYoloEngine(BSTR path_of_engine, BSTR dll_name, BSTR argv, LONG *ret) {
    return SetOutValue(ret, obj.SetYoloEngine(path_of_engine, dll_name, argv));
}

STDMETHODIMP OpAutomation::YoloDetect(LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE conf, DOUBLE iou, BSTR *retjson,
                                     LONG *ret) {
    if (!ret)
        return E_POINTER;
    std::wstring s;
    obj.YoloDetect(x1, y1, x2, y2, conf, iou, s, ret);
    return CopyOutBstr(retjson, s);
}

STDMETHODIMP OpAutomation::YoloDetectFromFile(BSTR file_name, DOUBLE conf, DOUBLE iou, BSTR *retjson, LONG *ret) {
    if (!ret)
        return E_POINTER;
    std::wstring s;
    obj.YoloDetectFromFile(file_name, conf, iou, s, ret);
    return CopyOutBstr(retjson, s);
}

STDMETHODIMP OpAutomation::WriteData(LONGLONG hwnd, BSTR address, BSTR data, LONG size, LONG *ret) {
    obj.WriteData(static_cast<LONG_PTR>(hwnd), address, data, size, ret);

    return S_OK;
}

STDMETHODIMP OpAutomation::ReadData(LONGLONG hwnd, BSTR address, LONG size, BSTR *retstr) {
    wstring s;
    obj.ReadData(static_cast<LONG_PTR>(hwnd), address, size, s);

    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::ReadInt(LONGLONG hwnd, BSTR address, LONG type, LONGLONG *ret) {
    if (!ret)
        return E_POINTER;

    int64_t value = 0;
    obj.ReadInt(static_cast<LONG_PTR>(hwnd), address, type, &value);
    return SetOutValue(ret, value);
}

STDMETHODIMP OpAutomation::WriteInt(LONGLONG hwnd, BSTR address, LONG type, LONGLONG value, LONG *ret) {
    obj.WriteInt(static_cast<LONG_PTR>(hwnd), address, type, static_cast<int64_t>(value), ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::ReadFloat(LONGLONG hwnd, BSTR address, DOUBLE *ret) {
    if (!ret)
        return E_POINTER;

    float value = 0.0f;
    obj.ReadFloat(static_cast<LONG_PTR>(hwnd), address, &value);
    return SetOutValue(ret, value);
}

STDMETHODIMP OpAutomation::WriteFloat(LONGLONG hwnd, BSTR address, DOUBLE value, LONG *ret) {
    obj.WriteFloat(static_cast<LONG_PTR>(hwnd), address, static_cast<float>(value), ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::ReadDouble(LONGLONG hwnd, BSTR address, DOUBLE *ret) {
    if (!ret)
        return E_POINTER;

    double value = 0.0;
    obj.ReadDouble(static_cast<LONG_PTR>(hwnd), address, &value);
    return SetOutValue(ret, value);
}

STDMETHODIMP OpAutomation::WriteDouble(LONGLONG hwnd, BSTR address, DOUBLE value, LONG *ret) {
    obj.WriteDouble(static_cast<LONG_PTR>(hwnd), address, static_cast<double>(value), ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::ReadString(LONGLONG hwnd, BSTR address, LONG type, LONG len, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;

    wstring s;
    obj.ReadString(static_cast<LONG_PTR>(hwnd), address, type, len, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::WriteString(LONGLONG hwnd, BSTR address, LONG type, BSTR value, LONG *ret) {
    obj.WriteString(static_cast<LONG_PTR>(hwnd), address, type, value, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::FindData(LONGLONG hwnd, BSTR addr_range, BSTR string, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;

    wstring s;
    obj.FindDataEx(static_cast<LONG_PTR>(hwnd), addr_range, string, 1, 0, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::FindDataEx(LONGLONG hwnd, BSTR addr_range, BSTR string, LONG step, LONG count,
                                      BSTR *retstr) {
    if (!retstr)
        return E_POINTER;

    wstring s;
    obj.FindDataEx(static_cast<LONG_PTR>(hwnd), addr_range, string, step, count, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::GetModuleBaseAddr(LONGLONG hwnd, BSTR module_name, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;

    wstring s;
    obj.GetModuleBaseAddr(static_cast<LONG_PTR>(hwnd), module_name, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::GetModuleSize(LONGLONG hwnd, BSTR module_name, LONG *ret) {
    if (!ret)
        return E_POINTER;

    obj.GetModuleSize(static_cast<LONG_PTR>(hwnd), module_name, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetModuleInfoList(LONGLONG hwnd, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;

    wstring s;
    obj.GetModuleInfoList(static_cast<LONG_PTR>(hwnd), s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::VirtualProtectEx(LONGLONG hwnd, BSTR address, LONG size, LONG new_protect, LONG *old_protect,
                                            LONG *ret) {
    if (!ret)
        return E_POINTER;

    obj.VirtualProtectEx(static_cast<LONG_PTR>(hwnd), address, size, new_protect, old_protect, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::VirtualAllocEx(LONGLONG hwnd, BSTR address, LONG size, LONG alloc_type, LONG protect,
                                          BSTR *retstr) {
    if (!retstr)
        return E_POINTER;

    wstring s;
    obj.VirtualAllocEx(static_cast<LONG_PTR>(hwnd), address, size, alloc_type, protect, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::FindColorBlockExS(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, LONG count,
                                             LONG height, LONG width, LONG mode, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;

    wstring s;
    obj.FindColorBlockExS(x1, y1, x2, y2, color, static_cast<double>(sim), count, height, width, mode, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::FindLineExS(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, LONG min_points,
                                       BSTR *retstr, LONG *ret) {
    if (!retstr)
        return E_POINTER;

    wstring s;
    obj.FindLineExS(x1, y1, x2, y2, color, static_cast<double>(sim), min_points, s, ret);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::AutoOcrLine(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *retstr) {
    wstring s;
    obj.OcrAutoColorLine(x1, y1, x2, y2, color, static_cast<double>(sim), s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::AutoOcrEx(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *retstr,
                                     LONG *ret) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    *ret = obj.OcrAutoColorEx(x1, y1, x2, y2, color, static_cast<double>(sim), s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::OcrAutoColor(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *retstr) {
    wstring s;
    obj.OcrAutoColor(x1, y1, x2, y2, color, static_cast<double>(sim), s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::OcrAutoColorLine(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *retstr) {
    wstring s;
    obj.OcrAutoColorLine(x1, y1, x2, y2, color, static_cast<double>(sim), s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::OcrAutoColorEx(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *retstr,
                                          LONG *ret) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    *ret = obj.OcrAutoColorEx(x1, y1, x2, y2, color, static_cast<double>(sim), s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::OcrEx2(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.OcrEx2(x1, y1, x2, y2, color, static_cast<double>(sim), s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::OcrAutoColorEx2(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim,
                                           LONG *ret, BSTR *retstr) {
    if (!retstr || !ret)
        return E_POINTER;
    wstring s;
    *ret = obj.OcrAutoColorEx2(x1, y1, x2, y2, color, static_cast<double>(sim), s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::FindStrBatch(LONG x1, LONG y1, LONG x2, LONG y2, BSTR json_targets, BSTR color,
                                        DOUBLE sim, BSTR *retstr, LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    *ret = obj.FindStrBatch(x1, y1, x2, y2, json_targets, color, static_cast<double>(sim), s);
    // P1: 非法输入返回 -1 且 JSON 为空；这里把空串也明确回成空 BSTR，
    // 让后期绑定客户端能区分"非法输入"(-1) 与"没找到"(0 或正数 + 合法 JSON)。
    if (!s.empty())
        return CopyOutBstr(retstr, s);
    return CopyOutBstr(retstr, wstring());
}

STDMETHODIMP OpAutomation::FindStrEx2(LONG x1, LONG y1, LONG x2, LONG y2, BSTR pattern, BSTR color, DOUBLE sim,
                                      LONG flags, BSTR *retstr, LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    *ret = obj.FindStrEx2(x1, y1, x2, y2, pattern, color, static_cast<double>(sim), flags, s);
    if (!s.empty())
        return CopyOutBstr(retstr, s);
    return CopyOutBstr(retstr, wstring());
}

STDMETHODIMP OpAutomation::OcrLastProfile(BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.OcrLastProfile(s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::OcrAutoColorFromFile(BSTR file_name, BSTR color_format, DOUBLE sim, BSTR *retstr) {
    wstring s;
    obj.OcrAutoColorFromFile(file_name, color_format, static_cast<double>(sim), s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::AutoOcr(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *retstr) {
    wstring s;
    obj.AutoOcr(x1, y1, x2, y2, color, static_cast<double>(sim), s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::CvLoadTemplate(BSTR name, BSTR file_path, LONG *ret) {
    obj.CvLoadTemplate(name, file_path, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::CvLoadMaskedTemplate(BSTR name, BSTR template_path, BSTR mask_path, LONG *ret) {
    obj.CvLoadMaskedTemplate(name, template_path, mask_path, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::CvRemoveTemplate(BSTR name, LONG *ret) {
    obj.CvRemoveTemplate(name, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::CvRemoveAllTemplates(LONG *ret) {
    obj.CvRemoveAllTemplates(ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::CvHasTemplate(BSTR name, LONG *ret) {
    obj.CvHasTemplate(name, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::CvGetTemplateCount(LONG *ret) {
    obj.CvGetTemplateCount(ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::CvGetAllTemplateNames(BSTR *retstr) {
    wstring s;
    obj.CvGetAllTemplateNames(s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::CvGetOpenCvVersion(BSTR *retstr) {
    wstring s;
    obj.CvGetOpenCvVersion(s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::CvLoadTemplateList(BSTR template_list, LONG *ret) {
    obj.CvLoadTemplateList(template_list, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::CvToGray(BSTR src_file, BSTR dst_file, LONG *ret) {
    return RunCvRetOnly(ret, [&](LONG *out) { obj.CvToGray(src_file, dst_file, out); });
}

STDMETHODIMP OpAutomation::CvToBinary(BSTR src_file, BSTR dst_file, LONG *ret) {
    return RunCvRetOnly(ret, [&](LONG *out) { obj.CvToBinary(src_file, dst_file, out); });
}

STDMETHODIMP OpAutomation::CvToEdge(BSTR src_file, BSTR dst_file, LONG *ret) {
    return RunCvRetOnly(ret, [&](LONG *out) { obj.CvToEdge(src_file, dst_file, out); });
}

STDMETHODIMP OpAutomation::CvToOutline(BSTR src_file, BSTR dst_file, LONG *ret) {
    return RunCvRetOnly(ret, [&](LONG *out) { obj.CvToOutline(src_file, dst_file, out); });
}

STDMETHODIMP OpAutomation::CvDenoise(BSTR src_file, BSTR dst_file, LONG *ret) {
    return RunCvRetOnly(ret, [&](LONG *out) { obj.CvDenoise(src_file, dst_file, out); });
}

STDMETHODIMP OpAutomation::CvEqualize(BSTR src_file, BSTR dst_file, LONG *ret) {
    return RunCvRetOnly(ret, [&](LONG *out) { obj.CvEqualize(src_file, dst_file, out); });
}

STDMETHODIMP OpAutomation::CvCLAHE(BSTR src_file, BSTR dst_file, DOUBLE clip_limit, LONG tile_grid_size, LONG *ret) {
    return RunCvRetOnly(ret, [&](LONG *out) { obj.CvCLAHE(src_file, dst_file, clip_limit, tile_grid_size, out); });
}

STDMETHODIMP OpAutomation::CvBlur(BSTR src_file, BSTR dst_file, BSTR mode, LONG kernel_size, LONG *ret) {
    return RunCvRetOnly(ret, [&](LONG *out) { obj.CvBlur(src_file, dst_file, mode, kernel_size, out); });
}

STDMETHODIMP OpAutomation::CvSharpen(BSTR src_file, BSTR dst_file, DOUBLE strength, LONG *ret) {
    return RunCvRetOnly(ret, [&](LONG *out) { obj.CvSharpen(src_file, dst_file, strength, out); });
}

STDMETHODIMP OpAutomation::CvCropValid(BSTR src_file, BSTR dst_file, LONG *ret) {
    return RunCvRetOnly(ret, [&](LONG *out) { obj.CvCropValid(src_file, dst_file, out); });
}

STDMETHODIMP OpAutomation::CvRotate(BSTR src_file, BSTR dst_file, DOUBLE angle_deg, LONG *ret) {
    return RunCvRetOnly(ret, [&](LONG *out) { obj.CvRotate(src_file, dst_file, angle_deg, out); });
}

STDMETHODIMP OpAutomation::CvFlip(BSTR src_file, BSTR dst_file, LONG mode, LONG *ret) {
    return RunCvRetOnly(ret, [&](LONG *out) { obj.CvFlip(src_file, dst_file, mode, out); });
}

STDMETHODIMP OpAutomation::CvConnectedComponents(BSTR src_file, DOUBLE min_area, BSTR *retjson, LONG *ret) {
    if (!retjson || !ret) {
        return E_POINTER;
    }

    SetOutValue(ret, 0L);

    std::wstring s;
    obj.CvConnectedComponents(src_file, min_area, s, ret);
    return CopyOutBstr(retjson, s);
}

STDMETHODIMP OpAutomation::CvFindContours(BSTR src_file, DOUBLE min_area, BSTR *retjson, LONG *ret) {
    if (!retjson || !ret) {
        return E_POINTER;
    }

    SetOutValue(ret, 0L);

    std::wstring s;
    obj.CvFindContours(src_file, min_area, s, ret);
    return CopyOutBstr(retjson, s);
}

STDMETHODIMP OpAutomation::CvPreprocessPipeline(BSTR src_file, BSTR dst_file, BSTR pipeline, LONG *ret) {
    return RunCvRetOnly(ret, [&](LONG *out) { obj.CvPreprocessPipeline(src_file, dst_file, pipeline, out); });
}

STDMETHODIMP OpAutomation::CvCrop(BSTR src_file, LONG x, LONG y, LONG width, LONG height, BSTR dst_file, LONG *ret) {
    obj.CvCrop(src_file, x, y, width, height, dst_file, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::CvResize(BSTR src_file, LONG width, LONG height, BSTR dst_file, LONG *ret) {
    obj.CvResize(src_file, width, height, dst_file, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::CvThreshold(BSTR src_file, BSTR dst_file, DOUBLE threshold, DOUBLE max_value, BSTR mode,
                                      LONG *ret) {
    return RunCvRetOnly(ret, [&](LONG *out) { obj.CvThreshold(src_file, dst_file, threshold, max_value, mode, out); });
}

STDMETHODIMP OpAutomation::CvInRange(BSTR src_file, BSTR dst_file, BSTR color_space, BSTR lower, BSTR upper, LONG *ret) {
    return RunCvRetOnly(ret, [&](LONG *out) { obj.CvInRange(src_file, dst_file, color_space, lower, upper, out); });
}

STDMETHODIMP OpAutomation::CvMorphology(BSTR src_file, BSTR dst_file, BSTR mode, LONG kernel_size, LONG iterations,
                                       LONG *ret) {
    return RunCvRetOnly(ret, [&](LONG *out) { obj.CvMorphology(src_file, dst_file, mode, kernel_size, iterations, out); });
}

STDMETHODIMP OpAutomation::CvThin(BSTR src_file, BSTR dst_file, BSTR mode, LONG *ret) {
    return RunCvRetOnly(ret, [&](LONG *out) { obj.CvThin(src_file, dst_file, mode, out); });
}

STDMETHODIMP OpAutomation::CvMatchTemplate(LONG x, LONG y, LONG width, LONG height, BSTR template_name,
                                          DOUBLE threshold, LONG dir, LONG strip_mode, LONG method, LONG color_mode,
                                          BSTR *retjson, LONG *ret) {
    wstring s;
    obj.CvMatchTemplate(x, y, width, height, template_name, threshold, dir, strip_mode, method, color_mode, s, ret);
    return CopyOutBstr(retjson, s);
}

STDMETHODIMP OpAutomation::CvMatchTemplateScale(LONG x, LONG y, LONG width, LONG height, BSTR template_name,
                                               BSTR scales, DOUBLE threshold, LONG method, LONG color_mode,
                                               BSTR *retjson, LONG *ret) {
    wstring s;
    obj.CvMatchTemplateScale(x, y, width, height, template_name, scales, threshold, method, color_mode, s, ret);
    return CopyOutBstr(retjson, s);
}

STDMETHODIMP OpAutomation::CvMatchAnyTemplate(LONG x, LONG y, LONG width, LONG height, BSTR template_names,
                                             DOUBLE threshold, LONG dir, LONG strip_mode, LONG method, LONG color_mode,
                                             BSTR *retjson, LONG *ret) {
    wstring s;
    obj.CvMatchAnyTemplate(x, y, width, height, template_names, threshold, dir, strip_mode, method, color_mode, s, ret);
    return CopyOutBstr(retjson, s);
}

STDMETHODIMP OpAutomation::CvMatchAllTemplates(LONG x, LONG y, LONG width, LONG height, BSTR template_names,
                                              DOUBLE threshold, LONG dir, LONG strip_mode, LONG method, LONG color_mode,
                                              BSTR *retjson, LONG *ret) {
    wstring s;
    obj.CvMatchAllTemplates(x, y, width, height, template_names, threshold, dir, strip_mode, method, color_mode, s, ret);
    return CopyOutBstr(retjson, s);
}

STDMETHODIMP OpAutomation::CvFeatureMatchTemplate(LONG x, LONG y, LONG width, LONG height, BSTR template_name,
                                                 DOUBLE threshold, BSTR *retjson, LONG *ret) {
    wstring s;
    obj.CvFeatureMatchTemplate(x, y, width, height, template_name, threshold, s, ret);
    return CopyOutBstr(retjson, s);
}

STDMETHODIMP OpAutomation::CvEdgeMatchTemplate(LONG x, LONG y, LONG width, LONG height, BSTR template_name,
                                              DOUBLE threshold, BSTR *retjson, LONG *ret) {
    wstring s;
    obj.CvEdgeMatchTemplate(x, y, width, height, template_name, threshold, s, ret);
    return CopyOutBstr(retjson, s);
}

STDMETHODIMP OpAutomation::CvShapeMatchTemplate(LONG x, LONG y, LONG width, LONG height, BSTR template_name,
                                               DOUBLE threshold, BSTR *retjson, LONG *ret) {
    wstring s;
    obj.CvShapeMatchTemplate(x, y, width, height, template_name, threshold, s, ret);
    return CopyOutBstr(retjson, s);
}

STDMETHODIMP OpAutomation::CvMatchTemplateRot(LONG x, LONG y, LONG width, LONG height, BSTR template_name, BSTR angles,
                                             DOUBLE threshold, LONG method, LONG color_mode, BSTR *retjson, LONG *ret) {
    wstring s;
    obj.CvMatchTemplateRot(x, y, width, height, template_name, angles, threshold, method, color_mode, s, ret);
    return CopyOutBstr(retjson, s);
}


// ---- P1 新增实现（2026-10-15，id 385-403）----

STDMETHODIMP OpAutomation::FileExists(BSTR file_name, LONG *ret) {
    obj.FileExists(file_name, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::CreateFolder(BSTR folder_name, LONG *ret) {
    obj.CreateFolder(folder_name, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::DeleteFolder(BSTR folder_name, LONG *ret) {
    obj.DeleteFolder(folder_name, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetFileList(BSTR folder, BSTR wildcard, BSTR *retstr) {
    wstring s;
    obj.GetFileList(folder, wildcard, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::CopyFile(BSTR src_file, BSTR dst_file, LONG *ret) {
    obj.CopyFile(src_file, dst_file, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::MoveFile(BSTR src_file, BSTR dst_file, LONG *ret) {
    obj.MoveFile(src_file, dst_file, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::DeleteFile(BSTR file_name, LONG *ret) {
    obj.DeleteFile(file_name, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetFileSize(BSTR file_name, LONGLONG *size, LONG *ret) {
    obj.GetFileSize(file_name, reinterpret_cast<int64_t *>(size), ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::ReadFileString(BSTR file_name, BSTR *retstr) {
    wstring s;
    obj.ReadFileString(file_name, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::WriteStringToFile(BSTR file_name, BSTR content, LONG *ret) {
    obj.WriteStringToFile(file_name, content, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetFileName(BSTR file_path, LONG flag, BSTR *retstr) {
    wstring s;
    obj.GetFileName(file_path, flag, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::ToAbsolutePath(BSTR path, BSTR *retstr) {
    wstring s;
    obj.ToAbsolutePath(path, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::KeyPressHotkey(BSTR combo, LONG *ret) {
    obj.KeyPressHotkey(combo, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetWindowScale(LONG_PTR hwnd, BSTR *retstr) {
    wstring s;
    obj.GetWindowScale(hwnd, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::TerminateProcess(LONG pid, LONG *ret) {
    obj.TerminateProcess(pid, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::TerminateProcessTree(LONG pid, LONG *ret) {
    obj.TerminateProcessTree(pid, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::DecodeQRCode(LONG x1, LONG y1, LONG x2, LONG y2, BSTR *retstr) {
    wstring s;
    obj.DecodeQRCode(x1, y1, x2, y2, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::DecodeQRCodeFromFile(BSTR file_name, BSTR *retstr) {
    wstring s;
    obj.DecodeQRCodeFromFile(file_name, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::CreateQRCode(BSTR text, BSTR file_name, LONG size, LONG *ret) {
    obj.CreateQRCode(text, file_name, size, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::FindNearestFeasiblePoint(LONG x, LONG y, BSTR *retstr) {
    wstring s;
    obj.FindNearestFeasiblePoint(x, y, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::SortPosDistance(BSTR all_pos, LONG type, LONG x, LONG y, BSTR *retstr) {
    wstring s;
    obj.SortPosDistance(all_pos, type, x, y, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::EnableDebugPrivilege(LONG *ret) {
    obj.EnableDebugPrivilege(ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetLastErrorString(BSTR *retstr) {
    wstring s;
    obj.GetLastErrorString(s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::Md5(BSTR text, BSTR *retstr) {
    wstring s;
    obj.Md5(text, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::Sha1(BSTR text, BSTR *retstr) {
    wstring s;
    obj.Sha1(text, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::Base64Encode(BSTR text, BSTR *retstr) {
    wstring s;
    obj.Base64Encode(text, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::Base64Decode(BSTR base64, BSTR *retstr) {
    wstring s;
    obj.Base64Decode(base64, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::DrawRect(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, LONG width, LONG *ret) {
    obj.DrawRect(x1, y1, x2, y2, color, width, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::DrawLine(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, LONG width, LONG *ret) {
    obj.DrawLine(x1, y1, x2, y2, color, width, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::DrawText(LONG x, LONG y, BSTR text, BSTR color, LONG font_size, LONG *ret) {
    obj.DrawText(x, y, text, color, font_size, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::DrawClear(LONG *ret) {
    obj.DrawClear(ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::DrawSetVisible(LONG show, LONG *ret) {
    obj.DrawSetVisible(show, ret);
    return S_OK;
}

// ---- 绘制补齐（批 B 2026-11-22）----

STDMETHODIMP OpAutomation::DrawCircle(LONG x, LONG y, LONG radius, BSTR color, LONG width, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.DrawCircle(x, y, radius, color ? color : L"", width, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::DrawImage(LONG x, LONG y, BSTR file_name, LONG alpha, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.DrawImage(x, y, file_name ? file_name : L"", alpha, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::DrawRectEx(LONG x, LONG y, LONG width, LONG height, LONG mode, LONG line_width, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.DrawRectEx(x, y, width, height, mode, line_width, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::DrawCircleEx(LONG x, LONG y, LONG radius, LONG line_width, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.DrawCircleEx(x, y, radius, line_width, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::DrawTextEx(LONG x, LONG y, BSTR text, LONG font_size, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.DrawTextEx(x, y, text ? text : L"", font_size, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::DrawClearBind(LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.DrawClearBind(ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::DrawGetCount(LONG *screen_count, LONG *bind_count, LONG *ret) {
    if (!ret)
        return E_POINTER;
    long sc = 0, bc = 0;
    obj.DrawGetCount(&sc, &bc);
    if (screen_count)
        *screen_count = sc;
    if (bind_count)
        *bind_count = bc;
    *ret = 1;
    return S_OK;
}

// ---- 批 G（2026-11-23）：绘制状态 + 绑定层画图 + 图片句柄上屏 ----
STDMETHODIMP OpAutomation::DrawSetColor(BSTR color, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.DrawSetColor(color, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::DrawSetFill(LONG enable, BSTR color, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.DrawSetFill(enable, color, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::DrawImageEx(LONG x, LONG y, BSTR file_name, LONG alpha, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.DrawImageEx(x, y, file_name, alpha, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::DrawImageFromHandle(LONG x, LONG y, BSTR image_handle, LONG alpha, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.DrawImageFromHandle(x, y, image_handle, alpha, ret);
    return S_OK;
}

// ---- 批 G2（2026-11-23）：标签替换 ----
STDMETHODIMP OpAutomation::DrawRectTag(BSTR tag, LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, LONG width, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.DrawRectTag(tag, x1, y1, x2, y2, color, width, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::DrawRectExTag(BSTR tag, LONG x, LONG y, LONG width, LONG height, LONG mode, LONG line_width,
                                         LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.DrawRectExTag(tag, x, y, width, height, mode, line_width, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::DrawRemoveTag(BSTR tag, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.DrawRemoveTag(tag, ret);
    return S_OK;
}

// ---- 批 H（2026-11-23）：UIA 元素层 ----
STDMETHODIMP OpAutomation::UiaDump(LONG_PTR hwnd, LONG max_depth, BSTR *retstr) {
    std::wstring s;
    obj.UiaDump(hwnd, max_depth, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::UiaFind(LONG_PTR hwnd, BSTR selector, LONG timeout_ms, BSTR *retstr) {
    std::wstring s;
    obj.UiaFind(hwnd, selector ? selector : L"", timeout_ms, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::UiaFromPoint(LONG x, LONG y, BSTR *retstr) {
    std::wstring s;
    obj.UiaFromPoint(x, y, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::UiaInvoke(LONG element_id, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.UiaInvoke(element_id, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::UiaGetValue(LONG element_id, BSTR *retstr) {
    std::wstring s;
    obj.UiaGetValue(element_id, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::UiaSetValue(LONG element_id, BSTR value, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.UiaSetValue(element_id, value ? value : L"", ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::UiaRelease(LONG element_id, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.UiaRelease(element_id, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::UiaReleaseAll(LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.UiaReleaseAll(ret);
    return S_OK;
}

// 批 D 补齐（2026-11-23）：汇编模块。三个方法都只回 JSON 字符串，成功/失败看 JSON 的 ok。

STDMETHODIMP OpAutomation::AsmCall(LONG_PTR hwnd, BSTR code_hex, LONG timeout_ms, BSTR *retstr) {
    std::wstring s;
    long ok = 0;
    obj.AsmCall(static_cast<LONG_PTR>(hwnd), code_hex ? code_hex : L"", timeout_ms, s, &ok);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::Assemble(BSTR asm_text, LONG arch, BSTR *retstr) {
    std::wstring s;
    long ok = 0;
    obj.Assemble(asm_text ? asm_text : L"", arch, s, &ok);
    return CopyOutBstr(retstr, s);
}

// ⚠ 参数顺序跟 C API 一致（bytes_hex, address, count, arch）：arch 在 count 之后。
STDMETHODIMP OpAutomation::Disassemble(BSTR bytes_hex, BSTR address, LONG count, LONG arch, BSTR *retstr) {
    std::wstring s;
    long ok = 0;
    obj.Disassemble(bytes_hex ? bytes_hex : L"", address ? address : L"", count, arch, s, &ok);
    return CopyOutBstr(retstr, s);
}

//-----------------------json（P3 第一批 2026-10-16）-------------------------

STDMETHODIMP OpAutomation::JsonIsValid(BSTR json_text, LONG *ret) {
    *ret = obj.JsonIsValid(json_text);
    return S_OK;
}

STDMETHODIMP OpAutomation::JsonGetString(BSTR json_text, BSTR path, BSTR *retstr) {
    wstring s;
    long ok = 0;
    obj.JsonGetString(json_text, path, s, &ok);
    if (!ok)
        s.clear();
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::JsonGetNumber(BSTR json_text, BSTR path, DOUBLE *value, LONG *ret) {
    double v = 0.0;
    obj.JsonGetNumber(json_text, path, &v, ret);
    if (value)
        *value = v;
    return S_OK;
}

STDMETHODIMP OpAutomation::JsonGetBool(BSTR json_text, BSTR path, LONG *value, LONG *ret) {
    long v = 0;
    obj.JsonGetBool(json_text, path, &v, ret);
    if (value)
        *value = v;
    return S_OK;
}

STDMETHODIMP OpAutomation::JsonGetSize(BSTR json_text, BSTR path, LONG *ret) {
    *ret = obj.JsonGetSize(json_text, path);
    return S_OK;
}

STDMETHODIMP OpAutomation::JsonGetKeys(BSTR json_text, BSTR path, BSTR *retstr) {
    wstring s;
    long ok = 0;
    obj.JsonGetKeys(json_text, path, s, &ok);
    if (!ok)
        s.clear();
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::JsonSetString(BSTR json_text, BSTR path, BSTR value, BSTR *retstr) {
    wstring s;
    long ok = 0;
    obj.JsonSetString(json_text, path, value, s, &ok);
    if (!ok)
        s.clear();
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::JsonSetNumber(BSTR json_text, BSTR path, DOUBLE value, BSTR *retstr) {
    wstring s;
    long ok = 0;
    obj.JsonSetNumber(json_text, path, value, s, &ok);
    if (!ok)
        s.clear();
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::JsonSetBool(BSTR json_text, BSTR path, LONG value, BSTR *retstr) {
    wstring s;
    long ok = 0;
    obj.JsonSetBool(json_text, path, value, s, &ok);
    if (!ok)
        s.clear();
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::JsonAppend(BSTR json_text, BSTR path, BSTR raw_json, BSTR *retstr) {
    wstring s;
    long ok = 0;
    obj.JsonAppend(json_text, path, raw_json, s, &ok);
    if (!ok)
        s.clear();
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::JsonDelete(BSTR json_text, BSTR path, BSTR *retstr) {
    wstring s;
    long ok = 0;
    obj.JsonDelete(json_text, path, s, &ok);
    if (!ok)
        s.clear();
    return CopyOutBstr(retstr, s);
}

//-----------------------http（P3 第二项 2026-10-16，WinHTTP 系统直连）-------------------------

STDMETHODIMP OpAutomation::HttpGet(BSTR url, BSTR headers_json, LONG timeout_ms, BSTR *retstr) {
    wstring s;
    long ok = 0;
    obj.HttpGet(url, headers_json, timeout_ms, s, &ok);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::HttpPost(BSTR url, BSTR body, BSTR headers_json, LONG timeout_ms, BSTR *retstr) {
    wstring s;
    long ok = 0;
    obj.HttpPost(url, body, headers_json, timeout_ms, s, &ok);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::HttpDownloadFile(BSTR url, BSTR file_name, LONG timeout_ms, LONG *ret) {
    obj.HttpDownloadFile(url, file_name, timeout_ms, ret);
    return S_OK;
}

// ===== P4 图像句柄注册表（2026-11-21，内存直操作一期地基）=====

STDMETHODIMP OpAutomation::LoadImageMem(LONG_PTR data, LONG width, LONG height, LONG stride, BSTR fmt,
                                        BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.LoadImageMem(reinterpret_cast<void *>(data), width, height, stride, fmt, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::LoadImageBmp(LONG_PTR data, LONG size, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.LoadImageBmp(reinterpret_cast<void *>(data), size, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::FreeImage(BSTR image_handle, LONG *ret) {
    if (!ret)
        return E_POINTER;
    *ret = 0;
    wstring handle_text = image_handle ? image_handle : L"";
    obj.FreeImage(handle_text.c_str(), ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::FreeAllImages(LONG *ret) {
    if (!ret)
        return E_POINTER;
    *ret = 0;
    obj.FreeAllImages(ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetImageSize(BSTR image_handle, LONG *width, LONG *height, LONG *channels, LONG *ret) {
    if (!ret)
        return E_POINTER;
    *ret = 0;
    LONG w = 0, h = 0, c = 0;
    wstring handle_text = image_handle ? image_handle : L"";
    obj.GetImageSize(handle_text.c_str(), &w, &h, &c, ret);
    if (width)
        *width = w;
    if (height)
        *height = h;
    if (channels)
        *channels = c;
    return S_OK;
}

STDMETHODIMP OpAutomation::GetImageData(BSTR image_handle, BSTR fmt, LONG_PTR buffer, LONG buffer_size, LONG *ret) {
    if (!ret)
        return E_POINTER;
    *ret = 0;
    wstring handle_text = image_handle ? image_handle : L"";
    wstring fmt_text = fmt ? fmt : L"";
    obj.GetImageData(handle_text.c_str(), fmt_text.c_str(), reinterpret_cast<void *>(buffer), buffer_size, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::CropImage(BSTR image_handle, LONG x, LONG y, LONG width, LONG height, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    wstring handle_text = image_handle ? image_handle : L"";
    obj.CropImage(handle_text.c_str(), x, y, width, height, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::FindStrMem(BSTR image_handle, BSTR json_targets, DOUBLE sim, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    wstring handle_text = image_handle ? image_handle : L"";
    wstring targets_text = json_targets ? json_targets : L"";
    obj.FindStrMem(handle_text.c_str(), targets_text.c_str(), static_cast<double>(sim), s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::GetImageCount(LONG *ret) {
    if (!ret)
        return E_POINTER;
    *ret = 0;
    obj.GetImageCount(ret);
    return S_OK;
}

// YOLO 增强（2026-11-21）：带过滤/截断的检测
STDMETHODIMP OpAutomation::YoloDetectEx2(LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE conf, DOUBLE iou,
                                         BSTR json_options, BSTR *retstr, LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    wstring options_text = json_options ? json_options : L"";
    obj.YoloDetectEx2(x1, y1, x2, y2, static_cast<double>(conf), static_cast<double>(iou), options_text.c_str(), s,
                      ret);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::YoloDetectFromFileEx2(BSTR file_name, DOUBLE conf, DOUBLE iou, BSTR json_options,
                                                 BSTR *retstr, LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    wstring options_text = json_options ? json_options : L"";
    obj.YoloDetectFromFileEx2(file_name, static_cast<double>(conf), static_cast<double>(iou), options_text.c_str(), s,
                              ret);
    return CopyOutBstr(retstr, s);
}
// ===== 音频音量（2026-11-21，WASAPI 会话级 + 系统级）=====

STDMETHODIMP OpAutomation::AudioQueryWindow(LONG_PTR hwnd, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.AudioQueryWindow(static_cast<long long>(hwnd), s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::AudioQueryPid(LONG pid, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.AudioQueryPid(pid, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::AudioGetPidFromHwnd(LONG_PTR hwnd, LONG *ret) {
    if (!ret)
        return E_POINTER;
    *ret = 0;
    obj.AudioGetPidFromHwnd(static_cast<long long>(hwnd), ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::AudioSetSessionVolume(LONG pid, DOUBLE volume, LONG *ret) {
    if (!ret)
        return E_POINTER;
    *ret = -4;
    obj.AudioSetSessionVolume(pid, static_cast<double>(volume), ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::AudioSetSessionMute(LONG pid, LONG muted, LONG *ret) {
    if (!ret)
        return E_POINTER;
    *ret = -4;
    obj.AudioSetSessionMute(pid, muted, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::AudioGetSystemVolume(BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.AudioGetSystemVolume(s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::AudioSetSystemVolume(DOUBLE volume, LONG *ret) {
    if (!ret)
        return E_POINTER;
    *ret = 0;
    obj.AudioSetSystemVolume(static_cast<double>(volume), ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::AudioSetSystemMute(LONG muted, LONG *ret) {
    if (!ret)
        return E_POINTER;
    *ret = 0;
    obj.AudioSetSystemMute(muted, ret);
    return S_OK;
}

// ===== 内存直操作二期：识别入口的内存版（2026-11-21）=====

STDMETHODIMP OpAutomation::OcrFromMemEx2(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim,
                                        BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.OcrFromMemEx2(image_handle, x1, y1, x2, y2, color, static_cast<double>(sim), s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::OcrAutoColorFromMemEx2(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, BSTR color,
                                                  DOUBLE sim, BSTR *retstr, LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    *ret = obj.OcrAutoColorFromMemEx2(image_handle, x1, y1, x2, y2, color, static_cast<double>(sim), s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::FindPicFromMem(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, BSTR files,
                                          BSTR delta_color, DOUBLE sim, LONG dir, LONG *x, LONG *y, LONG *ret) {
    if (!ret)
        return E_POINTER;
    long lx = -1, ly = -1;
    obj.FindPicFromMem(image_handle, x1, y1, x2, y2, files, delta_color, static_cast<double>(sim), dir, &lx, &ly,
                       ret);
    if (x)
        *x = lx;
    if (y)
        *y = ly;
    return S_OK;
}

STDMETHODIMP OpAutomation::FindPicExFromMem(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, BSTR files,
                                            BSTR delta_color, DOUBLE sim, LONG dir, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.FindPicExFromMem(image_handle, x1, y1, x2, y2, files, delta_color, static_cast<double>(sim), dir, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::FindColorFromMem(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, BSTR color,
                                           DOUBLE sim, LONG dir, LONG *x, LONG *y, LONG *ret) {
    if (!ret)
        return E_POINTER;
    long lx = -1, ly = -1;
    obj.FindColorFromMem(image_handle, x1, y1, x2, y2, color, static_cast<double>(sim), dir, &lx, &ly, ret);
    if (x)
        *x = lx;
    if (y)
        *y = ly;
    return S_OK;
}

STDMETHODIMP OpAutomation::FindColorExFromMem(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, BSTR color,
                                             DOUBLE sim, LONG dir, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.FindColorExFromMem(image_handle, x1, y1, x2, y2, color, static_cast<double>(sim), dir, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::GetColorFromMem(BSTR image_handle, LONG x, LONG y, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.GetColorFromMem(image_handle, x, y, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::CmpColorFromMem(BSTR image_handle, LONG x, LONG y, BSTR color, DOUBLE sim, LONG *ret) {
    if (!ret)
        return E_POINTER;
    *ret = 0;
    obj.CmpColorFromMem(image_handle, x, y, color, static_cast<double>(sim), ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetColorNumFromMem(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, BSTR color,
                                              DOUBLE sim, LONG *ret) {
    if (!ret)
        return E_POINTER;
    *ret = 0;
    obj.GetColorNumFromMem(image_handle, x1, y1, x2, y2, color, static_cast<double>(sim), ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::FindMultiColorFromMem(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, BSTR first_color,
                                                 BSTR offset_color, DOUBLE sim, LONG dir, LONG *x, LONG *y, LONG *ret) {
    if (!ret)
        return E_POINTER;
    long lx = -1, ly = -1;
    obj.FindMultiColorFromMem(image_handle, x1, y1, x2, y2, first_color, offset_color, static_cast<double>(sim), dir,
                              &lx, &ly, ret);
    if (x)
        *x = lx;
    if (y)
        *y = ly;
    return S_OK;
}

STDMETHODIMP OpAutomation::FindMultiColorExFromMem(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2,
                                                   BSTR first_color, BSTR offset_color, DOUBLE sim, LONG dir,
                                                   BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.FindMultiColorExFromMem(image_handle, x1, y1, x2, y2, first_color, offset_color, static_cast<double>(sim), dir,
                                s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::FindColorBlockExFromMem(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, BSTR color,
                                                   DOUBLE sim, LONG count, LONG height, LONG width, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.FindColorBlockExFromMem(image_handle, x1, y1, x2, y2, color, static_cast<double>(sim), count, height, width, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::YoloDetectFromMem(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE conf,
                                             DOUBLE iou, BSTR *retstr, LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    obj.YoloDetectFromMem(image_handle, x1, y1, x2, y2, static_cast<double>(conf), static_cast<double>(iou), s, ret);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::YoloDetectFromMemEx2(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE conf,
                                                DOUBLE iou, BSTR json_options, BSTR *retstr, LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    wstring options_text = json_options ? json_options : L"";
    obj.YoloDetectFromMemEx2(image_handle, x1, y1, x2, y2, static_cast<double>(conf), static_cast<double>(iou),
                             options_text.c_str(), s, ret);
    return CopyOutBstr(retstr, s);
}

// ---- 时间轴层（批 E 2026-11-22）----
//
// 监听回调走 LONG_PTR 而不是 COM 事件接口：与 include/op_c_api.h 的
// `op_input_monitor_callback` 同签名，调用方（易语言/VB6）用「取函数地址」传入即可。
// 代价：VBScript/PowerShell 这类无法构造函数指针的宿主用不了监听功能，
// 但它们仍可用录制/回放（那两条不需要回调）。

#if OP_BUILD_INPUT_TIMELINE
STDMETHODIMP OpAutomation::InputSyncEnable(LONG enable, LONG *ret) {
    if (!ret)
        return E_POINTER;
    *ret = 0;
    obj.InputSyncEnable(enable, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::SetInputMonitor(LONG_PTR callback, LONG_PTR user, LONG *ret) {
    if (!ret)
        return E_POINTER;
    *ret = 0;
    obj.SetInputMonitor(reinterpret_cast<op::Op::InputMonitorCallback>(callback), reinterpret_cast<void *>(user), ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::InputRecord(LONG action, BSTR path, BSTR *retpath, LONG *ret) {
    if (!retpath || !ret)
        return E_POINTER;
    *ret = 0;
    wstring out_path;
    obj.InputRecord(action, path ? path : L"", out_path, ret);
    return CopyOutBstr(retpath, out_path);
}

STDMETHODIMP OpAutomation::InputRecordGetPath(BSTR *retpath) {
    if (!retpath)
        return E_POINTER;
    wstring out_path;
    obj.InputRecordGetPath(out_path);
    return CopyOutBstr(retpath, out_path);
}

STDMETHODIMP OpAutomation::InputPlayback(LONG action, BSTR path, DOUBLE speed, LONG loop, BSTR *retjson, LONG *ret) {
    if (!retjson || !ret)
        return E_POINTER;
    *ret = 0;
    wstring json;
    const long rc =
        obj.InputPlayback(action, path ? path : L"", static_cast<double>(speed), loop, json, ret);
    // LOAD 的条数语义走 retjson（*ret 也已是条数）；START 的成败看 rc。
    if (action != 0 && *ret == 0 && rc != 0)
        *ret = rc;
    return CopyOutBstr(retjson, json);
}

STDMETHODIMP OpAutomation::InputSyncLink(LONG master, LONG slave, LONG enable, LONG *ret) {
    if (!ret)
        return E_POINTER;
    *ret = 0;
    obj.InputSyncLink(master, slave, enable, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::InputSyncStatus(BSTR *retjson) {
    if (!retjson)
        return E_POINTER;
    wstring json;
    obj.InputSyncStatus(json);
    return CopyOutBstr(retjson, json);
}
#else
// 时间轴模块在 x86 上不编（OP_BUILD_INPUT_TIMELINE=OFF）。方法签名与 vtable 必须保持不变，
// 否则 idl / 早期绑定调用方会错位，因此一律给出"未启用"的空实现。
STDMETHODIMP OpAutomation::InputSyncEnable(LONG enable, LONG *ret) {
    (void)enable;
    if (!ret)
        return E_POINTER;
    *ret = 0;
    return S_OK;
}

STDMETHODIMP OpAutomation::SetInputMonitor(LONG_PTR callback, LONG_PTR user, LONG *ret) {
    (void)callback, (void)user;
    if (!ret)
        return E_POINTER;
    *ret = 0;
    return S_OK;
}

STDMETHODIMP OpAutomation::InputRecord(LONG action, BSTR path, BSTR *retpath, LONG *ret) {
    (void)action, (void)path;
    if (!retpath || !ret)
        return E_POINTER;
    *ret = 0;
    return CopyOutBstr(retpath, wstring());
}

STDMETHODIMP OpAutomation::InputRecordGetPath(BSTR *retpath) {
    if (!retpath)
        return E_POINTER;
    return CopyOutBstr(retpath, wstring());
}

STDMETHODIMP OpAutomation::InputPlayback(LONG action, BSTR path, DOUBLE speed, LONG loop, BSTR *retjson, LONG *ret) {
    (void)action, (void)path, (void)speed, (void)loop;
    if (!retjson || !ret)
        return E_POINTER;
    *ret = 0;
    return CopyOutBstr(retjson, wstring());
}

STDMETHODIMP OpAutomation::InputSyncLink(LONG master, LONG slave, LONG enable, LONG *ret) {
    (void)master, (void)slave, (void)enable;
    if (!ret)
        return E_POINTER;
    *ret = 0;
    return S_OK;
}

STDMETHODIMP OpAutomation::InputSyncStatus(BSTR *retjson) {
    if (!retjson)
        return E_POINTER;
    return CopyOutBstr(retjson, wstring());
}
#endif

// ===== YOLO 任务族（2026-11-22，id 498-506）=====
STDMETHODIMP OpAutomation::YoloClassify(LONG x1, LONG y1, LONG x2, LONG y2, LONG top_k, BSTR *retstr, LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    const long rc = obj.YoloClassify(x1, y1, x2, y2, top_k, s, ret);
    if (rc < 0)
        *ret = -1;
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::YoloClassifyFromFile(BSTR file_name, LONG top_k, BSTR *retstr, LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    const long rc = obj.YoloClassifyFromFile(file_name, top_k, s, ret);
    if (rc < 0)
        *ret = -1;
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::YoloSegment(LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE conf, DOUBLE iou, BSTR *retstr,
                                       LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    const long rc = obj.YoloSegment(x1, y1, x2, y2, static_cast<double>(conf), static_cast<double>(iou), s, ret);
    if (rc < 0)
        *ret = -1;
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::YoloSegmentFromFile(BSTR file_name, DOUBLE conf, DOUBLE iou, BSTR *retstr, LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    const long rc =
        obj.YoloSegmentFromFile(file_name, static_cast<double>(conf), static_cast<double>(iou), s, ret);
    if (rc < 0)
        *ret = -1;
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::YoloPose(LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE conf, DOUBLE iou, BSTR *retstr,
                                    LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    const long rc = obj.YoloPose(x1, y1, x2, y2, static_cast<double>(conf), static_cast<double>(iou), s, ret);
    if (rc < 0)
        *ret = -1;
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::YoloPoseFromFile(BSTR file_name, DOUBLE conf, DOUBLE iou, BSTR *retstr, LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    const long rc = obj.YoloPoseFromFile(file_name, static_cast<double>(conf), static_cast<double>(iou), s, ret);
    if (rc < 0)
        *ret = -1;
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::YoloObb(LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE conf, DOUBLE iou, BSTR *retstr,
                                   LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    const long rc = obj.YoloObb(x1, y1, x2, y2, static_cast<double>(conf), static_cast<double>(iou), s, ret);
    if (rc < 0)
        *ret = -1;
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::YoloObbFromFile(BSTR file_name, DOUBLE conf, DOUBLE iou, BSTR *retstr, LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    const long rc = obj.YoloObbFromFile(file_name, static_cast<double>(conf), static_cast<double>(iou), s, ret);
    if (rc < 0)
        *ret = -1;
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::YoloGetModelInfo(BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.YoloGetModelInfo(s);
    return CopyOutBstr(retstr, s);
}

// ===== YOLO 任务族 Ex2 过滤变体（2026-11-26，id 561-568）=====
STDMETHODIMP OpAutomation::YoloClassifyEx2(LONG x1, LONG y1, LONG x2, LONG y2, LONG top_k, BSTR json_options,
                                           BSTR *retstr, LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    const long rc = obj.YoloClassifyEx2(x1, y1, x2, y2, top_k, json_options ? json_options : L"", s, ret);
    if (rc < 0)
        *ret = -1;
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::YoloClassifyFromFileEx2(BSTR file_name, LONG top_k, BSTR json_options, BSTR *retstr,
                                                   LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    const long rc = obj.YoloClassifyFromFileEx2(file_name, top_k, json_options ? json_options : L"", s, ret);
    if (rc < 0)
        *ret = -1;
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::YoloSegmentEx2(LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE conf, DOUBLE iou,
                                          BSTR json_options, BSTR *retstr, LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    const long rc = obj.YoloSegmentEx2(x1, y1, x2, y2, static_cast<double>(conf), static_cast<double>(iou),
                                       json_options ? json_options : L"", s, ret);
    if (rc < 0)
        *ret = -1;
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::YoloSegmentFromFileEx2(BSTR file_name, DOUBLE conf, DOUBLE iou, BSTR json_options,
                                                  BSTR *retstr, LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    const long rc = obj.YoloSegmentFromFileEx2(file_name, static_cast<double>(conf), static_cast<double>(iou),
                                               json_options ? json_options : L"", s, ret);
    if (rc < 0)
        *ret = -1;
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::YoloPoseEx2(LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE conf, DOUBLE iou,
                                       BSTR json_options, BSTR *retstr, LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    const long rc = obj.YoloPoseEx2(x1, y1, x2, y2, static_cast<double>(conf), static_cast<double>(iou),
                                    json_options ? json_options : L"", s, ret);
    if (rc < 0)
        *ret = -1;
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::YoloPoseFromFileEx2(BSTR file_name, DOUBLE conf, DOUBLE iou, BSTR json_options,
                                               BSTR *retstr, LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    const long rc = obj.YoloPoseFromFileEx2(file_name, static_cast<double>(conf), static_cast<double>(iou),
                                            json_options ? json_options : L"", s, ret);
    if (rc < 0)
        *ret = -1;
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::YoloObbEx2(LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE conf, DOUBLE iou,
                                      BSTR json_options, BSTR *retstr, LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    const long rc = obj.YoloObbEx2(x1, y1, x2, y2, static_cast<double>(conf), static_cast<double>(iou),
                                   json_options ? json_options : L"", s, ret);
    if (rc < 0)
        *ret = -1;
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::YoloObbFromFileEx2(BSTR file_name, DOUBLE conf, DOUBLE iou, BSTR json_options,
                                              BSTR *retstr, LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    const long rc = obj.YoloObbFromFileEx2(file_name, static_cast<double>(conf), static_cast<double>(iou),
                                           json_options ? json_options : L"", s, ret);
    if (rc < 0)
        *ret = -1;
    return CopyOutBstr(retstr, s);
}

// ---- 平均色 / 光标热点（2026-12-09，id 569-571）----
STDMETHODIMP OpAutomation::GetAveRGB(LONG x1, LONG y1, LONG x2, LONG y2, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    long ok = 0;
    obj.GetAveRGB(x1, y1, x2, y2, s, &ok);
    return CopyOutBstr(retstr, ok == 1 ? s : wstring());
}

STDMETHODIMP OpAutomation::GetAveHSV(LONG x1, LONG y1, LONG x2, LONG y2, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    long ok = 0;
    obj.GetAveHSV(x1, y1, x2, y2, s, &ok);
    return CopyOutBstr(retstr, ok == 1 ? s : wstring());
}

STDMETHODIMP OpAutomation::GetCursorSpot(BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    long ok = 0;
    obj.GetCursorSpot(s, &ok);
    return CopyOutBstr(retstr, ok == 1 ? s : wstring());
}

// ===== FindStrWithFont：按字体渲染字形找字（2026-12-09，id 572-573）=====
STDMETHODIMP OpAutomation::FindStrWithFont(LONG x1, LONG y1, LONG x2, LONG y2, BSTR text, BSTR font_name, LONG size,
                                           BSTR color, DOUBLE sim, BSTR *retstr) {
    return FindStrWithFontEx(x1, y1, x2, y2, text, font_name, size, 400, 0, 1, color, sim, retstr);
}

STDMETHODIMP OpAutomation::FindStrWithFontEx(LONG x1, LONG y1, LONG x2, LONG y2, BSTR text, BSTR font_name, LONG size,
                                             LONG weight, LONG italic, LONG size_tolerance, BSTR color, DOUBLE sim,
                                             BSTR *retstr) {
    long x = -1;
    long y = -1;
    long rc = -1;
    wstring xs;
    obj.FindStrWithFontEx(x1, y1, x2, y2, text, font_name, size, weight, italic, size_tolerance, color, sim, &x, &y,
                          &rc, xs);
    // 输出与本机 C API 的 OpFindStrWithFont 同构（便于两种调用方共用解析代码）。
    wstring j = L"{\"found\":";
    j += (rc >= 0 ? L"true" : L"false");
    j += L",\"ret\":";
    j += std::to_wstring(rc);
    j += L",\"x\":";
    j += std::to_wstring(x);
    j += L",\"y\":";
    j += std::to_wstring(y);
    j += L",\"xs\":\"";
    j += xs;
    j += L"\"}";
    return CopyOutBstr(retstr, j);
}

// ===== 颜色转换 / 坐标过滤 / 哈希增强（2026-11-22，id 507-518）=====
STDMETHODIMP OpAutomation::ExcludePos(BSTR all_pos, LONG type, BSTR exclude_rects, BSTR *retstr, LONG *ret) {
    wstring s;
    obj.ExcludePos(all_pos, type, exclude_rects, s, ret);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::GetDenseRect(BSTR all_pos, LONG type, LONG width, LONG height, BSTR *retstr, LONG *ret) {
    wstring s;
    obj.GetDenseRect(all_pos, type, width, height, s, ret);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::Hex2RGB(BSTR color, LONG *r, LONG *g, LONG *b, LONG *ret) {
    obj.Hex2RGB(color, r, g, b, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::Hex2ARGB(BSTR color, LONG *a, LONG *r, LONG *g, LONG *b, LONG *ret) {
    obj.Hex2ARGB(color, a, r, g, b, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::ARGB2Hex(LONG a, LONG r, LONG g, LONG b, BSTR *retstr) {
    wstring s;
    obj.ARGB2Hex(a, r, g, b, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::RGB2HSV(LONG r, LONG g, LONG b, DOUBLE *h, DOUBLE *s, DOUBLE *v, LONG *ret) {
    obj.RGB2HSV(r, g, b, h, s, v, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::Hex2HSV(BSTR color, DOUBLE *h, DOUBLE *s, DOUBLE *v, LONG *ret) {
    obj.Hex2HSV(color, h, s, v, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::GetColorHex(LONG r, LONG g, LONG b, BSTR *retstr) {
    wstring s;
    obj.GetColorHex(r, g, b, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::Sha256(BSTR text, BSTR *retstr) {
    wstring s;
    obj.Sha256(text, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::HmacSha256(BSTR key, BSTR text, BSTR *retstr) {
    wstring s;
    obj.HmacSha256(key, text, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::GenerateRandomBytes(LONG length, BSTR *retstr) {
    wstring s;
    obj.GenerateRandomBytes(length, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::GenerateGuid(BSTR *retstr) {
    wstring s;
    obj.GenerateGuid(s);
    return CopyOutBstr(retstr, s);
}

// ===== 加密补全 / 注册表 / 全局热键 / YOLO 模型平台（2026-11-23，id 519-541）=====
STDMETHODIMP OpAutomation::AesEncrypt(BSTR text, BSTR password, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.AesEncrypt(text, password, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::AesDecrypt(BSTR base64, BSTR password, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.AesDecrypt(base64, password, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::Pbkdf2Sha256(BSTR password, BSTR salt, LONG iterations, LONG length, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.Pbkdf2Sha256(password, salt, iterations, length, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::Md5File(BSTR file_name, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.Md5File(file_name, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::Sha1File(BSTR file_name, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.Sha1File(file_name, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::Sha256File(BSTR file_name, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.Sha256File(file_name, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::RsaEncrypt(BSTR text, BSTR public_key_pem, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.RsaEncrypt(text, public_key_pem, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::RsaDecrypt(BSTR base64, BSTR private_key_pem, BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.RsaDecrypt(base64, private_key_pem, s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::RegistryReadString(BSTR path, BSTR name, BSTR *retstr, LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    obj.RegistryReadString(path, name, s, ret);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::RegistryWriteString(BSTR path, BSTR name, BSTR value, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.RegistryWriteString(path, name, value, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::RegistryReadDword(BSTR path, BSTR name, LONG *value, LONG *ret) {
    if (!value || !ret)
        return E_POINTER;
    *value = 0;
    *ret = 0;
    obj.RegistryReadDword(path, name, value, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::RegistryWriteDword(BSTR path, BSTR name, LONG value, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.RegistryWriteDword(path, name, value, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::HotkeyRegister(LONG id, LONG modifiers, LONG vk, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.HotkeyRegister(id, modifiers, vk, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::HotkeyUnregister(LONG id, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.HotkeyUnregister(id, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::HotkeyPoll(LONG timeout_ms, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.HotkeyPoll(timeout_ms, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::HotkeyUnregisterAll(LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.HotkeyUnregisterAll(ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::YoloLoadModel(BSTR name, BSTR path, BSTR argv, BSTR *retstr, LONG *ret) {
    if (!retstr || !ret)
        return E_POINTER;
    *ret = 0;
    wstring s;
    obj.YoloLoadModel(name, path, argv, s, ret);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::YoloUseModel(BSTR name, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.YoloUseModel(name, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::YoloReleaseModel(BSTR name, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.YoloReleaseModel(name, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::YoloListModels(BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.YoloListModels(s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::YoloListDevices(BSTR *retstr) {
    if (!retstr)
        return E_POINTER;
    wstring s;
    obj.YoloListDevices(s);
    return CopyOutBstr(retstr, s);
}

STDMETHODIMP OpAutomation::YoloEncryptModel(BSTR src_path, BSTR dst_path, BSTR password, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.YoloEncryptModel(src_path, dst_path, password, ret);
    return S_OK;
}

STDMETHODIMP OpAutomation::YoloDecryptModel(BSTR src_path, BSTR dst_path, BSTR password, LONG *ret) {
    if (!ret)
        return E_POINTER;
    obj.YoloDecryptModel(src_path, dst_path, password, ret);
    return S_OK;
}
