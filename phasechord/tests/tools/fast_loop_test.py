#!/usr/bin/env python3
"""以实际 ARM ELF 与链接反例检查快环产物规则，不依赖历史机器上的二进制。"""

import argparse
from dataclasses import replace
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


HERE = Path(__file__).resolve().parent
TOOL = HERE.parents[1] / "tools" / "check_fast_loop.py"
SPEC = importlib.util.spec_from_file_location("check_fast_loop", TOOL)
CHECK = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = CHECK
SPEC.loader.exec_module(CHECK)
ARGS = None


OUTLINED_FAMILIES = (
    "PositionEstimator::predict",
    "Servo::StepCurrent",
    "AxisController::Step",
    "HardwareSinCos",
    "AxisController::UpdateCurrentLimits",
    "CoggingCurrentFromCounts",
    "ToneGenerator::Step",
    "PositionEstimator::update",
    "CommitWindowOpen",
    "AudioStreamPlayer::Step",
)


class ArmElfTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.cc = ARGS.cc
        cls.objdump = ARGS.objdump
        if not cls.cc or not cls.objdump:
            raise unittest.SkipTest("ARM ELF 反例需要 Clang 和 ARM objdump；CI 显式提供工具")
        cls.temp = tempfile.TemporaryDirectory(prefix="phasechord-fast-loop-")
        cls.directory = Path(cls.temp.name)
        version = subprocess.run(
            [cls.cc, "--version"], capture_output=True, text=True, check=True
        ).stdout
        # ST SDK 的 multilib 绑定 arm-st-none-eabi；不能覆盖为主机 Clang 的 bare-metal triple。
        cls.target = [] if "STMicroelectronics" in version else ["--target=arm-none-eabi"]
        cls.linker = [] if "STMicroelectronics" in version else ["-fuse-ld=lld"]
        cls.build_fixture()

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    @classmethod
    def build_fixture(cls, *defines):
        elf = cls.directory / ("-".join(defines) if defines else "release")
        elf = elf.with_suffix(".elf")
        if not elf.exists():
            common = [
                cls.cc,
                *cls.target,
                "-mcpu=cortex-m4",
                "-mthumb",
                "-mfpu=fpv4-sp-d16",
                "-mfloat-abi=hard",
            ]
            commands = [[
                *common,
                "-O2",
                "-fno-unwind-tables",
                "-fno-asynchronous-unwind-tables",
                "-c",
                str(HERE / "fast_loop_fixture.c"),
                "-o",
                str(elf.with_suffix(".o")),
                *(f"-D{define}" for define in defines),
            ], [
                *common,
                *cls.linker,
                "-nostdlib",
                # 小型反例固定单线程链接，规避 Windows ST LLD 并行堆损坏，不改变产物规则。
                "-Wl,--threads=1",
                "-Wl,--build-id=none",
                f"-Wl,-T,{HERE / 'fast_loop_fixture.ld'}",
                str(elf.with_suffix(".o")),
                "-o",
                str(elf),
            ]]
            for command in commands:
                result = subprocess.run(
                    command, capture_output=True, text=True, errors="replace", check=False
                )
                if result.returncode:
                    raise RuntimeError(
                        "ARM fixture 构建失败：\n"
                        + "\n".join((result.stdout + result.stderr).splitlines()[-12:])
                    )
        return elf

    def fixture(self, *defines):
        elf = self.build_fixture(*defines)
        data = elf.read_bytes()
        symbols, build_types, adc_vector, tim2_vector, encoder_vector = CHECK.read_elf(data)
        result = subprocess.run(
            [self.objdump, "-d", "--demangle", "--no-show-raw-insn", str(elf)],
            capture_output=True,
            text=True,
            errors="replace",
            check=False,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return elf, symbols, build_types, result.stdout, adc_vector, tim2_vector, encoder_vector

    def report(self, *defines, allow_diagnostic=False):
        _, symbols, types, text, adc_vector, tim2_vector, encoder_vector = self.fixture(*defines)
        return CHECK.analyze(
            symbols,
            types,
            text,
            adc_vector=adc_vector,
            tim2_vector=tim2_vector,
            encoder_vector=encoder_vector,
            allow_diagnostic=allow_diagnostic,
        )[0]

    def test_release_with_inlined_control_passes(self):
        report = self.report()
        self.assertEqual(report["result"], "pass", report["violations"])
        self.assertTrue(all(root["ccm_executable"] for root in report["roots"]))
        self.assertTrue(all(edge["present"] for edge in report["required_edges"]))
        self.assertTrue(report["ccm_copy"]["valid"])
        self.assertTrue(report["ccm_vector_copy"]["valid"])
        irq = report["adc_irq"]
        self.assertTrue(irq["ccm_executable"])
        self.assertTrue(irq["vector_matches"])
        self.assertEqual(int(irq["vector_entry"], 16), int(irq["address"], 16) | 1)
        tim2 = report["tim2_irq"]
        self.assertTrue(tim2["ccm_executable"])
        self.assertTrue(tim2["vector_matches"])
        self.assertEqual(int(tim2["vector_entry"], 16), int(tim2["address"], 16) | 1)
        self.assertTrue(report["tim2_deadline"]["ccm_executable"])
        enc = report["encoder_irq"]
        self.assertTrue(enc["ccm_executable"])
        self.assertTrue(enc["vector_matches"])
        self.assertEqual(int(enc["vector_entry"], 16), int(enc["address"], 16) | 1)
        self.assertTrue(report["encoder_chain"]["ccm_executable"])

    def test_encoder_entry_and_vector_must_use_ccm(self):
        for define in (
            "ENCODER_IN_FLASH",
            "ENCODER_CHAIN_IN_FLASH",
            "ENCODER_VECTOR_BYPASS",
            "MISSING_ENCODER_EDGE",
            "ENCODER_VIA_FLASH",
        ):
            with self.subTest(define=define):
                report = self.report(define)
                self.assertEqual(report["result"], "fail")

    def test_missing_estack_fails(self):
        _, symbols, types, text, adc_vector, tim2_vector, encoder_vector = self.fixture()
        symbols = [s for s in symbols if s.name != "_estack"]
        report = CHECK.analyze(
            symbols,
            types,
            text,
            adc_vector=adc_vector,
            tim2_vector=tim2_vector,
            encoder_vector=encoder_vector,
        )[0]
        self.assertEqual(report["result"], "fail")
        self.assertTrue(any("_estack" in item for item in report["violations"]))

    def test_tim2_entry_and_vector_must_use_ccm(self):
        for define in (
            "TIM2_IN_FLASH",
            "TIM2_DEADLINE_IN_FLASH",
            "TIM2_VECTOR_BYPASS",
            "MISSING_TIM2_EDGE",
            "TIM2_VIA_FLASH",
        ):
            with self.subTest(define=define):
                report = self.report(define)
                self.assertEqual(report["result"], "fail")

    def test_ccm_vector_bounds_alignment_and_overlap_fail(self):
        _, symbols, types, text, adc_vector, tim2_vector, encoder_vector = self.fixture()
        for mutate, label in (
            (lambda s: replace(s, address=s.address + 4) if s.name == "_sccmvec" else s, "unaligned"),
            (lambda s: replace(s, address=s.address - 4) if s.name == "_eccmvec" else s, "truncated"),
            (lambda s: replace(s, address=s.address - 4) if s.name == "_sccmfunc" else s, "overlap"),
        ):
            with self.subTest(case=label):
                mutated = [mutate(s) for s in symbols]
                report = CHECK.analyze(
                    mutated,
                    types,
                    text,
                    adc_vector=adc_vector,
                    tim2_vector=tim2_vector,
                    encoder_vector=encoder_vector,
                )[0]
                self.assertEqual(report["result"], "fail")
                self.assertFalse(report["ccm_vector_copy"]["valid"])

    def test_adc_entry_body_in_flash_fails(self):
        report = self.report("ADC_IN_FLASH")
        self.assertEqual(report["result"], "fail")
        self.assertFalse(report["adc_irq"]["ccm_executable"])
        self.assertTrue(report["adc_irq"]["vector_matches"])
        self.assertTrue(all(root["ccm_executable"] for root in report["roots"]))

    def test_vector_bypassing_sram_adc_entry_fails(self):
        report = self.report("ADC_VECTOR_BYPASS")
        self.assertEqual(report["result"], "fail")
        self.assertTrue(report["adc_irq"]["ccm_executable"])
        self.assertFalse(report["adc_irq"]["vector_matches"])

    def test_adc_entry_without_sram_path_to_handler_fails(self):
        for define in ("MISSING_ADC_EDGE", "ADC_VIA_FLASH"):
            with self.subTest(define=define):
                report = self.report(define)
                self.assertEqual(report["result"], "fail")
                self.assertTrue(report["adc_irq"]["vector_matches"])
                adc_path = report["required_edges"][2]
                self.assertEqual(adc_path["from"], CHECK.ADC_IRQ_ENTRY)
                self.assertTrue(adc_path["ccm_only"])
                self.assertFalse(adc_path["present"])

    def test_flash_outline_and_linker_thunk_fail_for_each_hot_family(self):
        for value, family in enumerate(OUTLINED_FAMILIES, 1):
            with self.subTest(family=family):
                report = self.report(f"OUTLINED={value}")
                self.assertEqual(report["result"], "fail")
                self.assertIn(
                    family, [item["family"] for item in report["outlined_hot_functions"]]
                )
                # 只确认采样钩子在 CCM 会漏掉这个实际生成的远跳反例。
                self.assertTrue(all(root["ccm_executable"] for root in report["roots"]))

    def test_conditional_calls_count_as_branches(self):
        # 编译器会把 if 保护的调用生成为 bleq 这类带条件的 bl，漏认会放过独立热调用。
        for mnemonic in ("bl", "bleq", "blxne", "bne", "b.w", "bleq.w", "cbz", "cbnz", "tbb", "tbh"):
            self.assertTrue(CHECK.BRANCH.match(mnemonic), mnemonic)
        for mnemonic in ("bic", "bfi", "blah"):
            self.assertFalse(CHECK.BRANCH.match(mnemonic), mnemonic)

    def test_outline_in_sram_still_fails_inline_constraint(self):
        for value, family in enumerate(OUTLINED_FAMILIES, 1):
            with self.subTest(family=family):
                report = self.report(f"OUTLINED={value}", "OUTLINED_IN_RAM")
                self.assertEqual(report["result"], "fail")
                self.assertIn(
                    family, [item["family"] for item in report["outlined_hot_functions"]]
                )

    def test_sample_in_flash_fails(self):
        report = self.report("SAMPLE_IN_FLASH")
        self.assertEqual(report["result"], "fail")
        self.assertFalse(report["roots"][1]["ccm_executable"])

    def test_sample_in_sram_instead_of_ccm_fails(self):
        report = self.report("SAMPLE_IN_SRAM")
        self.assertEqual(report["result"], "fail")
        self.assertFalse(report["roots"][1]["ccm_executable"])

    def test_detached_commit_symbol_cannot_pass(self):
        report = self.report("MISSING_EDGE")
        self.assertEqual(report["result"], "fail")
        self.assertFalse(report["required_edges"][1]["present"])

    def test_unreachable_control_symbol_does_not_fail(self):
        report = self.report("UNREACHABLE_OUTLINED")
        self.assertEqual(report["result"], "pass", report["violations"])

    def test_indirect_control_call_fails(self):
        report = self.report("INDIRECT")
        self.assertEqual(report["result"], "fail")
        self.assertTrue(any("未解析调用" in item for item in report["violations"]))

    def test_sram_address_without_executable_section_fails(self):
        _, symbols, types, text, adc_vector, tim2_vector, encoder_vector = self.fixture()
        symbols = [
            replace(symbol, section=replace(symbol.section, flags=3))
            if symbol.name in CHECK.ROOTS
            else symbol
            for symbol in symbols
        ]
        report = CHECK.analyze(
            symbols,
            types,
            text,
            adc_vector=adc_vector,
            tim2_vector=tim2_vector,
            encoder_vector=encoder_vector,
        )[0]
        self.assertEqual(report["result"], "fail")
        self.assertFalse(any(root["ccm_executable"] for root in report["roots"]))

    def test_root_function_must_fit_entirely_inside_sram(self):
        _, symbols, types, text, adc_vector, tim2_vector, encoder_vector = self.fixture()
        symbols = [
            replace(symbol, size=CHECK.CCM_END - symbol.address + 2)
            if symbol.name == "G431_IO_OnSample"
            else symbol
            for symbol in symbols
        ]
        report = CHECK.analyze(
            symbols,
            types,
            text,
            adc_vector=adc_vector,
            tim2_vector=tim2_vector,
            encoder_vector=encoder_vector,
        )[0]
        self.assertEqual(report["result"], "fail")
        self.assertFalse(report["roots"][1]["ccm_executable"])

    def test_truncated_ccm_copy_bounds_fails(self):
        _, symbols, types, text, adc_vector, tim2_vector, encoder_vector = self.fixture()
        symbols = [
            replace(symbol, address=symbol.address - 4)
            if symbol.name == "_eccmfunc"
            else symbol
            for symbol in symbols
        ]
        report = CHECK.analyze(
            symbols,
            types,
            text,
            adc_vector=adc_vector,
            tim2_vector=tim2_vector,
            encoder_vector=encoder_vector,
        )[0]
        self.assertEqual(report["result"], "fail")
        self.assertFalse(report["ccm_copy"]["valid"])

    def test_sram_overflowing_into_ccm_alias_fails(self):
        _, symbols, types, text, adc_vector, tim2_vector, encoder_vector = self.fixture()
        overflow_section = CHECK.Section(".bss", 3, CHECK.RAM_START, 0, 23 * 1024)
        symbols = [*symbols, CHECK.Symbol("overflow_var", CHECK.RAM_START, 4, 1, overflow_section)]
        report = CHECK.analyze(
            symbols,
            types,
            text,
            adc_vector=adc_vector,
            tim2_vector=tim2_vector,
            encoder_vector=encoder_vector,
        )[0]
        self.assertEqual(report["result"], "fail")
        self.assertTrue(any("CCM 别名区" in item for item in report["violations"]))

    def test_zero_sized_project_root_is_rejected(self):
        _, symbols, types, text, adc_vector, tim2_vector, encoder_vector = self.fixture()
        symbols = [
            replace(symbol, size=0) if symbol.name in CHECK.ROOTS else symbol
            for symbol in symbols
        ]
        self.assertEqual(
            CHECK.analyze(
                symbols,
                types,
                text,
                adc_vector=adc_vector,
                tim2_vector=tim2_vector,
                encoder_vector=encoder_vector,
            )[0]["result"],
            "fail",
        )

    def test_production_probe_is_rejected_even_with_allow_flag(self):
        self.assertEqual(self.report("PROBE")["result"], "fail")
        self.assertEqual(
            self.report("PROBE", allow_diagnostic=True)["result"], "fail"
        )

    def test_diagnostic_identity_is_explicit_and_separate(self):
        self.assertEqual(self.report("DIAGNOSTIC", "PROBE")["result"], "fail")
        report = self.report("DIAGNOSTIC", "PROBE", allow_diagnostic=True)
        self.assertEqual(report["result"], "pass", report["violations"])
        self.assertEqual(report["build_kind"], "diagnostic")
        self.assertEqual(report["build_type"], "Release-diagnostic")

    def test_cli_archives_sha_and_disassembly_on_success_and_failure(self):
        for defines, exit_code in (((), 0), (("OUTLINED=1",), 1)):
            with self.subTest(defines=defines):
                elf, _, _, _, _, _, _ = self.fixture(*defines)
                output = elf.with_suffix(".reports")
                result = subprocess.run(
                    [
                        sys.executable,
                        str(TOOL),
                        str(elf),
                        "--objdump",
                        self.objdump,
                        "--out",
                        str(output),
                    ],
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertEqual(result.returncode, exit_code, result.stdout + result.stderr)
                report = json.loads((output / "fast-loop.json").read_text(encoding="utf-8"))
                self.assertEqual(
                    report["elf_sha256"], hashlib.sha256(elf.read_bytes()).hexdigest()
                )
                normalized = (output / "fast-loop.disassembly.txt").read_text(encoding="utf-8")
                self.assertIn("<ADC1_2_IRQHandler>", normalized)
                self.assertIn("<G431_IO_OnSample>", normalized)
                self.assertIn("+0x", normalized)
                self.assertNotRegex(normalized, r"(?m)^\s*1000[0-9a-f]{4}:")
                self.assertNotRegex(normalized, r"(?m)^\s*2000[0-9a-f]{4}:")
                self.assertTrue((output / "firmware.disassembly.txt").stat().st_size)


class ParserRegressionTest(unittest.TestCase):
    def test_duplicate_local_runtime_functions_and_zero_sized_aliases_are_valid(self):
        ccmvec = CHECK.Section(".ccm_vector", 3, CHECK.CCM_START, 0, 0x200)
        ccm = CHECK.Section(".ccmfunc", 7, CHECK.CCM_START + 0x200, 0, 0x200)
        abs_sec = CHECK.Section("*ABS*", 0, 0, 0, 0)
        flash = CHECK.Section(".text", 6, 0x08000000, 0, 0x200)
        vec_flash = CHECK.Section(".isr_vector", 2, 0x08000000, 0, 0x200)
        symbols = [
            CHECK.Symbol(name, CHECK.CCM_START + 0x200 + index * 0x10, 8, 2, ccm)
            for index, name in enumerate(CHECK.ROOTS)
        ]
        symbols += [
            CHECK.Symbol("OUTLINED_FUNCTION_0", 0x08000000, 4, 2, flash),
            CHECK.Symbol("OUTLINED_FUNCTION_0", 0x08000010, 4, 2, flash),
            CHECK.Symbol("assembly_alias", 0x08000020, 0, 2, flash),
            CHECK.Symbol(CHECK.ADC_IRQ_ENTRY, 0x10000230, 4, 2, ccm),
            CHECK.Symbol(CHECK.TIM2_IRQ_ENTRY, 0x10000240, 4, 2, ccm),
            CHECK.Symbol(CHECK.TIM2_DEADLINE_HANDLER, 0x10000250, 4, 2, ccm),
            CHECK.Symbol(CHECK.ENCODER_IRQ_ENTRY, 0x10000260, 4, 2, ccm),
            CHECK.Symbol(CHECK.ENCODER_CHAIN_HANDLER, 0x10000270, 4, 2, ccm),
            CHECK.Symbol("g_pfnVectors", 0x08000000, 0x200, 1, vec_flash),
            CHECK.Symbol("_sisr_vector", 0x08000000, 0, 0, vec_flash),
            CHECK.Symbol("_eisr_vector", 0x08000200, 0, 0, vec_flash),
            CHECK.Symbol("_sccmvec", CHECK.CCM_START, 0, 0, ccmvec),
            CHECK.Symbol("_eccmvec", CHECK.CCM_START + 0x200, 0, 0, ccmvec),
            CHECK.Symbol("_sccmfunc", CHECK.CCM_START + 0x200, 0, 0, ccm),
            CHECK.Symbol("_eccmfunc", CHECK.CCM_START + 0x400, 0, 0, ccm),
            CHECK.Symbol("_siccmfunc", 0x08001000, 0, 0, abs_sec),
            CHECK.Symbol("_estack", CHECK.RAM_END, 0, 0, abs_sec),
        ]
        text = """
10000230 <ADC1_2_IRQHandler>:
10000230: b.w 10000200 <G431_IO_HandleAdcIrq>
10000240 <TIM2_IRQHandler>:
10000240: b.w 10000250 <G431_IO_HandleDeadlineIrq>
10000250 <G431_IO_HandleDeadlineIrq>:
10000250: bx lr
10000260 <DMA2_Channel5_IRQHandler>:
10000260: b.w 10000270 <EncoderSpi_HandleChainIrq>
10000270 <EncoderSpi_HandleChainIrq>:
10000270: bx lr
10000200 <G431_IO_HandleAdcIrq>:
10000200: bl 10000210 <G431_IO_OnSample>
10000204: bx lr
10000210 <G431_IO_OnSample>:
10000210: bl 10000220 <G431_IO_CommitPwm>
10000214: bx lr
10000220 <G431_IO_CommitPwm>:
10000220: bl 08000000 <OUTLINED_FUNCTION_0>
10000224: bx lr
08000000 <OUTLINED_FUNCTION_0>:
08000000: b.w 08000010 <OUTLINED_FUNCTION_0>
08000010 <OUTLINED_FUNCTION_0>:
08000010: b.w 08000020 <assembly_alias>
08000020 <assembly_alias>:
08000020: bne 08000022 <assembly_alias+0x2>
08000022: bx lr
"""
        report = CHECK.analyze(
            symbols,
            ["Release"],
            text,
            adc_vector=0x10000231,
            tim2_vector=0x10000241,
            encoder_vector=0x10000261,
        )[0]
        self.assertEqual(report["result"], "pass", report["violations"])
        # 跳到采样函数内部不能代替从该函数入口调用。
        skips_entry = text.replace(
            "b.w 10000200 <G431_IO_HandleAdcIrq>",
            "b.w 10000202 <G431_IO_HandleAdcIrq+0x2>",
        )
        report = CHECK.analyze(
            symbols,
            ["Release"],
            skips_entry,
            adc_vector=0x10000231,
            tim2_vector=0x10000241,
            encoder_vector=0x10000261,
        )[0]
        self.assertFalse(report["required_edges"][2]["present"])

    def test_unknown_veneer_target_cannot_be_accepted_from_its_ram_address(self):
        with self.assertRaises(CHECK.CheckError):
            CHECK.thunk_target("__Thumbv7ABSLongThunk_missing_control", {})

    def test_gnu_veneer_target_is_resolved(self):
        self.assertEqual(
            CHECK.thunk_target("__Control_veneer", {"Control": object()}), "Control"
        )

    def test_non_elf_and_truncated_section_table_are_rejected(self):
        for data in (b"not an ELF", b"\x7fELF\x01\x01\x01" + b"\0" * 45):
            with self.subTest(data=data[:8]), self.assertRaises(CHECK.CheckError):
                CHECK.read_elf(data)

    def test_inter_function_padding_after_symbol_size_is_ignored(self):
        ccmvec = CHECK.Section(".ccm_vector", 3, CHECK.CCM_START, 0, 0x200)
        ccm = CHECK.Section(".ccmfunc", 7, CHECK.CCM_START + 0x200, 0, 0x200)
        abs_sec = CHECK.Section("*ABS*", 0, 0, 0, 0)
        flash = CHECK.Section(".text", 6, 0x08000000, 0, 0x200)
        vec_flash = CHECK.Section(".isr_vector", 2, 0x08000000, 0, 0x200)
        symbols = [
            CHECK.Symbol(name, CHECK.CCM_START + 0x200 + index * 0x10, 8, 2, ccm)
            for index, name in enumerate(CHECK.ROOTS)
        ]
        symbols += [
            CHECK.Symbol(CHECK.ADC_IRQ_ENTRY, 0x10000230, 4, 2, ccm),
            CHECK.Symbol(CHECK.TIM2_IRQ_ENTRY, 0x10000240, 4, 2, ccm),
            CHECK.Symbol(CHECK.TIM2_DEADLINE_HANDLER, 0x10000250, 4, 2, ccm),
            CHECK.Symbol(CHECK.ENCODER_IRQ_ENTRY, 0x10000260, 4, 2, ccm),
            CHECK.Symbol(CHECK.ENCODER_CHAIN_HANDLER, 0x10000270, 4, 2, ccm),
            CHECK.Symbol("g_pfnVectors", 0x08000000, 0x200, 1, vec_flash),
            CHECK.Symbol("_sisr_vector", 0x08000000, 0, 0, vec_flash),
            CHECK.Symbol("_eisr_vector", 0x08000200, 0, 0, vec_flash),
            CHECK.Symbol("_sccmvec", CHECK.CCM_START, 0, 0, ccmvec),
            CHECK.Symbol("_eccmvec", CHECK.CCM_START + 0x200, 0, 0, ccmvec),
            CHECK.Symbol("_sccmfunc", CHECK.CCM_START + 0x200, 0, 0, ccm),
            CHECK.Symbol("_eccmfunc", CHECK.CCM_START + 0x400, 0, 0, ccm),
            CHECK.Symbol("_siccmfunc", 0x08001000, 0, 0, abs_sec),
            CHECK.Symbol("_estack", CHECK.RAM_END, 0, 0, abs_sec),
            CHECK.Symbol("PrevFunc", 0x08000000, 0x1C, 2, flash),
            CHECK.Symbol("LatchFault", 0x08000040, 6, 2, flash),
        ]
        text = """
10000230 <ADC1_2_IRQHandler>:
10000230: b.w 10000200 <G431_IO_HandleAdcIrq>
10000240 <TIM2_IRQHandler>:
10000240: b.w 10000250 <G431_IO_HandleDeadlineIrq>
10000250 <G431_IO_HandleDeadlineIrq>:
10000250: bx lr
10000260 <DMA2_Channel5_IRQHandler>:
10000260: b.w 10000270 <EncoderSpi_HandleChainIrq>
10000270 <EncoderSpi_HandleChainIrq>:
10000270: bx lr
10000200 <G431_IO_HandleAdcIrq>:
10000200: bl 10000210 <G431_IO_OnSample>
10000204: bx lr
10000210 <G431_IO_OnSample>:
10000210: bl 10000220 <G431_IO_CommitPwm>
10000214: bx lr
10000220 <G431_IO_CommitPwm>:
10000220: bl 08000040 <LatchFault>
10000224: bx lr
08000000 <PrevFunc>:
08000000: bx lr
08000040 <LatchFault>:
08000040: cmp r0, #0
08000044: bx lr
08000046: bmi 0800001c <PrevFunc+0x1c>
"""
        report = CHECK.analyze(
            symbols,
            ["Release"],
            text,
            adc_vector=0x10000231,
            tim2_vector=0x10000241,
            encoder_vector=0x10000261,
        )[0]
        self.assertEqual(report["result"], "pass", report["violations"])
        self.assertEqual(report["violations"], [])

        inside_symbol = text.replace(
            "08000046: bmi 0800001c <PrevFunc+0x1c>",
            "08000042: bmi 0800001c <PrevFunc+0x1c>",
        )
        fail_report = CHECK.analyze(
            symbols,
            ["Release"],
            inside_symbol,
            adc_vector=0x10000231,
            tim2_vector=0x10000241,
            encoder_vector=0x10000261,
        )[0]
        self.assertEqual(fail_report["result"], "fail")
        self.assertTrue(any("未解析调用" in item for item in fail_report["violations"]))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--cc",
        default=os.environ.get("PHASECHORD_ARM_CC")
        or shutil.which("starm-clang")
        or shutil.which("clang"),
    )
    parser.add_argument(
        "--objdump",
        default=os.environ.get("PHASECHORD_OBJDUMP")
        or shutil.which("starm-objdump")
        or shutil.which("llvm-objdump")
        or shutil.which("arm-none-eabi-objdump"),
    )
    ARGS, remaining = parser.parse_known_args()
    unittest.main(argv=[sys.argv[0], *remaining])
