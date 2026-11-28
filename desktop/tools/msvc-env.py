#!/usr/bin/env python3
"""以统一 UTF-8 控制台和诊断语言执行 MSVC 构建命令，保留原有输入输出管道。"""

import ctypes
from ctypes import wintypes
import os
import subprocess
import sys


def prepare_console():
    if os.name != "nt":
        return False
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.GetConsoleWindow.restype = wintypes.HWND
    allocated = kernel.GetConsoleOutputCP() == 0
    if allocated:
        if not kernel.AllocConsole():
            raise ctypes.WinError(ctypes.get_last_error())
        # CI 的子进程没有控制台，临时分配的控制台只承担编码与继承职责。
        window = kernel.GetConsoleWindow()
        if window:
            user = ctypes.WinDLL("user32", use_last_error=True)
            user.ShowWindow.argtypes = (wintypes.HWND, ctypes.c_int)
            user.ShowWindow(window, 0)
    if not kernel.SetConsoleCP(65001) or not kernel.SetConsoleOutputCP(65001):
        raise ctypes.WinError(ctypes.get_last_error())
    return allocated


def main():
    try:
        prepare_console()
        os.environ["VSLANG"] = "1033"
        if not sys.argv[1:]:
            return 0
        # AllocConsole 可能修改 Win32 标准句柄，显式保留 Python 启动时收到的 Ninja/日志管道。
        return subprocess.run(
            sys.argv[1:], stdin=sys.stdin, stdout=sys.stdout, stderr=sys.stderr, check=False,
        ).returncode
    except OSError as error:
        print(f"MSVC environment failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
