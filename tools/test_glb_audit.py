#!/usr/bin/env python3
"""Regression tests for the dependency-free static GLB auditor."""
from __future__ import annotations

import json
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from glb_audit import AuditOptions, GlbAuditError, GlbDocument, audit_glb
from glb_audit_selftest_fixture import make_fixture


class GlbAuditTest(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory(prefix="glb-audit-")
        self.directory = Path(self.temp.name)

    def tearDown(self) -> None:
        self.temp.cleanup()

    def write_fixture(self, name: str, corrupt: bool = False) -> Path:
        path = self.directory / name
        path.write_bytes(make_fixture(corrupt_joint_index=corrupt))
        return path

    def run_cli(self, path: Path, *args: str) -> subprocess.CompletedProcess[str]:
        auditor = Path(__file__).with_name("glb_audit.py")
        return subprocess.run(
            [sys.executable, str(auditor), str(path), *args],
            capture_output=True, text=True, check=False,
        )

    def test_fixture_has_six_readiness_warnings_and_no_failures(self) -> None:
        report = audit_glb(self.write_fixture("valid-but-incomplete.glb"), AuditOptions())
        self.assertEqual(report.overall, "PASS WITH WARNINGS")
        self.assertEqual(report.exit_code, 0)
        self.assertEqual(sum(item.status == "FAIL" for item in report.checks), 0)
        self.assertEqual(sum(item.status == "WARN" for item in report.checks), 6)
        self.assertEqual(report.metrics["attributePayloadBytesPerPrimitive"], [44])
        self.assertEqual(report.metrics["maxActiveInfluences"], 2)
        self.assertEqual(report.metrics["weightSumsOutsideTolerance"], 0)
        self.assertEqual(len(report.checks), 16)
        self.assertEqual(report.check("S03").status, "PASS")

    def test_out_of_range_joint_is_a_failing_check(self) -> None:
        report = audit_glb(self.write_fixture("bad-joints.glb", corrupt=True), AuditOptions())
        self.assertEqual(report.exit_code, 1)
        self.assertEqual(report.check("S03").status, "FAIL")
        self.assertIn("index 2", " ".join(report.check("S03").evidence))

    def test_gate_allows_advisory_readiness_warnings(self) -> None:
        path = self.write_fixture("warning-only.glb")
        report = audit_glb(path, AuditOptions())
        self.assertEqual(report.overall, "PASS WITH WARNINGS")
        proc = self.run_cli(path, "--gate", "--quiet")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertNotIn("BLOCKING FAIL", proc.stderr)

    def test_gate_blocks_more_than_four_active_influences(self) -> None:
        path = self.directory / "five-active-influences.glb"
        path.write_bytes(make_fixture(more_than_four_influences=True))
        report = audit_glb(path, AuditOptions())
        self.assertEqual(report.check("S02").status, "FAIL")
        self.assertEqual(report.metrics["maxActiveInfluences"], 5)
        proc = self.run_cli(path, "--gate", "--quiet")
        self.assertEqual(proc.returncode, 1)
        self.assertIn("BLOCKING FAIL S02", proc.stderr)

    def test_gate_blocks_corrupt_joint_index(self) -> None:
        path = self.write_fixture("bad-joints-gate.glb", corrupt=True)
        proc = self.run_cli(path, "--gate", "--quiet")
        self.assertEqual(proc.returncode, 1)
        self.assertIn("BLOCKING FAIL S03", proc.stderr)

    def test_gate_reports_malformed_container_without_traceback(self) -> None:
        path = self.directory / "not-a-glb.bin"
        path.write_bytes(b"not a GLB")
        proc = self.run_cli(path, "--gate", "--quiet")
        self.assertEqual(proc.returncode, 2)
        self.assertIn("GLB audit could not proceed", proc.stderr)
        self.assertNotIn("Traceback", proc.stderr)

    def test_normalized_integer_weights_are_decoded_before_sum_check(self) -> None:
        data = bytearray(make_fixture())
        doc_path = self.directory / "normalized-source.glb"
        doc_path.write_bytes(data)
        doc = GlbDocument.open(doc_path)
        root = doc.root
        weight_accessor = root["meshes"][0]["primitives"][0]["attributes"]["WEIGHTS_0"]
        accessor = root["accessors"][weight_accessor]
        view = root["bufferViews"][accessor["bufferView"]]
        # Replace FLOAT weights with normalized u8 values while preserving the GLB envelope.
        bin_chunk = next((start, length) for kind, start, length in doc.chunks if kind == 0x004E4942)
        values = (204, 51, 0, 0, 255, 0, 0, 0, 179, 76, 0, 0)
        packed = bytes(values)
        old_len = view["byteLength"]
        # The test modifies the corresponding accessor/view metadata and places bytes in an existing view.
        # Use an equal-sized replacement only by re-serializing a fixture structure below.
        parsed = json.loads(data[20:20 + struct.unpack_from("<I", data, 12)[0]])
        self.assertEqual(old_len, 48)
        # Existing buffer room is large enough: redirect to a fresh aligned 12-byte view at the end.
        bin_payload = bytearray(data[bin_chunk[0]:bin_chunk[0] + bin_chunk[1]])
        while len(bin_payload) % 4:
            bin_payload.append(0)
        new_offset = len(bin_payload)
        bin_payload.extend(packed)
        view_index = len(parsed["bufferViews"])
        parsed["bufferViews"].append({"buffer": 0, "byteOffset": new_offset, "byteLength": len(packed), "target": 34962})
        parsed["accessors"][weight_accessor] = {
            "bufferView": view_index, "componentType": 5121, "normalized": True, "count": 3, "type": "VEC4"
        }
        parsed["buffers"][0]["byteLength"] = len(bin_payload)
        json_bytes = json.dumps(parsed, separators=(",", ":")).encode("utf-8")
        json_bytes += b" " * ((-len(json_bytes)) % 4)
        bin_payload += b"\x00" * ((-len(bin_payload)) % 4)
        total = 12 + 8 + len(json_bytes) + 8 + len(bin_payload)
        rebuilt = (struct.pack("<4sII", b"glTF", 2, total)
                   + struct.pack("<II", len(json_bytes), 0x4E4F534A) + json_bytes
                   + struct.pack("<II", len(bin_payload), 0x004E4942) + bytes(bin_payload))
        normalized_path = self.directory / "normalized-u8-weights.glb"
        normalized_path.write_bytes(rebuilt)
        report = audit_glb(normalized_path, AuditOptions())
        self.assertEqual(report.check("S02").status, "PASS")
        self.assertEqual(report.metrics["weightSumsOutsideTolerance"], 0)

    def test_malformed_declared_length_is_rejected(self) -> None:
        path = self.write_fixture("truncated-header.glb")
        raw = bytearray(path.read_bytes())
        struct.pack_into("<I", raw, 8, len(raw) + 4)
        path.write_bytes(raw)
        with self.assertRaises(GlbAuditError):
            GlbDocument.open(path)

    def test_report_json_and_markdown_are_human_readable(self) -> None:
        report = audit_glb(self.write_fixture("report.glb"), AuditOptions())
        data = report.to_dict()
        self.assertEqual(data["schema"], "avatarforge.glb-audit.v1")
        self.assertIn("not a requirement for an interleaved GLB", report.markdown())
        self.assertIn("G01", report.markdown())


if __name__ == "__main__":
    unittest.main(verbosity=2)
