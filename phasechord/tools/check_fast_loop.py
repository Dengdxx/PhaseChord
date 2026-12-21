#!/usr/bin/env python3
"""检查 STM32G431 Release ELF 的快环链接约束，保存反汇编与机器可读报告。"""

import argparse
from bisect import bisect_right
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys


RAM_START = 0x20000000
RAM_END = RAM_START + 22 * 1024
CCM_ALIAS_END = 0x20008000
CCM_START = 0x10000000
CCM_END = CCM_START + 10 * 1024
FLASH_START = 0x08000000
FLASH_END = FLASH_START + 124 * 1024
SHN_ABS = 0xFFF1
ROOTS = ("G431_IO_HandleAdcIrq", "G431_IO_OnSample", "G431_IO_CommitPwm")
ADC_IRQ_ENTRY = "ADC1_2_IRQHandler"
TIM2_IRQ_ENTRY = "TIM2_IRQHandler"
TIM2_DEADLINE_HANDLER = "G431_IO_HandleDeadlineIrq"
ENCODER_IRQ_ENTRY = "DMA2_Channel5_IRQHandler"
ENCODER_CHAIN_HANDLER = "EncoderSpi_HandleChainIrq"
# STM32G431 的 ADC1_2_IRQn 为 18，TIM2_IRQn 为 28，DMA2_Channel5_IRQn 为 60；
# 外部 IRQ 向量排在头 16 个内核向量之后。
ADC_VECTOR_INDEX = 16 + 18
ADC_VECTOR_OFFSET = 4 * ADC_VECTOR_INDEX
TIM2_VECTOR_INDEX = 16 + 28
TIM2_VECTOR_OFFSET = 4 * TIM2_VECTOR_INDEX
ENCODER_VECTOR_INDEX = 16 + 60
ENCODER_VECTOR_OFFSET = 4 * ENCODER_VECTOR_INDEX
VTOR_ALIGN = 512
# 同时识别原符号、LTO 克隆和 thunk 中保留的 mangled 名称。
INLINE_FAMILIES = {
    "AxisController::Step": ("AxisController4StepE", "AxisController::Step("),
    "PositionEstimator::update": (
        "PositionEstimator6updateE",
        "PositionEstimator::update(",
    ),
    "PositionEstimator::predict": (
        "PositionEstimator7predictE",
        "PositionEstimator::predict(",
    ),
    "CommitWindowOpen": ("CommitWindowOpen",),
    "Servo::StepCurrent": ("Servo11StepCurrentE", "Servo::StepCurrent("),
    "HardwareSinCos": ("HardwareSinCos",),
    "AxisController::UpdateCurrentLimits": (
        "AxisController19UpdateCurrentLimitsE",
        "AxisController::UpdateCurrentLimits(",
    ),
    "CoggingCurrentFromCounts": (
        "24CoggingCurrentFromCountsE",
        "CoggingCurrentFromCounts(",
    ),
    "ToneGenerator::Step": ("ToneGenerator4StepE", "ToneGenerator::Step("),
    "AudioStreamPlayer::Step": (
        "AudioStreamPlayer4StepE",
        "AudioStreamPlayer::Step(",
    ),
}
BRANCH = re.compile(
    r"^(?:(?:b|bl|blx|bx)(?:eq|ne|cs|cc|hs|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le)?"
    r"|cbn?z|tb[bh])(?:\.[nw])?$"
)
PROBE = re.compile(
    r"(?:phasechord\w*probe|g431\w*probe|"
    r"(?:timing|sample|current|servo|pwm|phase|adc|fast_loop)_probe|_probe(?:_|$))",
    re.IGNORECASE,
)


class CheckError(Exception):
    """输入产物或反汇编不可用于检查。"""


@dataclass(frozen=True)
class Section:
    name: str
    flags: int
    address: int
    offset: int
    size: int


@dataclass(frozen=True)
class Symbol:
    name: str
    address: int
    size: int
    kind: int
    section: Section


@dataclass(frozen=True)
class Instruction:
    address: int
    mnemonic: str
    operands: str


def read_elf(data):
    """只接受带符号表的 ARM ELF32 可执行产物；损坏、剥离或其他架构抛出异常。"""
    if len(data) < 52 or data[:7] != b"\x7fELF\x01\x01\x01":
        raise CheckError("需要 little-endian ELF32，不能用 BIN、剥离后的文本或主机 ELF")
    header = struct.unpack_from("<16sHHIIIIIHHHHHH", data)
    if header[1] != 2 or header[2] != 40:
        raise CheckError("需要 ARM ET_EXEC 固件 ELF")
    table_offset, entry_size, section_count, names_index = (
        header[6],
        header[11],
        header[12],
        header[13],
    )
    if entry_size != 40 or not section_count or names_index >= section_count:
        raise CheckError("ELF section table 缺失或无效")
    if table_offset + section_count * entry_size > len(data):
        raise CheckError("ELF section table 越界")
    raw_sections = [
        struct.unpack_from("<IIIIIIIIII", data, table_offset + i * entry_size)
        for i in range(section_count)
    ]

    def contents(raw):
        offset, size = raw[4], raw[5]
        if raw[1] == 8:  # NOBITS（BSS）没有文件内容。
            return b""
        if offset + size > len(data):
            raise CheckError("ELF section 内容越界")
        return data[offset : offset + size]

    def name_at(strings, offset):
        if offset >= len(strings):
            raise CheckError("ELF string table 下标越界")
        end = strings.find(b"\0", offset)
        if end < 0:
            raise CheckError("ELF string table 未终止")
        return strings[offset:end].decode("utf-8", errors="replace")

    names = contents(raw_sections[names_index])
    sections = [
        Section(name_at(names, raw[0]), raw[2], raw[3], raw[4], raw[5])
        for raw in raw_sections
    ]
    symbols = []
    allocated_strings = set()
    vectors = []
    for index, raw in enumerate(raw_sections):
        body = contents(raw)
        if sections[index].name == ".isr_vector" and raw[2] & 2:
            vectors.append(body)
        if raw[2] & 2:  # 身份只从已分配的 section 读取，不从 DWARF 或符号名字猜测。
            allocated_strings.update(body.split(b"\0"))
        if raw[1] != 2:
            continue
        if raw[9] != 16 or raw[5] % 16 or raw[6] >= section_count:
            raise CheckError("ELF symbol table 无效")
        strings = contents(raw_sections[raw[6]])
        abs_section = Section("*ABS*", 0, 0, 0, 0)
        for offset in range(0, len(body), 16):
            name, value, size, info, _, section_index = struct.unpack_from(
                "<IIIBBH", body, offset
            )
            if not name or section_index == 0:
                continue
            if section_index == SHN_ABS:
                section = abs_section
            elif section_index < section_count:
                section = sections[section_index]
            else:
                continue
            kind = info & 15
            symbols.append(
                Symbol(
                    name_at(strings, name),
                    value & ~1 if kind == 2 else value,
                    size,
                    kind,
                    section,
                )
            )
    if not symbols:
        raise CheckError("ELF 无可用符号表；请保留未 strip 的 Release ELF")
    build_types = [
        value
        for value in ("Debug", "Release", "Debug-diagnostic", "Release-diagnostic")
        if value.encode() in allocated_strings
    ]
    adc_vector = None
    tim2_vector = None
    encoder_vector = None
    if len(vectors) == 1 and len(vectors[0]) >= ADC_VECTOR_OFFSET + 4:
        adc_vector = struct.unpack_from("<I", vectors[0], ADC_VECTOR_OFFSET)[0]
    if len(vectors) == 1 and len(vectors[0]) >= TIM2_VECTOR_OFFSET + 4:
        tim2_vector = struct.unpack_from("<I", vectors[0], TIM2_VECTOR_OFFSET)[0]
    if len(vectors) == 1 and len(vectors[0]) >= ENCODER_VECTOR_OFFSET + 4:
        encoder_vector = struct.unpack_from("<I", vectors[0], ENCODER_VECTOR_OFFSET)[0]
    return symbols, build_types, adc_vector, tim2_vector, encoder_vector


def parse_disassembly(text):
    """读取 GNU/LLVM --no-show-raw-insn 输出；保留函数地址和每条指令。"""
    functions = {}
    names = {}
    current = None
    for line in text.splitlines():
        header = re.match(r"^([0-9a-fA-F]+) <(.*)>:$", line)
        if header:
            current = int(header[1], 16)
            functions.setdefault(current, [])
            names[current] = header[2]
            continue
        instruction = re.match(
            r"^\s*([0-9a-fA-F]+):\s+([a-zA-Z][\w.]*)\s*(.*)$", line
        )
        if instruction and current is not None:
            functions[current].append(
                Instruction(
                    int(instruction[1], 16), instruction[2], instruction[3].strip()
                )
            )
    if not functions:
        raise CheckError("反汇编没有函数；检查 objdump 架构支持与输入 ELF")
    return functions, names


def thunk_target(name, by_name):
    """解析 LLD 和 GNU 的远跳 veneer；未知目标保留为失败，不能按 SRAM 地址放行。"""
    lld = re.match(r"^__\w+(?:ABS|PI)LongThunk_(.+)$", name)
    gnu = re.match(r"^__(.+)_veneer$", name)
    target = lld[1] if lld else gnu[1] if gnu else None
    if target is None:
        return None
    if target not in by_name:
        raise CheckError(f"无法解析链接 thunk {name} 的真实目标 {target}")
    return target


def analyze(
    symbols,
    build_types,
    disassembly,
    *,
    adc_vector,
    tim2_vector=None,
    encoder_vector=None,
    allow_diagnostic=False,
):
    """验证实际链接形态；不据此推断板上执行时间或保护验收。"""
    functions, readable_names = parse_disassembly(disassembly)
    groups = {}
    for symbol in symbols:
        if symbol.kind == 2:
            groups.setdefault(symbol.name, {})[symbol.address] = symbol

    def graph_key(symbol):
        # 运行库各目标文件可拥有同名的 local OUTLINED_FUNCTION；不能被字典覆盖。
        return (
            symbol.name
            if len(groups[symbol.name]) == 1
            else f"{symbol.name}@0x{symbol.address:08x}"
        )

    by_name = {
        graph_key(symbol): symbol
        for group in groups.values()
        for symbol in group.values()
    }
    by_address = {}
    for symbol in by_name.values():
        by_address.setdefault(symbol.address, []).append(symbol)
    layout_addresses = sorted(functions)

    def extent_end(symbol):
        if symbol.size:
            return symbol.address + symbol.size
        # 编译器运行库的汇编别名可能合法地没有 size；以反汇编边界识别其局部跳转。
        # 必须检查的项目自有函数仍要求显式非零 size。
        following = bisect_right(layout_addresses, symbol.address)
        return min(
            layout_addresses[following]
            if following < len(layout_addresses)
            else symbol.section.address + symbol.section.size,
            symbol.section.address + symbol.section.size,
        )

    def destination(address):
        candidates = by_address.get(address)
        if candidates:
            return candidates
        previous = bisect_right(layout_addresses, address) - 1
        if previous < 0:
            return None
        candidates = by_address.get(layout_addresses[previous], [])
        return [
            candidate
            for candidate in candidates
            if candidate.address <= address < extent_end(candidate)
        ] or None
    def in_executable_ccm(symbol):
        return (
            symbol is not None
            and symbol.size > 0
            and symbol.section.flags & 6 == 6
            and CCM_START <= symbol.section.address
            and symbol.section.address + symbol.section.size <= CCM_END
            and symbol.section.address <= symbol.address
            and symbol.address + symbol.size
            <= symbol.section.address + symbol.section.size
            and CCM_START <= symbol.address
            and symbol.address + symbol.size <= CCM_END
            and symbol.address in functions
        )
    violations = []

    def describe_ccm_function(name):
        symbol = by_name.get(name)
        valid = in_executable_ccm(symbol)
        if not valid:
            violations.append(f"{name} 缺失、无反汇编，或完整函数不在可执行原生 CCM section")
        return {
            "name": name,
            "ccm_executable": bool(valid),
            "address": f"0x{symbol.address:08x}" if symbol else None,
            "size": symbol.size if symbol else None,
            "section": symbol.section.name if symbol else None,
            "section_flags": symbol.section.flags if symbol else None,
        }

    roots = [describe_ccm_function(name) for name in ROOTS]
    adc_irq = describe_ccm_function(ADC_IRQ_ENTRY)
    irq_symbol = by_name.get(ADC_IRQ_ENTRY)
    vector_matches = irq_symbol is not None and adc_vector == (irq_symbol.address | 1)
    adc_irq.update(
        vector_index=ADC_VECTOR_INDEX,
        vector_entry=f"0x{adc_vector:08x}" if adc_vector is not None else None,
        vector_matches=vector_matches,
    )
    if not vector_matches:
        violations.append(f"ADC 向量必须直接指向 {ADC_IRQ_ENTRY} 的 Thumb 入口")

    tim2_irq = describe_ccm_function(TIM2_IRQ_ENTRY)
    tim2_deadline = describe_ccm_function(TIM2_DEADLINE_HANDLER)
    tim2_symbol = by_name.get(TIM2_IRQ_ENTRY)
    tim2_vector_matches = (
        tim2_symbol is not None and tim2_vector == (tim2_symbol.address | 1)
    )
    tim2_irq.update(
        vector_index=TIM2_VECTOR_INDEX,
        vector_entry=f"0x{tim2_vector:08x}" if tim2_vector is not None else None,
        vector_matches=tim2_vector_matches,
    )
    if not tim2_vector_matches:
        violations.append(f"TIM2 向量必须直接指向 {TIM2_IRQ_ENTRY} 的 Thumb 入口")

    encoder_irq = describe_ccm_function(ENCODER_IRQ_ENTRY)
    encoder_chain = describe_ccm_function(ENCODER_CHAIN_HANDLER)
    encoder_symbol = by_name.get(ENCODER_IRQ_ENTRY)
    encoder_vector_matches = (
        encoder_symbol is not None and encoder_vector == (encoder_symbol.address | 1)
    )
    encoder_irq.update(
        vector_index=ENCODER_VECTOR_INDEX,
        vector_entry=f"0x{encoder_vector:08x}" if encoder_vector is not None else None,
        vector_matches=encoder_vector_matches,
    )
    if not encoder_vector_matches:
        violations.append(
            f"编码器 DMA 向量必须直接指向 {ENCODER_IRQ_ENTRY} 的 Thumb 入口"
        )

    diagnostic = any(value.endswith("-diagnostic") for value in build_types)
    if build_types != ["Release"] and not (
        allow_diagnostic and build_types == ["Release-diagnostic"]
    ):
        violations.append(
            f"需要唯一的 Release 身份；实际 {build_types or ['unknown']}，"
            "定位产物须单独标识并显式 --allow-diagnostic"
        )
    probes = sorted(symbol.name for symbol in symbols if PROBE.search(symbol.name))
    if probes and not (diagnostic and allow_diagnostic):
        violations.append(f"正式 Release 携带诊断探针符号：{', '.join(probes)}")

    edges = {}
    indirect = {}
    for symbol in by_name.values():
        key = graph_key(symbol)
        resolved = thunk_target(symbol.name, groups)
        if resolved:
            if len(groups[resolved]) != 1:
                raise CheckError(f"链接 thunk {symbol.name} 的同名目标不唯一")
            edges[key] = [
                {
                    "target": graph_key(next(iter(groups[resolved].values()))),
                    "offset": 0,
                    "instruction": "linker-thunk",
                }
            ]
            continue
        outgoing = []
        end = extent_end(symbol)
        for instruction in functions.get(symbol.address, []):
            # llvm-objdump 会把符号末尾到下一函数间的对齐填充（如 LLD 的 0xd4d4）归入前一个标签，须按 ELF 边界截断。
            if instruction.address < symbol.address or instruction.address >= end:
                continue
            if not BRANCH.match(instruction.mnemonic):
                continue
            target = re.search(
                r"\b(?:0x)?([0-9a-fA-F]+)\s+<[^>]+>", instruction.operands
            )
            if target:
                address = int(target[1], 16)
                if symbol.address <= address < extent_end(symbol):
                    continue
                candidates = destination(address)
                if not candidates:
                    indirect.setdefault(key, []).append(
                        f"无法解析跳转目标 0x{address:08x}"
                    )
                    continue
                outgoing.append(
                    {
                        "target": graph_key(candidates[0]),
                        "target_offset": address - candidates[0].address,
                        "offset": instruction.address - symbol.address,
                        "instruction": instruction.mnemonic,
                    }
                )
            elif instruction.mnemonic in ("bl", "blx", "blx.w") or (
                instruction.mnemonic in ("bx", "bx.w")
                and instruction.operands.split("@")[0].strip() != "lr"
            ):
                indirect.setdefault(key, []).append(
                    f"+0x{instruction.address - symbol.address:x}: "
                    f"{instruction.mnemonic} {instruction.operands}"
                )
        edges[key] = outgoing

    def reachable(start, ccm_only=False):
        pending = [start]
        seen = set()
        while pending:
            current = pending.pop()
            if current in seen:
                continue
            if ccm_only and not in_executable_ccm(by_name.get(current)):
                continue
            seen.add(current)
            pending.extend(
                edge["target"]
                for edge in edges.get(current, [])
                if not ccm_only or not edge.get("target_offset")
            )
        return seen

    required_edges = []
    for source, target in zip(ROOTS, ROOTS[1:]):
        present = target in reachable(source)
        required_edges.append({"from": source, "to": target, "present": present})
        if not present:
            violations.append(f"快环调用链缺失：{source} -> {target}")
    # 只约束进入快环的分支。未处理的 ADC 中断仍可调用 Flash 中的 HAL。
    adc_ccm_path = ROOTS[0] in reachable(ADC_IRQ_ENTRY, ccm_only=True)
    required_edges.append(
        {"from": ADC_IRQ_ENTRY, "to": ROOTS[0], "present": adc_ccm_path, "ccm_only": True}
    )
    if not adc_ccm_path:
        violations.append(f"ADC 入口缺少纯原生 CCM 调用链：{ADC_IRQ_ENTRY} -> {ROOTS[0]}")
    tim2_ccm_path = TIM2_DEADLINE_HANDLER in reachable(TIM2_IRQ_ENTRY, ccm_only=True)
    required_edges.append(
        {
            "from": TIM2_IRQ_ENTRY,
            "to": TIM2_DEADLINE_HANDLER,
            "present": tim2_ccm_path,
            "ccm_only": True,
        }
    )
    if not tim2_ccm_path:
        violations.append(
            f"TIM2 入口缺少纯原生 CCM 调用链：{TIM2_IRQ_ENTRY} -> {TIM2_DEADLINE_HANDLER}"
        )
    encoder_ccm_path = ENCODER_CHAIN_HANDLER in reachable(
        ENCODER_IRQ_ENTRY, ccm_only=True
    )
    required_edges.append(
        {
            "from": ENCODER_IRQ_ENTRY,
            "to": ENCODER_CHAIN_HANDLER,
            "present": encoder_ccm_path,
            "ccm_only": True,
        }
    )
    if not encoder_ccm_path:
        violations.append(
            f"编码器 DMA 入口缺少纯原生 CCM 调用链：{ENCODER_IRQ_ENTRY} -> {ENCODER_CHAIN_HANDLER}"
        )

    linker_groups = {}
    for symbol in symbols:
        if symbol.kind != 2:
            linker_groups.setdefault(symbol.name, []).append(symbol)

    def unique_linker(name):
        matches = linker_groups.get(name, [])
        return matches[0] if len(matches) == 1 else None

    sccm = unique_linker("_sccmfunc")
    eccm = unique_linker("_eccmfunc")
    siccm = unique_linker("_siccmfunc")
    sccmvec = unique_linker("_sccmvec")
    eccmvec = unique_linker("_eccmvec")
    sisrvec = unique_linker("_sisr_vector")
    eisrvec = unique_linker("_eisr_vector")
    copy_errors = []
    if sccm is None or eccm is None or siccm is None:
        copy_errors.append("缺少原生 CCM 启动复制边界符号（_sccmfunc/_eccmfunc/_siccmfunc）")
    else:
        copy_size = eccm.address - sccm.address
        if not (CCM_START <= sccm.address < eccm.address <= CCM_END):
            copy_errors.append(
                f"CCM 复制目标区间无效：0x{sccm.address:08x}..0x{eccm.address:08x}"
            )
        if (sccm.address % 4) or (eccm.address % 4) or (siccm.address % 4):
            copy_errors.append("CCM 启动复制地址和长度必须 4 字节对齐")
        if not (FLASH_START <= siccm.address and siccm.address + copy_size <= FLASH_END):
            copy_errors.append(
                f"CCM Flash 加载镜像越界：0x{siccm.address:08x} + 0x{copy_size:x}"
            )
        for name in (
            *ROOTS,
            ADC_IRQ_ENTRY,
            TIM2_IRQ_ENTRY,
            TIM2_DEADLINE_HANDLER,
            ENCODER_IRQ_ENTRY,
            ENCODER_CHAIN_HANDLER,
        ):
            sym = by_name.get(name)
            if in_executable_ccm(sym) and not (
                sccm.address <= sym.section.address
                and sym.section.address + sym.section.size <= eccm.address
            ):
                copy_errors.append(
                    f"快环根函数 {name} 所在段 {sym.section.name} 超出启动复制范围 "
                    f"[0x{sccm.address:08x}, 0x{eccm.address:08x})"
                )
    violations.extend(copy_errors)
    ccm_copy = {
        "valid": not copy_errors,
        "source": f"0x{siccm.address:08x}" if siccm else None,
        "start": f"0x{sccm.address:08x}" if sccm else None,
        "end": f"0x{eccm.address:08x}" if eccm else None,
        "size": (eccm.address - sccm.address) if (sccm and eccm) else None,
    }

    vec_errors = []
    if sccmvec is None or eccmvec is None or sisrvec is None or eisrvec is None:
        vec_errors.append(
            "缺少 CCM 向量表镜像边界符号（_sccmvec/_eccmvec/_sisr_vector/_eisr_vector）"
        )
    else:
        vec_size = eccmvec.address - sccmvec.address
        src_size = eisrvec.address - sisrvec.address
        if sccmvec.address != CCM_START or (sccmvec.address % VTOR_ALIGN) != 0:
            vec_errors.append(
                f"CCM 向量表须位于 0x{CCM_START:08x} 且按 {VTOR_ALIGN} B 对齐："
                f"实际 0x{sccmvec.address:08x}"
            )
        if not (CCM_START <= sccmvec.address < eccmvec.address <= CCM_END):
            vec_errors.append(
                f"CCM 向量表区间无效：0x{sccmvec.address:08x}..0x{eccmvec.address:08x}"
            )
        if (sccmvec.address % 4) or (eccmvec.address % 4) or (sisrvec.address % 4):
            vec_errors.append("CCM 向量表启动复制地址和长度必须 4 字节对齐")
        if vec_size != src_size:
            vec_errors.append(
                f"CCM 向量表长度 {vec_size} 与 Flash .isr_vector 长度 {src_size} 不一致"
            )
        if not (FLASH_START <= sisrvec.address and eisrvec.address <= FLASH_END):
            vec_errors.append(
                f"Flash .isr_vector 加载区间越界：0x{sisrvec.address:08x}..0x{eisrvec.address:08x}"
            )
        if sccm is not None and eccmvec.address > sccm.address:
            vec_errors.append(
                f"CCM 向量表尾 0x{eccmvec.address:08x} 与 .ccmfunc 起点 0x{sccm.address:08x} 重叠"
            )
        isr_sections = {
            (sym.section.name, sym.section.address, sym.section.size)
            for sym in symbols
            if sym.section.name == ".isr_vector" and (sym.section.flags & 2)
        }
        if len(isr_sections) == 1:
            _, _, isr_sec_size = next(iter(isr_sections))
            if vec_size != isr_sec_size:
                vec_errors.append(
                    f"CCM 向量表长度 {vec_size} 与 .isr_vector 段大小 {isr_sec_size} 不一致"
                )
    violations.extend(vec_errors)
    ccm_vector_copy = {
        "valid": not vec_errors,
        "source": f"0x{sisrvec.address:08x}" if sisrvec else None,
        "source_end": f"0x{eisrvec.address:08x}" if eisrvec else None,
        "start": f"0x{sccmvec.address:08x}" if sccmvec else None,
        "end": f"0x{eccmvec.address:08x}" if eccmvec else None,
        "size": (eccmvec.address - sccmvec.address) if (sccmvec and eccmvec) else None,
    }

    seen_sections = {}
    for symbol in symbols:
        sec = symbol.section
        if (sec.flags & 2) and sec.name != "*ABS*":
            seen_sections[(sec.name, sec.address, sec.size)] = sec
    for sec in seen_sections.values():
        sec_end = sec.address + sec.size
        if (RAM_START <= sec.address < CCM_ALIAS_END) or (
            sec.address < RAM_START and sec_end > RAM_START
        ):
            if sec.address < RAM_START or sec_end > RAM_END:
                violations.append(
                    f"SRAM 段 {sec.name} (0x{sec.address:08x}..0x{sec_end:08x}) 越界进入 0x{RAM_END:08x} 起的 CCM 别名区"
                )
    estack = unique_linker("_estack")
    if estack is None:
        violations.append("缺少唯一栈顶符号 _estack")
    elif not (RAM_START < estack.address <= RAM_END):
        violations.append(
            f"栈顶 _estack (0x{estack.address:08x}) 超出 22 KiB DMA-SRAM 区间 (0x{RAM_START:08x}, 0x{RAM_END:08x}]"
        )
    hot_reachable = set().union(
        *(
            reachable(root)
            for root in (*ROOTS, TIM2_DEADLINE_HANDLER, ENCODER_CHAIN_HANDLER)
        ),
        reachable(ADC_IRQ_ENTRY, ccm_only=True),
        reachable(TIM2_IRQ_ENTRY, ccm_only=True),
        reachable(ENCODER_IRQ_ENTRY, ccm_only=True),
    )
    outlined = []
    for name in sorted(hot_reachable):
        human_name = readable_names.get(by_name[name].address, name) if name in by_name else name
        for family, markers in INLINE_FAMILIES.items():
            if any(marker in name or marker in human_name for marker in markers):
                outlined.append({"family": family, "symbol": name})
        for reason in indirect.get(name, []):
            violations.append(f"快环可达函数 {name} 有未解析调用：{reason}")
    for item in outlined:
        violations.append(f"快环存在应内联的独立调用：{item['family']} ({item['symbol']})")

    return {
        "schema": 1,
        "result": "fail" if violations else "pass",
        "build_type": build_types[0] if len(build_types) == 1 else "unknown",
        "build_kind": "diagnostic" if diagnostic else "production",
        "ram": {"start": f"0x{RAM_START:08x}", "end": f"0x{RAM_END:08x}"},
        "ccm": {"start": f"0x{CCM_START:08x}", "end": f"0x{CCM_END:08x}"},
        "ccm_copy": ccm_copy,
        "ccm_vector_copy": ccm_vector_copy,
        "roots": roots,
        "adc_irq": adc_irq,
        "tim2_irq": tim2_irq,
        "tim2_deadline": tim2_deadline,
        "encoder_irq": encoder_irq,
        "encoder_chain": encoder_chain,
        "required_edges": required_edges,
        "inline_families": list(INLINE_FAMILIES),
        "outlined_hot_functions": outlined,
        "diagnostic_probe_symbols": probes,
        "root_calls": {
            root: edges.get(root, [])
            for root in (
                *ROOTS,
                ADC_IRQ_ENTRY,
                TIM2_IRQ_ENTRY,
                TIM2_DEADLINE_HANDLER,
                ENCODER_IRQ_ENTRY,
                ENCODER_CHAIN_HANDLER,
            )
        },
        "violations": violations,
        "proof_scope": (
            "证明链接向量直达 ADC、TIM2 与编码器 DMA2_Channel5 的原生 CCM 入口、CCM 向量表镜像与 .ccmfunc 启动复制边界完整无重叠、"
            "快环、每拍截止与编码器链调用链存在且指定热函数没有可达独立调用，并确认 22 KiB DMA-SRAM 与 _estack 未越界进入 CCM 别名区；"
            "不证明路径 WCET、首次 PWM 提交、最小余量或超期计数。这些仍须用同一 ELF SHA、配置和板卡实测。"
        ),
    }, functions, readable_names


def normalized_disassembly(report, functions, readable_names):
    """按函数内偏移保存关键代码；去掉布局地址，便于比较不同候选。"""
    output = []
    entries = [*report.get("roots", [])]
    if "encoder_chain" in report:
        entries.insert(0, report["encoder_chain"])
    if "encoder_irq" in report:
        entries.insert(0, report["encoder_irq"])
    if "tim2_deadline" in report:
        entries.insert(0, report["tim2_deadline"])
    if "tim2_irq" in report:
        entries.insert(0, report["tim2_irq"])
    if "adc_irq" in report:
        entries.insert(0, report["adc_irq"])
    for root in entries:
        if root["address"] is None:
            continue
        address = int(root["address"], 16)
        output.append(f"\n<{root['name']}> size={root['size']} section={root['section']}")
        for instruction in functions.get(address, []):
            operands = re.sub(
                r"\b(?:0x)?[0-9a-fA-F]+\s+<([^>]+)>",
                lambda match: f"<{match[1]}>",
                instruction.operands,
            )
            operands = re.sub(r"\s+[@;]\s*imm\s*=.*$", "", operands)
            output.append(
                f"+0x{instruction.address - address:04x}: "
                f"{instruction.mnemonic} {operands}".rstrip()
            )
    return "\n".join(output).lstrip() + "\n"


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path, help="未经 strip 的 STM32G431 Release ELF")
    parser.add_argument("--out", type=Path, required=True, help="检查报告与反汇编目录")
    parser.add_argument(
        "--objdump",
        default=next(
            (
                tool
                for tool in ("starm-objdump", "llvm-objdump", "arm-none-eabi-objdump")
                if shutil.which(tool)
            ),
            None,
        ),
        help="STArmClang/LLVM/GNU objdump 可执行路径",
    )
    parser.add_argument(
        "--allow-diagnostic",
        action="store_true",
        help="仅用于带 Release-diagnostic 身份的定位产物；正式 CI 不使用",
    )
    args = parser.parse_args(argv)
    args.out.mkdir(parents=True, exist_ok=True)
    functions, names = {}, {}
    report = {"schema": 1, "result": "fail", "violations": []}
    try:
        data = args.elf.read_bytes()
        report["elf_sha256"] = hashlib.sha256(data).hexdigest()
        symbols, build_types, adc_vector, tim2_vector, encoder_vector = read_elf(data)
        if not args.objdump:
            raise CheckError("找不到 objdump；请用 --objdump 指定固件工具链的工具")
        result = subprocess.run(
            [args.objdump, "--disassemble", "--demangle", "--no-show-raw-insn", str(args.elf)],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            check=False,
        )
        (args.out / "firmware.disassembly.txt").write_text(
            result.stdout + result.stderr, encoding="utf-8"
        )
        if result.returncode:
            raise CheckError(f"objdump 返回 {result.returncode}；完整输出见 firmware.disassembly.txt")
        analyzed, functions, names = analyze(
            symbols,
            build_types,
            result.stdout,
            adc_vector=adc_vector,
            tim2_vector=tim2_vector,
            encoder_vector=encoder_vector,
            allow_diagnostic=args.allow_diagnostic,
        )
        report.update(analyzed)
    except (OSError, struct.error, CheckError) as error:
        report["violations"].append(str(error))
    (args.out / "fast-loop.json").write_text(
        json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    (args.out / "fast-loop.disassembly.txt").write_text(
        normalized_disassembly(report, functions, names), encoding="utf-8"
    )
    print(f"fast-loop {report['result']}: {args.elf}; reports: {args.out}")
    for violation in report["violations"]:
        print(f"  {violation}", file=sys.stderr)
    return 0 if report["result"] == "pass" else 1


if __name__ == "__main__":
    sys.exit(main())
