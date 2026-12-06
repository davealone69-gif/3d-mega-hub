#!/usr/bin/env python3
"""Synthetic regression tests for the offline CC0 human-kit compiler.

These tests use a tiny in-memory wheel fixture. They never download, execute, or redistribute the
large third-party source wheel used for the local compilation spike.
"""
from __future__ import annotations

import hashlib
import json
import struct
import tempfile
import unittest
import zipfile
from pathlib import Path

from compile_cc0_human_kit import MAGIC, build_top4_weights, compile_kit


FACE_DIR = "anny/data/faceunits01/targets/faceunits"
MPFB2 = "anny/data/mpfb2"


def make_source_wheel(
    path: Path,
    *,
    arkit_count: int = 52,
    omit_spine_rig: bool = False,
    include_tongue: bool = False,
) -> Path:
    base_lines = [
        "v 0 0 0",
        "v 10 0 0",
        "v 0 10 0",
        "vt 0 0",
        "vt 1 0",
        "vt 0 1",
        "g body",
        "f 1/1 2/2 3/3",
    ]
    if include_tongue:
        base_lines.extend([
            "v 0 0 10",
            "v 10 0 10",
            "v 0 10 10",
            "vt 0.25 0.25",
            "vt 0.75 0.25",
            "vt 0.25 0.75",
            "g helper-tongue",
            "f 4/4 5/5 6/6",
        ])
    base_lines.extend(["g joint-root", "f 1/1 2/2 3/3", ""])
    base_obj = "\n".join(base_lines)
    weights = {
        "weights": {
            "Root": [[0, 0.25], [1, 1.0], [2, 0.5]],
            "Spine": [[0, 0.75], [2, 0.5]],
        }
    }
    rig = {
        "Root": {"parent": None, "head": {"default_position": [0, 0, 0]}, "tail": {"default_position": [0, 0, 1]}},
        "Spine": {"parent": "Root", "head": {"default_position": [0, 0, 1]}, "tail": {"default_position": [0, 0, 2]}},
    }
    if omit_spine_rig:
        rig.pop("Spine")
    members = {
        f"{MPFB2}/3dobjs/base.obj": base_obj,
        f"{MPFB2}/rigs/standard/weights.game_engine_with_breast.json": json.dumps(weights),
        f"{MPFB2}/rigs/standard/rig.game_engine_with_breast.json": json.dumps(rig),
        f"{MPFB2}/targets/macrodetails/universal-test.target": "1 0 0.01 0\n",
        f"{MPFB2}/LICENSE.md": "CC0-1.0 test license evidence\n",
        "anny-0.0.dist-info/licenses/LICENSE": "Apache-2.0 test license evidence\n",
        "anny-0.0.dist-info/METADATA": "License-Expression: Apache-2.0\n",
    }
    if include_tongue:
        for index in range(max(0, arkit_count - 1)):
            members[f"{FACE_DIR}/face_{index:02d}.target"] = "0 0.01 0 0\n"
        members[f"{FACE_DIR}/tongueOut.target"] = "3 0 0 0.1\n4 0 0 0.1\n5 0 0 0.1\n"
    else:
        for index in range(arkit_count):
            members[f"{FACE_DIR}/face_{index:02d}.target"] = "0 0.01 0 0\n"
    path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        for name, content in sorted(members.items()):
            archive.writestr(name, content)
    return path


class CompileCc0HumanKitTest(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory(prefix="cc0-human-kit-test-")
        self.directory = Path(self.temp.name)

    def tearDown(self) -> None:
        self.temp.cleanup()

    @staticmethod
    def read_bundle(path: Path) -> tuple[dict, bytes, int, int, int, int]:
        data = path.read_bytes()
        if data[:8] != MAGIC:
            raise AssertionError(f"unexpected bundle magic {data[:8]!r}")
        meta_bytes, gpu_vertex_count, index_count, morph_count = struct.unpack_from("<IIII", data, 8)
        metadata = json.loads(data[24:24 + meta_bytes].decode("utf-8"))
        body_offset = (24 + meta_bytes + 15) & ~15
        return metadata, data, body_offset, gpu_vertex_count, index_count, morph_count

    def test_compiles_and_preserves_rig_cube_provenance_and_skin_data(self) -> None:
        source = make_source_wheel(self.directory / "anny-fixture.whl")
        output = self.directory / "kit.bin"
        manifest_path = self.directory / "manifest.json"

        manifest = compile_kit(source, output, manifest_path)
        embedded, data, offset, gpu_vertices, index_count, morph_count = self.read_bundle(output)
        expected_source_hash = hashlib.sha256(source.read_bytes()).hexdigest()

        self.assertEqual(manifest["magic"], "AFHKIT01")
        self.assertEqual(manifest["arkit_morph_count"], 52)
        self.assertEqual(manifest["body_morph_count"], 1)
        self.assertEqual(manifest["base_vertex_count"], 3)
        self.assertEqual(manifest["gpu_body_vertex_count"], 3)
        self.assertEqual(manifest["gpu_body_triangle_count"], 1)
        self.assertEqual(manifest["gpu_helper_tongue_vertex_count"], 0)
        self.assertEqual(manifest["gpu_helper_tongue_triangle_count"], 0)
        self.assertEqual(manifest["gpu_render_vertex_count"], 3)
        self.assertEqual(manifest["gpu_render_triangle_count"], 1)
        self.assertFalse(manifest["render_data"]["tongue_included"])
        self.assertEqual(manifest["skin_bone_count"], 2)
        self.assertEqual(manifest["joint_cubes"], [{"name": "joint-root", "vertex_indices": [0, 1, 2]}])
        self.assertEqual(manifest["rig"]["Spine"]["parent"], "Root")
        self.assertEqual(manifest["provenance"]["source_sha256"], expected_source_hash)
        self.assertTrue(manifest["provenance"]["license_review_required"])
        evidence_paths = {entry["path"] for entry in manifest["provenance"]["license_evidence"]}
        self.assertIn(f"{MPFB2}/LICENSE.md", evidence_paths)
        self.assertIn("anny-0.0.dist-info/licenses/LICENSE", evidence_paths)
        self.assertEqual(manifest["render_data"]["embedded_images"], 0)
        self.assertFalse(manifest["render_data"]["tangents_included"])

        self.assertEqual(embedded["joint_cubes"], manifest["joint_cubes"])
        self.assertEqual(set(embedded["rig"]), {"Root", "Spine"})
        self.assertEqual(gpu_vertices, 3)
        self.assertEqual(index_count, 3)
        self.assertEqual(morph_count, 53)

        # Current serialized layout: 24-byte GPU verts, uint32 indices, then 16-byte top-4 rows.
        offset += gpu_vertices * 24 + index_count * 4
        for _ in range(manifest["base_vertex_count"]):
            row = struct.unpack_from("<8H", data, offset)
            offset += 16
            joint_indices, weight_u16 = row[:4], row[4:]
            self.assertTrue(all(index < manifest["skin_bone_count"] for index in joint_indices))
            self.assertLessEqual(abs(sum(weight_u16) - 65535), 1)

        for _ in range(morph_count):
            nnz = struct.unpack_from("<I", data, offset)[0]
            offset += 4 + nnz * 8
        self.assertEqual(offset, len(data))
        self.assertEqual(manifest["bundle_bytes"], len(data))
        self.assertEqual(json.loads(manifest_path.read_text(encoding="utf-8"))["provenance"]["source_sha256"], expected_source_hash)

    def test_renders_helper_tongue_and_keeps_tongue_out_morph_on_it(self) -> None:
        source = make_source_wheel(self.directory / "anny-tongue-fixture.whl", include_tongue=True)
        output = self.directory / "kit-with-tongue.bin"
        manifest = compile_kit(source, output, None)
        embedded, data, offset, gpu_vertices, index_count, morph_count = self.read_bundle(output)

        self.assertEqual(manifest["gpu_body_vertex_count"], 3)
        self.assertEqual(manifest["gpu_helper_tongue_vertex_count"], 3)
        self.assertEqual(manifest["gpu_render_vertex_count"], 6)
        self.assertEqual(manifest["gpu_body_triangle_count"], 1)
        self.assertEqual(manifest["gpu_helper_tongue_triangle_count"], 1)
        self.assertEqual(manifest["gpu_render_triangle_count"], 2)
        self.assertTrue(manifest["render_data"]["tongue_included"])
        self.assertEqual(
            manifest["render_groups"],
            [
                {"name": "body", "vertex_offset": 0, "vertex_count": 3, "index_offset": 0, "index_count": 3},
                {"name": "helper-tongue", "vertex_offset": 3, "vertex_count": 3, "index_offset": 3, "index_count": 3},
            ],
        )
        self.assertEqual((gpu_vertices, index_count, morph_count), (6, 6, 53))

        morph_names = [(entry["category"], entry["name"]) for entry in embedded["morphs"]]
        tongue_morph_index = morph_names.index(("arkit", "tongueOut"))
        morph_offset = offset + gpu_vertices * 24 + index_count * 4 + manifest["base_vertex_count"] * 16
        for morph_index in range(morph_count):
            delta_count = struct.unpack_from("<I", data, morph_offset)[0]
            morph_offset += 4
            delta_ids = [struct.unpack_from("<H", data, morph_offset + i * 8)[0] for i in range(delta_count)]
            morph_offset += delta_count * 8
            if morph_index == tongue_morph_index:
                self.assertEqual(delta_ids, [3, 4, 5])
        self.assertEqual(morph_offset, len(data))

    def test_rejects_incomplete_faceunits_set(self) -> None:
        source = make_source_wheel(self.directory / "missing-faceunit.whl", arkit_count=51)
        with self.assertRaisesRegex(ValueError, "exactly 52 faceunits01 targets"):
            compile_kit(source, self.directory / "should-not-exist.bin", None)

    def test_rejects_weight_bones_without_rig_definitions(self) -> None:
        source = make_source_wheel(self.directory / "missing-rig-bone.whl", omit_spine_rig=True)
        with self.assertRaisesRegex(ValueError, "Weight bones absent from matching rig"):
            compile_kit(source, self.directory / "should-not-exist.bin", None)

    def test_top_four_weight_builder_normalizes_and_discards_lower_influences(self) -> None:
        weights = {"weights": {
            "Bone0": [[0, 0.1]],
            "Bone1": [[0, 0.2]],
            "Bone2": [[0, 0.3]],
            "Bone3": [[0, 0.4]],
            "Bone4": [[0, 0.5]],
        }}
        bone_names, skin = build_top4_weights(weights, 1)
        row = struct.unpack("<8H", skin)
        joints, weight_u16 = row[:4], row[4:]
        self.assertEqual(bone_names, ["Bone0", "Bone1", "Bone2", "Bone3", "Bone4"])
        self.assertNotIn(0, joints)
        self.assertEqual(len([weight for weight in weight_u16 if weight > 0]), 4)
        self.assertLessEqual(abs(sum(weight_u16) - 65535), 1)


if __name__ == "__main__":
    unittest.main(verbosity=2)
