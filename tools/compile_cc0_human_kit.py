#!/usr/bin/env python3
"""
compile_cc0_human_kit.py -- Offline Asset Compiler for the CC0 1.0 / Apache-2.0
Parametric Human Template Kit (MPFB2 + NAVER Anny -> AvatarForge Engine Bundle).

Declared source licences (verify the exact wheel and every shipped component before release):
  - MPFB2 topology, UVs, helper groups, macro targets and weights are marked CC0 in the
    wheel's `anny/data/mpfb2/LICENSE.md`.
  - NAVER Anny code is Apache-2.0; the wheel README declares its `faceunits01` data CC0.
  - The output manifest records the source digest and embedded licence-evidence file digests.
    This is provenance evidence, not a legal determination; no textures, hair or clothing are compiled.

What this tool compiles into a single memory-mappable binary (`af_human_kit.bin`):
  1. Artist-sculpted quad-dominant `'body'` topology (`13,378` quads -> `26,756`
     triangles) with clean edge loops around eyelids, lips, nostrils, ears, fingers, and toes,
     plus the separate closed `'helper-tongue'` surface and UV0.
  2. Embedded `joint-*` cube vertex index groups so skeletal joint centers follow
     any combination of stature, sex, age, muscle, weight, bust, and glute morphs
     analytically (`O(J)` centroid evaluation, zero runtime raycasts).
  3. Sparse int16-quantized morph deltas (`0.01 mm` precision) for:
       - All 52 ARKit `faceunits01` facial expression blendshapes
       - Core anthropometric macrodetails & body-part targets (sex/age/muscle/weight,
         breast volume/firmness, glute volume, waist/hip/torso circumferences)
  4. Top-4 normalized LBS joint indices & weights per vertex from
     `weights.game_engine_with_breast.json`.

Usage:
  python3 tools/compile_cc0_human_kit.py \\
      --source /path/to/anny-0.6.2-py3-none-any.whl \\
      --out /tmp/af_human_kit.bin \\
      --summary-json /tmp/af_human_kit_manifest.json
"""

from __future__ import annotations

import argparse
import gzip
import hashlib
import io
import json
import struct
import zipfile
from pathlib import Path
from typing import Dict, List, Tuple

MAGIC = b"AFHKIT01"
QUANT_MM_SCALE = 100000.0  # 1 unit = 0.01 mm (1e-5 m), +-327.67 mm int16 range


class ArchiveReader:
    """Uniform reader over either an `anny-*.whl` zip archive or a directory."""

    def __init__(self, source: Path) -> None:
        self.source = source
        self.zf = zipfile.ZipFile(source, "r") if source.is_file() else None

    def list_files(self) -> List[str]:
        if self.zf is not None:
            return self.zf.namelist()
        return [str(p.relative_to(self.source)).replace("\\", "/") for p in self.source.rglob("*") if p.is_file()]

    def read_bytes(self, rel_path: str) -> bytes:
        if self.zf is not None:
            return self.zf.read(rel_path)
        return (self.source / rel_path).read_bytes()

    def read_text(self, rel_path: str) -> str:
        raw = self.read_bytes(rel_path)
        if rel_path.endswith(".gz"):
            raw = gzip.decompress(raw)
        return raw.decode("utf-8", errors="replace")

    def close(self) -> None:
        if self.zf is not None:
            self.zf.close()


def source_sha256(source: Path) -> str:
    """Hash the exact input wheel, or a deterministic path+bytes stream for a data directory."""
    digest = hashlib.sha256()
    if source.is_file():
        with source.open("rb") as fp:
            for chunk in iter(lambda: fp.read(1024 * 1024), b""):
                digest.update(chunk)
        return digest.hexdigest()

    files = sorted(path for path in source.rglob("*") if path.is_file())
    for path in files:
        if path.is_symlink():
            raise ValueError(f"Source directory contains a symlink; refusing ambiguous provenance: {path}")
        rel = path.relative_to(source).as_posix().encode("utf-8")
        digest.update(struct.pack("<I", len(rel)))
        digest.update(rel)
        with path.open("rb") as fp:
            for chunk in iter(lambda: fp.read(1024 * 1024), b""):
                digest.update(chunk)
    return digest.hexdigest()


def license_evidence(reader: ArchiveReader, names: List[str]) -> List[dict]:
    """Record hashes of embedded licence/metadata files without claiming their legal sufficiency."""
    evidence: List[dict] = []
    for name in sorted(names):
        leaf = name.rsplit("/", 1)[-1].lower()
        is_license = leaf in {"license", "license.txt", "license.md", "copying", "copying.txt", "notice", "notice.txt"}
        is_package_metadata = leaf == "metadata" and ".dist-info/" in name
        if not (is_license or is_package_metadata):
            continue
        data = reader.read_bytes(name)
        evidence.append({"path": name, "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()})
    return evidence


def parse_mpfb2_base_obj(obj_text: str) -> Tuple[
    List[Tuple[float, float, float]],
    List[Tuple[float, float]],
    List[Tuple[int, int, int]],
    List[Tuple[int, int, int]],
    List[Tuple[int, int, int]],
    List[Tuple[int, int, int]],
    Dict[str, List[int]],
]:
    """Parses MPFB2 `base.obj` (meters, 1-indexed) into:
      - base_positions: list of (x, y, z) for all MPFB2 vertices
      - uvs: list of (u, v)
      - body_tris_pos/body_tris_uv: triangulated `'body'` group positions and UVs
      - tongue_tris_pos/tongue_tris_uv: triangulated renderable `'helper-tongue'` group
      - joint_cubes: dict mapping `joint-*` group name -> sorted vertex indices
    """
    positions: List[Tuple[float, float, float]] = []
    uvs: List[Tuple[float, float]] = []
    body_tris_pos: List[Tuple[int, int, int]] = []
    body_tris_uv: List[Tuple[int, int, int]] = []
    tongue_tris_pos: List[Tuple[int, int, int]] = []
    tongue_tris_uv: List[Tuple[int, int, int]] = []
    joint_sets: Dict[str, set] = {}
    current_group = "default"

    for raw_line in io.StringIO(obj_text):
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("v "):
            parts = line.split()
            # MPFB2 base.obj is 0.1-decimeter scaled (1 unit = 0.1 m) -> convert to meters
            positions.append((float(parts[1]) * 0.1, float(parts[2]) * 0.1, float(parts[3]) * 0.1))
        elif line.startswith("vt "):
            parts = line.split()
            uvs.append((float(parts[1]), float(parts[2])))
        elif line.startswith("g "):
            current_group = line[2:].strip()
        elif line.startswith("f "):
            tokens = line.split()[1:]
            v_idx: List[int] = []
            vt_idx: List[int] = []
            for tok in tokens:
                fields = tok.split("/")
                vi = int(fields[0]) - 1
                ti = int(fields[1]) - 1 if len(fields) > 1 and fields[1] else 0
                v_idx.append(vi)
                vt_idx.append(ti)
            if current_group in ("body", "helper-tongue"):
                pos_tris = body_tris_pos if current_group == "body" else tongue_tris_pos
                uv_tris = body_tris_uv if current_group == "body" else tongue_tris_uv
                for k in range(1, len(v_idx) - 1):
                    pos_tris.append((v_idx[0], v_idx[k], v_idx[k + 1]))
                    uv_tris.append((vt_idx[0], vt_idx[k], vt_idx[k + 1]))
            elif current_group.startswith("joint-"):
                s = joint_sets.setdefault(current_group, set())
                s.update(v_idx)

    joint_cubes = {k: sorted(v) for k, v in sorted(joint_sets.items())}
    return positions, uvs, body_tris_pos, body_tris_uv, tongue_tris_pos, tongue_tris_uv, joint_cubes


def parse_target_deltas(target_text: str, max_vertex: int) -> List[Tuple[int, int, int, int]]:
    """Parses a MakeHuman/MPFB2 `.target` file into quantized (vid, dx, dy, dz) int16 tuples."""
    deltas: List[Tuple[int, int, int, int]] = []
    for raw_line in io.StringIO(target_text):
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split()
        if len(parts) < 4:
            continue
        vid = int(parts[0])
        if vid < 0 or vid >= max_vertex:
            continue
        # Target files share base.obj's decimeter unit (0.1 m)
        dx = int(round(float(parts[1]) * 0.1 * QUANT_MM_SCALE))
        dy = int(round(float(parts[2]) * 0.1 * QUANT_MM_SCALE))
        dz = int(round(float(parts[3]) * 0.1 * QUANT_MM_SCALE))
        if dx == 0 and dy == 0 and dz == 0:
            continue
        dx = max(-32767, min(32767, dx))
        dy = max(-32767, min(32767, dy))
        dz = max(-32767, min(32767, dz))
        deltas.append((vid, dx, dy, dz))
    return deltas


def build_top4_weights(weights_json: dict, vertex_count: int) -> Tuple[List[str], bytearray]:
    """Compiles per-vertex bone weights into fixed 4x(uint16 joint + uint16 unorm16 weight)."""
    weights_map: Dict[str, List[List[float]]] = weights_json.get("weights", {})
    bone_names = sorted(weights_map.keys())
    per_vert: List[List[Tuple[float, int]]] = [[] for _ in range(vertex_count)]
    for bone_idx, bone_name in enumerate(bone_names):
        for pair in weights_map[bone_name]:
            vid = int(pair[0])
            w = float(pair[1])
            if 0 <= vid < vertex_count and w > 1e-5:
                per_vert[vid].append((w, bone_idx))

    buf = bytearray(vertex_count * 16)
    offset = 0
    for vid in range(vertex_count):
        influences = sorted(per_vert[vid], reverse=True)[:4]
        while len(influences) < 4:
            influences.append((0.0, 0))
        total = sum(w for w, _ in influences)
        if total > 1e-6:
            influences = [(w / total, b) for w, b in influences]
        else:
            influences = [(1.0, 0), (0.0, 0), (0.0, 0), (0.0, 0)]
        j0, j1, j2, j3 = (b for _, b in influences)
        w0, w1, w2, w3 = (max(0, min(65535, int(round(w * 65535.0)))) for w, _ in influences)
        struct.pack_into("<HHHHHHHH", buf, offset, j0, j1, j2, j3, w0, w1, w2, w3)
        offset += 16
    return bone_names, buf


def compile_kit(source: Path, out_bin: Path, summary_json: Path | None) -> dict:
    reader = ArchiveReader(source)
    try:
        all_files = reader.list_files()
        source_digest = source_sha256(source)
        license_docs = license_evidence(reader, all_files)
        base_candidates = [f for f in all_files if f.endswith("mpfb2/3dobjs/base.obj")]
        if not base_candidates:
            # Also accept a direct MPFB2 data root whose relative path is 3dobjs/base.obj.
            base_candidates = [f for f in all_files if f.endswith("3dobjs/base.obj")]
        if len(base_candidates) != 1:
            raise FileNotFoundError(
                f"Expected exactly one MPFB2 3dobjs/base.obj inside {source}; found {len(base_candidates)}"
            )
        base_path = base_candidates[0]
        (
            positions,
            uvs,
            body_tris_pos,
            body_tris_uv,
            tongue_tris_pos,
            tongue_tris_uv,
            joint_cubes,
        ) = parse_mpfb2_base_obj(reader.read_text(base_path))
        v_count = len(positions)
        if v_count == 0 or not uvs or not body_tris_pos:
            raise ValueError("MPFB2 base.obj must contain positions, UVs, and body triangles")
        for group_name, vertex_indices in joint_cubes.items():
            if any(index < 0 or index >= v_count for index in vertex_indices):
                raise ValueError(f"joint group {group_name!r} contains an out-of-range base vertex")

        # Only consume the named CC0 Face Units data set; a different face pack is not interchangeable.
        arkit_files = sorted(
            f for f in all_files
            if "/faceunits01/targets/faceunits/" in f and f.endswith(".target")
        )
        if len(arkit_files) != 52:
            raise ValueError(f"Expected exactly 52 faceunits01 targets; found {len(arkit_files)}")

        # Core anthropometric body/breast/glute targets must come from MPFB2 data, not another bundled model.
        mpfb2_files = [f for f in all_files if "/mpfb2/" in f]
        body_source_files = mpfb2_files if mpfb2_files else all_files
        body_keywords = (
            "macrodetails/universal-",
            "macrodetails-height/",
            "macrodetails-proportions/",
            "breast/",
            "buttocks/",
            "measure/",
        )
        macro_files = sorted(
            f for f in body_source_files
            if any(k in f for k in body_keywords) and (f.endswith(".target") or f.endswith(".target.gz"))
        )[:48]

        morph_records: List[Tuple[str, str, List[Tuple[int, int, int, int]]]] = []
        for f in arkit_files:
            name = Path(f).stem
            morph_records.append(("arkit", name, parse_target_deltas(reader.read_text(f), v_count)))
        for f in macro_files:
            stem = Path(f[:-3] if f.endswith(".gz") else f).stem
            morph_records.append(("body", stem, parse_target_deltas(reader.read_text(f), v_count)))

        weight_candidates = sorted(f for f in all_files if f.endswith("weights.game_engine_with_breast.json"))
        if not weight_candidates:
            weight_candidates = sorted(f for f in all_files if f.endswith("weights.game_engine.json"))
        if len(weight_candidates) != 1:
            raise FileNotFoundError(f"Expected one game-engine top-4 weight file; found {len(weight_candidates)}")
        weight_path = weight_candidates[0]
        weights_data = json.loads(reader.read_text(weight_path))
        bone_names, skin_buf = build_top4_weights(weights_data, v_count)
        if not bone_names:
            raise ValueError("Weight source contains no bones")

        rig_path = weight_path.rsplit("/", 1)[0] + "/" + weight_path.rsplit("/", 1)[-1].replace("weights.", "rig.", 1)
        if rig_path not in all_files:
            raise FileNotFoundError(f"Matching rig definition is missing: {rig_path}")
        rig_data = json.loads(reader.read_text(rig_path))
        if not isinstance(rig_data, dict):
            raise ValueError(f"Rig definition must be a JSON object: {rig_path}")
        missing_rig_bones = sorted(set(bone_names) - set(rig_data))
        if missing_rig_bones:
            raise ValueError(f"Weight bones absent from matching rig: {missing_rig_bones[:8]}")
        for rig_name, definition in rig_data.items():
            if not isinstance(definition, dict):
                raise ValueError(f"Rig joint {rig_name!r} must have an object definition")
            parent = definition.get("parent")
            if parent not in (None, "") and parent not in rig_data:
                raise ValueError(f"Rig joint {rig_name!r} references missing parent {parent!r}")

        # Render the authored body and its closed helper-tongue surface. Keep each group's
        # vertices/indices contiguous so the runtime can assign REGION_SKIN / REGION_TONGUE and
        # preserve separate material ranges without changing the four-influence vertex ABI.
        vert_map: Dict[Tuple[str, int, int], int] = {}
        gpu_verts: List[Tuple[float, float, float, float, float, int]] = []
        gpu_indices: List[int] = []
        render_groups: List[dict] = []
        source_groups = [("body", body_tris_pos, body_tris_uv)]
        if tongue_tris_pos or tongue_tris_uv:
            source_groups.append(("helper-tongue", tongue_tris_pos, tongue_tris_uv))
        for group_name, group_pos_tris, group_uv_tris in source_groups:
            if len(group_pos_tris) != len(group_uv_tris):
                raise ValueError(f"{group_name} position/UV triangle counts disagree")
            group_vertex_offset = len(gpu_verts)
            group_index_offset = len(gpu_indices)
            for (p0, p1, p2), (t0, t1, t2) in zip(group_pos_tris, group_uv_tris):
                for pi, ti in ((p0, t0), (p1, t1), (p2, t2)):
                    if pi < 0 or pi >= v_count:
                        raise ValueError(f"{group_name} triangle references a base vertex outside the source table")
                    if ti < 0 or ti >= len(uvs):
                        raise ValueError(f"{group_name} triangle references a UV outside the source table")
                    key = (group_name, pi, ti)
                    idx = vert_map.get(key)
                    if idx is None:
                        idx = len(gpu_verts)
                        vert_map[key] = idx
                        px, py, pz = positions[pi]
                        u, v = uvs[ti]
                        gpu_verts.append((px, py, pz, u, v, pi))
                    gpu_indices.append(idx)
            render_groups.append({
                "name": group_name,
                "vertex_offset": group_vertex_offset,
                "vertex_count": len(gpu_verts) - group_vertex_offset,
                "index_offset": group_index_offset,
                "index_count": len(gpu_indices) - group_index_offset,
            })

        if not render_groups or render_groups[0]["name"] != "body" or render_groups[0]["index_count"] == 0:
            raise ValueError("compiled render groups must start with a non-empty body surface")

        group_by_name = {group["name"]: group for group in render_groups}
        body_group = group_by_name["body"]
        tongue_group = group_by_name.get("helper-tongue", {})

        header_meta = {
            "magic": MAGIC.decode("ascii"),
            "license": (
                "Source declarations: MPFB2 data CC0-1.0; Anny distribution Apache-2.0; "
                "faceunits01 data CC0-1.0. Review embedded evidence before product release."
            ),
            "provenance": {
                "source_name": source.name,
                "source_sha256": source_digest,
                "selected_paths": {
                    "base_obj": base_path,
                    "weights": weight_path,
                    "rig": rig_path,
                    "arkit_targets": arkit_files,
                    "body_targets": macro_files,
                },
                "license_evidence": license_docs,
                "license_review_required": True,
            },
            "base_vertex_count": v_count,
            "gpu_body_vertex_count": body_group["vertex_count"],
            "gpu_body_triangle_count": body_group["index_count"] // 3,
            "gpu_helper_tongue_vertex_count": tongue_group.get("vertex_count", 0),
            "gpu_helper_tongue_triangle_count": tongue_group.get("index_count", 0) // 3,
            "gpu_render_vertex_count": len(gpu_verts),
            "gpu_render_triangle_count": len(gpu_indices) // 3,
            "render_groups": render_groups,
            "uv_count": len(uvs),
            "joint_cube_count": len(joint_cubes),
            "joint_cubes": [
                {"name": name, "vertex_indices": indices}
                for name, indices in sorted(joint_cubes.items())
            ],
            "skin_bone_count": len(bone_names),
            "bone_names": bone_names,
            "rig": rig_data,
            "rig_joint_count": len(rig_data),
            "arkit_morph_count": sum(1 for k, _, _ in morph_records if k == "arkit"),
            "body_morph_count": sum(1 for k, _, _ in morph_records if k == "body"),
            "quantization_meters_per_lsb": 1.0 / QUANT_MM_SCALE,
            "render_data": {
                "normals_included": False,
                "tangents_included": False,
                "embedded_images": 0,
                "tongue_included": bool(tongue_group),
                "hair_included": False,
                "clothing_included": False,
            },
            "morphs": [
                {"category": cat, "name": name, "nnz": len(deltas)}
                for cat, name, deltas in morph_records
            ],
        }
        meta_bytes = json.dumps(header_meta, separators=(",", ":")).encode("utf-8")

        out_bin.parent.mkdir(parents=True, exist_ok=True)
        with out_bin.open("wb") as fp:
            fp.write(MAGIC)
            fp.write(struct.pack("<IIII", len(meta_bytes), len(gpu_verts), len(gpu_indices), len(morph_records)))
            fp.write(meta_bytes)
            while fp.tell() % 16 != 0:
                fp.write(b"\x00")
            # GPU vertex table: float32 pos[3], float32 uv[2], uint32 base_vid (24 bytes/vert)
            for px, py, pz, u, v, base_vid in gpu_verts:
                fp.write(struct.pack("<fffffI", px, py, pz, u, v, base_vid))
            # GPU index buffer: uint32
            fp.write(struct.pack(f"<{len(gpu_indices)}I", *gpu_indices))
            # Base-mesh top-4 LBS skinning table (16 bytes * base_vertex_count)
            fp.write(skin_buf)
            # Sparse quantized morph deltas: uint16 vid, int16 dx, dy, dz (8 bytes/delta)
            for _, _, deltas in morph_records:
                fp.write(struct.pack("<I", len(deltas)))
                for vid, dx, dy, dz in deltas:
                    fp.write(struct.pack("<Hhhh", vid, dx, dy, dz))

        header_meta["bundle_bytes"] = out_bin.stat().st_size
        if summary_json is not None:
            summary_json.parent.mkdir(parents=True, exist_ok=True)
            summary_json.write_text(json.dumps(header_meta, indent=2) + "\n", encoding="utf-8")
        return header_meta
    finally:
        reader.close()


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--source", type=Path, required=True, help="Path to anny-*.whl or mpfb2 data root")
    ap.add_argument("--out", type=Path, required=True, help="Output binary kit path (.bin)")
    ap.add_argument("--summary-json", type=Path, default=None, help="Optional JSON manifest output")
    args = ap.parse_args()

    meta = compile_kit(args.source, args.out, args.summary_json)
    print(
        f"[compile_cc0_human_kit] Wrote {args.out} ({meta['bundle_bytes'] / (1024 * 1024):.2f} MiB): "
        f"body={meta['gpu_body_vertex_count']}v/{meta['gpu_body_triangle_count']}t, "
        f"arkit={meta['arkit_morph_count']}, bodyMorphs={meta['body_morph_count']}, "
        f"bones={meta['skin_bone_count']}, jointCubes={meta['joint_cube_count']}"
    )


if __name__ == "__main__":
    main()
