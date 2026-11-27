#!/usr/bin/env python3
"""编排已有 CLI 的锁轴电流复测；烧录和外部测量由用户单独执行。"""

import argparse
import hashlib
import json
import math
import platform
import shutil
import subprocess
import sys
import uuid
from datetime import datetime, timezone
from pathlib import Path

VERSION = "1"
ROOT = Path(__file__).resolve().parents[2]
OCD = ROOT / "phasechord" / "tools" / "ocd.ps1"


def identity(path):
    """记录实际文件身份；文件不存在或读取失败时抛异常。"""
    path = Path(path).resolve(strict=True)
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return {"path": str(path), "sha256": digest.hexdigest(), "bytes": path.stat().st_size}


def write_json(path, data):
    """原子替换本轮记录；调用方须先创建唯一的运行目录。"""
    temporary = path.with_suffix(path.suffix + ".tmp")
    temporary.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    temporary.replace(path)


def load_json(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def flag_zero(value):
    return isinstance(value, (int, bool)) and value == 0


def bridge_off(status):
    # 不将 estop 写成功、缺失字段或字符串 "0" 当作关桥证据。
    return (
        isinstance(status, dict)
        and status.get("state") in ("idle", "fault")
        and flag_zero(status.get("pwm"))
        and flag_zero(status.get("armed"))
    )


def idle(status):
    return bridge_off(status) and status["state"] == "idle" and flag_zero(status.get("fault"))


def same_configuration(before_path, after_path, runner, label):
    """沿用离线 CLI 的固件编码精度比较，不把 JSON 浮点舍入当作参数变化。"""
    before, after = load_json(before_path), load_json(after_path)
    for key in ("board_uid", "config_version"):
        if key not in before or key not in after or before[key] != after[key]:
            return False
    changes = runner.run(
        label, ["config", "diff", str(before_path), str(after_path)], json_reply=True
    )
    metadata, parameters, tables = (changes.get(key) for key in ("metadata", "parameters", "tables"))
    if (
        not isinstance(metadata, dict)
        or not isinstance(parameters, dict)
        or not isinstance(tables, dict)
        or set(parameters) != set(before["parameters"])
        or set(tables) != set(before["tables"])
        or not all(isinstance(value, dict) for value in parameters.values())
        or not all(isinstance(value, list) for value in tables.values())
    ):
        raise CommandError(label + " 返回的配置差异结构无效")
    # CLI 规范化 float32 且保留整数精度；电机/装配标签不改变板上参数或表。
    return "board_uid" not in metadata and not any(parameters.values()) and not any(tables.values())


class CommandError(RuntimeError):
    pass


class Runner:
    """保存每条子进程的完整日志；模拟测试可替换 invoke，命令不经 shell。"""

    def __init__(self, directory, cli, timeout, invoke=subprocess.run):
        self.directory, self.cli, self.timeout, self.invoke = directory, cli, timeout, invoke
        self.records = []
        (directory / "logs").mkdir()

    def run(self, label, arguments, json_reply=False, raw=False):
        command = arguments if raw else [str(self.cli), "--cli", *arguments]
        stdout = self.directory / "logs" / (label + ".stdout.log")
        stderr = self.directory / "logs" / (label + ".stderr.log")
        record = {
            "step": label,
            "argv": command,
            "stdout": str(stdout.relative_to(self.directory)),
            "stderr": str(stderr.relative_to(self.directory)),
            "exit_code": None,
        }
        self.records.append(record)
        with stdout.open("wb") as output, stderr.open("wb") as errors:
            try:
                process = self.invoke(command, stdout=output, stderr=errors, timeout=self.timeout, check=False)
                record["exit_code"] = process.returncode
            except (OSError, subprocess.TimeoutExpired) as error:
                record["error"] = str(error)
                raise CommandError(f"{label} 未完成；见 {record['stderr']}") from error
        if process.returncode:
            raise CommandError(f"{label} 退出码 {process.returncode}；见 {record['stderr']}")
        if json_reply:
            try:
                reply = load_json(stdout)
            except (ValueError, OSError) as error:
                raise CommandError(f"{label} 返回的 JSON 无效；见 {record['stdout']}") from error
            if not isinstance(reply, dict):
                raise CommandError(f"{label} 未返回 JSON 对象")
            return reply
        return record


class Retest:
    def __init__(self, args, invoke=subprocess.run):
        self.args = args
        executable = shutil.which(args.cli_exe) or args.cli_exe
        self.cli = Path(executable).resolve(strict=True)
        timestamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S.%fZ")
        self.directory = Path(args.out).resolve() / (timestamp + "-" + uuid.uuid4().hex[:8])
        self.directory.mkdir(parents=True, exist_ok=False)
        inputs = self.directory / "inputs"
        inputs.mkdir()
        self.firmware, self.config = inputs / "candidate.elf", inputs / "configuration.json"
        shutil.copyfile(args.elf, self.firmware)
        shutil.copyfile(args.config, self.config)
        self.backup = load_json(self.config)
        if not isinstance(self.backup, dict) or not self.backup.get("board_uid"):
            raise ValueError("配置备份须包含 board_uid；使用现有 config backup 生成。")
        self.runner = Runner(self.directory, self.cli, args.command_timeout_s, invoke)
        self.errors, self.actions = [], []
        self.connected, self.restore_needed, self.action_attempted = False, False, False
        self.original = self.directory / "configuration-before.json"
        signs = {"positive": (1,), "negative": (-1,), "both": (1, -1)}[args.direction]
        self.steps = [(("positive" if sign > 0 else "negative"), sign * args.amps) for sign in signs]
        self.result = {
            "schema": "phasechord.retest.v1",
            "timestamp": datetime.now(timezone.utc).isoformat(),
            "firmware": identity(self.firmware),
            "configuration": identity(self.config),
            "executor": {
                "version": VERSION,
                "script": identity(Path(__file__)),
                "python": platform.python_version(),
                "cli": identity(self.cli),
            },
            "port": args.port,
            "direction": args.direction,
            "board_revision": args.board_revision,
            "trial_parameters": {
                "amps": args.amps,
                "hold_s": args.hold_s,
                "timeout_s": args.timeout_s,
                "max_iq_error_a": args.max_iq_error_a,
                "max_id_a": args.max_id_a,
                "trace_decimation": args.trace_decimation,
                "command_timeout_s": args.command_timeout_s,
            },
            "flash": {
                "performed_by_retest": False,
                "command": [args.powershell, "-NoProfile", "-File", str(OCD), "flash", str(self.firmware)],
                "installation_verified": False,
            },
            "execution": "not-run",
            "acceptance": "pending",
            "pending_evidence": [
                "独立电流波形的峰值、纹波、超调及瞬态",
                "实际六路门极关断与首次提交、最小余量及超期计数",
                "用户烧录的实际 ELF 与板端身份关联；info 提交号不能区分同提交的未提交构建",
            ],
            "actions": self.actions,
            "commands": self.runner.records,
            "shutdown": {"state": "not-observed", "status": None},
            "configuration_restoration": {"state": "not-needed"},
            "errors": self.errors,
        }
        write_json(self.directory / "result.json", self.result)

    def command(self, label, line):
        return self.runner.run(label, ["command", line, "--port", self.args.port], json_reply=True)

    def attempt(self, label, operation):
        try:
            return operation()
        except (Exception, KeyboardInterrupt) as error:
            self.errors.append(f"{label}: {error}")
            return None

    def backup_configuration(self, label, path):
        self.runner.run(label, ["config", "backup", str(path), "--port", self.args.port], json_reply=True)
        return load_json(path)

    def apply_configuration(self, label, path):
        reply = self.runner.run(
            label, ["config", "restore", str(path), "--port", self.args.port, "--apply"], json_reply=True
        )
        if reply.get("applied") is not True or reply.get("readback_verified") is not True:
            raise CommandError(label + " 未确认配置应用和读回")

    def cleanup(self):
        if not self.connected:
            return
        if not self.restore_needed and not self.action_attempted:
            # 预检尚未开始本轮写入；身份不匹配或已有运行时只读，不改变既有现场。
            status = self.attempt("preflight-readback", lambda: self.command("preflight-readback", "status"))
            self.result["shutdown"] = {
                "state": "confirmed-off" if bridge_off(status) else "unknown",
                "status": status,
            }
            return
        # 动作失败后先尽力急停，再通过新的连接读回；不自动 clear/reset/resume。
        stopped = False
        if self.errors and self.action_attempted:
            self.attempt("estop", lambda: self.command("estop", "estop"))
            stopped = True
        status = self.attempt("shutdown-readback", lambda: self.command("shutdown-readback", "status"))
        if not bridge_off(status) and not stopped:
            self.attempt("estop", lambda: self.command("estop", "estop"))
            status = self.attempt("shutdown-retry", lambda: self.command("shutdown-retry", "status"))
        self.result["shutdown"] = {"state": "confirmed-off" if bridge_off(status) else "unknown", "status": status}
        if not bridge_off(status):
            self.errors.append("关桥状态未确认；保留现场，需独立关断和人工恢复。")
        if self.restore_needed:
            restoration = self.result["configuration_restoration"]
            if not idle(status):
                restoration["state"] = "pending"
                restoration["reason"] = "状态不是已确认的无故障 IDLE；不清故障或写入配置。"
                self.errors.append("原参数尚未恢复；配置备份已保留。")
            else:
                restoration["state"] = "failed"

                def restore():
                    self.apply_configuration("restore-original", self.original)
                    restored = self.directory / "configuration-after.json"
                    self.backup_configuration("verify-original", restored)
                    if not same_configuration(self.original, restored, self.runner, "compare-original"):
                        raise CommandError("恢复后的完整参数/表与原备份不一致")
                    restoration["state"] = "verified"

                self.attempt("configuration-restoration", restore)
                final = self.attempt("final-readback", lambda: self.command("final-readback", "status"))
                if not bridge_off(final):
                    self.attempt("final-estop", lambda: self.command("final-estop", "estop"))
                    final = self.attempt(
                        "final-shutdown-retry", lambda: self.command("final-shutdown-retry", "status")
                    )
                self.result["shutdown"] = {
                    "state": "confirmed-off" if bridge_off(final) else "unknown",
                    "status": final,
                }
                if not bridge_off(final):
                    self.errors.append("恢复参数后关桥状态未确认。")
        if self.args.probe_address and self.errors:
            # 沿用 ocd.ps1 的 SRAM 地址校验及 openocd.cfg；不注入任意 Tcl 命令。
            command = [
                self.args.powershell, "-NoProfile", "-File", str(OCD), "probe",
                "-Address", self.args.probe_address, "-Words", str(self.args.probe_words),
            ]
            if self.args.openocd:
                command.extend(["-OpenOcd", self.args.openocd])
            self.attempt("latched-probe", lambda: self.runner.run("latched-probe", command, raw=True))

    def run(self):
        if not self.args.execute:
            self.result["plan"] = [{"direction": label, "amps": amps} for label, amps in self.steps]
            write_json(self.directory / "result.json", self.result)
            return 0
        interrupted = False
        try:
            self.runner.run("cli-capabilities", ["list"])
            self.connected = True
            info = self.command("identity", "info")
            self.result["board"] = info
            if info.get("board_uid") != self.backup["board_uid"]:
                raise CommandError("配置备份与当前板卡 UID 不一致")
            initial = self.command("initial-readback", "status")
            self.result["initial_status"] = initial
            if not idle(initial):
                raise CommandError("开始前须读回无故障 IDLE、PWM=0、armed=0")
            self.backup_configuration("backup-original", self.original)
            self.restore_needed = True
            self.apply_configuration("apply-candidate", self.config)
            applied = self.directory / "configuration-applied.json"
            self.backup_configuration("verify-candidate", applied)
            if not same_configuration(self.config, applied, self.runner, "compare-candidate"):
                raise CommandError("实际参数/表与复测配置不一致")
            doctor = self.runner.run(
                "readiness", ["doctor", "--port", self.args.port, "--for", "current", "--json"], json_reply=True
            )
            self.result["readiness"] = doctor
            if doctor.get("actions", {}).get("current", {}).get("ready") is not True:
                raise CommandError("current 动作未就绪")
            if doctor.get("info", {}).get("board_uid") != info["board_uid"] or not idle(doctor.get("status")):
                raise CommandError("就绪读回中的板卡身份或关桥状态已变化")
            for label, amps in self.steps:
                output = self.directory / ("action-" + label)
                action = {"direction": label, "amps": amps, "output": str(output.relative_to(self.directory))}
                self.actions.append(action)
                self.action_attempted = True
                try:
                    record = self.runner.run(
                        "action-" + label,
                        ["trial", "iq-step", "--port", self.args.port, "--amps", str(amps),
                         "--hold-s", str(self.args.hold_s), "--timeout-s", str(self.args.timeout_s),
                         "--max-iq-error-a", str(self.args.max_iq_error_a), "--max-id-a", str(self.args.max_id_a),
                         "--trace-decimation", str(self.args.trace_decimation), "--out", str(output), "--power"],
                    )
                    action["exit_code"] = record["exit_code"]
                    action["result"] = load_json(output / "result.json")
                    if action["result"].get("result") not in ("pass", "pending"):
                        raise CommandError("动作结果没有成功或待补证据结论")
                    if action["result"].get("info", {}).get("board_uid") != info["board_uid"]:
                        raise CommandError("动作记录的板卡 UID 不一致")
                except Exception:
                    action["exit_code"] = self.runner.records[-1]["exit_code"]
                    if (output / "result.json").is_file():
                        action["result"] = load_json(output / "result.json")
                    raise
        except (Exception, KeyboardInterrupt) as error:
            interrupted = isinstance(error, KeyboardInterrupt)
            self.errors.append(str(error) or "复测被中断")
        finally:
            self.cleanup()
            self.result["execution"] = "failed" if self.errors else "passed"
            self.result["acceptance"] = "fail" if self.errors else "pending"
            write_json(self.directory / "result.json", self.result)
        return 130 if interrupted else int(bool(self.errors))


def parser():
    result = argparse.ArgumentParser(description=__doc__)
    result.add_argument("--cli-exe", default="phasechord", help="已部署的 CLI 可执行文件")
    result.add_argument("--elf", required=True, type=Path, help="本轮候选 ELF；工具不自动烧录")
    result.add_argument("--config", required=True, type=Path, help="现有 config backup 生成的完整备份")
    result.add_argument("--port", required=True, help="串口，例如 COM5")
    result.add_argument("--out", required=True, type=Path, help="每轮新建子目录，保留已有结果")
    result.add_argument("--direction", choices=("positive", "negative", "both"), default="both", help="目标电流符号")
    result.add_argument("--amps", required=True, type=float, help="正的目标电流幅值，A")
    result.add_argument("--hold-s", type=float, default=0.5)
    result.add_argument("--timeout-s", type=float, default=2.0, help="已有 trial 的受控停机超时")
    result.add_argument("--max-iq-error-a", required=True, type=float)
    result.add_argument("--max-id-a", required=True, type=float)
    result.add_argument("--trace-decimation", type=int, default=16)
    result.add_argument("--command-timeout-s", type=float, default=120.0, help="每条 CLI 子进程的超时")
    result.add_argument("--board-revision", help="本轮实物 PCB 修订；未核对时留空")
    result.add_argument("--execute", action="store_true", help="执行串口复测；默认只保存计划")
    result.add_argument("--power", action="store_true", help="允许已有 CLI 执行带电动作")
    result.add_argument("--powershell", default="pwsh", help="只读探针使用的 PowerShell")
    result.add_argument("--openocd", help="只读探针使用的 OpenOCD；默认沿用 OPENOCD 或 PATH")
    result.add_argument("--probe-address", help="失败时只读同一 ELF 的 SRAM 锁存地址")
    result.add_argument("--probe-words", type=int, default=1)
    return result


def main(argv=None):
    arguments = parser()
    args = arguments.parse_args(argv)
    for key in ("amps", "max_iq_error_a", "max_id_a", "command_timeout_s"):
        if not math.isfinite(getattr(args, key)) or getattr(args, key) <= 0:
            arguments.error("--" + key.replace("_", "-") + " 须为有限正数")
    if max(args.amps, args.max_iq_error_a, args.max_id_a) > 100:
        arguments.error("电流幅值与容差须在现有 CLI 的 (0, 100] A 范围内")
    if not math.isfinite(args.hold_s) or not 0.2 <= args.hold_s <= 5:
        arguments.error("--hold-s 须在 [0.2, 5] 内")
    if not math.isfinite(args.timeout_s) or not 0.1 <= args.timeout_s <= 30:
        arguments.error("--timeout-s 须在 [0.1, 30] 内")
    if not 1 <= args.trace_decimation <= 500 or not 1 <= args.probe_words <= 1024:
        arguments.error("录波分频须在 [1, 500] 内，探针字数须在 [1, 1024] 内")
    if args.execute and not args.power:
        arguments.error("--execute 需要 --power；台架条件沿用现有 CLI 的要求")
    try:
        retest = Retest(args)
        code = retest.run()
        print(f"{retest.result['execution']} / {retest.result['acceptance']} -> {retest.directory / 'result.json'}")
        for error in retest.errors:
            print(error, file=sys.stderr)
        return code
    except (OSError, ValueError) as error:
        print(str(error), file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
