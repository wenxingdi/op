"""Compatibility entry point for the unified master build."""
from pathlib import Path
import runpy

runpy.run_path(str(Path(__file__).with_name("_wb_build.py")), run_name="__main__")
