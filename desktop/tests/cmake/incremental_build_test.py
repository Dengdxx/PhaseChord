#!/usr/bin/env python3
"""用真实 Ninja 正例和丢失依赖的反例验证增量构建检查。"""

import argparse
from contextlib import contextmanager
import ctypes
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch


DESKTOP = Path(__file__).resolve().parents[2]
COMPILER = None


class IncrementalBuildTest(unittest.TestCase):
    def select_code_page(self, code_page):
        if sys.platform == "win32":
            result = subprocess.run(
                [os.environ["COMSPEC"], "/d", "/c", f"chcp {code_page} >nul"],
                capture_output=True,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(ctypes.windll.kernel32.GetConsoleOutputCP(), code_page)

    @contextmanager
    def console_encoding(self):
        if sys.platform != "win32":
            yield
            return
        kernel = ctypes.windll.kernel32
        original_input = kernel.GetConsoleCP()
        original_output = kernel.GetConsoleOutputCP()
        try:
            spec = importlib.util.spec_from_file_location(
                "msvc_environment", DESKTOP / "tools" / "msvc-env.py"
            )
            helper = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(helper)
            helper.prepare_console()
            self.select_code_page(65001)
            yield
        finally:
            if not original_output:
                kernel.FreeConsole()
            else:
                kernel.SetConsoleCP(original_input)
                kernel.SetConsoleOutputCP(original_output)

    def run_fixture(self, broken, fail_rebuild=False, headless=False, compiler_arguments=False):
        with self.console_encoding(), tempfile.TemporaryDirectory(prefix="phasechord incremental 中文 ") as temporary:
            directory = Path(temporary).resolve()
            source = directory / "source"
            build = directory / "build"
            shutil.copytree(DESKTOP / "tests" / "cmake" / "incremental", source)
            # 环境入口本身也置于带空格的路径，覆盖 cmd launcher 的参数转交。
            environment = directory / "environment with spaces"
            (environment / "cmake").mkdir(parents=True)
            (environment / "tools").mkdir()
            shutil.copy2(DESKTOP / "cmake" / "MsvcEnvironment.cmake", environment / "cmake")
            shutil.copy2(DESKTOP / "tools" / "msvc-env.cmd", environment / "tools")
            shutil.copy2(DESKTOP / "tools" / "msvc-env.py", environment / "tools")
            # CREATE_NO_WINDOW 仍可有隐藏控制台；此反例需要真正未附加控制台的进程。
            creation_flags = subprocess.DETACHED_PROCESS if headless else 0
            if headless:
                no_console = subprocess.run(
                    [sys.executable, "-c",
                     "import ctypes; print(ctypes.windll.kernel32.GetConsoleOutputCP())"],
                    capture_output=True, encoding="utf-8", creationflags=creation_flags,
                )
                self.assertEqual(no_console.returncode, 0, no_console.stderr)
                self.assertEqual(no_console.stdout.strip(), "0")
            cmake_file = source / "CMakeLists.txt"
            cmake_file.write_text(
                cmake_file.read_text(encoding="utf-8").replace(
                    '"../../../cmake/MsvcEnvironment.cmake"',
                    '"' + (environment / "cmake" / "MsvcEnvironment.cmake").as_posix() + '"',
                ),
                encoding="utf-8",
            )
            command = [
                "cmake", "-S", str(source), "-B", str(build), "-G", "Ninja",
                "-DCMAKE_BUILD_TYPE=Release",
                "-DBREAK_HEADER_DEPENDENCIES=" + ("ON" if broken else "OFF"),
            ]
            if COMPILER:
                command.append("-DCMAKE_CXX_COMPILER=" + COMPILER)
            if compiler_arguments:
                header = source / "probe.hpp"
                header.write_text(
                    header.read_text(encoding="utf-8") +
                    "\n#if PHASECHORD_COMPILER_ARGUMENT != 1 || PHASECHORD_SECOND_ARGUMENT != 2\n"
                    '#error "Compiler arguments were not preserved."\n'
                    "#endif\n",
                    encoding="utf-8",
                )
                if sys.platform == "win32":
                    flags = "/W4 /DPHASECHORD_COMPILER_ARGUMENT=1 /DPHASECHORD_SECOND_ARGUMENT=2"
                else:
                    flags = "-DPHASECHORD_COMPILER_ARGUMENT=1 -DPHASECHORD_SECOND_ARGUMENT=2"
                command.append("-DCMAKE_CXX_COMPILER_ARG1=" + flags)
            # CMake 生成 Ninja 前缀时也读取自身控制台编码，配置与编译须经同一入口。
            if sys.platform == "win32":
                command = [
                    os.environ["COMSPEC"], "/d", "/c", "call",
                    str(environment / "tools" / "msvc-env.cmd"), *command,
                ]
            configured = subprocess.run(
                command, capture_output=True, encoding="utf-8", errors="replace",
                creationflags=creation_flags,
            )
            self.assertEqual(configured.returncode, 0, configured.stdout + configured.stderr)
            if sys.platform == "win32":
                compiler_info = next(build.glob("CMakeFiles/*/CMakeCXXCompiler.cmake"))
                self.assertIn(
                    'set(CMAKE_CXX_COMPILER_ID "MSVC")',
                    compiler_info.read_text(encoding="utf-8"),
                )
            # Windows 先在 UTF-8 下配置，再切回 GBK 裸跑 Ninja，编译入口须自行恢复一致编码。
            self.select_code_page(936)
            built = subprocess.run(
                ["ninja", "-C", str(build)],
                capture_output=True, encoding="utf-8", errors="replace", creationflags=creation_flags,
            )
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            header = source / "probe.hpp"
            original_bytes = header.read_bytes()
            original_time = header.stat().st_mtime_ns
            suffix = "obj" if sys.platform == "win32" else "o"
            self.select_code_page(936)
            if fail_rebuild:
                spec = importlib.util.spec_from_file_location(
                    "incremental_check", DESKTOP / "tools" / "check-incremental-build.py"
                )
                checker = importlib.util.module_from_spec(spec)
                spec.loader.exec_module(checker)
                build_count = 0
                real_build = checker.run_build

                def build_then_fail(command, log_file):
                    nonlocal build_count
                    build_count += 1
                    if build_count == 3:
                        self.assertNotEqual(header.read_bytes(), original_bytes)
                        raise RuntimeError("Injected rebuild failure")
                    real_build(command, log_file)

                with patch.object(checker, "run_build", side_effect=build_then_fail):
                    with self.assertRaisesRegex(RuntimeError, "Injected rebuild failure"):
                        checker.check_incremental_build(
                            build, source, Path("probe.hpp"),
                            f"CMakeFiles/include_probe.dir/main.cpp.{suffix}", "ninja",
                            build / "incremental.log",
                        )
                self.assertEqual(header.read_bytes(), original_bytes)
                self.assertEqual(header.stat().st_mtime_ns, original_time)
                return
            checked = subprocess.run(
                [
                    sys.executable, str(DESKTOP / "tools" / "check-incremental-build.py"),
                    "--build-dir", str(build), "--source-dir", str(source), "--header", "probe.hpp",
                    "--object", f"CMakeFiles/include_probe.dir/main.cpp.{suffix}",
                ],
                capture_output=True, encoding="utf-8", errors="replace", creationflags=creation_flags,
            )
            self.assertEqual(header.read_bytes(), original_bytes)
            self.assertEqual(header.stat().st_mtime_ns, original_time)
            if broken:
                self.assertNotEqual(checked.returncode, 0)
                self.assertIn("did not record", checked.stderr)
            else:
                self.assertEqual(checked.returncode, 0, checked.stdout + checked.stderr)
                self.assertIn('"recompiled": true', checked.stdout)
                generated = subprocess.run(
                    ["ninja", "-C", str(build), "-t", "deps",
                     f"CMakeFiles/include_probe.dir/generated.cpp.{suffix}"],
                    capture_output=True, encoding="utf-8", errors="replace", creationflags=creation_flags,
                )
                self.assertEqual(generated.returncode, 0, generated.stdout + generated.stderr)
                # 编译器可隐式附加系统头文件；生成源不应依赖夹具的自有头文件。
                dependencies = [
                    Path(line.strip()).resolve()
                    for line in generated.stdout.splitlines() if line.startswith("    ")
                ]
                self.assertTrue(
                    all(os.path.normcase(str(path)) == os.path.normcase(str(build / "generated.cpp"))
                        for path in dependencies
                        if path.is_relative_to(source) or path.is_relative_to(build)),
                    generated.stdout,
                )

    def test_header_change_rebuilds_with_zero_dependency_generated_source(self):
        self.run_fixture(False)

    def test_lost_header_dependencies_are_rejected(self):
        self.run_fixture(True)

    def test_failed_rebuild_restores_header(self):
        self.run_fixture(False, fail_rebuild=True)

    def test_multiple_compiler_arguments_are_preserved(self):
        self.run_fixture(False, compiler_arguments=True)

    @unittest.skipUnless(sys.platform == "win32", "Windows 无控制台进程回归")
    def test_headless_configuration_and_bare_ninja(self):
        self.run_fixture(False, headless=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--compiler")
    arguments, remaining = parser.parse_known_args()
    COMPILER = arguments.compiler
    unittest.main(argv=[sys.argv[0], *remaining])
