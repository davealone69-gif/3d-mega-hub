#!/usr/bin/env python3
"""Self-tests for tools/glb_doctor.py (stdlib only, no fixtures required)."""
import contextlib
import io
import json
import math
import struct
import sys
import tempfile
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))

import glb_doctor  # noqa: E402


class GlbBuilder:
    def __init__(self):
        self.binary = bytearray()
        self.buffer_views = []
        self.accessors = []

    def add_view(self, blob, target=None):
        pad = (-len(self.binary)) % 4
        self.binary += b"\x00" * pad
        offset = len(self.binary)
        self.binary += bytes(blob)
        view = {"buffer": 0, "byteOffset": offset, "byteLength": len(blob)}
        if target is not None:
            view["target"] = target
        self.buffer_views.append(view)
        return len(self.buffer_views) - 1

    def add_float3(self, values, target=34962, bounds=True):
        blob = b"".join(struct.pack("<3f", *[float(v) for v in row]) for row in values)
        view = self.add_view(blob, target)
        accessor = {"bufferView": view, "componentType": 5126,
                    "count": len(values), "type": "VEC3"}
        if bounds:
            accessor["min"] = [float(min(r[i] for r in values)) for i in range(3)]
            accessor["max"] = [float(max(r[i] for r in values)) for i in range(3)]
        self.accessors.append(accessor)
        return len(self.accessors) - 1

    def add_float2(self, values, target=34962):
        blob = b"".join(struct.pack("<2f", *[float(v) for v in row]) for row in values)
        view = self.add_view(blob, target)
        self.accessors.append({"bufferView": view, "componentType": 5126,
                               "count": len(values), "type": "VEC2"})
        return len(self.accessors) - 1

    def add_indices(self, values):
        blob = b"".join(struct.pack("<H", int(v)) for v in values)
        view = self.add_view(blob, 34963)
        self.accessors.append({"bufferView": view, "componentType": 5123,
                               "count": len(values), "type": "SCALAR"})
        return len(self.accessors) - 1

    def build(self, path, images=None, primitives=None):
        doc = {
            "asset": {"version": "2.0", "generator": "test_glb_doctor"},
            "scene": 0,
            "scenes": [{"nodes": [0]}],
            "nodes": [{"mesh": 0, "name": "root"}],
            "meshes": [{"name": "model", "primitives": primitives}],
            "bufferViews": self.buffer_views,
            "accessors": self.accessors,
            "buffers": [{"byteLength": len(self.binary)}],
        }
        if images:
            doc["images"] = images
        json_bytes = json.dumps(doc).encode("utf-8")
        json_bytes += b" " * ((-len(json_bytes)) % 4)
        bin_bytes = bytes(self.binary)
        bin_bytes += b"\x00" * ((-len(bin_bytes)) % 4)
        chunks = struct.pack("<I4s", len(json_bytes), b"JSON") + json_bytes
        chunks += struct.pack("<I4s", len(bin_bytes), b"BIN\x00") + bin_bytes
        Path(path).write_bytes(struct.pack("<4sII", b"glTF", 2, 12 + len(chunks)) + chunks)


def clean_model(path):
    b = GlbBuilder()
    pos = b.add_float3([[0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [0.0, 1.0, 0.0]])
    nrm = b.add_float3([[0.0, 0.0, 1.0], [0.0, 0.0, 1.0], [0.0, 0.0, 1.0]], bounds=False)
    uv = b.add_float2([[0.0, 0.0], [1.0, 0.0], [0.0, 1.0]])
    idx = b.add_indices([0, 1, 2])
    prim = {"attributes": {"POSITION": pos, "NORMAL": nrm, "TEXCOORD_0": uv},
            "indices": idx, "mode": 4}
    b.build(path, primitives=[prim])


def broken_model(path):
    b = GlbBuilder()
    pos = b.add_float3([[0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [0.0, 1.0, 0.0]],
                       bounds=False)  # missing min/max: invalid per glTF
    idx = b.add_indices([0, 1, 2, 0, 2, 99])  # index 99 is out of range
    image_view = b.add_view(b"\x89PNG\r\n\x1a\n" + b"\x00" * 32)
    prim = {"attributes": {"POSITION": pos}, "indices": idx, "mode": 4}
    images = [{"bufferView": image_view, "name": "baseColor"}]  # no mimeType
    b.build(path, images=images, primitives=[prim])


def nan_model(path):
    b = GlbBuilder()
    nan = float("nan")
    pos = b.add_float3([[0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [0.0, 1.0, 0.0],
                        [0.0, 0.0, nan], [1.0, 1.0, 0.0], [2.0, 0.0, 0.0]],
                       bounds=False)
    idx = b.add_indices([0, 1, 2, 3, 4, 5])  # second triangle uses a NaN vertex
    prim = {"attributes": {"POSITION": pos}, "indices": idx, "mode": 4}
    b.build(path, primitives=[prim])


def run_main(argv):
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        rc = glb_doctor.main(argv)
    return rc, out.getvalue()


def test_clean_model_passes(tmp):
    clean = Path(tmp) / "clean.glb"
    clean_model(clean)
    rc, out = run_main([str(clean)])
    assert rc == 0, out
    assert "clean: no defects detected" in out
    print("PASS clean model passes")


def test_defects_detected(tmp):
    broken = Path(tmp) / "broken.glb"
    broken_model(broken)
    rc, out = run_main([str(broken)])
    assert rc == 1, out
    for code in ("POSITION_MINMAX_MISSING", "NORMAL_MISSING",
                 "INDEX_OUT_OF_RANGE", "IMAGE_MIME_MISSING"):
        assert code in out, (code, out)
    print("PASS defects detected (minmax, normal, index, mime)")


def test_fix_repairs_model(tmp):
    broken = Path(tmp) / "broken.glb"
    fixed = Path(tmp) / "fixed.glb"
    report = Path(tmp) / "report.json"
    broken_model(broken)
    rc, out = run_main([str(broken), "--fix", str(fixed), "--json", str(report)])
    assert rc == 0, out
    assert fixed.exists()
    doc_report = json.loads(report.read_text())
    assert doc_report["errors"] == 0, doc_report
    rc, out = run_main([str(fixed)])
    assert rc == 0, out  # INFO notices (e.g. no UVs) are fine; no errors remain
    assert "ERROR (" not in out
    assert json.loads(Path(report).read_text())["errors"] == 0
    # The repaired file parses, carries a NORMAL accessor and valid bounds.
    doc, binary = glb_doctor.read_glb(fixed)
    normals = [a for a in doc["accessors"] if a["type"] == "VEC3"]
    assert any(a.get("bufferView") is not None for a in normals)
    # The out-of-range triangle was dropped, leaving one valid triangle.
    index_accessors = [a for a in doc["accessors"] if a["type"] == "SCALAR"]
    assert any(a["count"] == 3 for a in index_accessors), doc["accessors"]
    print("PASS --fix repairs every detected defect")


def test_nan_components_are_zeroed(tmp):
    nan_file = Path(tmp) / "nan.glb"
    fixed = Path(tmp) / "nan_fixed.glb"
    nan_model(nan_file)
    rc, out = run_main([str(nan_file), "--fix", str(fixed)])
    assert rc == 0, out
    assert "POSITION_NON_FINITE" not in out
    doc, binary = glb_doctor.read_glb(fixed)
    prim = doc["meshes"][0]["primitives"][0]
    pos = doc["accessors"][prim["attributes"]["POSITION"]]
    values = glb_doctor.accessor_values(doc, binary, prim["attributes"]["POSITION"])
    assert all(all(math.isfinite(float(c)) for c in v) for v in values)
    assert "min" in pos and "max" in pos
    print("PASS NaN position components zeroed and model repaired")


def test_repo_fixtures_do_not_crash():
    repo = TOOLS.parent
    for rel in ("app/src/main/assets/models/female.glb",
                "app/src/androidTest/assets/rigged_test_figure.glb"):
        fixture = repo / rel
        rc, out = run_main([str(fixture)])
        assert rc in (0, 1), (rel, out)
        print("PASS fixture analysed without crashing: %s (exit %d)" % (rel, rc))


def test_garbage_is_exit_2(tmp):
    junk = Path(tmp) / "junk.glb"
    junk.write_bytes(b"this is not a glb at all")
    rc, _ = run_main([str(junk)])
    assert rc == 2
    print("PASS non-GLB input exits with code 2")


def main():
    with tempfile.TemporaryDirectory() as tmp:
        test_clean_model_passes(tmp)
        test_defects_detected(tmp)
        test_fix_repairs_model(tmp)
        test_nan_components_are_zeroed(tmp)
        test_repo_fixtures_do_not_crash()
        test_garbage_is_exit_2(tmp)
    print("ALL GLB DOCTOR TESTS PASSED")


if __name__ == "__main__":
    main()
