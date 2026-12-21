#!/usr/bin/env python3
"""将构建或测试的完整输出落盘，只向终端返回摘要，并保留命令退出码。"""

import argparse
from collections import deque
from pathlib import Path
import re
import subprocess
import sys
import time


def run(command, log_path, tail_lines=25):
    """直接执行参数列表；调用方需提供可写日志路径，启动或写日志失败返回 127。"""
    log_path = Path(log_path)
    started = time.monotonic()
    log_readable = True
    try:
        log_path.parent.mkdir(parents=True, exist_ok=True)
        with log_path.open("wb") as log:
            completed = subprocess.run(
                command,
                stdin=subprocess.DEVNULL,
                stdout=log,
                stderr=subprocess.STDOUT,
            )
        code = completed.returncode
        if code < 0:
            code = (code & 0xFFFFFFFF) if sys.platform == "win32" else (128 - code)
    except OSError as error:
        code = 127
        try:
            log_path.write_text(f"{error}\n", encoding="utf-8")
        except OSError as write_error:
            log_readable = False
            print(f"{error} (log write failed: {write_error})", file=sys.stderr, flush=True)

    elapsed = time.monotonic() - started
    status = "OK" if code == 0 else f"FAIL ({code})"
    print(f"{status}: {command[0]} ({elapsed:.1f}s); log: {log_path}", flush=True)
    if not log_readable:
        return code
    try:
        if code:
            with log_path.open(encoding="utf-8", errors="replace") as log:
                for line in deque(log, maxlen=tail_lines):
                    print(line, end="")
        else:
            with log_path.open(encoding="utf-8", errors="replace") as log:
                for line in log:
                    if re.match(r"^\d+% tests passed\b|^Total Test time \(real\)", line):
                        print(line, end="")
    except OSError as read_error:
        print(f"log read failed: {read_error}", file=sys.stderr, flush=True)
    return code


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--log", required=True, type=Path, help="完整 stdout/stderr 日志")
    parser.add_argument("--tail", default=25, type=int, help="失败时输出的末尾行数")
    parser.add_argument("command", nargs=argparse.REMAINDER, help="-- 后的命令及参数")
    args = parser.parse_args(argv)
    command = args.command
    if command and command[0] == "--":
        command = command[1:]
    if not command:
        parser.error("请在 -- 后提供要执行的命令")
    if args.tail < 1:
        parser.error("--tail 必须大于零")
    return run(command, args.log, args.tail)


if __name__ == "__main__":
    sys.exit(main())
