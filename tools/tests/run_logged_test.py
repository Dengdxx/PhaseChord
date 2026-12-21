#!/usr/bin/env python3
"""验证日志入口真实子进程的退出码、完整输出和终端摘要。"""

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


TOOL = Path(__file__).resolve().parents[1] / "run_logged.py"


class RunLoggedTest(unittest.TestCase):
    def invoke(self, directory, script):
        log = Path(directory) / "nested" / "build.log"
        result = subprocess.run(
            [sys.executable, str(TOOL), "--log", str(log), "--tail", "3",
             "--", sys.executable, "-c", script],
            capture_output=True, text=True, encoding="utf-8",
        )
        return result, log.read_text(encoding="utf-8")

    def test_success_preserves_full_log_and_ctest_summary(self):
        with tempfile.TemporaryDirectory() as directory:
            result, log = self.invoke(
                directory,
                "print('include noise\\n' * 100); "
                "print('100% tests passed, 0 tests failed out of 5'); "
                "print('Total Test time (real) = 0.01 sec')",
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(log.count("include noise"), 100)
            self.assertNotIn("include noise", result.stdout)
            self.assertIn("100% tests passed", result.stdout)
            self.assertIn("Total Test time", result.stdout)

    def test_failure_preserves_exit_code_and_only_returns_tail(self):
        with tempfile.TemporaryDirectory() as directory:
            result, log = self.invoke(
                directory,
                "import sys; print('old include\\n' * 100); "
                "print('error: header dependency missing'); sys.exit(7)",
            )
            self.assertEqual(result.returncode, 7, result.stderr)
            self.assertEqual(log.count("old include"), 100)
            self.assertLessEqual(result.stdout.count("old include"), 2)
            self.assertIn("error: header dependency missing", result.stdout)

    def test_success_preserves_new_ctest_summary(self):
        with tempfile.TemporaryDirectory() as directory:
            result, _ = self.invoke(directory, "print('100% tests passed out of 5')")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("100% tests passed out of 5", result.stdout)

    def test_cannot_start_is_a_failure(self):
        with tempfile.TemporaryDirectory() as directory:
            log = Path(directory) / "missing.log"
            result = subprocess.run(
                [sys.executable, str(TOOL), "--log", str(log), "--",
                 str(Path(directory) / "no-such-command")],
                capture_output=True, text=True,
            )
            self.assertEqual(result.returncode, 127)
            self.assertTrue(log.read_text(encoding="utf-8"))

    @unittest.skipUnless(os.name == "posix", "POSIX 进程信号")
    def test_signal_exit_uses_shell_status(self):
        with tempfile.TemporaryDirectory() as directory:
            result, _ = self.invoke(
                directory, "import os, signal; os.kill(os.getpid(), signal.SIGTERM)",
            )
            self.assertEqual(result.returncode, 143)
            self.assertIn("FAIL (143)", result.stdout)

    def test_unwritable_log_path_returns_127_without_traceback(self):
        with tempfile.TemporaryDirectory() as directory:
            result = subprocess.run(
                [sys.executable, str(TOOL), "--log", directory, "--",
                 sys.executable, "-c", "print('hello')"],
                capture_output=True, text=True, encoding="utf-8",
            )
            self.assertEqual(result.returncode, 127)
            self.assertNotIn("Traceback", result.stderr)
            self.assertIn("FAIL (127)", result.stdout)

    def test_child_stdin_receives_eof(self):
        with tempfile.TemporaryDirectory() as directory:
            result, log = self.invoke(
                directory,
                "import sys; data = sys.stdin.read(); print(f'stdin_len={len(data)}')",
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("stdin_len=0", log)


if __name__ == "__main__":
    unittest.main()
