"""单 DLL 构建兼容入口，委托 _wb_build.py，不复制环境或构建逻辑。

默认使用 build/nmake-x64-static-Release，保持统一入口的现有默认目标：
op_x64、op_c_api_x64、op_test。只构建交付件可传 op_c_api_x64。--build-dir
覆盖默认目录，其他位置参数保持原 target 用法，返回统一入口的真实退出码。

用法：
    python scripts/build/_build_onedll.py op_c_api_x64
    python scripts/build/_build_onedll.py --build-dir build/nmake-x64-static-unpacked-Release op_c_api_x64

先运行 _configure_onedll.py；本入口不配置首次构建、不复制依赖、不同步发布件。
--help 只显示帮助，参数、dep-guard、再生成和构建均由统一入口处理。
"""
import os
import sys

from _wb_build import REPO, main


if __name__ == "__main__":
    sys.exit(main(default_build_dir=os.path.join(REPO, "build", "nmake-x64-static-Release"),
                  description=__doc__))
