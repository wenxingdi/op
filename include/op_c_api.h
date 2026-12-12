#pragma once

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#define OP_CALL __stdcall
#if defined(OP_C_API_STATIC)
#define OP_C_API
#elif defined(OP_C_API_EXPORTS)
#define OP_C_API __declspec(dllexport)
#else
#define OP_C_API __declspec(dllimport)
#endif
#else
#define OP_CALL
#if defined(OP_C_API_STATIC)
#define OP_C_API
#elif defined(OP_C_API_EXPORTS)
#define OP_C_API __attribute__((visibility("default")))
#else
#define OP_C_API
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct op_c_context op_c_context;
typedef op_c_context *op_handle;

// Lifecycle
OP_C_API op_handle OP_CALL OpCreate(void);
OP_C_API void OP_CALL OpDestroy(op_handle handle);

// Basic
OP_C_API const wchar_t *OP_CALL OpVer(void);
OP_C_API int OP_CALL OpSetPath(op_handle handle, const wchar_t *path);
OP_C_API const wchar_t *OP_CALL OpGetPath(op_handle handle);
OP_C_API const wchar_t *OP_CALL OpGetBasePath(op_handle handle);
OP_C_API int OP_CALL OpGetID(op_handle handle);
OP_C_API int OP_CALL OpGetLastError(op_handle handle);
OP_C_API int OP_CALL OpSetShowErrorMsg(op_handle handle, int show_type);
// 硬阻塞当前线程（::Sleep），不处理消息队列；脚本延时建议用 OpDelay（消息泵等待）。
OP_C_API int OP_CALL OpSleep(op_handle handle, int millseconds);
OP_C_API int OP_CALL OpInjectDll(op_handle handle, const wchar_t *process_name, const wchar_t *dll_name);
OP_C_API int OP_CALL OpEnablePicCache(op_handle handle, int enable);
OP_C_API int OP_CALL OpClearPicCache(op_handle handle);
OP_C_API int OP_CALL OpSetPicCacheMax(op_handle handle, int max_count);
OP_C_API int OP_CALL OpSetAStarMap(op_handle handle, const wchar_t *bitmap_file, int scale, int offset_x, int offset_y);
OP_C_API int OP_CALL OpSetAStarMapData(op_handle handle, int width, int height, const unsigned char *bgra_data,
                                       int size, int scale, int offset_x, int offset_y);
OP_C_API const wchar_t *OP_CALL OpAStarFindPathBM(op_handle handle, int begin_x, int begin_y, int end_x, int end_y);
OP_C_API const wchar_t *OP_CALL OpAStarFindPathWay(op_handle handle, const wchar_t *points);
OP_C_API const wchar_t *OP_CALL OpFindNearestFeasiblePoint(op_handle handle, int x, int y);
OP_C_API const wchar_t *OP_CALL OpSmoothPathByLOS(op_handle handle, const wchar_t *path);
OP_C_API const wchar_t *OP_CALL OpSimplifyPath(op_handle handle, const wchar_t *path, double epsilon);
OP_C_API int OP_CALL OpIsLineBlocked(op_handle handle, int x1, int y1, int x2, int y2);
OP_C_API int OP_CALL OpFindNearestPathPoint(op_handle handle, const wchar_t *path, int x, int y, int *index, int *nx,
                                            int *ny);
OP_C_API int OP_CALL OpPointInPolygon(op_handle handle, const wchar_t *point, const wchar_t *polygon);
// 全屏截图存盘（历史名 CapturePre，"Pre" 无实际语义 = 不传区域参数的整屏截图）。
OP_C_API int OP_CALL OpCapturePre(op_handle handle, const wchar_t *file_name);
OP_C_API int OP_CALL OpSetScreenDataMode(op_handle handle, int mode);

// Algorithm
OP_C_API const wchar_t *OP_CALL OpAStarFindPath(op_handle handle, int map_width, int map_height,
                                                const wchar_t *disable_points, int begin_x, int begin_y, int end_x,
                                                int end_y);
OP_C_API const wchar_t *OP_CALL OpFindNearestPos(op_handle handle, const wchar_t *all_pos, int type, int x, int y);
OP_C_API const wchar_t *OP_CALL OpSortPosDistance(op_handle handle, const wchar_t *all_pos, int type, int x, int y);
/* 排除落在矩形内的坐标点。exclude_rects="x1,y1,x2,y2|..."（含边界，坐标顺序不限）。
 * 返回过滤后的坐标串（格式同输入）；count（可空）为保留点数。 */
OP_C_API const wchar_t *OP_CALL OpExcludePos(op_handle handle, const wchar_t *all_pos, int type,
                                             const wchar_t *exclude_rects, int *count);
/* 找包含点最多的 width×height 窗口（右下开区间），返回 "x,y,count"；count（可空）为命中点数。 */
OP_C_API const wchar_t *OP_CALL OpGetDenseRect(op_handle handle, const wchar_t *all_pos, int type, int width,
                                               int height, int *count);

// Window and process
OP_C_API const wchar_t *OP_CALL OpEnumWindow(op_handle handle, intptr_t parent, const wchar_t *title,
                                             const wchar_t *class_name, int filter);
OP_C_API const wchar_t *OP_CALL OpEnumWindowByProcess(op_handle handle, const wchar_t *process_name,
                                                      const wchar_t *title, const wchar_t *class_name, int filter);
OP_C_API const wchar_t *OP_CALL OpEnumProcess(op_handle handle, const wchar_t *name);
OP_C_API int OP_CALL OpClientToScreen(op_handle handle, intptr_t hwnd, int *x, int *y);
OP_C_API intptr_t OP_CALL OpFindWindow(op_handle handle, const wchar_t *class_name, const wchar_t *title);
OP_C_API intptr_t OP_CALL OpFindWindowByProcess(op_handle handle, const wchar_t *process_name,
                                                const wchar_t *class_name, const wchar_t *title);
OP_C_API intptr_t OP_CALL OpFindWindowByProcessId(op_handle handle, int process_id, const wchar_t *class_name,
                                                  const wchar_t *title);
OP_C_API intptr_t OP_CALL OpFindWindowEx(op_handle handle, intptr_t parent, const wchar_t *class_name,
                                         const wchar_t *title);
/* ---- 窗口枚举补齐（批 B 2026-12-10）----
 * OpGetWindowThreadId     : 窗口所属线程 ID；句柄非法返回 0
 * OpEnumWindowByProcessId : 按**进程 Id** 枚举窗口（filter 语义同 OpEnumWindow，逗号分隔）
 * OpEnumWindowSuper       : spec="class=x|title=~y|process=a.exe|pid=1|parent=0x1234|level=1|visible=1"
 *                           '|' 与 '&' 均为「与」分隔；未知键忽略；class 精确/title 精确，title=~ 为包含
 *                           level: 0=顶层窗口；带 parent 时按相对 parent 的深度算（0=直接子窗口），
 *                           不带 parent 时按绝对深度；不给 level 表示不限深度
 *                           find_type 0=列表 1=第一个；sort 0=Z 序 1=可见优先
 * OpFindWindowSuper       : 单个窗口是否满足 spec：1=是 0=否
 */
OP_C_API int OP_CALL OpGetWindowThreadId(op_handle handle, intptr_t hwnd);
OP_C_API const wchar_t *OP_CALL OpEnumWindowByProcessId(op_handle handle, int process_id, const wchar_t *title,
                                                        const wchar_t *class_name, int filter);
OP_C_API const wchar_t *OP_CALL OpEnumWindowSuper(op_handle handle, const wchar_t *spec, int find_type, int sort);
OP_C_API int OP_CALL OpFindWindowSuper(op_handle handle, const wchar_t *spec, intptr_t hwnd);
OP_C_API int OP_CALL OpGetClientRect(op_handle handle, intptr_t hwnd, int *x1, int *y1, int *x2, int *y2);
OP_C_API int OP_CALL OpGetClientSize(op_handle handle, intptr_t hwnd, int *width, int *height);
OP_C_API intptr_t OP_CALL OpGetForegroundFocus(op_handle handle);
OP_C_API intptr_t OP_CALL OpGetForegroundWindow(op_handle handle);
OP_C_API intptr_t OP_CALL OpGetMousePointWindow(op_handle handle);
OP_C_API intptr_t OP_CALL OpGetPointWindow(op_handle handle, int x, int y);
OP_C_API const wchar_t *OP_CALL OpGetProcessInfo(op_handle handle, int pid);
// VNC 地址自动发现（2026-12-09）：返回 "ip:port" 或 "ip:port|..."，找不到返回 nullptr。
// ports 传空 = 默认 "5900-5999|6080|8080"；prefer 0=首个 1=择优 2=全部。
OP_C_API const wchar_t *OP_CALL OpVncFindAddr(op_handle handle, intptr_t hwnd, int pid, const wchar_t *ports,
                                             int prefer);
// 枚举本机 VMware 虚拟机（2026-12-09）：返回 JSON 数组文本，永不返回 nullptr。
OP_C_API const wchar_t *OP_CALL OpEnumVm(op_handle handle, int with_config);
OP_C_API intptr_t OP_CALL OpGetSpecialWindow(op_handle handle, int flag);
OP_C_API intptr_t OP_CALL OpGetWindow(op_handle handle, intptr_t hwnd, int flag);
OP_C_API const wchar_t *OP_CALL OpGetWindowClass(op_handle handle, intptr_t hwnd);
OP_C_API int OP_CALL OpGetWindowProcessId(op_handle handle, intptr_t hwnd);
OP_C_API const wchar_t *OP_CALL OpGetWindowProcessPath(op_handle handle, intptr_t hwnd);
OP_C_API int OP_CALL OpGetWindowRect(op_handle handle, intptr_t hwnd, int *x1, int *y1, int *x2, int *y2);
OP_C_API int OP_CALL OpGetWindowState(op_handle handle, intptr_t hwnd, int flag);
OP_C_API const wchar_t *OP_CALL OpGetWindowTitle(op_handle handle, intptr_t hwnd);
OP_C_API int OP_CALL OpMoveWindow(op_handle handle, intptr_t hwnd, int x, int y);
OP_C_API int OP_CALL OpScreenToClient(op_handle handle, intptr_t hwnd, int *x, int *y);
OP_C_API int OP_CALL OpSendPaste(op_handle handle, intptr_t hwnd);
OP_C_API int OP_CALL OpSetClientSize(op_handle handle, intptr_t hwnd, int width, int height);
OP_C_API int OP_CALL OpSetWindowState(op_handle handle, intptr_t hwnd, int flag);
OP_C_API int OP_CALL OpSetWindowSize(op_handle handle, intptr_t hwnd, int width, int height);
OP_C_API int OP_CALL OpLayoutWindows(op_handle handle, const wchar_t *hwnds, int layout_type, int columns,
                                     int start_x, int start_y, int gap_x, int gap_y, int size_mode,
                                     int window_width, int window_height, int anchor_mode);
OP_C_API int OP_CALL OpSetWindowText(op_handle handle, intptr_t hwnd, const wchar_t *title);
OP_C_API int OP_CALL OpSetWindowTransparent(op_handle handle, intptr_t hwnd, int trans);
OP_C_API int OP_CALL OpSendString(op_handle handle, intptr_t hwnd, const wchar_t *str);
OP_C_API int OP_CALL OpSendStringIme(op_handle handle, intptr_t hwnd, const wchar_t *str);
// 锁定/解锁窗口位置(守护线程 50ms 轮询回弹)。返回 1 成功,0 句柄非法。
OP_C_API int OP_CALL OpLockWindowPosition(op_handle handle, intptr_t hwnd, int enable);
// 锁定/解锁窗口尺寸。
OP_C_API int OP_CALL OpLockWindowSize(op_handle handle, intptr_t hwnd, int enable);
// 禁止/恢复窗口最大最小化按钮(恢复时还原锁定前原始样式)。
OP_C_API int OP_CALL OpDisableMinMax(op_handle handle, intptr_t hwnd, int enable);
// 设置指定窗口的输入法开关:enable=0 关闭,1 恢复。
OP_C_API int OP_CALL OpSetIme(op_handle handle, intptr_t hwnd, int enable);
// 运行可执行文件/快捷方式/文档/网址。mode：0=Shell启动+继承目录；1=Shell启动+程序所在目录；
// 2=CreateProcess+继承目录；3=CreateProcess+程序所在目录（启动器类游戏对工作目录敏感，推荐 1）
OP_C_API int OP_CALL OpRunApp(op_handle handle, const wchar_t *cmdline, int mode, uint32_t *pid);
OP_C_API int OP_CALL OpWinExec(op_handle handle, const wchar_t *cmdline, int cmdshow);
OP_C_API const wchar_t *OP_CALL OpGetCmdStr(op_handle handle, const wchar_t *cmd, int millseconds);
OP_C_API int OP_CALL OpSetClipboard(op_handle handle, const wchar_t *str);
OP_C_API const wchar_t *OP_CALL OpGetClipboard(op_handle handle);
// 延时毫秒数：消息泵等待（等待期间继续处理本线程消息，UI/热键不卡）。随机区间版见 OpDelays。
OP_C_API int OP_CALL OpDelay(op_handle handle, int mis);
OP_C_API int OP_CALL OpDelays(op_handle handle, int mis_min, int mis_max);

// System misc
OP_C_API int OP_CALL OpGetScreenWidth(op_handle handle);
OP_C_API int OP_CALL OpGetScreenHeight(op_handle handle);
OP_C_API int OP_CALL OpGetScreenDepth(op_handle handle);
OP_C_API int OP_CALL OpGetDPI(op_handle handle);
OP_C_API const wchar_t *OP_CALL OpGetTime(op_handle handle);
OP_C_API int OP_CALL OpBeep(op_handle handle, int freq, int dur);
OP_C_API int OP_CALL OpGetRandomNumber(op_handle handle, int min, int max);
OP_C_API double OP_CALL OpGetRandomDouble(op_handle handle, double min, double max);
OP_C_API int OP_CALL OpGaiLu(op_handle handle, int p);
OP_C_API const wchar_t *OP_CALL OpGetMachineCode(op_handle handle);
OP_C_API int OP_CALL OpIsElevated(op_handle handle);
OP_C_API int OP_CALL OpEnableDebugPrivilege(op_handle handle);
OP_C_API const wchar_t *OP_CALL OpGetLastErrorString(op_handle handle);
OP_C_API const wchar_t *OP_CALL OpMd5(op_handle handle, const wchar_t *text);
OP_C_API const wchar_t *OP_CALL OpSha1(op_handle handle, const wchar_t *text);
OP_C_API const wchar_t *OP_CALL OpBase64Encode(op_handle handle, const wchar_t *text);
OP_C_API const wchar_t *OP_CALL OpBase64Decode(op_handle handle, const wchar_t *base64);
/* SHA256 / HMAC-SHA256（UTF-8 编码后计算，小写十六进制）。 */
OP_C_API const wchar_t *OP_CALL OpSha256(op_handle handle, const wchar_t *text);
OP_C_API const wchar_t *OP_CALL OpHmacSha256(op_handle handle, const wchar_t *key, const wchar_t *text);
/* 密码学随机字节，输出小写十六进制；length∈(0,4096]。 */
OP_C_API const wchar_t *OP_CALL OpGenerateRandomBytes(op_handle handle, int length);
/* 生成大写 GUID 文本（8-4-4-4-12，无花括号）。 */
OP_C_API const wchar_t *OP_CALL OpGenerateGuid(op_handle handle);

/* ---- 加密补全 + 注册表 + 全局热键（2026-11-23）----
 * AES 走 AES-256-GCM + PBKDF2-SHA256(100000)；密文带 magic/盐/nonce/tag，Base64 输出。
 * 密码错误或密文被篡改 -> 空串（GCM 认证失败，不返回半截明文）。
 * 文件摘要流式读取，不把整个文件载入内存。
 * RSA 为 PKCS#1 v1.5；公钥 PEM 支持 SPKI（BEGIN PUBLIC KEY），私钥支持 PKCS#1/PKCS#8。
 */
OP_C_API const wchar_t *OP_CALL OpAesEncrypt(op_handle handle, const wchar_t *text, const wchar_t *password);
OP_C_API const wchar_t *OP_CALL OpAesDecrypt(op_handle handle, const wchar_t *base64, const wchar_t *password);
OP_C_API const wchar_t *OP_CALL OpPbkdf2Sha256(op_handle handle, const wchar_t *password, const wchar_t *salt,
                                              int iterations, int length);
OP_C_API const wchar_t *OP_CALL OpMd5File(op_handle handle, const wchar_t *file_name);
OP_C_API const wchar_t *OP_CALL OpSha1File(op_handle handle, const wchar_t *file_name);
OP_C_API const wchar_t *OP_CALL OpSha256File(op_handle handle, const wchar_t *file_name);
OP_C_API const wchar_t *OP_CALL OpRsaEncrypt(op_handle handle, const wchar_t *text, const wchar_t *public_key_pem);
OP_C_API const wchar_t *OP_CALL OpRsaDecrypt(op_handle handle, const wchar_t *base64, const wchar_t *private_key_pem);

/* 注册表四件套。path 形如 "HKCU\\Software\\Vendor\\App"，name 空串 = 默认值。
 * Read 成功 *ret=1；键不存在/类型不符 *ret=0 且输出清空（ReadString 返回空串）。 */
OP_C_API const wchar_t *OP_CALL OpRegistryReadString(op_handle handle, const wchar_t *path, const wchar_t *name,
                                                     int *ret);
OP_C_API int OP_CALL OpRegistryWriteString(op_handle handle, const wchar_t *path, const wchar_t *name,
                                           const wchar_t *value);
OP_C_API int OP_CALL OpRegistryReadDword(op_handle handle, const wchar_t *path, const wchar_t *name, int *value);
OP_C_API int OP_CALL OpRegistryWriteDword(op_handle handle, const wchar_t *path, const wchar_t *name, int value);

/* 全局热键。modifiers: 1=ALT 2=CTRL 4=SHIFT 8=WIN；vk 为 Win32 虚拟键码；id∈[1,0xBFFF]。
 * 注册冲突/非法参数返回 0。Poll 返回热键 id，0 = 超时（timeout_ms=0 非阻塞，<0 最长等 60s）。
 * 热键消息在独立消息线程上入队，Poll 由脚本按自己的节奏取，不阻塞热键线程。 */
OP_C_API int OP_CALL OpHotkeyRegister(op_handle handle, int id, int modifiers, int vk);
OP_C_API int OP_CALL OpHotkeyUnregister(op_handle handle, int id);
OP_C_API int OP_CALL OpHotkeyPoll(op_handle handle, int timeout_ms);
OP_C_API int OP_CALL OpHotkeyUnregisterAll(op_handle handle);

// ---- 并发诊断（批 A 2026-11-22）----
// 约定不变：**单个 op_handle 不是线程安全的**，多线程每线程一个 handle。
// 本接口把"同实例被多线程使用"变成可观测事实，返回 JSON：
//   {"id":1,"in_flight":0,"peak":3,"reentrant":12,"calls_total":880,
//    "image_count":4,"bound":0,"thread_safe":false}
// peak > 1 或 reentrant > 0 即说明脚本踩了非线程安全线（结果不再可复现）。
OP_C_API const wchar_t *OP_CALL OpConcurrencyInfo(op_handle handle);
OP_C_API int OP_CALL OpDrawRect(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color, int width);
OP_C_API int OP_CALL OpDrawLine(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color, int width);
OP_C_API int OP_CALL OpDrawText(op_handle handle, int x, int y, const wchar_t *text, const wchar_t *color,
                                int font_size);
OP_C_API int OP_CALL OpDrawClear(op_handle handle);
OP_C_API int OP_CALL OpDrawSetVisible(op_handle handle, int show);

/* ---- 绘制补齐（批 B 2026-11-22，对齐 OLA DrawGui 常用子集）----
 * 屏幕层：DrawCircle / DrawImage（进程级透明叠加层，屏幕坐标）。
 * 绑定层（*Ex）：坐标是**绑定窗口客户区**，与找色/鼠标同口径；画在独立透明窗口上，
 *   **不写目标 DX 后台缓冲 -> 不会出现在 DX 截图里**；窗口移动时跟随。
 *   未绑定窗口时返回 0（不是静默画到屏幕）。
 *   DrawRectEx 的 mode：0 纯填充 / 1 纯描边 / 2 填充+描边（其它值按描边）。
 * DrawClear 清屏幕层；DrawClearBind 只清绑定层；DrawGetCount 分别返回两层图元数。
 */
OP_C_API int OP_CALL OpDrawCircle(op_handle handle, int x, int y, int radius, const wchar_t *color, int width);
OP_C_API int OP_CALL OpDrawImage(op_handle handle, int x, int y, const wchar_t *file_name, int alpha);
OP_C_API int OP_CALL OpDrawRectEx(op_handle handle, int x, int y, int width, int height, int mode, int line_width);
OP_C_API int OP_CALL OpDrawCircleEx(op_handle handle, int x, int y, int radius, int line_width);
OP_C_API int OP_CALL OpDrawTextEx(op_handle handle, int x, int y, const wchar_t *text, int font_size);
OP_C_API int OP_CALL OpDrawClearBind(op_handle handle);
OP_C_API int OP_CALL OpDrawGetCount(op_handle handle, int *screen_count, int *bind_count);

/* ---- 绘制状态与图片上屏（批 G 2026-11-23）----
 * DrawSetColor：Ex 系列描边色（"RRGGBB"），影响之后绘制的图元，默认白色。
 * DrawSetFill：填充开关 + 填充色；enable=0 时 mode 0/2 退化为描边。
 *   color 支持 "RRGGBB"（自动 0x66 半透明）与 "AARRGGBB"（显式 alpha）；color 空 = 沿用当前色。
 * DrawImageEx：绑定窗口内画图片文件（客户区坐标），文件不存在显式返回 0。
 * DrawImageFromHandle：把图片句柄内容画到屏幕叠加层（像素折进图元，句柄随后释放无影响）。
 */
OP_C_API int OP_CALL OpDrawSetColor(op_handle handle, const wchar_t *color);
OP_C_API int OP_CALL OpDrawSetFill(op_handle handle, int enable, const wchar_t *color);
OP_C_API int OP_CALL OpDrawImageEx(op_handle handle, int x, int y, const wchar_t *file_name, int alpha);
OP_C_API int OP_CALL OpDrawImageFromHandle(op_handle handle, int x, int y, const wchar_t *image_handle, int alpha);

/* ---- 标签替换（批 G2 2026-11-23）----
 * 带 tag 的图元遵循"同层同标签只保留最新一条"：重画同一个 tag 等于就地替换，
 * 不必 DrawClear（全清会闪，图元还会累积）。tag 为空返回 0。
 * DrawRemoveTag 同时清两层，**返回删除个数**（0 = 没有匹配项或标签为空）。
 */
OP_C_API int OP_CALL OpDrawRectTag(op_handle handle, const wchar_t *tag, int x1, int y1, int x2, int y2,
                                   const wchar_t *color, int width);
OP_C_API int OP_CALL OpDrawRectExTag(op_handle handle, const wchar_t *tag, int x, int y, int width, int height, int mode,
                                     int line_width);
OP_C_API int OP_CALL OpDrawRemoveTag(op_handle handle, const wchar_t *tag);

/* ---- UIA 元素层最小集（批 H 2026-11-23）----
 * 图色之外的第二条路：直接读 UI 元素树，不依赖分辨率 / 主题 / DPI。
 *   ⚠ 只对**暴露 UIA 的程序**有效（Win32 / WinForms / WPF / Qt / Chromium 系）；
 *     DX 自绘的游戏界面节点树是空的，读不到东西。
 *   ⚠ element_id 是**本进程内**的注册表序号，op_com 与 op_c_api 各有一份注册表，跨层拿 id 必找不到。
 *   ⚠ 坐标是**屏幕物理像素**，与绑定态客户区坐标不是一套。
 * 选择器语法：`name=确定 >> class=Button`；`name*=确定` 表示包含匹配；
 *   键支持 name / class / id(automationId) / type(控件类型名或数字) / index(0 基)。
 * 返回 JSON：{ok,count,elements:[{id,name,class,aid,type,type_name,rect:[l,t,r,b],enabled,offscreen,value}]}
 */
OP_C_API const wchar_t *OP_CALL OpUiaDump(op_handle handle, intptr_t hwnd, int max_depth);
OP_C_API const wchar_t *OP_CALL OpUiaFind(op_handle handle, intptr_t hwnd, const wchar_t *selector, int timeout_ms);
OP_C_API const wchar_t *OP_CALL OpUiaFromPoint(op_handle handle, int x, int y);
OP_C_API int OP_CALL OpUiaInvoke(op_handle handle, int element_id);
OP_C_API const wchar_t *OP_CALL OpUiaGetValue(op_handle handle, int element_id);
OP_C_API int OP_CALL OpUiaSetValue(op_handle handle, int element_id, const wchar_t *value);
OP_C_API int OP_CALL OpUiaRelease(op_handle handle, int element_id);
OP_C_API int OP_CALL OpUiaReleaseAll(op_handle handle);




// Background binding
OP_C_API int OP_CALL OpBindWindow(op_handle handle, intptr_t hwnd, const wchar_t *display, const wchar_t *mouse,
                                  const wchar_t *keypad, int mode);
OP_C_API int OP_CALL OpBindWindowEx(op_handle handle, intptr_t display_hwnd, intptr_t input_hwnd,
                                    const wchar_t *display, const wchar_t *mouse, const wchar_t *keypad, int mode);
OP_C_API int OP_CALL OpUnBindWindow(op_handle handle);
OP_C_API int OP_CALL OpLockInput(op_handle handle, int lock);
// 绑定降载:每次截图成功后强制延时 rate 毫秒(0-100)。type 0=推荐 1=高效(实现相同)。解绑不重置。
OP_C_API int OP_CALL OpDownCpu(op_handle handle, int type, int rate);
// dx 输入通道开关：1=DirectInput 2=RawInput 4=窗口消息；attr=0 时 value 为完整掩码。
OP_C_API int OP_CALL OpSetDxAttr(op_handle handle, int attr, int value);
OP_C_API int OP_CALL OpGetDxAttr(op_handle handle);
// 窗口假激活（dx.public.fake.window.min 等价）。mode: 0 关 / 1 开。会话级，解绑不重置。
// 只对 dx 鼠标/键盘绑定有效。返回 1 = 配置已记录（当前没有生效的 dx 输入绑定时仅记录，
// 下次 dx 绑定自动下发）；0 = mode 非法或下发到目标进程 Hook 失败。
OP_C_API int OP_CALL OpSetFakeActive(op_handle handle, int mode);
OP_C_API int OP_CALL OpGetFakeActive(op_handle handle);
OP_C_API intptr_t OP_CALL OpGetBindWindow(op_handle handle);
OP_C_API int OP_CALL OpIsBind(op_handle handle);
// 当前实际生效的图色模式名（"normal"/"gdi2"/"dx.d3d11"/"normal.wgc"…），未绑定返回空串。
// 返回值为共享缓冲，跨调用请先拷贝。
OP_C_API const wchar_t *OP_CALL OpGetDisplayMethod(op_handle handle);

// Mouse
OP_C_API int OP_CALL OpGetCursorPos(op_handle handle, int *x, int *y);
OP_C_API const wchar_t *OP_CALL OpGetCursorShape(op_handle handle);
// 当前鼠标光标图像：32bpp BMP 的 Base64（top-down BGRA 含 alpha）；失败返回空串。
OP_C_API const wchar_t *OP_CALL OpGetCursorImage(op_handle handle);
OP_C_API int OP_CALL OpMoveR(op_handle handle, int x, int y);
OP_C_API int OP_CALL OpMoveTo(op_handle handle, int x, int y);
OP_C_API const wchar_t *OP_CALL OpMoveToEx(op_handle handle, int x, int y, int w, int h);
OP_C_API int OP_CALL OpMoveToSmooth(op_handle handle, int x, int y, int duration);
OP_C_API const wchar_t *OP_CALL OpMoveToExSmooth(op_handle handle, int x, int y, int w, int h, int duration);
OP_C_API int OP_CALL OpMovePath(op_handle handle, const wchar_t *path, int duration);
OP_C_API int OP_CALL OpDragPath(op_handle handle, const wchar_t *path, int duration);
OP_C_API int OP_CALL OpSetMouseTrajectory(op_handle handle, int mode, int min_duration, int max_duration, int jitter,
                                          int start_delay, int end_delay);
OP_C_API int OP_CALL OpLeftClick(op_handle handle);
OP_C_API int OP_CALL OpLeftDoubleClick(op_handle handle);
OP_C_API int OP_CALL OpLeftDown(op_handle handle);
OP_C_API int OP_CALL OpLeftUp(op_handle handle);
OP_C_API int OP_CALL OpMiddleClick(op_handle handle);
OP_C_API int OP_CALL OpMiddleDoubleClick(op_handle handle);
OP_C_API int OP_CALL OpMiddleDown(op_handle handle);
OP_C_API int OP_CALL OpMiddleUp(op_handle handle);
OP_C_API int OP_CALL OpRightClick(op_handle handle);
OP_C_API int OP_CALL OpRightDoubleClick(op_handle handle);
OP_C_API int OP_CALL OpRightDown(op_handle handle);
OP_C_API int OP_CALL OpRightUp(op_handle handle);
OP_C_API int OP_CALL OpXButton1Click(op_handle handle);
OP_C_API int OP_CALL OpXButton1DoubleClick(op_handle handle);
OP_C_API int OP_CALL OpXButton1Down(op_handle handle);
OP_C_API int OP_CALL OpXButton1Up(op_handle handle);
OP_C_API int OP_CALL OpXButton2Click(op_handle handle);
OP_C_API int OP_CALL OpXButton2DoubleClick(op_handle handle);
OP_C_API int OP_CALL OpXButton2Down(op_handle handle);
OP_C_API int OP_CALL OpXButton2Up(op_handle handle);
OP_C_API int OP_CALL OpWheel(op_handle handle, int delta);
OP_C_API int OP_CALL OpHWheel(op_handle handle, int delta);
OP_C_API int OP_CALL OpWheelDown(op_handle handle);
OP_C_API int OP_CALL OpWheelUp(op_handle handle);
OP_C_API int OP_CALL OpSetMouseDelay(op_handle handle, const wchar_t *type, int delay);
/* ---- 鼠标模拟方式（批 B 2026-12-10，对齐 OLA SetSimMode / GetMouseSpeed / EnableMouseAccuracy）----
 * OpSetSimMode        : 0=硬件级 SendInput（默认） 1=消息级 PostMessage（不移动真实光标，未绑定时退化）
 * OpGetMouseSpeed     : 系统指针速度 1~20；读不到返回 0
 * OpEnableMouseAccuracy: 1=关闭系统指针加速（1:1 像素） 0=恢复；先关机保存的原值，无保存值用系统默认
 */
OP_C_API int OP_CALL OpSetSimMode(op_handle handle, int mode);
OP_C_API int OP_CALL OpGetMouseSpeed(op_handle handle);
OP_C_API int OP_CALL OpEnableMouseAccuracy(op_handle handle, int enable);

// Keyboard
OP_C_API int OP_CALL OpGetKeyState(op_handle handle, int vk_code);
OP_C_API int OP_CALL OpKeyDown(op_handle handle, int vk_code);
OP_C_API int OP_CALL OpKeyDownChar(op_handle handle, const wchar_t *vk_code);
OP_C_API int OP_CALL OpKeyUp(op_handle handle, int vk_code);
OP_C_API int OP_CALL OpKeyUpChar(op_handle handle, const wchar_t *vk_code);
OP_C_API int OP_CALL OpWaitKey(op_handle handle, int vk_code, int time_out);
OP_C_API int OP_CALL OpKeyPress(op_handle handle, int vk_code);
OP_C_API int OP_CALL OpKeyPressChar(op_handle handle, const wchar_t *vk_code);
OP_C_API int OP_CALL OpSetKeypadDelay(op_handle handle, const wchar_t *type, int delay);
OP_C_API int OP_CALL OpKeyPressStr(op_handle handle, const wchar_t *key_str, int delay);

// Image and color
OP_C_API int OP_CALL OpCapture(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *file_name);
OP_C_API int OP_CALL OpCmpColor(op_handle handle, int x, int y, const wchar_t *color, double sim);
OP_C_API int OP_CALL OpFindColor(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                 double sim, int dir, int *x, int *y);
OP_C_API const wchar_t *OP_CALL OpFindColorEx(op_handle handle, int x1, int y1, int x2, int y2,
                                              const wchar_t *color, double sim, int dir);
OP_C_API int OP_CALL OpFindMultiColor(op_handle handle, int x1, int y1, int x2, int y2,
                                      const wchar_t *first_color, const wchar_t *offset_color, double sim, int dir,
                                      int *x, int *y);
OP_C_API const wchar_t *OP_CALL OpFindMultiColorEx(op_handle handle, int x1, int y1, int x2, int y2,
                                                   const wchar_t *first_color, const wchar_t *offset_color,
                                                   double sim, int dir);
OP_C_API int OP_CALL OpFindPic(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *files,
                               const wchar_t *delta_color, double sim, int dir, int *x, int *y);
OP_C_API const wchar_t *OP_CALL OpFindPicEx(op_handle handle, int x1, int y1, int x2, int y2,
                                            const wchar_t *files, const wchar_t *delta_color, double sim, int dir);
OP_C_API const wchar_t *OP_CALL OpFindPicExS(op_handle handle, int x1, int y1, int x2, int y2,
                                             const wchar_t *files, const wchar_t *delta_color, double sim, int dir);
OP_C_API int OP_CALL OpFindColorBlock(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                      double sim, int count, int height, int width, int *x, int *y);
OP_C_API const wchar_t *OP_CALL OpFindColorBlockEx(op_handle handle, int x1, int y1, int x2, int y2,
                                                   const wchar_t *color, double sim, int count, int height,
                                                   int width);
OP_C_API const wchar_t *OP_CALL OpGetColor(op_handle handle, int x, int y);
/* 区域平均色（RGB 各分量算术平均），输出 "RRGGBB"。区域为空/截图失败返回空串，*ret=0 由 GetAveHSV 上下文使用。
 * 适合判断大面积底色；取单点仍用 OpGetColor。 */
OP_C_API const wchar_t *OP_CALL OpGetAveRGB(op_handle handle, int x1, int y1, int x2, int y2);
/* 区域平均色 + HSV，输出 "RRGGBB,H,S,V"（H 0~359，S/V 0~100）。空区域/失败返回空串。 */
OP_C_API const wchar_t *OP_CALL OpGetAveHSV(op_handle handle, int x1, int y1, int x2, int y2);
/* 当前鼠标光标热点（相对光标图像左上角），输出 "hotX,hotY"。不可见/失败返回空串。 */
OP_C_API const wchar_t *OP_CALL OpGetCursorSpot(op_handle handle);
/* 颜色串（"RRGGBB"/"AARRGGBB"，可带 # 或 0x 前缀，大小写不敏感）转 RGB 分量。
 * 6 位输入 alpha 视为 255；解析失败返回 0 且各出参置 0。 */
OP_C_API int OP_CALL OpHex2RGB(op_handle handle, const wchar_t *color, int *r, int *g, int *b);
OP_C_API int OP_CALL OpHex2ARGB(op_handle handle, const wchar_t *color, int *a, int *r, int *g, int *b);
/* RGB(A) 转大写十六进制串："AARRGGBB"。分量越界按 0/255 截断。 */
OP_C_API const wchar_t *OP_CALL OpARGB2Hex(op_handle handle, int a, int r, int g, int b);
/* RGB 转 HSV：H∈[0,360)，S/V∈[0,100]。 */
OP_C_API int OP_CALL OpRGB2HSV(op_handle handle, int r, int g, int b, double *h, double *s, double *v);
OP_C_API int OP_CALL OpHex2HSV(op_handle handle, const wchar_t *color, double *h, double *s, double *v);
/* RGB 转 "RRGGBB"（大写）。 */
OP_C_API const wchar_t *OP_CALL OpGetColorHex(op_handle handle, int r, int g, int b);
/* 红蓝互换（批 A 新增 2026-12-10）：迁移自 dx 的 RGB2BGR / BGR2RGB。
 * 输入 "RRGGBB" 或 "AARRGGBB"（可带 # / 0x 前缀，大小写不敏感），返回同宽度大写串。
 * 两个方向的变换相同（都是 R↔B 交换），但保留两个名字是为了让迁移脚本可以逐行对应。
 * 解析失败返回空串。 */
OP_C_API const wchar_t *OP_CALL OpRGB2BGR(op_handle handle, const wchar_t *color);
OP_C_API const wchar_t *OP_CALL OpBGR2RGB(op_handle handle, const wchar_t *color);
OP_C_API int OP_CALL OpGetColorNum(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                   double sim);
OP_C_API int OP_CALL OpSetDisplayInput(op_handle handle, const wchar_t *mode);
// 测试专用：直接驱动 BindingSession::requestCapture 的 pic/mem 路径，用于验证越界防御（改动 A）。
// 返回 1=成功(已写入 out_pixel 左上角像素)；0=被越界检查拒绝；<0=mem_mode 设置失败。
OP_C_API int OP_CALL OpRequestCaptureForTest(const wchar_t *mem_mode, int x1, int y1, int w, int h,
                                             unsigned char out_pixel[4]);
OP_C_API int OP_CALL OpLoadPic(op_handle handle, const wchar_t *file_name);
OP_C_API int OP_CALL OpFreePic(op_handle handle, const wchar_t *file_name);
OP_C_API int OP_CALL OpLoadMemPic(op_handle handle, const wchar_t *file_name, void *data, int size);
OP_C_API int OP_CALL OpGetPicSize(op_handle handle, const wchar_t *pic_name, int *width, int *height);
OP_C_API uintptr_t OP_CALL OpGetScreenData(op_handle handle, int x1, int y1, int x2, int y2, int *ret);
OP_C_API uintptr_t OP_CALL OpGetScreenDataBmp(op_handle handle, int x1, int y1, int x2, int y2, int *size,
                                              int *ret);
OP_C_API void OP_CALL OpGetScreenFrameInfo(op_handle handle, int *frame_id, int *time);
// 获取绑定窗口当前帧率(采样约 1 秒)。未绑定/后端无帧返回 0。
OP_C_API int OP_CALL OpGetFPS(op_handle handle);
// 卡屏检测：区域连续 check_times 次截图（间隔 interval_ms）帧哈希全同=卡死返回 1，
// 有变化/截图失败返回 0。check_times<=0 默认 3（钳 2-20），interval_ms<=0 默认 500（钳 50-10000）。
OP_C_API int OP_CALL OpIsDisplayDead(op_handle handle, int x1, int y1, int x2, int y2, int check_times,
                                     int interval_ms);
OP_C_API const wchar_t *OP_CALL OpMatchPicName(op_handle handle, const wchar_t *pic_name);

// OpenCV
OP_C_API int OP_CALL OpCvLoadTemplate(op_handle handle, const wchar_t *name, const wchar_t *file_path);
OP_C_API int OP_CALL OpCvLoadMaskedTemplate(op_handle handle, const wchar_t *name, const wchar_t *template_path,
                                            const wchar_t *mask_path);
OP_C_API int OP_CALL OpCvRemoveTemplate(op_handle handle, const wchar_t *name);
OP_C_API int OP_CALL OpCvRemoveAllTemplates(op_handle handle);
OP_C_API int OP_CALL OpCvHasTemplate(op_handle handle, const wchar_t *name);
OP_C_API int OP_CALL OpCvGetTemplateCount(op_handle handle);
OP_C_API const wchar_t *OP_CALL OpCvGetAllTemplateNames(op_handle handle);
OP_C_API const wchar_t *OP_CALL OpCvGetOpenCvVersion(op_handle handle);
OP_C_API int OP_CALL OpCvLoadTemplateList(op_handle handle, const wchar_t *template_list);
OP_C_API int OP_CALL OpCvToGray(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file);
/* ⚠ 名为 ToBinary，实为"形状掩码"（供 ShapeMatch 用）：alpha 通道优先转 mask，
 * 否则 Otsu 自动阈值 + 自动反相保证前景为白——不是中性二值化。
 * 要通用二值化（指定阈值/模式、不自动反相）请用 OpCvThreshold。 */
OP_C_API int OP_CALL OpCvToBinary(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file);
OP_C_API int OP_CALL OpCvToEdge(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file);
OP_C_API int OP_CALL OpCvToOutline(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file);
OP_C_API int OP_CALL OpCvDenoise(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file);
OP_C_API int OP_CALL OpCvEqualize(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file);
OP_C_API int OP_CALL OpCvCLAHE(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file,
                               double clip_limit, int tile_grid_size);
OP_C_API int OP_CALL OpCvBlur(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file,
                              const wchar_t *mode, int kernel_size);
OP_C_API int OP_CALL OpCvSharpen(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file,
                                 double strength);
OP_C_API int OP_CALL OpCvCropValid(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file);
// 旋转（角度制，正角逆时针）：90 倍数无损无白边；任意角扩画布白边。返回 1 成功。
OP_C_API int OP_CALL OpCvRotate(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file, double angle_deg);
// 翻转：mode 0 上下 / 1 左右 / 2 双向（=旋转 180°）。返回 1 成功。
OP_C_API int OP_CALL OpCvFlip(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file, int mode);
OP_C_API const wchar_t *OP_CALL OpCvConnectedComponents(op_handle handle, const wchar_t *src_file, double min_area);
OP_C_API const wchar_t *OP_CALL OpCvFindContours(op_handle handle, const wchar_t *src_file, double min_area);
OP_C_API int OP_CALL OpCvPreprocessPipeline(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file,
                                            const wchar_t *pipeline);
OP_C_API int OP_CALL OpCvCrop(op_handle handle, const wchar_t *src_file, int x, int y, int width, int height,
                              const wchar_t *dst_file);
OP_C_API int OP_CALL OpCvResize(op_handle handle, const wchar_t *src_file, int width, int height,
                                const wchar_t *dst_file);
OP_C_API int OP_CALL OpCvThreshold(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file,
                                   double threshold, double max_value, const wchar_t *mode);
OP_C_API int OP_CALL OpCvInRange(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file,
                                 const wchar_t *color_space, const wchar_t *lower, const wchar_t *upper);
OP_C_API int OP_CALL OpCvMorphology(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file,
                                    const wchar_t *mode, int kernel_size, int iterations);
OP_C_API int OP_CALL OpCvThin(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file,
                              const wchar_t *mode);
OP_C_API const wchar_t *OP_CALL OpCvMatchTemplate(op_handle handle, int x, int y, int width, int height,
                                                  const wchar_t *template_name, double threshold, int dir,
                                                  int strip_mode, int method, int color_mode);
OP_C_API const wchar_t *OP_CALL OpCvMatchTemplateScale(op_handle handle, int x, int y, int width, int height,
                                                       const wchar_t *template_name, const wchar_t *scales,
                                                       double threshold, int method, int color_mode);
OP_C_API const wchar_t *OP_CALL OpCvMatchAnyTemplate(op_handle handle, int x, int y, int width, int height,
                                                     const wchar_t *template_names, double threshold, int dir,
                                                     int strip_mode, int method, int color_mode);
OP_C_API const wchar_t *OP_CALL OpCvMatchAllTemplates(op_handle handle, int x, int y, int width, int height,
                                                     const wchar_t *template_names, double threshold, int dir,
                                                     int strip_mode, int method, int color_mode);
OP_C_API const wchar_t *OP_CALL OpCvFeatureMatchTemplate(op_handle handle, int x, int y, int width, int height,
                                                        const wchar_t *template_name, double threshold);
OP_C_API const wchar_t *OP_CALL OpCvEdgeMatchTemplate(op_handle handle, int x, int y, int width, int height,
                                                     const wchar_t *template_name, double threshold);
OP_C_API const wchar_t *OP_CALL OpCvShapeMatchTemplate(op_handle handle, int x, int y, int width, int height,
                                                      const wchar_t *template_name, double threshold);
OP_C_API const wchar_t *OP_CALL OpCvMatchTemplateRot(op_handle handle, int x, int y, int width, int height,
                                                     const wchar_t *template_name, const wchar_t *angles,
                                                     double threshold, int method, int color_mode);

// ---- 图像句柄池（批次 D 2026-12-10）----
// 把 OpenCV 系从「文件进出」升级为「句柄进出」：句柄是进程级的 int64 不透明值（转成 op_handle
// 传递），从 1 起单调递增且永不复用 —— 已 Release 的陈旧句柄一律返回失败，不会指向新图。
// 进程内共享上限 4096 个句柄，超限返回 0（失败）。
// 生命周期契约：OpCvRelease 之后该句柄的 OpCvGetData 裸指针立即失效，调用方必须先拷贝走数据。
OP_C_API op_handle OP_CALL OpCvImread(op_handle handle, const wchar_t *path, int flags);
OP_C_API op_handle OP_CALL OpCvFromBuffer(op_handle handle, const void *data, int width, int height, int channels,
                                          int dtype);
OP_C_API op_handle OP_CALL OpCvClone(op_handle handle, op_handle src);
OP_C_API int OP_CALL OpCvGetInfo(op_handle handle, op_handle img, int *width, int *height, int *channels, int *dtype,
                                 int *ret);
OP_C_API void *OP_CALL OpCvGetData(op_handle handle, op_handle img);
OP_C_API int OP_CALL OpCvRelease(op_handle handle, op_handle img);

// ---- 图像句柄池运算（批次 D-2b 2026-12-10）----
// 全部句柄进出，不再落盘中转。命名规则：既有「文件级」导出已占用同名裸名的，句柄版一律加
// Ex 后缀区分（OpCvToGray / OpCvThreshold / OpCvResize 的文件版见上方 L463/L489/L491）。
//
// 输出句柄契约（与文件版最大的差别）：out 是调用方**已存在**的占位句柄（通常是
// OpCvClone / OpCvFromBuffer 造出来的），运算成功后就地替换其内容，句柄 id 不变；
// **运算失败时 out 的内容一字不动**（不会把调用方的图写坏），返回 0。
// 传入 0 或已 Release 的 out 一律失败（本批不代调用方创建句柄）。

// 把句柄内容编码落盘。格式由扩展名决定（.png/.bmp/.jpg/.jpeg/.tif/.tiff/.webp/.ppm/.pgm），
// 缺失或不认识按 .png。中文/日文路径可用（宽字符 fopen，与 OpCvImread 反向对称）。
OP_C_API int OP_CALL OpCvImwrite(op_handle handle, op_handle img, const wchar_t *path, int *ret);

// 从内存字节解码成**新**句柄（等价 OpCvImread 的内存版）。flags <= 0 = IMREAD_UNCHANGED
// （保留原通道数），其余透传给 cv::imdecode。失败返回 0（下限 0 句柄）。
OP_C_API op_handle OP_CALL OpCvImdecode(op_handle handle, const void *data, int len, int flags);

// 句柄化灰度化（区别于 L463 的文件级 OpCvToGray(src_file, dst_file)）：支持 1/3/4 通道输入，
// 输出恒为单通道同尺寸同深度（8U/32F/64F；32S 不支持，返回失败）。
OP_C_API int OP_CALL OpCvToGrayEx(op_handle handle, op_handle img, op_handle out, int *ret);

// 句柄化阈值（区别于 L491 的文件级 OpCvThreshold）。type 用 OpenCV 常量原值：
// 0=THRESH_BINARY 1=THRESH_BINARY_INV 2=THRESH_TRUNC 3=THRESH_TOZERO 4=THRESH_TOZERO_INV
// （+8 = THRESH_OTSU，+16 = THRESH_TRIANGLE，可直接相加，如 8 = BINARY|OTSU）。
// 要求单通道图；输出恒为单通道同尺寸。
OP_C_API int OP_CALL OpCvThresholdEx(op_handle handle, op_handle img, op_handle out, double threshold,
                                     double max_value, int type, int *ret);

// 颜色空间转换。code 用 OpenCV COLOR_* 原值（如 6=COLOR_BGR2GRAY、4=COLOR_BGR2RGB、
// 40=COLOR_BGR2HSV）。输出通道数由 code 决定，可能变化（BGR2GRAY 3→1）。
OP_C_API int OP_CALL OpCvCvtColorEx(op_handle handle, op_handle img, op_handle out, int code, int *ret);

// 缩放（区别于 L489 的文件级 OpCvResize）。width/height 必须为正；插值用 OpenCV INTER_*
// 原值，<0 时按 INTER_LINEAR 处理。输出通道数与输入一致。
OP_C_API int OP_CALL OpCvResizeEx(op_handle handle, op_handle img, op_handle out, int width, int height,
                                  int interpolation, int *ret);

// 通道拆分：输入 1~4 通道，各通道写入 ch1..ch4（都是调用方已存在的占位句柄）；
// 指针本身可为 NULL 或 0（该路不关心，不写）。channels 回传实际拆出的通道数，调用方据它
// 判断哪几路有效 —— 超出输入通道数的输出参数**一个字节都不动**（不 release 调用方的句柄，
// 那会毁掉调用方手里的其他图像；也不清零，以免误以为该句柄已失效）。
OP_C_API int OP_CALL OpCvSplit(op_handle handle, op_handle img, op_handle ch1, op_handle ch2, op_handle ch3,
                               op_handle ch4, int *channels, int *ret);

// 通道合并：img1..img4 里传 0 的表示该路缺省，非 0 必须连续（image1,image2,... 中间不许空），
// 且尺寸/深度一致。输出通道数 = 实际提供的路数（1~4）；4 路时 alpha 取 img4 自己的值
// （本接口不合成 alpha —— 需要不透明 alpha 请把 A 通道先填满 255）。
OP_C_API int OP_CALL OpCvMerge(op_handle handle, op_handle img1, op_handle img2, op_handle img3, op_handle img4,
                               op_handle out, int *ret);

// 自适应阈值。method 0=ADAPTIVE_THRESH_MEAN_C 1=ADAPTIVE_THRESH_GAUSSIAN_C；
// type 见 OpCvThresholdEx（自适应下只允许 BINARY / BINARY_INV）；
// block_size 必须是奇数且 >1（传偶数或 <3 返回失败）；c 为常数项。
OP_C_API int OP_CALL OpCvAdaptiveThreshold(op_handle handle, op_handle img, op_handle out, double max_value,
                                           int method, int type, int block_size, double c, int *ret);

// 按位运算。op：0=AND 1=OR 2=XOR 3=NOT（NOT 时 b 必须传 0）。
// a/b 必须同尺寸同通道数（AND/OR/XOR）；结果为同尺寸同类型新内容写入 out。
OP_C_API int OP_CALL OpCvBitwise(op_handle handle, op_handle a, op_handle b, op_handle out, int op, int *ret);

// 距离变换：输入必须单通道 8U，输出恒为单通道 32F。distance_type 用 OpenCV 原值
// （1=DIST_L1 2=DIST_L2 3=DIST_C）；mask_size 只能是 3 或 5（0 表示 DIST_MASK_PRECISE，仅 DIST_L2 可用）。
OP_C_API int OP_CALL OpCvDistanceTransform(op_handle handle, op_handle img, op_handle out, int distance_type,
                                           int mask_size, int *ret);

// 漫水填充：**就地**修改句柄 img 的像素（不回新句柄）。种子坐标越界返回失败且不改图。
// new_val_rgb / lo_diff / up_diff 均按 OP 对外 RGB hex 口径（0xRRGGBB）；
// lo/up 是容差（各通道允许的差值）。仅支持 8U 的 1/3/4 通道图。
OP_C_API int OP_CALL OpCvFloodFill(op_handle handle, op_handle img, int seed_x, int seed_y, int new_val_rgb,
                                   int lo_diff, int up_diff, int *ret);

// 极值定位：**仅单通道**图（多通道返回失败并写日志）。min/max 数值与坐标分别回传，
// 任一指针可为 NULL。min/max 有并列时取扫描顺序第一个（行优先）。
OP_C_API int OP_CALL OpCvMinMaxLoc(op_handle handle, op_handle img, double *min_val, double *max_val, int *min_x,
                                   int *min_y, int *max_x, int *max_y, int *ret);

// 图元绘制：spec 串描述多个图元，'  ;  ' 分隔，每个形如 `kind=args`：
//   rect=x,y,w,h / line=x1,y1,x2,y2 / circle=cx,cy,r / text=x,y|内容（仅 ASCII）
// color_rgb 按 RGB hex；thickness <= 0 按 1 处理。**先整体解析、全部合法才绘制**，
// 任何图元解析失败返回 0 且不修改图（不会画一半）。仅 8U 的 1/3/4 通道图。
OP_C_API int OP_CALL OpCvDraw(op_handle handle, op_handle img, const wchar_t *spec, int color_rgb,
                              int thickness, int *ret);

// OCR
OP_C_API int OP_CALL OpSetOcrEngine(op_handle handle, const wchar_t *path_of_engine, const wchar_t *dll_name,
                                    const wchar_t *argv);
// OCR 预热：触发引擎懒加载 + 一次小图推理。返回 1 引擎就绪，0 不可用。
OP_C_API int OP_CALL OpOcrWarmup(op_handle handle);
// OCR 帧 memo（2026-11-26，默认关）：轮询场景画面未变时直接返回上次结果。
// 字库/引擎/识别设置任何变更自动失配，不会返回过期结果。也可用 SetOcrEngine
// argv "--ocr_memo=1" 开启；hits/misses 供诊断命中率。
OP_C_API int OP_CALL OpSetOcrMemoEnabled(op_handle handle, int enable);
OP_C_API int OP_CALL OpGetOcrMemoHits(op_handle handle);
OP_C_API int OP_CALL OpGetOcrMemoMisses(op_handle handle);

/* 【批 F 2026-12-11】OCR 参数微调 8 项。
 *
 * 统一语义：
 *   value = -1  → 恢复默认（不干预，走历史行为，与从未调用完全等价）
 *   value >= 0  → 生效；> 4096 视为非法（挡住无意义的间距和 int 溢出）
 *   返回 1 = 已生效；返回 0 = 值非法（**原子性：现值保持不变**）或 handle 为空。
 *   OpSetExactOcr 只接受 -1 / 0 / 1。
 *   OpSetDictPwd(NULL 或空串) = 清除密码，回到明文读写。
 *
 * 当前值一律可从 OpOcrLastProfile(handle) 返回 JSON 的 "tuning" 对象读回
 * （-1 表示未设置；字典密码只回 dict_pwd_set / dict_pwd_len，绝不回明文）。
 *
 * 各自的作用落点（"参数变了结果就变"的位置）：
 *   OpSetMinRowGap / OpSetMinColGap
 *       → 行/列投影分段时"最少连续空白行/列数"（ImageSearchAlgorithms::binshadowy/binshadowx）。
 *         调大 = 更少、更长的行/列块（把被空隙切碎的行并起来）；调小到 1 = 历史行为。
 *   OpSetWordGap
 *       → 列分段之后，相邻字块间隙 <= N 就并成一个词块（同一行里的"词"粒度）。
 *   OpSetWordLineHeight
 *       → 词块高度上限，超过就被丢弃（多行粘成一坨/噪声块）。
 *   OpSetExactOcr(1)
 *       → 字库 OCR（OpOcr/OpOcrEx）强制走逐位精确匹配，忽略调用方传的相似度。
 *   OpSetRowGapNoDict / OpSetColGapNoDict
 *       → 免字库路径（OpGetWordsNoDict）专用，覆盖上面的 RowGap/ColGap；未设时回落到通用值。
 *   OpSetDictPwd
 *       → .dict 文件读写整体 AES-256-GCM 加密/解密（OpSaveDict 写密文、OpSetDict 读密文）。
 *         设了密码后读到明文 .dict 或密码错 → 读失败，不会静默降级成明文。
 */
OP_C_API int OP_CALL OpSetMinRowGap(op_handle handle, int value);
OP_C_API int OP_CALL OpSetMinColGap(op_handle handle, int value);
OP_C_API int OP_CALL OpSetWordGap(op_handle handle, int value);
OP_C_API int OP_CALL OpSetWordLineHeight(op_handle handle, int value);
OP_C_API int OP_CALL OpSetExactOcr(op_handle handle, int value);
OP_C_API int OP_CALL OpSetRowGapNoDict(op_handle handle, int value);
OP_C_API int OP_CALL OpSetColGapNoDict(op_handle handle, int value);
OP_C_API int OP_CALL OpSetDictPwd(op_handle handle, const wchar_t *password);
// 旧式模型加载入口（保留兼容）。⚠ dll_name 形参实为**模型文件路径**（历史命名，不是 DLL）：
// 如 SetYoloEngine("onnx", "D:/xx/best.onnx", "--task=detect")。
// 新代码推荐 OpYoloLoadModel + OpYoloUseModel（命名模型平台，见下）。
OP_C_API int OP_CALL OpSetYoloEngine(op_handle handle, const wchar_t *path_of_engine, const wchar_t *dll_name,
                                     const wchar_t *argv);
OP_C_API const wchar_t *OP_CALL OpYoloDetect(op_handle handle, int x1, int y1, int x2, int y2, double conf,
                                             double iou);

/* 【YOLO 增强 2026-11-21】带过滤/截断的检测。
 *
 * json_options（可为 nullptr/空串 = 不过滤）：
 *   {"class_ids":[0,2], "labels":["person"], "max_results":20}
 *   - class_ids 与 labels 同时给时取**并集**（满足任一即保留）
 *   - max_results 按 confidence **降序**截断（取最可信的 N 个）
 *
 * 返回 JSON：
 *   {"ok":1,"code":0,"total":3,"returned":2,
 *    "results":[{"index":0,"class_id":0,"label":"person",
 *                "bbox":[x1,y1,x2,y2],"confidence":0.91,
 *                "cx":60,"cy":120,"w":100,"h":200}]}
 *
 * 返回 nullptr = 参数非法（坏 JSON / 未知字段 / 类型错），与"没检测到"区分。
 * 坐标口径与 OpOcrEx2 / OpFindStrBatch 一致（截图偏移 + 客户区偏移）。
 */
OP_C_API const wchar_t *OP_CALL OpYoloDetectEx2(op_handle handle, int x1, int y1, int x2, int y2, double conf,
                                                 double iou, const wchar_t *json_options, int *find_count);
OP_C_API const wchar_t *OP_CALL OpYoloDetectFromFile(op_handle handle, const wchar_t *file_name, double conf,
                                                     double iou);
OP_C_API int OP_CALL OpSetDict(op_handle handle, int idx, const wchar_t *file_name);
// 共享字库（2026-12-09）：name 为空 = 关闭。返回 1 开启 / 0 关闭或名字非法。
// 多进程共享同一字库后，第二个及以后的进程 SetDict 直接读共享段，省磁盘与解析。
OP_C_API int OP_CALL OpEnableShareDict(op_handle handle, const wchar_t *name);
OP_C_API const wchar_t *OP_CALL OpGetDict(op_handle handle, int idx, int font_index);
OP_C_API int OP_CALL OpSetMemDict(op_handle handle, int idx, const void *data, int size);
OP_C_API int OP_CALL OpUseDict(op_handle handle, int idx);
/* 添加字库条目。dict_info 支持多行（换行分隔，每行一条），**整批原子**：
 * 任一行解析失败则一条都不写入并返回 0；返回成功处理的行数（单行成功 = 1）。 */
OP_C_API int OP_CALL OpAddDict(op_handle handle, int idx, const wchar_t *dict_info);
/* 删除字库条目（按点阵唯一匹配，dict_info 的名字部分可留空）。
 * 返回 1 = 已删除，0 = 该点阵不存在（或参数非法）。 */
OP_C_API int OP_CALL OpRemoveDict(op_handle handle, int idx, const wchar_t *dict_info);
OP_C_API int OP_CALL OpSaveDict(op_handle handle, int idx, const wchar_t *file_name);
OP_C_API int OP_CALL OpClearDict(op_handle handle, int idx);
OP_C_API int OP_CALL OpGetDictCount(op_handle handle, int idx);
OP_C_API int OP_CALL OpGetNowDict(op_handle handle);
OP_C_API int OP_CALL OpSetBinaryPreprocess(op_handle handle, int mode, int isolated_threshold,
                                           int min_component_area, int bridge_gap);
OP_C_API int OP_CALL OpGetBinaryPreprocess(op_handle handle, int *mode, int *isolated_threshold,
                                           int *min_component_area, int *bridge_gap);
OP_C_API const wchar_t *OP_CALL OpFetchWord(op_handle handle, int x1, int y1, int x2, int y2,
                                            const wchar_t *color, const wchar_t *word);
OP_C_API const wchar_t *OP_CALL OpFetchWordEx(op_handle handle, int x1, int y1, int x2, int y2,
                                              const wchar_t *color, double sim, const wchar_t *word);
OP_C_API const wchar_t *OP_CALL OpExtractWordRects(op_handle handle, int x1, int y1, int x2, int y2,
                                                   const wchar_t *color, double sim, int min_word_h);
OP_C_API const wchar_t *OP_CALL OpExtractWordRectsEx(op_handle handle, int x1, int y1, int x2, int y2,
                                                     const wchar_t *color, double sim, int min_word_w,
                                                     int min_word_h, int padding);
OP_C_API const wchar_t *OP_CALL OpFetchWords(op_handle handle, int x1, int y1, int x2, int y2,
                                             const wchar_t *color, double sim, const wchar_t *words,
                                             int min_word_h);
OP_C_API const wchar_t *OP_CALL OpFetchWordsEx(op_handle handle, int x1, int y1, int x2, int y2,
                                               const wchar_t *color, double sim, const wchar_t *words,
                                               int min_word_w, int min_word_h, int padding);
OP_C_API const wchar_t *OP_CALL OpFetchWordsByRects(op_handle handle, int x1, int y1, int x2, int y2,
                                                    const wchar_t *color, double sim, const wchar_t *words,
                                                    const wchar_t *rects);
OP_C_API const wchar_t *OP_CALL OpGetBinaryPreview(op_handle handle, int x1, int y1, int x2, int y2,
                                                   const wchar_t *color, double sim, int *ret);
OP_C_API const wchar_t *OP_CALL OpGetWordPreview(op_handle handle, const wchar_t *dict_info, int *ret);
OP_C_API const wchar_t *OP_CALL OpCheckWordDict(op_handle handle, const wchar_t *dict_info, int *ret);
OP_C_API const wchar_t *OP_CALL OpNormalizeWordDict(op_handle handle, const wchar_t *dict_info, int *ret);
OP_C_API const wchar_t *OP_CALL OpRenameWordDict(op_handle handle, const wchar_t *dict_info,
                                                 const wchar_t *words, int *ret);
OP_C_API const wchar_t *OP_CALL OpGetWordsNoDict(op_handle handle, int x1, int y1, int x2, int y2,
                                                 const wchar_t *color);
OP_C_API int OP_CALL OpGetWordResultCount(op_handle handle, const wchar_t *result);
OP_C_API int OP_CALL OpGetWordResultPos(op_handle handle, const wchar_t *result, int index, int *x, int *y);
OP_C_API const wchar_t *OP_CALL OpGetWordResultStr(op_handle handle, const wchar_t *result, int index);
OP_C_API const wchar_t *OP_CALL OpOcr(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                      double sim);
OP_C_API const wchar_t *OP_CALL OpOcrEx(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                        double sim);
OP_C_API const wchar_t *OP_CALL OpOcrAutoColor(op_handle handle, int x1, int y1, int x2, int y2,
                                                const wchar_t *color, double sim);
/* 单行快模式 OcrAutoColor：颜色二值化后整图直接 rec（跳过检测），适用于读出区/固定单行文本 */
OP_C_API const wchar_t *OP_CALL OpOcrAutoColorLine(op_handle handle, int x1, int y1, int x2, int y2,
                                                   const wchar_t *color, double sim);
/* 结构化 OcrAutoColor：返回 "x1,y1,x2,y2,conf,text|..."（客户区坐标，相对绑定窗口客户区左上角），find_count 输出命中行数 */
OP_C_API const wchar_t *OP_CALL OpOcrAutoColorEx(op_handle handle, int x1, int y1, int x2, int y2,
                                                 const wchar_t *color, double sim, int *find_count);
/* 【P0】结构化 OCR（JSON）：逐字置信度 + 逐字坐标。返回 JSON 数组，每行：
 *   {"text","conf","is_partial",["conf_partial",]"box":[x1,y1,x2,y2],
 *    "partial_chars","chars":[{"ch","conf","x1","x2"}]}
 * 坐标为原图像素坐标（含入口放大自动除回）。
 * ⚠ conf（整行）与 chars[].conf（逐字）口径不同、不可互推。
 * ⚠ partial_chars=true：该行经倾斜旋转校正，逐字 x 已退化为整行框范围。
 * 语义同 OpOcrEx（有字库时走字库匹配，此时 chars 为空数组）。 */
OP_C_API const wchar_t *OP_CALL OpOcrEx2(op_handle handle, int x1, int y1, int x2, int y2,
                                         const wchar_t *color, double sim);
/* 【P0】同 OpOcrEx2，但先按 color 二值化（语义同 OpOcrAutoColorEx），find_count 输出命中行数。
 * ⚠ 颜色为 **RGB 顺序** `RRGGBB-DDDDDD`（红色写 e01111，不是 1111e0）；多色用 | 分隔取并集。
 * 智能选路：图中命中该色的像素占比 <0.1% 时自动回退原图直识（白字图传色也不会返回空）。 */
OP_C_API const wchar_t *OP_CALL OpOcrAutoColorEx2(op_handle handle, int x1, int y1, int x2, int y2,
                                                  const wchar_t *color, double sim, int *find_count);

/* ===== 图像句柄注册表（P4 2026-11-21，内存直操作一期地基）=====
 * 目的：让调用方把**自己手上已有的像素**直接交给 op，省掉"落盘再读盘"的往返
 * （该链路实测 50~200ms，内存注册 <5ms）。
 *
 * 句柄是字符串 "img:<n>"，与既有 "pic:<路径>" 的显示输入风格一致，
 * 因此在 C/COM/Python 各层都是普通字符串，客户端零学习成本。
 *
 * 约定：
 *  - 注册后像素**不可变**（句柄可被多线程并发读；要变体就新建句柄）
 *  - 注册表上限 256 条，达上限**拒绝新增并返回空串**（不淘汰既有句柄）
 *  - 非法输入（nullptr/0 尺寸/未知格式/超 64MB）一律返回空串或 0，不崩溃
 */

/* 从原始像素内存注册。fmt: "bgra"(默认)/"bgr"/"gray"（也接受 "4"/"3"/"1"）。
 * stride<=0 表示紧凑排列；stride>width*bpp 视为带行填充，逐行复制。
 * 返回句柄字符串；失败返回空串。 */
OP_C_API const wchar_t *OP_CALL OpLoadImageMem(op_handle handle, const void *data, int width, int height,
                                                int stride, const wchar_t *fmt);
/* 从 BMP 字节流注册（支持 24/32bpp、top-down/bottom-up、行填充）。返回句柄；失败空串。 */
OP_C_API const wchar_t *OP_CALL OpLoadImageBmp(op_handle handle, const void *data, int size);
/* 释放单个图像句柄。返回 1=成功，0=句柄不存在。 */
OP_C_API int OP_CALL OpFreeImage(op_handle handle, const wchar_t *image_handle);
/* 释放全部图像句柄。返回被释放的数量。 */
OP_C_API int OP_CALL OpFreeAllImages(op_handle handle);
/* 查询图像尺寸。channels 恒为 4（内部统一 BGRA）。返回 1=成功，0=句柄不存在。 */
OP_C_API int OP_CALL OpGetImageSize(op_handle handle, const wchar_t *image_handle, int *width, int *height,
                                    int *channels);
/* 读回像素到调用方缓冲区。fmt: "raw"(BGRA 紧凑)/"bmp"(带 BMP 头)。
 * 返回实际写出的字节数；缓冲区不足或句柄无效返回 0。
 * 提示：先调 OpGetImageSize 算好容量（raw = w*h*4，bmp = w*h*4 + 54）。 */
OP_C_API int OP_CALL OpGetImageData(op_handle handle, const wchar_t *image_handle, const wchar_t *fmt,
                                    void *buffer, int buffer_size);
/* 裁剪并注册为新句柄（深拷贝）。区域自动 clamp；空区域返回空串。 */
OP_C_API const wchar_t *OP_CALL OpCropImage(op_handle handle, const wchar_t *image_handle, int x, int y, int width,
                                             int height);
/* 在图像句柄上做多目标查找（复用 OpFindStrBatch 的匹配内核与 JSON 格式）。
 * 返回 JSON；句柄无效或 JSON 非法返回 nullptr。坐标从图像左上角算起。 */
OP_C_API const wchar_t *OP_CALL OpFindStrMem(op_handle handle, const wchar_t *image_handle,
                                              const wchar_t *json_targets, double sim);
/* 当前注册表条目数（诊断用）。 */
OP_C_API int OP_CALL OpGetImageCount(op_handle handle);
OP_C_API int OP_CALL OpFindStr(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *strs,
                               const wchar_t *color, double sim, int *x, int *y);
OP_C_API const wchar_t *OP_CALL OpFindStrEx(op_handle handle, int x1, int y1, int x2, int y2,
                                            const wchar_t *strs, const wchar_t *color, double sim);
/* 【P1 2026-11-21】FindStr 增强：多目标结构化查找（一次 det+rec，引擎内匹配）。
 *
 * json_targets 为 JSON 数组，元素可以是：
 *   - 字符串：  "击倒机关兽"            （等价于 {"text":"击倒机关兽"} 的 contains 目标）
 *   - 对象：    {"id":"hp","text":"909","match":"exact","fuzzy":0,"max_hits":0,
 *               "ci":false,"confirmed_only":false}
 *     match 取值 contains(默认) | exact | prefix | suffix | regex
 *     fuzzy 允许编辑距离 0..3（与 regex 互斥）；ci 忽略 ASCII 大小写；
 *     confirmed_only 只匹配未贴边裁切的行（is_partial=false）
 *     未知字段 / 未知 match 取值 / 类型错误 -> 整个调用返回 nullptr（不静默降级）
 *
 * 返回 JSON：
 *   {"targets":2,"found":1,"hits":1,"lines":29,
 *    "results":[{"id":"hp","text":"909","match":"exact","found":true,"count":1,
 *      "hits":[{"line":11,"x":57,"y":112,"x2":77,"y2":126,
 *               "cx1":57,"cx2":77,"char_precise":true,
 *               "ed":0,"exact":true,"partial":false,
 *               "begin":9,"end":12,"line_text":"击倒机关兽(909m)0/5"}]}]}
 *
 * ⚠ cx1/cx2 是**命中片段的字符级水平范围**（来自 P0 逐字坐标）；逐字不可用
 *   （旋转降级 / 已装载字库）时退化为整行范围，此时 char_precise=false，
 *   但 cx1/cx2 仍然是可用的合法值。
 * ⚠ x,y 是**所属行框的左上角**，与旧 OpFindStr/OpFindStrEx 返回的坐标语义完全一致
 *   （便于新旧结果互相校验）；命中片段自己的位置请看 cx1/cx2。
 * ⚠ 匹配**不跨行**：命中片段必须完整落在同一行内。
 * ⚠ color 语义与旧 OpFindStr 一致（有字库时用于二值化，无字库时原图直识）。
 */
OP_C_API const wchar_t *OP_CALL OpFindStrBatch(op_handle handle, int x1, int y1, int x2, int y2,
                                                const wchar_t *json_targets, const wchar_t *color,
                                                double sim);
/* 【P1】单目标增强查找（标量入参，易语言/脚本友好）。返回 JSON 形状与
 * OpFindStrBatch 的 results[0] 一致（顶层加 targets/found/hits/lines）。
 * flags 位：
 *   1   = regex            2 = exact（默认 contains）
 *   4   = ci（ASCII）      64 = 模糊 <=1      128 = 模糊 <=2
 *   256 = confirmed_only
 * 位 8/16/32 预留（prefix/suffix/normalize）。位 1/2/64/128 互斥，同时给多个返回 nullptr。
 */
OP_C_API const wchar_t *OP_CALL OpFindStrEx2(op_handle handle, int x1, int y1, int x2, int y2,
                                             const wchar_t *pattern, const wchar_t *color, double sim,
                                             int flags);
/* 【2026-12-09】FindStrWithFont：按字体渲染字形找字，免人工取模。
 * 用 GDI 把 text 里每个字符按 font_name/size 渲染成二值点阵，临时组字库后在区域内匹配。
 * 参数：
 *   text        要找的字符串（UTF-16）
 *   font_name   字体名，如 L"宋体" / L"Microsoft YaHei"
 *   size        字号 = 字符像素高度（1~240）；不是磅值
 *   weight      400=常规, 700=粗体
 *   italic      0=正体, 1=斜体
 *   size_tolerance 字号容差档数（0=只试精确 size，1=±1 像素，上限 8）
 *   color       颜色描述，与 OpFindStr 的 color 同语义（"" = 不按颜色过滤）
 *   sim         相似度 0~1（<0 或 >1 回退 0.7）
 * 返回 JSON：
 *   {"found":true,"ret":0,"x":120,"y":340,"hits":3,"xs":"120,340|138,340|156,340","glyphs":3,
 *    "font":"宋体","size":16,"sim":0.7}
 *   ret = 命中序号（按 y 再按 x 排序，-1=未找到）；xs = 每个命中字符的左上角坐标。
 * 失败（字体名不存在/字号越界/文本为空）返回 found=false 且 glyphs=0。
 * ⚠ 匹配是像素级点阵比对：对 DPI 缩放 / ClearType 子像素渲染敏感。
 *   同机同事窗口最稳；跨 DPI 请调大 sim 或 size_tolerance。
 */
OP_C_API const wchar_t *OP_CALL OpFindStrWithFont(op_handle handle, int x1, int y1, int x2, int y2,
                                                  const wchar_t *text, const wchar_t *font_name, int size,
                                                  const wchar_t *color, double sim);
/* 同 OpFindStrWithFont，但可指定字重/斜体/字号容差。
 * weight=400(常规)/700(粗体)，italic=0/1，size_tolerance=0..8 */
OP_C_API const wchar_t *OP_CALL OpFindStrWithFontEx(op_handle handle, int x1, int y1, int x2, int y2,
                                                    const wchar_t *text, const wchar_t *font_name, int size,
                                                    int weight, int italic, int size_tolerance,
                                                    const wchar_t *color, double sim);
/* 【P3 2026-11-21】上一次 OCR 的分项耗时自省。返回 JSON：
 *   {"valid":true,"total_ms":139.7,"pre_ms":6.3,"det_ms":41.2,"cls_ms":2.1,
 *    "rec_ms":88.4,"post_ms":1.7,"boxes":14,"lines":14,"chars":142,
 *    "det_calls":1,"rec_calls":1,"cls_calls":1,"runs_failed":0,
 *    "upscale":true,"oscale":2,"rec_width":320}
 * 不触发新的 OCR（连续读两次数值不变）。valid=false = 还没跑过 OCR 或引擎不支持。
 * ⚠ 并发调用同一 Op 时，数值对应"任意一次"调用（不加锁，避免干扰计时本身）。
 */
OP_C_API const wchar_t *OP_CALL OpOcrLastProfile(op_handle handle);
OP_C_API const wchar_t *OP_CALL OpOcrAuto(op_handle handle, int x1, int y1, int x2, int y2, double sim);
OP_C_API const wchar_t *OP_CALL OpOcrFromFile(op_handle handle, const wchar_t *file_name,
                                              const wchar_t *color_format, double sim);
OP_C_API const wchar_t *OP_CALL OpOcrAutoColorFromFile(op_handle handle, const wchar_t *file_name,
                                                        const wchar_t *color_format, double sim);
OP_C_API const wchar_t *OP_CALL OpOcrAutoFromFile(op_handle handle, const wchar_t *file_name, double sim);
/* 免字库 OCR 归一入口（推荐）：color 为空 → 原图直识别；非空 → 按颜色二值化。行为同 OpOcrAuto/OpOcrAutoColor 两分支 */
OP_C_API const wchar_t *OP_CALL OpAutoOcr(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                          double sim);
/* ---- 以下旧名为废弃别名，保留转发以兼容已有脚本，新代码请用 OpOcrAutoColor* / OpAutoOcr ----
 * 三个别名与 OpAutoOcr 同门面语义：color 为空 → 原图直识别；非空 → 按颜色二值化。
 * 注意 OpAutoOcrEx 空颜色时坐标格式为 "x,y,text|..."（转发 OpOcrEx），
 * 非空时为 "x1,y1,x2,y2,conf,text|..."（OpOcrAutoColorEx），两者不同。 */
OP_C_API const wchar_t *OP_CALL OpAutoOcrLine(op_handle handle, int x1, int y1, int x2, int y2,
                                              const wchar_t *color, double sim);
OP_C_API const wchar_t *OP_CALL OpAutoOcrEx(op_handle handle, int x1, int y1, int x2, int y2,
                                            const wchar_t *color, double sim, int *find_count);
OP_C_API const wchar_t *OP_CALL OpAutoOcrFromFile(op_handle handle, const wchar_t *file_name,
                                                 const wchar_t *color_format, double sim);
OP_C_API const wchar_t *OP_CALL OpFindLine(op_handle handle, int x1, int y1, int x2, int y2,
                                           const wchar_t *color, double sim);
/* 查找直线(扩展版): 返回"角度,距离"; point_count 输出该直线上的点数。
 * FindLine 永远返回一条"最强"直线(无阈值)，point_count 越大越可信；0 表示未截图或无前景点。*/
OP_C_API const wchar_t *OP_CALL OpFindLineEx(op_handle handle, int x1, int y1, int x2, int y2,
                                             const wchar_t *color, double sim, int *point_count);

// Memory
OP_C_API int OP_CALL OpWriteData(op_handle handle, intptr_t hwnd, const wchar_t *address, const wchar_t *data,
                                 int size);
OP_C_API const wchar_t *OP_CALL OpReadData(op_handle handle, intptr_t hwnd, const wchar_t *address, int size);
OP_C_API int OP_CALL OpReadInt(op_handle handle, intptr_t hwnd, const wchar_t *address, int type, int64_t *value);
OP_C_API int OP_CALL OpWriteInt(op_handle handle, intptr_t hwnd, const wchar_t *address, int type, int64_t value);
OP_C_API int OP_CALL OpReadFloat(op_handle handle, intptr_t hwnd, const wchar_t *address, float *value);
OP_C_API int OP_CALL OpWriteFloat(op_handle handle, intptr_t hwnd, const wchar_t *address, float value);
OP_C_API int OP_CALL OpReadDouble(op_handle handle, intptr_t hwnd, const wchar_t *address, double *value);
OP_C_API int OP_CALL OpWriteDouble(op_handle handle, intptr_t hwnd, const wchar_t *address, double value);
OP_C_API const wchar_t *OP_CALL OpReadString(op_handle handle, intptr_t hwnd, const wchar_t *address, int type,
                                             int len);
OP_C_API int OP_CALL OpWriteString(op_handle handle, intptr_t hwnd, const wchar_t *address, int type,
                                   const wchar_t *value);
// 特征码搜索：string 十六进制串支持 ?? 通配；addr_range "start-end" 十六进制，空=全部已提交可读区。
// 返回 "addr|addr|..."（大写十六进制）；count<=0 用默认上限 1024。
OP_C_API const wchar_t *OP_CALL OpFindData(op_handle handle, intptr_t hwnd, const wchar_t *addr_range,
                                           const wchar_t *string);
OP_C_API const wchar_t *OP_CALL OpFindDataEx(op_handle handle, intptr_t hwnd, const wchar_t *addr_range,
                                             const wchar_t *string, int step, int count);
// 取模块基址（大写十六进制串）；失败返回空串。
OP_C_API const wchar_t *OP_CALL OpGetModuleBaseAddr(op_handle handle, intptr_t hwnd, const wchar_t *module);
// 模块大小（字节）；失败/未找到返回 0。
OP_C_API long OP_CALL OpGetModuleSize(op_handle handle, intptr_t hwnd, const wchar_t *module);
// 模块列表 JSON：{"ok":1,"modules":[{"name":..,"path":..,"base":"HEX","size":n},...]}。
OP_C_API const wchar_t *OP_CALL OpGetModuleInfoList(op_handle handle, intptr_t hwnd);
// 修改地址保护属性；返回 1 成功 0 失败，old_protect 带回原 PAGE_* 值。
OP_C_API int OP_CALL OpVirtualProtectEx(op_handle handle, intptr_t hwnd, const wchar_t *address, long size,
                                        int new_protect, int *old_protect);
// 在目标进程分配内存，返回分配地址大写十六进制串；失败返回空。
// alloc_type/protect 传 0 用默认 MEM_COMMIT|MEM_RESERVE / PAGE_READWRITE。
OP_C_API const wchar_t *OP_CALL OpVirtualAllocEx(op_handle handle, intptr_t hwnd, const wchar_t *address, long size,
                                                 int alloc_type, int protect);
// 远程句柄缓存（2026-11-26，默认关）：启用后跨调用复用 OpenProcess 句柄
// （key=pid，10s 空闲 TTL + 进程创建时间校验防 pid 复用），高频读写省去 Attach 往返。
// 只影响远程进程路径；hits/misses 供诊断命中率。
OP_C_API int OP_CALL OpSetMemHandleCacheEnabled(op_handle handle, int enable);
OP_C_API int OP_CALL OpGetMemHandleCacheHits(op_handle handle);
OP_C_API int OP_CALL OpGetMemHandleCacheMisses(op_handle handle);
// 颜色块增强版：mode=0 raw；mode=1 重合窗口聚类合并，每块只返回一个左上角坐标。
OP_C_API const wchar_t *OP_CALL OpFindColorBlockExS(op_handle handle, int x1, int y1, int x2, int y2,
                                                    const wchar_t *color, double sim, int count, int height,
                                                    int width, int mode);
// 找线增强版：去噪 + min_points 阈值；未达阈值返回空串（点数值经 out_count 返回真实峰值）。
OP_C_API const wchar_t *OP_CALL OpFindLineExS(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                              double sim, int min_points, int *out_count);

// ---- 文件模块（P1 新增 2026-10-15；ret=1 成功 0 失败，路径支持正斜杠）----
OP_C_API int OP_CALL OpFileExists(op_handle handle, const wchar_t *file_name);
OP_C_API int OP_CALL OpCreateFolder(op_handle handle, const wchar_t *folder_name);
OP_C_API int OP_CALL OpDeleteFolder(op_handle handle, const wchar_t *folder_name);
// 遍历返回全路径 "p1|p2|..."（wildcard 空=全部）
OP_C_API const wchar_t *OP_CALL OpGetFileList(op_handle handle, const wchar_t *folder, const wchar_t *wildcard);
OP_C_API int OP_CALL OpCopyFile(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file);
OP_C_API int OP_CALL OpMoveFile(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file);
OP_C_API int OP_CALL OpDeleteFile(op_handle handle, const wchar_t *file_name);
// 文件大小字节数经 out_ret 返回（int64）；函数返回值同 ret 语义
OP_C_API intptr_t OP_CALL OpGetFileSize(op_handle handle, const wchar_t *file_name, int *out_ret);
// 文本读写：UTF-8 带 BOM，覆盖写
OP_C_API const wchar_t *OP_CALL OpReadFileString(op_handle handle, const wchar_t *file_name);
OP_C_API int OP_CALL OpWriteStringToFile(op_handle handle, const wchar_t *file_name, const wchar_t *content);
// 路径解析：flag 0=文件名含扩展名 1=仅文件名 2=仅扩展名(含.) 3=目录部分
OP_C_API const wchar_t *OP_CALL OpGetFileName(op_handle handle, const wchar_t *file_path, int flag);
OP_C_API const wchar_t *OP_CALL OpToAbsolutePath(op_handle handle, const wchar_t *path);

// ---- INI 读写（批 A 新增 2026-12-10）----
// 标准 INI 文本，UTF-8 带 BOM 落盘；节名/键名**大小写不敏感**；保留原文件注释与节顺序。
// 读失败（文件不存在/无该键）返回 def_value；写入为原子替换（先写 .optmp 再 MoveFileEx）。
OP_C_API const wchar_t *OP_CALL OpReadIni(op_handle handle, const wchar_t *file_name, const wchar_t *section,
                                          const wchar_t *key, const wchar_t *def_value);
OP_C_API int OP_CALL OpWriteIni(op_handle handle, const wchar_t *file_name, const wchar_t *section, const wchar_t *key,
                                const wchar_t *value);
// 删除单个键；键不存在视为成功（ret=1）。
OP_C_API int OP_CALL OpDeleteIni(op_handle handle, const wchar_t *file_name, const wchar_t *section,
                                 const wchar_t *key);
// 删除整个节（含节内全部键）；节不存在视为成功。
OP_C_API int OP_CALL OpDeleteIniSection(op_handle handle, const wchar_t *file_name, const wchar_t *section);
// 枚举节名/键名，返回 "a|b|c"（与文件列表同风格）；文件不存在返回空串。
// EnumIniKey 的 section 传空串 = 枚举全文所有键（去重保序）。
OP_C_API const wchar_t *OP_CALL OpEnumIniSection(op_handle handle, const wchar_t *file_name);
OP_C_API const wchar_t *OP_CALL OpEnumIniKey(op_handle handle, const wchar_t *file_name, const wchar_t *section);

// ---- 组合键（P1 新增 2026-10-15）：形如 "ctrl+alt+a" / "shift+f1" / "win+d" ----
OP_C_API int OP_CALL OpKeyPressHotkey(op_handle handle, const wchar_t *combo);

// ---- 窗口 DPI 缩放（P1 新增 2026-10-15）：两位小数字符串，失败返回空串 ----
OP_C_API const wchar_t *OP_CALL OpGetWindowScale(op_handle handle, intptr_t hwnd);

// ---- 进程终止（P1 新增 2026-10-15）----
OP_C_API int OP_CALL OpTerminateProcess(op_handle handle, int pid);
OP_C_API int OP_CALL OpTerminateProcessTree(op_handle handle, int pid);

// ---- 二维码（P1 新增 2026-10-15，OpenCV QRCodeDetector/Encoder 直桥）----
OP_C_API const wchar_t *OP_CALL OpDecodeQRCode(op_handle handle, int x1, int y1, int x2, int y2);
OP_C_API const wchar_t *OP_CALL OpDecodeQRCodeFromFile(op_handle handle, const wchar_t *file_name);
// 生成二维码保存为图片（size<=0 用 256）
OP_C_API int OP_CALL OpCreateQRCode(op_handle handle, const wchar_t *text, const wchar_t *file_name, int size);

// ---- JSON 族（P3 第一批新增 2026-10-16）：无句柄路径直取式，解析 OP 自身 JSON 返回值/用户数据 ----
// 路径语法 "a.b[0].c"（兼容 "a.b.0"），空路径 = 根。失败约定：取值类返 0/空串，写类返回空串。
// 校验文本是否合法 JSON
OP_C_API int OP_CALL OpJsonIsValid(op_handle handle, const wchar_t *json_text);
// 取字符串值；失败/类型不符返回空串
OP_C_API const wchar_t *OP_CALL OpJsonGetString(op_handle handle, const wchar_t *json_text, const wchar_t *path);
// 取数值；返回值 1 成功 0 失败
OP_C_API int OP_CALL OpJsonGetNumber(op_handle handle, const wchar_t *json_text, const wchar_t *path, double *value);
// 取布尔值（value 0/1）；返回值 1 成功 0 失败
OP_C_API int OP_CALL OpJsonGetBool(op_handle handle, const wchar_t *json_text, const wchar_t *path, int *value);
// 数组长度/对象键数；非集合或不存在返回 -1
OP_C_API int OP_CALL OpJsonGetSize(op_handle handle, const wchar_t *json_text, const wchar_t *path);
// 对象键名序列化为 JSON 数组文本；非对象返回空串
OP_C_API const wchar_t *OP_CALL OpJsonGetKeys(op_handle handle, const wchar_t *json_text, const wchar_t *path);
// 写入路径（自动创建中间节点），返回新 JSON 串；失败返回空串
OP_C_API const wchar_t *OP_CALL OpJsonSetString(op_handle handle, const wchar_t *json_text, const wchar_t *path,
                                                const wchar_t *value);
OP_C_API const wchar_t *OP_CALL OpJsonSetNumber(op_handle handle, const wchar_t *json_text, const wchar_t *path,
                                                double value);
OP_C_API const wchar_t *OP_CALL OpJsonSetBool(op_handle handle, const wchar_t *json_text, const wchar_t *path,
                                              int value);
// 数组追加元素（raw_json 为元素文本）；失败返回空串
OP_C_API const wchar_t *OP_CALL OpJsonAppend(op_handle handle, const wchar_t *json_text, const wchar_t *path,
                                             const wchar_t *raw_json);
// 删除对象键或数组元素，返回新 JSON 串；失败返回空串
OP_C_API const wchar_t *OP_CALL OpJsonDelete(op_handle handle, const wchar_t *json_text, const wchar_t *path);

// ---- HTTP 小族（P3 第二项新增 2026-10-16，WinHTTP 系统直连）：对接大模型 API 用 ----
// headers_json 为 JSON 对象文本（如 {"Authorization":"Bearer sk-xxx"}）；timeout<=0 用 30000。
// 非 2xx 也返回响应体（错误 JSON 可见）；传输失败返回空串。
OP_C_API const wchar_t *OP_CALL OpHttpGet(op_handle handle, const wchar_t *url, const wchar_t *headers_json,
                                          int timeout_ms);
OP_C_API const wchar_t *OP_CALL OpHttpPost(op_handle handle, const wchar_t *url, const wchar_t *body,
                                           const wchar_t *headers_json, int timeout_ms);
// 下载到文件（原始字节流式落盘），1 成功 0 失败
OP_C_API int OP_CALL OpHttpDownloadFile(op_handle handle, const wchar_t *url, const wchar_t *file_name,
                                        int timeout_ms);

/* 【YOLO 增强 2026-11-21】文件版 Ex2：从磁盘图片检测并支持过滤/截断。
 * 存在的理由：OpYoloDetectEx2 依赖绑定窗口截图，无窗口环境下无法验证过滤逻辑；
 * 文件版让过滤/截断/JSON 契约可以用真实模型闭环验证。
 * 参数与返回 JSON 同 OpYoloDetectEx2；find_count 输出过滤后条数。 */
OP_C_API const wchar_t *OP_CALL OpYoloDetectFromFileEx2(op_handle handle, const wchar_t *file_name, double conf,
                                                        double iou, const wchar_t *json_options, int *find_count);

/* ---- YOLO 任务维度（批 C 2026-11-22，批 E 2026-11-22 补 Pose/Obb）----
 * 原来只有"检测"。这里补 分类 / 实例分割 / 姿态 / 旋转框 四类任务。
 *
 * 任务由**模型**决定：SetYoloEngine 加载时先读 ONNX metadata 的 task 字段，
 * 读不到再按输出形状推断（也可用 argv "--task=pose|obb|..." 强制）。
 * 因此：
 *   * 返回值 -1 = **模型不支持该任务**（比如拿检测模型调 Segment）—— 不是"没结果"；
 *   * 返回值  0 = 任务支持但**没有结果**；
 *   * 返回值 >0 = 结果条数（分类为候选数，其余为目标数）。
 * 调用方必须把 -1 和 0 分开处理，混用会掩盖"模型选错了"这类问题。
 *
 * YoloClassify：整图分类，top_k<=0 取 5。JSON 按 score 降序：
 *   {"ok":1,"code":0,"task":"classify","returned":K,
 *    "results":[{"class_id":2,"label":"charlie","score":0.71}, ...]}
 *
 * YoloSegment：实例分割。polygon 是掩码**外轮廓**（原图像素坐标，与 bbox 同口径；
 * 可能为空数组 = 掩码面积过小被判为噪声）。mask_area 是原图尺度的掩码像素面积：
 *   {"ok":1,"code":0,"task":"segment","total":N,"returned":N,
 *    "results":[{"class_id":0,"label":"blob","bbox":[x1,y1,x2,y2],"confidence":0.9,
 *                "mask_area":64.0,"polygon":[[x,y],...]}]}
 *
 * YoloPose：姿态估计。keypoints 按模型顺序，坐标为原图像素（含小数）：
 *   {"ok":1,"code":0,"task":"pose","total":N,"returned":N,
 *    "results":[{"class_id":0,"label":"person","bbox":[x1,y1,x2,y2],"confidence":0.9,
 *                "keypoint_count":17,
 *                "keypoints":[{"x":100.5,"y":80.0,"confidence":0.95}, ...]}]}
 *
 * YoloObb：旋转框。angle 为弧度，corners 顺序左上/右上/右下/左下：
 *   {"ok":1,"code":0,"task":"obb","total":N,"returned":N,
 *    "results":[{"class_id":0,"label":"ship","confidence":0.9,
 *                "center":[cx,cy],"size":[w,h],"angle":0.32,"angle_deg":18.3,
 *                "bbox":[x1,y1,x2,y2],"corners":[[x,y],...]}]}
 *
 * YoloGetModelInfo：当前已加载模型的元信息（未加载时 task="none"），
 * 用来在脚本启动时自检"模型选对了没"：
 *   {"ok":1,"task":"pose","task_code":4,"input_width":640,"input_height":640}
 */
OP_C_API const wchar_t *OP_CALL OpYoloClassify(op_handle handle, int x1, int y1, int x2, int y2, int top_k,
                                              int *find_count);
OP_C_API const wchar_t *OP_CALL OpYoloClassifyFromFile(op_handle handle, const wchar_t *file_name, int top_k,
                                                       int *find_count);
OP_C_API const wchar_t *OP_CALL OpYoloSegment(op_handle handle, int x1, int y1, int x2, int y2, double conf, double iou,
                                              int *find_count);
OP_C_API const wchar_t *OP_CALL OpYoloSegmentFromFile(op_handle handle, const wchar_t *file_name, double conf,
                                                      double iou, int *find_count);
OP_C_API const wchar_t *OP_CALL OpYoloPose(op_handle handle, int x1, int y1, int x2, int y2, double conf, double iou,
                                           int *find_count);
OP_C_API const wchar_t *OP_CALL OpYoloPoseFromFile(op_handle handle, const wchar_t *file_name, double conf, double iou,
                                                   int *find_count);
OP_C_API const wchar_t *OP_CALL OpYoloObb(op_handle handle, int x1, int y1, int x2, int y2, double conf, double iou,
                                          int *find_count);
OP_C_API const wchar_t *OP_CALL OpYoloObbFromFile(op_handle handle, const wchar_t *file_name, double conf, double iou,
                                                  int *find_count);
/* YOLO 任务族 Ex2 过滤变体（2026-11-26，对称 OpYoloDetectEx2）：
 * json_options {"class_ids":[],"labels":[],"max_results":N}，class_ids 与 labels 取并集，
 * max_results 按 score/confidence 降序截断；空串 = 不过滤。
 * 非法 options：返回 nullptr（*find_count=0）——与"没结果"（返回合法 JSON、results 为空）
 * 通过返回值是否为 nullptr 区分，与 OpYoloDetectEx2 同一口径。
 * JSON 比旧接口多 total（过滤前）与每条 index；segment/pose 条目多 cx/cy/w/h。 */
OP_C_API const wchar_t *OP_CALL OpYoloClassifyEx2(op_handle handle, int x1, int y1, int x2, int y2, int top_k,
                                                  const wchar_t *json_options, int *find_count);
OP_C_API const wchar_t *OP_CALL OpYoloClassifyFromFileEx2(op_handle handle, const wchar_t *file_name, int top_k,
                                                          const wchar_t *json_options, int *find_count);
OP_C_API const wchar_t *OP_CALL OpYoloSegmentEx2(op_handle handle, int x1, int y1, int x2, int y2, double conf,
                                                 double iou, const wchar_t *json_options, int *find_count);
OP_C_API const wchar_t *OP_CALL OpYoloSegmentFromFileEx2(op_handle handle, const wchar_t *file_name, double conf,
                                                         double iou, const wchar_t *json_options, int *find_count);
OP_C_API const wchar_t *OP_CALL OpYoloPoseEx2(op_handle handle, int x1, int y1, int x2, int y2, double conf,
                                              double iou, const wchar_t *json_options, int *find_count);
OP_C_API const wchar_t *OP_CALL OpYoloPoseFromFileEx2(op_handle handle, const wchar_t *file_name, double conf,
                                                      double iou, const wchar_t *json_options, int *find_count);
OP_C_API const wchar_t *OP_CALL OpYoloObbEx2(op_handle handle, int x1, int y1, int x2, int y2, double conf, double iou,
                                             const wchar_t *json_options, int *find_count);
OP_C_API const wchar_t *OP_CALL OpYoloObbFromFileEx2(op_handle handle, const wchar_t *file_name, double conf,
                                                     double iou, const wchar_t *json_options, int *find_count);
OP_C_API const wchar_t *OP_CALL OpYoloGetModelInfo(op_handle handle);

/* ---- YOLO 模型平台（2026-11-23）----
 * 命名模型注册表（⚠ 单推理会话）：可注册多份模型配置，推理始终走当前 active 模型；
 * 热切换（UseModel）= 用该配置重载同一会话，不是多会话并行。
 * LoadModel 支持 .onnx 明文与 OPYMOD01 加密包（从 argv 读 --password=xxx，密码不含空格）；
 * 加密包在内存中解密后直接建会话，明文不落临时文件。同名重复加载 = 替换。
 * *ret：1 成功；0 失败（retjson 里 "error" 说明原因：file_not_found / password_required /
 * decrypt_failed / load_failed）。
 * ReleaseModel 的 name 为空串 = 释放全部。
 */
OP_C_API const wchar_t *OP_CALL OpYoloLoadModel(op_handle handle, const wchar_t *name, const wchar_t *path,
                                               const wchar_t *argv, int *ret);
OP_C_API int OP_CALL OpYoloUseModel(op_handle handle, const wchar_t *name);
OP_C_API int OP_CALL OpYoloReleaseModel(op_handle handle, const wchar_t *name);
OP_C_API const wchar_t *OP_CALL OpYoloListModels(op_handle handle);
OP_C_API const wchar_t *OP_CALL OpYoloListDevices(op_handle handle);
OP_C_API int OP_CALL OpYoloEncryptModel(op_handle handle, const wchar_t *src_path, const wchar_t *dst_path,
                                        const wchar_t *password);
OP_C_API int OP_CALL OpYoloDecryptModel(op_handle handle, const wchar_t *src_path, const wchar_t *dst_path,
                                        const wchar_t *password);

/* ---- 汇编模块（批 D 2026-11-22；59 批 2026-11-23 补齐 Assemble/Disassemble）----
 * AsmCall：在 hwnd 所属进程执行 code_hex 机器码并取返回值；hwnd=0 表示当前进程。
 *   code_hex 形如 "48 C7 C0 2A 00 00 00 C3"（需自带 ret），支持 "??" 占位（按 int3 填充）。
 *   成功 {"ok":1,"code":0,"ret_hex":"2A","ret":42}；失败 {"ok":0,"code":-1,"error":"..."}。
 *   纯 BlackBone + Win32，无新依赖；执行完立即释放可执行内存。
 * Assemble：汇编文本 -> 机器码（keystone 静态链入）。arch 32/64，0 = 当前进程位数。
 *   数字字面量：裸数字为**十进制**，十六进制用 0x 前缀（keystone 原 radix=16 的坑已修）。
 *   成功 {"ok":1,"code":0,"size":7,"count":1,"hex":"B8 2A 00 00 00 C3"}；hex 可直接喂 AsmCall。
 * Disassemble：机器码 -> 汇编文本（capstone 静态链入）。
 *   address 十六进制可带 0x（空串=0），count<=0 = 全部解完，arch 同上。
 *   成功 {"ok":1,"code":0,"mode":64,"count":2,"insns":[{"addr":"...","bytes":"...","mnemonic":"...","op_str":"..."}]}。
 *   ⚠ arch 必须给对：用 64 位模式解 32 位代码会静默出错码，不做自动猜测。
 * 两个接口失败一律返回 nullptr + JSON 带 error，不返回半成品。
 */
OP_C_API const wchar_t *OP_CALL OpAsmCall(op_handle handle, intptr_t hwnd, const wchar_t *code_hex, int timeout_ms,
                                          int *ret);
OP_C_API const wchar_t *OP_CALL OpAssemble(op_handle handle, const wchar_t *asm_text, int arch, int *ret);
OP_C_API const wchar_t *OP_CALL OpDisassemble(op_handle handle, const wchar_t *bytes_hex, const wchar_t *address,
                                              int count, int arch, int *ret);

/* ===== 音频音量（2026-11-21，WASAPI 会话级 + 系统级）=====
 * 设计见 docs/2026-11/音量模块_方案_20261121.md。
 *
 * 语义区分（误用率最高）：
 *   volume（滑块值）与出声大小无直接关系；判断"有没有声音"要看 peak。
 *   found=false = 该 PID 无音频会话，不等于没声音。
 *
 * 返回 JSON：{"ok":1,"code":0,"found":true,"pid":123,"muted":false,"playing":true,
 *            "volume":0.75,"peak":0.34,"error":""}
 * code: 0 成功 / -1 无音频设备 / -2 COM 或激活失败 / -3 枚举失败 / -4 参数非法 / -5 设置失败
 *
 * 无状态（DLL 不缓存 COM 指针，每次重新枚举），峰值保持留给调用方。
 */
OP_C_API const wchar_t *OP_CALL OpAudioQueryWindow(op_handle handle, long long hwnd);
OP_C_API const wchar_t *OP_CALL OpAudioQueryPid(op_handle handle, int pid);
/* 纯取窗口所属 PID（不碰 COM）。失败返回 0。 */
OP_C_API int OP_CALL OpAudioGetPidFromHwnd(op_handle handle, long long hwnd);
/* 设置会话音量/静音。返回 0 成功，负数为错误码（见上）。 */
OP_C_API int OP_CALL OpAudioSetSessionVolume(op_handle handle, int pid, double volume);
OP_C_API int OP_CALL OpAudioSetSessionMute(op_handle handle, int pid, int muted);
/* 系统主音量 / 静音。 */
OP_C_API const wchar_t *OP_CALL OpAudioGetSystemVolume(op_handle handle);
OP_C_API int OP_CALL OpAudioSetSystemVolume(op_handle handle, double volume);
OP_C_API int OP_CALL OpAudioSetSystemMute(op_handle handle, int muted);

/* ===== 内存直操作二期：识别入口的内存版（2026-11-21）=====
 * 设计见 docs/2026-11/内存直操作二期_全家桶_方案_20261121.md
 *
 * 与屏幕版的唯一区别是"图从哪来"：
 *   屏幕版 x1..y2 是客户区坐标；内存版 x1..y2 是**图像内坐标**（相对 img: 句柄左上角）。
 *   其余参数逐字相同；出参坐标也是图像内坐标。
 *   区域传 (0,0,0,0) 表示**整张图**。
 *
 * 实现直接复用屏幕版（只把截屏换成从句柄取图、偏移清零），
 * 所以行为严格一致。句柄无效时返回与"截屏失败"相同的默认值。
 */
OP_C_API const wchar_t *OP_CALL OpOcrFromMemEx2(op_handle handle, const wchar_t *image_handle, int x1, int y1,
                                                 int x2, int y2, const wchar_t *color, double sim);
OP_C_API const wchar_t *OP_CALL OpOcrAutoColorFromMemEx2(op_handle handle, const wchar_t *image_handle, int x1,
                                                          int y1, int x2, int y2, const wchar_t *color, double sim,
                                                          int *find_count);
OP_C_API int OP_CALL OpFindPicFromMem(op_handle handle, const wchar_t *image_handle, int x1, int y1, int x2, int y2,
                                      const wchar_t *files, const wchar_t *delta_color, double sim, int dir, int *x,
                                      int *y);
OP_C_API const wchar_t *OP_CALL OpFindPicExFromMem(op_handle handle, const wchar_t *image_handle, int x1, int y1,
                                                     int x2, int y2, const wchar_t *files, const wchar_t *delta_color,
                                                     double sim, int dir);
OP_C_API int OP_CALL OpFindColorFromMem(op_handle handle, const wchar_t *image_handle, int x1, int y1, int x2, int y2,
                                        const wchar_t *color, double sim, int dir, int *x, int *y);
OP_C_API const wchar_t *OP_CALL OpFindColorExFromMem(op_handle handle, const wchar_t *image_handle, int x1, int y1,
                                                      int x2, int y2, const wchar_t *color, double sim, int dir);
OP_C_API const wchar_t *OP_CALL OpGetColorFromMem(op_handle handle, const wchar_t *image_handle, int x, int y);
OP_C_API int OP_CALL OpCmpColorFromMem(op_handle handle, const wchar_t *image_handle, int x, int y,
                                       const wchar_t *color, double sim);
OP_C_API int OP_CALL OpGetColorNumFromMem(op_handle handle, const wchar_t *image_handle, int x1, int y1, int x2, int y2,
                                          const wchar_t *color, double sim);
OP_C_API int OP_CALL OpFindMultiColorFromMem(op_handle handle, const wchar_t *image_handle, int x1, int y1, int x2,
                                              int y2, const wchar_t *first_color, const wchar_t *offset_color,
                                              double sim, int dir, int *x, int *y);
OP_C_API const wchar_t *OP_CALL OpFindMultiColorExFromMem(op_handle handle, const wchar_t *image_handle, int x1, int y1,
                                                           int x2, int y2, const wchar_t *first_color,
                                                           const wchar_t *offset_color, double sim, int dir);
OP_C_API const wchar_t *OP_CALL OpFindColorBlockExFromMem(op_handle handle, const wchar_t *image_handle, int x1,
                                                           int y1, int x2, int y2, const wchar_t *color, double sim,
                                                           int count, int height, int width);
OP_C_API const wchar_t *OP_CALL OpYoloDetectFromMem(op_handle handle, const wchar_t *image_handle, int x1, int y1,
                                                     int x2, int y2, double conf, double iou, int *find_count);
OP_C_API const wchar_t *OP_CALL OpYoloDetectFromMemEx2(op_handle handle, const wchar_t *image_handle, int x1, int y1,
                                                        int x2, int y2, double conf, double iou,
                                                        const wchar_t *json_options, int *find_count);
/* ===== 时间轴层（批 E 2026-11-22）：录制 / 回放 / 监听 / 主从同步 =====
 *
 * 采集入口挂在**每个输入原语的后端出口**，所以 Down/Up 级、Click 级、KeyPressStr、
 * DragPath 等全部覆盖；一次 LeftClick 会录成 down+up 两条（回放才能复原按了几下）。
 *
 * 坐标系：录的是**客户区坐标**（与 Mouse 各 API 同口径）。录制与回放必须落在
 * 同一个绑定窗口上；未绑定时坐标 = 屏幕坐标，语义不同。
 *
 * 录制文件：JSONL，一行一个事件，字段固定：
 *   {"t":12.340,"type":"mouse_button","vk":0,"x":300,"y":200,"wheel":0,"flags":4}
 *   type  : mouse_move / mouse_button / mouse_wheel / key / key_char
 *   t     : 相对录制起点的毫秒数（回放按 t/speed 等比缩放）
 *   flags : mouse_button 用 MOUSEEVENTF_*（0x0002/0x0004/…）
 *           mouse_wheel 用 MOUSEEVENTF_WHEEL(0x0800)/HWHEEL(0x1000)
 *           key 用 KEYEVENTF_KEYUP(0x0002)
 *           key_char 用 KEYEVENTF_UNICODE(0x0004)，此时 x 字段存字符码
 *
 * 返回值约定（与既有 API 一致：0 失败 / 非 0 成功，*ret 出参另给细节）：
 *   OpInputSyncEnable  *ret 1 成功
 *   OpSetInputMonitor  *ret 1 成功
 *   OpInputRecord      *ret START=1|0；STOP=写入条数
 *   OpInputPlayback    LOAD *ret=事件条数, 返回 JSON；START *ret=1 放完/0 没东西可放；
 *                      STOP/FREE *ret=1
 *   OpInputSyncLink    *ret 1 建立/取消成功、0 失败
 */

/* 监听回调看到的事件。字段顺序固定，改动即 ABI 变更。
 * 与 include/libop.h 的 op::op_input_event_view 逐字段一致（同一份布局，两处入口共用）。 */
typedef struct op_input_event_view {
    double t;  /* 相对录制起点的毫秒数（未录制时为 0） */
    int type;  /* 0=mouse_move 1=mouse_button 2=mouse_wheel 3=key 4=key_char */
    long vk;
    long x;    /* 客户区坐标；key_char 事件里复用为字符码 */
    long y;
    long wheel;
    long flags; /* MOUSEEVENTF_* / KEYEVENTF_* */
} op_input_event_view;

/* 回调在**调用方线程**同步触发。回调里不要再调输入 API（会被旁路护栏挡掉，
 * 不崩溃但那部分输入不录）。user 原样回传。 */
typedef void (OP_CALL *op_input_monitor_callback)(const op_input_event_view *event, void *user);

/* 采集开关：0 关闭（同时结束正在进行的录制）/ 1 打开。默认关闭。 */
OP_C_API int OP_CALL OpInputSyncEnable(op_handle handle, int enable, int *ret);
/* 设置监听回调；callback 为 NULL 取消监听。 */
OP_C_API int OP_CALL OpSetInputMonitor(op_handle handle, op_input_monitor_callback callback, void *user, int *ret);
/* 录制。action 0=START（path 为空自动生成 input_record_YYYYmmdd_HHMMSS.jsonl）1=STOP。
 * START 时返回 path；已在录制时 START 返回 0 且不截断前一段。
 * STOP 时 *ret = 写入事件条数（0 = 确实没产生输入，不是出错）。 */
OP_C_API const wchar_t *OP_CALL OpInputRecord(op_handle handle, int action, const wchar_t *path, int *ret);
/* 取最近一次录制（或正在录制）的文件路径；没录过返回空串。 */
OP_C_API const wchar_t *OP_CALL OpInputRecordGetPath(op_handle handle);
/* 系统级采集（录**真人**键鼠操作，2026-12-10）。
 * 与 OpInputRecord 的区别：OpInputRecord 只看得见 OP 自己调用的输入 API；
 * 本接口装的是 WH_MOUSE_LL/WH_KEYBOARD_LL 低级钩子，用户在任何窗口里的操作都能录。
 * 采集到的事件与 OpInputRecord 同一事件模型/同一条总线，回放与监听自动可用。
 *
 *   action 0 = START：path 非空时同时落盘到该 JSONL。
 *   action 1 = STOP ：*ret = 采到的事件条数。
 *   action 2 = STATE：返回 JSON {"ok":1,"running":0|1,"events":N,
 *                     "injected_skipped":N,"poll_added":N,"hooks_installed":N,...}
 * 注入事件默认不录（避免边放边录自激）；用 OpInputRecordSystemEx 的
 * {"capture_injected":1} 打开。 */
OP_C_API const wchar_t *OP_CALL OpInputRecordSystem(op_handle handle, int action, const wchar_t *path, int *ret);
/* 细粒度选项版。opts 为 UTF-8 JSON：{"capture_injected":0,"capture_keyboard":1,
 * "poll_interval_ms":8,"poll_min_distance":2}。非法/缺省字段取默认值。
 * START 返回 {"ok":1} 或 {"ok":0,"error":"..."}；STOP 返回 {"ok":1,"events":N,"path":"..."}。 */
OP_C_API const wchar_t *OP_CALL OpInputRecordSystemEx(op_handle handle, int action, const wchar_t *path,
                                                      const wchar_t *opts, int *ret);
/* 回放轨迹补点开关（Catmull-Rom，默认开）。0=关（逐点照放）/1=开。*ret 返回生效值。 */
OP_C_API int OP_CALL OpSetPlaybackSmooth(op_handle handle, int enable, int *ret);
/* 查询轨迹补点开关：返回 0/1。 */
OP_C_API int OP_CALL OpGetPlaybackSmooth(op_handle handle);
/* 回放。action 0=LOAD 1=START 2=STOP 3=FREE。
 *   LOAD  : *ret = 事件条数；JSON {"ok":1,"events":N,"bound":0|1,"path":"..."}
 *           ⚠ bound=0 表示当前没绑定窗口，坐标按屏幕语义回放，与录制时不同。
 *   START : 同步回放到结束（或被 STOP）；*ret = 1 放完 / 0 没东西可放。
 *   STOP  : 请求停止（下一次事件边界生效）；FREE : 释放已装载事件。
 * speed<=0 视为 1.0；loop<=0 视为 1。 */
OP_C_API const wchar_t *OP_CALL OpInputPlayback(op_handle handle, int action, const wchar_t *path, double speed,
                                                int loop, int *ret);
/* 主从同步：把 master 实例产生的输入事件**异步**投递到 slave 实例。
 * enable 1=建立/改绑、0=取消（master 必须确实是当前 master，否则返回 0）。
 * 投递是异步且**可丢弃**的：队列满（256）时丢事件而不阻塞主实例——迟到的点击会点错地方。
 * master==slave 会被拒绝（自己投自己会自我放大）。 */
OP_C_API int OP_CALL OpInputSyncLink(op_handle handle, int master, int slave, int enable, int *ret);
/* 主从链路诊断：{"ok":1,"enabled":0|1,"master":N,"as_master_of":N,"as_slave_of":N,
 *               "async_dropped":N,"queue":N} */
OP_C_API const wchar_t *OP_CALL OpInputSyncStatus(op_handle handle);

/* 诊断（跨模块唯一性）：返回输入事件总线内部状态的标识指针。
 * 两个模块（op_c_api_x64.dll / op_x64.dll）拿到的指针**必须相同**；
 * 不同就说明进程里存在多份 InputEventBus 单例（静态变量按模块各一份），
 * 表现为"录制看得见、回放 STOP 看不见"。仅供测试与排障，业务不应依赖。 */
OP_C_API const void *OP_CALL OpInputBusIdentity(op_handle handle);

/* ============================ 系统信息（批次 C 2026-12-10）============================
 * 对齐 dx 的"系统"分类。失败约定：数值类写 -1，字符串类返回空串，别用空串判断"没取到"
 * 和"取到空"的去区分——真取不到时 *ret 也是 0。
 * 高危组（ExitOs / SetUAC）会写日志审计；SetUAC 改注册表需重启才生效。 */

/* 是否 64 位系统。*ret=1 是 / 0 否。 */
OP_C_API int OP_CALL OpIs64Bit(op_handle handle, int *ret);
/* 系统类型：0=未知 1=Win7 2=Win8 3=Win8.1 4=Win10 5=Win11 100=Server。
 * 注：Win10 1909 及以上 build 与 Win11 的判定靠 build>=22000。 */
OP_C_API int OP_CALL OpGetOsType(op_handle handle, int *ret);
/* 系统 build 号（如 18363）。 */
OP_C_API int OP_CALL OpGetOsBuildNumber(op_handle handle, int *ret);
/* CPU 使用率 0~100。首次调用采样约 200ms；后续按两次调用间隔计算。 */
OP_C_API double OP_CALL OpGetCpuUsage(op_handle handle, int *ret);
/* 物理内存：总量/可用量（MB），使用率 0~100。*ret=1 成功。 */
OP_C_API int OP_CALL OpGetMemoryUsage(op_handle handle, int *total_mb, int *avail_mb, int *used_percent, int *ret);
/* CPU 架构编号：0=未知 1=x86 2=x64 3=ARM/ARM64。 */
OP_C_API int OP_CALL OpGetCpuType(op_handle handle, int *ret);
/* CPU 品牌串。返回调用方需 OpFreeString。 */
OP_C_API const wchar_t *OP_CALL OpGetCpuBrand(op_handle handle);
/* 逻辑核数。 */
OP_C_API int OP_CALL OpGetCpuCount(op_handle handle, int *ret);
/* 系统盘型号 / 固件版本 / 序列号。取不到返回空串。 */
OP_C_API const wchar_t *OP_CALL OpGetDiskModel(op_handle handle);
OP_C_API const wchar_t *OP_CALL OpGetDiskReversion(op_handle handle);
OP_C_API const wchar_t *OP_CALL OpGetDiskSerial(op_handle handle);
/* 常用目录：0=当前工作目录 1=模块目录 2=系统目录 3=Windows 目录。 */
OP_C_API const wchar_t *OP_CALL OpGetDir(op_handle handle, int type);
/* 系统区域设置（如 "zh-CN"）。 */
OP_C_API const wchar_t *OP_CALL OpGetLocale(op_handle handle);
/* 设置调用线程的区域设置（接受 "2052" 或 "zh-CN"）。*ret=1 成功；GetLocale 返回当前线程语言 ID。 */
OP_C_API int OP_CALL OpSetLocale(op_handle handle, const wchar_t *locale, int *ret);
/* 网络时间，格式 "YYYY-MM-DD HH:MM:SS"（本地时区）。默认走 time.windows.com:123（SNTP）；
 * time_server 可写 "host" 或 "host:port"。需网络；超时 2 秒后返回空串。 */
OP_C_API const wchar_t *OP_CALL OpGetNetTime(op_handle handle);
OP_C_API const wchar_t *OP_CALL OpGetNetTimeByTimeServer(op_handle handle, const wchar_t *time_server);
/* 电源/屏保：只对**当前线程**生效（SetThreadExecutionState 的语义）。
 * 所以后台线程调一次救不了主线程的睡眠——在真正跑任务的那个线程上调。
 * DisablePowerSave / DisableScreenSave / DisableCloseDisplayAndSleep / EnablePowerSave 均 *ret=1 成功。 */
OP_C_API int OP_CALL OpDisablePowerSave(op_handle handle, int *ret);
OP_C_API int OP_CALL OpDisableScreenSave(op_handle handle, int *ret);
OP_C_API int OP_CALL OpDisableCloseDisplayAndSleep(op_handle handle, int *ret);
OP_C_API int OP_CALL OpEnablePowerSave(op_handle handle, int *ret);
/* 字体平滑：CheckFontSmooth *ret 1=开 / 0=关 / -1=失败；
 * CheckFontSmoothType *ret 1=标准 / 2=ClearType / -1=失败；SetFontSmooth enable 非 0 开启。 */
OP_C_API int OP_CALL OpCheckFontSmooth(op_handle handle, int *ret);
OP_C_API int OP_CALL OpSetFontSmooth(op_handle handle, int enable, int *ret);
OP_C_API int OP_CALL OpCheckFontSmoothType(op_handle handle, int *ret);
/* 系统硬件虚拟化支持（Intel VT-x / AMD-V）。*ret=1 支持。 */
OP_C_API int OP_CALL OpIsSurrpotVt(op_handle handle, int *ret);
/* 关 UAC：enable 1=关闭（EnableLUA=0）0=开启。写 HKLM 需管理员，*ret=1 已写入但**需重启生效**。 */
OP_C_API int OP_CALL OpSetUAC(op_handle handle, int enable, int *ret);
/* 注销/关机/重启/休眠/睡眠：0=注销 1=关机 2=重启 3=休眠 4=睡眠。
 * ⚠ 高危：调用会真的执行。*ret=1 表示请求已发起（不代表机器已经关掉）。
 * 休眠/睡眠走 powrprof!SetSuspendState，注销/关机/重启走 ExitWindowsEx（失败会自动提权重试一次）。
 * type 必须是 0~4，越界直接返回 0 且不执行任何关机动作。 */
OP_C_API int OP_CALL OpExitOs(op_handle handle, int type, int *ret);
/* 显示器数量。 */
OP_C_API int OP_CALL OpGetDmCount(op_handle handle, int *ret);
/* 设置"进程退出线程"标志位（仅存到实例里，OP 不消费）。 */
OP_C_API int OP_CALL OpSetExitThread(op_handle handle, int enable, int *ret);
/* 释放引用（C API 侧无引用计数模型，当前为空操作，不影响实例生命周期）。*ret=1。 */
OP_C_API int OP_CALL OpReleaseRef(op_handle handle, int *ret);

/* ================= 批次 E（2026-12-10）：内存类型化搜索 4 + 进程管理侧 5 ================= */
/* 类型化搜索：把值序列化成小端特征码（大写十六进制、无分隔符）后走与 OpFindDataEx 完全相同的
 * 扫描器 —— 分块、跨块漏检、区域保护判定、range 表达式全部一致，因此 **step/count/返回值
 * 语义与 OpFindDataEx 逐字相同**：
 *   addr_range —— "start-end" 十六进制范围；传 NULL/空串 = 全部已提交可读区。
 *   step       —— 步长，<=0 视为 1。
 *   count      —— 命中上限，<=0 用默认 1024。
 *   返回       —— "addr|addr|..." 大写十六进制；未命中或参数非法返回空串。
 * hwnd=0 表示本进程（与其它 Op* 内存接口一致，而不是"当前绑定窗口"）。
 * 整数 type 口径同 OpReadInt：0=i32 1=i16 2=i8 3=i64 4=u32 5=u16 6=u8；越界返回空串并写日志。
 * 负数按二进制补码截断：OpFindInt(..., 0, -1, ...) 搜的是 "FFFFFFFF"。 */
OP_C_API const wchar_t *OP_CALL OpFindInt(op_handle handle, intptr_t hwnd, const wchar_t *addr_range, int type,
                                         long long value, int step, int count);
/* float 按 IEEE-754 位模式搜（1.0f → "0000803F"）；注意 C API 只能收 double，
 * 内部强转成 float 后再取位模式，因此 "恰好等于某个 float 的 double" 才会命中。 */
OP_C_API const wchar_t *OP_CALL OpFindFloat(op_handle handle, intptr_t hwnd, const wchar_t *addr_range, double value,
                                           int step, int count);
OP_C_API const wchar_t *OP_CALL OpFindDouble(op_handle handle, intptr_t hwnd, const wchar_t *addr_range, double value,
                                            int step, int count);
/* 字符串搜索：type 0=ANSI/GBK（本机代码页） 1=UTF-16LE 2=UTF-8；特征码**含结尾 0**。
 * 空串直接返回空串并写日志（空特征码会退化成"匹配一切"）。
 * 上限：特征码受搜素器 256 字节上限约束 → UTF-16 最多 127 字符、UTF-8/ANSI 最多 255 字节。 */
OP_C_API const wchar_t *OP_CALL OpFindString(op_handle handle, intptr_t hwnd, const wchar_t *addr_range,
                                            const wchar_t *value, int type, int step, int count);

/* 查询地址所在虚拟内存区域（对应 Win32 VirtualQueryEx），返回 JSON：
 * {"ok":1,"base":"HEX","size":n,"state":n,"protect":n,"type":n}，失败 {"ok":0}。
 * address 支持 <module.dll> / [addr+offset] 表达式（与其它内存接口同口径）。 */
OP_C_API const wchar_t *OP_CALL OpVirtualQueryEx(op_handle handle, intptr_t hwnd, const wchar_t *address);
/* 释放内存（对应 VirtualFreeEx）。free_type 传 0 用 MEM_RELEASE 口径，此时 size 强制为 0
 * （MEM_RELEASE 要求 dwSize==0，传非 0 会被系统拒绝）；要 MEM_DECOMMIT 请显式传 0x4000。
 * 返回 1=成功 0=失败。hwnd=0 作用在本进程内存上 —— 传错地址会真的解映射，测试请只用自建缓冲。 */
OP_C_API int OP_CALL OpFreeProcessMemory(op_handle handle, intptr_t hwnd, const wchar_t *address, long size,
                                        int free_type);
/* 目标进程某模块导出函数的地址（大写十六进制串）。module 形如 "kernel32.dll"/"user32"，
 * api 是 PE 导出表的裸名（"GetProcAddress"，不带 @序号）。hwnd=0 为本进程。
 * 取不到（模块未加载/无此导出/目标进程不可读）返回空串并写日志。 */
OP_C_API const wchar_t *OP_CALL OpGetRemoteApiAddress(op_handle handle, intptr_t hwnd, const wchar_t *module,
                                                     const wchar_t *api);
/* 目标进程命令行（含 exe 路径与参数）；hwnd=0 返回本进程命令行。
 * 远程走 NtQueryInformationProcess(ProcessCommandLineInformation)，失败退到 PEB 手动解析；
 * 两条都失败返回空串（调用方不能把空串当成"没有命令行"这个确定结论）。 */
OP_C_API const wchar_t *OP_CALL OpGetCommandLine(op_handle handle, intptr_t hwnd);

/* ⚠ 与 dx 的 OpenProcess **语义不同**：本接口不返回也不保留任何进程句柄（调用方拿不到、
 * 也不会被缓存），只回答"能不能以 PROCESS_VM_READ|PROCESS_VM_WRITE|PROCESS_VM_OPERATION 打开"，
 * 返回 1=能 0=不能，目标 pid 经出参带回（失败置 0）。hwnd=0 即本进程（恒 1）。
 * 需要真正的句柄请走 C++ 侧 blackbone::Process::Attach。 */
OP_C_API int OP_CALL OpOpenProcess(op_handle handle, intptr_t hwnd, int *pid);
/* ========================= 批次 E 结束 ========================= */

#ifdef __cplusplus
}
#endif
