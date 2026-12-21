#!/usr/bin/env python3
"""按仓库 clang-format 规则检查新增文件和改动行，保留存量未改动格式。"""

import argparse
from bisect import bisect_right
import os
from pathlib import Path
import re
import subprocess
import sys
import xml.etree.ElementTree as ET


SOURCE_SUFFIXES = {".c", ".h", ".cc", ".hh", ".cpp", ".hpp", ".cxx", ".hxx", ".inc", ".inl"}
HUNK = re.compile(rb"^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@")


def git(root, *args):
    """读取指定仓库；Git 命令失败时保留异常，不能把读取失败当作检查通过。"""
    return subprocess.check_output(["git", "-C", str(root), *args], stderr=subprocess.PIPE)


def resolve_commit(root, ref):
    return git(root, "rev-parse", "--verify", "--end-of-options", ref + "^{commit}").decode().strip()


def changed_sources(root, base, head):
    """返回新增文件的完整范围或已有文件新增行；重命名按新增文件检查。"""
    entries = git(
        root, "diff", "--no-color", "--no-ext-diff", "--no-textconv", "--no-renames",
        "--name-status", "-z", "--diff-filter=AM", base, head, "--",
    ).split(b"\0")
    records = [(status, Path(os.fsdecode(name)))
               for status, name in zip(entries[::2], entries[1::2])]
    sources = [(status, relative) for status, relative in records
               if relative.suffix.lower() in SOURCE_SUFFIXES]
    modified = [relative for status, relative in records if status == b"M"]
    ranges_by_file = {}
    if any(status == b"M" for status, _ in sources):
        patch = git(
            root, "diff", "--no-color", "--no-ext-diff", "--no-textconv", "--no-renames",
            "--unified=0", "--diff-filter=M", base, head, "--",
        )
        # 读取全部 M 补丁，避免大批路径超过 Windows 命令行上限；按 Git 顺序匹配文件边界。
        files = iter(modified)
        for line in patch.splitlines():
            if line.startswith(b"diff --git "):
                ranges = ranges_by_file[next(files)] = []
            match = HUNK.match(line)
            if match:
                start = int(match[1])
                count = int(match[2]) if match[2] is not None else 1
                if count:
                    ranges.append((start, start + count - 1))
    for status, relative in sources:
        if status == b"A":
            yield relative, []
        elif ranges_by_file.get(relative):
            yield relative, ranges_by_file[relative]


def check(root, base, head, formatter):
    """检查当前检出的 head 文件；失败输出编译器诊断并返回非零。"""
    base = resolve_commit(root, base)
    head = resolve_commit(root, head)
    if resolve_commit(root, "HEAD") != head:
        raise ValueError("--head 必须是当前检出的提交，以免检查另一版本的文件")
    targets = list(changed_sources(root, base, head))
    if targets:
        dirty = {
            Path(os.fsdecode(item))
            for item in git(root, "diff", "--name-only", "-z", "HEAD", "--").split(b"\0")
            if item
        }
        for relative, _ in targets:
            if relative in dirty:
                raise ValueError(f"工作区存在未提交改动，无法按 HEAD 检查：{relative}")
    checked = 0
    failed = 0
    for relative, ranges in targets:
        command = [formatter, "--style=file", "--output-replacements-xml"]
        for start, end in ranges:
            command.append(f"--lines={start}:{end}")
        command.extend(["--", str(relative)])
        completed = subprocess.run(
            command, cwd=root, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )
        checked += 1
        if completed.returncode:
            failed += 1
            print(completed.stderr.decode("utf-8", errors="replace"), end="")
            continue
        # clang-format 自己执行 .clang-format-ignore；忽略文件没有 XML 输出。
        if not completed.stdout.strip():
            continue
        replacements = ET.fromstring(completed.stdout)
        if replacements.get("incomplete_format") == "true":
            failed += 1
            print(f"{relative}: clang-format could not parse the changed source.")
            continue
        source = (root / relative).read_bytes()
        starts = []
        offset = 0
        for line in source.splitlines(keepends=True):
            starts.append(offset)
            offset += len(line)
        spans = [
            (starts[start - 1], starts[end] if end < len(starts) else len(source))
            for start, end in ranges
        ]
        violations = []
        for replacement in replacements.findall("replacement"):
            offset = int(replacement.attrib["offset"])
            length = int(replacement.attrib["length"])
            line = bisect_right(starts, offset)
            # --lines 仍可能整理相邻未改行（例如压缩大片空行）。
            # 仅把真正触及新增行的替换算作违规，避免要求整理存量格式。
            touches_change = (
                not ranges
                or (length == 0 and any(start <= line <= end for start, end in ranges))
                or any(offset < end and offset + length > start for start, end in spans)
            )
            if touches_change:
                violations.append(max(1, line))
        if violations:
            failed += 1
            for line in sorted(set(violations)):
                print(f"{relative}:{line}: error: code should be clang-formatted")
    print(f"clang-format: {checked} changed source files, {failed} failed.")
    return int(failed != 0)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", required=True, help="改动前的 Git 提交或引用")
    parser.add_argument("--head", default="HEAD", help="当前检出的提交，默认 HEAD")
    parser.add_argument("--clang-format", default="clang-format", help="LLVM 21+ clang-format")
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    args = parser.parse_args(argv)
    try:
        return check(args.root, args.base, args.head, args.clang_format)
    except (OSError, ValueError, ET.ParseError, subprocess.CalledProcessError) as error:
        print(f"clang-format check failed: {error}", file=sys.stderr)
        if isinstance(error, subprocess.CalledProcessError):
            print(error.stderr.decode("utf-8", errors="replace"), file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
