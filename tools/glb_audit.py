#!/usr/bin/env python3
"""Static GLB 2.0 audit for AvatarForge avatar-import and photoreal-readiness checks.

Stdlib only. This is a structural/asset-quality instrument, not a renderer or a substitute for
checking the avatar on the target phone. In particular, GLB accessors are not required to use the
engine's C++ interleaved af_vertex layout: --stride compares the source attribute payload with the
runtime reference layout and reports the distinction explicitly.
"""
from __future__ import annotations

import argparse
import base64
import json
import math
import os
import re
import struct
import sys
from dataclasses import asdict, dataclass, field
from pathlib import Path
from typing import Any, Dict, Iterable, Iterator, List, Optional, Sequence, Tuple

GLB_MAGIC = b"glTF"
JSON_CHUNK = 0x4E4F534A
BIN_CHUNK = 0x004E4942
_COMPONENTS = {
    5120: ("b", 1, True),
    5121: ("B", 1, False),
    5122: ("h", 2, True),
    5123: ("H", 2, False),
    5125: ("I", 4, False),
    5126: ("f", 4, True),
}
_TYPE_WIDTHS = {
    "SCALAR": 1,
    "VEC2": 2,
    "VEC3": 3,
    "VEC4": 4,
    "MAT2": 4,
    "MAT3": 9,
    "MAT4": 16,
}
_RUNTIME_ATTRIBUTES = (
    "POSITION", "NORMAL", "TANGENT", "TEXCOORD_0", "COLOR_0", "JOINTS_0", "WEIGHTS_0"
)


class GlbAuditError(Exception):
    """Input cannot be read as a GLB 2.0 document."""


@dataclass
class AuditOptions:
    stride: int = 88
    max_influences: int = 4
    min_hand_joints: int = 20
    min_face_joints: int = 5
    min_morph_targets: int = 52
    min_images: int = 3
    max_triangles: int = 150_000
    weight_tolerance: float = 0.01


@dataclass
class AuditCheck:
    id: str
    title: str
    status: str
    summary: str
    evidence: List[str] = field(default_factory=list)
    recommendation: str = ""


@dataclass
class AuditReport:
    path: str
    file_bytes: int
    overall: str
    metrics: Dict[str, Any]
    checks: List[AuditCheck]
    errors: List[str] = field(default_factory=list)

    def check(self, check_id: str) -> AuditCheck:
        for item in self.checks:
            if item.id == check_id:
                return item
        raise KeyError(check_id)

    @property
    def exit_code(self) -> int:
        if any(item.status == "FAIL" for item in self.checks):
            return 1
        if self.errors:
            return 2
        return 0

    def to_dict(self) -> Dict[str, Any]:
        return {
            "schema": "avatarforge.glb-audit.v1",
            "path": self.path,
            "fileBytes": self.file_bytes,
            "overall": self.overall,
            "metrics": self.metrics,
            "checks": [asdict(item) for item in self.checks],
            "errors": list(self.errors),
            "limitations": [
                "This is a static file audit; it does not prove visual quality, renderer behavior, or device performance.",
                "The 88-byte af_vertex value is a runtime C++ upload layout. GLB accessors may be stored separately or packed differently.",
                "Bone-name counts are heuristics; facial morphs may replace facial bones, and naming varies by authoring tool.",
                "External network resources are never fetched. Only embedded data and local files beside the GLB are inspected.",
            ],
        }

    def markdown(self) -> str:
        warnings = sum(item.status == "WARN" for item in self.checks)
        failures = sum(item.status == "FAIL" for item in self.checks)
        lines = [
            "# Static GLB audit",
            "",
            f"- **File:** `{self.path}`",
            f"- **Size:** {self.file_bytes:,} bytes",
            f"- **Result:** **{self.overall}** ({failures} FAIL, {warnings} WARN)",
            "- **Scope:** static GLB inspection only; no rendering, phone, thermal, or frame-rate claim.",
            "",
        ]
        if self.metrics:
            lines.extend(["## Measured summary", "", "| Metric | Value |", "|---|---:|"])
            for key, value in self.metrics.items():
                if isinstance(value, (dict, list)):
                    value = json.dumps(value, sort_keys=True, ensure_ascii=False)
                lines.append(f"| `{_md(key)}` | {_md(str(value))} |")
            lines.append("")
        lines.extend(["## Checks", "", "| ID | Check | Status | Result |", "|---|---|---|---|"])
        for item in self.checks:
            evidence = "<br>".join(_md(part) for part in item.evidence)
            result = _md(item.summary)
            if evidence:
                result += "<br>" + evidence
            if item.recommendation and item.status != "PASS":
                result += "<br>**Next:** " + _md(item.recommendation)
            lines.append(f"| {item.id} | {_md(item.title)} | **{item.status}** | {result} |")
        lines.extend([
            "",
            "## Interpretation notes",
            "",
            "- A warning is a readiness gap or a compatibility/performance concern, not proof that the GLB is invalid.",
            "- The runtime layout comparison reports the bytes represented by the audited GLB attributes per vertex. It does **not** require an exporter to interleave data into an 88-byte GLB record.",
            "- Hand/face bone census and morph-target counts are coarse indicators, not a likeness or deformation-quality score.",
            "- A passing static audit does not establish photoreal appearance; authored anatomy, suitable texture content, renderer output, and target-device evidence still require separate review.",
            "",
        ])
        return "\n".join(lines)


def _md(value: str) -> str:
    return value.replace("|", "\\|").replace("\n", " ")


class GlbDocument:
    def __init__(self, path: Path, raw: bytes, root: Dict[str, Any], chunks: List[Tuple[int, int, int]]):
        self.path = path
        self.raw = raw
        self.root = root
        self.chunks = chunks  # (type, payload start, payload length)
        self.base_dir = path.resolve().parent
        self.buffers: List[Optional[bytes]] = []
        self.resource_errors: List[str] = []
        self._load_buffers()

    @classmethod
    def open(cls, path: Path) -> "GlbDocument":
        try:
            raw = path.read_bytes()
        except OSError as exc:
            raise GlbAuditError(f"cannot read input: {exc}") from exc
        if len(raw) < 20:
            raise GlbAuditError(f"file is too short for a GLB header and JSON chunk ({len(raw)} bytes)")
        magic, version, declared_length = struct.unpack_from("<4sII", raw, 0)
        if magic != GLB_MAGIC:
            raise GlbAuditError("header magic is not 'glTF'")
        if version != 2:
            raise GlbAuditError(f"unsupported GLB version {version}; expected 2")
        if declared_length != len(raw):
            raise GlbAuditError(f"declared file length {declared_length} does not match actual length {len(raw)}")

        chunks: List[Tuple[int, int, int]] = []
        offset = 12
        while offset < declared_length:
            if offset + 8 > declared_length:
                raise GlbAuditError(f"truncated chunk header at byte {offset}")
            chunk_length, chunk_type = struct.unpack_from("<II", raw, offset)
            payload_start = offset + 8
            payload_end = payload_start + chunk_length
            if chunk_length % 4:
                raise GlbAuditError(f"chunk at byte {offset} has non-4-byte-aligned length {chunk_length}")
            if payload_end > declared_length:
                raise GlbAuditError(f"chunk at byte {offset} extends beyond the declared file length")
            chunks.append((chunk_type, payload_start, chunk_length))
            offset = payload_end
        if offset != declared_length:
            raise GlbAuditError("chunk sequence does not end at the declared file length")
        if not chunks or chunks[0][0] != JSON_CHUNK:
            raise GlbAuditError("the first GLB chunk is not JSON")
        if sum(1 for chunk in chunks if chunk[0] == JSON_CHUNK) != 1:
            raise GlbAuditError("GLB must contain exactly one JSON chunk")
        if sum(1 for chunk in chunks if chunk[0] == BIN_CHUNK) > 1:
            raise GlbAuditError("GLB contains more than one BIN chunk")
        _, json_start, json_length = chunks[0]
        json_bytes = raw[json_start:json_start + json_length].rstrip(b"\x00 \t\r\n")
        try:
            root = json.loads(json_bytes.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError) as exc:
            raise GlbAuditError(f"JSON chunk is invalid: {exc}") from exc
        if not isinstance(root, dict):
            raise GlbAuditError("JSON root must be an object")
        return cls(path, raw, root, chunks)

    def _safe_local_file(self, uri: str) -> Optional[Path]:
        if uri.startswith(("http://", "https://", "//")):
            self.resource_errors.append(f"network resource not fetched: {uri}")
            return None
        candidate = (self.base_dir / uri).resolve()
        try:
            candidate.relative_to(self.base_dir)
        except ValueError:
            self.resource_errors.append(f"resource path escapes the GLB directory and was not opened: {uri}")
            return None
        return candidate if candidate.is_file() else None

    def _decode_uri(self, uri: str) -> Optional[bytes]:
        if uri.startswith("data:"):
            try:
                metadata, payload = uri.split(",", 1)
                if ";base64" in metadata:
                    return base64.b64decode(payload, validate=True)
                from urllib.parse import unquote_to_bytes
                return unquote_to_bytes(payload)
            except Exception as exc:  # malformed untrusted data URI
                self.resource_errors.append(f"invalid data URI: {exc}")
                return None
        local = self._safe_local_file(uri)
        if local is None:
            self.resource_errors.append(f"local resource unavailable: {uri}")
            return None
        try:
            return local.read_bytes()
        except OSError as exc:
            self.resource_errors.append(f"cannot read local resource {uri}: {exc}")
            return None

    def _load_buffers(self) -> None:
        bin_chunks = [self.raw[start:start + length] for kind, start, length in self.chunks if kind == BIN_CHUNK]
        json_buffers = self.root.get("buffers", [])
        if not isinstance(json_buffers, list):
            json_buffers = []
        for index, item in enumerate(json_buffers):
            if not isinstance(item, dict):
                self.buffers.append(None)
                self.resource_errors.append(f"buffer {index} descriptor is not an object")
                continue
            uri = item.get("uri")
            if isinstance(uri, str):
                data = self._decode_uri(uri)
            elif index == 0 and bin_chunks:
                data = bin_chunks[0]
            else:
                data = None
                self.resource_errors.append(f"buffer {index} has no resolvable URI or GLB BIN chunk")
            declared = item.get("byteLength")
            if data is not None and isinstance(declared, int) and (len(data) < declared or len(data) > declared + 3):
                self.resource_errors.append(
                    f"buffer {index} byteLength {declared} disagrees with resolved data length {len(data)}"
                )
                if len(data) < declared:
                    data = None
            self.buffers.append(data)

    def view_data(self, view_index: int) -> Optional[Tuple[bytes, int, int]]:
        views = self.root.get("bufferViews", [])
        if not isinstance(views, list) or not (0 <= view_index < len(views)):
            return None
        view = views[view_index]
        if not isinstance(view, dict):
            return None
        buffer_index = view.get("buffer", 0)
        offset = view.get("byteOffset", 0)
        length = view.get("byteLength")
        if not _is_int(buffer_index) or not (0 <= buffer_index < len(self.buffers)):
            return None
        data = self.buffers[buffer_index]
        if data is None or not _is_int(offset) or not _is_int(length):
            return None
        if offset < 0 or length < 0 or offset + length > len(data):
            return None
        return data, offset, length

    def accessor_meta(self, accessor_index: int) -> Optional[Tuple[Dict[str, Any], str, int, int, int, int]]:
        accessors = self.root.get("accessors", [])
        if not isinstance(accessors, list) or not (0 <= accessor_index < len(accessors)):
            return None
        accessor = accessors[accessor_index]
        if not isinstance(accessor, dict):
            return None
        component_type = accessor.get("componentType")
        shape = accessor.get("type")
        count = accessor.get("count")
        if not _is_int(component_type) or component_type not in _COMPONENTS or not isinstance(shape, str) or shape not in _TYPE_WIDTHS or not _is_int(count) or count < 0:
            return None
        fmt, component_bytes, _ = _COMPONENTS[component_type]
        width = _TYPE_WIDTHS[shape]
        return accessor, fmt, component_bytes, width, count, component_type

    def iter_accessor(self, accessor_index: int) -> Iterator[Tuple[float, ...]]:
        """Decode numeric accessor values, including legal sparse accessors; raises on unavailable data."""
        meta = self.accessor_meta(accessor_index)
        if meta is None:
            raise ValueError(f"accessor {accessor_index} descriptor is invalid")
        accessor, fmt, component_bytes, width, count, component_type = meta
        element_bytes = component_bytes * width
        base_view_index = accessor.get("bufferView")
        base_data: Optional[bytes] = None
        base_start = 0
        base_stride = element_bytes
        if base_view_index is not None:
            if not _is_int(base_view_index):
                raise ValueError(f"accessor {accessor_index} bufferView index is invalid")
            resolved = self.view_data(base_view_index)
            if resolved is None:
                raise ValueError(f"accessor {accessor_index} bufferView data is unavailable")
            base_data, base_start, _ = resolved
            view = self.root["bufferViews"][base_view_index]
            accessor_offset = accessor.get("byteOffset", 0)
            if not _is_int(accessor_offset) or accessor_offset < 0:
                raise ValueError(f"accessor {accessor_index} has an invalid byteOffset")
            base_start += accessor_offset
            base_stride = view.get("byteStride", element_bytes)
            if not _is_int(base_stride) or base_stride < element_bytes:
                raise ValueError(f"accessor {accessor_index} has an invalid byteStride")
        is_normalized = accessor.get("normalized", False) is True and component_type != 5126
        signed_component = _COMPONENTS[component_type][2]
        bits = component_bytes * 8
        def decoded(values: Sequence[float]) -> Tuple[float, ...]:
            if not is_normalized:
                return tuple(values)
            if signed_component:
                maximum = float((1 << (bits - 1)) - 1)
                return tuple(max(-1.0, float(value) / maximum) for value in values)
            maximum = float((1 << bits) - 1)
            return tuple(float(value) / maximum for value in values)

        sparse_values: Dict[int, Tuple[float, ...]] = {}
        sparse = accessor.get("sparse")
        if isinstance(sparse, dict):
            sparse_count = sparse.get("count", 0)
            indices = sparse.get("indices", {})
            values = sparse.get("values", {})
            if not _is_int(sparse_count) or sparse_count < 0 or sparse_count > count or not isinstance(indices, dict) or not isinstance(values, dict):
                raise ValueError(f"accessor {accessor_index} sparse descriptor is invalid")
            sparse_index_view = indices.get("bufferView", -1)
            sparse_value_view = values.get("bufferView", -1)
            index_view = self.view_data(sparse_index_view) if _is_int(sparse_index_view) else None
            value_view = self.view_data(sparse_value_view) if _is_int(sparse_value_view) else None
            index_type = indices.get("componentType")
            if index_view is None or value_view is None or not _is_int(index_type) or index_type not in (5121, 5123, 5125):
                raise ValueError(f"accessor {accessor_index} sparse buffers are unavailable or invalid")
            index_fmt, index_bytes, _ = _COMPONENTS[index_type]
            index_data, index_start, index_len = index_view
            value_data, value_start, value_len = value_view
            index_offset = indices.get("byteOffset", 0)
            value_offset = values.get("byteOffset", 0)
            if not _is_int(index_offset) or not _is_int(value_offset) or index_offset < 0 or value_offset < 0:
                raise ValueError(f"accessor {accessor_index} sparse byteOffset is invalid")
            index_start += index_offset
            value_start += value_offset
            if index_start + sparse_count * index_bytes > index_view[1] + index_view[2] or \
                    value_start + sparse_count * element_bytes > value_view[1] + value_view[2]:
                raise ValueError(f"accessor {accessor_index} sparse data exceeds its bufferView")
            previous = -1
            for sparse_i in range(sparse_count):
                target_index = struct.unpack_from("<" + index_fmt, index_data, index_start + sparse_i * index_bytes)[0]
                if target_index <= previous or target_index >= count:
                    raise ValueError(f"accessor {accessor_index} sparse indices are unordered or out of range")
                values_tuple = struct.unpack_from("<" + fmt * width, value_data, value_start + sparse_i * element_bytes)
                sparse_values[target_index] = decoded(values_tuple)
                previous = target_index
        for element_index in range(count):
            if element_index in sparse_values:
                yield sparse_values[element_index]
            elif base_data is None:
                yield tuple(0.0 for _ in range(width))
            else:
                offset = base_start + element_index * base_stride
                yield decoded(struct.unpack_from("<" + fmt * width, base_data, offset))


def _list(root: Dict[str, Any], key: str) -> List[Any]:
    value = root.get(key, [])
    return value if isinstance(value, list) else []


def _is_int(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def _status(fail: bool = False, warn: bool = False) -> str:
    return "FAIL" if fail else "WARN" if warn else "PASS"


def _accessor_bytes(doc: GlbDocument, index: Any) -> int:
    if not _is_int(index):
        return 0
    meta = doc.accessor_meta(index)
    return meta[2] * meta[3] if meta else 0


def _texture_source(texture: Dict[str, Any]) -> Optional[int]:
    if _is_int(texture.get("source")):
        return texture["source"]
    extensions = texture.get("extensions", {})
    if isinstance(extensions, dict):
        for name in ("KHR_texture_basisu", "EXT_texture_webp"):
            source = extensions.get(name, {}).get("source") if isinstance(extensions.get(name), dict) else None
            if _is_int(source):
                return source
    return None


def _image_dimensions(data: Optional[bytes]) -> Optional[Tuple[int, int, str]]:
    if not data:
        return None
    if data.startswith(b"\x89PNG\r\n\x1a\n") and len(data) >= 24:
        width, height = struct.unpack_from(">II", data, 16)
        return width, height, "PNG"
    if data.startswith(b"\xabKTX 20\xbb\r\n\x1a\n") and len(data) >= 28:
        width, height = struct.unpack_from("<II", data, 20)
        return width, height, "KTX2"
    if data.startswith(b"RIFF") and len(data) >= 30 and data[8:12] == b"WEBP":
        kind = data[12:16]
        if kind == b"VP8X":
            width = 1 + int.from_bytes(data[24:27], "little")
            height = 1 + int.from_bytes(data[27:30], "little")
            return width, height, "WebP"
        if kind == b"VP8L" and len(data) >= 25 and data[20] == 0x2F:
            b1, b2, b3, b4 = data[21:25]
            width = 1 + b1 + ((b2 & 0x3F) << 8)
            height = 1 + (b2 >> 6) + (b3 << 2) + ((b4 & 0x0F) << 10)
            return width, height, "WebP"
        return None
    if data.startswith(b"\xff\xd8"):
        offset = 2
        sof = {0xC0, 0xC1, 0xC2, 0xC3, 0xC5, 0xC6, 0xC7, 0xC9, 0xCA, 0xCB, 0xCD, 0xCE, 0xCF}
        while offset + 4 <= len(data):
            if data[offset] != 0xFF:
                offset += 1
                continue
            while offset < len(data) and data[offset] == 0xFF:
                offset += 1
            if offset >= len(data):
                break
            marker = data[offset]
            offset += 1
            if marker in (0xD8, 0xD9) or 0xD0 <= marker <= 0xD7:
                continue
            if offset + 2 > len(data):
                break
            length = int.from_bytes(data[offset:offset + 2], "big")
            if length < 2 or offset + length > len(data):
                break
            if marker in sof and length >= 7:
                height, width = struct.unpack_from(">HH", data, offset + 3)
                return width, height, "JPEG"
            offset += length
    return None


def _read_image(doc: GlbDocument, image: Dict[str, Any]) -> Optional[bytes]:
    view_index = image.get("bufferView")
    if _is_int(view_index):
        resolved = doc.view_data(view_index)
        if resolved is None:
            return None
        data, start, length = resolved
        return data[start:start + length]
    uri = image.get("uri")
    if isinstance(uri, str):
        return doc._decode_uri(uri)
    return None


def _target_count(mesh: Dict[str, Any]) -> int:
    primitives = mesh.get("primitives", [])
    if not isinstance(primitives, list):
        return 0
    return max((len(p.get("targets", [])) for p in primitives if isinstance(p, dict) and isinstance(p.get("targets", []), list)), default=0)


def _bone_census(doc: GlbDocument) -> Tuple[List[str], List[str], List[str]]:
    nodes = _list(doc.root, "nodes")
    skins = _list(doc.root, "skins")
    joint_indices = set()
    for skin in skins:
        if isinstance(skin, dict):
            joint_indices.update(index for index in skin.get("joints", []) if _is_int(index))
    all_names = [str(nodes[i].get("name", "")) for i in sorted(joint_indices) if 0 <= i < len(nodes) and isinstance(nodes[i], dict)]
    lower_names = [(name, re.sub(r"[^a-z0-9]+", "", name.lower())) for name in all_names]
    hand_words = ("hand", "thumb", "index", "middle", "ring", "pinky", "pinkie", "little", "metacarp")
    face_words = ("jaw", "face", "eye", "brow", "lid", "lip", "mouth", "nose", "cheek", "tongue", "teeth")
    hand = [name for name, low in lower_names if any(word in low for word in hand_words)]
    face = [name for name, low in lower_names if any(word in low for word in face_words)]
    return all_names, hand, face


def audit_glb(path: Path, options: Optional[AuditOptions] = None) -> AuditReport:
    options = options or AuditOptions()
    doc = GlbDocument.open(path)
    root = doc.root
    checks: List[AuditCheck] = []
    metrics: Dict[str, Any] = {}

    def add(check_id: str, title: str, status: str, summary: str,
            evidence: Optional[Iterable[str]] = None, recommendation: str = "") -> None:
        checks.append(AuditCheck(check_id, title, status, summary, list(evidence or []), recommendation))

    # C01: GLB container and the JSON/BIN chunk envelope.
    unknown_chunks = [f"0x{kind:08x}" for kind, _, _ in doc.chunks[1:] if kind not in (JSON_CHUNK, BIN_CHUNK)]
    add("C01", "GLB container", "PASS",
        f"Valid GLB 2.0 header and {len(doc.chunks)} aligned chunk(s); JSON parses.",
        [f"bytes={len(doc.raw)}", f"BIN chunks={sum(1 for kind, _, _ in doc.chunks if kind == BIN_CHUNK)}"] +
        (["unrecognized optional chunks: " + ", ".join(unknown_chunks)] if unknown_chunks else []))

    # C02: structure, local resource resolution, graph references and extension compatibility.
    structural_errors: List[str] = []
    for array_name in ("buffers", "bufferViews", "accessors", "meshes", "nodes", "skins", "scenes", "animations", "materials", "textures", "images"):
        if array_name in root and not isinstance(root.get(array_name), list):
            structural_errors.append(f"top-level {array_name} must be an array")
    asset = root.get("asset", {})
    if not isinstance(asset, dict) or asset.get("version") != "2.0":
        structural_errors.append("asset.version is missing or is not 2.0")
    used = set(x for x in _list(root, "extensionsUsed") if isinstance(x, str))
    required = set(x for x in _list(root, "extensionsRequired") if isinstance(x, str))
    if not required.issubset(used):
        structural_errors.append("extensionsRequired contains entries absent from extensionsUsed")
    for index, view in enumerate(_list(root, "bufferViews")):
        if not isinstance(view, dict):
            structural_errors.append(f"bufferView {index} is not an object")
            continue
        bi, offset, length = view.get("buffer", 0), view.get("byteOffset", 0), view.get("byteLength")
        if not _is_int(bi) or not 0 <= bi < len(doc.buffers) or not _is_int(offset) or not _is_int(length) or offset < 0 or length < 0:
            structural_errors.append(f"bufferView {index} has invalid buffer/range fields")
        elif doc.buffers[bi] is not None and offset + length > len(doc.buffers[bi]):
            structural_errors.append(f"bufferView {index} exceeds its resolved buffer")
    for index, accessor in enumerate(_list(root, "accessors")):
        if not isinstance(accessor, dict) or doc.accessor_meta(index) is None:
            structural_errors.append(f"accessor {index} has an invalid type, count, or componentType")
            continue
        view_index = accessor.get("bufferView")
        if view_index is not None and (not _is_int(view_index) or not 0 <= view_index < len(_list(root, "bufferViews"))):
            structural_errors.append(f"accessor {index} references a missing bufferView")
        if "normalized" in accessor and not isinstance(accessor.get("normalized"), bool):
            structural_errors.append(f"accessor {index} normalized flag must be boolean")
        if view_index is not None and _is_int(view_index) and 0 <= view_index < len(_list(root, "bufferViews")):
            view = _list(root, "bufferViews")[view_index]
            meta = doc.accessor_meta(index)
            if isinstance(view, dict) and meta:
                stride = view.get("byteStride", meta[2] * meta[3])
                start = accessor.get("byteOffset", 0)
                view_length = view.get("byteLength")
                if not _is_int(stride) or not _is_int(start) or start < 0 or stride < meta[2] * meta[3] or not _is_int(view_length):
                    structural_errors.append(f"accessor {index} has invalid byteOffset/byteStride/bufferView length")
                elif meta[4] and start + (meta[4] - 1) * stride + meta[2] * meta[3] > view_length:
                    structural_errors.append(f"accessor {index} exceeds its bufferView")
        sparse = accessor.get("sparse")
        if sparse is not None:
            if not isinstance(sparse, dict):
                structural_errors.append(f"accessor {index} sparse descriptor is not an object")
            else:
                sparse_count = sparse.get("count")
                indices = sparse.get("indices", {})
                values = sparse.get("values", {})
                if not _is_int(sparse_count) or not 0 <= sparse_count <= doc.accessor_meta(index)[4] or not isinstance(indices, dict) or not isinstance(values, dict):
                    structural_errors.append(f"accessor {index} sparse count/indices/values are invalid")
                else:
                    index_view = indices.get("bufferView")
                    value_view = values.get("bufferView")
                    index_type = indices.get("componentType")
                    if not _is_int(index_view) or not 0 <= index_view < len(_list(root, "bufferViews")) or \
                            not _is_int(value_view) or not 0 <= value_view < len(_list(root, "bufferViews")) or \
                            not _is_int(index_type) or index_type not in (5121, 5123, 5125):
                        structural_errors.append(f"accessor {index} sparse buffer references or index type are invalid")
                    else:
                        index_data = doc.view_data(index_view)
                        value_data = doc.view_data(value_view)
                        index_offset = indices.get("byteOffset", 0)
                        value_offset = values.get("byteOffset", 0)
                        index_fmt, index_bytes, _ = _COMPONENTS[index_type]
                        value_bytes = doc.accessor_meta(index)[2] * doc.accessor_meta(index)[3]
                        if index_data is None or value_data is None or not _is_int(index_offset) or not _is_int(value_offset) or index_offset < 0 or value_offset < 0:
                            structural_errors.append(f"accessor {index} sparse buffers/offsets are unavailable")
                        elif index_offset + sparse_count * index_bytes > index_data[2] or value_offset + sparse_count * value_bytes > value_data[2]:
                            structural_errors.append(f"accessor {index} sparse data exceeds its bufferViews")
                        else:
                            previous_sparse_index = -1
                            for sparse_i in range(sparse_count):
                                sparse_target = struct.unpack_from(
                                    "<" + index_fmt, index_data[0], index_data[1] + index_offset + sparse_i * index_bytes
                                )[0]
                                if sparse_target <= previous_sparse_index or sparse_target >= doc.accessor_meta(index)[4]:
                                    structural_errors.append(f"accessor {index} sparse indices are unordered or out of range")
                                    break
                                previous_sparse_index = sparse_target

    nodes = _list(root, "nodes")
    for index, node in enumerate(nodes):
        if not isinstance(node, dict):
            structural_errors.append(f"node {index} is not an object")
            continue
        for key, target_count in (("mesh", len(_list(root, "meshes"))), ("skin", len(_list(root, "skins"))), ("camera", len(_list(root, "cameras")))):
            value = node.get(key)
            if value is not None and (not _is_int(value) or not 0 <= value < target_count):
                structural_errors.append(f"node {index} references invalid {key} {value}")
        for child in node.get("children", []) if isinstance(node.get("children", []), list) else []:
            if not _is_int(child) or not 0 <= child < len(nodes):
                structural_errors.append(f"node {index} references invalid child {child}")
    # Detect node cycles without recursive traversal (hostile files can have deep graphs).
    graph = [node.get("children", []) if isinstance(node, dict) and isinstance(node.get("children", []), list) else [] for node in nodes]
    color = [0] * len(graph)
    cycle = False
    for start_node in range(len(graph)):
        if color[start_node] != 0:
            continue
        stack = [(start_node, 0)]
        color[start_node] = 1
        while stack:
            current, child_position = stack[-1]
            children = graph[current]
            if child_position >= len(children):
                color[current] = 2
                stack.pop()
                continue
            child = children[child_position]
            stack[-1] = (current, child_position + 1)
            if not _is_int(child) or not 0 <= child < len(graph):
                continue
            if color[child] == 1:
                cycle = True
            elif color[child] == 0:
                color[child] = 1
                stack.append((child, 0))
    if cycle:
        structural_errors.append("node graph contains a cycle")

    mesh_list = _list(root, "meshes")
    texture_count = len(_list(root, "textures"))
    material_count = len(_list(root, "materials"))
    accessor_count = len(_list(root, "accessors"))
    for mesh_index, mesh in enumerate(mesh_list):
        if not isinstance(mesh, dict):
            structural_errors.append(f"mesh {mesh_index} is not an object")
            continue
        for prim_index, primitive in enumerate(_list(mesh, "primitives")):
            if not isinstance(primitive, dict):
                structural_errors.append(f"mesh {mesh_index} primitive {prim_index} is not an object")
                continue
            attrs = primitive.get("attributes", {})
            if not isinstance(attrs, dict):
                structural_errors.append(f"mesh {mesh_index} primitive {prim_index} attributes are not an object")
                attrs = {}
            for semantic, acc in attrs.items():
                if not _is_int(acc) or not 0 <= acc < accessor_count:
                    structural_errors.append(f"mesh {mesh_index} primitive {prim_index} {semantic} references invalid accessor {acc}")
            index_acc = primitive.get("indices")
            if index_acc is not None and (not _is_int(index_acc) or not 0 <= index_acc < accessor_count):
                structural_errors.append(f"mesh {mesh_index} primitive {prim_index} references invalid indices accessor")
            elif _is_int(index_acc):
                index_meta = doc.accessor_meta(index_acc)
                if not index_meta or index_meta[3] != 1 or index_meta[5] not in (5121, 5123, 5125):
                    structural_errors.append(f"mesh {mesh_index} primitive {prim_index} indices must be unsigned SCALAR data")
            for semantic, acc_index in attrs.items():
                if not _is_int(acc_index):
                    continue
                attr_meta = doc.accessor_meta(acc_index)
                if not attr_meta:
                    continue
                if re.fullmatch(r"JOINTS_\d+", semantic):
                    if attr_meta[3] != 4 or attr_meta[5] not in (5121, 5123):
                        structural_errors.append(f"mesh {mesh_index} primitive {prim_index} {semantic} must be unsigned VEC4")
                    if _list(root, "accessors")[acc_index].get("normalized", False):
                        structural_errors.append(f"mesh {mesh_index} primitive {prim_index} {semantic} must not be normalized")
                if re.fullmatch(r"WEIGHTS_\d+", semantic):
                    normalized = _list(root, "accessors")[acc_index].get("normalized", False)
                    if attr_meta[3] != 4 or not (attr_meta[5] == 5126 or (attr_meta[5] in (5121, 5123) and normalized is True)):
                        structural_errors.append(f"mesh {mesh_index} primitive {prim_index} {semantic} must be FLOAT VEC4 or normalized unsigned VEC4")
            material_index = primitive.get("material")
            if material_index is not None and (not _is_int(material_index) or not 0 <= material_index < material_count):
                structural_errors.append(f"mesh {mesh_index} primitive {prim_index} references invalid material")
            for target_index, target in enumerate(_list(primitive, "targets")):
                if not isinstance(target, dict):
                    structural_errors.append(f"mesh {mesh_index} target {target_index} is not an object")
                    continue
                for semantic, acc in target.items():
                    if not _is_int(acc) or not 0 <= acc < accessor_count:
                        structural_errors.append(f"mesh {mesh_index} morph target {target_index} references invalid {semantic} accessor")
    for skin_index, skin in enumerate(_list(root, "skins")):
        if not isinstance(skin, dict):
            structural_errors.append(f"skin {skin_index} is not an object")
            continue
        joints = skin.get("joints", [])
        if not isinstance(joints, list) or not joints:
            structural_errors.append(f"skin {skin_index} has no joints")
        else:
            for joint in joints:
                if not _is_int(joint) or not 0 <= joint < len(nodes):
                    structural_errors.append(f"skin {skin_index} references invalid joint node {joint}")
        ibm = skin.get("inverseBindMatrices")
        if ibm is not None and (not _is_int(ibm) or not 0 <= ibm < accessor_count):
            structural_errors.append(f"skin {skin_index} references invalid inverseBindMatrices accessor")
    for scene_index, scene in enumerate(_list(root, "scenes")):
        if not isinstance(scene, dict):
            structural_errors.append(f"scene {scene_index} is not an object")
            continue
        for node_index in scene.get("nodes", []) if isinstance(scene.get("nodes", []), list) else []:
            if not _is_int(node_index) or not 0 <= node_index < len(nodes):
                structural_errors.append(f"scene {scene_index} references invalid root node {node_index}")
    for mat_index, material in enumerate(_list(root, "materials")):
        if not isinstance(material, dict):
            structural_errors.append(f"material {mat_index} is not an object")
            continue
        pbr = material.get("pbrMetallicRoughness", {})
        texture_infos: List[Any] = []
        if isinstance(pbr, dict):
            texture_infos.extend([pbr.get("baseColorTexture"), pbr.get("metallicRoughnessTexture")])
        texture_infos.extend([material.get("normalTexture"), material.get("occlusionTexture"), material.get("emissiveTexture")])
        for info in texture_infos:
            if isinstance(info, dict):
                index = info.get("index")
                if not _is_int(index) or not 0 <= index < texture_count:
                    structural_errors.append(f"material {mat_index} references invalid texture {index}")
    for texture_index, texture in enumerate(_list(root, "textures")):
        if isinstance(texture, dict):
            image_index = _texture_source(texture)
            if image_index is not None and not 0 <= image_index < len(_list(root, "images")):
                structural_errors.append(f"texture {texture_index} references invalid image {image_index}")

    compatibility_warnings = []
    # AvatarForge's in-tree importer intentionally accepts only EXT_texture_webp today.
    unsupported_required = sorted(required - {"EXT_texture_webp"})
    if unsupported_required:
        compatibility_warnings.append("required extensions not supported by AvatarForge's native importer: " + ", ".join(unsupported_required))
    if doc.resource_errors:
        compatibility_warnings.extend(doc.resource_errors)
    add("C02", "GLB references and import compatibility", _status(bool(structural_errors), bool(compatibility_warnings)),
        f"{len(structural_errors)} structural issue(s), {len(compatibility_warnings)} compatibility/resource note(s).",
        (structural_errors[:8] + compatibility_warnings[:8]),
        "Fix invalid references. If this asset targets AvatarForge's native importer, use its supported texture/geometry subset or add a decoder before shipping.")

    # Collect mesh/primitive metrics and the subset of nodes/skins applied to each mesh.
    mesh_nodes: Dict[int, List[Dict[str, Any]]] = {}
    for node in nodes:
        if isinstance(node, dict) and _is_int(node.get("mesh")):
            mesh_nodes.setdefault(node["mesh"], []).append(node)
    primitive_records: List[Dict[str, Any]] = []
    attribute_names = set()
    payload_by_primitive: List[int] = []
    total_vertex_references = 0
    unique_position_accessors: Dict[int, int] = {}
    total_triangles = 0
    triangle_error: List[str] = []
    for mesh_index, mesh in enumerate(mesh_list):
        if not isinstance(mesh, dict):
            continue
        for prim_index, primitive in enumerate(_list(mesh, "primitives")):
            if not isinstance(primitive, dict):
                continue
            attrs = primitive.get("attributes", {})
            if not isinstance(attrs, dict):
                attrs = {}
            attribute_names.update(str(name) for name in attrs)
            pos_index = attrs.get("POSITION")
            pos_meta = doc.accessor_meta(pos_index) if _is_int(pos_index) else None
            vertex_count = pos_meta[4] if pos_meta else 0
            total_vertex_references += vertex_count
            if pos_meta and _is_int(pos_index):
                unique_position_accessors[pos_index] = vertex_count
            payload = sum(_accessor_bytes(doc, attrs.get(semantic)) for semantic in _RUNTIME_ATTRIBUTES if semantic in attrs)
            payload_by_primitive.append(payload)
            indices_index = primitive.get("indices")
            index_meta = doc.accessor_meta(indices_index) if _is_int(indices_index) else None
            index_count = index_meta[4] if index_meta else vertex_count
            mode = primitive.get("mode", 4)
            if mode == 4:
                triangles = index_count // 3
                if index_count % 3:
                    triangle_error.append(f"mesh {mesh_index} primitive {prim_index} triangle-list count {index_count} is not divisible by 3")
            elif mode in (5, 6):
                triangles = max(0, index_count - 2)
            else:
                triangles = 0
            total_triangles += triangles
            primitive_records.append({
                "mesh": mesh_index, "primitive": prim_index, "attributes": attrs,
                "vertexCount": vertex_count, "indexCount": index_count,
                "triangleCount": triangles, "mode": mode, "payloadBytes": payload,
                "material": primitive.get("material"), "targets": _list(primitive, "targets"),
            })
    metrics.update({
        "nodes": len(nodes), "meshes": len(mesh_list), "primitives": len(primitive_records),
        "vertexReferencesAcrossPrimitives": total_vertex_references,
        "uniquePositionAccessorVertices": sum(unique_position_accessors.values()),
        "trianglesReferencedByPrimitives": total_triangles,
        "skins": len(_list(root, "skins")), "animations": len(_list(root, "animations")),
        "materials": material_count, "textures": texture_count, "images": len(_list(root, "images")),
        "runtimeAttributeSemantics": sorted(attribute_names),
        "attributePayloadBytesPerPrimitive": payload_by_primitive,
        "runtimeReferenceStrideBytes": options.stride,
    })

    # G01: primitive attributes, type/count compatibility, and the runtime reference layout.
    geometry_errors: List[str] = []
    geometry_warnings: List[str] = []
    required_engine_fields = ("POSITION", "NORMAL", "TANGENT", "TEXCOORD_0", "JOINTS_0", "WEIGHTS_0")
    required_payload_minimum = max(0, options.stride - 16)  # COLOR_0 defaults to white in the native importer.
    for record in primitive_records:
        mesh_i, prim_i, attrs, vcount = record["mesh"], record["primitive"], record["attributes"], record["vertexCount"]
        position_accessor = attrs.get("POSITION", -1)
        if not _is_int(position_accessor) or not doc.accessor_meta(position_accessor):
            geometry_errors.append(f"mesh {mesh_i} primitive {prim_i} has no usable POSITION accessor")
        for semantic, accessor_index in attrs.items():
            meta = doc.accessor_meta(accessor_index) if _is_int(accessor_index) else None
            if not meta:
                continue
            if meta[4] != vcount:
                geometry_errors.append(f"mesh {mesh_i} primitive {prim_i} {semantic} count {meta[4]} != POSITION count {vcount}")
        missing_fields = [semantic for semantic in required_engine_fields if semantic not in attrs]
        if missing_fields:
            geometry_warnings.append(f"mesh {mesh_i} primitive {prim_i} is missing engine-path attributes: {', '.join(missing_fields)}")
        elif record["payloadBytes"] < required_payload_minimum:
            geometry_warnings.append(
                f"mesh {mesh_i} primitive {prim_i} has {record['payloadBytes']} attribute bytes/vertex; expected at least {required_payload_minimum} with COLOR_0 supplied by the importer when absent"
            )
    add("G01", "Mesh attributes and vertex-layout reference", _status(bool(geometry_errors), bool(geometry_warnings) or not primitive_records),
        f"{len(primitive_records)} primitive(s); source-attribute payload(s)={payload_by_primitive or 'none'} bytes/vertex; native af_vertex reference={options.stride} bytes (COLOR_0 may default to white).",
        geometry_errors[:8] + geometry_warnings[:8] + ["This is source attribute payload, not a requirement for an interleaved GLB byteStride."],
        "For the AvatarForge renderer path, provide POSITION, NORMAL, TANGENT, TEXCOORD_0, JOINTS_0, and WEIGHTS_0; COLOR_0 is optional because the importer fills white.")

    # G02: normals and tangent space for physically based normal detail.
    missing_normals, missing_tangents = [], []
    material_normal_map = False
    for material in _list(root, "materials"):
        if isinstance(material, dict) and isinstance(material.get("normalTexture"), dict):
            material_normal_map = True
    for record in primitive_records:
        label = f"mesh {record['mesh']} primitive {record['primitive']}"
        if "NORMAL" not in record["attributes"]:
            missing_normals.append(label)
        if "TANGENT" not in record["attributes"]:
            missing_tangents.append(label)
    tangent_warn = bool(missing_normals or missing_tangents)
    tangent_evidence = [f"missing NORMAL: {len(missing_normals)} primitive(s)", f"missing TANGENT: {len(missing_tangents)} primitive(s)"]
    if material_normal_map and missing_tangents:
        tangent_evidence.append("one or more materials use a normal map without a tangent attribute")
    add("G02", "Normals and tangent space", _status(warn=tangent_warn or not primitive_records),
        "Tangent-space availability measured per primitive.", tangent_evidence,
        "Generate validated normals and tangents (including handedness) for the head/body and any normal-mapped garment or hair surfaces.")

    # G03: scan numeric position/normal/tangent data for non-finite values; unreadable compressed data is partial.
    nonfinite: List[str] = []
    numeric_unavailable: List[str] = []
    numeric_scanned = 0
    scanned_numeric_accessors = set()
    for record in primitive_records:
        attrs = record["attributes"]
        for semantic in ("POSITION", "NORMAL", "TANGENT"):
            accessor_index = attrs.get(semantic)
            if not _is_int(accessor_index) or accessor_index in scanned_numeric_accessors:
                continue
            scanned_numeric_accessors.add(accessor_index)
            try:
                for element_i, values in enumerate(doc.iter_accessor(accessor_index)):
                    numeric_scanned += 1
                    if any(not math.isfinite(float(value)) for value in values):
                        nonfinite.append(f"mesh {record['mesh']} primitive {record['primitive']} {semantic}[{element_i}]")
                        break
            except (ValueError, IndexError, KeyError, struct.error) as exc:
                numeric_unavailable.append(f"accessor {accessor_index} ({semantic}): {exc}")
    metrics["numericVertexElementsScanned"] = numeric_scanned
    add("G03", "Finite vertex data", _status(bool(nonfinite), bool(numeric_unavailable) or numeric_scanned == 0),
        f"{len(nonfinite)} non-finite position/normal/tangent element(s); {numeric_scanned:,} elements scanned.",
        nonfinite[:8] + numeric_unavailable[:8],
        "Repair NaN/Inf data at source. Decode compressed attributes before claiming a complete numeric scan.")

    # G04: index ranges and triangle topology.
    topology_errors = list(triangle_error)
    topology_unavailable: List[str] = []
    for record in primitive_records:
        primitive = _list(_list(root, "meshes")[record["mesh"]], "primitives")[record["primitive"]]
        if not isinstance(primitive, dict) or not _is_int(primitive.get("indices")):
            continue
        accessor_index = primitive["indices"]
        try:
            for element_i, values in enumerate(doc.iter_accessor(accessor_index)):
                value = values[0]
                if not isinstance(value, int):
                    value = int(value)
                if value < 0 or value >= record["vertexCount"]:
                    topology_errors.append(
                        f"mesh {record['mesh']} primitive {record['primitive']} index[{element_i}]={value} exceeds vertex count {record['vertexCount']}"
                    )
                    break
        except (ValueError, IndexError, KeyError, struct.error) as exc:
            topology_unavailable.append(f"mesh {record['mesh']} primitive {record['primitive']}: {exc}")
    add("G04", "Index ranges and triangle topology", _status(bool(topology_errors), bool(topology_unavailable) or not primitive_records),
        f"{total_triangles:,} triangles estimated from primitive modes; {len(topology_errors)} invalid index/topology issue(s).",
        topology_errors[:8] + topology_unavailable[:8],
        "Fix out-of-range indices and triangle-list counts before import.")

    # S01: skeleton and inverse-bind matrices.
    skin_errors, skin_warnings = [], []
    skin_joint_counts: List[int] = []
    for skin_index, skin in enumerate(_list(root, "skins")):
        if not isinstance(skin, dict):
            continue
        joints = skin.get("joints", []) if isinstance(skin.get("joints", []), list) else []
        skin_joint_counts.append(len(joints))
        ibm = skin.get("inverseBindMatrices")
        if ibm is None:
            skin_warnings.append(f"skin {skin_index} omits inverseBindMatrices (glTF identity default; verify bind pose)")
        else:
            meta = doc.accessor_meta(ibm) if _is_int(ibm) else None
            if not meta or meta[1] not in ("f",) or meta[3] != 16 or meta[4] != len(joints):
                skin_errors.append(f"skin {skin_index} inverseBindMatrices must be FLOAT MAT4 with one entry per joint")
    has_skin_attrs = any(any(name.startswith("JOINTS_") for name in record["attributes"]) for record in primitive_records)
    has_weights = any(any(name.startswith("WEIGHTS_") for name in record["attributes"]) for record in primitive_records)
    if not _list(root, "skins") or not has_skin_attrs or not has_weights:
        skin_warnings.append("skin nodes, JOINTS_n and WEIGHTS_n must all be present for an animated character")
    metrics["skinJointCounts"] = skin_joint_counts
    add("S01", "Skin, joints, and inverse-bind matrices", _status(bool(skin_errors), bool(skin_warnings)),
        f"skins={len(_list(root, 'skins'))}; JOINTS present={has_skin_attrs}; WEIGHTS present={has_weights}; joint counts={skin_joint_counts}.",
        skin_errors[:8] + skin_warnings[:8],
        "Check the complete skin hierarchy and bind matrices; a visually plausible rest mesh is not proof of correct deformation.")

    # S02: normalized weight sums and influence count (all JOINTS_n/WEIGHTS_n pairs).
    weight_errors, weight_warnings, weight_unavailable = [], [], []
    max_active = 0
    sum_outside = 0
    weighted_vertices = 0
    invalid_negative = 0
    seen_weight_layouts = set()
    for record in primitive_records:
        attrs = record["attributes"]
        joint_sets = sorted((name for name in attrs if re.fullmatch(r"JOINTS_\d+", name)), key=lambda n: int(n.split("_")[1]))
        weight_sets = sorted((name for name in attrs if re.fullmatch(r"WEIGHTS_\d+", name)), key=lambda n: int(n.split("_")[1]))
        if not joint_sets and not weight_sets:
            continue
        layout_key = tuple((name, str(attrs.get(name)), str(attrs.get("WEIGHTS_" + name.split("_")[1]))) for name in joint_sets)
        if layout_key in seen_weight_layouts:
            continue
        seen_weight_layouts.add(layout_key)
        if set(joint_sets) != set(name.replace("WEIGHTS_", "JOINTS_") for name in weight_sets):
            weight_errors.append(f"mesh {record['mesh']} primitive {record['primitive']} has unmatched JOINTS_n/WEIGHTS_n sets")
            continue
        accessors = []
        try:
            for joint_name in joint_sets:
                suffix = joint_name.split("_")[1]
                j_idx, w_idx = attrs[joint_name], attrs["WEIGHTS_" + suffix]
                jm = doc.accessor_meta(j_idx) if _is_int(j_idx) else None
                wm = doc.accessor_meta(w_idx) if _is_int(w_idx) else None
                if not jm or not wm or jm[3] != 4 or wm[3] != 4 or jm[4] != wm[4]:
                    weight_errors.append(f"mesh {record['mesh']} primitive {record['primitive']} {joint_name}/WEIGHTS_{suffix} must be matching VEC4 accessors")
                    continue
                accessors.append((j_idx, w_idx))
            iterators = [(doc.iter_accessor(j), doc.iter_accessor(w)) for j, w in accessors]
            for vertex_i in range(record["vertexCount"]):
                values_by_set = []
                for joint_iter, weight_iter in iterators:
                    jv, wv = next(joint_iter), next(weight_iter)
                    values_by_set.append((jv, wv))
                all_weights = [float(weight) for _, group in values_by_set for weight in group]
                total = sum(all_weights)
                active = sum(1 for weight in all_weights if weight > 1e-6)
                weighted_vertices += 1
                max_active = max(max_active, active)
                if any(weight < -1e-6 or not math.isfinite(weight) for weight in all_weights):
                    invalid_negative += 1
                if abs(total - 1.0) > options.weight_tolerance:
                    sum_outside += 1
        except (ValueError, IndexError, KeyError, StopIteration, struct.error) as exc:
            weight_unavailable.append(f"mesh {record['mesh']} primitive {record['primitive']}: {exc}")
    if invalid_negative:
        weight_errors.append(f"{invalid_negative:,} vertex(es) contain negative or non-finite weights")
    if sum_outside:
        weight_errors.append(f"{sum_outside:,}/{weighted_vertices:,} weighted vertices have sums outside 1 +/- {options.weight_tolerance:g}")
    if max_active > options.max_influences:
        weight_errors.append(f"maximum active influences={max_active} exceeds the runtime contract limit {options.max_influences}")
    if weighted_vertices == 0:
        weight_warnings.append("no per-vertex skin weights could be measured")
    metrics.update({"weightedVerticesChecked": weighted_vertices, "weightSumsOutsideTolerance": sum_outside,
                    "maxActiveInfluences": max_active, "influenceLimit": options.max_influences})
    add("S02", "Skin-weight normalization and influence count", _status(bool(weight_errors), bool(weight_warnings or weight_unavailable)),
        f"{weighted_vertices:,} weighted vertices checked; {sum_outside:,} sums outside tolerance; maximum active influences={max_active}.",
        weight_errors[:8] + weight_warnings[:8] + weight_unavailable[:8],
        "Normalize each vertex's weights; decide and document any greater-than-four influence path before changing the runtime contract.")

    # S03: joint indices relative to the actual skin(s) assigned to this mesh.
    joint_range_errors, joint_range_warnings, joint_range_unavailable = [], [], []
    checked_joint_accessors = set()
    for record in primitive_records:
        attrs = record["attributes"]
        node_skin_limits = []
        for node in mesh_nodes.get(record["mesh"], []):
            skin_index = node.get("skin")
            if _is_int(skin_index) and 0 <= skin_index < len(_list(root, "skins")):
                skin = _list(root, "skins")[skin_index]
                if isinstance(skin, dict) and isinstance(skin.get("joints", []), list):
                    node_skin_limits.append(len(skin["joints"]))
        if not node_skin_limits:
            if any(name.startswith("JOINTS_") for name in attrs):
                joint_range_warnings.append(f"mesh {record['mesh']} primitive {record['primitive']} has JOINTS but no node-linked skin for range validation")
            continue
        try:
            for semantic, accessor_index in attrs.items():
                if not re.fullmatch(r"JOINTS_\d+", semantic) or not _is_int(accessor_index):
                    continue
                dedupe_key = (accessor_index, tuple(sorted(node_skin_limits)))
                if dedupe_key in checked_joint_accessors:
                    continue
                checked_joint_accessors.add(dedupe_key)
                for vertex_i, values in enumerate(doc.iter_accessor(accessor_index)):
                    max_value = max(int(value) for value in values)
                    if any(max_value >= count for count in node_skin_limits):
                        joint_range_errors.append(
                            f"mesh {record['mesh']} primitive {record['primitive']} {semantic}[{vertex_i}] has index {max_value}; linked skin joint counts={node_skin_limits}"
                        )
                        break
        except (ValueError, IndexError, KeyError, struct.error) as exc:
            joint_range_unavailable.append(f"mesh {record['mesh']} primitive {record['primitive']}: {exc}")
    add("S03", "Joint-index range", _status(bool(joint_range_errors), bool(joint_range_warnings or joint_range_unavailable)),
        f"{len(joint_range_errors)} out-of-range index finding(s).",
        joint_range_errors[:8] + joint_range_warnings[:8] + joint_range_unavailable[:8],
        "Every JOINTS_n value must be smaller than the joint count of the skin on the node that uses the mesh.")

    # S04: heuristic hand/finger joint census.
    all_joint_names, hand_names, face_names = _bone_census(doc)
    morph_by_mesh = [_target_count(mesh) if isinstance(mesh, dict) else 0 for mesh in mesh_list]
    morph_count = max(morph_by_mesh, default=0)
    metrics.update({"jointNames": all_joint_names, "handFingerJointNames": hand_names, "facialJointNames": face_names})
    hand_warn = len(hand_names) < options.min_hand_joints
    add("S04", "Hand and finger joint census", _status(warn=hand_warn),
        f"{len(hand_names)} hand/finger-like joint names; readiness target is {options.min_hand_joints}+.",
        [", ".join(hand_names[:24]) if hand_names else "No names matched hand/finger tokens."],
        "Confirm thumb, index, middle, ring, and little-finger chains on both hands; this heuristic cannot verify anatomy or limits.")

    # F01: facial bone census. This is separate from morph-target coverage and may remain low for a morph-driven rig.
    face_bones_ready = len(face_names) >= options.min_face_joints
    face_morphs_ready = morph_count >= options.min_morph_targets
    face_warn = not (face_bones_ready or face_morphs_ready)
    add("F01", "Facial rig census", _status(warn=face_warn),
        f"{len(face_names)} face-related joint names; morph targets={morph_count}; face-rig readiness accepts {options.min_face_joints}+ facial joints or {options.min_morph_targets}+ morph targets.",
        [", ".join(face_names[:24]) if face_names else "No names matched jaw/eye/lip/mouth/nose/brow tokens."],
        "A morph-driven face can use few or no facial bones; review its expression/morph coverage separately.")

    # F02: morph target count, names, and a coarse per-mesh target census.
    target_names: List[str] = []
    for mesh in mesh_list:
        if isinstance(mesh, dict):
            extras = mesh.get("extras", {})
            if isinstance(extras, dict) and isinstance(extras.get("targetNames"), list):
                target_names = [str(name) for name in extras["targetNames"]]
                break
    morph_warn = morph_count < options.min_morph_targets
    metrics.update({"morphTargetCountMaxPerMesh": morph_count, "morphTargetNames": target_names})
    add("F02", "Facial morph-target coverage", _status(warn=morph_warn or not mesh_list),
        f"maximum morph targets on one mesh={morph_count}; target={options.min_morph_targets}+; named entries={len(target_names)}.",
        [", ".join(target_names[:20]) if target_names else "No mesh.extras.targetNames array found."],
        "For the AvatarForge face pipeline, provide mapped ARKit-compatible channels and review their actual deformation; names/count alone are insufficient.")

    # A01: animation channel/sampler references, target nodes, paths, accessors, and key-time monotonicity.
    animation_errors, animation_warnings = [], []
    animation_count = len(_list(root, "animations"))
    for anim_index, animation in enumerate(_list(root, "animations")):
        if not isinstance(animation, dict):
            animation_errors.append(f"animation {anim_index} is not an object")
            continue
        samplers = _list(animation, "samplers")
        for channel_index, channel in enumerate(_list(animation, "channels")):
            if not isinstance(channel, dict):
                animation_errors.append(f"animation {anim_index} channel {channel_index} is not an object")
                continue
            sampler_index = channel.get("sampler")
            target = channel.get("target", {})
            if not _is_int(sampler_index) or not 0 <= sampler_index < len(samplers):
                animation_errors.append(f"animation {anim_index} channel {channel_index} references invalid sampler")
                continue
            if not isinstance(target, dict) or not _is_int(target.get("node")) or not 0 <= target["node"] < len(nodes):
                animation_errors.append(f"animation {anim_index} channel {channel_index} references invalid target node")
            elif target.get("path") not in ("translation", "rotation", "scale", "weights"):
                animation_errors.append(f"animation {anim_index} channel {channel_index} has invalid target path {target.get('path')}")
            sampler = samplers[sampler_index]
            if not isinstance(sampler, dict):
                animation_errors.append(f"animation {anim_index} sampler {sampler_index} is not an object")
                continue
            input_index, output_index = sampler.get("input"), sampler.get("output")
            if not _is_int(input_index) or not 0 <= input_index < accessor_count or not _is_int(output_index) or not 0 <= output_index < accessor_count:
                animation_errors.append(f"animation {anim_index} sampler {sampler_index} references invalid input/output accessor")
                continue
            try:
                previous = -math.inf
                for key_index, values in enumerate(doc.iter_accessor(input_index)):
                    time = float(values[0])
                    if not math.isfinite(time) or time <= previous:
                        animation_errors.append(f"animation {anim_index} sampler {sampler_index} input times are not finite and strictly increasing at key {key_index}")
                        break
                    previous = time
            except (ValueError, IndexError, KeyError, struct.error) as exc:
                animation_warnings.append(f"animation {anim_index} sampler {sampler_index} times not scanned: {exc}")
    if animation_count == 0:
        animation_warnings.append("no animation clips are present")
    metrics["animationChannels"] = sum(len(_list(item, "channels")) for item in _list(root, "animations") if isinstance(item, dict))
    add("A01", "Animation references and input curves", _status(bool(animation_errors), bool(animation_warnings)),
        f"{animation_count} clip(s), {metrics['animationChannels']} channel(s); {len(animation_errors)} invalid reference/curve finding(s).",
        animation_errors[:8] + animation_warnings[:8],
        "Repair target/sampler/accessor references and verify named clips, skeleton compatibility, and motion on the target renderer.")

    # M01: PBR materials and texture slots.
    material_map_slots = {"baseColor": 0, "metallicRoughness": 0, "normal": 0, "occlusion": 0, "emissive": 0}
    pbr_explicit = 0
    alpha_modes = {}
    material_errors = []
    for material_index, material in enumerate(_list(root, "materials")):
        if not isinstance(material, dict):
            continue
        pbr = material.get("pbrMetallicRoughness")
        if isinstance(pbr, dict):
            pbr_explicit += 1
            if isinstance(pbr.get("baseColorTexture"), dict): material_map_slots["baseColor"] += 1
            if isinstance(pbr.get("metallicRoughnessTexture"), dict): material_map_slots["metallicRoughness"] += 1
        if isinstance(material.get("normalTexture"), dict): material_map_slots["normal"] += 1
        if isinstance(material.get("occlusionTexture"), dict): material_map_slots["occlusion"] += 1
        if isinstance(material.get("emissiveTexture"), dict): material_map_slots["emissive"] += 1
        alpha = material.get("alphaMode", "OPAQUE")
        alpha_modes[alpha] = alpha_modes.get(alpha, 0) + 1
        if alpha not in ("OPAQUE", "MASK", "BLEND"):
            material_errors.append(f"material {material_index} has invalid alphaMode {alpha}")
    metrics.update({"explicitPbrMaterials": pbr_explicit, "materialTextureSlots": material_map_slots, "alphaModes": alpha_modes})
    add("M01", "PBR materials and map slots", _status(bool(material_errors), material_count == 0 or pbr_explicit == 0),
        f"{material_count} material(s); explicit PBR blocks={pbr_explicit}; texture slots by material={material_map_slots}; alpha modes={alpha_modes}.",
        material_errors[:8],
        "Use region-appropriate albedo, normal, roughness/metallic, AO/curvature and subsurface inputs; validate color space and material response in the renderer.")

    # M02: image dimensions and decoded texture budget. No network requests are made.
    image_records = []
    image_warnings = []
    decoded_rgba_estimate = 0
    max_dimension_seen = 0
    for image_index, image in enumerate(_list(root, "images")):
        if not isinstance(image, dict):
            image_warnings.append(f"image {image_index} descriptor is invalid")
            continue
        data = _read_image(doc, image)
        dims = _image_dimensions(data)
        if dims:
            width, height, image_format = dims
            if width <= 0 or height <= 0:
                image_warnings.append(f"image {image_index} has invalid dimensions {width}x{height}")
            else:
                decoded_rgba_estimate += width * height * 4
                max_dimension_seen = max(max_dimension_seen, width, height)
                image_records.append({"index": image_index, "width": width, "height": height, "format": image_format})
        else:
            image_records.append({"index": image_index, "width": None, "height": None, "format": image.get("mimeType", "unknown")})
            image_warnings.append(f"image {image_index} dimensions/bytes unavailable or format not recognized")
    if len(_list(root, "images")) < options.min_images:
        image_warnings.append(f"{len(_list(root, 'images'))} embedded image(s); photoreal-material readiness reference is {options.min_images}+")
    too_large = [item for item in image_records if item.get("width") and max(item["width"], item["height"]) > 4096]
    if too_large:
        image_warnings.append(f"{len(too_large)} image(s) exceed 4096 px on a side")
    decoded_with_mips = int(decoded_rgba_estimate * 4 / 3)
    metrics.update({"imageDimensions": image_records, "estimatedDecodedRgbaBytesNoMips": decoded_rgba_estimate,
                    "estimatedDecodedRgbaBytesWithMips": decoded_with_mips, "largestImageDimension": max_dimension_seen})
    add("M02", "Texture inventory and memory estimate", _status(warn=bool(image_warnings)),
        f"images={len(_list(root, 'images'))}; textures={texture_count}; estimated decoded RGBA8={decoded_rgba_estimate:,} bytes without mipmaps / {decoded_with_mips:,} with a full mip chain.",
        [json.dumps(item, sort_keys=True) for item in image_records[:12]] + image_warnings[:8],
        "Count image-to-material use, choose supported GPU compression, and profile decoded/upload memory on the target device.")

    # P01: geometry size budget. This is a target, not a glTF validity rule.
    unique_vertex_count = sum(unique_position_accessors.values())
    complexity_warn = total_triangles > options.max_triangles or unique_vertex_count > options.max_triangles * 2
    add("P01", "Geometry complexity budget", _status(warn=complexity_warn),
        f"{total_triangles:,} triangle references / {unique_vertex_count:,} unique POSITION-accessor vertices ({total_vertex_references:,} primitive references); target <= {options.max_triangles:,} triangles.",
        ["Unique accessor vertex count deduplicates material-split primitives that share a POSITION accessor. Counts do not account for visibility, runtime LOD, overdraw, or draw-call cost."],
        "Add measured LODs and review the portrait/full-body frame-time budget on the target phone." if complexity_warn else "Record on-device frame time before making a performance claim.")

    warnings = sum(item.status == "WARN" for item in checks)
    failures = sum(item.status == "FAIL" for item in checks)
    overall = "FAIL" if failures else "PASS WITH WARNINGS" if warnings else "PASS"
    return AuditReport(path=str(path), file_bytes=len(doc.raw), overall=overall, metrics=metrics, checks=checks)


def _write_text(path: Optional[str], content: str) -> None:
    if not path:
        return
    destination = Path(path)
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_text(content, encoding="utf-8")


def _write_json(path: Optional[str], report: AuditReport) -> None:
    if not path:
        return
    destination = Path(path)
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_text(json.dumps(report.to_dict(), indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def _parse_args(argv: Optional[Sequence[str]] = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("glb", type=Path, help="GLB 2.0 file to inspect")
    parser.add_argument("--json", dest="json_path", help="write the structured report to this JSON file")
    parser.add_argument("--md", dest="markdown_path", help="write the Markdown report to this file")
    parser.add_argument("--stride", type=int, default=88,
                        help="expected AvatarForge runtime attribute-payload reference (default: 88 bytes; not GLB byteStride)")
    parser.add_argument("--max-influences", type=int, default=4)
    parser.add_argument("--min-hand-joints", type=int, default=20)
    parser.add_argument("--min-face-joints", type=int, default=5)
    parser.add_argument("--min-morph-targets", type=int, default=52)
    parser.add_argument("--min-images", type=int, default=3)
    parser.add_argument("--max-triangles", type=int, default=150_000)
    parser.add_argument("--weight-tolerance", type=float, default=0.01)
    parser.add_argument("--quiet", action="store_true", help="do not print the Markdown report to stdout")
    parser.add_argument("--gate", action="store_true",
                        help="use as an asset contract gate; structural/contract FAILs block, readiness WARNs do not")
    args = parser.parse_args(argv)
    if args.stride <= 0 or args.max_influences <= 0 or args.min_hand_joints < 0 or args.min_face_joints < 0 or \
            args.min_morph_targets < 0 or args.min_images < 0 or args.max_triangles <= 0 or args.weight_tolerance < 0:
        parser.error("all thresholds must be non-negative, and stride/influence/triangle budgets must be positive")
    return args


def main(argv: Optional[Sequence[str]] = None) -> int:
    args = _parse_args(argv)
    options = AuditOptions(
        stride=args.stride, max_influences=args.max_influences, min_hand_joints=args.min_hand_joints,
        min_face_joints=args.min_face_joints, min_morph_targets=args.min_morph_targets,
        min_images=args.min_images, max_triangles=args.max_triangles, weight_tolerance=args.weight_tolerance,
    )
    try:
        report = audit_glb(args.glb, options)
    except GlbAuditError as exc:
        error = f"GLB audit could not proceed: {exc}"
        print(error, file=sys.stderr)
        return 2
    _write_json(args.json_path, report)
    _write_text(args.markdown_path, report.markdown())
    if not args.quiet:
        print(report.markdown(), end="")
    if args.gate:
        # FAIL is reserved for a broken GLB/runtime contract; photoreal-readiness gaps remain WARN/INFO.
        blocking = [check for check in report.checks if check.status == "FAIL"]
        for check in blocking:
            print(f"BLOCKING FAIL {check.id}: {check.title} — {check.summary}", file=sys.stderr)
        return 1 if blocking else report.exit_code
    return report.exit_code


if __name__ == "__main__":
    raise SystemExit(main())
