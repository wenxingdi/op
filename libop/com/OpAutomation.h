// OpAutomation.h: OpAutomation 的声明

#pragma once
#include "resource.h" // 主符号

#include <atlbase.h>
#include <atlcom.h>
#include <atlctl.h>

#undef FindWindow
#undef FindWindowEx
#undef SetWindowText
// 文件模块方法名与 Win32 宏冲突（op_i.h 中的 IOpAutomation::CopyFile 等会被
// 改写为 CopyFileW 导致纯虚未实现，C2259），此处局部取消映射
#undef CopyFile
#undef MoveFile
#undef DeleteFile
// DrawText 宏（UNICODE 下映射 DrawTextW）同理
#undef DrawText
// DrawTextEx 宏（wingdi.h 映射 DrawTextExW）同理；必须在 #include "op_i.h" 之前解除，
// 否则 IOpAutomation::DrawTextEx 被改写成 DrawTextExW，与本文件 STDMETHOD(DrawTextEx) 失配 → C2259
#undef DrawTextEx
#include "op_i.h"
// #include "Types.h"
// #include "WindowService.h"
// #include "BKbase.h"
// #include "ImageSearchService.h"
#include "../../include/libop.h"
#if defined(_WIN32_WCE) && !defined(_CE_DCOM) && !defined(_CE_ALLOW_SINGLE_THREADED_OBJECTS_IN_MTA)
#error                                                                                                                 \
    "Windows CE 平台(如不提供完全 DCOM 支持的 Windows Mobile 平台)上无法正确支持单线程 COM 对象。定义 _CE_ALLOW_SINGLE_THREADED_OBJECTS_IN_MTA 可强制 ATL 支持创建单线程 COM 对象实现并允许使用其单线程 COM 对象实现。rgs 文件中的线程模型已被设置为“Free”，原因是该模型是非 DCOM Windows CE 平台支持的唯一线程模型。"
#endif

using namespace ATL;

// OpAutomation

class ATL_NO_VTABLE OpAutomation
    : public CComObjectRootEx<CComSingleThreadModel>,
      public CComCoClass<OpAutomation, &CLSID_OpAutomation>,
      public IDispatchImpl<IOpAutomation, &IID_IOpAutomation, &LIBID_opLib, /*wMajor =*/1, /*wMinor =*/0> {
  public:
    OpAutomation();

    DECLARE_REGISTRY_RESOURCEID(IDR_OPAUTOMATION)

    BEGIN_COM_MAP(OpAutomation)
    COM_INTERFACE_ENTRY(IOpAutomation)
    COM_INTERFACE_ENTRY(IDispatch)
    END_COM_MAP()

    DECLARE_PROTECT_FINAL_CONSTRUCT()

    HRESULT FinalConstruct() {
        return S_OK;
    }

    void FinalRelease() {
    }

    // 集中异常防护：覆盖全部经 IDispatch 分发的方法，防止 C++ 异常逃逸 COM 边界导致宿主崩溃
    STDMETHOD(Invoke)(DISPID dispIdMember, REFIID riid, LCID lcid, WORD wFlags,
                      DISPPARAMS *pDispParams, VARIANT *pVarResult,
                      EXCEPINFO *pExcepInfo, UINT *puArgErr) override;

  private:
    op::Op obj;

  public:
    //---------------基本设置/属性-------------------

    // 1.版本号Version
    STDMETHOD(Ver)(BSTR *ret);
    // 设置目录
    STDMETHOD(SetPath)(BSTR path, LONG *ret);
    // 获取目录
    STDMETHOD(GetPath)(BSTR *path);
    // 获取插件目录
    STDMETHOD(GetBasePath)(BSTR *path);
    //
    STDMETHOD(GetID)(LONG *ret);
    //
    STDMETHOD(GetLastError)(LONG *ret);
    // 设置是否弹出错误信息,默认是打开 0为关闭，1为显示为信息框，2为保存到文件
    STDMETHOD(SetShowErrorMsg)(LONG show_type, LONG *ret);

    // sleep
    STDMETHOD(Sleep)(LONG millseconds, LONG *ret);
    // Process
    // inject dll
    STDMETHOD(InjectDll)(BSTR process_name, BSTR dll_name, LONG *ret);
    // 设置是否开启或者关闭插件内部的图片缓存机制
    STDMETHOD(EnablePicCache)(LONG enable, LONG *ret);
    STDMETHOD(ClearPicCache)(LONG *ret);
    STDMETHOD(SetPicCacheMax)(LONG max_count, LONG *ret);
    STDMETHOD(SetAStarMap)(BSTR bitmap_file, LONG scale, LONG offset_x, LONG offset_y, LONG *ret);
    STDMETHOD(SetAStarMapData)(LONG width, LONG height, SAFEARRAY *data, LONG scale, LONG offset_x, LONG offset_y, LONG *ret);
    STDMETHOD(AStarFindPathBM)(LONG beginX, LONG beginY, LONG endX, LONG endY, BSTR *path);
    STDMETHOD(AStarFindPathWay)(BSTR points, BSTR *path);
    STDMETHOD(SmoothPathByLOS)(BSTR path, BSTR *retstr);
    STDMETHOD(SimplifyPath)(BSTR path, DOUBLE epsilon, BSTR *retstr);
    STDMETHOD(IsLineBlocked)(LONG x1, LONG y1, LONG x2, LONG y2, LONG *ret);
    STDMETHOD(FindNearestPathPoint)(BSTR path, LONG x, LONG y, VARIANT *index, VARIANT *nx, VARIANT *ny, LONG *ret);
    STDMETHOD(PointInPolygon)(BSTR point, BSTR polygon, LONG *ret);
    // 取上次操作的图色区域，保存为file(24位位图)
    STDMETHOD(CapturePre)(BSTR file_name, LONG *ret);
    // 设置屏幕数据模式，0:从上到下(默认),1:从下到上
    STDMETHOD(SetScreenDataMode)(LONG mode, LONG *ret);
    //---------------------algorithm-------------------------------
    // A星算法
    STDMETHOD(AStarFindPath)
    (LONG mapWidth, LONG mapHeight, BSTR disable_points, LONG beginX, LONG beginY, LONG endX, LONG endY, BSTR *path);
    // 根据部分Ex接口的返回值，然后在所有坐标里找出距离指定坐标最近的那个坐标.
    STDMETHOD(FindNearestPos)(BSTR all_pos, LONG type, LONG x, LONG y, BSTR *retstr);
    //--------------------windows api------------------------------
    // 根据指定条件,枚举系统中符合条件的窗口
    STDMETHOD(EnumWindow)(LONGLONG parent, BSTR title, BSTR class_name, LONG filter, BSTR *retstr);
    // 根据指定进程以及其它条件,枚举系统中符合条件的窗口
    STDMETHOD(EnumWindowByProcess)(BSTR process_name, BSTR title, BSTR class_name, LONG filter, BSTR *retstring);
    // 根据指定进程名,枚举系统中符合条件的进程PID
    STDMETHOD(EnumProcess)(BSTR name, BSTR *retstring);
    // 把窗口坐标转换为屏幕坐标
    STDMETHOD(ClientToScreen)(LONGLONG hwnd, VARIANT *x, VARIANT *y, LONG *bret);
    // 查找符合类名或者标题名的顶层可见窗口
    STDMETHOD(FindWindow)(BSTR class_name, BSTR title, LONGLONG *rethwnd);
    // 根据指定的进程名字，来查找可见窗口
    STDMETHOD(FindWindowByProcess)(BSTR process_name, BSTR class_name, BSTR title, LONGLONG *rethwnd);
    // 根据指定的进程Id，来查找可见窗口
    STDMETHOD(FindWindowByProcessId)(LONG process_id, BSTR class_name, BSTR title, LONGLONG *rethwnd);
    // 查找符合类名或者标题名的顶层可见窗口,如果指定了parent,则在parent的第一层子窗口中查找
    STDMETHOD(FindWindowEx)(LONGLONG parent, BSTR class_name, BSTR title, LONGLONG *rethwnd);
    // 获取窗口客户区域在屏幕上的位置
    STDMETHOD(GetClientRect)(LONGLONG hwnd, VARIANT *x1, VARIANT *y1, VARIANT *x2, VARIANT *y2, LONG *nret);
    // 获取窗口客户区域的宽度和高度
    STDMETHOD(GetClientSize)(LONGLONG hwnd, VARIANT *width, VARIANT *height, LONG *nret);
    // 获取顶层活动窗口中具有输入焦点的窗口句柄
    STDMETHOD(GetForegroundFocus)(LONGLONG *rethwnd);
    // 获取顶层活动窗口,可以获取到按键自带插件无法获取到的句柄
    STDMETHOD(GetForegroundWindow)(LONGLONG *rethwnd);
    // 获取鼠标指向的可见窗口句柄
    STDMETHOD(GetMousePointWindow)(LONGLONG *rethwnd);
    // 获取给定坐标的可见窗口句柄
    STDMETHOD(GetPointWindow)(LONG x, LONG y, LONGLONG *rethwnd);
    // 根据指定的pid获取进程详细信息
    STDMETHOD(GetProcessInfo)(LONG pid, BSTR *retstring);
    STDMETHOD(VncFindAddr)(LONGLONG hwnd, LONG pid, BSTR ports, LONG prefer, VARIANT_BOOL *retbool,
                           BSTR *retstring);
    STDMETHOD(EnumVm)(LONG with_config, BSTR *retstring);
    // 获取特殊窗口
    STDMETHOD(GetSpecialWindow)(LONG flag, LONGLONG *rethwnd);
    // 获取给定窗口相关的窗口句柄
    STDMETHOD(GetWindow)(LONGLONG hwnd, LONG flag, LONGLONG *nret);
    // 获取窗口的类名
    STDMETHOD(GetWindowClass)(LONGLONG hwnd, BSTR *retstring);
    // 获取指定窗口所在的进程ID
    STDMETHOD(GetWindowProcessId)(LONGLONG hwnd, LONG *nretpid);
    // 获取指定窗口所在的进程的exe文件全路径
    STDMETHOD(GetWindowProcessPath)(LONGLONG hwnd, BSTR *retstring);
    // 获取窗口在屏幕上的位置
    STDMETHOD(GetWindowRect)(LONGLONG hwnd, VARIANT *x1, VARIANT *y1, VARIANT *x2, VARIANT *y2, LONG *nret);
    // 获取指定窗口的一些属性
    STDMETHOD(GetWindowState)(LONGLONG hwnd, LONG flag, LONG *rethwnd);
    // 获取窗口的标题
    STDMETHOD(GetWindowTitle)(LONGLONG hwnd, BSTR *rettitle);
    // 移动指定窗口到指定位置
    STDMETHOD(MoveWindow)(LONGLONG hwnd, LONG x, LONG y, LONG *nret);
    // 把屏幕坐标转换为窗口坐标
    STDMETHOD(ScreenToClient)(LONGLONG hwnd, VARIANT *x, VARIANT *y, LONG *nret);
    // 向指定窗口发送粘贴命令
    STDMETHOD(SendPaste)(LONGLONG hwnd, LONG *nret);
    // 设置窗口客户区域的宽度和高度
    STDMETHOD(SetClientSize)(LONGLONG hwnd, LONG width, LONG hight, LONG *nret);
    // 设置窗口的状态
    STDMETHOD(SetWindowState)(LONGLONG hwnd, LONG flag, LONG *nret);
    // 设置窗口的大小
    STDMETHOD(SetWindowSize)(LONGLONG hwnd, LONG width, LONG height, LONG *nret);
    // 设置窗口的标题
    STDMETHOD(SetWindowText)(LONGLONG hwnd, BSTR title, LONG *nret);
    // 设置窗口的透明度
    STDMETHOD(SetWindowTransparent)(LONGLONG hwnd, LONG trans, LONG *nret);
    // 向指定窗口发送文本数据
    STDMETHOD(SendString)(LONGLONG hwnd, BSTR str, LONG *ret);
    // 向指定窗口发送文本数据-输入法
    STDMETHOD(SendStringIme)(LONGLONG hwnd, BSTR str, LONG *ret);
    // 运行可执行文件,可指定模式
    STDMETHOD(RunApp)(BSTR cmdline, LONG mode, ULONG *pid, LONG *ret);
    // 按指定布局批量排列多个窗口。hwnds 格式例如 "123|456|789"。
    STDMETHOD(LayoutWindows)
    (BSTR hwnds, LONG layout_type, LONG columns, LONG start_x, LONG start_y, LONG gap_x, LONG gap_y, LONG size_mode,
     LONG window_width, LONG window_height, LONG anchor_mode, LONG *ret);
    // 运行可执行文件，可指定显示模式
    STDMETHOD(WinExec)(BSTR cmdline, LONG cmdshow, LONG *ret);

    // 运行命令行并返回结果
    STDMETHOD(GetCmdStr)(BSTR cmd, LONG millseconds, BSTR *retstr);
    // 设置剪贴板数据
    STDMETHOD(SetClipboard)(BSTR str, LONG *ret);
    // 获取剪贴板数据
    STDMETHOD(GetClipboard)(BSTR *ret);
    // 延时指定的毫秒,过程中不阻塞UI操作
    STDMETHOD(Delay)(LONG mis, LONG *ret);
    // 延时指定范围内随机毫秒,过程中不阻塞UI操作
    STDMETHOD(Delays)(LONG mis_min, LONG mis_max, LONG *ret);
    //--------------------system misc------------------
    // 获取屏幕宽度(像素)
    STDMETHOD(GetScreenWidth)(LONG *ret);
    // 获取屏幕高度(像素)
    STDMETHOD(GetScreenHeight)(LONG *ret);
    // 获取屏幕色深(位/像素)
    STDMETHOD(GetScreenDepth)(LONG *ret);
    // 获取系统 DPI 缩放值(96=100%)
    STDMETHOD(GetDPI)(LONG *ret);
    // 获取当前系统时间, 格式 "yyyy-MM-dd HH:mm:ss"
    STDMETHOD(GetTime)(BSTR *ret);
    // 蜂鸣器发声
    STDMETHOD(Beep)(LONG freq, LONG dur, LONG *ret);
    // 获取 [min, max] 区间内随机整数(闭区间)
    STDMETHOD(GetRandomNumber)(LONG min, LONG max, LONG *ret);
    // 获取 [min, max] 区间内随机浮点数
    STDMETHOD(GetRandomDouble)(DOUBLE min, DOUBLE max, DOUBLE *ret);
    // 概率判定: 以 1/p 的概率返回1, 否则返回0
    STDMETHOD(GaiLu)(LONG p, LONG *ret);
    // 获取本机机器码(注册表 MachineGuid)
    STDMETHOD(GetMachineCode)(BSTR *ret);
    // 检测当前进程是否以管理员权限运行
    STDMETHOD(IsElevated)(LONG *ret);
    // 锁定/解锁窗口位置(守护线程 50ms 轮询回弹)
    STDMETHOD(LockWindowPosition)(LONGLONG hwnd, LONG enable, LONG *ret);
    // 锁定/解锁窗口尺寸
    STDMETHOD(LockWindowSize)(LONGLONG hwnd, LONG enable, LONG *ret);
    // 禁止/恢复窗口最大最小化按钮(恢复时还原原始样式)
    STDMETHOD(DisableMinMax)(LONGLONG hwnd, LONG enable, LONG *ret);
    // 设置指定窗口的输入法开关
    STDMETHOD(SetIme)(LONGLONG hwnd, LONG enable, LONG *ret);
    // 获取绑定窗口当前帧率(采样约 1 秒;未绑定/后端无帧返回 0)
    STDMETHOD(GetFPS)(LONG *ret);
    // 卡屏检测:区域连续 check_times 次截图(间隔 interval_ms)帧哈希全同=卡死返回 1,有变化/失败返回 0
    STDMETHOD(IsDisplayDead)(LONG x1, LONG y1, LONG x2, LONG y2, LONG check_times, LONG interval_ms, LONG *ret);
    // 绑定降载:每次截图成功后强制延时 rate 毫秒(0-100)
    STDMETHOD(DownCpu)(LONG type, LONG rate, LONG *ret);
    //--------------------Background -----------------------
    // 兼容旧接口的单句柄绑定。显示和输入都使用同一个 hwnd。
    STDMETHOD(BindWindow)(LONGLONG hwnd, BSTR display, BSTR mouse, BSTR keypad, LONG mode, LONG *ret);
    // 扩展绑定接口。显示截图使用 display_hwnd，鼠标和键盘输入使用 input_hwnd。
    STDMETHOD(BindWindowEx)
    (LONGLONG display_hwnd, LONGLONG input_hwnd, BSTR display, BSTR mouse, BSTR keypad, LONG mode, LONG *ret);
    //
    STDMETHOD(UnBindWindow)(LONG *ret);
    // 临时锁定目标窗口的外部输入。只对 dx 鼠标、dx 键盘有效。
    STDMETHOD(LockInput)(LONG lock, LONG *ret);
    // 设置 dx 输入通道开关（1=DirectInput 2=RawInput 4=窗口消息，attr=0 时 value 为完整掩码）。
    STDMETHOD(SetDxAttr)(LONG attr, LONG value, LONG *ret);
    // 获取当前的 dx 输入通道开关掩码。
    STDMETHOD(GetDxAttr)(LONG *ret);
    // 获取当前对象已经绑定的窗口句柄. 无绑定返回0
    STDMETHOD(GetBindWindow)(LONGLONG *ret);
    // 判定当前对象是否已绑定窗口.
    STDMETHOD(IsBind)(LONG *ret);
    STDMETHOD(GetDisplayMethod)(BSTR *retstr);
    //--------------------mouse & keyboard------------------
    // 获取鼠标位置.
    STDMETHOD(GetCursorPos)(VARIANT *x, VARIANT *y, LONG *ret);
    // 获取当前鼠标形状: visible,hash,width,height,hotX,hotY.
    STDMETHOD(GetCursorShape)(BSTR *ret);
    // 当前鼠标光标图像: 32bpp BMP 的 Base64(top-down BGRA 含 alpha);失败空串
    STDMETHOD(GetCursorImage)(BSTR *retstr);
    // 鼠标相对于上次的位置移动rx,ry.
    STDMETHOD(MoveR)(LONG x, LONG y, LONG *ret);
    // 把鼠标移动到目的点(x,y)
    STDMETHOD(MoveTo)(LONG x, LONG y, LONG *ret);
    // 把鼠标移动到目的范围内的任意一点
    STDMETHOD(MoveToEx)(LONG x, LONG y, LONG w, LONG h, BSTR *ret);
    // 按模拟轨迹移动到指定点
    STDMETHOD(MoveToSmooth)(LONG x, LONG y, LONG duration, LONG *ret);
    // 在目标范围内随机取点，并按模拟轨迹移动过去
    STDMETHOD(MoveToExSmooth)(LONG x, LONG y, LONG w, LONG h, LONG duration, BSTR *ret);
    // 按 x,y|x,y 格式提供的路径移动
    STDMETHOD(MovePath)(BSTR path, LONG duration, LONG *ret);
    // 按 x,y|x,y 格式提供的路径拖拽
    STDMETHOD(DragPath)(BSTR path, LONG duration, LONG *ret);
    // 设置模拟轨迹参数，只影响 Smooth 和 Path 系列鼠标移动
    STDMETHOD(SetMouseTrajectory)(LONG mode, LONG min_duration, LONG max_duration, LONG jitter, LONG start_delay,
                                  LONG end_delay, LONG *ret);
    // 按下鼠标左键
    STDMETHOD(LeftClick)(LONG *ret);
    // 双击鼠标左键
    STDMETHOD(LeftDoubleClick)(LONG *ret);
    // 按住鼠标左键
    STDMETHOD(LeftDown)(LONG *ret);
    // 弹起鼠标左键
    STDMETHOD(LeftUp)(LONG *ret);
    // 按下鼠标中键
    STDMETHOD(MiddleClick)(LONG *ret);
    // 双击鼠标中键
    STDMETHOD(MiddleDoubleClick)(LONG *ret);
    // 按住鼠标中键
    STDMETHOD(MiddleDown)(LONG *ret);
    // 弹起鼠标中键
    STDMETHOD(MiddleUp)(LONG *ret);
    // 按下鼠标右键
    STDMETHOD(RightClick)(LONG *ret);
    // 双击鼠标右键
    STDMETHOD(RightDoubleClick)(LONG *ret);
    // 按住鼠标右键
    STDMETHOD(RightDown)(LONG *ret);
    // 弹起鼠标右键
    STDMETHOD(RightUp)(LONG *ret);
    STDMETHOD(XButton1Click)(LONG *ret);
    STDMETHOD(XButton1DoubleClick)(LONG *ret);
    STDMETHOD(XButton1Down)(LONG *ret);
    STDMETHOD(XButton1Up)(LONG *ret);
    STDMETHOD(XButton2Click)(LONG *ret);
    STDMETHOD(XButton2DoubleClick)(LONG *ret);
    STDMETHOD(XButton2Down)(LONG *ret);
    STDMETHOD(XButton2Up)(LONG *ret);
    // 滚轮向下滚
    STDMETHOD(WheelDown)(LONG *ret);
    // 滚轮向上滚
    STDMETHOD(WheelUp)(LONG *ret);
    STDMETHOD(Wheel)(LONG delta, LONG *ret);
    STDMETHOD(HWheel)(LONG delta, LONG *ret);
    // 设置鼠标单击或者双击时,鼠标按下和弹起的时间间隔
    STDMETHOD(SetMouseDelay)(BSTR type, LONG delay, LONG *ret);
    // 获取指定的按键状态.(前台信息,不是后台)
    STDMETHOD(GetKeyState)(LONG vk_code, LONG *ret);
    // 按住指定的虚拟键码
    STDMETHOD(KeyDown)(LONG vk_code, LONG *ret);
    // 按住指定的虚拟键码
    STDMETHOD(KeyDownChar)(BSTR vk_code, LONG *ret);
    // 弹起来虚拟键vk_code
    STDMETHOD(KeyUp)(LONG vk_code, LONG *ret);
    // 弹起来虚拟键vk_code
    STDMETHOD(KeyUpChar)(BSTR vk_code, LONG *ret);
    // 等待指定的按键按下 (前台,不是后台)
    STDMETHOD(WaitKey)(LONG vk_code, LONG time_out, LONG *ret);
    // 发送字符串由 SendString / SendStringIme 提供
    // 弹起来虚拟键vk_code
    STDMETHOD(KeyPress)(LONG vk_code, LONG *ret);
    STDMETHOD(KeyPressChar)(BSTR vk_code, LONG *ret);
    // 设置按键时,键盘按下和弹起的时间间隔
    STDMETHOD(SetKeypadDelay)(BSTR type, LONG delay, LONG *ret);
    // 根据指定的字符串序列，依次按顺序按下其中的字符
    STDMETHOD(KeyPressStr)(BSTR key_str, LONG delay, LONG *ret);
    //--------------------image and color-----------------------
    // 抓取指定区域(x1, y1, x2, y2)的图像, 保存为file
    STDMETHOD(Capture)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR file_name, LONG *ret);
    // 比较指定坐标点(x,y)的颜色
    STDMETHOD(CmpColor)(LONG x, LONG y, BSTR color, DOUBLE sim, LONG *ret);
    // 查找指定区域内的颜色
    STDMETHOD(FindColor)
    (LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, LONG dir, VARIANT *x, VARIANT *y, LONG *ret);
    // 查找指定区域内的所有颜色
    STDMETHOD(FindColorEx)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, LONG dir, BSTR *retstr);
    // 查找指定区域内的颜色数量
    STDMETHOD(GetColorNum)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, LONG *ret);
    // 根据指定的多点查找颜色坐标
    STDMETHOD(FindMultiColor)
    (LONG x1, LONG y1, LONG x2, LONG y2, BSTR first_color, BSTR offset_color, DOUBLE sim, LONG dir, VARIANT *x,
     VARIANT *y, LONG *ret);
    // 根据指定的多点查找所有颜色坐标
    STDMETHOD(FindMultiColorEx)
    (LONG x1, LONG y1, LONG x2, LONG y2, BSTR first_color, BSTR offset_color, DOUBLE sim, LONG dir, BSTR *retstr);
    // 查找指定区域内的图片
    STDMETHOD(FindPic)
    (LONG x1, LONG y1, LONG x2, LONG y2, BSTR files, BSTR delta_color, DOUBLE sim, LONG dir, VARIANT *x, VARIANT *y,
     LONG *ret);
    // 查找多个图片
    STDMETHOD(FindPicEx)
    (LONG x1, LONG y1, LONG x2, LONG y2, BSTR files, BSTR delta_color, DOUBLE sim, LONG dir, BSTR *retstr);
    // 这个函数可以查找多个图片, 并且返回所有找到的图像的坐标.此函数同FindPicEx.只是返回值不同.(file1,x,y|file2,x,y|...)
    STDMETHOD(FindPicExS)
    (LONG x1, LONG y1, LONG x2, LONG y2, BSTR files, BSTR delta_color, DOUBLE sim, LONG dir, BSTR *retstr);
    // 查找指定区域内的颜色块,颜色格式"RRGGBB-DRDGDB",注意,和按键的颜色格式相反
    STDMETHOD(FindColorBlock)
    (LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, LONG count, LONG height, LONG width, VARIANT *x,
     VARIANT *y, LONG *ret);
    // 查找指定区域内的所有颜色块, 颜色格式"RRGGBB-DRDGDB", 注意, 和按键的颜色格式相反
    STDMETHOD(FindColorBlockEx)
    (LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, LONG count, LONG height, LONG width, BSTR *ret);
    // 获取(x,y)的颜色
    STDMETHOD(GetColor)(LONG x, LONG y, BSTR *ret);
    // 设置图像输入方式，默认窗口截图
    STDMETHOD(SetDisplayInput)(BSTR mode, LONG *ret);
    STDMETHOD(LoadPic)(BSTR pic_name, LONG *ret);
    STDMETHOD(FreePic)(BSTR pic_name, LONG *ret);
    STDMETHOD(LoadMemPic)(BSTR pic_name, long long data, LONG size, LONG *ret);
    STDMETHOD(GetPicSize)(BSTR pic_name, VARIANT *width, VARIANT *height, LONG *ret);
    // 获取指定区域的图像,用二进制数据的方式返回
    STDMETHOD(GetScreenData)(LONG x1, LONG y1, LONG x2, LONG y2, LONGLONG *ret);
    // Get a 24-bit bitmap payload for the specified region.
    STDMETHOD(GetScreenDataBmp)(LONG x1, LONG y1, LONG x2, LONG y2, VARIANT *data, VARIANT *size, LONG *ret);
    // Get current screen frame info.
    STDMETHOD(GetScreenFrameInfo)(LONG *frame_id, LONG *time);
    // 根据通配符获取文件集合. 方便用于FindPic和FindPicEx
    STDMETHOD(MatchPicName)(BSTR pic_name, BSTR *ret);
    //----------------------ocr-------------------------
    // 设置字库文件
    STDMETHOD(SetDict)(LONG idx, BSTR file_name, LONG *ret);
    STDMETHOD(EnableShareDict)(BSTR name, LONG *ret);
    // 窗口假激活（dx.public.fake.window.min 等价）。mode 0=关 1=开，会话级。
    STDMETHOD(SetFakeActive)(LONG mode, LONG *ret);
    STDMETHOD(GetFakeActive)(LONG *ret);
    STDMETHOD(GetDict)(LONG idx, LONG font_index, BSTR *ret_str);
    // 设置内存字库文件
    STDMETHOD(SetMemDict)(LONG idx, SAFEARRAY *data, LONG *ret);
    // 使用哪个字库文件进行识别
    STDMETHOD(UseDict)(LONG idx, LONG *ret);
    // 给指定的字库中添加一条字库信息
    STDMETHOD(AddDict)(LONG idx, BSTR dict_info, LONG *ret);
    STDMETHOD(RemoveDict)(LONG idx, BSTR dict_info, LONG *ret);
    STDMETHOD(SaveDict)(LONG idx, BSTR file_name, LONG *ret);
    // 清空指定的字库
    STDMETHOD(ClearDict)(LONG idx, LONG *ret);
    // 获取指定的字库中的字符数量
    STDMETHOD(GetDictCount)(LONG idx, LONG *ret);
    // 获取当前使用的字库序号
    STDMETHOD(GetNowDict)(LONG *ret);
    // 根据指定的范围,以及指定的颜色描述，提取点阵信息，类似于大漠工具里的单独提取
    STDMETHOD(FetchWord)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, BSTR word, BSTR *ret_str);
    STDMETHOD(FetchWordEx)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR word, BSTR *ret_str);
    STDMETHOD(ExtractWordRects)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, LONG min_word_h,
                                BSTR *ret_str);
    STDMETHOD(ExtractWordRectsEx)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, LONG min_word_w,
                                  LONG min_word_h, LONG padding, BSTR *ret_str);
    STDMETHOD(FetchWords)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR words, LONG min_word_h,
                          BSTR *ret_str);
    STDMETHOD(FetchWordsEx)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR words, LONG min_word_w,
                            LONG min_word_h, LONG padding, BSTR *ret_str);
    STDMETHOD(FetchWordsByRects)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR words, BSTR rects,
                                 BSTR *ret_str);
    STDMETHOD(GetBinaryPreview)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *ret_str,
                                LONG *ret);
    STDMETHOD(GetWordPreview)(BSTR dict_info, BSTR *ret_str, LONG *ret);
    STDMETHOD(CheckWordDict)(BSTR dict_info, BSTR *ret_str, LONG *ret);
    STDMETHOD(NormalizeWordDict)(BSTR dict_info, BSTR *ret_str, LONG *ret);
    STDMETHOD(RenameWordDict)(BSTR dict_info, BSTR words, BSTR *ret_str, LONG *ret);
    STDMETHOD(SetBinaryPreprocess)(LONG mode, LONG isolated_threshold, LONG min_component_area, LONG bridge_gap,
                                   LONG *ret);
    STDMETHOD(GetBinaryPreprocess)(LONG *mode, LONG *isolated_threshold, LONG *min_component_area, LONG *bridge_gap,
                                   LONG *ret);
    // 识别这个范围内所有满足条件的词组，这个识别函数不会用到字库. 只是识别大概形状的位置
    STDMETHOD(GetWordsNoDict)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, BSTR *ret_str);
    // 在使用GetWords进行词组识别以后,可以用此接口进行识别词组数量的计算
    STDMETHOD(GetWordResultCount)(BSTR result, LONG *ret);
    // 在使用GetWords进行词组识别以后,可以用此接口进行识别各个词组的坐标
    STDMETHOD(GetWordResultPos)(BSTR result, LONG index, VARIANT *x, VARIANT *y, LONG *ret);
    // 在使用GetWords进行词组识别以后,可以用此接口进行识别各个词组的内容
    STDMETHOD(GetWordResultStr)(BSTR result, LONG index, BSTR *ret_str);
    // 识别屏幕范围(x1,y1,x2,y2)内符合color_format的字符串,并且相似度为sim,sim取值范围(0.1-1.0),
    STDMETHOD(Ocr)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *ret_str);
    // 回识别到的字符串，以及每个字符的坐标.
    STDMETHOD(OcrEx)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *ret_str);
    // 在屏幕范围(x1,y1,x2,y2)内,查找string(可以是任意个字符串的组合),并返回符合color_format的坐标位置
    STDMETHOD(FindStr)
    (LONG x1, LONG y1, LONG x2, LONG y2, BSTR strs, BSTR color, DOUBLE sim, VARIANT *retx, VARIANT *rety, LONG *ret);
    // 返回符合color_format的所有坐标位置
    STDMETHOD(FindStrEx)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR strs, BSTR color, DOUBLE sim, BSTR *retstr);
    // 识别屏幕范围(x1,y1,x2,y2)内的字符串,使用tesseract库识别
    STDMETHOD(OcrAuto)(LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE sim, BSTR *ret_str);
    // 从文件中识别图片
    STDMETHOD(OcrFromFile)(BSTR file_name, BSTR color_format, DOUBLE sim, BSTR *retstr);
    // 从文件中识别图片,使用tesseract库识别
    STDMETHOD(OcrAutoFromFile)(BSTR file_name, DOUBLE sim, BSTR *retstr);
    // 查找频幕中的直线
    STDMETHOD(FindLine)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *retstr);
    // 查找直线(扩展版): retstr 为"角度,距离", ret 为该直线上的点数(可信度)
    STDMETHOD(FindLineEx)
    (LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *retstr, LONG *ret);
    // 设置 HTTP OCR 引擎地址和参数.
    STDMETHOD(SetOcrEngine)(BSTR path_of_engine, BSTR dll_name, BSTR argv, LONG *ret);
    // OCR 预热:触发引擎懒加载+一次小图推理;1 就绪 0 不可用
    STDMETHOD(OcrWarmup)(LONG *ret);
    STDMETHOD(SetYoloEngine)(BSTR path_of_engine, BSTR dll_name, BSTR argv, LONG *ret);
    STDMETHOD(YoloDetect)(LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE conf, DOUBLE iou, BSTR *retjson, LONG *ret);
    STDMETHOD(YoloDetectFromFile)(BSTR file_name, DOUBLE conf, DOUBLE iou, BSTR *retjson, LONG *ret);

    //-----------------------memory---------------------------------
    // 向某进程写入数据
    STDMETHOD(WriteData)(LONGLONG hwnd, BSTR address, BSTR data, LONG size, LONG *ret);
    // 读取数据
    STDMETHOD(ReadData)(LONGLONG hwnd, BSTR address, LONG size, BSTR *retstr);
    // 类型化读写，和内存地址表达式规则保持一致。
    STDMETHOD(ReadInt)(LONGLONG hwnd, BSTR address, LONG type, LONGLONG *ret);
    STDMETHOD(WriteInt)(LONGLONG hwnd, BSTR address, LONG type, LONGLONG value, LONG *ret);
    STDMETHOD(ReadFloat)(LONGLONG hwnd, BSTR address, DOUBLE *ret);
    STDMETHOD(WriteFloat)(LONGLONG hwnd, BSTR address, DOUBLE value, LONG *ret);
    STDMETHOD(ReadDouble)(LONGLONG hwnd, BSTR address, DOUBLE *ret);
    STDMETHOD(WriteDouble)(LONGLONG hwnd, BSTR address, DOUBLE value, LONG *ret);
    STDMETHOD(ReadString)(LONGLONG hwnd, BSTR address, LONG type, LONG len, BSTR *retstr);
    STDMETHOD(WriteString)(LONGLONG hwnd, BSTR address, LONG type, BSTR value, LONG *ret);
    STDMETHOD(FindData)(LONGLONG hwnd, BSTR addr_range, BSTR string, BSTR *retstr);
    STDMETHOD(FindDataEx)(LONGLONG hwnd, BSTR addr_range, BSTR string, LONG step, LONG count, BSTR *retstr);
    STDMETHOD(GetModuleBaseAddr)(LONGLONG hwnd, BSTR module_name, BSTR *retstr);
    STDMETHOD(GetModuleSize)(LONGLONG hwnd, BSTR module_name, LONG *ret);
    STDMETHOD(GetModuleInfoList)(LONGLONG hwnd, BSTR *retstr);
    STDMETHOD(VirtualProtectEx)(LONGLONG hwnd, BSTR address, LONG size, LONG new_protect, LONG *old_protect, LONG *ret);
    STDMETHOD(VirtualAllocEx)(LONGLONG hwnd, BSTR address, LONG size, LONG alloc_type, LONG protect, BSTR *retstr);
    STDMETHOD(FindColorBlockExS)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, LONG count, LONG height,
                                 LONG width, LONG mode, BSTR *retstr);
    STDMETHOD(FindLineExS)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, LONG min_points, BSTR *retstr,
                           LONG *ret);
    STDMETHOD(AutoOcrLine)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *retstr);
    STDMETHOD(AutoOcrEx)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *retstr, LONG *ret);
    // OcrAutoColor 系：免字库按颜色二值化 OCR 新命名（idl id 380-383）
    STDMETHOD(OcrAutoColor)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *retstr);
    STDMETHOD(OcrAutoColorLine)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *retstr);
    STDMETHOD(OcrAutoColorEx)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *retstr, LONG *ret);
    // P0 结构化 OCR（2026-11-20）：逐字置信度 + 逐字坐标，JSON 输出（idl id 440-441）
    STDMETHOD(OcrEx2)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *retstr);
    STDMETHOD(OcrAutoColorEx2)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, LONG *ret, BSTR *retstr);
    // P1 FindStr 增强（2026-11-21）：多目标结构化查找 + 字符级精确范围（idl id 442-443）
    STDMETHOD(FindStrBatch)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR json_targets, BSTR color, DOUBLE sim,
                            BSTR *retstr, LONG *ret);
    STDMETHOD(FindStrEx2)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR pattern, BSTR color, DOUBLE sim, LONG flags,
                          BSTR *retstr, LONG *ret);
    // P3 OCR 分项耗时自省（2026-11-21，idl id 444）
    STDMETHOD(OcrLastProfile)(BSTR *retstr);
    STDMETHOD(OcrAutoColorFromFile)(BSTR file_name, BSTR color_format, DOUBLE sim, BSTR *retstr);
    // 免字库 OCR 归一入口：color 为空 → 原图直识别；非空 → 按颜色二值化（idl id 384）
    STDMETHOD(AutoOcr)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim, BSTR *retstr);

    // P4 图像句柄注册表（2026-11-21，内存直操作一期地基；idl id 445-453）
    STDMETHOD(LoadImageMem)(LONG_PTR data, LONG width, LONG height, LONG stride, BSTR fmt, BSTR *retstr);
    STDMETHOD(LoadImageBmp)(LONG_PTR data, LONG size, BSTR *retstr);
    STDMETHOD(FreeImage)(BSTR image_handle, LONG *ret);
    STDMETHOD(FreeAllImages)(LONG *ret);
    STDMETHOD(GetImageSize)(BSTR image_handle, LONG *width, LONG *height, LONG *channels, LONG *ret);
    STDMETHOD(GetImageData)(BSTR image_handle, BSTR fmt, LONG_PTR buffer, LONG buffer_size, LONG *ret);
    STDMETHOD(CropImage)(BSTR image_handle, LONG x, LONG y, LONG width, LONG height, BSTR *retstr);
    STDMETHOD(FindStrMem)(BSTR image_handle, BSTR json_targets, DOUBLE sim, BSTR *retstr);
    STDMETHOD(GetImageCount)(LONG *ret);

    // YOLO 增强（2026-11-21，idl id 454）：带过滤/截断的检测
    STDMETHOD(YoloDetectEx2)(LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE conf, DOUBLE iou, BSTR json_options,
                             BSTR *retstr, LONG *ret);
    // 文件版 Ex2（不依赖绑定窗口，便于脚本侧验证过滤逻辑）
    STDMETHOD(YoloDetectFromFileEx2)(BSTR file_name, DOUBLE conf, DOUBLE iou, BSTR json_options, BSTR *retstr,
                                     LONG *ret);

    // 音频音量（2026-11-21，WASAPI 会话级 + 系统级；idl id 456-463）
    STDMETHOD(AudioQueryWindow)(LONG_PTR hwnd, BSTR *retstr);
    STDMETHOD(AudioQueryPid)(LONG pid, BSTR *retstr);
    STDMETHOD(AudioGetPidFromHwnd)(LONG_PTR hwnd, LONG *ret);
    STDMETHOD(AudioSetSessionVolume)(LONG pid, DOUBLE volume, LONG *ret);
    STDMETHOD(AudioSetSessionMute)(LONG pid, LONG muted, LONG *ret);
    STDMETHOD(AudioGetSystemVolume)(BSTR *retstr);
    STDMETHOD(AudioSetSystemVolume)(DOUBLE volume, LONG *ret);
    STDMETHOD(AudioSetSystemMute)(LONG muted, LONG *ret);

    // 内存直操作二期（2026-11-21，idl id 464-477）：识别入口的内存版
    STDMETHOD(OcrFromMemEx2)(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim,
                             BSTR *retstr);
    STDMETHOD(OcrAutoColorFromMemEx2)(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim,
                                      BSTR *retstr, LONG *ret);
    STDMETHOD(FindPicFromMem)(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, BSTR files, BSTR delta_color,
                              DOUBLE sim, LONG dir, LONG *x, LONG *y, LONG *ret);
    STDMETHOD(FindPicExFromMem)(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, BSTR files, BSTR delta_color,
                                DOUBLE sim, LONG dir, BSTR *retstr);
    STDMETHOD(FindColorFromMem)(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim,
                                LONG dir, LONG *x, LONG *y, LONG *ret);
    STDMETHOD(FindColorExFromMem)(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim,
                                  LONG dir, BSTR *retstr);
    STDMETHOD(GetColorFromMem)(BSTR image_handle, LONG x, LONG y, BSTR *retstr);
    STDMETHOD(CmpColorFromMem)(BSTR image_handle, LONG x, LONG y, BSTR color, DOUBLE sim, LONG *ret);
    STDMETHOD(GetColorNumFromMem)(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim,
                                  LONG *ret);
    STDMETHOD(FindMultiColorFromMem)(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, BSTR first_color,
                                     BSTR offset_color, DOUBLE sim, LONG dir, LONG *x, LONG *y, LONG *ret);
    STDMETHOD(FindMultiColorExFromMem)(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, BSTR first_color,
                                       BSTR offset_color, DOUBLE sim, LONG dir, BSTR *retstr);
    STDMETHOD(FindColorBlockExFromMem)(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, DOUBLE sim,
                                       LONG count, LONG height, LONG width, BSTR *retstr);
    STDMETHOD(YoloDetectFromMem)(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE conf, DOUBLE iou,
                                 BSTR *retstr, LONG *ret);
    STDMETHOD(YoloDetectFromMemEx2)(BSTR image_handle, LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE conf, DOUBLE iou,
                                    BSTR json_options, BSTR *retstr, LONG *ret);
    //-----------------------opcv---------------------------------
    STDMETHOD(CvLoadTemplate)(BSTR name, BSTR file_path, LONG *ret);
    STDMETHOD(CvLoadMaskedTemplate)(BSTR name, BSTR template_path, BSTR mask_path, LONG *ret);
    STDMETHOD(CvRemoveTemplate)(BSTR name, LONG *ret);
    STDMETHOD(CvRemoveAllTemplates)(LONG *ret);
    STDMETHOD(CvHasTemplate)(BSTR name, LONG *ret);
    STDMETHOD(CvGetTemplateCount)(LONG *ret);
    STDMETHOD(CvGetAllTemplateNames)(BSTR *retstr);
    STDMETHOD(CvGetOpenCvVersion)(BSTR *retstr);
    STDMETHOD(CvLoadTemplateList)(BSTR template_list, LONG *ret);
    STDMETHOD(CvToGray)(BSTR src_file, BSTR dst_file, LONG *ret);
    STDMETHOD(CvToBinary)(BSTR src_file, BSTR dst_file, LONG *ret);
    STDMETHOD(CvToEdge)(BSTR src_file, BSTR dst_file, LONG *ret);
    STDMETHOD(CvToOutline)(BSTR src_file, BSTR dst_file, LONG *ret);
    STDMETHOD(CvDenoise)(BSTR src_file, BSTR dst_file, LONG *ret);
    STDMETHOD(CvEqualize)(BSTR src_file, BSTR dst_file, LONG *ret);
    STDMETHOD(CvCLAHE)(BSTR src_file, BSTR dst_file, DOUBLE clip_limit, LONG tile_grid_size, LONG *ret);
    STDMETHOD(CvBlur)(BSTR src_file, BSTR dst_file, BSTR mode, LONG kernel_size, LONG *ret);
    STDMETHOD(CvSharpen)(BSTR src_file, BSTR dst_file, DOUBLE strength, LONG *ret);
    STDMETHOD(CvCropValid)(BSTR src_file, BSTR dst_file, LONG *ret);
    STDMETHOD(CvRotate)(BSTR src_file, BSTR dst_file, DOUBLE angle_deg, LONG *ret);
    STDMETHOD(CvFlip)(BSTR src_file, BSTR dst_file, LONG mode, LONG *ret);
    STDMETHOD(CvConnectedComponents)(BSTR src_file, DOUBLE min_area, BSTR *retjson, LONG *ret);
    STDMETHOD(CvFindContours)(BSTR src_file, DOUBLE min_area, BSTR *retjson, LONG *ret);
    STDMETHOD(CvPreprocessPipeline)(BSTR src_file, BSTR dst_file, BSTR pipeline, LONG *ret);
    STDMETHOD(CvCrop)(BSTR src_file, LONG x, LONG y, LONG width, LONG height, BSTR dst_file, LONG *ret);
    STDMETHOD(CvResize)(BSTR src_file, LONG width, LONG height, BSTR dst_file, LONG *ret);
    STDMETHOD(CvThreshold)(BSTR src_file, BSTR dst_file, DOUBLE threshold, DOUBLE max_value, BSTR mode, LONG *ret);
    STDMETHOD(CvInRange)(BSTR src_file, BSTR dst_file, BSTR color_space, BSTR lower, BSTR upper, LONG *ret);
    STDMETHOD(CvMorphology)(BSTR src_file, BSTR dst_file, BSTR mode, LONG kernel_size, LONG iterations, LONG *ret);
    STDMETHOD(CvThin)(BSTR src_file, BSTR dst_file, BSTR mode, LONG *ret);
    STDMETHOD(CvMatchTemplate)
    (LONG x, LONG y, LONG width, LONG height, BSTR template_name, DOUBLE threshold, LONG dir, LONG strip_mode,
     LONG method, LONG color_mode,
     BSTR *retjson, LONG *ret);
    STDMETHOD(CvMatchTemplateScale)
    (LONG x, LONG y, LONG width, LONG height, BSTR template_name, BSTR scales, DOUBLE threshold, LONG method,
     LONG color_mode, BSTR *retjson, LONG *ret);
    STDMETHOD(CvMatchAnyTemplate)
    (LONG x, LONG y, LONG width, LONG height, BSTR template_names, DOUBLE threshold, LONG dir, LONG strip_mode,
     LONG method, LONG color_mode,
     BSTR *retjson, LONG *ret);
    STDMETHOD(CvMatchAllTemplates)
    (LONG x, LONG y, LONG width, LONG height, BSTR template_names, DOUBLE threshold, LONG dir, LONG strip_mode,
     LONG method, LONG color_mode,
     BSTR *retjson, LONG *ret);
    STDMETHOD(CvFeatureMatchTemplate)
    (LONG x, LONG y, LONG width, LONG height, BSTR template_name, DOUBLE threshold, BSTR *retjson, LONG *ret);
    STDMETHOD(CvEdgeMatchTemplate)
    (LONG x, LONG y, LONG width, LONG height, BSTR template_name, DOUBLE threshold, BSTR *retjson, LONG *ret);
    STDMETHOD(CvShapeMatchTemplate)
    (LONG x, LONG y, LONG width, LONG height, BSTR template_name, DOUBLE threshold, BSTR *retjson, LONG *ret);
    STDMETHOD(CvMatchTemplateRot)
    (LONG x, LONG y, LONG width, LONG height, BSTR template_name, BSTR angles, DOUBLE threshold, LONG method,
     LONG color_mode, BSTR *retjson, LONG *ret);
    // ---- P1 新增（2026-10-15，id 385-403）----
    STDMETHOD(FileExists)(BSTR file_name, LONG *ret);
    STDMETHOD(CreateFolder)(BSTR folder_name, LONG *ret);
    STDMETHOD(DeleteFolder)(BSTR folder_name, LONG *ret);
    STDMETHOD(GetFileList)(BSTR folder, BSTR wildcard, BSTR *retstr);
    STDMETHOD(CopyFile)(BSTR src_file, BSTR dst_file, LONG *ret);
    STDMETHOD(MoveFile)(BSTR src_file, BSTR dst_file, LONG *ret);
    STDMETHOD(DeleteFile)(BSTR file_name, LONG *ret);
    STDMETHOD(GetFileSize)(BSTR file_name, LONGLONG *size, LONG *ret);
    STDMETHOD(ReadFileString)(BSTR file_name, BSTR *retstr);
    STDMETHOD(WriteStringToFile)(BSTR file_name, BSTR content, LONG *ret);
    STDMETHOD(GetFileName)(BSTR file_path, LONG flag, BSTR *retstr);
    STDMETHOD(ToAbsolutePath)(BSTR path, BSTR *retstr);
    STDMETHOD(KeyPressHotkey)(BSTR combo, LONG *ret);
    STDMETHOD(GetWindowScale)(LONG_PTR hwnd, BSTR *retstr);
    STDMETHOD(TerminateProcess)(LONG pid, LONG *ret);
    STDMETHOD(TerminateProcessTree)(LONG pid, LONG *ret);
    STDMETHOD(DecodeQRCode)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR *retstr);
    STDMETHOD(DecodeQRCodeFromFile)(BSTR file_name, BSTR *retstr);
    STDMETHOD(CreateQRCode)(BSTR text, BSTR file_name, LONG size, LONG *ret);
    STDMETHOD(FindNearestFeasiblePoint)(LONG x, LONG y, BSTR *retstr);
    STDMETHOD(SortPosDistance)(BSTR all_pos, LONG type, LONG x, LONG y, BSTR *retstr);
    STDMETHOD(EnableDebugPrivilege)(LONG *ret);
    STDMETHOD(GetLastErrorString)(BSTR *retstr);
    STDMETHOD(Md5)(BSTR text, BSTR *retstr);
    STDMETHOD(Sha1)(BSTR text, BSTR *retstr);
    STDMETHOD(Base64Encode)(BSTR text, BSTR *retstr);
    STDMETHOD(Base64Decode)(BSTR base64, BSTR *retstr);
    STDMETHOD(DrawRect)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, LONG width, LONG *ret);
    STDMETHOD(DrawLine)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, LONG width, LONG *ret);
    STDMETHOD(DrawText)(LONG x, LONG y, BSTR text, BSTR color, LONG font_size, LONG *ret);
    STDMETHOD(DrawClear)(LONG *ret);
    STDMETHOD(DrawSetVisible)(LONG show, LONG *ret);
    // ---- 绘制补齐（批 B 2026-11-22）----
    // ⚠ 本文件是**手写**的接口声明，不是 MIDL 产出；改 op.idl 后必须同步这里，
    // 否则 MIDL 生成的 op_i.h 有、这里没有 -> C2509 "成员函数没有在类中声明"。
    STDMETHOD(DrawCircle)(LONG x, LONG y, LONG radius, BSTR color, LONG width, LONG *ret);
    STDMETHOD(DrawImage)(LONG x, LONG y, BSTR file_name, LONG alpha, LONG *ret);
    STDMETHOD(DrawRectEx)(LONG x, LONG y, LONG width, LONG height, LONG mode, LONG line_width, LONG *ret);
    STDMETHOD(DrawCircleEx)(LONG x, LONG y, LONG radius, LONG line_width, LONG *ret);
    STDMETHOD(DrawTextEx)(LONG x, LONG y, BSTR text, LONG font_size, LONG *ret);
    STDMETHOD(DrawClearBind)(LONG *ret);
    STDMETHOD(DrawGetCount)(LONG *screen_count, LONG *bind_count, LONG *ret);
    // 批 G（2026-11-23）：绘制状态 + 绑定层画图 + 图片句柄上屏（id 542~545）
    STDMETHOD(DrawSetColor)(BSTR color, LONG *ret);
    STDMETHOD(DrawSetFill)(LONG enable, BSTR color, LONG *ret);
    STDMETHOD(DrawImageEx)(LONG x, LONG y, BSTR file_name, LONG alpha, LONG *ret);
    STDMETHOD(DrawImageFromHandle)(LONG x, LONG y, BSTR image_handle, LONG alpha, LONG *ret);
    // 批 G2（2026-11-23）：标签替换（id 546~548）
    STDMETHOD(DrawRectTag)(BSTR tag, LONG x1, LONG y1, LONG x2, LONG y2, BSTR color, LONG width, LONG *ret);
    STDMETHOD(DrawRectExTag)(BSTR tag, LONG x, LONG y, LONG width, LONG height, LONG mode, LONG line_width, LONG *ret);
    STDMETHOD(DrawRemoveTag)(BSTR tag, LONG *ret);
    // 批 H（2026-11-23）：UIA 元素层（id 549~556）
    STDMETHOD(UiaDump)(LONG_PTR hwnd, LONG max_depth, BSTR *retstr);
    STDMETHOD(UiaFind)(LONG_PTR hwnd, BSTR selector, LONG timeout_ms, BSTR *retstr);
    STDMETHOD(UiaFromPoint)(LONG x, LONG y, BSTR *retstr);
    STDMETHOD(UiaInvoke)(LONG element_id, LONG *ret);
    STDMETHOD(UiaGetValue)(LONG element_id, BSTR *retstr);
    STDMETHOD(UiaSetValue)(LONG element_id, BSTR value, LONG *ret);
    STDMETHOD(UiaRelease)(LONG element_id, LONG *ret);
    STDMETHOD(UiaReleaseAll)(LONG *ret);
    // 批 D 补齐（2026-11-23）：汇编模块（id 557~559）。批 D 当时只落了 C++/C API，
    // COM 侧确实漏了，这里一并补齐 —— 三个方法都返回 JSON 字符串。
    STDMETHOD(AsmCall)(LONG_PTR hwnd, BSTR code_hex, LONG timeout_ms, BSTR *retstr);
    STDMETHOD(Assemble)(BSTR asm_text, LONG arch, BSTR *retstr);
    STDMETHOD(Disassemble)(BSTR bytes_hex, BSTR address, LONG count, LONG arch, BSTR *retstr);
    //-----------------------json（P3 第一批 2026-10-16）-------------------------
    // 路径 "a.b[0].c"（兼容 "a.b.0"），空路径=根。失败：取值类空串/0，写类返回空串。
    STDMETHOD(JsonIsValid)(BSTR json_text, LONG *ret);
    STDMETHOD(JsonGetString)(BSTR json_text, BSTR path, BSTR *retstr);
    STDMETHOD(JsonGetNumber)(BSTR json_text, BSTR path, DOUBLE *value, LONG *ret);
    STDMETHOD(JsonGetBool)(BSTR json_text, BSTR path, LONG *value, LONG *ret);
    STDMETHOD(JsonGetSize)(BSTR json_text, BSTR path, LONG *ret);
    STDMETHOD(JsonGetKeys)(BSTR json_text, BSTR path, BSTR *retstr);
    STDMETHOD(JsonSetString)(BSTR json_text, BSTR path, BSTR value, BSTR *retstr);
    STDMETHOD(JsonSetNumber)(BSTR json_text, BSTR path, DOUBLE value, BSTR *retstr);
    STDMETHOD(JsonSetBool)(BSTR json_text, BSTR path, LONG value, BSTR *retstr);
    STDMETHOD(JsonAppend)(BSTR json_text, BSTR path, BSTR raw_json, BSTR *retstr);
    STDMETHOD(JsonDelete)(BSTR json_text, BSTR path, BSTR *retstr);
    //-----------------------http（P3 第二项 2026-10-16，WinHTTP 系统直连）-------------------------
    // headers_json 为 JSON 对象文本；非 2xx 也返回响应体（错误 JSON 可见），传输失败空串。
    STDMETHOD(HttpGet)(BSTR url, BSTR headers_json, LONG timeout_ms, BSTR *retstr);
    STDMETHOD(HttpPost)(BSTR url, BSTR body, BSTR headers_json, LONG timeout_ms, BSTR *retstr);
    STDMETHOD(HttpDownloadFile)(BSTR url, BSTR file_name, LONG timeout_ms, LONG *ret);
    // ---- 时间轴层（批 E 2026-11-22）：录制 / 回放 / 监听 / 主从同步 ----
    // ⚠ 本文件是**手写**声明，不是 MIDL 产出；改 op.idl 必须同步这里，否则 C2509。
    STDMETHOD(InputSyncEnable)(LONG enable, LONG *ret);
    STDMETHOD(SetInputMonitor)(LONG_PTR callback, LONG_PTR user, LONG *ret);
    STDMETHOD(InputRecord)(LONG action, BSTR path, BSTR *retpath, LONG *ret);
    STDMETHOD(InputRecordGetPath)(BSTR *retpath);
    STDMETHOD(InputPlayback)(LONG action, BSTR path, DOUBLE speed, LONG loop, BSTR *retjson, LONG *ret);
    STDMETHOD(InputSyncLink)(LONG master, LONG slave, LONG enable, LONG *ret);
    STDMETHOD(InputSyncStatus)(BSTR *retjson);
    // ---- YOLO 任务族（2026-11-22，id 498-506）：分类 / 分割 / 姿态 / 旋转框 ----
    // 任务不匹配时 *ret=-1 且 retstr 为空，不伪装成功。
    STDMETHOD(YoloClassify)(LONG x1, LONG y1, LONG x2, LONG y2, LONG top_k, BSTR *retstr, LONG *ret);
    STDMETHOD(YoloClassifyFromFile)(BSTR file_name, LONG top_k, BSTR *retstr, LONG *ret);
    STDMETHOD(YoloSegment)(LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE conf, DOUBLE iou, BSTR *retstr, LONG *ret);
    STDMETHOD(YoloSegmentFromFile)(BSTR file_name, DOUBLE conf, DOUBLE iou, BSTR *retstr, LONG *ret);
    STDMETHOD(YoloPose)(LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE conf, DOUBLE iou, BSTR *retstr, LONG *ret);
    STDMETHOD(YoloPoseFromFile)(BSTR file_name, DOUBLE conf, DOUBLE iou, BSTR *retstr, LONG *ret);
    STDMETHOD(YoloObb)(LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE conf, DOUBLE iou, BSTR *retstr, LONG *ret);
    STDMETHOD(YoloObbFromFile)(BSTR file_name, DOUBLE conf, DOUBLE iou, BSTR *retstr, LONG *ret);
    STDMETHOD(YoloGetModelInfo)(BSTR *retstr);
    // ---- YOLO 任务族 Ex2 过滤变体（2026-11-26，id 561-568）----
    STDMETHOD(YoloClassifyEx2)(LONG x1, LONG y1, LONG x2, LONG y2, LONG top_k, BSTR json_options, BSTR *retstr,
                               LONG *ret);
    STDMETHOD(YoloClassifyFromFileEx2)(BSTR file_name, LONG top_k, BSTR json_options, BSTR *retstr, LONG *ret);
    STDMETHOD(YoloSegmentEx2)(LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE conf, DOUBLE iou, BSTR json_options,
                              BSTR *retstr, LONG *ret);
    STDMETHOD(YoloSegmentFromFileEx2)(BSTR file_name, DOUBLE conf, DOUBLE iou, BSTR json_options, BSTR *retstr,
                                      LONG *ret);
    STDMETHOD(YoloPoseEx2)(LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE conf, DOUBLE iou, BSTR json_options,
                           BSTR *retstr, LONG *ret);
    STDMETHOD(YoloPoseFromFileEx2)(BSTR file_name, DOUBLE conf, DOUBLE iou, BSTR json_options, BSTR *retstr,
                                   LONG *ret);
    STDMETHOD(YoloObbEx2)(LONG x1, LONG y1, LONG x2, LONG y2, DOUBLE conf, DOUBLE iou, BSTR json_options, BSTR *retstr,
                          LONG *ret);
    STDMETHOD(YoloObbFromFileEx2)(BSTR file_name, DOUBLE conf, DOUBLE iou, BSTR json_options, BSTR *retstr,
                                  LONG *ret);
    // ---- 平均色 / 光标热点（2026-12-09，id 569-571）----
    STDMETHOD(GetAveRGB)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR *retstr);
    STDMETHOD(GetAveHSV)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR *retstr);
    STDMETHOD(GetCursorSpot)(BSTR *retstr);
    // ---- FindStrWithFont：按字体渲染字形找字（2026-12-09，id 572-573）----
    STDMETHOD(FindStrWithFont)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR text, BSTR font_name, LONG size, BSTR color,
                               DOUBLE sim, BSTR *retstr);
    STDMETHOD(FindStrWithFontEx)(LONG x1, LONG y1, LONG x2, LONG y2, BSTR text, BSTR font_name, LONG size, LONG weight,
                                 LONG italic, LONG size_tolerance, BSTR color, DOUBLE sim, BSTR *retstr);
    // ---- 颜色转换 / 坐标过滤 / 哈希增强（2026-11-22，id 507-518）----
    STDMETHOD(ExcludePos)(BSTR all_pos, LONG type, BSTR exclude_rects, BSTR *retstr, LONG *ret);
    STDMETHOD(GetDenseRect)(BSTR all_pos, LONG type, LONG width, LONG height, BSTR *retstr, LONG *ret);
    STDMETHOD(Hex2RGB)(BSTR color, LONG *r, LONG *g, LONG *b, LONG *ret);
    STDMETHOD(Hex2ARGB)(BSTR color, LONG *a, LONG *r, LONG *g, LONG *b, LONG *ret);
    STDMETHOD(ARGB2Hex)(LONG a, LONG r, LONG g, LONG b, BSTR *retstr);
    STDMETHOD(RGB2HSV)(LONG r, LONG g, LONG b, DOUBLE *h, DOUBLE *s, DOUBLE *v, LONG *ret);
    STDMETHOD(Hex2HSV)(BSTR color, DOUBLE *h, DOUBLE *s, DOUBLE *v, LONG *ret);
    STDMETHOD(GetColorHex)(LONG r, LONG g, LONG b, BSTR *retstr);
    STDMETHOD(Sha256)(BSTR text, BSTR *retstr);
    STDMETHOD(HmacSha256)(BSTR key, BSTR text, BSTR *retstr);
    STDMETHOD(GenerateRandomBytes)(LONG length, BSTR *retstr);
    STDMETHOD(GenerateGuid)(BSTR *retstr);

    // ---- 加密补全 / 注册表 / 全局热键 / YOLO 模型平台（2026-11-23，id 519-541）----
    STDMETHOD(AesEncrypt)(BSTR text, BSTR password, BSTR *retstr);
    STDMETHOD(AesDecrypt)(BSTR base64, BSTR password, BSTR *retstr);
    STDMETHOD(Pbkdf2Sha256)(BSTR password, BSTR salt, LONG iterations, LONG length, BSTR *retstr);
    STDMETHOD(Md5File)(BSTR file_name, BSTR *retstr);
    STDMETHOD(Sha1File)(BSTR file_name, BSTR *retstr);
    STDMETHOD(Sha256File)(BSTR file_name, BSTR *retstr);
    STDMETHOD(RsaEncrypt)(BSTR text, BSTR public_key_pem, BSTR *retstr);
    STDMETHOD(RsaDecrypt)(BSTR base64, BSTR private_key_pem, BSTR *retstr);
    STDMETHOD(RegistryReadString)(BSTR path, BSTR name, BSTR *retstr, LONG *ret);
    STDMETHOD(RegistryWriteString)(BSTR path, BSTR name, BSTR value, LONG *ret);
    STDMETHOD(RegistryReadDword)(BSTR path, BSTR name, LONG *value, LONG *ret);
    STDMETHOD(RegistryWriteDword)(BSTR path, BSTR name, LONG value, LONG *ret);
    STDMETHOD(HotkeyRegister)(LONG id, LONG modifiers, LONG vk, LONG *ret);
    STDMETHOD(HotkeyUnregister)(LONG id, LONG *ret);
    STDMETHOD(HotkeyPoll)(LONG timeout_ms, LONG *ret);
    STDMETHOD(HotkeyUnregisterAll)(LONG *ret);
    STDMETHOD(YoloLoadModel)(BSTR name, BSTR path, BSTR argv, BSTR *retstr, LONG *ret);
    STDMETHOD(YoloUseModel)(BSTR name, LONG *ret);
    STDMETHOD(YoloReleaseModel)(BSTR name, LONG *ret);
    STDMETHOD(YoloListModels)(BSTR *retstr);
    STDMETHOD(YoloListDevices)(BSTR *retstr);
    STDMETHOD(YoloEncryptModel)(BSTR src_path, BSTR dst_path, BSTR password, LONG *ret);
    STDMETHOD(YoloDecryptModel)(BSTR src_path, BSTR dst_path, BSTR password, LONG *ret);
};

OBJECT_ENTRY_AUTO(__uuidof(OpAutomation), OpAutomation)

