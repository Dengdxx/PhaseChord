#!/usr/bin/env python3
"""用真实 Git 与 clang-format 检查新增文件、改动行及第三方排除。"""

import os
import importlib.util
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch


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

    def test_modified_sources_share_one_patch_with_special_names(self):
        names = ['plain.c', '空 格.c', '-dash.c']
        if os.name != 'nt':
            names += ['tab\tname.c', 'quote"name.c', 'slash\\name.c',
                      'line\nbreak.c', '[glob]*.c', ':magic.c']
        for name in names:
            (self.root / name).write_text('int value() { return 1; }\n', encoding='utf-8')
        (self.root / '00-not-source.md').write_text('before\n', encoding='utf-8')
        (self.root / 'zz-not-source.txt').write_text('before\n', encoding='utf-8')
        self.commit()
        base = self.git('rev-parse', 'HEAD').strip()
        for name in names:
            (self.root / name).write_text('int value() { return    2; }\n', encoding='utf-8')
        (self.root / '00-not-source.md').write_text('after\n', encoding='utf-8')
        (self.root / 'zz-not-source.txt').write_text('after\n', encoding='utf-8')
        (self.root / 'added.c').write_text('int added( ){return 0;}\n', encoding='utf-8')
        self.commit()
        spec = importlib.util.spec_from_file_location('check_format', TOOL)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        with patch.object(module, 'git', wraps=module.git) as calls:
            sources = dict(module.changed_sources(self.root, base, 'HEAD'))
        self.assertEqual(sources[Path('added.c')], [])
        for name in names:
            self.assertEqual(sources[Path(name)], [(1, 1)])
        diffs = [call for call in calls.call_args_list if call.args[1] == 'diff']
        self.assertEqual(len(diffs), 2, 'Modified files launched separate Git patches')

    def test_renamed_source_is_checked_in_full(self):
        self.git('mv', 'legacy.c', 'renamed.c')
        self.commit()
        result = self.check()
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('renamed.c', result.stdout)

    def test_leading_dash_filename_is_checked(self):
        target = self.root / '-dash.c'
        target.write_text('int dash() { return 1; }\n', encoding='utf-8')
        self.commit()
        ok = self.check()
        self.assertEqual(ok.returncode, 0, ok.stdout + ok.stderr)
        self.assertIn('1 changed source files, 0 failed', ok.stdout)

        target.write_text('int dash() { return    2; }\n', encoding='utf-8')
        self.commit()
        bad = self.check()
        self.assertEqual(bad.returncode, 1, bad.stdout + bad.stderr)
        self.assertIn('-dash.c', bad.stdout)

    def test_dirty_checked_file_is_rejected(self):
        file = self.root / 'legacy.c'
        file.write_text(file.read_text().replace('return 2;', 'return 3;'), encoding='utf-8')
        self.commit()
        file.write_text(file.read_text().replace('return 3;', 'return 4;'), encoding='utf-8')
        result = self.check()
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
        self.assertIn('legacy.c', result.stderr)


if __name__ == "__main__":
    unittest.main()
