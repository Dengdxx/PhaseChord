#!/usr/bin/env python3
"""用真实 Git rebase 验证 CI 格式检查的基线选择。"""

import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import textwrap
import unittest


WORKFLOW = Path(__file__).resolve().parents[2] / ".github" / "workflows" / "ci.yml"


@unittest.skipUnless(shutil.which("git") and shutil.which("bash"), "需要 Git 和 Bash")
class FormatBaseTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)
        self.git("init", "--quiet", "--initial-branch=main")
        self.git("config", "user.name", "Format Base Test")
        self.git("config", "user.email", "format-base@example.invalid")
        self.git("config", "commit.gpgsign", "false")
        self.commit("base.txt", "initial")
        self.git("checkout", "--quiet", "-b", "feature")
        self.old_tip = self.commit("feature.txt", "first")
        self.git("checkout", "--quiet", "main")
        self.main_tip = self.commit("base.txt", "advanced main")
        self.git("update-ref", "refs/remotes/origin/main", self.main_tip)
        self.git("rebase", "main", "feature")
        self.previous_tip = self.git("rev-parse", "HEAD").strip()
        self.commit("feature.txt", "second")

    def git(self, *arguments):
        return subprocess.check_output(
            ["git", "-C", str(self.root), *arguments],
            text=True, stderr=subprocess.PIPE,
        )

    def commit(self, name, contents):
        (self.root / name).write_text(contents, encoding="utf-8")
        self.git("add", ".")
        self.git("commit", "--quiet", "-m", "fixture")
        return self.git("rev-parse", "HEAD").strip()

    def select(self, before):
        workflow = WORKFLOW.read_text(encoding="utf-8")
        start = re.search(r'(?m)^( +)base="\$FORMAT_BASE"$', workflow)
        self.assertIsNotNone(start, "workflow must select a format base")
        end = workflow.index("python3 tools/check_format.py", start.end())
        script = textwrap.dedent(workflow[start.start():end].rstrip())
        env = os.environ.copy()
        env["FORMAT_BASE"] = before
        result = subprocess.run(
            ["bash", "-eu", "-o", "pipefail", "-c",
             script + '\nprintf "%s" "$base"\n'],
            cwd=self.root, env=env, capture_output=True, text=True,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout.strip()

    def test_fast_forward_keeps_previous_tip(self):
        self.assertEqual(self.select(self.previous_tip), self.previous_tip)

    def test_rewritten_history_uses_main_merge_base(self):
        self.assertEqual(self.select(self.old_tip), self.main_tip)

    def test_missing_old_commit_uses_main_merge_base(self):
        self.assertEqual(self.select("f" * 40), self.main_tip)

    def test_new_branch_uses_main_merge_base(self):
        for before in ["", "0" * 40]:
            with self.subTest(before=before):
                self.assertEqual(self.select(before), self.main_tip)


if __name__ == "__main__":
    unittest.main()
