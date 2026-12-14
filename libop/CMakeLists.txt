cmake_minimum_required(VERSION 3.10)

# libop 的源码使用 C++20 设施：std::span 分布在 hook/SharedFrame.h、hook/D3D10Capture.cpp、
# hook/D3D11Capture.cpp、capture/backends/GdiCapture.cpp、capture/backends/HookCapture.cpp、
# capture/sources/MemoryImageSource.cpp 等。
#
# 根 CMakeLists 只设了 CMAKE_CXX_STANDARD 17 —— 此前 libop 能拿到 /std:c++20，靠的是依赖链
# （OpenCV 等）带进来的 cxx_std_20 compile feature 把它顶上去。这份依赖很脆：生成器或策略
# 一变（实测 CMake 4.3 重新生成后）就会真的落在 -std:c++17 上，表现为
#   warning STL4038: The contents of <span> are available only with C++20 or later.
#   error C2039: "span": 不是 "std" 的成员
# 源码看着完全正常、却整片编不过。此处显式声明，不再依赖传播。
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(OP_HAS_OPENCV FALSE)
set(OP_OPENCV_INCLUDE_DIR "")
set(OP_OPENCV_LIB_DIR "")
set(OP_OPENCV_LINK_LIBS "")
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

set(_op_opencv_root "")
if(DEFINED OPENCV_ROOT)
  set(_op_opencv_root "${OPENCV_ROOT}")
elseif(DEFINED ENV{OPENCV_ROOT})
  set(_op_opencv_root "$ENV{OPENCV_ROOT}")
endif()

if(NOT _op_opencv_root STREQUAL "")
  file(TO_CMAKE_PATH "${_op_opencv_root}" _op_opencv_root)
  set(OP_OPENCV_INCLUDE_DIR "${_op_opencv_root}/include")
  # H26: CMAKE_SIZEOF_VOID_P 在部分生成器/早期 configure 阶段尚未定义，裸比较会走 else
  # 分支被误判成 x86 -> 选到不存在的 x86 OpenCV 库目录（报错信息还是"找不到库"，很难回到这里）。
  # 与根 CMakeLists.txt 同款加 DEFINED 保护。
  if(DEFINED CMAKE_SIZEOF_VOID_P AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(_op_opencv_arch_dir "x64")
  else()
    set(_op_opencv_arch_dir "x86")
  endif()
  set(_op_opencv_lib_dir_candidates
    "${_op_opencv_root}/${_op_opencv_arch_dir}/vc18/staticlib"
    "${_op_opencv_root}/${_op_opencv_arch_dir}/vc17/staticlib"
    "${_op_opencv_root}/${_op_opencv_arch_dir}/vc16/staticlib"
  )
  foreach(_op_opencv_lib_dir_candidate IN LISTS _op_opencv_lib_dir_candidates)
    if(EXISTS "${_op_opencv_lib_dir_candidate}")
      set(OP_OPENCV_LIB_DIR "${_op_opencv_lib_dir_candidate}")
      break()
    endif()
  endforeach()
  if(OP_OPENCV_LIB_DIR STREQUAL "")
    list(GET _op_opencv_lib_dir_candidates 0 OP_OPENCV_LIB_DIR)
  endif()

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
    _op_find_static_lib(_op_lib_path "${OP_OPENCV_LIB_DIR}" "${_op_lib_name}")
    if(_op_lib_path STREQUAL "")
      set(_op_all_libs_exist FALSE)
      message(WARNING "OpenCV library not found: ${_op_lib_name} (.lib/.a) in ${OP_OPENCV_LIB_DIR}")
    else()
      list(APPEND _op_expected_libs "${_op_lib_path}")
    endif()
  endforeach()

  if(EXISTS "${OP_OPENCV_INCLUDE_DIR}/opencv2/core.hpp" AND _op_all_libs_exist)
    set(OP_HAS_OPENCV TRUE)
    set(OP_OPENCV_LINK_LIBS ${_op_expected_libs})
    message(STATUS "OpenCV enabled via manual static libraries: ${OP_OPENCV_LIB_DIR}")
  else()
    message(WARNING "OPENCV_ROOT is set but required OpenCV headers or libraries were not found. Continuing without OpenCV support.")
  endif()
endif()

set(OP_CAPTURE_SOURCES
  "binding/BindingSession.cpp"
  "capture/FrameInfo.cpp"
  "capture/ICaptureBackend.cpp"
  "capture/sources/MemoryImageSource.cpp"
  "capture/backends/GdiCapture.cpp"
  "capture/backends/DxgiCapture.cpp"
  "capture/backends/HookCapture.cpp"
  # VNC 远端屏幕后端（2026-12-09，阶段三 #6）：帧来自 RFB 会话而非本地 DC。
  "capture/backends/VncCapture.cpp"
)
if(enable_wgc)
  list(APPEND OP_CAPTURE_SOURCES "capture/backends/WgcCapture.cpp")
endif()

# 时间轴模块（x64 才编）：事件定义 + 总线。关闭时连 InputEvent.h 的类型都不进构建。
# 注意：必须放在下方 set(OP_INPUT_SOURCES ...) 之后（list(APPEND) 依赖它已存在）。

set(OP_INPUT_SOURCES
  "input/mouse/WinMouse.cpp"
  # 模拟方式/指针精确的进程级状态（批 B 2026-12-10）。WinMouse.cpp 被 tests 目标直接编入，
  # 状态若住在 op/OpInput.cpp 里就会 LNK2019 —— 拆成独立单元后库与测试共用同一份实现。
  "input/sim_mode_state.cpp"
  "input/mouse/DxMouse.cpp"
  "input/mouse/CursorShape.cpp"
  "input/keyboard/KeyboardBackend.cpp"
  "input/keyboard/WinKeyboard.cpp"
  "input/keyboard/DxKeyboard.cpp"
  # VNC 输入（RFB PointerEvent/KeyEvent，2026-12-09，阶段三 #6）
  "input/keyboard/VncKeyboard.cpp"
  "input/mouse/VncMouse.cpp"
  # 时间轴层（批 E 2026-11-22）：进程级输入事件总线 + JSONL 编解码。
  # 总线必须编进 libop：录制钩子挂在各输入后端里，后端就在这个库里。
  # x86 下整个时间轴模块关闭（OP_BUILD_INPUT_TIMELINE=OFF，见上方 124-126 行），
  # 连事件类型定义一起不编；x64 下照常编入（含真人录制钩子）。
)

# ---- 时间轴模块源文件（OP_BUILD_INPUT_TIMELINE 才编）----
# 2026-12-12 合并修正：原先这几行被放在 set(OP_INPUT_SOURCES ...) **之前**，被后者的
# set() 整体覆盖，导致 InputEventBus 所有符号在链接期 LNK2019。必须放在后面。
if(OP_BUILD_INPUT_TIMELINE)
  list(APPEND OP_INPUT_SOURCES
    "input/InputEvent.cpp"
    "input/InputEventBus.cpp"
    # master 侧真人录制（第八批 2026-12-10）：系统级 WH_KEYBOARD_LL/WH_MOUSE_LL 采集
    # + 轨迹重采样。只在时间轴开启时编，x86 下整模块不参与构建。
    "input/SystemInputRecorder.cpp"
    "input/TrajectoryResample.cpp")
endif()

set(OP_HOOK_SOURCES
  "hook/ApiResolver.cpp"
  "hook/D3D9Capture.cpp"
  "hook/D3D10Capture.cpp"
  "hook/D3D11Capture.cpp"
  "hook/D3D12Capture.cpp"
  "hook/DisplayHook.cpp"
  "hook/DisplayBindOptions.cpp"
  "hook/HookSelfInject.cpp"
  "hook/DxCaptureCommon.cpp"
  "hook/FakeActiveRule.cpp"
  "hook/InputHook.cpp"
  "hook/InputHookClient.cpp"
  "hook/HookExport.cpp"
  "hook/MinHookRuntime.cpp"
  "hook/OpenGLCapture.cpp"
)

set(OP_KIERO2_SOURCES
  "../3rd_party/kiero2/kiero_intern.cpp"
  "../3rd_party/kiero2/kiero_d3d9.cpp"
  "../3rd_party/kiero2/kiero_d3d10.cpp"
  "../3rd_party/kiero2/kiero_d3d11.cpp"
  "../3rd_party/kiero2/kiero_d3d12.cpp"
  "../3rd_party/kiero2/kiero_opengl.cpp"
)

# 局部启用 C++20: 只覆盖确实使用 C++20 的内部实现,避免影响 public C API、
# COM/IDL 生成代码、三方源码以及尚未改造的捕获路径。
set(OP_LOCAL_CXX20_SOURCES
  "binding/BindingSession.cpp"
  "capture/sources/MemoryImageSource.cpp"
  "capture/backends/GdiCapture.cpp"
  "capture/backends/HookCapture.cpp"
  "hook/D3D10Capture.cpp"
  "hook/D3D11Capture.cpp"
)
if(enable_wgc)
  list(APPEND OP_LOCAL_CXX20_SOURCES "capture/backends/WgcCapture.cpp")
endif()

set(OP_BASE_SOURCES
  "base/AutomationModes.cpp"
  "base/DpiContext.cpp"
  "base/Utils.cpp"
  "base/Environment.cpp"
  "base/WindowsVersion.cpp"
)

set(OP_WINDOW_SOURCES
  "window/DllInjector.cpp"
  "window/WindowProcess.cpp"
  "window/WindowService.cpp"
  "window/WindowState.cpp"
  "window/WindowText.cpp"
  "window/WindowLayout.cpp"
)

set(OP_IMAGE_SOURCES
  "image/ImageSearchAlgorithms.cpp"
  # 灰度+积分图的 AVX2 内核（2026-12-13 perf6）：单独翻译单元，单独 /arch:AVX2。
  # 见下方 set_source_files_properties —— 绝不能给整个 libop 加这个开关。
  "image/GraySumAvx2.cpp"
  "image/ImageSearchService.cpp"
  # 音频音量（2026-11-21，WASAPI 会话级 + 系统级）
  "audio/AudioService.cpp"
)

# HTTP 远程后端已移除（2026-11-26）：OCR 的 HttpOcrEngine、YOLO 的 HttpYoloEngine
# 及旧 ANSI HttpClient.h/.cpp 死代码全部删除；内置 ONNX 为唯一引擎（远程别名 init
# 显式拒绝）。network/HttpRequest.cpp 是通用 HTTP 小族（OpHttp.cpp 用），保留。
# 2026-10-16：HttpRequest.cpp（P3 第二项 HTTP 小族，WinHTTP 宽字符版）入构建。
set(OP_NETWORK_SOURCES
  "network/HttpRequest.cpp"
  # VNC 地址自动发现 + VMware 自动发现（2026-12-09，阶段二 #4/#5）
  "net/VncAddr.cpp"
  # VMware 绑定：grab 策略 + 客户机画面窗口定位（2026-12-09，阶段一 #1）
  "net/VmwareBind.cpp"
  # VNC 绑定（2026-12-09，阶段三 #6）：承载层 + RFB 客户端 + 编码 + 认证 + 端点解析
  "net/vnc/VncTransport.cpp"
  "net/vnc/VncCrypto.cpp"
  "net/vnc/VncCodec.cpp"
  "net/vnc/RfbClient.cpp"
  "net/vnc/VncBindSpec.cpp"
)

# ---- ONNX Runtime 可用性探测（特意放在源列表之前：列表要据此裁剪）--------------
# 背景：x86 构建时 Microsoft 不发布 32 位 onnxruntime 包，而 OnnxOcrEngine.cpp /
# OnnxYoloEngine.cpp 无条件 include <onnxruntime_cxx_api.h>，缺头文件 = 编译不过。
# 故按「位数匹配」探测：找不到就 OP_HAS_ONNX=0，从源列表剔除这两个文件，并把
# 宏透传给所有目标，让调用方（OcrService / YoloDetector）走「不可用」分支。
# x64 恒为 1（行为与改造前完全一致）。
set(OP_ONNXRUNTIME_DIR "" CACHE PATH "ONNX Runtime package root containing include/ and lib/")
option(OP_ONNXRUNTIME_STATIC_ONLY "Require static ONNX Runtime and forbid shared fallback" OFF)
if(NOT OP_ONNXRUNTIME_DIR STREQUAL "")
  file(TO_CMAKE_PATH "${OP_ONNXRUNTIME_DIR}" OP_ONNXRUNTIME_DIR)
  get_filename_component(_op_onnxrt_explicit_name "${OP_ONNXRUNTIME_DIR}" NAME)
  string(TOLOWER "${_op_onnxrt_explicit_name}" _op_onnxrt_explicit_name)
  if(_op_target_is_64bit)
    if(NOT _op_onnxrt_explicit_name MATCHES "x64")
      message(FATAL_ERROR
        "OP_ONNXRUNTIME_DIR package root name must identify x64 for this build: "
        "${OP_ONNXRUNTIME_DIR}")
    endif()
  else()
    if(NOT _op_onnxrt_explicit_name MATCHES "x86|win32")
      message(FATAL_ERROR
        "OP_ONNXRUNTIME_DIR package root name must identify x86 for this build: "
        "${OP_ONNXRUNTIME_DIR}")
    endif()
  endif()
  if(NOT IS_DIRECTORY "${OP_ONNXRUNTIME_DIR}/include"
     OR NOT EXISTS "${OP_ONNXRUNTIME_DIR}/include/onnxruntime_cxx_api.h"
     OR NOT IS_DIRECTORY "${OP_ONNXRUNTIME_DIR}/lib")
    message(FATAL_ERROR
      "OP_ONNXRUNTIME_DIR must point to an ONNX Runtime package root containing "
      "include/onnxruntime_cxx_api.h and lib/: ${OP_ONNXRUNTIME_DIR}")
  endif()
  set(ONNXRUNTIME_DIR "${OP_ONNXRUNTIME_DIR}")
else()
  set(_op_onnxrt_root "${CMAKE_CURRENT_SOURCE_DIR}/../build/_deps/onnxruntime")
  set(ONNXRUNTIME_DIR "")
  file(GLOB _op_onnxrt_dirs "${_op_onnxrt_root}/*")
  foreach(_d ${_op_onnxrt_dirs})
    if(IS_DIRECTORY "${_d}/include" AND IS_DIRECTORY "${_d}/lib")
      get_filename_component(_op_onnxrt_name "${_d}" NAME)
      string(TOLOWER "${_op_onnxrt_name}" _op_onnxrt_name)
      if(_op_target_is_64bit)
        if(_op_onnxrt_name MATCHES "x64")
          if(NOT OP_ONNXRUNTIME_STATIC_ONLY OR EXISTS "${_d}/lib/onnxruntime_static.lib")
            set(ONNXRUNTIME_DIR "${_d}")
          endif()
        endif()
      else()
        if(_op_onnxrt_name MATCHES "x86|win32")
          if(NOT OP_ONNXRUNTIME_STATIC_ONLY OR EXISTS "${_d}/lib/onnxruntime_static.lib")
            set(ONNXRUNTIME_DIR "${_d}")
          endif()
        endif()
      endif()
    endif()
  endforeach()
endif()
if(ONNXRUNTIME_DIR)
  if(OP_ONNXRUNTIME_STATIC_ONLY
     AND (NOT IS_DIRECTORY "${ONNXRUNTIME_DIR}/include"
          OR NOT EXISTS "${ONNXRUNTIME_DIR}/include/onnxruntime_cxx_api.h"
          OR NOT IS_DIRECTORY "${ONNXRUNTIME_DIR}/lib"))
    message(FATAL_ERROR
      "OP_ONNXRUNTIME_STATIC_ONLY=ON requires include/onnxruntime_cxx_api.h and lib/ under "
      "the ONNX Runtime package root: ${ONNXRUNTIME_DIR}")
  endif()
  if(OP_ONNXRUNTIME_STATIC_ONLY AND NOT EXISTS "${ONNXRUNTIME_DIR}/lib/onnxruntime_static.lib")
    message(FATAL_ERROR
      "OP_ONNXRUNTIME_STATIC_ONLY=ON but static library is missing: "
      "${ONNXRUNTIME_DIR}/lib/onnxruntime_static.lib")
  endif()
  set(OP_HAS_ONNX 1)
else()
  if(OP_ONNXRUNTIME_STATIC_ONLY)
    message(FATAL_ERROR
      "OP_ONNXRUNTIME_STATIC_ONLY=ON but no matching ONNX Runtime package with "
      "onnxruntime_static.lib was found. Set OP_ONNXRUNTIME_DIR to the package root.")
  endif()
  set(OP_HAS_ONNX 0)
  message(STATUS "ONNX Runtime unavailable for this architecture "
                 "(expect build/_deps/onnxruntime/*<arch>*): built-in OCR/YOLO disabled")
endif()

set(OP_OCR_SOURCES
  "ocr/OcrService.cpp"
  # 共享字库（2026-12-09）：命名共享内存承载 .dict 原始字节，跨进程共享一份解析结果。
  # 与 ONNX 无关（纯 Win32 命名对象），放在无条件段保证无 ONNX 的架构也能用。
  "ocr/SharedDict.cpp"
  # 批 F（2026-12-11）：OCR 参数微调 8 项的进程级状态。放这里（而不是 header-only）
  # 是因为它带 std::mutex/std::string，且必须每个宿主模块编译出一份真实现。
  "ocr/OcrTuning.cpp"
)
if(OP_HAS_ONNX)
  list(APPEND OP_OCR_SOURCES "ocr/OnnxOcrEngine.cpp")
endif()
# 注意：ocr_models.rc（OCR 模型资源）不放在 libop 静态库里，
# 因为 MSVC 链接器会丢弃静态库中无人引用的 .res 对象，导致 op_c_api_x64.dll
# 缺资源。改为在下方各 DLL 目标（op_com / op_c_api）里直接编译，保证两个 DLL 都内嵌模型。

# 由模板生成 ocr_models.rc，把模型文件绝对路径注入资源（避免仓库迁移后路径失效）。
set(_op_ocr_models_dir "${CMAKE_CURRENT_SOURCE_DIR}/../build/_deps/ocr_models")
# 2026-12-10（op-onedll 单 DLL）：允许用 -DOP_OCR_MODELS_DIR= 指向 fp16 模型目录，
# 把内嵌模型从 30.62MB 降到 15.44MB。精度先经脚本逐图比对（见 docs/单DLL_fp16_决策报告.md）。
if(OP_OCR_MODELS_DIR)
  set(_op_ocr_models_dir "${OP_OCR_MODELS_DIR}")
  message(STATUS "OCR models dir overridden: ${_op_ocr_models_dir}")
endif()
# 2026-11-24：移除 V4 快档，仅保留 PP-OCRv6 small 单档
set(OCR_MODEL_DET "${_op_ocr_models_dir}/PP-OCRv6_small_det.onnx")
set(OCR_MODEL_REC "${_op_ocr_models_dir}/PP-OCRv6_small_rec.onnx")
set(OCR_MODEL_KEYS "${_op_ocr_models_dir}/ppocrv6small_dict.txt")
# CLS 方向分类（PP-LCNet x0.25 textline_ori，0/180 度）
set(OCR_MODEL_CLS "${_op_ocr_models_dir}/PP-LCNet_x0.25_textline_ori.onnx")
# rc 里的字符串字面量会把反斜杠当转义（`"D:\A"` 变成 `D:utoPro`），这里统一转成
# 正斜杠再注入——CMake 的 file(GLOB)/rc 都能吃正斜杠，绕开转义问题（2026-12-10）。
file(TO_CMAKE_PATH "${OCR_MODEL_DET}" OCR_MODEL_DET)
file(TO_CMAKE_PATH "${OCR_MODEL_REC}" OCR_MODEL_REC)
file(TO_CMAKE_PATH "${OCR_MODEL_CLS}" OCR_MODEL_CLS)
file(TO_CMAKE_PATH "${OCR_MODEL_KEYS}" OCR_MODEL_KEYS)

# ---------------------------------------------------------------------------
# OCR 资源段无损压缩（2026-12-12）：XPHU = "XPHU" + uint32 LE 原始长度 + XPRESS_HUFF 流
#
# .rsrc 占 op_c_api_x64.dll 的 60%（32,186,864 B），内容全是未压缩的 ONNX 权重。
# 权重近似随机，XPRESS-HUFF 实测到 86.4%，即 4.18 MB；解压回的字节与原始文件
# 逐字节相同，模型精度不受任何影响。
#
# 生成是**配置期自动完成**的（每次 configure 都重跑，产出确定、不会变陈旧），
# 不依赖有人手工先把 ocr_models_packed/ 建出来。
#
# 模型默认无损压缩，OnnxOcrEngine 通过 XphuDecode.h 解码回原 FP32 字节。
option(OP_OCR_EMBED_PACKED "Embed losslessly packed FP32 OCR models" ON)
set(_op_ocr_models_packed_dir "${CMAKE_CURRENT_SOURCE_DIR}/../build/_deps/ocr_models_packed")
set(_op_make_packed_py "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/build/make_packed_models.py")
set(_op_ocr_decoder_src "${CMAKE_CURRENT_SOURCE_DIR}/ocr/OnnxOcrEngine.cpp")

if(EXISTS "${_op_make_packed_py}" AND EXISTS "${_op_ocr_models_dir}/PP-OCRv6_small_det.onnx")
  find_program(OP_PACK_PYTHON NAMES python python3 py)
  if(OP_PACK_PYTHON)
    execute_process(
      COMMAND "${OP_PACK_PYTHON}" "${_op_make_packed_py}"
              --src "${_op_ocr_models_dir}" --dst "${_op_ocr_models_packed_dir}"
      RESULT_VARIABLE _op_pack_rc
      OUTPUT_VARIABLE _op_pack_out
      ERROR_VARIABLE _op_pack_err)
    if(NOT _op_pack_rc EQUAL 0)
      message(FATAL_ERROR "OCR packed 模型生成失败(rc=${_op_pack_rc})：${_op_pack_err}")
    endif()
    string(REGEX MATCH "合计 [0-9]+ -> [0-9]+ B" _op_pack_line "${_op_pack_out}")
    message(STATUS "OCR packed models: ${_op_pack_line} -> ${_op_ocr_models_packed_dir}")
  else()
    message(WARNING "未找到 python，跳过 OCR packed 模型生成（不影响未压缩构建）")
  endif()
endif()

if(OP_OCR_EMBED_PACKED)
  if(NOT EXISTS "${_op_ocr_decoder_src}")
    message(FATAL_ERROR "OP_OCR_EMBED_PACKED=ON 但找不到 ${_op_ocr_decoder_src}")
  endif()
  file(READ "${_op_ocr_decoder_src}" _op_ocr_decoder_text)
  if(NOT _op_ocr_decoder_text MATCHES "XPHU")
    message(FATAL_ERROR
      "OP_OCR_EMBED_PACKED=ON 但 ${_op_ocr_decoder_src} 里没有 XPHU 解压分支。\n"
      "  嵌入压缩字节后 ORT 会拿到 XPRESS-HUFF 流 → OCR 静默返回空。\n"
      "  请先移植 onedll 的 MaybeDecompress（魔数分流 + RtlDecompressBufferEx），再打开此开关。")
  endif()
  foreach(_op_m "${OCR_MODEL_DET}" "${OCR_MODEL_REC}" "${OCR_MODEL_KEYS}" "${OCR_MODEL_CLS}")
    get_filename_component(_op_m_name "${_op_m}" NAME)
    if(NOT EXISTS "${_op_ocr_models_packed_dir}/${_op_m_name}")
      message(FATAL_ERROR "OP_OCR_EMBED_PACKED=ON 但缺少打包产物: ${_op_ocr_models_packed_dir}/${_op_m_name}")
    endif()
  endforeach()
  set(OCR_MODEL_DET "${_op_ocr_models_packed_dir}/PP-OCRv6_small_det.onnx")
  set(OCR_MODEL_REC "${_op_ocr_models_packed_dir}/PP-OCRv6_small_rec.onnx")
  set(OCR_MODEL_KEYS "${_op_ocr_models_packed_dir}/ppocrv6small_dict.txt")
  set(OCR_MODEL_CLS "${_op_ocr_models_packed_dir}/PP-LCNet_x0.25_textline_ori.onnx")
  message(STATUS "OCR resources: packed (XPHU)，期望体积约为原始的 86.4%")
else()
  message(STATUS "OCR resources: 原始模型（未压缩）")
endif()

configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/ocr/ocr_models.rc.in"
  "${CMAKE_CURRENT_BINARY_DIR}/ocr_models.rc"
  @ONLY
)
set(_op_ocr_models_rc "${CMAKE_CURRENT_BINARY_DIR}/ocr_models.rc")
set_source_files_properties("${_op_ocr_models_rc}" PROPERTIES
  OBJECT_DEPENDS "${OCR_MODEL_DET};${OCR_MODEL_REC};${OCR_MODEL_KEYS};${OCR_MODEL_CLS}")

# YOLO 模型（方案B：默认不内置，DLL 零增量）。将自训 onnx 放到
# build/_deps/yolo_models/yolo.onnx 即在配置期自动生成 rc 并编入两个 DLL
# 资源段；缺省只编译 OnnxYoloEngine（外挂模型路径方式）。
set(_op_yolo_models_dir "${CMAKE_CURRENT_SOURCE_DIR}/../build/_deps/yolo_models")
set(YOLO_MODEL "${_op_yolo_models_dir}/yolo.onnx")
set(_op_yolo_models_rc "")
if(EXISTS "${YOLO_MODEL}")
  configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/yolo/yolo_models.rc.in"
    "${CMAKE_CURRENT_BINARY_DIR}/yolo_models.rc"
    @ONLY
  )
  set(_op_yolo_models_rc "${CMAKE_CURRENT_BINARY_DIR}/yolo_models.rc")
  message(STATUS "YOLO model found, embedding as resource: ${YOLO_MODEL}")
else()
  message(STATUS "YOLO model not present (build/_deps/yolo_models/yolo.onnx): OnnxYoloEngine external-path only")
endif()

set(OP_YOLO_SOURCES
  "yolo/YoloDetector.cpp"
)
if(OP_HAS_ONNX)
  list(APPEND OP_YOLO_SOURCES "yolo/OnnxYoloEngine.cpp")
endif()

set(OP_ONNX_SOURCES
  # --device 参数解析（2026-12-09）：无 onnxruntime 头依赖，任何架构都编，
  # 这样单测可以在无 ORT 的 x86 / 缺 DML 运行库的本机上验证判据。
  "onnx/DmlDevice.cpp"
)
if(OP_HAS_ONNX)
  # DirectML EP 共用追加器：必须带 ORT 头，只在有 ORT 的架构编。
  list(APPEND OP_ONNX_SOURCES "onnx/DmlEp.cpp")
endif()

set(OP_MEMORY_SOURCES
  "memory/DiaGuids.cpp"
  "memory/ProcessMemory.cpp"
  # 批次 E（2026-12-10）：类型化搜索的纯函数序列化层（PatternInt/Float/Double/String）。
  # 只依赖 <string>/<Windows.h>，同一份源码也被 op_test 直接编入以便单测十六进制期望值。
  "memory/OpMemoryEx.cpp"
)

set(OP_IPC_SOURCES
  "ipc/Pipe.cpp"
)

# P3 第一批（2026-10-16）：JSON 族（OpJson* 11 接口）的解析/序列化/路径核心。
set(OP_JSON_SOURCES
  "json/JsonValue.cpp"
)

set(OP_CLASS_SOURCES
  "op/OpContext.cpp"
  "op/OpRuntime.cpp"
  # 系统信息族（批次 C 2026-12-10）：Is64Bit/GetOsType/CPU/内存/磁盘/网络时间/电源/字体平滑…
  "op/OpSystem.cpp"
  "op/OpProcess.cpp"
  "op/OpFile.cpp"
  "op/OpCrypto.cpp"
  "op/OpDraw.cpp"
  # UIA 元素层最小集（批 H 2026-11-23）
  "op/OpUia.cpp"
  "op/OpClipboard.cpp"
  "op/OpWindow.cpp"
  "op/OpInput.cpp"
  "op/OpAlgorithm.cpp"
  "op/OpImage.cpp"
  "op/OpOpenCv.cpp"
  "op/OpOcr.cpp"
  "op/OpYolo.cpp"
  "op/OpYoloTask.cpp"
  "op/OpAsm.cpp"
  # 音频音量（2026-11-21）
  "op/OpAudio.cpp"
  # 内存直操作二期（2026-11-21）
  "op/OpMemImage.cpp"
  "op/OpMemory.cpp"
  "op/OpJson.cpp"
  "op/OpHttp.cpp"
)

# 时间轴层（批 E 2026-11-22）：录制/回放/监听/主从同步的 op 门面。x64 才编。
if(OP_BUILD_INPUT_TIMELINE)
  list(APPEND OP_CLASS_SOURCES "op/OpInputTimeline.cpp")
endif()

set(OP_OPENCV_SOURCES "")
if(OP_HAS_OPENCV AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/opencv/TemplateMatcher.cpp")
  set(OP_OPENCV_SOURCES
    "opencv/OpenCvBridge.cpp"
    "opencv/OpenCvHelpers.cpp"
    # 图像句柄池（批次 D 2026-12-10）：OpCvImread/FromBuffer/Clone/GetInfo/GetData/Release 的底座。
    # 进程级 cv::Mat 表，句柄单调递增、永不复用。
    "opencv/OpCvHandles.cpp"
    "opencv/TemplateMatcher.cpp"
  )
endif()

set(OP_LIBOP_SOURCES
  ${OP_CLASS_SOURCES}
  ${OP_CAPTURE_SOURCES}
  ${OP_INPUT_SOURCES}
  ${OP_HOOK_SOURCES}
  ${OP_BASE_SOURCES}
  ${OP_WINDOW_SOURCES}
  ${OP_IMAGE_SOURCES}
  ${OP_NETWORK_SOURCES}
  ${OP_OCR_SOURCES}
  ${OP_YOLO_SOURCES}
  ${OP_ONNX_SOURCES}
  ${OP_MEMORY_SOURCES}
  ${OP_IPC_SOURCES}
  ${OP_JSON_SOURCES}
  ${OP_OPENCV_SOURCES}
  ${OP_KIERO2_SOURCES}
  "libop.cpp"
)

set_source_files_properties("../3rd_party/kiero2/kiero_d3d9.cpp" PROPERTIES COMPILE_DEFINITIONS "KIERO_IMPL_FIRST_SLOT=0")
set_source_files_properties("../3rd_party/kiero2/kiero_d3d10.cpp" PROPERTIES COMPILE_DEFINITIONS "KIERO_IMPL_FIRST_SLOT=1")
set_source_files_properties("../3rd_party/kiero2/kiero_d3d11.cpp" PROPERTIES COMPILE_DEFINITIONS "KIERO_IMPL_FIRST_SLOT=2")
set_source_files_properties("../3rd_party/kiero2/kiero_d3d12.cpp" PROPERTIES COMPILE_DEFINITIONS "KIERO_IMPL_FIRST_SLOT=3")
set_source_files_properties("../3rd_party/kiero2/kiero_opengl.cpp" PROPERTIES COMPILE_DEFINITIONS "KIERO_IMPL_FIRST_SLOT=4")

set(OP_COM_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/com_generated")
set(OP_COM_I_C "${OP_COM_GENERATED_DIR}/op_i.c")
set(OP_COM_I_H "${OP_COM_GENERATED_DIR}/op_i.h")
set(OP_COM_TLB "${OP_COM_GENERATED_DIR}/op.tlb")
set(OP_COM_PROXY_C "${OP_COM_GENERATED_DIR}/op_p.c")
set(OP_COM_DLLDATA_C "${OP_COM_GENERATED_DIR}/dlldata.c")
set(OP_COM_GENERATED_FILES
  "${OP_COM_I_C}"
  "${OP_COM_I_H}"
  "${OP_COM_TLB}"
  "${OP_COM_PROXY_C}"
  "${OP_COM_DLLDATA_C}"
)
set_source_files_properties(${OP_COM_GENERATED_FILES} PROPERTIES GENERATED TRUE)
set(OP_COM_GENERATED_DIR "${OP_COM_GENERATED_DIR}" PARENT_SCOPE)
set(OP_COM_I_C "${OP_COM_I_C}" PARENT_SCOPE)
set(OP_COM_I_H "${OP_COM_I_H}" PARENT_SCOPE)
set(OP_COM_TLB "${OP_COM_TLB}" PARENT_SCOPE)
set(OP_COM_GENERATED_FILES "${OP_COM_GENERATED_FILES}" PARENT_SCOPE)

set(OP_COM_SOURCES
  "com/op.cpp"
  "com/OpAutomation.cpp"
  "com/stdafx.cpp"
  "com/compreg.cpp"
  "com/dllmain.cpp"
  # 延迟加载失败兜底（方案 A1），与 op_c_api 同名同源，各自编入本 DLL。
  "hook/DliFailureHook.cpp"
  "${OP_COM_I_C}"
  "${CMAKE_CURRENT_SOURCE_DIR}/com/op.def"
  "${CMAKE_CURRENT_SOURCE_DIR}/com/op.rc"
  # 内置 OCR 模型资源（与 op_c_api 共用同一份 .rc，各自独立编入 DLL）
  "${_op_ocr_models_rc}"
)
# 内置 YOLO 模型资源（仅当构建期检测到自训模型时非空）
if(_op_yolo_models_rc)
  list(APPEND OP_COM_SOURCES "${_op_yolo_models_rc}")
endif()

set(OP_C_API_SOURCES
  "c_api/op_c_api.cpp"
  "hook/HookExport.cpp"
  # 延迟加载失败兜底（方案 A1）：注入目标进程后 onnxruntime.dll 解析失败时，
  # 改用 op 安装目录绝对路径加载，避免目标进程 0xC0000005 崩溃。
  # 必须与 /DELAYLOAD 的模块在同一目标内，故显式列入（见下方 ONNX 链接段）。
  "hook/DliFailureHook.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/c_api/op_c_api.rc"
  # 内置 OCR 模型资源（与 op_com 共用同一份 .rc，各自独立编入 DLL）
  "${_op_ocr_models_rc}"
)
if(_op_yolo_models_rc)
  list(APPEND OP_C_API_SOURCES "${_op_yolo_models_rc}")
endif()

set(OP_COMMON_DEFINITIONS
  WIN32
  _WINDOWS
  _CRT_NON_CONFORMING_SWPRINTFS
  _CRT_SECURE_NO_WARNINGS
  _SILENCE_CXX17_ADAPTOR_TYPEDEFS_DEPRECATION_WARNING
  _UNICODE
  UNICODE
  OP_VERSION="5.2.0"
)
if(DEFINED OP_ARCH_DEFINITION AND NOT OP_ARCH_DEFINITION STREQUAL "")
  list(APPEND OP_COMMON_DEFINITIONS "${OP_ARCH_DEFINITION}")
endif()

# 时间轴模块开关要传到每个编译单元：输入后端无条件调 emit_input_event，
# 关闭时靠 InputEventBus.h 里的内联空实现把它吃掉（见该文件顶部说明）。
if(OP_BUILD_INPUT_TIMELINE)
  list(APPEND OP_COMMON_DEFINITIONS OP_BUILD_INPUT_TIMELINE=1)
else()
  list(APPEND OP_COMMON_DEFINITIONS OP_BUILD_INPUT_TIMELINE=0)
endif()

set(OP_PRIVATE_INCLUDE_DIRS
  "${PROJECT_BINARY_DIR}"
  "${PROJECT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${CMAKE_CURRENT_SOURCE_DIR}/runtime"
  "${CMAKE_CURRENT_SOURCE_DIR}/window"
  "${CMAKE_CURRENT_SOURCE_DIR}/image"
  "${CMAKE_CURRENT_SOURCE_DIR}/network"
  "${CMAKE_CURRENT_SOURCE_DIR}/ocr"
  "${CMAKE_CURRENT_SOURCE_DIR}/opencv"
  "${CMAKE_CURRENT_SOURCE_DIR}/yolo"
  "${CMAKE_CURRENT_SOURCE_DIR}/memory"
  "${CMAKE_CURRENT_SOURCE_DIR}/ipc"
  "${CMAKE_CURRENT_SOURCE_DIR}/hook"
  "${PROJECT_SOURCE_DIR}/3rd_party/kiero2"
  "${BLACKBONE_INCLUDE_DIR}"
  "${BLACKBONE_INCLUDE_DIR}/3rd_party"
)
if(OP_HAS_OPENCV)
  list(APPEND OP_PRIVATE_INCLUDE_DIRS "${OP_OPENCV_INCLUDE_DIR}")
endif()
list(APPEND OP_PRIVATE_INCLUDE_DIRS "${OP_COM_GENERATED_DIR}")

# 灰度+积分图的 AVX2 内核只在这一个文件上开 /arch:AVX2（2026-12-13 perf6）。
# ⚠ 绝不能给整个 libop（或整个工程）加这个开关：那样 SSE2-only 的老机器会执行到 VEX 指令
# 直接 #UD。运行时是否真的走 AVX2 由 gray_sum_avx2_supported() 决定（它本身在
# ImageSearchAlgorithms.cpp 里以普通指令集编译，见该函数的注释）。
if(MSVC)
  set_source_files_properties("image/GraySumAvx2.cpp" PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
endif()

add_library(libop)
# 整个 libop 目标统一 C++20。背景：此前只给 binding/BindingSession.cpp 等个别文件
# 单独加 /std:c++20，而 BindingSession 是 OpContext 的成员——不同 C++ 标准下 MSVC STL
# 布局存在差异，导致 OpContext.cpp（默认标准）构造的对象与 OpRuntime.cpp 读取的
# 成员偏移错位（x86 上 curr_path 实测差 24 字节 → OpGetPath 必崩）。ODR 级隐患，
# x64 侥幸未显形。统一标准后此分歧消失。
set_target_properties(libop PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_sources(libop PRIVATE ${OP_LIBOP_SOURCES})
target_compile_definitions(libop PRIVATE ${OP_COMMON_DEFINITIONS} U_STATIC_IMPLEMENTATION)
target_include_directories(libop
  PUBLIC "${PROJECT_SOURCE_DIR}/include"
  PRIVATE ${OP_PRIVATE_INCLUDE_DIRS}
)

# ⚠ MIDL 经 **cl 预处理器**（代码页 936）读 idl，而 op.idl 是 UTF-8 且在注释里写中文：
#   UTF-8 多字节序列被按 GBK 双字节配对后会错位，偶发把行尾注释配出一个 `\` -> 续行，
#   紧邻的下一行声明被整行并入注释而**静默消失**（midl 仍 exit=0，只有 C4819 警告）。
#   2026-11-21 发布验证检出：OcrEx2(440) / OcrLastProfile(444) / OcrFromMemEx2(464)
#   三个方法从来没进过类型库 -> 易语言报 DISP_E_UNKNOWNNAME。
#   修法：先用脚本产出纯 ASCII 副本（非 ASCII 字节 1:1 换成 X，行号不变）再喂 midl。
#   详见 scripts/build/gen_midl_input.py 头部说明与 docs/2026-11/MIDL注释吞声明_20261121.md。
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  set(OP_MIDL_PY "${Python3_EXECUTABLE}")
else()
  set(OP_MIDL_PY "python")
endif()
set(OP_MIDL_IDL "${OP_COM_GENERATED_DIR}/op_midl.idl")

add_custom_command(
  OUTPUT ${OP_COM_GENERATED_FILES}
  COMMAND ${CMAKE_COMMAND} -E make_directory "${OP_COM_GENERATED_DIR}"
  COMMAND "${OP_MIDL_PY}" "${PROJECT_SOURCE_DIR}/scripts/build/gen_midl_input.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/com/op.idl" "${OP_MIDL_IDL}"
  COMMAND midl "${OP_MIDL_IDL}"
    /iid "${OP_COM_I_C}" /env win32 /h "${OP_COM_I_H}" /W1 /char signed
    /tlb "${OP_COM_TLB}" /Oicf /target "NT60" /D "NDEBUG" /robust /nologo
    /proxy "${OP_COM_PROXY_C}" /dlldata "${OP_COM_DLLDATA_C}"
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/com/op.idl
          ${PROJECT_SOURCE_DIR}/scripts/build/gen_midl_input.py
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
)
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/com/op.rc" PROPERTIES OBJECT_DEPENDS "${OP_COM_TLB}")

# ⚠ op_i.h 是 GENERATED 文件：cl 的 /showIncludes 能扫到它，但"谁生成它"和
#   "谁编译 COM 源"之间没有显式依赖。实测（2026-11-21）x86 ninja 树上 op_i.h
#   更新后 `OpAutomation.cpp.obj` 没重编，DLL 里 IOpAutomation 的 vtable 仍是旧的
#   （少 10 个方法）-> 32 位 IDispatch/早期绑定调新方法直接访问违例或 E_POINTER。
#   x64 恰好因为整棵重编没暴露。这里显式兜底，任何位数都必须重编 COM 源。
set_source_files_properties(${OP_COM_SOURCES} PROPERTIES OBJECT_DEPENDS "${OP_COM_I_H}")

add_library(${op_com} SHARED)
target_sources(${op_com} PRIVATE ${OP_LIBOP_SOURCES} ${OP_COM_SOURCES})
target_compile_definitions(${op_com} PRIVATE
  ${OP_COMMON_DEFINITIONS}
  _USRDLL
  _WINDLL
  OP_EXPORTS
)
target_include_directories(${op_com}
  PRIVATE ${OP_PRIVATE_INCLUDE_DIRS}
)
set_target_properties(${op_com} PROPERTIES LINK_FLAGS "/DEF:\"${CMAKE_CURRENT_SOURCE_DIR}/com/op.def\" /NODEFAULTLIB:\"mfc110d\"")


add_library(${op_c_api} SHARED)
target_sources(${op_c_api} PRIVATE ${OP_C_API_SOURCES})
target_compile_definitions(${op_c_api} PRIVATE
  ${OP_COMMON_DEFINITIONS}
  U_STATIC_IMPLEMENTATION
  OP_C_API_EXPORTS
)
target_include_directories(${op_c_api}
  PUBLIC "${PROJECT_SOURCE_DIR}/include"
  PRIVATE ${OP_PRIVATE_INCLUDE_DIRS}
)
if(MSVC AND op_size_max)
  set_property(TARGET libop ${op_com} ${op_c_api}
               PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
  foreach(_t ${op_com} ${op_c_api})
    target_link_options(${_t} PRIVATE "$<$<CONFIG:Release>:/OPT:REF>" "$<$<CONFIG:Release>:/OPT:ICF>")
  endforeach()
endif()
# ---- x86：C API 用 .def 以裸名导出 ------------------------------------------------
# 背景：x86 下 OP_CALL=__stdcall，__declspec(dllexport) 导出的名字带 stdcall 装饰
# （_OpCreate@0），而脚本/宿主按裸名 GetProcAddress("OpCreate")（上游 32 位 dll 亦是裸名）。
# 故 32 位构建时从 include/op_c_api.h 生成 .def（EXPORTS 全部裸名），链接器自动把
# 裸名指到装饰符号。x64 无名字装饰，保持 dllexport 原样。
if(NOT _op_target_is_64bit)
  set(_op_capi_def "${CMAKE_CURRENT_BINARY_DIR}/op_c_api_x86.def")
  file(READ "${PROJECT_SOURCE_DIR}/include/op_c_api.h" _op_capi_hdr)
  string(REGEX MATCHALL "OP_C_API[ A-Za-z_0-9\\*]+[ \\*]OP_CALL[ \\*]+(Op[A-Za-z0-9_]+)\\("
         _op_capi_hits "${_op_capi_hdr}")
  set(_op_capi_names "")
  foreach(_h ${_op_capi_hits})
    if(_h MATCHES "OP_CALL[ \\*]+(Op[A-Za-z0-9_]+)\\(")
      list(APPEND _op_capi_names "${CMAKE_MATCH_1}")
    endif()
  endforeach()
  list(REMOVE_DUPLICATES _op_capi_names)
  set(_op_capi_def_content "EXPORTS\n")
  foreach(_n ${_op_capi_names})
    string(APPEND _op_capi_def_content "    ${_n}\n")
  endforeach()
  file(WRITE "${_op_capi_def}" "${_op_capi_def_content}")
  list(LENGTH _op_capi_names _op_capi_count)
  message(STATUS "op_c_api x86 def: ${_op_capi_def} (${_op_capi_count} exports, bare names)")
  set_property(TARGET ${op_c_api} APPEND_STRING PROPERTY LINK_FLAGS
               " /DEF:\"${_op_capi_def}\"")
endif()

if(enable_wgc)
  target_compile_definitions(libop PRIVATE OP_ENABLE_WGC)
  target_compile_definitions(${op_com} PRIVATE OP_ENABLE_WGC)
  target_compile_definitions(${op_c_api} PRIVATE OP_ENABLE_WGC)
endif()

if(MSVC)
  set_source_files_properties(${OP_LOCAL_CXX20_SOURCES}
    PROPERTIES
      COMPILE_OPTIONS "/std:c++20;/D_SILENCE_EXPERIMENTAL_COROUTINE_DEPRECATION_WARNINGS"
  )
endif()

target_link_libraries(${op_com} PRIVATE "${BLACKBONE_LIBRARY}")
target_link_libraries(${op_c_api} PRIVATE libop "${BLACKBONE_LIBRARY}")

# ---- 汇编/反汇编第三方库（keystone / capstone，2026-11-23 本地构建）----
# 为什么不是 vcpkg：两个 port 的 vcpkg 引导在本机装不上（解压 7z 时 CreateFileW
# 重定向 stdin 被拒，`calling CreateFileW stdin failed with 5`）。
# 改为 `scripts/build/_wb_build_asm_libs.py` 直接下源码用 Ninja/MSVC 本地构建，
# 产物按架构落在 3rd_party/<lib>/lib/{x64,x86}/，都按 /MT 静态运行库编译。
# 三个 target 都要链：op_com / op_c_api 各自静态链一份 libop，静态库不传递自身依赖，
# 所以 keystone/capstone 必须在每个最终 DLL 的链接行上出现。
set(OP_ASM_LIB_ARCH "x64")
if(CMAKE_SIZEOF_VOID_P EQUAL 4)
  set(OP_ASM_LIB_ARCH "x86")
endif()
set(OP_KEYSTONE_ROOT "${PROJECT_SOURCE_DIR}/3rd_party/keystone")
set(OP_CAPSTONE_ROOT "${PROJECT_SOURCE_DIR}/3rd_party/capstone")
set(OP_KEYSTONE_LIB "${OP_KEYSTONE_ROOT}/lib/${OP_ASM_LIB_ARCH}/keystone.lib")
set(OP_CAPSTONE_LIB "${OP_CAPSTONE_ROOT}/lib/${OP_ASM_LIB_ARCH}/capstone.lib")
if(NOT EXISTS "${OP_KEYSTONE_LIB}" OR NOT EXISTS "${OP_CAPSTONE_LIB}")
  # 明确报错而不是让 OpAsm.cpp 悄悄退化成"未实现"：缺库时汇编接口会变空壳，
  # 那种成功编译、运行才失败的形态最难查。
  message(FATAL_ERROR
    "缺少汇编库（${OP_ASM_LIB_ARCH}）：\n"
    "  ${OP_KEYSTONE_LIB}\n  ${OP_CAPSTONE_LIB}\n"
    "请先运行：python scripts/build/_wb_build_asm_libs.py")
endif()
foreach(_t libop ${op_com} ${op_c_api})
  target_include_directories(${_t} PRIVATE "${OP_KEYSTONE_ROOT}/include" "${OP_CAPSTONE_ROOT}/include")
  target_link_libraries(${_t} PRIVATE "${OP_KEYSTONE_LIB}" "${OP_CAPSTONE_LIB}")
endforeach()
# keystone.h 里 KEYSTONE_EXPORT 默认是 dllexport，会通过 .drectve 把 ks_* 顶进
# op.dll 的导出表；构建脚本已把它改成受 KEYSTONE_STATIC 控制，这里声明口径。
target_compile_definitions(libop PRIVATE KEYSTONE_STATIC CAPSTONE_STATIC)
target_compile_definitions(${op_com} PRIVATE KEYSTONE_STATIC CAPSTONE_STATIC)
target_compile_definitions(${op_c_api} PRIVATE KEYSTONE_STATIC CAPSTONE_STATIC)

# UIA 元素层（批 H 2026-11-23）：UIAutomationCore 是系统库（Win7+），不新增 DLL 依赖。
# oleaut32 供 VARIANT/BSTR 与 GetCurrentPropertyValue 的 SAFEARRAY 路径使用。
foreach(_t libop ${op_com} ${op_c_api})
  target_link_libraries(${_t} PRIVATE uiautomationcore oleaut32)
endforeach()

if(enable_wgc)
  target_link_libraries(libop PRIVATE windowsapp runtimeobject.lib)
  target_link_libraries(${op_com} PRIVATE windowsapp runtimeobject.lib)
  target_link_libraries(${op_c_api} PRIVATE windowsapp runtimeobject.lib)
endif()

# MinHook 通过 vcpkg 提供的 imported target 链接,头文件与库均由 minhook::minhook
# 的 INTERFACE_INCLUDE_DIRECTORIES / IMPORTED_LOCATION 提供。链到所有编译
# MinHook 源码(kiero.cpp / InputHook.cpp)的 target,确保 include 目录可达。
find_package(minhook CONFIG REQUIRED)
find_package(directx-headers CONFIG REQUIRED)
target_link_libraries(libop       PRIVATE minhook::minhook)
target_link_libraries(${op_com}   PRIVATE minhook::minhook)
target_link_libraries(${op_c_api} PRIVATE minhook::minhook)
target_link_libraries(libop       PRIVATE Microsoft::DirectX-Headers)
target_link_libraries(${op_com}   PRIVATE Microsoft::DirectX-Headers)
target_link_libraries(${op_c_api} PRIVATE Microsoft::DirectX-Headers)

# ---- 内置 ONNX Runtime OCR 引擎（模型编入 DLL 资源段）----
# 链接策略（用户决策：2026-08-28 选「共享」）：
#   * 优先静态 onnxruntime_static.lib  -> 0 新增 DLL（需源码构建或旧版 v1.14.1 主包内含）
#   * 否则共享 onnxruntime.lib(导入库) -> +2 DLL(onnxruntime.dll + onnxruntime_providers_shared.dll)，随插件分发
# 注：Microsoft 不为 Windows x64 发布独立静态包，≥1.16 主包亦不含静态库，故默认走共享。
# ONNXRUNTIME_DIR / OP_HAS_ONNX 已在文件前部探测（源列表裁剪要用），此处只负责链接。
if(OP_HAS_ONNX)
  message(STATUS "ONNX Runtime found: ${ONNXRUNTIME_DIR}")
  foreach(_t libop ${op_com} ${op_c_api})
    target_include_directories(${_t} PRIVATE "${ONNXRUNTIME_DIR}/include")
  endforeach()
  set(_op_onnxrt_static "${ONNXRUNTIME_DIR}/lib/onnxruntime_static.lib")
  set(_op_onnxrt_shared  "${ONNXRUNTIME_DIR}/lib/onnxruntime.lib")
  set(_op_onnxrt_prov   "${ONNXRUNTIME_DIR}/lib/onnxruntime_providers_shared.lib")
  if(EXISTS "${_op_onnxrt_static}")
    # 静态链接：0 新增 DLL（需要 onnxruntime 静态库，预编译通常不含）
    foreach(_t libop ${op_com} ${op_c_api})
      target_link_libraries(${_t} PRIVATE "${_op_onnxrt_static}"
        advapi32 userenv ole32 shell32 user32 gdi32 crypt32 rpcrt4 ncrypt ws2_32
  # WASAPI 会话级音量（IAudioSessionManager2 / IAudioMeterInformation / IAudioEndpointVolume）
  mmdevapi)
    endforeach()
    message(STATUS "ONNX Runtime: STATIC linking (0 extra DLL)")
  elseif(EXISTS "${_op_onnxrt_shared}" AND NOT OP_ONNXRUNTIME_STATIC_ONLY)
    # 共享链接：+2 DLL（onnxruntime.dll + onnxruntime_providers_shared.dll）
    foreach(_t libop ${op_com} ${op_c_api})
      target_link_libraries(${_t} PRIVATE "${_op_onnxrt_shared}")
      if(EXISTS "${_op_onnxrt_prov}")
        target_link_libraries(${_t} PRIVATE "${_op_onnxrt_prov}")
      endif()
    endforeach()
    # ── 延迟加载 onnxruntime.dll（2026-09-16，修复注入依赖污染）──────────
    # 背景：op_x64.dll / op_c_api_x64.dll 会被注入目标进程（DX 输入通道 hook）。
    # 静态导入 onnxruntime.dll 使「目标进程能否解析该依赖」成为注入成功的前置条件。
    # 实测 BlueStacks 5（已加载 dinput8.dll）返回 0xC0000135 STATUS_DLL_NOT_FOUND，
    # DX 三通道 10/10 绑定失败；A/B 对照实验证明 onnxruntime.dll 可解析与否是唯一变量。
    # 改为延迟加载后 onnxruntime.dll 从导入表消失：不调用 OCR 的进程（注入后的游戏）
    # 永不需要它；宿主进程调用 OCR 时仍按原搜索路径解析，较静态导入不劣化
    # （静态导入同样要求该 DLL 可解析，否则宿主侧连插件都无法加载）。
    # 注：onnxruntime_providers_shared.dll 不出现在导入表（由 ORT 运行时自行加载），
    #     对其加 /DELAYLOAD 会触发 LNK4199，故只延迟 onnxruntime.dll。
    foreach(_t ${op_com} ${op_c_api})
      set_property(TARGET ${_t} APPEND_STRING PROPERTY LINK_FLAGS " /DELAYLOAD:onnxruntime.dll")
      target_link_libraries(${_t} PRIVATE delayimp.lib)
    endforeach()
    message(STATUS "ONNX Runtime: delay-loading onnxruntime.dll (safe for injection)")
    # 构建期把运行时 DLL 拷到插件输出目录旁，保证 OcrEx 运行期可加载
    foreach(_t ${op_com} ${op_c_api})
      add_custom_command(TARGET ${_t} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${ONNXRUNTIME_DIR}/lib/onnxruntime.dll"
                "$<TARGET_FILE_DIR:${_t}>/onnxruntime.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${ONNXRUNTIME_DIR}/lib/onnxruntime_providers_shared.dll"
                "$<TARGET_FILE_DIR:${_t}>/onnxruntime_providers_shared.dll"
        COMMENT "Copy onnxruntime DLLs next to ${_t}")
    endforeach()
    # 安装期把运行时 DLL 一并装入 bin/<arch>（与插件同目录，供运行期加载）
    install(FILES "${ONNXRUNTIME_DIR}/lib/onnxruntime.dll"
                   "${ONNXRUNTIME_DIR}/lib/onnxruntime_providers_shared.dll"
            DESTINATION "${PROJECT_SOURCE_DIR}/bin/${_op_install_arch}")
    message(STATUS "ONNX Runtime: SHARED linking (+2 DLL: onnxruntime.dll, onnxruntime_providers_shared.dll)")
  else()
    if(OP_ONNXRUNTIME_STATIC_ONLY)
      message(FATAL_ERROR
        "OP_ONNXRUNTIME_STATIC_ONLY=ON but static library is missing: ${_op_onnxrt_static}")
    else()
      message(WARNING "Neither onnxruntime_static.lib nor onnxruntime.lib found under ${ONNXRUNTIME_DIR}/lib; built-in OCR disabled")
    endif()
  endif()
  foreach(_t libop ${op_com} ${op_c_api})
    target_compile_definitions(${_t} PRIVATE OP_HAS_ONNX=1)
  endforeach()
else()
  # 32 位等无 onnxruntime 的架构：内置 OCR/YOLO 编译期整体关闭。
  # 调用方（OcrService / YoloDetector）据此返回"引擎不可用"，字库 OCR 与其余能力不受影响。
  message(STATUS "OP_HAS_ONNX=0: built-in ONNX OCR/YOLO compiled out for this architecture")
  foreach(_t libop ${op_com} ${op_c_api})
    target_compile_definitions(${_t} PRIVATE OP_HAS_ONNX=0)
  endforeach()
endif()

target_link_libraries(libop PRIVATE dwmapi.lib)
target_link_libraries(${op_com} PRIVATE dwmapi.lib)
target_link_libraries(${op_c_api} PRIVATE dwmapi.lib)

# VNC 地址自动发现需要读 TCP 连接表（iphlpapi 系统自带，不新增 DLL）。
foreach(_t libop ${op_com} ${op_c_api})
  target_link_libraries(${_t} PRIVATE iphlpapi ws2_32)
endforeach()

if(OP_HAS_OPENCV)
  target_link_libraries(libop PRIVATE ${OP_OPENCV_LINK_LIBS})
  target_link_libraries(${op_com} PRIVATE ${OP_OPENCV_LINK_LIBS})
  target_link_libraries(${op_c_api} PRIVATE ${OP_OPENCV_LINK_LIBS})
endif()

set(OP_HAS_OPENCV "${OP_HAS_OPENCV}" PARENT_SCOPE)

install(FILES "${PROJECT_SOURCE_DIR}/include/libop.h" DESTINATION "${PROJECT_SOURCE_DIR}/include")
install(FILES "${PROJECT_SOURCE_DIR}/include/op_c_api.h" DESTINATION "${PROJECT_SOURCE_DIR}/include")
if(CMAKE_CL_64)
  set(_op_install_arch "x64")
else()
  set(_op_install_arch "x86")
endif()

install(TARGETS ${op_com}
  RUNTIME DESTINATION "${PROJECT_SOURCE_DIR}/bin/${_op_install_arch}"
)
install(TARGETS ${op_c_api}
  RUNTIME DESTINATION "${PROJECT_SOURCE_DIR}/bin/${_op_install_arch}"
  ARCHIVE DESTINATION "${PROJECT_SOURCE_DIR}/lib/${_op_install_arch}"
)

# MinHook 若以 DLL 形式链接(x64-windows triplet)，CMake install(TARGETS) 不会
# 自动复制第三方 imported target 的 RUNTIME，需手动把 DLL 安装到 bin 目录。
# 若以静态库形式链接(x64-windows-static triplet)，IMPORTED_LOCATION 指向 .lib，
# 已编进主 DLL，无需也不应复制到 bin —— 下方仅当路径以 .dll 结尾时才复制。
if(TARGET minhook::minhook)
  get_target_property(_minhook_dll minhook::minhook IMPORTED_LOCATION_RELEASE)
  if(NOT _minhook_dll)
    get_target_property(_minhook_dll minhook::minhook IMPORTED_LOCATION)
  endif()
  if(_minhook_dll AND _minhook_dll MATCHES "\\.dll$" AND EXISTS "${_minhook_dll}")
    install(FILES "${_minhook_dll}" DESTINATION "${PROJECT_SOURCE_DIR}/bin/${_op_install_arch}")
  endif()
endif()
