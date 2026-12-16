#!/usr/bin/env python3
"""用模拟 CLI 子进程验证复测编排、失败收尾及结果归档。"""

import copy
import hashlib
import importlib.util
import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SPEC = importlib.util.spec_from_file_location(
    "retest", Path(__file__).resolve().parents[2] / "tools" / "retest.py"
)
retest = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(retest)
UID = "0123456789abcdef01234567"
DESKTOP = Path(__file__).resolve().parents[2]
REAL_CLI = Path(os.environ.get(
    "PHASECHORD_CLI", str(DESKTOP / "build" / "desktop" / ("phasechord.exe" if os.name == "nt" else "phasechord"))
))


def configuration(value):
    return {
        "board_uid": UID,
        "config_version": 2,
        "parameters": {"motor": {"current_limit_a": value}, "assembly": {"direction": -1}},
        "tables": {"encoder_correction": [0, 1], "cogging": [2, 3]},
    }


class MockCli:
    def __init__(self, failure="", offline_cli=None):
        self.failure, self.commands, self.offline_cli = failure, [], offline_cli
        self.original = configuration(0.2)
        self.current = copy.deepcopy(self.original)
        self.status = {"state": "idle", "pwm": 0, "armed": 0, "fault": 0}
        self.info = {"ok": True, "board_uid": UID, "fw": 3, "build_type": "Release", "build_revision": "dirty"}
        self.acted = False

    def __call__(self, argv, stdout, stderr, timeout, check):
        self.commands.append(argv)
        if "--cli" not in argv:
            stdout.write(b"0x20000000: 00000004 00000001\n")
            return subprocess.CompletedProcess(argv, 0)
        arguments, reply, code = argv[2:], None, 0
        if arguments[0] == "list":
            stdout.write(b"P0 Chip identity\nP3 Current step\n")
        elif arguments[0] == "command":
            if arguments[1] == "info":
                if self.failure == "info":
                    code = 1
                else:
                    reply = self.info
            elif arguments[1] == "status":
                if self.failure == "lost-status" and self.acted:
                    code = 1
                else:
                    reply = self.status
            elif arguments[1] == "estop":
                self.status = {"state": "fault", "pwm": 0, "armed": 0, "fault": 9}
                reply = {"ok": True}
            else:
                raise AssertionError("不支持的手工命令：" + arguments[1])
        elif arguments[:2] == ["config", "backup"]:
            saved = copy.deepcopy(self.current)
            if self.failure == "float32-readback" or self.offline_cli:
                saved = normalize_floats(saved)
            if self.failure == "table-readback" and Path(arguments[2]).name == "configuration-applied.json":
                saved["tables"]["cogging"][0] += 1
            if self.failure == "integer-readback" and Path(arguments[2]).name == "configuration-applied.json":
                saved["parameters"]["board"]["command_timeout_ms"] += 1
            Path(arguments[2]).write_text(json.dumps(saved), encoding="utf-8")
            reply = {"backup": arguments[2], "board_uid": UID}
        elif arguments[:2] == ["config", "diff"]:
            if self.offline_cli:
                # 只把离线比较交给生产 CLI；所有板卡命令仍由此替身响应。
                return subprocess.run(
                    [str(self.offline_cli), "--cli", *arguments],
                    stdout=stdout, stderr=stderr, timeout=timeout, check=check,
                    env={**os.environ, "QT_QPA_PLATFORM": "offscreen"},
                )
            before, after = [normalize_floats(retest.load_json(Path(path))) for path in arguments[2:4]]
            reply = {
                "metadata": {
                    key: [before.get(key), after.get(key)]
                    for key in ("board_uid", "motor", "assembly") if before.get(key) != after.get(key)
                },
                "parameters": {
                    group: {
                        key: [value, after["parameters"][group].get(key)]
                        for key, value in values.items() if value != after["parameters"][group].get(key)
                    }
                    for group, values in before["parameters"].items()
                },
                "tables": {
                    name: [{"index": index, "old": left, "new": right}
                           for index, (left, right) in enumerate(zip(values, after["tables"][name])) if left != right]
                    for name, values in before["tables"].items()
                },
            }
        elif arguments[:2] == ["config", "restore"]:
            if self.failure == "rollback" and Path(arguments[2]).name == "configuration-before.json":
                code = 7
            else:
                self.current = retest.load_json(Path(arguments[2]))
                if self.failure == "partial-apply" and Path(arguments[2]).name == "configuration.json":
                    code = 5
                else:
                    reply = {"applied": True, "readback_verified": True}
        elif arguments[0] == "doctor":
            ready = self.failure != "not-ready"
            reply = {"info": self.info, "status": self.status, "actions": {"current": {"ready": ready}}}
            code = int(not ready)
        elif arguments[:2] == ["trial", "iq-step"]:
            self.acted = True
            out = Path(arguments[arguments.index("--out") + 1])
            out.mkdir()
            amps = float(arguments[arguments.index("--amps") + 1])
            if self.failure in ("action", "timeout", "interrupt"):
                self.status = {"state": "current", "pwm": 1, "armed": 0, "fault": 0}
                if self.failure == "timeout":
                    raise subprocess.TimeoutExpired(argv, timeout)
                if self.failure == "interrupt":
                    raise KeyboardInterrupt()
                code = 9
            verdict = "fail" if code or self.failure == "bad-verdict" else "pending"
            (out / "result.json").write_text(
                json.dumps({"stage": "trial", "result": verdict, "info": self.info, "metrics": {"amps": amps}}),
                encoding="utf-8",
            )
            stdout.write((verdict.upper() + " trial\n").encode())
        else:
            raise AssertionError("不支持的 CLI 调用：" + repr(arguments))
        if reply is not None:
            stdout.write(json.dumps(reply).encode())
        if code:
            stderr.write(b"simulated failure\n")
        return subprocess.CompletedProcess(argv, code)


def normalize_floats(value):
    # 模拟回备份的 float32 读数；整数保持原值，生产类型合同另由真实 CLI 回归覆盖。
    if isinstance(value, dict):
        return {key: normalize_floats(item) for key, item in value.items()}
    if isinstance(value, list):
        return [normalize_floats(item) for item in value]
    if isinstance(value, float):
        return struct.unpack("<f", struct.pack("<f", value))[0]
    return value


class RetestTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.elf = self.root / "candidate.elf"
        self.elf.write_bytes(b"actual candidate ELF, not just a build revision")
        self.config = self.root / "configuration.json"
        self.config.write_text(json.dumps(configuration(0.1)), encoding="utf-8")
        self.argv = [
            "--cli-exe", sys.executable, "--elf", str(self.elf), "--config", str(self.config),
            "--port", "mock", "--out", str(self.root / "results"), "--amps", "0.05",
            "--max-iq-error-a", "0.02", "--max-id-a", "0.02",
        ]

    def run_retest(self, failure="", execute=True, extra=()):
        args = retest.parser().parse_args(self.argv + (["--execute", "--power"] if execute else []) + list(extra))
        mock = MockCli(failure)
        run = retest.Retest(args, mock)
        code = run.run()
        result = retest.load_json(run.directory / "result.json")
        return code, run, result, mock

    def test_dry_run_opens_no_transport_and_preserves_old_results(self):
        code, first, result, mock = self.run_retest(execute=False)
        marker = first.directory / "earlier-evidence.txt"
        marker.write_text("retain", encoding="utf-8")
        _, second, _, second_mock = self.run_retest(execute=False)
        self.assertEqual(code, 0)
        self.assertFalse(mock.commands or second_mock.commands)
        self.assertNotEqual(first.directory, second.directory)
        self.assertEqual(marker.read_text(), "retain")
        self.assertEqual(result["execution"], "not-run")
        self.assertFalse(result["flash"]["performed_by_retest"])
        self.assertEqual(result["firmware"]["sha256"], hashlib.sha256(self.elf.read_bytes()).hexdigest())

    def test_two_directions_archive_identity_and_restore_complete_configuration(self):
        code, run, result, mock = self.run_retest()
        self.assertEqual(code, 0)
        self.assertEqual(result["execution"], "passed")
        self.assertEqual(result["acceptance"], "pending")
        self.assertTrue(result["pending_evidence"])
        self.assertEqual([action["amps"] for action in result["actions"]], [0.05, -0.05])
        self.assertEqual(result["board"]["board_uid"], UID)
        self.assertEqual(result["configuration_restoration"]["state"], "verified")
        self.assertEqual(mock.current, mock.original)
        self.assertEqual(result["shutdown"]["state"], "confirmed-off")
        self.assertFalse(any(command[2:4] == ["command", "estop"] for command in mock.commands))
        self.assertTrue(all((run.directory / record["stdout"]).is_file() for record in result["commands"]))
        self.assertTrue((run.directory / "action-positive" / "result.json").is_file())
        self.assertTrue((run.directory / "action-negative" / "result.json").is_file())
        self.assertEqual(result["executor"]["cli"]["sha256"], retest.identity(sys.executable)["sha256"])

    def test_action_failure_propagates_and_fault_latch_blocks_parameter_writes(self):
        code, _, result, mock = self.run_retest("action", extra=["--probe-address", "0x20000000", "--probe-words", "64"])
        self.assertNotEqual(code, 0)
        self.assertEqual(result["execution"], "failed")
        self.assertEqual(result["acceptance"], "fail")
        self.assertEqual(len(result["actions"]), 1)
        self.assertEqual(result["actions"][0]["exit_code"], 9)
        self.assertEqual(result["shutdown"]["status"]["fault"], 9)
        self.assertEqual(result["configuration_restoration"]["state"], "pending")
        self.assertFalse(any("configuration-before.json" in " ".join(command) and "restore" in command for command in mock.commands))
        self.assertTrue(any(command[2:4] == ["command", "estop"] for command in mock.commands))
        probe = mock.commands[-1]
        self.assertEqual(probe[probe.index("-Address") + 1], "0x20000000")
        self.assertIn("probe", probe)
        self.assertNotIn("flash", probe)

    def test_estop_acknowledgement_without_status_is_unknown(self):
        code, _, result, mock = self.run_retest("lost-status")
        self.assertNotEqual(code, 0)
        self.assertEqual(result["shutdown"]["state"], "unknown")
        self.assertIsNone(result["shutdown"]["status"])
        self.assertEqual(result["configuration_restoration"]["state"], "pending")
        self.assertTrue(any(command[2:4] == ["command", "estop"] for command in mock.commands))

    def test_not_ready_restores_parameters_without_attempting_power(self):
        code, _, result, mock = self.run_retest("not-ready")
        self.assertNotEqual(code, 0)
        self.assertEqual(result["actions"], [])
        self.assertEqual(mock.current, mock.original)
        self.assertEqual(result["configuration_restoration"]["state"], "verified")
        self.assertEqual(result["shutdown"]["state"], "confirmed-off")

    def test_partial_apply_failure_restores_original_parameters(self):
        code, _, result, mock = self.run_retest("partial-apply")
        self.assertNotEqual(code, 0)
        self.assertEqual(result["configuration_restoration"]["state"], "verified")
        self.assertEqual(mock.current, mock.original)
        self.assertFalse(mock.acted)

    def test_full_table_readback_mismatch_is_detected(self):
        code, _, result, mock = self.run_retest("table-readback")
        self.assertNotEqual(code, 0)
        self.assertEqual(result["actions"], [])
        self.assertEqual(mock.current, mock.original)
        self.assertIn("实际参数/表", result["errors"][0])

    def test_rollback_failure_keeps_successful_actions_and_returns_failure(self):
        code, run, result, _ = self.run_retest("rollback")
        self.assertNotEqual(code, 0)
        self.assertEqual(len(result["actions"]), 2)
        self.assertEqual(result["configuration_restoration"]["state"], "failed")
        self.assertEqual(result["acceptance"], "fail")
        self.assertTrue((run.directory / "configuration-before.json").is_file())
        self.assertTrue(any(record["exit_code"] == 7 for record in result["commands"]))

    def test_timeout_and_interrupt_archive_partial_commands_and_try_shutdown(self):
        for failure, expected in (("timeout", 1), ("interrupt", 130)):
            with self.subTest(failure=failure):
                code, _, result, mock = self.run_retest(failure)
                self.assertEqual(code, expected)
                self.assertEqual(result["shutdown"]["state"], "confirmed-off")
                self.assertEqual(result["configuration_restoration"]["state"], "pending")
                self.assertTrue(any(command[2:4] == ["command", "estop"] for command in mock.commands))
                self.assertEqual(len(result["actions"]), 1)

    def test_native_fail_verdict_cannot_become_execution_success(self):
        code, _, result, _ = self.run_retest("bad-verdict")
        self.assertNotEqual(code, 0)
        self.assertEqual(result["execution"], "failed")
        self.assertEqual(result["actions"][0]["result"]["result"], "fail")

    def test_different_board_is_rejected_before_configuration_or_power_writes(self):
        args = retest.parser().parse_args(self.argv + ["--execute", "--power"])
        mock = MockCli()
        mock.info["board_uid"] = "abcdef0123456789abcdef01"
        run = retest.Retest(args, mock)
        self.assertNotEqual(run.run(), 0)
        self.assertFalse(any(command[2] in ("config", "trial") for command in mock.commands))
        self.assertFalse(any(command[2:4] == ["command", "estop"] for command in mock.commands))
        self.assertEqual(mock.current, mock.original)
        self.assertEqual(run.result["shutdown"]["state"], "confirmed-off")

    def test_preexisting_running_state_is_not_changed_by_preflight_rejection(self):
        args = retest.parser().parse_args(self.argv + ["--execute", "--power"])
        mock = MockCli()
        mock.status = {"state": "current", "pwm": 1, "armed": 0, "fault": 0}
        previous = copy.deepcopy(mock.status)
        run = retest.Retest(args, mock)
        self.assertNotEqual(run.run(), 0)
        self.assertFalse(any(command[2] in ("config", "trial") for command in mock.commands))
        self.assertFalse(any(command[2:4] == ["command", "estop"] for command in mock.commands))
        self.assertEqual(mock.status, previous)
        self.assertEqual(run.result["shutdown"]["state"], "unknown")

    def test_info_failure_never_starts_writes_or_shutdown_of_another_action(self):
        args = retest.parser().parse_args(self.argv + ["--execute", "--power"])
        mock = MockCli("info")
        mock.status = {"state": "current", "pwm": 1, "armed": 0, "fault": 0}
        run = retest.Retest(args, mock)
        self.assertNotEqual(run.run(), 0)
        self.assertFalse(any(command[2] in ("config", "trial") for command in mock.commands))
        self.assertFalse(any(command[2:4] == ["command", "estop"] for command in mock.commands))
        self.assertEqual(run.result["shutdown"]["state"], "unknown")

    def test_string_flags_cannot_admit_actions(self):
        args = retest.parser().parse_args(self.argv + ["--execute", "--power"])
        mock = MockCli()
        mock.status["pwm"] = "0"
        run = retest.Retest(args, mock)
        self.assertNotEqual(run.run(), 0)
        self.assertFalse(mock.acted)
        self.assertEqual(run.result["actions"], [])
        self.assertFalse(any(command[2:4] == ["command", "estop"] for command in mock.commands))
        self.assertEqual(run.result["shutdown"]["state"], "unknown")

    def test_float32_readback_uses_offline_comparison_and_does_not_abort_actions(self):
        candidate = configuration(0.1)
        candidate["parameters"]["board"] = {"sample_fraction": 0.99}
        self.config.write_text(json.dumps(candidate), encoding="utf-8")
        code, run, result, _ = self.run_retest("float32-readback")
        self.assertEqual(code, 0)
        self.assertEqual(result["execution"], "passed")
        self.assertEqual(result["configuration_restoration"]["state"], "verified")
        applied = retest.load_json(run.directory / "configuration-applied.json")
        self.assertEqual(applied["parameters"]["board"]["sample_fraction"], normalize_floats(0.99))
        comparisons = [record for record in result["commands"] if record["argv"][2:4] == ["config", "diff"]]
        self.assertEqual(len(comparisons), 2)
        self.assertTrue(all("--port" not in record["argv"] for record in comparisons))

    def test_integer_difference_above_float32_precision_still_blocks_actions(self):
        candidate = configuration(0.1)
        candidate["parameters"]["board"] = {"command_timeout_ms": 2**24}
        self.config.write_text(json.dumps(candidate), encoding="utf-8")
        code, _, result, mock = self.run_retest("integer-readback")
        self.assertNotEqual(code, 0)
        self.assertFalse(mock.acted)
        self.assertEqual(result["actions"], [])
        self.assertEqual(result["configuration_restoration"]["state"], "verified")


def production_configuration():
    """从已有 v2 二进制样本和统一配置 schema 生成完整 JSON，不维护另一份类型表。"""
    schema = json.loads(
        (DESKTOP.parent / "phasechord" / "src" / "config" / "config_schema.json").read_text(
            encoding="utf-8"
        )
    )
    kind_map = {"uint32": "I", "int32": "i", "float32": "f"}
    fields = [
        (entry["group"], entry["key"], kind_map[entry["type"]])
        for entry in schema["fields"]
    ]
    record = bytes.fromhex((DESKTOP / "tests" / "cli" / "fixtures" / "config-v2.hex").read_text())
    # V2 样本只含当前生产字段表的前缀，后面紧跟两张固定长度的表。
    scalar_count = (len(record) - 20 - struct.calcsize("<256b256h")) // 4
    parameters, offset = {}, 20
    for group, key, kind in fields[:scalar_count]:
        parameters.setdefault(group, {})[key] = struct.unpack_from("<" + kind, record, offset)[0]
        offset += 4
    encoder = list(struct.unpack_from("<256b", record, offset))
    offset += 256
    cogging = list(struct.unpack_from("<256h", record, offset))
    offset += 512
    if offset != len(record):
        raise ValueError("生产字段定义与现有 v2 二进制样本不匹配")
    return {
        "config_version": struct.unpack_from("<I", record, 4)[0],
        "board_uid": UID, "motor": None, "assembly": None, "parameters": parameters,
        "tables": {"encoder_correction": encoder, "cogging": cogging},
    }


@unittest.skipUnless(REAL_CLI.is_file(), "设置 PHASECHORD_CLI 可运行生产 CLI 的离线配置合同回归")
class ProductionComparisonTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)

    def test_full_production_sample_rounding_passes_retest_and_restoration(self):
        candidate = production_configuration()
        candidate["parameters"]["board"]["sample_fraction"] = 0.99
        config, elf = self.root / "config.json", self.root / "candidate.elf"
        config.write_text(json.dumps(candidate), encoding="utf-8")
        elf.write_bytes(b"candidate")
        args = retest.parser().parse_args([
            "--cli-exe", str(REAL_CLI), "--elf", str(elf), "--config", str(config),
            "--port", "mock", "--out", str(self.root / "runs"), "--amps", "0.05",
            "--max-iq-error-a", "0.02", "--max-id-a", "0.02", "--execute", "--power",
        ])
        mock = MockCli(offline_cli=REAL_CLI)
        mock.original = production_configuration()
        mock.current = copy.deepcopy(mock.original)
        run = retest.Retest(args, mock)
        self.assertEqual(run.run(), 0, run.errors)
        self.assertEqual(run.result["execution"], "passed")
        self.assertEqual(run.result["configuration_restoration"]["state"], "verified")
        applied = retest.load_json(run.directory / "configuration-applied.json")
        self.assertEqual(applied["parameters"]["board"]["sample_fraction"], normalize_floats(0.99))
        comparisons = [record for record in run.result["commands"] if record["argv"][2:4] == ["config", "diff"]]
        self.assertEqual(len(comparisons), 2)
        self.assertTrue(all(record["exit_code"] == 0 and "--port" not in record["argv"] for record in comparisons))

    def test_real_cli_preserves_parameter_table_integer_and_identity_differences(self):
        before = production_configuration()
        before["parameters"]["board"]["sample_fraction"] = 0.99
        after = copy.deepcopy(before)
        after["parameters"]["board"]["sample_fraction"] = normalize_floats(0.99)
        cases = [("float32-equivalent", before, after, True)]
        different_float = copy.deepcopy(after)
        different_float["parameters"]["board"]["sample_fraction"] = 0.98
        cases.append(("float32-different", before, different_float, False))
        integer_before, integer_after = copy.deepcopy(before), copy.deepcopy(after)
        integer_before["parameters"]["board"]["command_timeout_ms"] = 2**24
        # JSON 的 .0 仍是合法 uint32 输入；不能因 float32 舍入而忽略相邻整数。
        integer_after["parameters"]["board"]["command_timeout_ms"] = float(2**24 + 1)
        cases.append(("uint32-different", integer_before, integer_after, False))
        different_table = copy.deepcopy(after)
        value = different_table["tables"]["cogging"][100]
        different_table["tables"]["cogging"][100] += -1 if value == 32767 else 1
        cases.append(("table-different", before, different_table, False))
        labels = copy.deepcopy(after)
        labels["motor"], labels["assembly"] = "new motor label", "new assembly label"
        cases.append(("labels-only", before, labels, True))
        different_uid = copy.deepcopy(after)
        different_uid["board_uid"] = "abcdef0123456789abcdef01"
        cases.append(("uid-different", before, different_uid, False))
        different_version = copy.deepcopy(after)
        different_version["config_version"] = 3
        cases.append(("version-different", before, different_version, False))
        logs = self.root / "comparison"
        logs.mkdir()
        runner = retest.Runner(logs, REAL_CLI, 30, lambda *args, **kwargs: subprocess.run(
            *args, **kwargs, env={**os.environ, "QT_QPA_PLATFORM": "offscreen"}
        ))
        for label, left, right, expected in cases:
            with self.subTest(case=label):
                left_path, right_path = self.root / (label + "-before.json"), self.root / (label + "-after.json")
                left_path.write_text(json.dumps(left), encoding="utf-8")
                right_path.write_text(json.dumps(right), encoding="utf-8")
                self.assertEqual(retest.same_configuration(left_path, right_path, runner, label), expected)
        self.assertTrue(all("--port" not in record["argv"] for record in runner.records))


if __name__ == "__main__":
    unittest.main()
