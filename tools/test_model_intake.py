#!/usr/bin/env python3
"""Self-tests for tools/model_intake.py (stdlib only, synthetic fixtures)."""
import io
import json
import struct
import sys
import tempfile
import zipfile
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))

import glb_doctor  # noqa: E402
import model_intake as intake  # noqa: E402


def make_binary_stl(path, triangles):
    blob = b"test-stl" + b"\x00" * 72 + struct.pack("<I", len(triangles))
    for tri in triangles:
        normal = [0.0, 0.0, 1.0]
        verts = [coord for p in tri for coord in p]
        blob += struct.pack("<12fH", *normal, *verts, 0)
    Path(path).write_bytes(blob)


def make_3mf(path, positions, triangles):
    xml = (
        '<?xml version="1.0" encoding="UTF-8"?>'
        '<model unit="millimeter" xml:lang="en-US" '
        'xmlns="http://schemas.microsoft.com/3dmanufacturing/core/2015/02">'
        "<resources><basematerials>"
        '<base name="gm" displaycolor="#FF0000FF"/>'
        "</basematerials>"
        "<mesh><vertices>"
        + "".join('<vertex x="%f" y="%f" z="%f"/>' % tuple(p) for p in positions)
        + "</vertices><triangles>"
        + "".join('<triangle v1="%d" v2="%d" v3="%d" pid="1"/>' % tuple(t)
                  for t in triangles)
        + "</triangles></mesh></resources></model>"
    )
    with zipfile.ZipFile(path, "w") as zf:
        zf.writestr("3D/3dmodel.model", xml)
        zf.writestr("[Content_Types].xml",
                    '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
                    '<Default Extension="model" ContentType="model/3mfmodel+xml"/></Types>')


def make_jpeg(path, width=64, height=48):
    # Minimal SOI + SOF0 + EOI JPEG for dimension probing (no actual image data).
    sof = b"\xff\xc0" + struct.pack(">H", 8 + 3) + b"\x08" + \
        struct.pack(">HH", height, width) + b"\x01\x01\x11\x00"
    Path(path).write_bytes(b"\xff\xd8" + sof + b"\xff\xd9")


def make_obj(path, positions, uvs, faces, mtllib=None, usemtl=None):
    lines = ["# synthetic obj"]
    for p in positions:
        lines.append("v %f %f %f" % tuple(p))
    for u in uvs:
        lines.append("vt %f %f" % tuple(u))
    if mtllib:
        lines.append("mtllib %s" % mtllib)
    if usemtl:
        lines.append("usemtl %s" % usemtl)
    for f in faces:
        # OBJ is 1-based; the fixtures pass 0-based indices.
        lines.append("f " + " ".join("%d/%d" % (v + 1, t + 1) for v, t in f))
    Path(path).write_text("\n".join(lines) + "\n")


QUAD = [[0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [1.0, 1.0, 0.0], [0.0, 1.0, 0.0]]
QUAD_TRIS = [[0, 1, 2], [0, 2, 3]]
TETRA = [[0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [0.5, 1.0, 0.0], [0.5, 0.5, 1.0]]
TETRA_TRIS = [[0, 2, 1], [0, 1, 3], [1, 2, 3], [2, 0, 3]]


def test_stl_scan_and_convert(tmp):
    stl = Path(tmp) / "quad.stl"
    out = Path(tmp) / "quad.glb"
    make_binary_stl(stl, [[QUAD[i] for i in tri] for tri in QUAD_TRIS])
    entries = intake.scan_path(stl, out_dir=tmp)
    assert len(entries) == 1
    e = entries[0]
    assert e["format"] == "stl" and e["triangles"] == 2 and e["vertices"] == 4
    assert e["openEdges"] == 4 and not e["watertight"], e
    assert out.exists()
    doc, _ = glb_doctor.read_glb(out)
    report = glb_doctor.Doctor(out).diagnose().report_dict()
    assert report["errors"] == 0, report
    print("PASS STL scan (open edges reported) and STL->GLB convert is doctor-clean")


def test_stl_watertight_tetrahedron(tmp):
    stl = Path(tmp) / "tetra.stl"
    make_binary_stl(stl, [[TETRA[i] for i in tri] for tri in TETRA_TRIS])
    e = intake.scan_path(stl)[0]
    assert e["triangles"] == 4 and e["watertight"] and e["openEdges"] == 0, e
    print("PASS watertight tetrahedron detected")


def test_3mf_scan_and_convert(tmp):
    mf = Path(tmp) / "quad.3mf"
    out_dir = Path(tmp) / "out"
    out_dir.mkdir()
    make_3mf(mf, QUAD, QUAD_TRIS)
    entries = intake.scan_path(mf, out_dir=out_dir)
    e = entries[0]
    assert e["format"] == "3mf" and e["triangles"] == 2 and e["vertices"] == 4, e
    out = Path(out_dir) / "quad.glb"
    assert out.exists()
    # displaycolor #FF0000FF must become a pbr baseColorFactor
    doc, _ = glb_doctor.read_glb(out)
    base = doc["materials"][0]["pbrMetallicRoughness"]["baseColorFactor"]
    assert base[:3] == [1.0, 0.0, 0.0], base
    assert glb_doctor.Doctor(out).diagnose().report_dict()["errors"] == 0
    print("PASS 3MF scan, baseColorFactor mapped, convert is doctor-clean")


def test_obj_with_mtl_and_texture_zips_into_glb(tmp):
    obj = Path(tmp) / "dress.obj"
    mtl = Path(tmp) / "dress.mtl"
    jpg = Path(tmp) / "cloth.jpg"
    mtl.write_text("newmtl Cloth\nKd 0.5 0.1 0.8\nmap_Kd cloth.jpg\n")
    make_jpeg(jpg, 128, 96)
    faces = [[(0, 0), (1, 1), (2, 2), (3, 3)]]  # one quad -> two triangles
    uvs = [[0.0, 0.0], [1.0, 0.0], [1.0, 1.0], [0.0, 1.0]]
    make_obj(obj, QUAD, uvs, faces, mtllib="dress.mtl", usemtl="Cloth")
    entries = intake.scan_path(obj, out_dir=tmp)
    e = entries[0]
    assert e["format"] == "obj" and e["triangles"] == 2 and e["uvMapped"], e
    out = Path(tmp) / "dress.glb"
    assert out.exists()
    doc, binary = glb_doctor.read_glb(out)
    assert doc.get("images"), "texture should be embedded"
    assert doc["images"][0]["mimeType"] == "image/jpeg"
    base = doc["materials"][0]["pbrMetallicRoughness"]["baseColorFactor"]
    assert abs(base[0] - 0.5) < 1e-6 and abs(base[2] - 0.8) < 1e-6, base
    assert "baseColorTexture" in doc["materials"][0]["pbrMetallicRoughness"]
    assert glb_doctor.Doctor(out).diagnose().report_dict()["errors"] == 0
    print("PASS OBJ+MTL+JPG converts to GLB with embedded baseColor texture")


def test_obj_in_zip_preflight(tmp):
    obj = Path(tmp) / "dress.obj"
    mtl = Path(tmp) / "dress.mtl"
    jpg = Path(tmp) / "cloth.jpg"
    mtl.write_text("newmtl Cloth\nKd 0.25 0.25 0.25\nmap_Kd cloth.jpg\n")
    make_jpeg(jpg, 32, 32)
    uvs = [[0.0, 0.0], [1.0, 0.0], [1.0, 1.0], [0.0, 1.0]]
    make_obj(obj, QUAD, uvs, [[(0, 0), (1, 1), (2, 2)]], mtllib="dress.mtl",
             usemtl="Cloth")
    zpath = Path(tmp) / "pack.zip"
    with zipfile.ZipFile(zpath, "w") as zf:
        for f in (obj, mtl, jpg):
            zf.write(f, f.name)
    out_dir = Path(tmp) / "out_zip"
    out_dir.mkdir()
    entries = intake.scan_path(zpath, out_dir=out_dir)
    formats = sorted(e["format"] for e in entries)
    assert "obj" in formats and "jpg" in formats, formats
    obj_entry = next(e for e in entries if e["format"] == "obj")
    assert obj_entry["fromZip"] == "pack.zip"
    out = Path(out_dir) / "dress.glb"
    assert out.exists() and glb_doctor.Doctor(out).diagnose().report_dict()["errors"] == 0
    print("PASS OBJ inside a ZIP preflights and converts with texture embedded")


def test_jpg_dimensions(tmp):
    jpg = Path(tmp) / "photo.jpg"
    make_jpeg(jpg, 777, 555)
    e = intake.scan_path(jpg)[0]
    assert e["ok"] and e["width"] == 777 and e["height"] == 555, e
    print("PASS JPG dimensions read from SOF marker")


def test_fbx_detected_with_guidance(tmp):
    fbx = Path(tmp) / "mesh.fbx"
    fbx.write_bytes(b"Kaydara FBX Binary  \x00" + struct.pack("<I", 7400) + b"\x00" * 64)
    e = intake.scan_path(fbx)[0]
    assert e["format"] == "fbx" and e["variant"] == "binary" and e["fbxVersion"] == 7400, e
    assert any("Blender" in i for i in e["issues"])
    print("PASS FBX detected with conversion guidance")


def test_mtl_missing_texture_flagged(tmp):
    mtl = Path(tmp) / "broken.mtl"
    mtl.write_text("newmtl X\nKd 1 0 0\nmap_Kd missing_texture.jpg\n")
    e = intake.scan_path(mtl)[0]
    assert not e["ok"] and e["issueCount"] == 1, e
    print("PASS MTL with missing texture flagged")


def test_glb_fixture_passes(tmp):
    repo = TOOLS.parent
    fixture = repo / "app" / "src" / "main" / "assets" / "models" / "female.glb"
    e = intake.scan_path(fixture)[0]
    assert e["format"] == "glb" and e["ok"], e
    print("PASS bundled female.glb passes full doctor diagnostic")


def test_garbage_zip_and_missing_file(tmp):
    junk = Path(tmp) / "junk.zip"
    junk.write_bytes(b"not a zip")
    e = intake.scan_path(junk)[0]
    assert not e["ok"]
    entries = intake.scan_path(Path(tmp) / "does-not-exist.glb")
    assert entries[0]["format"] == "missing"
    print("PASS corrupt zip and missing file handled")


def main():
    with tempfile.TemporaryDirectory() as tmp:
        test_stl_scan_and_convert(tmp)
        test_stl_watertight_tetrahedron(tmp)
        test_3mf_scan_and_convert(tmp)
        test_obj_with_mtl_and_texture_zips_into_glb(tmp)
        test_obj_in_zip_preflight(tmp)
        test_jpg_dimensions(tmp)
        test_fbx_detected_with_guidance(tmp)
        test_mtl_missing_texture_flagged(tmp)
        test_glb_fixture_passes(tmp)
        test_garbage_zip_and_missing_file(tmp)
    print("ALL MODEL INTAKE TESTS PASSED")


if __name__ == "__main__":
    main()
