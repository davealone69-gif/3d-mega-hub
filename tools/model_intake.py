#!/usr/bin/env python3
"""Dependency-free model intake scanner & converter for collector formats.

The AvatarForge pipeline consumes one format: **GLB (glTF 2.0 binary)**. This
tool pre-flights every other format the owner collects, reports what is inside
it, and converts what can be converted losslessly enough to be useful:

  GLB   -> full `glb_doctor` diagnostic (bounds, indices, normals, MIME types)
  STL   -> mesh scan (degenerate triangles, edge-manifold/watertight check,
           bounds, unit hint) + optional STL -> GLB conversion
  3MF   -> same scan/conversion (namespaces normalised; single material if the
           model declares basematerials)
  OBJ   -> scan with `.mtl` parsing (Kd diffuse -> baseColorFactor, `map_Kd`
           texture auto-embedded, including from inside a .zip) + GLB export
  ZIP   -> scanned recursively; every .obj/.stl/.3mf inside is reported, every
           JPG/PNG texture listed; GLB output embeds sibling textures
  JPG   -> real pixel dimensions read from the SOF marker (no decoder needed)
  FBX   -> detected (binary/ASCII magic + version). FBX cannot be read without
           the Autodesk SDK or Blender; the report prints the exact Blender
           one-liner to convert it to GLB instead.

Usage:
  python3 tools/model_intake.py scan MODEL.glb MODEL.obj model.zip textures/
  python3 tools/model_intake.py scan incoming/ --convert out_glbs/
  python3 tools/model_intake.py scan MODEL.stl --json report.json

Exit codes: 0 = everything readable and clean, 1 = defects found (open mesh,
GLB errors, missing textures), 2 = nothing readable / bad invocation.
"""
import argparse
import json
import math
import struct
import sys
import tempfile
import zipfile
from pathlib import Path
from xml.etree import ElementTree

sys.path.append(str(Path(__file__).resolve().parent))
import glb_doctor  # noqa: E402

ROUND = 100000  # vertex dedup grid (5 decimals)


def fmt_bytes(n):
    for unit in ("B", "KB", "MB", "GB"):
        if n < 1024 or unit == "GB":
            return "%.1f %s" % (n, unit)
        n /= 1024.0


def round3(v):
    return (round(float(v[0]) * ROUND), round(float(v[1]) * ROUND),
            round(float(v[2]) * ROUND))


def bounds_of(positions):
    mins = [math.inf] * 3
    maxs = [-math.inf] * 3
    for p in positions:
        for i in range(3):
            mins[i] = min(mins[i], float(p[i]))
            maxs[i] = max(maxs[i], float(p[i]))
    if not positions:
        return None, None, 0.0
    extent = max(maxs[i] - mins[i] for i in range(3))
    return mins, maxs, extent


def unit_hint(extent):
    if extent > 200.0:
        return "%.1f - unit is probably millimetres (scale x0.001 for metres)" % extent
    if extent > 20.0:
        return "%.1f - unit is probably centimetres (scale x0.01 for metres)" % extent
    if extent < 0.01:
        return "%.4f - suspiciously small, check export scale" % extent
    return "%.3f m (plausible metre scale)" % extent


def mesh_stats(positions, indices):
    stats = {}
    stats["vertices"] = len(positions)
    stats["triangles"] = len(indices) // 3
    mins, maxs, extent = bounds_of(positions)
    stats["boundsMin"] = [round(v, 4) for v in mins] if mins else None
    stats["boundsMax"] = [round(v, 4) for v in maxs] if maxs else None
    stats["extent"] = round(extent, 4)
    stats["unitHint"] = unit_hint(extent)
    degenerate = 0
    seen_edges = {}
    for t in range(0, len(indices), 3):
        a, b, c = (positions[indices[t]], positions[indices[t + 1]],
                   positions[indices[t + 2]])
        ux, uy, uz = (b[0] - a[0], b[1] - a[1], b[2] - a[2])
        vx, vy, vz = (c[0] - a[0], c[1] - a[1], c[2] - a[2])
        cross = (uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx)
        area2 = math.sqrt(sum(c_ * c_ for c_ in cross))
        if area2 < 1e-10:
            degenerate += 1
        tri = [indices[t], indices[t + 1], indices[t + 2]]
        for i in range(3):
            e = tuple(sorted((tri[i], tri[(i + 1) % 3])))
            seen_edges[e] = seen_edges.get(e, 0) + 1
    stats["degenerateTriangles"] = degenerate
    stats["openEdges"] = sum(1 for n in seen_edges.values() if n != 2)
    stats["watertight"] = stats["openEdges"] == 0 and degenerate == 0
    return stats


def smooth_normals(positions, indices):
    normals = [[0.0, 0.0, 0.0] for _ in positions]
    for t in range(0, len(indices), 3):
        if t + 2 >= len(indices):
            break
        i0, i1, i2 = indices[t], indices[t + 1], indices[t + 2]
        p0, p1, p2 = positions[i0], positions[i1], positions[i2]
        ux, uy, uz = (p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2])
        vx, vy, vz = (p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2])
        nx, ny, nz = uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx
        for j in (i0, i1, i2):
            normals[j][0] += nx
            normals[j][1] += ny
            normals[j][2] += nz
    out = []
    for n in normals:
        length = math.sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2])
        out.append([n[0] / length, n[1] / length, n[2] / length]
                   if length >= 1e-12 else [0.0, 0.0, 1.0])
    return out


def emit_glb(out_path, positions, indices, normals=None, uvs=None, material=None):
    blob = bytearray()
    views, accessors = [], []

    def add_view(data, target):
        pad = (-len(blob)) % 4
        blob.extend(b"\x00" * pad)
        offset = len(blob)
        blob.extend(data)
        views.append({"buffer": 0, "byteOffset": offset,
                      "byteLength": len(data), "target": target})
        return len(views) - 1

    pos_blob = b"".join(struct.pack("<3f", *p) for p in positions)
    pos_view = add_view(pos_blob, 34962)
    mins = [min(p[i] for p in positions) for i in range(3)]
    maxs = [max(p[i] for p in positions) for i in range(3)]
    accessors.append({"bufferView": pos_view, "componentType": 5126,
                      "count": len(positions), "type": "VEC3",
                      "min": [float(v) for v in mins],
                      "max": [float(v) for v in maxs]})
    attributes = {"POSITION": 0}

    normals = normals if normals is not None else smooth_normals(positions, indices)
    nrm_blob = b"".join(struct.pack("<3f", *n) for n in normals)
    nrm_view = add_view(nrm_blob, 34962)
    accessors.append({"bufferView": nrm_view, "componentType": 5126,
                      "count": len(normals), "type": "VEC3"})
    attributes["NORMAL"] = len(accessors) - 1

    if uvs and all(len(u) == 2 for u in uvs):
        uv_blob = b"".join(struct.pack("<2f", float(u[0]), float(u[1])) for u in uvs)
        uv_view = add_view(uv_blob, 34962)
        accessors.append({"bufferView": uv_view, "componentType": 5126,
                          "count": len(uvs), "type": "VEC2"})
        attributes["TEXCOORD_0"] = len(accessors) - 1

    big = max(indices) if indices else 0
    if big < 65536:
        idx_blob = b"".join(struct.pack("<H", int(i)) for i in indices)
        idx_ct = 5123
    else:
        idx_blob = b"".join(struct.pack("<I", int(i)) for i in indices)
        idx_ct = 5125
    idx_view = add_view(idx_blob, 34963)
    accessors.append({"bufferView": idx_view, "componentType": idx_ct,
                      "count": len(indices), "type": "SCALAR"})

    prim = {"attributes": attributes, "indices": len(accessors) - 1, "mode": 4}
    doc = {
        "asset": {"version": "2.0", "generator": "3d-mega-hub model_intake"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0, "name": Path(out_path).stem}],
        "meshes": [{"name": Path(out_path).stem, "primitives": [prim]}],
        "bufferViews": views,
        "accessors": accessors,
        "buffers": [{"byteLength": len(blob)}],
    }
    if material:
        prim["material"] = 0
        doc["materials"] = [material]
    glb_doctor.write_glb(out_path, doc, blob)


# ---------------- STL ----------------

def scan_stl(path, out_glb=None):
    data = Path(path).read_bytes()
    entry = {"path": str(path), "format": "stl", "sizeBytes": len(data)}
    positions = []
    indices = []
    is_ascii = data[:5] == b"solid" and b"facet" in data[:1024]
    if is_ascii:
        tokens = data.decode("utf-8", errors="ignore").split()
        i = 0
        coords = []
        while i < len(tokens):
            if tokens[i] == "vertex":
                coords.append([float(tokens[i + 1]), float(tokens[i + 2]),
                               float(tokens[i + 3])])
                i += 4
            else:
                i += 1
        positions = coords
        remap = {}
        verts = []
        for p in positions:
            key = round3(p)
            if key not in remap:
                remap[key] = len(verts)
                verts.append(p)
            indices.append(remap[key])
        positions = verts
    else:
        if len(data) < 84:
            return fail(entry, "file too short for a binary STL")
        (count,) = struct.unpack_from("<I", data, 80)
        expected = 84 + count * 50
        entry["declaredTriangles"] = count
        entry["sizeOk"] = expected == len(data)
        remap = {}
        verts = []
        offset = 84
        for _ in range(count):
            vals = struct.unpack_from("<12fH", data, offset)
            offset += 50
            for v in range(3):
                p = [float(vals[3 + v * 3]), float(vals[4 + v * 3]),
                     float(vals[5 + v * 3])]
                key = round3(p)
                if key not in remap:
                    remap[key] = len(verts)
                    verts.append(p)
                indices.append(remap[key])
        positions = verts
    stats = mesh_stats(positions, indices)
    entry.update(stats)
    issues = []
    if stats["degenerateTriangles"]:
        issues.append("%d degenerate triangles" % stats["degenerateTriangles"])
    if not stats["watertight"]:
        issues.append("open edges: %d (not watertight)" % stats["openEdges"])
    entry["issues"] = issues
    entry["ok"] = not issues
    if out_glb:
        emit_glb(out_glb, positions, indices)
        entry["output"] = str(out_glb)
    return entry


def fail(entry, message):
    entry.update({"ok": False, "issues": [message], "error": message})
    return entry


# ---------------- 3MF ----------------

def scan_3mf(path, out_glb=None):
    entry = {"path": str(path), "format": "3mf", "sizeBytes": Path(path).stat().st_size}
    try:
        with zipfile.ZipFile(path) as zf:
            model_name = next((n for n in zf.namelist()
                               if n.lower().rsplit("/", 1)[-1] == "3dmodel.model"),
                              None)
            if model_name is None:
                return fail(entry, "no 3D/3dmodel.model part found")
            xml_bytes = zf.read(model_name)
    except zipfile.BadZipFile as exc:
        return fail(entry, "not a valid 3MF (zip) container: %s" % exc)
    try:
        root = ElementTree.fromstring(xml_bytes)
    except ElementTree.ParseError as exc:
        return fail(entry, "3dmodel.model XML is unparseable: %s" % exc)
    vertex_tags = [e for e in root.iter() if e.tag.lower().endswith("vertex")]
    triangle_tags = [e for e in root.iter() if e.tag.lower().endswith("triangle")]
    positions = []
    for v in vertex_tags:
        try:
            positions.append([float(v.attrib["x"]), float(v.attrib["y"]),
                              float(v.attrib["z"])])
        except Exception:
            pass
    indices = []
    for t in triangle_tags:
        try:
            indices += [int(t.attrib["v1"]), int(t.attrib["v2"]), int(t.attrib["v3"])]
        except Exception:
            pass
    if not positions or not indices:
        return fail(entry, "3MF contains no mesh (vertices=%d, indices=%d)" %
                    (len(positions), len(indices)))
    stats = mesh_stats(positions, indices)
    entry.update(stats)
    issues = []
    if stats["degenerateTriangles"]:
        issues.append("%d degenerate triangles" % stats["degenerateTriangles"])
    if not stats["watertight"]:
        issues.append("open edges: %d (not watertight)" % stats["openEdges"])
    entry["issues"] = issues
    entry["ok"] = not issues
    base_mats = [e for e in root.iter()
                 if e.tag.lower().endswith("basematerials")]
    material = None
    if base_mats and len(base_mats[0]):
        color = base_mats[0][0].attrib.get("displaycolor")
        if color:
            color = color.lstrip("#")
        if color and len(color) >= 8:
            material = {"name": "base",
                        "pbrMetallicRoughness":
                        {"baseColorFactor": [int(color[i * 2:i * 2 + 2], 16) / 255.0
                                             for i in range(4)],
                         "metallicFactor": 0.0, "roughnessFactor": 0.85}}
            entry["material"] = "baseColorFactor from displaycolor"
    if out_glb:
        emit_glb(out_glb, positions, indices, material=material)
        entry["output"] = str(out_glb)
    return entry


# ---------------- OBJ (+MTL, +textures) ----------------

def parse_mtl(mtl_path):
    materials = {}
    current = None
    try:
        lines = Path(mtl_path).read_text(errors="ignore").splitlines()
    except OSError:
        return materials
    for raw in lines:
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split()
        if parts[0] == "newmtl":
            current = " ".join(parts[1:])
            materials[current] = {"kd": None, "mapKd": None}
        elif current and parts[0].lower() == "kd" and len(parts) >= 4:
            try:
                materials[current]["kd"] = [float(parts[1]), float(parts[2]),
                                            float(parts[3])]
            except ValueError:
                pass
        elif current and parts[0].lower() == "map_kd" and len(parts) >= 2:
            materials[current]["mapKd"] = parts[-1].replace("\\", "/")
    return materials


def scan_obj(path, out_glb=None, base_dir=None):
    entry = {"path": str(path), "format": "obj", "sizeBytes": Path(path).stat().st_size}
    base_dir = Path(base_dir) if base_dir else Path(path).parent
    positions, texcoords, normals = [], [], []
    indices = []
    corner_map = {}
    used_materials = []
    current_mtl = None
    missing_textures = []
    try:
        lines = Path(path).read_text(errors="ignore").splitlines()
    except OSError as exc:
        return fail(entry, "unreadable: %s" % exc)

    def parse_index(tok, count):
        tok = tok.strip()
        if not tok:
            return None
        try:
            i = int(tok)
        except ValueError:
            return None
        if i < 0:
            i = count + i + 1
        return i - 1 if i > 0 else None

    for raw in lines:
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split()
        tag = parts[0]
        if tag == "v" and len(parts) >= 4:
            positions.append([float(parts[1]), float(parts[2]), float(parts[3])])
        elif tag == "vt" and len(parts) >= 3:
            texcoords.append([float(parts[1]), float(parts[2])])
        elif tag == "vn" and len(parts) >= 4:
            normals.append([float(parts[1]), float(parts[2]), float(parts[3])])
        elif tag == "usemtl":
            current_mtl = " ".join(parts[1:])
            if current_mtl not in used_materials:
                used_materials.append(current_mtl)
        elif tag == "f" and len(parts) >= 4:
            face = []
            for corner in parts[1:]:
                segs = corner.split("/")
                vi = parse_index(segs[0], len(positions))
                ti = parse_index(segs[1], len(texcoords)) if len(segs) > 1 else None
                ni = parse_index(segs[2], len(normals)) if len(segs) > 2 else None
                if vi is None:
                    continue
                face.append((vi, ti, ni))
            for t in range(1, len(face) - 1):  # fan triangulation
                for corner in ((face[0], face[t], face[t + 1])):
                    key = corner
                    if key not in corner_map:
                        corner_map[key] = len(corner_map)
                    indices.append(corner_map[key])
    if not positions or not indices:
        return fail(entry, "OBJ contains no triangles (vertices=%d)" % len(positions))

    verts, uvs, nrms = [], [], []
    has_uv = bool(texcoords) and all(c[1] is not None for c in corner_map)
    has_n = bool(normals) and all(c[2] is not None for c in corner_map)
    ordered = sorted(corner_map.items(), key=lambda kv: kv[1])
    for (vi, ti, ni), _ in ordered:
        verts.append(positions[vi])
        uvs.append(texcoords[ti] if (has_uv and ti is not None) else [0.0, 0.0])
        nrms.append(normals[ni] if (has_n and ni is not None) else [0.0, 0.0, 1.0])

    stats = mesh_stats(verts, indices)
    entry.update(stats)
    issues = []
    if stats["degenerateTriangles"]:
        issues.append("%d degenerate triangles" % stats["degenerateTriangles"])
    entry["materialsUsed"] = used_materials
    entry["uvMapped"] = has_uv
    entry["normalsFromFile"] = has_n

    # Resolve the MTL library next to the OBJ.
    mtl_materials = {}
    mtllibs = [l.split(None, 1)[1].strip() for l in lines
               if l.strip().lower().startswith("mtllib ")]
    for lib in mtllibs[:4]:
        candidate = base_dir / lib
        if not candidate.exists():
            candidate = next((p for p in base_dir.rglob("*.mtl")
                              if p.name.lower() == Path(lib).name.lower()), None)
        if candidate and candidate.exists():
            mtl_materials.update(parse_mtl(candidate))
    texture_payload = None
    base_color = [1.0, 1.0, 1.0, 1.0]
    chosen_mtl = next((m for m in used_materials if m in mtl_materials), None)
    if chosen_mtl:
        mtl = mtl_materials[chosen_mtl]
        if mtl["kd"]:
            base_color = [mtl["kd"][0], mtl["kd"][1], mtl["kd"][2], 1.0]
        if mtl["mapKd"]:
            tex_path = base_dir / mtl["mapKd"]
            if not tex_path.exists():
                tex_path = next((p for p in base_dir.rglob(Path(mtl["mapKd"]).name)),
                                None)
            if tex_path and tex_path.exists():
                payload = tex_path.read_bytes()
                if len(payload) > 32 * 1024 * 1024:
                    issues.append("map_Kd %s exceeds 32 MB" % tex_path.name)
                else:
                    mime = glb_doctor.sniff_image_mime(payload)
                    if mime:
                        texture_payload = (payload, mime, tex_path.name)
                    else:
                        issues.append("map_Kd %s: unknown image format (not PNG/JPEG/WebP/GIF)"
                                      % tex_path.name)
            else:
                missing_textures.append(mtl["mapKd"])
    if missing_textures:
        issues.append("referenced texture(s) not found in %s: %s" %
                      (base_dir, ", ".join(missing_textures)))
    entry["issues"] = issues
    entry["ok"] = not issues

    if out_glb:
        material = {"name": chosen_mtl or "material",
                    "pbrMetallicRoughness":
                    {"baseColorFactor": base_color,
                     "metallicFactor": 0.0, "roughnessFactor": 0.9}}
        if texture_payload:
            payload, mime, name = texture_payload
            # Build the GLB manually so the image bufferView can be appended.
            blob_probe = payload
            out = Path(out_glb)
            positions_out = verts
            indices_out = indices
            # emit with a temp mesh then splice the image in: simplest correct
            # path is to inline a minimal custom builder here.
            _emit_obj_glb_with_texture(out, positions_out, indices_out,
                                       nrms if has_n else None,
                                       uvs if has_uv else None,
                                       material, blob_probe, mime, name)
        else:
            emit_glb(out_glb, verts, indices,
                     normals=nrms if has_n else None,
                     uvs=uvs if has_uv else None,
                     material=material)
        entry["output"] = str(out_glb)
    return entry


def _emit_obj_glb_with_texture(out_path, positions, indices, normals, uvs,
                               material, image_payload, image_mime, image_name):
    blob = bytearray()
    views, accessors = [], []

    def add_view(data, target=None):
        pad = (-len(blob)) % 4
        blob.extend(b"\x00" * pad)
        offset = len(blob)
        blob.extend(data)
        view = {"buffer": 0, "byteOffset": offset, "byteLength": len(data)}
        if target is not None:
            view["target"] = target
        views.append(view)
        return len(views) - 1

    pos_blob = b"".join(struct.pack("<3f", *p) for p in positions)
    view = add_view(pos_blob, 34962)
    mins = [min(p[i] for p in positions) for i in range(3)]
    maxs = [max(p[i] for p in positions) for i in range(3)]
    accessors.append({"bufferView": view, "componentType": 5126,
                      "count": len(positions), "type": "VEC3",
                      "min": [float(v) for v in mins],
                      "max": [float(v) for v in maxs]})
    attributes = {"POSITION": 0}

    normals = normals or smooth_normals(positions, indices)
    view = add_view(b"".join(struct.pack("<3f", *n) for n in normals), 34962)
    accessors.append({"bufferView": view, "componentType": 5126,
                      "count": len(normals), "type": "VEC3"})
    attributes["NORMAL"] = len(accessors) - 1

    if uvs:
        view = add_view(b"".join(struct.pack("<2f", float(u[0]), float(u[1]))
                                 for u in uvs), 34962)
        accessors.append({"bufferView": view, "componentType": 5126,
                          "count": len(uvs), "type": "VEC2"})
        attributes["TEXCOORD_0"] = len(accessors) - 1

    big = max(indices) if indices else 0
    if big < 65536:
        idx_blob = b"".join(struct.pack("<H", int(i)) for i in indices)
        idx_ct = 5123
    else:
        idx_blob = b"".join(struct.pack("<I", int(i)) for i in indices)
        idx_ct = 5125
    view = add_view(idx_blob, 34963)
    accessors.append({"bufferView": view, "componentType": idx_ct,
                      "count": len(indices), "type": "SCALAR"})
    index_accessor = len(accessors) - 1

    image_view = add_view(bytes(image_payload), None)
    material = dict(material)
    material["pbrMetallicRoughness"] = dict(material["pbrMetallicRoughness"])
    material["pbrMetallicRoughness"]["baseColorTexture"] = {"index": 0}
    doc = {
        "asset": {"version": "2.0", "generator": "3d-mega-hub model_intake"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0, "name": Path(out_path).stem}],
        "meshes": [{"name": Path(out_path).stem,
                    "primitives": [{"attributes": attributes,
                                    "indices": index_accessor,
                                    "mode": 4, "material": 0}]}],
        "bufferViews": views,
        "accessors": accessors,
        "buffers": [{"byteLength": len(blob)}],
        "images": [{"bufferView": image_view, "mimeType": image_mime,
                    "name": image_name}],
        "textures": [{"source": 0}],
        "materials": [material],
    }
    glb_doctor.write_glb(out_path, doc, blob)


# ---------------- JPG ----------------

SOF_MARKERS = {0xC0, 0xC1, 0xC2, 0xC3, 0xC5, 0xC6, 0xC7,
               0xC9, 0xCA, 0xCB, 0xCD, 0xCE, 0xCF}


def scan_jpg(path):
    entry = {"path": str(path), "format": "jpg",
             "sizeBytes": Path(path).stat().st_size}
    data = Path(path).read_bytes()
    if len(data) < 4 or data[:2] != b"\xff\xd8":
        return fail(entry, "not a JPEG (missing SOI marker)")
    pos = 2
    while pos + 9 < len(data):
        if data[pos] != 0xFF:
            pos += 1
            continue
        marker = data[pos + 1]
        if marker in SOF_MARKERS:
            precision, height, width = struct.unpack_from(">BHH", data, pos + 4)
            entry.update({"width": width, "height": height,
                          "precision": precision,
                          "megapixels": round(width * height / 1e6, 2),
                          "ok": True, "issues": []})
            if width > 8192 or height > 8192:
                entry["issues"] = ["larger than 8192px on a side; resize before import"]
                entry["ok"] = False
            return entry
        if marker == 0xD9 or marker == 0xDA:
            break
        try:
            (seg_len,) = struct.unpack_from(">H", data, pos + 2)
        except struct.error:
            break
        if seg_len < 2:
            break
        pos += 2 + seg_len
    return fail(entry, "no SOF marker found (truncated or progressive-only JPEG)")


# ---------------- MTL ----------------

def scan_mtl(path):
    p = Path(path)
    entry = {"path": str(path), "format": "mtl", "sizeBytes": p.stat().st_size}
    materials = parse_mtl(p)
    issues = []
    for name, mtl in materials.items():
        map_kd = mtl.get("mapKd")
        if not map_kd:
            continue
        tex = p.parent / map_kd
        if not tex.exists():
            tex = next((q for q in p.parent.rglob(Path(map_kd).name)), None)
        if tex is None:
            issues.append("material '%s': map_Kd texture '%s' not found next to the "
                          ".mtl" % (name, map_kd))
    entry.update({"materials": list(materials),
                  "issueCount": len(issues),
                  "issues": issues,
                  "ok": not issues})
    return entry


# ---------------- FBX ----------------

def scan_fbx(path):
    data = Path(path).read_bytes()
    entry = {"path": str(path), "format": "fbx", "sizeBytes": len(data)}
    if data.startswith(b"Kaydara FBX Binary"):
        version = None
        for off in (21, 22, 23, 24, 25):
            if len(data) >= off + 4:
                (candidate,) = struct.unpack_from("<I", data, off)
                if 6000 <= candidate <= 9000:
                    version = candidate
                    break
        entry.update({"variant": "binary", "fbxVersion": version,
                      "ok": True, "issues": [
                          "FBX cannot be imported directly - convert to GLB with "
                          "Blender: blender -b -P fbx_to_glb.py -- input.fbx output.glb "
                          "(or re-import via Mixamo/Unity/Unreal then re-export GLB), "
                          "then run tools/glb_doctor.py"]})
        entry["note"] = ("binary FBX detected (version %s) - geometry, rig and "
                         "clips may be recoverable via Blender conversion" %
                         (version if version else "unknown"))
        return entry
    head = data[:256].decode("utf-8", errors="ignore")
    if "FBXHeaderExtension" in head or "Kaydara" in head:
        entry.update({"variant": "ascii", "ok": True, "issues": [
            "FBX cannot be imported directly - convert to GLB with Blender "
            "(blender -b -P fbx_to_glb.py -- in.fbx out.glb), then run "
            "tools/glb_doctor.py"]})
        return entry
    return fail(entry, "not a recognisable FBX (bad magic)")


# ---------------- ZIP ----------------

def scan_path(path, out_dir=None, depth=0):
    p = Path(path)
    if not p.exists():
        return [fail({"path": str(path), "format": "missing"}, "file not found")]
    suffix = p.suffix.lower()
    entries = []
    if suffix == ".zip":
        with tempfile.TemporaryDirectory() as tmp:
            try:
                with zipfile.ZipFile(p) as zf:
                    zf.extractall(tmp)
            except zipfile.BadZipFile as exc:
                return [fail({"path": str(path), "format": "zip",
                              "sizeBytes": p.stat().st_size},
                             "not a valid zip: %s" % exc)]
            inner = sorted(Path(tmp).rglob("*"))
            models = [f for f in inner if f.suffix.lower()
                      in (".glb", ".stl", ".3mf", ".obj", ".fbx")]
            jpgs = [f for f in inner if f.suffix.lower() in (".jpg", ".jpeg")]
            if not models and not jpgs:
                return [fail({"path": str(path), "format": "zip",
                              "sizeBytes": p.stat().st_size},
                             "zip contains no .glb/.stl/.3mf/.obj/.fbx/.jpg files")]
            for model in models:
                rel_parent = model.parent
                out = None
                if out_dir:
                    out = str(Path(out_dir) / (model.stem + ".glb"))
                entry = scan_one(model, out, base_dir=rel_parent)
                entry["fromZip"] = p.name
                entry["zipRelativePath"] = str(model.relative_to(tmp))
                entries.append(entry)
            for jpg in jpgs:
                entry = scan_jpg(jpg)
                entry["fromZip"] = p.name
                entry["zipRelativePath"] = str(jpg.relative_to(tmp))
                entries.append(entry)
            return entries
    return [scan_one(p, str(Path(out_dir) / (p.stem + ".glb")) if out_dir else None)]


def scan_one(path, out_glb=None, base_dir=None):
    p = Path(path)
    suffix = p.suffix.lower()
    if suffix == ".glb":
        entry = {"path": str(path), "format": "glb",
                 "sizeBytes": p.stat().st_size}
        try:
            doctor = glb_doctor.Doctor(path).diagnose()
            report = doctor.report_dict()
            entry.update({"ok": report["errors"] == 0,
                          "issues": ["%s: %s" % (i["code"], i["message"])
                                     for i in report["issues"] if i["severity"] == "error"],
                          "stats": report["stats"],
                          "warnings": ["%s: %s" % (i["code"], i["message"])
                                        for i in report["issues"]
                                        if i["severity"] == "warning"]})
            if out_glb:
                fixed = str(out_glb)
                fix_doctor = glb_doctor.Doctor(path).diagnose()
                fix_doctor.apply_fixes()
                glb_doctor.write_glb(fixed, fix_doctor.doc, fix_doctor.binary)
                entry["output"] = fixed
                entry["repaired"] = fix_doctor.fixed
        except ValueError as exc:
            entry = fail(entry, "not a readable GLB: %s" % exc)
        return entry
    if suffix == ".stl":
        return scan_stl(path, out_glb)
    if suffix == ".3mf":
        return scan_3mf(path, out_glb)
    if suffix == ".obj":
        return scan_obj(path, out_glb, base_dir=base_dir)
    if suffix in (".jpg", ".jpeg"):
        return scan_jpg(path)
    if suffix == ".fbx":
        return scan_fbx(path)
    if suffix == ".mtl":
        return scan_mtl(path)
    return fail({"path": str(path), "format": suffix.lstrip(".") or "unknown",
                 "sizeBytes": p.stat().st_size},
                "unsupported format (expected .glb/.stl/.3mf/.obj/.zip/.jpg/.fbx)")


# ---------------- main ----------------

def print_entry(entry):
    tag = "OK " if entry.get("ok") else "BAD"
    size = fmt_bytes(entry.get("sizeBytes", 0))
    where = entry.get("zipRelativePath", entry["path"])
    print("[%s] %-5s %-44s %s" % (tag, entry["format"], where, size))
    if "fromZip" in entry:
        print("      inside zip: %s" % entry["fromZip"])
    stats = entry.get("stats") or {}
    if "triangles" in entry or stats:
        tris = entry.get("triangles", stats.get("triangles"))
        verts = entry.get("vertices", stats.get("vertices"))
        print("      vertices=%s triangles=%s extent=%s" % (
            verts, tris, entry.get("unitHint") or stats.get("unitHint", "")))
    if "width" in entry:
        print("      %dx%d (%.2f MP)" % (entry["width"], entry["height"],
                                         entry.get("megapixels", 0)))
    if entry.get("fbxVersion"):
        print("      binary FBX version %d" % entry["fbxVersion"])
    for issue in entry.get("issues", []):
        print("      - %s" % issue)
    for warning in entry.get("warnings", []):
        print("      ~ %s" % warning)
    if entry.get("output"):
        print("      -> wrote %s" % entry["output"])
    if entry.get("repaired"):
        for fix in entry["repaired"]:
            print("      repaired: %s" % fix)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=["scan"], help="scan files/folders")
    parser.add_argument("paths", nargs="+")
    parser.add_argument("--convert", metavar="OUTDIR",
                        help="write converted GLBs into OUTDIR (STL/3MF/OBJ/ZIP)")
    parser.add_argument("--json", metavar="REPORT.json")
    args = parser.parse_args(argv)

    if args.convert:
        Path(args.convert).mkdir(parents=True, exist_ok=True)

    entries = []

    def add_path(p):
        pp = Path(p)
        if pp.is_dir():
            for f in sorted(pp.rglob("*")):
                if f.suffix.lower() in (".glb", ".stl", ".3mf", ".obj", ".zip",
                                        ".jpg", ".jpeg", ".fbx", ".mtl"):
                    entries.extend(scan_path(f, args.convert))
        else:
            entries.extend(scan_path(pp, args.convert))

    for raw in args.paths:
        add_path(raw)

    print("Model intake: %d item(s)" % len(entries))
    for entry in entries:
        print_entry(entry)
    if args.json:
        Path(args.json).write_text(json.dumps(entries, indent=2, default=str),
                                   encoding="utf-8")
    bad = [e for e in entries if not e.get("ok")]
    missing = [e for e in entries if e["format"] == "missing"]
    if missing:
        return 2
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
