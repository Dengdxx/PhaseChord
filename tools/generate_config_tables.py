#!/usr/bin/env python3
"""从 config_schema.json 生成固件与 CLI 配置编码表、默认值及版本前缀。"""

import argparse
import json
import math
from pathlib import Path
import re
import sys

IDENT_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
FLOAT32_MAX = 3.4028234663852886e38
UINT32_MAX = 0xFFFFFFFF
INT32_MIN = -0x80000000
INT32_MAX = 0x7FFFFFFF
REQUIRED_KEYS = ("deadtime_ns", "deadline_margin_ns")

VALID_GROUPS = ("board", "motor", "assembly")
VALID_TYPES = {
    "uint32": ("unsigned", "rate", "zero_mask"),
    "int32": ("direction",),
    "float32": ("float", "gain"),
}
DEFAULT_RULES = {
    "uint32": "unsigned",
    "int32": "direction",
    "float32": "float",
}
KIND_ENUM = {
    "float": "FieldKind::kFloat",
    "unsigned": "FieldKind::kUnsigned",
    "direction": "FieldKind::kDirection",
    "rate": "FieldKind::kRate",
    "gain": "FieldKind::kGain",
    "zero_mask": "FieldKind::kZeroMask",
}
CLI_KIND_CHAR = {
    "uint32": "'I'",
    "int32": "'i'",
    "float32": "'f'",
}
NOMINAL_CURRENT_GAIN_EXPR_CPP = "3.3f / (4096.0f * 0.005f * 20.0f)"
NOMINAL_CURRENT_GAIN_EXPR_CLI = "3.3 / (4096.0 * 0.005 * 20.0)"
NOMINAL_CURRENT_GAIN_VALUE = 3.3 / (4096.0 * 0.005 * 20.0)


def is_number(value):
  return isinstance(value, (int, float)) and not isinstance(value, bool)


def is_int_value(value):
  if isinstance(value, bool):
    return False
  if isinstance(value, int):
    return True
  return isinstance(value, float) and math.isfinite(value) and value.is_integer()


def c_string_literal(text):
  escaped = (
      text.replace("\\", "\\\\")
      .replace('"', '\\"')
      .replace("\n", "\\n")
      .replace("\r", "\\r")
      .replace("\t", "\\t")
  )
  return f'"{escaped}"'


def snake_to_pascal(name):
  return "".join(part.capitalize() for part in name.split("_") if part)


def format_float_cpp(value):
  if value == "nominal_current_gain":
    return "kNominalCurrentGain"
  if isinstance(value, int):
    return f"{value}.0f"
  text = repr(float(value))
  if "." not in text and "e" not in text and "E" not in text:
    text += ".0"
  return f"{text}f"


def format_double_cpp(value):
  if value == "nominal_current_gain":
    return NOMINAL_CURRENT_GAIN_EXPR_CLI
  if isinstance(value, int):
    return f"{float(value)}"
  return repr(float(value))


def format_default_cpp(field):
  ftype = field["type"]
  default = field["default"]
  if ftype == "uint32":
    return f"{int(default)}u"
  if ftype == "int32":
    return f"{int(default)}"
  return format_float_cpp(default)


def validate_schema(schema):
  if not isinstance(schema, dict):
    raise ValueError("schema 顶层必须是 JSON 对象")

  version = schema.get("version")
  table_size = schema.get("table_size")
  header_bytes = schema.get("header_bytes")
  versions = schema.get("versions")
  fields = schema.get("fields")

  if not isinstance(version, int) or isinstance(version, bool) or version < 1:
    raise ValueError("version 必须是正整数")
  if not isinstance(table_size, int) or isinstance(table_size, bool) or table_size <= 0:
    raise ValueError("table_size 必须是正整数")
  if not isinstance(header_bytes, int) or isinstance(header_bytes, bool) or header_bytes <= 0:
    raise ValueError("header_bytes 必须是正整数")
  if not isinstance(versions, list) or not versions:
    raise ValueError("versions 必须是非空数组")
  if not isinstance(fields, list) or not fields:
    raise ValueError("fields 必须是非空数组")

  seen_keys = set()
  prev_since = 1
  for idx, field in enumerate(fields):
    if not isinstance(field, dict):
      raise ValueError(f"fields[{idx}] 必须是对象")
    key = field.get("key")
    if not isinstance(key, str) or not key:
      raise ValueError(f"fields[{idx}].key 必须是非空字符串")
    if not IDENT_RE.match(key):
      raise ValueError(f"fields[{idx}].key 必须是合法 C++ 标识符: {key!r}")
    if key in seen_keys:
      raise ValueError(f"重复的字段 key: {key}")
    seen_keys.add(key)

    group = field.get("group")
    if group not in VALID_GROUPS:
      raise ValueError(f"{key}: 非法 group={group!r}")

    ftype = field.get("type")
    if ftype not in VALID_TYPES:
      raise ValueError(f"{key}: 非法 type={ftype!r}")

    rule = field.get("rule", DEFAULT_RULES[ftype])
    if rule not in VALID_TYPES[ftype]:
      raise ValueError(f"{key}: rule={rule!r} 与 type={ftype!r} 不匹配")

    unit = field.get("unit")
    if not isinstance(unit, str) or not unit.strip():
      raise ValueError(f"{key}: unit 必须是非空字符串")

    minimum = field.get("min")
    maximum = field.get("max")
    if not is_number(minimum) or not is_number(maximum):
      raise ValueError(f"{key}: min/max 必须是数值")
    if not math.isfinite(minimum) or not math.isfinite(maximum):
      raise ValueError(f"{key}: min/max 必须有限")
    if minimum > maximum:
      raise ValueError(f"{key}: min ({minimum}) 大于 max ({maximum})")

    if ftype in ("uint32", "int32"):
      if not is_int_value(minimum) or not is_int_value(maximum):
        raise ValueError(f"{key}: 整型字段的 min/max 必须为整数")
      if ftype == "uint32" and (minimum < 0 or maximum > UINT32_MAX):
        raise ValueError(f"{key}: uint32 字段 min/max 超出 [0, {UINT32_MAX}]")
      if ftype == "int32" and (minimum < INT32_MIN or maximum > INT32_MAX):
        raise ValueError(f"{key}: int32 字段 min/max 超出 [{INT32_MIN}, {INT32_MAX}]")
    elif abs(float(minimum)) > FLOAT32_MAX or abs(float(maximum)) > FLOAT32_MAX:
      raise ValueError(f"{key}: float32 字段 min/max 超出 FLT_MAX")

    if "default" not in field:
      raise ValueError(f"{key}: 缺少 default")
    default = field["default"]
    if default == "nominal_current_gain":
      if ftype != "float32":
        raise ValueError(f"{key}: nominal_current_gain 仅允许用于 float32")
      default_num = NOMINAL_CURRENT_GAIN_VALUE
    else:
      if not is_number(default) or not math.isfinite(default):
        raise ValueError(f"{key}: default 必须是有限数值")
      if ftype in ("uint32", "int32") and not is_int_value(default):
        raise ValueError(f"{key}: 整型字段的 default 必须为整数")
      if ftype == "uint32" and (default < 0 or default > UINT32_MAX):
        raise ValueError(f"{key}: uint32 字段 default 超出 [0, {UINT32_MAX}]")
      if ftype == "int32" and (default < INT32_MIN or default > INT32_MAX):
        raise ValueError(f"{key}: int32 字段 default 超出 [{INT32_MIN}, {INT32_MAX}]")
      if ftype == "float32" and abs(float(default)) > FLOAT32_MAX:
        raise ValueError(f"{key}: float32 字段 default 超出 FLT_MAX")
      default_num = float(default)

    if default_num < float(minimum) or default_num > float(maximum):
      raise ValueError(f"{key}: default ({default_num}) 超出 [{minimum}, {maximum}]")
    if rule == "gain" and abs(default_num) < 1e-5:
      raise ValueError(f"{key}: gain 默认值绝对值必须 >= 1e-5")
    if rule == "direction" and default_num not in (-1.0, 1.0):
      raise ValueError(f"{key}: direction 默认值必须是 -1 或 1")
    if rule == "rate":
      if "allowed" in field:
        allowed = field["allowed"]
        if not isinstance(allowed, list) or not allowed:
          raise ValueError(f"{key}: allowed 必须是非空数组")
        prev_rate = 0
        for rate in allowed:
          if isinstance(rate, bool) or not isinstance(rate, int) or rate <= 0:
            raise ValueError(f"{key}: allowed 须为正整数: {rate!r}")
          if rate > UINT32_MAX or rate < minimum or rate > maximum:
            raise ValueError(f"{key}: allowed 项 {rate} 超出 [{minimum}, {maximum}]")
          if rate <= prev_rate:
            raise ValueError(f"{key}: allowed 须严格递增且无重复")
          prev_rate = rate
        if int(default_num) not in allowed:
          raise ValueError(f"{key}: default ({default_num}) 不在 allowed {allowed} 中")
      elif default_num not in (20000.0, 30000.0, 40000.0):
        raise ValueError(f"{key}: rate 默认值必须是 20000/30000/40000")

    member = field.get("member", key)
    if not isinstance(member, str) or not member:
      raise ValueError(f"{key}: member 必须是非空字符串")
    if not IDENT_RE.match(member):
      raise ValueError(f"{key}: member 必须是合法 C++ 标识符: {member!r}")
    if "index" in field:
      arr_index = field["index"]
      if isinstance(arr_index, bool) or not isinstance(arr_index, int) or arr_index < 0:
        raise ValueError(f"{key}: index 必须是非负整数")

    since = field.get("since_version")
    if isinstance(since, bool) or not isinstance(since, int) or since < 1 or since > version:
      raise ValueError(f"{key}: 非法 since_version={since!r}")
    if since < prev_since:
      raise ValueError(f"{key}: since_version ({since}) 不得小于前一项 ({prev_since})")
    prev_since = since

  for req_key in REQUIRED_KEYS:
    if req_key not in seen_keys:
      raise ValueError(f"缺少板级约束必需字段: {req_key}")

  if len(versions) != version:
    raise ValueError(f"versions 数量 ({len(versions)}) 须等于 version ({version})")

  prev_count = 0
  for expected_ver, entry in enumerate(versions, start=1):
    if not isinstance(entry, dict):
      raise ValueError(f"versions[{expected_ver - 1}] 必须是对象")
    ver = entry.get("version")
    scalar_count = entry.get("scalar_count")
    if ver != expected_ver:
      raise ValueError(f"versions 须按 1..{version} 连续递增，实际为 {ver!r}")
    if isinstance(scalar_count, bool) or not isinstance(scalar_count, int):
      raise ValueError(f"v{ver} 的 scalar_count 必须是整数")
    expected_count = sum(1 for f in fields if f["since_version"] <= ver)
    if scalar_count != expected_count or scalar_count < prev_count:
      raise ValueError(
          f"v{ver} 的 scalar_count ({scalar_count}) 与 fields 前缀数 ({expected_count}) 不符"
      )
    prev_count = scalar_count

  if prev_count != len(fields):
    raise ValueError("最新版本 scalar_count 与 fields 总数不符")


def format_wrapped_items(items, indent="    ", width=80):
  """按 80 列上限打包短初始化项；多行时等分列数以匹配 clang-format Google 风格。"""
  if not items:
    return []
  single = indent + " ".join(items)
  if len(single) <= width:
    return [single]
  max_len = max(len(item) for item in items)
  max_cols = (width - len(indent) + 1) // (max_len + 1)
  if max_cols > 1:
    rows = (len(items) + max_cols - 1) // max_cols
    cols = (len(items) + rows - 1) // rows
    lines = [
        indent + " ".join(items[i : i + cols])
        for i in range(0, len(items), cols)
    ]
    if all(len(line) <= width for line in lines):
      return lines
  wrapped = []
  current = indent
  for item in items:
    candidate = item if current == indent else f" {item}"
    if current != indent and len(current) + len(candidate) > width:
      wrapped.append(current)
      current = f"{indent}{item}"
    else:
      current += candidate
  if current != indent:
    wrapped.append(current)
  return wrapped


def render_firmware_schema(schema):
  fields = schema["fields"]
  versions = schema["versions"]
  lines = [
      "/** @file config_schema_generated.hpp",
      " *  @brief 由 tools/generate_config_tables.py 自动生成，请勿手工修改。",
      " */",
      "",
      "#pragma once",
      "",
      "#include <array>",
      "#include <cstddef>",
      "#include <cstdint>",
      "",
      "namespace phasechord::config_schema {",
      "",
      f"inline constexpr std::uint32_t kVersion = {schema['version']};",
      f"inline constexpr std::size_t kTableSize = {schema['table_size']};",
      f"inline constexpr std::size_t kHeaderBytes = {schema['header_bytes']};",
      f"inline constexpr std::size_t kFieldCount = {len(fields)};",
      "inline constexpr std::size_t VersionTableBytes(std::uint32_t version) {",
      "  return (version >= 8u ? 4u : 3u) * kTableSize;",
      "}",
      "inline constexpr std::size_t kRecordSize =",
      "    kHeaderBytes + 4 * kFieldCount + VersionTableBytes(kVersion);",
      f"inline constexpr float kNominalCurrentGain = {NOMINAL_CURRENT_GAIN_EXPR_CPP};",
      "",
      "struct VersionPrefix {",
      "  std::uint32_t version;",
      "  std::size_t field_count;",
      "};",
      "",
      "inline constexpr VersionPrefix kVersionPrefixes[] = {",
  ]
  lines.extend(
      format_wrapped_items(
          [
              f"{{{entry['version']}u, {entry['scalar_count']}u}},"
              for entry in versions
          ]
      )
  )
  lines.extend([
      "};",
      "",
      "inline constexpr std::size_t VersionFieldCount(std::uint32_t version) {",
      "  for (const auto& entry : kVersionPrefixes) {",
      "    if (entry.version == version) {",
      "      return entry.field_count;",
      "    }",
      "  }",
      "  return 0;",
      "}",
      "",
      "enum class FieldKind : std::uint8_t {",
      "  kFloat,",
      "  kUnsigned,",
      "  kDirection,",
      "  kRate,",
      "  kGain,",
      "  kZeroMask,",
      "};",
      "",
      "struct FirmwareField {",
      "  const char* key;",
      "  float minimum;",
      "  float maximum;",
      "  std::uint16_t offset;",
      "  FieldKind kind;",
      "};",
      "",
      "namespace defaults {",
  ])
  for field in fields:
    const_name = "k" + snake_to_pascal(field["key"])
    ctype = (
        "std::uint32_t"
        if field["type"] == "uint32"
        else ("std::int32_t" if field["type"] == "int32" else "float")
    )
    val = format_default_cpp(field)
    decl = f"inline constexpr {ctype} {const_name} = {val};"
    if len(decl) <= 80:
      lines.append(decl)
    else:
      lines.append(f"inline constexpr {ctype} {const_name} =")
      lines.append(f"    {val};")
  lines.extend([
      "}  // namespace defaults",
      "",
  ])
  pwm_field = next((f for f in fields if f["key"] == "pwm_hz"), None)
  if pwm_field is not None and "allowed" in pwm_field:
    lines.append(
        f"inline constexpr std::array<std::uint32_t, {len(pwm_field['allowed'])}> kAllowedPwmHz{{{{"
    )
    for r in pwm_field["allowed"]:
      lines.append(f"    {int(r)}u,")
    lines.extend([
        "}};",
        "",
    ])
  lines.extend([
      "}  // namespace phasechord::config_schema",
      "",
  ])
  return "\n".join(lines)


def render_firmware_fields(schema):
  fields = schema["fields"]
  deadtime_field = next(f for f in fields if f["key"] == "deadtime_ns")
  margin_field = next(f for f in fields if f["key"] == "deadline_margin_ns")
  lines = [
      "/** @file config_firmware_fields_generated.hpp",
      " *  @brief 由 tools/generate_config_tables.py 自动生成，请勿手工修改。",
      " */",
      "",
      "#pragma once",
      "",
      "namespace phasechord::config_schema {",
      "",
      f"static_assert({int(deadtime_field['max'])} == G431_PWM_MAX_DEADTIME_NS,",
      '              "config_schema deadtime_ns max mismatch");',
      f"static_assert({int(margin_field['min'])} == G431_PWM_MIN_MARGIN_NS,",
      '              "config_schema deadline_margin_ns min mismatch");',
      "",
      "inline constexpr FirmwareField kFields[kFieldCount] = {",
  ]
  for field in fields:
    key = field["key"]
    member = field.get("member", key)
    rule = field.get("rule", DEFAULT_RULES[field["type"]])
    min_str = format_float_cpp(field["min"])
    max_str = format_float_cpp(field["max"])
    offset_expr = f"offsetof(AxisConfig, {member})"
    if "index" in field:
      index_expr = f"{field['index']}u * sizeof(float)"
      single = f"        static_cast<std::uint16_t>({offset_expr} + {index_expr}),"
      first = f"        static_cast<std::uint16_t>({offset_expr} +"
      if len(single) <= 80:
        offset_lines = [single]
      elif len(first) <= 80:
        offset_lines = [
            first,
            f"                                   {index_expr}),",
        ]
      else:
        offset_lines = [
            "        static_cast<std::uint16_t>(",
            f"            {offset_expr} +",
            f"            {index_expr}),",
        ]
    else:
      single = f"        static_cast<std::uint16_t>({offset_expr}),"
      if len(single) <= 80:
        offset_lines = [single]
      else:
        offset_lines = [
            "        static_cast<std::uint16_t>(",
            f"            {offset_expr}),",
        ]
    lines.extend([
        "    {",
        f"        {c_string_literal(key)},",
        f"        {min_str},",
        f"        {max_str},",
        *offset_lines,
        f"        {KIND_ENUM[rule]},",
        "    },",
    ])
  lines.extend([
      "};",
      "",
      "}  // namespace phasechord::config_schema",
      "",
  ])
  return "\n".join(lines)


def render_cli_schema(schema):
  fields = schema["fields"]
  versions = schema["versions"]
  lines = [
      "/** @file config_schema_generated.hpp",
      " *  @brief 由 tools/generate_config_tables.py 自动生成，请勿手工修改。",
      " */",
      "",
      "#pragma once",
      "",
      "#include <cstdint>",
      "",
      "namespace bench::config_schema {",
      "",
      f"inline constexpr std::uint32_t kVersion = {schema['version']}u;",
      f"inline constexpr int kTableSize = {schema['table_size']};",
      f"inline constexpr int kHeaderBytes = {schema['header_bytes']};",
      f"inline constexpr int kFieldCount = {len(fields)};",
      "",
      "struct VersionPrefix {",
      "  std::uint32_t version;",
      "  int field_count;",
      "};",
      "",
      "inline constexpr VersionPrefix kVersionPrefixes[] = {",
  ]
  lines.extend(
      format_wrapped_items(
          [
              f"{{{entry['version']}u, {entry['scalar_count']}}},"
              for entry in versions
          ]
      )
  )
  lines.extend([
      "};",
      "",
      "inline constexpr int VersionFieldCount(std::uint32_t version) {",
      "  for (const auto& entry : kVersionPrefixes) {",
      "    if (entry.version == version) {",
      "      return entry.field_count;",
      "    }",
      "  }",
      "  return 0;",
      "}",
      "",
      "inline constexpr int VersionTableBytes(std::uint32_t version) {",
      "  return (version >= 8u ? 4 : 3) * kTableSize;",
      "}",
      "",
      "struct Field {",
      "  const char* group;",
      "  const char* key;",
      "  char kind;",
      "  const char* unit;",
      "  double minimum;",
      "  double maximum;",
      "  double default_value;",
      "  std::uint32_t since_version;",
      "};",
      "",
      "inline constexpr Field kFields[kFieldCount] = {",
  ])
  for field in fields:
    lines.extend([
        "    {",
        f"        {c_string_literal(field['group'])},",
        f"        {c_string_literal(field['key'])},",
        f"        {CLI_KIND_CHAR[field['type']]},",
        f"        {c_string_literal(field['unit'])},",
        f"        {format_double_cpp(field['min'])},",
        f"        {format_double_cpp(field['max'])},",
        f"        {format_double_cpp(field['default'])},",
        f"        {field['since_version']}u,",
        "    },",
    ])
  lines.extend([
      "};",
      "",
      "}  // namespace bench::config_schema",
      "",
  ])
  return "\n".join(lines)


def generate_outputs(schema):
  validate_schema(schema)
  return {
      "firmware_schema": render_firmware_schema(schema),
      "firmware_fields": render_firmware_fields(schema),
      "cli": render_cli_schema(schema),
  }


def main(argv=None):
  repo_root = Path(__file__).resolve().parent.parent
  parser = argparse.ArgumentParser(description="生成或校验配置表头文件")
  parser.add_argument(
      "--schema",
      type=Path,
      default=repo_root / "phasechord/src/config/config_schema.json",
  )
  parser.add_argument(
      "--firmware-schema-out",
      type=Path,
      default=repo_root / "phasechord/src/config/config_schema_generated.hpp",
  )
  parser.add_argument(
      "--firmware-fields-out",
      type=Path,
      default=repo_root / "phasechord/src/config/config_firmware_fields_generated.hpp",
  )
  parser.add_argument(
      "--cli-out",
      type=Path,
      default=repo_root / "desktop/src/cli/config_schema_generated.hpp",
  )
  parser.add_argument(
      "--check",
      action="store_true",
      help="仅比对磁盘文件是否与 schema 生成结果一致",
  )
  args = parser.parse_args(argv)

  try:
    schema = json.loads(args.schema.read_text(encoding="utf-8"))
    rendered = generate_outputs(schema)
    targets = {
        "firmware_schema": args.firmware_schema_out,
        "firmware_fields": args.firmware_fields_out,
        "cli": args.cli_out,
    }

    if args.check:
      mismatches = []
      for key, path in targets.items():
        if not path.exists() or path.read_text(encoding="utf-8") != rendered[key]:
          mismatches.append(str(path))
      if mismatches:
        for item in mismatches:
          print(f"OUT-OF-DATE: {item}", file=sys.stderr)
        return 1
      return 0

    for key, path in targets.items():
      path.parent.mkdir(parents=True, exist_ok=True)
      path.write_text(rendered[key], encoding="utf-8")
    return 0
  except (OSError, json.JSONDecodeError, ValueError) as error:
    print(f"config schema error: {error}", file=sys.stderr)
    return 2


if __name__ == "__main__":
  sys.exit(main())
