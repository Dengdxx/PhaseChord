#!/usr/bin/env python3
"""用真实 Git 与 clang-format 检查新增文件、改动行及第三方排除。"""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


TOOL = Path(__file__).resolve().parents[1] / "check_format.py"
FORMATTER = os.environ.get("CLANG_FORMAT", "clang-format")


@unittest.skipUnless(shutil.which(FORMATTER), "需要 LLVM 21+ clang-format")
class CheckFormatTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)
        self.git("init", "--quiet")
        self.git("config", "user.email", "format-test@example.invalid")
        self.git("config", "user.name", "Format Test")
        (self.root / ".clang-format").write_text("BasedOnStyle: Google\n", encoding="utf-8")
        (self.root / ".clang-format-ignore").write_text("phasechord/Drivers/**\n", encoding="utf-8")
        (self.root / "legacy.c").write_text(
            "int legacy( ){return 1;}\n" + "\n" * 12 +
            "int touched() { return 2; }\n", encoding="utf-8",
        )
        self.commit()
        self.base = self.git("rev-parse", "HEAD").strip()

    def git(self, *args):
        return subprocess.check_output(
            ["git", "-C", str(self.root), *args], text=True, stderr=subprocess.PIPE,
        )

    def commit(self):
        self.git("add", ".")
        self.git("commit", "--quiet", "-m", "fixture")

    def check(self, base=None):
        return subprocess.run(
            [sys.executable, str(TOOL), "--root", str(self.root),
             "--base", base or self.base, "--clang-format", FORMATTER],
            capture_output=True, text=True,
        )

    def test_unchanged_legacy_lines_do_not_fail(self):
        file = self.root / "legacy.c"
        file.write_text(file.read_text().replace("return 2;", "return 3;"), encoding="utf-8")
        self.commit()
        result = self.check()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("1 changed source files, 0 failed", result.stdout)

    def test_changed_line_violation_fails(self):
        file = self.root / "legacy.c"
        file.write_text(file.read_text().replace("return 2;", "return    3;"), encoding="utf-8")
        self.commit()
        result = self.check()
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("legacy.c", result.stdout)

    def test_added_file_is_checked_in_full(self):
        (self.root / "added.cpp").write_text("int added( ){return 0;}\n", encoding="utf-8")
        self.commit()
        result = self.check()
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("added.cpp", result.stdout)

    def test_color_always_does_not_hide_changed_lines(self):
        self.git("config", "color.ui", "always")
        file = self.root / "legacy.c"
        file.write_text(file.read_text().replace("return 2;", "return    3;"), encoding="utf-8")
        self.commit()
        result = self.check()
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("legacy.c", result.stdout)

    def test_ignored_vendor_file_and_removed_source_are_accepted(self):
        vendor = self.root / "phasechord" / "Drivers" / "vendor.c"
        vendor.parent.mkdir(parents=True)
        vendor.write_text("int vendor( ){return 0;}\n", encoding="utf-8")
        (self.root / "legacy.c").unlink()
        self.commit()
        result = self.check()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_invalid_base_is_a_failure(self):
        result = self.check("missing-ref")
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
