cmake_minimum_required(VERSION 3.10)

# 测试目标必须与 libop 用同一档 C++ 标准。
# 起因：hook/SharedFrame.h 本轮由 HookCapture.cpp 抽成 header-only、并被测试直接 include，
# 而它用了 std::span。libop 侧编译时带 /std:c++20（随依赖链传播），本目录的测试目标没有，
# 于是出现 "C2039: span 不是 std 的成员" —— 库编得过去、测试编不过。
# 测试与库不同标准是长期隐患：库能用的设施测试用不了，这类头文件就永远无法进回归。
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  set(OP_GTEST_STATIC_TRIPLET "x64-windows-static")
else()
  set(OP_GTEST_STATIC_TRIPLET "x86-windows-static")
endif()

set(OP_GTEST_STATIC_OK FALSE)
set(OP_GTEST_INCLUDE_DIR "")
set(OP_GTEST_LINK_LIBS "")
set(OP_VCPKG_INSTALLED_DIR "")

if(DEFINED VCPKG_INSTALLED_DIR)
  set(OP_VCPKG_INSTALLED_DIR "${VCPKG_INSTALLED_DIR}")
elseif(DEFINED _VCPKG_INSTALLED_DIR)
  set(OP_VCPKG_INSTALLED_DIR "${_VCPKG_INSTALLED_DIR}")
elseif(DEFINED ENV{VCPKG_ROOT})
  set(OP_VCPKG_INSTALLED_DIR "$ENV{VCPKG_ROOT}/installed")
elseif(DEFINED CMAKE_TOOLCHAIN_FILE)
  get_filename_component(_op_toolchain_dir "${CMAKE_TOOLCHAIN_FILE}" DIRECTORY)
  get_filename_component(_op_vcpkg_scripts_dir "${_op_toolchain_dir}" DIRECTORY)
  get_filename_component(_op_vcpkg_root "${_op_vcpkg_scripts_dir}" DIRECTORY)
  set(OP_VCPKG_INSTALLED_DIR "${_op_vcpkg_root}/installed")
endif()

if(OP_VCPKG_INSTALLED_DIR)
  file(TO_CMAKE_PATH "${OP_VCPKG_INSTALLED_DIR}" OP_VCPKG_INSTALLED_DIR)
  set(OP_GTEST_STATIC_ROOT "${OP_VCPKG_INSTALLED_DIR}/${OP_GTEST_STATIC_TRIPLET}")
  set(OP_GTEST_STATIC_INCLUDE "${OP_GTEST_STATIC_ROOT}/include")
  set(OP_GTEST_STATIC_LIB_RELEASE "${OP_GTEST_STATIC_ROOT}/lib/gtest.lib")

  if(EXISTS "${OP_GTEST_STATIC_INCLUDE}/gtest/gtest.h"
     AND EXISTS "${OP_GTEST_STATIC_LIB_RELEASE}")
    set(OP_GTEST_INCLUDE_DIR "${OP_GTEST_STATIC_INCLUDE}")
    set(OP_GTEST_LINK_LIBS "${OP_GTEST_STATIC_LIB_RELEASE}")
    set(OP_GTEST_STATIC_OK TRUE)
    message(STATUS "Using static GoogleTest: ${OP_GTEST_STATIC_LIB_RELEASE}")
  endif()
endif()

if(NOT OP_GTEST_STATIC_OK)
  find_package(GTest CONFIG REQUIRED)
  set(OP_GTEST_LINK_LIBS GTest::gtest)
endif()

set(OP_HAS_OPENCV_SOURCES FALSE)
set(OP_OPENCV_INCLUDE_DIR "")
set(OP_OPENCV_LIBS "")
if(NOT DEFINED OPENCV_LIB_SUFFIX)
  set(OPENCV_LIB_SUFFIX "500")
endif()

function(_op_find_static_lib _op_out_var _op_lib_dir _op_lib_name)
  set(_op_candidates
    "${_op_lib_dir}/${_op_lib_name}.lib"
    "${_op_lib_dir}/lib${_op_lib_name}.a"
    "${_op_lib_dir}/${_op_lib_name}.a"
  )
  foreach(_op_candidate IN LISTS _op_candidates)
    if(EXISTS "${_op_candidate}")
      set(${_op_out_var} "${_op_candidate}" PARENT_SCOPE)
      return()
    endif()
  endforeach()
  set(${_op_out_var} "" PARENT_SCOPE)
endfunction()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../libop/opencv/TemplateMatcher.h"
   AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../libop/opencv/TemplateMatcher.cpp")
  set(_op_opencv_root "")
  if(DEFINED OPENCV_ROOT)
    set(_op_opencv_root "${OPENCV_ROOT}")
  elseif(DEFINED ENV{OPENCV_ROOT})
    set(_op_opencv_root "$ENV{OPENCV_ROOT}")
  endif()

  if(NOT _op_opencv_root STREQUAL "")
    file(TO_CMAKE_PATH "${_op_opencv_root}" _op_opencv_root)
    set(OP_OPENCV_INCLUDE_DIR "${_op_opencv_root}/include")
    # 静态库目录随工具集版本命名（vc17/vc18），存在哪个用哪个。
    set(_op_opencv_toolset_subdirs "vc18" "vc17")
    set(_op_opencv_lib_dir "")
    foreach(_op_toolset IN LISTS _op_opencv_toolset_subdirs)
      if(CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(_op_candidate_dir "${_op_opencv_root}/x64/${_op_toolset}/staticlib")
      else()
        set(_op_candidate_dir "${_op_opencv_root}/x86/${_op_toolset}/staticlib")
      endif()
      if(IS_DIRECTORY "${_op_candidate_dir}")
        set(_op_opencv_lib_dir "${_op_candidate_dir}")
        break()
      endif()
    endforeach()

    set(_op_required_lib_names
      "opencv_calib${OPENCV_LIB_SUFFIX}"
      "opencv_objdetect${OPENCV_LIB_SUFFIX}"
      "opencv_stereo${OPENCV_LIB_SUFFIX}"
      "opencv_features${OPENCV_LIB_SUFFIX}"
      "opencv_imgcodecs${OPENCV_LIB_SUFFIX}"
      "opencv_imgproc${OPENCV_LIB_SUFFIX}"
      "opencv_geometry${OPENCV_LIB_SUFFIX}"
      "opencv_flann${OPENCV_LIB_SUFFIX}"
      "opencv_core${OPENCV_LIB_SUFFIX}"
      "libclapack"
      "libjpeg-turbo"
      "libpng"
      "zlib"
    )

    set(_op_expected_libs "")
    set(_op_all_libs_exist TRUE)
    foreach(_op_lib_name IN LISTS _op_required_lib_names)
      _op_find_static_lib(_op_lib_path "${_op_opencv_lib_dir}" "${_op_lib_name}")
      if(_op_lib_path STREQUAL "")
        set(_op_all_libs_exist FALSE)
      else()
        list(APPEND _op_expected_libs "${_op_lib_path}")
      endif()
    endforeach()

    if(EXISTS "${OP_OPENCV_INCLUDE_DIR}/opencv2/core.hpp" AND _op_all_libs_exist)
      set(OP_HAS_OPENCV_SOURCES TRUE)
      set(OP_OPENCV_LIBS ${_op_expected_libs})
      message(STATUS "OpenCV tests enabled via manual static libraries: ${_op_opencv_lib_dir}")
    else()
      message(WARNING "OpenCV source adapter exists but required OpenCV headers or libraries were not found. Skipping OpenCV tests.")
    endif()
  else()
    message(WARNING "OpenCV source adapter exists but OPENCV_ROOT is not set. Skipping OpenCV tests.")
  endif()
endif()

# 时间轴模块的测试只在模块本身被编时存在（x86 关掉）。
if(OP_BUILD_INPUT_TIMELINE)
  set(_op_timeline_tests
    "input_timeline_batch_test.cpp"
    "input_timeline_bus_test.cpp")
else()
  set(_op_timeline_tests "")
endif()
if(OP_BUILD_INPUT_TIMELINE)
  set(_op_timeline_bus_sources
    "../libop/input/InputEvent.cpp"
    "../libop/input/InputEventBus.cpp")
else()
  set(_op_timeline_bus_sources "")
endif()

set(OP_TEST_SOURCES
  "main.cpp"
  "test_support.cpp"
  "handle_compat_test.cpp"
  "op_algorithm_windows_test.cpp"
  "mouse_keyboard_test.cpp"
  "mouse_trajectory_test.cpp"
  "image_color_test.cpp"
  "capture_mode_test.cpp"
  "wgc_test.cpp"
  "ocr_test.cpp"
  "ocr_ex2_test.cpp"
  # 点阵 OCR 精确匹配位打包（2026-12-12）：_bin_ocr 快路径的等价性与回落/缓存失效
  "ocr_bitpack_test.cpp"
  # P1 FindStr 增强 + P3 OCR 耗时自省（2026-11-21）：多目标/正则/模糊匹配，
  # 字符级精确范围，以及 det/cls/rec 分项计时。
  "find_str_batch_test.cpp"
  # P4 图像句柄注册表（2026-11-21，内存直操作一期地基）。
  "image_registry_test.cpp"
  # YOLO 增强（2026-11-21）：Ex2 过滤/截断与 JSON 契约。
  "yolo_ex2_test.cpp"
  # 音频音量（2026-11-21，WASAPI 会话级 + 系统级）
  "audio_test.cpp"
  # 内存直操作二期（2026-11-21）：识别入口的内存版
  "mem_image_test.cpp"
  # 图像零拷贝借用视图（2026-12-10，找图提效）：所有权契约 + 反向验证。
  "image_borrow_test.cpp"
  # 找图灰度/积分图缓存（2026-12-13，perf5）：命中计数 + 四条失效路径。
  "image_gray_sum_cache_test.cpp"
  # 灰度+积分图 AVX2 内核 vs SSE2 内核逐字节对拍（2026-12-13 perf6）。
  "gray_sum_avx2_test.cpp"
  "yolo_test.cpp"
  "yolo_task_test.cpp"
  # YOLO 任务族 Ex2 过滤变体（2026-11-26）：classify/segment/pose/obb 的过滤/截断/JSON 契约
  "yolo_task_ex2_test.cpp"
  "utils_test.cpp"
  # C API 覆盖收口（2026-11-21）：补齐 10 个"无任何端到端调用证据"的导出
  # （二维码三件套 / GetWindowScale / TerminateProcess 两兄弟 / OcrAutoColor 系列 / AutoOcrLine / KeyPressHotkey）。
  "c_api_coverage_test.cpp"
  # 并发安全基线（2026-11-21）：多句柄、同句柄、同 OCR 引擎三条并发路径。
  "concurrency_test.cpp"
  "concurrency_batch_test.cpp"
  "memory_search_test.cpp"
  "memory_readwrite_test.cpp"
  "window_state_test.cpp"
  # W1a：EnumWindowInternal（filter 0-31 共 32 分支 switch）特征化测试。
  # 自建窗口树 + 精确集合/成员资格断言，把 32 种行为组合的现状钉死，
  # 供 W1b 表驱动重构前后对拍（含「进程版 filter=1 不递归」「case16 强制桌面」等历史怪癖）。
  "window_enum_test.cpp"
  # P1 文件模块功能测试（2026-10-15 新增）：Op*File* 全家临时目录真实读写流程。
  "file_api_test.cpp"
  # 批 A（2026-12-10 新增）：INI 读写全家 —— 回环、大小写不敏感、注释保留、幂等删除、枚举顺序。
  "ini_api_test.cpp"
  # 批 A（2026-12-10 新增）：RGB2BGR/BGR2RGB 红蓝互换，与 OpHex2RGB 交叉验证 + 反向（非恒等）。
  "color_convert_test.cpp"
  # 系统信息族（批次 C 2026-12-10）
  "system_api_test.cpp"
  # 批 B（2026-12-10）：窗口枚举补齐（按 pid / super spec / 深度 / 父窗口）+ 鼠标模拟方式、
  # 指针精确、鼠标速度。窗口断言全部用自建窗口树；指针加速用例强制成对还原系统设置。
  "window_input_batchb_test.cpp"
  "system_net_time_real_test.cpp"
  "crypto_draw_test.cpp"
  "draw_batch_test.cpp"
  # UIA 元素层（批 H 2026-11-23）
  "uia_test.cpp"
  "asm_batch_test.cpp"
  # 字库模块修复（第六十一批 2026-11-23）：int16 溢出、空名覆盖、批量原子性、单条删除。
  "dict_batch_test.cpp"
  # 批 F（2026-12-11）：OCR 参数微调 8 项 —— 每个参数都要"改值 → 结果变 → 改回 → 复原"，
  # 并断言 OcrLastProfile 的 JSON 能读回。走 C API 导出层（与用户脚本同一入口）。
  "ocr_tuning_test.cpp"
  # DPI 上下文一致性（第六十二批 2026-11-23）：DPI 不感知目标窗口上区域/坐标与截帧同口径。
  "dpi_context_test.cpp"
  # 时间轴层（批 E 2026-11-22）：录制 / 回放 / 监听 / 主从同步。
  # 全部走 C API 导出层 + 自建测试窗口（windows 绑定），不产生全局鼠标移动。
  # x86 下该模块不编，测试同步摘掉。
  ${_op_timeline_tests}
  # 系统级输入采集（真人操作录制，2026-12-10 第八批）
  "system_input_recorder_test.cpp"
  "trajectory_resample_test.cpp"
  # P2 第二十二批（2026-10-15）：内存三件套 + 模块列表，全部走本进程闭环。
  "memory_ext_test.cpp"
  # 批次 E（2026-12-10）：内存类型化搜索（FindInt/Float/Double/String）+ 进程管理侧
  # （VirtualQueryEx/FreeProcessMemory/RemoteApiAddress/CommandLine/OpenProcess）。
  # 搜索类断言全部"种进自建 VirtualAlloc 页 + 命中地址精确相等 + 改值必须搜不到"。
  "memory_typo_test.cpp"
  # 批次 E 遗留补齐（2026-12-13）：上面 9 个 API 的**跨进程**分支端到端。
  # 靶子 = plain_carrier.exe --memmark 自报的 64KB「已知布局」靶页（布局契约见
  # scripts/plain_carrier.cpp 顶部，期望值在测试侧独立硬编码）。
  "memory_remote_test.cpp"
  # P2 第二十三批（2026-10-15）：图像变换 OpCvRotate/OpCvFlip，非对称小图四角像素级断言。
  "cv_transform_test.cpp"
  # P2 第二十四批（2026-10-16）：卡屏检测 OpIsDisplayDead，动画窗口建在工作线程泵消息。
  "display_dead_test.cpp"
  # P2 第二十五批（2026-10-16）：鼠标光标图像 OpGetCursorImage，Base64 解码校验 BMP 头。
  "cursor_image_test.cpp"
  # P2 第二十六批（2026-10-16）：OCR 预热 OpOcrWarmup，显式引擎初始化 + 幂等断言。
  "ocr_warmup_test.cpp"
  # P3 第一批（2026-10-16）：JSON 族 OpJson* 11 接口，路径直取 + 写回往返 + 空句柄。
  "json_value_test.cpp"
  # P3 第二项（2026-10-16）：HTTP 小族 OpHttp* 3 接口，进程内嵌 WinSock 回环服务器。
  "http_request_test.cpp"
  # inject_dll 失败上报（2026-09-28 真机暴露：DllInjector 的 -1~-7 被透传，
  # 而对外约定 0=失败非 0=成功 ⇒ 永远无法上报失败）。本测试只注入本进程已加载模块，无需外部进程。
  # run_app(mode=1) 工作目录推导（2026-09-28 真机暴露：裸文件名被截成目录 →
  # CreateProcessW ERROR_DIRECTORY(267) ⇒ mode=1 必失败）。RunAppPath.h 为 header-only
  # 纯函数，边界用例零副作用；另 2 条端到端真起 notepad 并在收尾 taskkill。
  "run_app_path_test.cpp"
  "process_inject_test.cpp"
  "hook_capture_test.cpp"
  # H14/H20：注入侧导出护栏与"每会话一次"诊断开关都是纯函数（ExportGuard.h / HookDiagnostics.h
  # 均为 header-only），直接编入即可，无需链 op_com 的导出。
  "hook_export_guard_test.cpp"
  # 共享帧读/写链路（SharedFrame.h 为 header-only 纯函数）。这些实现原先住在
  # HookCapture.cpp 的匿名命名空间里，而该文件依赖 blackbone 编不进测试进程，
  # 于是「撕裂帧判据 + 共享内存容量判据」长期零覆盖 —— 本轮搬到 SharedFrame.h 后可测。
  "shared_frame_test.cpp"
  # 32 位 hook 导出名解析（HookExportName.h）。32 位 dll 的 __stdcall 导出名带 `_Name@N`
  # 修饰，而 blackbone 的 GetExport 只做精确名匹配 -> 32 位目标上所有依赖注入的显示模式
  # 绑定失败（实测蜀门 client.exe）。纯函数 + 真实 PE 产物双层判据。
  "hook_export_name_test.cpp"
  "algorithm_test.cpp"
  # VNC 地址自动发现 + VMware 自动发现（2026-12-09）：纯函数层（端口spec 解析/命中）
  # 零副作用可精确断言；端到端层在无 viewer/VMware 时 SKIP，但"找不到必须干净返回 false"
  # 这一侧永远要验证 —— 那是消费侧最怕的误报来源。
  "vnc_addr_test.cpp"
  # 共享字库（2026-12-09）：命名共享内存的段级契约 + 真字库往返。
  "shared_dict_test.cpp"
  # VMware 绑定（2026-12-09 阶段一 #1）：grab 策略矩阵 + 客户机画面窗口定位。
  # 后者用自建窗口树做替身，"绑错窗口截到工具栏"不依赖本机是否装有 VMware。
  "vmware_bind_test.cpp"
  # 窗口假激活（2026-12-09 阶段一 #5.2，dx.public.fake.window.min 等价）：
  # decideFakeActive 的消息改写矩阵。opWndProc 在被注入进程里跑，宿主无法把 hook
  # 装到自己身上，所以判定逻辑抽成纯函数，这是唯一能确定性验证的切面。
  "fake_active_test.cpp"
  # DirectML EP（2026-12-09 阶段一 #3）：--device 解析矩阵 + "DML 不可用时回退 CPU"。
  # 本机 ORT 是 CPU-only 版，GPU 路径跑不出来，故确定性验证钉在解析与回退语义上。
  "dml_device_test.cpp"
  # dx 注入方式选项 + winhook 自注入引导记录（2026-12-09 阶段四 #9）：
  # display 串拆分/选项拒绝矩阵 + 共享段记录布局与校验。真注入在 hook_capture_test.cpp。
  "hook_self_inject_test.cpp"
  # VNC 加密原语（2026-12-09 阶段三 #6）：已知答案向量（DES 向量 / 盐串 / 位反转）
  # 全是纯计算，判据必须精确到字节 —— 密码算错时客户端只是"握手失败"，排查成本极高。
  "vnc_crypto_test.cpp"
  # VNC 帧解码器（2026-12-09 阶段三 #6）：raw/hextile/ZRLE 三条路径 + 越界/截断拒绝。
  # 编码错位的表现是"画面花屏但不报错"，只能靠逐像素比对钉死。
  "vnc_codec_test.cpp"
  # VNC 绑定端到端（2026-12-09 阶段三 #6）：进程内起最小 RFB 3.8 服务端，
  # 走完 绑定 → 取色 → 鼠标/键盘事件 → 解绑 全链路；另覆盖端点串/选项解析矩阵。
  "vnc_bind_test.cpp"
  # C API「null-handle 契约」冒烟：256 个导出里只有极少数进过 gtest，
  # 一旦某 API 忘了 null 检查 / 异常护栏 / 把内部负错误码透出去，回归网抓不到。
  # 本文件由 scripts/gen_c_api_null_handle_test.py 从 include/op_c_api.h 生成，勿手改。
  "c_api_null_handle_test.cpp"
  # COM late-binding 出参封送（ComVariant.h，header-only）。COM 是易语言/VBScript/PowerShell
  # 的真实入口，09-19 连续两个 late-binding 出参 bug 都出在「VT_BYREF|VT_I4 要写穿、
  # VT_BYREF|VT_VARIANT 要解一层」上，而这些判据原先住在 OpAutomation.cpp 的匿名命名空间
  # （依赖 ATL，测试链不进去）→ 长期零覆盖。抽出后可直接编入。
  "com_variant_test.cpp"
  "../libop/base/Utils.cpp"
  "../libop/base/Environment.cpp"
  "../libop/base/AutomationModes.cpp"
  # display 串选项解析（dx.inject=...）与 winhook 引导记录编解码：纯逻辑，
  # 而 op_com 只导出 op.def 里的符号，测试链不到 -> 与 DxCaptureCommon 同一做法编入本目标。
  "../libop/hook/DisplayBindOptions.cpp"
  "../libop/hook/HookSelfInject.cpp"
  "../libop/window/WindowLayout.cpp"
  "../libop/input/mouse/CursorShape.cpp"
  # WinMouse/WinKeyboard 直接级单测（D2 空句柄防护等）；op_com 是 SHARED 只导出
  # op.def 符号，内部 C++ 类链不进去，与 CursorShape 同一做法直接编入本目标。
  "../libop/input/mouse/WinMouse.cpp"
  # WinMouse.cpp 的消息级模拟分支要问 op::internal::sim_message_mode()（批 B 2026-12-10）。
  # 该定义住在 libop/op/OpInput.cpp，而 OpInput.cpp 依赖整个 Op 运行时、编不进本目标，
  # 于是把它拆到 sim_mode_state.cpp（只有原子开关 + 加速原值），
  # 库与测试共用同一份实现，避免 LNK2019。
  "../libop/input/sim_mode_state.cpp"
  "../libop/input/keyboard/KeyboardBackend.cpp"
  "../libop/input/keyboard/WinKeyboard.cpp"
  # 时间轴层（批 E 2026-11-22）：WinMouse/KeyboardBackend 出口调 emit_input_event，
  # 而这两个 .cpp 被直接编进本目标（op_com 只导出 op.def 里的符号），
  # 所以总线实现也必须编进来，否则 LNK2019。x86 关掉时间轴时同样摘掉。
  ${_op_timeline_bus_sources}
  # 系统级输入采集器（2026-12-10 第八批）：与上面同理，直接编进测试目标，
  # 这样测试可以不经 DLL 调用 start/stop 与事件转换逻辑。
  "../libop/input/SystemInputRecorder.cpp"
  "../libop/input/TrajectoryResample.cpp"
  # InputEvent.cpp 的 JSONL 解析走 json/JsonValue（录制文件可能被人工编辑，容忍空格/
  # 字段顺序比手写解析更实际），所以 JsonValue.cpp 也要编进来。
  "../libop/json/JsonValue.cpp"
  # 批次 E（2026-12-10）：类型化搜索的特征码序列化是纯函数（PatternInt/PatternFloat/
  # PatternDouble/PatternString），要对着精确十六进制期望值单测。op_com 只导出 op.def
  # 里的符号，OpMemoryEx.cpp 又只有 <string>/<Windows.h> 依赖，因此直接编入本目标。
  "../libop/memory/OpMemoryEx.cpp"
  # 交换链格式白名单是纯函数（GetImageBufferFormat / CopyImageData），但 op_com 是 SHARED
  # 且只导出 op.def 里的符号，测试链接不到 -> 与 OpenCv 测试同一做法：直接编入本目标。
  "../libop/hook/DxCaptureCommon.cpp"
  # 点阵 OCR 精确匹配位打包（2026-12-12）：ocr_bitpack_test.cpp 直接构造
  # ImageSearchAlgorithms 并调其 bin_ocr / 私有 _colbits，这些都不是 op.def 导出符号。
  # 本文件只依赖 base/Utils.h（其中的 setlog 调用已被注释掉），不引入额外链接依赖。
  "../libop/image/ImageSearchAlgorithms.cpp"
  # 灰度+积分图 AVX2 内核（2026-12-13 perf6）：与 libop 侧是同一份源文件，测试目标也直接
  # 编它（op_test 是显式源列表，不链接 libop 静态库）。下面必须在本目录作用域**再设一次**
  # /arch:AVX2 —— set_source_files_properties 是按路径字符串匹配的，libop 目录里设的
  # "image/GraySumAvx2.cpp" 与这里的 "../libop/image/GraySumAvx2.cpp" 不是同一个键。
  "../libop/image/GraySumAvx2.cpp"
  "${OP_COM_I_C}"
)

if(MSVC)
  set_source_files_properties("../libop/image/GraySumAvx2.cpp" PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
endif()
# x64-only end-to-end regression for SSE2 SAD lane reduction.
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  list(APPEND OP_TEST_SOURCES "image_sad_reduction_test.cpp")
endif()
set_source_files_properties("${OP_COM_I_C}" PROPERTIES GENERATED TRUE)

if(OP_HAS_OPENCV_SOURCES AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/opencv_test.cpp")
  list(APPEND OP_TEST_SOURCES
    "opencv_test.cpp"
    "../libop/opencv/OpenCvHelpers.cpp"
    "../libop/opencv/TemplateMatcher.cpp"
  )
endif()

# 批 D（2026-12-10）：图像句柄池端到端 —— 落盘造图 → OpCvImread → GetInfo/GetData 像素校验
# → Clone 独立 → 陈旧句柄必须失败（反向断言）→ FromBuffer 往返 → 上限拒绝 → 中文路径。
# 依赖 OpenCV（测试侧自己用 cv::imencode 造 BMP 并逐字节对拍），故与 opencv_test 同门槛。
if(OP_HAS_OPENCV_SOURCES AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/cv_handle_test.cpp")
  list(APPEND OP_TEST_SOURCES "cv_handle_test.cpp")
endif()

# 批 D-2b（2026-12-10）：12 个句柄化 OpenCV 接口端到端 —— 逐像素对拍 + 反向断言
# （非法句柄/错误通道数/越界坐标必须失败）+ 失败不动输出句柄 + 坏 spec 不画半个图元。
if(OP_HAS_OPENCV_SOURCES AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/cv_handle_ops_test.cpp")
  list(APPEND OP_TEST_SOURCES "cv_handle_ops_test.cpp")
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/keypad/edit_control_keypad_test.cpp")
  list(APPEND OP_TEST_SOURCES "keypad/edit_control_keypad_test.cpp")
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/keypad/keypad_message_test.cpp")
  list(APPEND OP_TEST_SOURCES "keypad/keypad_message_test.cpp")
endif()

add_executable(op_test)
target_sources(op_test PRIVATE ${OP_TEST_SOURCES})
# VncAddr 的实现住在 libop/net/VncAddr.cpp，但它不在 op_com/op_c_api 的导出面里
# （只有 op::Op::VncFindAddr / EnumVm 两个包装进 lib），测试要直接测 op::net 的纯函数
# 与枚举函数，所以把实现 .cpp 再编一份进测试进程（同 shared_frame 的 header-only 思路）。
target_sources(op_test PRIVATE "${PROJECT_SOURCE_DIR}/libop/net/VncAddr.cpp"
                               "${PROJECT_SOURCE_DIR}/libop/ocr/SharedDict.cpp"
                               # 批 F（2026-12-11）：Dictionary.h 的读写要走 tuning::dict_pwd()，
                               # 而 tuning 的实现在 ocr/OcrTuning.cpp（不在 op_x64 的导出面上），
                               # 测试进程要直连实现才链得上（同 SharedDict 的做法）。
                               "${PROJECT_SOURCE_DIR}/libop/ocr/OcrTuning.cpp"
                               "${PROJECT_SOURCE_DIR}/libop/net/VmwareBind.cpp"
                               "${PROJECT_SOURCE_DIR}/libop/hook/FakeActiveRule.cpp"
                               # --device 解析：纯逻辑、无 onnxruntime 头依赖，
                               # 编一份进测试进程即可直接测（库里的同名符号不可见）。
                               "${PROJECT_SOURCE_DIR}/libop/onnx/DmlDevice.cpp"
                               # VNC 纯函数族（2026-12-10，阶段三 #6）：端点解析 / 帧解码 /
                               # 加密原语都不在 op_com 的导出面上，测试必须直连实现。
                               # 注意 VncCodec.cpp 自带 inflate（不依赖 zlib.h），所以这份
                               # 重复编译不需要额外 include 目录。
                               "${PROJECT_SOURCE_DIR}/libop/net/vnc/VncBindSpec.cpp"
                               # VncTransport.cpp 只为 ParseEndpoint（端点解析）而编：
                               # VncBindSpec 依赖它把 URL 拆成语义化端点。
                               "${PROJECT_SOURCE_DIR}/libop/net/vnc/VncTransport.cpp"
                               "${PROJECT_SOURCE_DIR}/libop/net/vnc/VncCodec.cpp"
                               "${PROJECT_SOURCE_DIR}/libop/net/vnc/VncCrypto.cpp")
target_compile_definitions(op_test PRIVATE _UNICODE UNICODE _CMAKE_BUILD)
# 与 libop 保持同一份时间轴开关（WinMouse/KeyboardBackend 直接被编进本目标）。
if(OP_BUILD_INPUT_TIMELINE)
  target_compile_definitions(op_test PRIVATE OP_BUILD_INPUT_TIMELINE=1)
else()
  target_compile_definitions(op_test PRIVATE OP_BUILD_INPUT_TIMELINE=0)
endif()
if(DEFINED OP_ARCH_DEFINITION AND NOT OP_ARCH_DEFINITION STREQUAL "")
  target_compile_definitions(op_test PRIVATE "${OP_ARCH_DEFINITION}")
endif()
if(enable_wgc)
  target_compile_definitions(op_test PRIVATE OP_ENABLE_WGC)
endif()

target_include_directories(op_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${PROJECT_SOURCE_DIR}/include"
  "${PROJECT_SOURCE_DIR}/libop"
  "${PROJECT_SOURCE_DIR}/libop/runtime"
  "${PROJECT_SOURCE_DIR}/libop/window"
  "${PROJECT_SOURCE_DIR}/libop/image"
  "${PROJECT_SOURCE_DIR}/libop/ocr"
  "${PROJECT_SOURCE_DIR}/libop/opencv"
  "${OP_COM_GENERATED_DIR}"
  "${BLACKBONE_INCLUDE_DIR}"
  "${BLACKBONE_INCLUDE_DIR}/3rd_party"
)
if(OP_GTEST_INCLUDE_DIR)
  target_include_directories(op_test PRIVATE "${OP_GTEST_INCLUDE_DIR}")
endif()

target_link_libraries(op_test PRIVATE ${op_com} ${op_c_api} ${OP_GTEST_LINK_LIBS} dinput8.lib dxguid.lib dwmapi.lib shlwapi.lib
    # 音频音量模块：AudioTest.StaHostKeepsComUsableAfterCalls 需要直接 CoCreateInstance IMMDeviceEnumerator
    mmdevapi.lib)

if(OP_HAS_OPENCV_SOURCES)
  target_include_directories(op_test PRIVATE ${OP_OPENCV_INCLUDE_DIR})
  target_link_libraries(op_test PRIVATE ${OP_OPENCV_LIBS})
endif()

# 图形捕获真机载体（独立进程）：真 D3D9 / D3D11 / OpenGL 交换链 + 四象限纯色画面。
# tests/ 里其余窗口载体都是纯 GDI（FillRect），DisplayHook 的 Present / EndScene /
# wglSwapBuffers detour 从未被真正触发过；本目标为 hook_capture_test.cpp 提供可复现的渲染目标。
add_executable(dx_carrier "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/dx_carrier.cpp")
target_compile_definitions(dx_carrier PRIVATE _UNICODE UNICODE)
target_link_libraries(dx_carrier PRIVATE d3d9.lib d3d11.lib dxgi.lib dinput8.lib dxguid.lib opengl32.lib user32.lib gdi32.lib)
# 与 op_test 生成到同一目录，测试侧运行时按 exe 同目录查找（不做编译期路径传递：
# 窄字符串宏无法构造 std::wstring，反斜杠路径还会被当成转义序列）。
add_dependencies(op_test dx_carrier)

# 素载体：只依赖 user32/gdi32，**不导入** d3d9/d3d11/dinput8/opengl32。
# dx_carrier 静态导入这些库，"目标尚未加载它们"的前提永远不成立 → op 的按需模块加载
# （ApiResolver on-demand）在它身上没法验证；本目标提供那条路径唯一的干净靶子。
add_executable(plain_carrier "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/plain_carrier.cpp")
target_compile_definitions(plain_carrier PRIVATE _UNICODE UNICODE)
target_link_libraries(plain_carrier PRIVATE user32.lib gdi32.lib)
add_dependencies(op_test plain_carrier)

add_test(NAME op_test COMMAND op_test)
set_tests_properties(op_test
  PROPERTIES ENVIRONMENT "PATH=$<TARGET_FILE_DIR:${op_com}>;$<TARGET_FILE_DIR:${op_c_api}>;$ENV{PATH}")

if(CMAKE_CL_64)
  install(TARGETS op_test DESTINATION "${PROJECT_SOURCE_DIR}/bin/x64")
else()
  install(TARGETS op_test DESTINATION "${PROJECT_SOURCE_DIR}/bin/x86")
endif()

set(OP_DEBUG_SOURCES
  "debug_runner/main_test.cpp"
)
if(OP_HAS_OPENCV_SOURCES AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/debug_runner/main_test.cpp")
  add_executable(op_debug)
  target_sources(op_debug PRIVATE ${OP_DEBUG_SOURCES})
  target_compile_definitions(op_debug PRIVATE _UNICODE UNICODE _CMAKE_BUILD)
  target_include_directories(op_debug PRIVATE
    "${PROJECT_SOURCE_DIR}/include"
    "${PROJECT_SOURCE_DIR}/libop"
    "${PROJECT_SOURCE_DIR}/libop/runtime"
    "${PROJECT_SOURCE_DIR}/libop/window"
    "${PROJECT_SOURCE_DIR}/libop/image"
    "${PROJECT_SOURCE_DIR}/libop/ocr"
    "${PROJECT_SOURCE_DIR}/libop/opencv"
  )
  target_link_libraries(op_debug PRIVATE ${op_com})

  set_target_properties(op_debug PROPERTIES
    VS_DEBUGGER_WORKING_DIRECTORY "$<TARGET_FILE_DIR:op_debug>"
    VS_DEBUGGER_COMMAND_ARGUMENTS "smoke"
  )

  if(CMAKE_CL_64)
    install(TARGETS op_debug DESTINATION "${PROJECT_SOURCE_DIR}/bin/x64")
  else()
    install(TARGETS op_debug DESTINATION "${PROJECT_SOURCE_DIR}/bin/x86")
  endif()
endif()
