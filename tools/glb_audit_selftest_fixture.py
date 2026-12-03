#!/usr/bin/env python3
"""Create a tiny, valid-but-deliberately-incomplete GLB for the static auditor self-test."""
from __future__ import annotations

import argparse
import json
import struct
import zlib
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

JSON_CHUNK = 0x4E4F534A
BIN_CHUNK = 0x004E4942


def _png_chunk(tag: bytes, payload: bytes) -> bytes:
    return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", zlib.crc32(tag + payload) & 0xFFFFFFFF)


def _one_pixel_png() -> bytes:
    raw = b"\x00\x80\x66\x55\xff"  # filter byte + one RGBA pixel
    return b"\x89PNG\r\n\x1a\n" + _png_chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0)) + \
        _png_chunk(b"IDAT", zlib.compress(raw)) + _png_chunk(b"IEND", b"")


class FixtureBuilder:
    def __init__(self) -> None:
        self.data = bytearray()
        self.views: List[Dict[str, int]] = []
        self.accessors: List[Dict[str, Any]] = []

    def view(self, payload: bytes, target: Optional[int] = None) -> int:
        while len(self.data) % 4:
            self.data.append(0)
        offset = len(self.data)
        self.data.extend(payload)
        entry = {"buffer": 0, "byteOffset": offset, "byteLength": len(payload)}
        if target is not None:
            entry["target"] = target
        self.views.append(entry)
        return len(self.views) - 1

    def accessor(self, payload: bytes, component_type: int, shape: str, count: int,
                 target: Optional[int] = 34962, extra: Optional[Dict[str, Any]] = None) -> int:
        entry: Dict[str, Any] = {
            "bufferView": self.view(payload, target),
            "componentType": component_type,
            "count": count,
            "type": shape,
        }
        if extra:
            entry.update(extra)
        self.accessors.append(entry)
        return len(self.accessors) - 1


def make_fixture(corrupt_joint_index: bool = False, more_than_four_influences: bool = False) -> bytes:
    b = FixtureBuilder()
    positions = [(0.0, 0.0, 0.0), (0.1, 0.0, 0.0), (0.0, 0.1, 0.0)]
    pos = b.accessor(struct.pack("<9f", *(value for row in positions for value in row)), 5126, "VEC3", 3,
                     extra={"min": [0.0, 0.0, 0.0], "max": [0.1, 0.1, 0.0]})
    normal = b.accessor(struct.pack("<9f", *([0.0, 0.0, 1.0] * 3)), 5126, "VEC3", 3)
    joint_bytes = bytearray([0, 1, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0])
    joints_view = b.view(joint_bytes, 34962)
    joints = len(b.accessors)
    b.accessors.append({"bufferView": joints_view, "componentType": 5121, "count": 3, "type": "VEC4"})
    weight_values = (
        (0.2, 0.2, 0.2, 0.2, 1.0, 0.0, 0.0, 0.0, 0.7, 0.3, 0.0, 0.0)
        if more_than_four_influences else
        (0.8, 0.2, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.7, 0.3, 0.0, 0.0)
    )
    weights = b.accessor(struct.pack("<12f", *weight_values), 5126, "VEC4", 3)
    joints1 = weights1 = None
    if more_than_four_influences:
        joints1_view = b.view(bytes([1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]), 34962)
        joints1 = len(b.accessors)
        b.accessors.append({"bufferView": joints1_view, "componentType": 5121, "count": 3, "type": "VEC4"})
        weights1 = b.accessor(struct.pack("<12f", 0.2, 0.0, 0.0, 0.0,
                                         0.0, 0.0, 0.0, 0.0,
                                         0.0, 0.0, 0.0, 0.0), 5126, "VEC4", 3)
    indices = b.accessor(struct.pack("<3H", 0, 1, 2), 5123, "SCALAR", 3, target=34963)
    morph = b.accessor(struct.pack("<9f", 0.0, 0.0, 0.0,
                                   0.0, 0.0, 0.01,
                                   0.0, 0.0, 0.0), 5126, "VEC3", 3)
    inverse_bind = b.accessor(struct.pack("<32f", *([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1] * 2)),
                              5126, "MAT4", 2, target=None)
    times = b.accessor(struct.pack("<2f", 0.0, 1.0), 5126, "SCALAR", 2, target=None,
                       extra={"min": [0.0], "max": [1.0]})
    translations = b.accessor(struct.pack("<6f", 0.0, 0.0, 0.0, 0.0, 0.01, 0.0), 5126, "VEC3", 2, target=None)
    image_view = b.view(_one_pixel_png(), target=None)
    if corrupt_joint_index:
        # First vertex, first JOINTS_0 slot: index 2 is outside a two-joint skin [0, 1].
        struct.pack_into("<B", b.data, b.views[joints_view]["byteOffset"], 2)

    attributes = {"POSITION": pos, "NORMAL": normal, "JOINTS_0": joints, "WEIGHTS_0": weights}
    if joints1 is not None and weights1 is not None:
        attributes.update({"JOINTS_1": joints1, "WEIGHTS_1": weights1})

    root: Dict[str, Any] = {
        "asset": {"version": "2.0", "generator": "AvatarForge GLB audit self-test fixture"},
        "scene": 0,
        "scenes": [{"name": "Fixture", "nodes": [0]}],
        "nodes": [
            {"name": "RigRoot", "children": [1, 2]},
            {"name": "Spine"},
            {"name": "FixtureMesh", "mesh": 0, "skin": 0},
        ],
        "meshes": [{
            "name": "Valid but incomplete avatar fixture",
            "weights": [0.0],
            "extras": {"targetNames": ["blink"]},
            "primitives": [{
                "attributes": attributes,
                "indices": indices,
                "material": 0,
                "mode": 4,
                "targets": [{"POSITION": morph}],
            }],
        }],
        "skins": [{"name": "Two joint fixture", "inverseBindMatrices": inverse_bind, "skeleton": 0, "joints": [0, 1]}],
        "animations": [{
            "name": "tiny_translation",
            "samplers": [{"input": times, "output": translations, "interpolation": "LINEAR"}],
            "channels": [{"sampler": 0, "target": {"node": 1, "path": "translation"}}],
        }],
        "materials": [{
            "name": "PBR fixture",
            "pbrMetallicRoughness": {"baseColorFactor": [0.8, 0.6, 0.5, 1.0], "metallicFactor": 0.0,
                                     "roughnessFactor": 0.7, "baseColorTexture": {"index": 0}},
        }],
        "textures": [{"source": 0}],
        "images": [{"name": "one_pixel", "bufferView": image_view, "mimeType": "image/png"}],
        "buffers": [{"byteLength": len(b.data)}],
        "bufferViews": b.views,
        "accessors": b.accessors,
    }
    json_bytes = json.dumps(root, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    json_bytes += b" " * ((-len(json_bytes)) % 4)
    bin_bytes = bytes(b.data)
    bin_bytes += b"\x00" * ((-len(bin_bytes)) % 4)
    total_length = 12 + 8 + len(json_bytes) + 8 + len(bin_bytes)
    return (
        struct.pack("<4sII", b"glTF", 2, total_length)
        + struct.pack("<II", len(json_bytes), JSON_CHUNK) + json_bytes
        + struct.pack("<II", len(bin_bytes), BIN_CHUNK) + bin_bytes
    )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="destination .glb file")
    parser.add_argument("--corrupt-joint-index", action="store_true",
                        help="write a deliberate out-of-range joint index for negative testing")
    parser.add_argument("--more-than-four-influences", action="store_true",
                        help="write a normalized fixture with five active influences on one vertex")
    args = parser.parse_args()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(make_fixture(args.corrupt_joint_index, args.more_than_four_influences))
    variant = "corrupt " if args.corrupt_joint_index else "five-influence " if args.more_than_four_influences else ""
    print(f"wrote {variant}synthetic fixture: {args.output} ({args.output.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
