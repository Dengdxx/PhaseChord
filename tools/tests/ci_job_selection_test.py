#!/usr/bin/env python3
"""验证 CI 只为 PR 跳过不受改动影响的任务，推送和手动运行仍全部构建。"""

import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import textwrap
import unittest


WORKFLOW = Path(__file__).resolve().parents[2] / ".github" / "workflows" / "ci.yml"
ALL = {"firmware", "desktop", "sdk"}


@unittest.skipUnless(shutil.which("git") and shutil.which("bash"), "需要 Git 和 Bash")
class CiJobSelectionTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)
        self.git("init", "--quiet", "--initial-branch=main")
        self.git("config", "user.name", "CI Job Selection Test")
        self.git("config", "user.email", "ci-job-selection@example.invalid")
        self.git("config", "commit.gpgsign", "false")
        self.commit("base.txt")

    def git(self, *arguments):
        subprocess.run(
            ["git", "-C", str(self.root), *arguments],
            check=True, capture_output=True, text=True,
        )

    def commit(self, *names):
        for name in names:
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(name, encoding="utf-8")
        self.git("add", ".")
        self.git("commit", "--quiet", "-m", "fixture")

    def merge_pull_request(self, *names):
        """模拟 GitHub 检出的 PR 合并提交，目标分支在 PR 分出后另有固件改动。"""
        self.git("checkout", "--quiet", "-B", "feature", "main")
        self.commit(*names)
        self.git("checkout", "--quiet", "main")
        self.commit("phasechord/src/target_branch_only.c")
        self.git("merge", "--quiet", "--no-ff", "--no-edit", "feature")

    def select(self, event):
        workflow = WORKFLOW.read_text(encoding="utf-8")
        start = re.search(r"(?m)^ +affected\(\) \{$", workflow)
        self.assertIsNotNone(start, "workflow must select affected jobs")
        tee = '| tee -a "$GITHUB_OUTPUT"'
        end = workflow.index(tee, start.end()) + len(tee)
        output = self.root / ".git" / "output"
        result = subprocess.run(
            ["bash", "-e", "-o", "pipefail", "-c",
             textwrap.dedent(workflow[start.start():end])],
            cwd=self.root, capture_output=True, text=True,
            env=os.environ | {"GITHUB_EVENT_NAME": event, "GITHUB_OUTPUT": str(output)},
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        values = dict(line.split("=") for line in output.read_text().splitlines())
        self.assertEqual(set(values), ALL)
        return {job for job, value in values.items() if value == "true"}

    def test_pull_request_selects_affected_jobs(self):
        for names, expected in [
            (["docs/build.md", "README.md", "hardware/board.pdf"], set()),
            (["desktop/src/main.cpp"], {"desktop"}),
            (["sdk/src/bus.cpp"], {"sdk"}),
            (["desktop/src/main.cpp", "sdk/src/bus.cpp"], {"desktop", "sdk"}),
            (["phasechord/src/motor/servo.cpp"], ALL),
            (["phasechord/tools/ocd.ps1"], ALL),
            (["tools/run_logged.py"], ALL),
            ([".github/workflows/ci.yml"], ALL),
            (["new-top-level/file.txt"], ALL),
        ]:
            with self.subTest(names=names):
                self.setUp()
                self.merge_pull_request(*names)
                self.assertEqual(self.select("pull_request"), expected)

    def test_other_events_run_everything(self):
        self.merge_pull_request("docs/build.md")
        for event in ["push", "workflow_dispatch"]:
            with self.subTest(event=event):
                (self.root / ".git" / "output").unlink(missing_ok=True)
                self.assertEqual(self.select(event), ALL)

    def test_git_failure_runs_everything(self):
        # 仓库只有一个提交，没有可比较的父提交。
        self.assertEqual(self.select("pull_request"), ALL)


if __name__ == "__main__":
    unittest.main()
