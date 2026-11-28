#!/usr/bin/env python3
"""验证真实 Ninja 对象的头文件依赖与仅改头文件后的增量重编译。"""

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import time


def normalized_path(path, base):
    return os.path.normcase(str((base / path).resolve()))


def log_record(build_dir, object_name):
    records = []
    for line in (build_dir / ".ninja_log").read_text(encoding="utf-8").splitlines():
        fields = line.split("\t")
        if len(fields) == 5 and fields[3] == object_name:
            records.append(tuple(fields[:3]))
    if not records:
        raise RuntimeError(f"Ninja did not record a build for {object_name}.")
    return records[-1]


def run_build(command, log_file):
    with log_file.open("ab") as log:
        log.write(("\n$ " + json.dumps(command, ensure_ascii=False) + "\n").encode("utf-8"))
        log.flush()
        result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=False)
    if result.returncode:
        tail = "\n".join(log_file.read_text(encoding="utf-8", errors="replace").splitlines()[-35:])
        raise RuntimeError(f"Build failed ({result.returncode}); full log: {log_file}\n{tail}")


def check_dependencies(ninja, build_dir, object_name, header):
    result = subprocess.run(
        [ninja, "-C", str(build_dir), "-t", "deps", object_name],
        capture_output=True,
        encoding="utf-8",
        errors="replace",
        check=False,
    )
    if result.returncode:
        raise RuntimeError(f"Ninja dependency query failed:\n{result.stdout}{result.stderr}")
    dependencies = [line.strip() for line in result.stdout.splitlines() if line.startswith("    ")]
    expected = normalized_path(header, build_dir)
    if not any(normalized_path(Path(path), build_dir) == expected for path in dependencies):
        raise RuntimeError(
            f"Ninja did not record {header} as a dependency of {object_name}. "
            "For an existing MSVC build, regenerate with cmake --fresh before retrying."
        )
    return len(dependencies)


def check_incremental_build(build_dir, source_dir, header_name, object_name, ninja, log_file):
    build_dir = build_dir.resolve()
    source_dir = source_dir.resolve()
    header = (source_dir / header_name).resolve()
    if not header.is_file():
        raise RuntimeError(f"Header does not exist: {header}")
    if not (build_dir / "build.ninja").is_file():
        raise RuntimeError(f"Not a configured Ninja build: {build_dir}")
    if object_name is None:
        object_name = "CMakeFiles/bench_cli.dir/src/cli/cli.cpp."
        object_name += "obj" if os.name == "nt" else "o"
    object_path = build_dir / object_name
    log_file = log_file.resolve()
    log_file.parent.mkdir(parents=True, exist_ok=True)
    build = [ninja, "-C", str(build_dir), object_name]
    run_build(build, log_file)
    dependency_count = check_dependencies(ninja, build_dir, object_name, header)
    original_record = log_record(build_dir, object_name)
    original_object_time = object_path.stat().st_mtime_ns
    run_build(build, log_file)
    if log_record(build_dir, object_name) != original_record:
        raise RuntimeError(f"{object_name} is not up to date before the header-only change.")

    original_header = header.read_bytes()
    original_stat = header.stat()
    try:
        header.write_bytes(original_header + "\n// PhaseChord 头文件增量依赖检查。\n".encode("utf-8"))
        timestamp = max(time.time_ns(), original_object_time + 1_000_000)
        os.utime(header, ns=(original_stat.st_atime_ns, timestamp))
        run_build(build, log_file)
        if (log_record(build_dir, object_name) == original_record
                or object_path.stat().st_mtime_ns == original_object_time):
            raise RuntimeError(f"Changing only {header} did not rebuild {object_name}.")
        check_dependencies(ninja, build_dir, object_name, header)
    finally:
        header.write_bytes(original_header)
        os.utime(header, ns=(original_stat.st_atime_ns, original_stat.st_mtime_ns))

    return {
        "object": object_name,
        "header": str(header),
        "dependencies": dependency_count,
        "recompiled": True,
        "log": str(log_file),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--source-dir", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--header", type=Path, default=Path("src/cli/cli.hpp"))
    parser.add_argument("--object", dest="object_name")
    parser.add_argument("--ninja", default="ninja")
    parser.add_argument("--log-file", type=Path)
    arguments = parser.parse_args()
    log_file = arguments.log_file or arguments.build_dir / "logs" / "incremental-build.log"
    try:
        result = check_incremental_build(
            arguments.build_dir, arguments.source_dir, arguments.header,
            arguments.object_name, arguments.ninja, log_file,
        )
    except (OSError, RuntimeError) as error:
        print(f"Incremental build check failed: {error}", file=sys.stderr)
        return 1
    print(json.dumps(result))
    return 0


if __name__ == "__main__":
    sys.exit(main())
