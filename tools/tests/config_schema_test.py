#!/usr/bin/env python3
"""验证配置表生成脚本的一致性、反例拒绝及固定旧版 v2 样本兼容。"""

import copy
import importlib.util
import json
import math
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib


ROOT = Path(__file__).resolve().parents[2]
TOOL = ROOT / "tools" / "generate_config_tables.py"
SCHEMA_PATH = ROOT / "phasechord" / "src" / "config" / "config_schema.json"
V2_HEX_PATH = ROOT / "desktop" / "tests" / "cli" / "fixtures" / "config-v2.hex"


def load_generator():
    spec = importlib.util.spec_from_file_location("generate_config_tables", TOOL)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class ConfigSchemaTest(unittest.TestCase):
    def setUp(self):
        self.generator = load_generator()
        self.schema = json.loads(SCHEMA_PATH.read_text(encoding="utf-8"))

    def test_check_matches_checked_in_headers(self):
        completed = subprocess.run(
            [sys.executable, str(TOOL), "--check"],
            cwd=ROOT,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_rejects_invalid_schema_variants(self):
        duplicate_key = copy.deepcopy(self.schema)
        duplicate_key["fields"][1]["key"] = duplicate_key["fields"][0]["key"]
        with self.assertRaises(ValueError):
            self.generator.validate_schema(duplicate_key)

        non_monotonic = copy.deepcopy(self.schema)
        non_monotonic["fields"][50]["since_version"] = 1
        with self.assertRaises(ValueError):
            self.generator.validate_schema(non_monotonic)

        bad_prefix_count = copy.deepcopy(self.schema)
        bad_prefix_count["versions"][1]["scalar_count"] += 1
        with self.assertRaises(ValueError):
            self.generator.validate_schema(bad_prefix_count)

        out_of_range = copy.deepcopy(self.schema)
        out_of_range["fields"][0]["default"] = 50000
        with self.assertRaises(ValueError):
            self.generator.validate_schema(out_of_range)

        bad_rule = copy.deepcopy(self.schema)
        bad_rule["fields"][0]["rule"] = "direction"
        with self.assertRaises(ValueError):
            self.generator.validate_schema(bad_rule)

        empty_unit = copy.deepcopy(self.schema)
        empty_unit["fields"][0]["unit"] = "  "
        with self.assertRaises(ValueError):
            self.generator.validate_schema(empty_unit)

        for req_key in ("deadtime_ns", "deadline_margin_ns"):
            missing_req = copy.deepcopy(self.schema)
            missing_req["fields"] = [f for f in missing_req["fields"] if f["key"] != req_key]
            for entry in missing_req["versions"]:
                entry["scalar_count"] = sum(
                    1 for f in missing_req["fields"] if f["since_version"] <= entry["version"]
                )
            with self.assertRaises(ValueError):
                self.generator.validate_schema(missing_req)

        for bad_ident in ("bad-key", "123abc", "has space"):
            bad_key = copy.deepcopy(self.schema)
            bad_key["fields"][0]["key"] = bad_ident
            with self.assertRaises(ValueError):
                self.generator.validate_schema(bad_key)

            bad_member = copy.deepcopy(self.schema)
            bad_member["fields"][0]["member"] = bad_ident
            with self.assertRaises(ValueError):
                self.generator.validate_schema(bad_member)

        float_overflow = copy.deepcopy(self.schema)
        float_field = next(f for f in float_overflow["fields"] if f["type"] == "float32")
        float_field["max"] = 1e300
        with self.assertRaises(ValueError):
            self.generator.validate_schema(float_overflow)

        uint_overflow = copy.deepcopy(self.schema)
        uint_field = next(f for f in uint_overflow["fields"] if f["type"] == "uint32")
        uint_field["max"] = 0x100000000
        with self.assertRaises(ValueError):
            self.generator.validate_schema(uint_overflow)

        int_overflow = copy.deepcopy(self.schema)
        int_field = next(f for f in int_overflow["fields"] if f["type"] == "int32")
        int_field["min"] = -0x80000001
        with self.assertRaises(ValueError):
            self.generator.validate_schema(int_overflow)

        for bad_allowed in ([], [20000, 20000], [30000, 20000], [10000, 20000], [30000, 40000]):
            bad_rate = copy.deepcopy(self.schema)
            pwm_field = next(f for f in bad_rate["fields"] if f["key"] == "pwm_hz")
            pwm_field["allowed"] = bad_allowed
            with self.assertRaises(ValueError):
                self.generator.validate_schema(bad_rate)

    def test_cli_reports_clean_error_on_bad_schema(self):
        with tempfile.TemporaryDirectory() as directory:
            missing = Path(directory) / "missing.json"
            bad_json = Path(directory) / "bad.json"
            bad_json.write_text("{not-json", encoding="utf-8")
            for target in (missing, bad_json):
                completed = subprocess.run(
                    [sys.executable, str(TOOL), "--schema", str(target), "--check"],
                    cwd=ROOT,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    text=True,
                )
                self.assertEqual(completed.returncode, 2)
                self.assertIn("config schema error", completed.stderr)
                self.assertNotIn("Traceback", completed.stderr)

    def test_v2_fixture_matches_schema(self):
        raw = bytes.fromhex(V2_HEX_PATH.read_text(encoding="utf-8"))
        magic, version, payload_len, sequence, crc = struct.unpack("<4sIIII", raw[:20])
        self.assertEqual(magic, b"KCFG")
        self.assertEqual(version, 2)
        v2_count = next(
            item["scalar_count"] for item in self.schema["versions"] if item["version"] == 2
        )
        expected_payload = 4 * v2_count + 3 * self.schema["table_size"]
        self.assertEqual(payload_len, expected_payload)
        self.assertEqual(len(raw), self.schema["header_bytes"] + expected_payload)
        self.assertEqual(sequence, 0)

        computed_crc = zlib.crc32(raw[:16] + raw[20:]) & 0xFFFFFFFF
        self.assertEqual(crc, computed_crc)

        for idx in range(v2_count):
            field = self.schema["fields"][idx]
            chunk = raw[20 + idx * 4 : 24 + idx * 4]
            if field["type"] == "uint32":
                value = struct.unpack("<I", chunk)[0]
            elif field["type"] == "int32":
                value = struct.unpack("<i", chunk)[0]
            else:
                value = struct.unpack("<f", chunk)[0]
            self.assertTrue(math.isfinite(value), field["key"])
            self.assertGreaterEqual(value, field["min"], field["key"])
            self.assertLessEqual(value, field["max"], field["key"])


if __name__ == "__main__":
    unittest.main()
