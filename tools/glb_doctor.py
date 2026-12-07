#!/usr/bin/env python3
"""Dependency-free GLB doctor for AI-generated or hand-exported models.

The owner collects third-party `.glb` models (often AI-generated, sometimes
broken) and drops them into AvatarForge. This tool inspects a GLB 2.0 file,
reports every structural defect it can prove, and optionally applies the safe
repairs that never change what the model *is*:

  * fill in missing POSITION min/max bounds (required by the glTF spec)
  * compute missing NORMAL buffers (area-weighted smooth vertex normals)
  * drop triangles that reference out-of-range or non-finite vertices
  * fill in missing image MIME types from the file's magic bytes

Usage:
  python3 tools/glb_doctor.py broken.glb
  python3 tools/glb_doctor.py broken.glb --fix fixed.glb
  python3 tools/glb_doctor.py broken.glb --fix fixed.glb --json report.json

Exit codes: 0 = clean (or all remaining issues fixed), 1 = defects found
(unfixed, or unfixable), 2 = not a readable GLB.
"""
import argparse
import json
import math
import struct
import sys
from pathlib import Path

COMPONENTS = {5120: ("b", 1), 5121: ("B", 1), 5122: ("h", 2),
              5123: ("H", 2), 5125: ("I", 4), 5126: ("f", 4)}
TYPE_WIDTH = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4,
              "MAT2": 4, "MAT3": 9, "MAT4": 16}
INDEX_COMPONENTS = (5121, 5123, 5125)

IMAGE_MAGICS = (
    (b"\x89PNG\r\n\x1a\n", "image/png"),
    (b"\xff\xd8\xff", "image/jpeg"),
    (b"RIFF", "image/webp"),  # refined below with the WEBP fourcc
    (b"GIF8", "image/gif"),
)


def read_glb(path):
    data = Path(path).read_bytes()
    if len(data) < 20:
        raise ValueError("file is too short to be a GLB")
    magic, version, total = struct.unpack_from("<4sII", data, 0)
    if magic != b"glTF" or version != 2 or total != len(data):
        raise ValueError("invalid GLB header, version, or declared total length")
    pos, doc, binary = 12, None, b""
    while pos < total:
        if pos + 8 > total:
            raise ValueError("truncated chunk header")
        size, kind = struct.unpack_from("<I4s", data, pos)
        pos += 8
        end = pos + size
        if end > total:
            raise ValueError("chunk extends past GLB end")
        payload = data[pos:end]
        if kind == b"JSON":
            if doc is not None:
                raise ValueError("multiple JSON chunks")
            doc = json.loads(payload.rstrip(b" \t\r\n\x00").decode("utf-8"))
        elif kind == b"BIN\x00":
            if binary:
                raise ValueError("multiple BIN chunks")
            binary = payload
        pos = end
    if doc is None:
        raise ValueError("missing JSON chunk")
    if doc.get("asset", {}).get("version") != "2.0":
        raise ValueError("asset is not glTF 2.0")
    return doc, bytearray(binary)


def write_glb(path, doc, binary):
    json_bytes = json.dumps(doc, separators=(",", ":")).encode("utf-8")
    json_bytes += b" " * ((-len(json_bytes)) % 4)
    bin_bytes = bytes(binary)
    bin_bytes += b"\x00" * ((-len(bin_bytes)) % 4)
    chunks = struct.pack("<I4s", len(json_bytes), b"JSON") + json_bytes
    if bin_bytes:
        chunks += struct.pack("<I4s", len(bin_bytes), b"BIN\x00") + bin_bytes
    total = 12 + len(chunks)
    Path(path).write_bytes(struct.pack("<4sII", b"glTF", 2, total) + chunks)


def buffer_view_slice(doc, binary, view_index):
    views = doc.get("bufferViews", [])
    if not isinstance(view_index, int) or not 0 <= view_index < len(views):
        raise ValueError("bufferView index %s out of range" % (view_index,))
    view = views[view_index]
    if view.get("buffer", 0) != 0:
        raise ValueError("only the embedded GLB buffer is supported")
    start = view.get("byteOffset", 0)
    length = view.get("byteLength", 0)
    if start < 0 or length < 0 or start + length > len(binary):
        raise ValueError("bufferView %d reads outside the BIN chunk" % view_index)
    return start, length, view


def accessor_layout(doc, accessor_index):
    accessors = doc.get("accessors", [])
    if not isinstance(accessor_index, int) or not 0 <= accessor_index < len(accessors):
        raise ValueError("accessor index %s out of range" % (accessor_index,))
    a = accessors[accessor_index]
    ct = a.get("componentType")
    if ct not in COMPONENTS or a.get("type") not in TYPE_WIDTH:
        raise ValueError("unsupported accessor component/type")
    fmt, comp_size = COMPONENTS[ct]
    width = TYPE_WIDTH[a["type"]]
    count = a.get("count", 0)
    if not isinstance(count, int) or count < 0:
        raise ValueError("invalid accessor count")
    return a, fmt, comp_size, width, count


def accessor_values(doc, binary, accessor_index):
    """Return a list of tuples/floats, or raise ValueError on a broken layout."""
    a, fmt, comp_size, width, count = accessor_layout(doc, accessor_index)
    if "sparse" in a:
        raise ValueError("sparse accessors are not supported by this doctor")
    vi = a.get("bufferView")
    if vi is None:  # zero-initialised accessor: contents are all zeros
        zero = (0,) * width
        return [zero[0] if width == 1 else zero for _ in range(count)]
    start, _, view = buffer_view_slice(doc, binary, vi)
    element = comp_size * width
    stride = view.get("byteStride", element)
    if stride < element or stride % comp_size:
        raise ValueError("invalid accessor stride")
    start = start + a.get("byteOffset", 0)
    last = start if count == 0 else start + (count - 1) * stride + element
    view_end = view.get("byteOffset", 0) + view.get("byteLength", 0)
    if start < view.get("byteOffset", 0) or last > view_end or last > len(binary):
        raise ValueError("accessor reads outside its bufferView/BIN chunk")
    unpack = struct.Struct("<" + fmt * width).unpack_from
    normalized = a.get("normalized", False)
    out = []
    for i in range(count):
        values = unpack(binary, start + i * stride)
        if normalized and ct_not_float(a.get("componentType")):
            bits = comp_size * 8
            if a["componentType"] in (5120, 5122):
                limit = float((1 << (bits - 1)) - 1)
                values = tuple(max(-1.0, v / limit) for v in values)
            else:
                values = tuple(v / float((1 << bits) - 1) for v in values)
        out.append(values[0] if width == 1 else tuple(values))
    return out


def ct_not_float(ct):
    return ct != 5126


def finite_vec(values):
    return all(math.isfinite(float(v)) for v in values)


def sniff_image_mime(payload):
    if payload.startswith(b"\x89PNG\r\n\x1a\n"):
        return "image/png"
    if payload.startswith(b"\xff\xd8\xff"):
        return "image/jpeg"
    if payload[:4] == b"RIFF" and payload[8:12] == b"WEBP":
        return "image/webp"
    if payload[:4] == b"GIF8":
        return "image/gif"
    return None


class Issue:
    def __init__(self, severity, code, message):
        self.severity = severity
        self.code = code
        self.message = message

    def as_dict(self):
        return {"severity": self.severity, "code": self.code, "message": self.message}

    def __repr__(self):  # pragma: no cover - debugging aid
        return "[%s] %s: %s" % (self.severity, self.code, self.message)


class Doctor:
    def __init__(self, path):
        self.path = str(path)
        self.doc, self.binary = read_glb(path)
        self.issues = []
        self.fixed = []
        self.stats = {}

    # ---------- reporting ----------
    def issue(self, severity, code, message):
        self.issues.append(Issue(severity, code, message))

    # ---------- structural checks ----------
    def check_accessors(self):
        doc = self.doc
        for i, a in enumerate(doc.get("accessors", [])):
            try:
                accessor_layout(doc, i)
            except ValueError as exc:
                self.issue("error", "ACCESSOR_LAYOUT", "accessor %d: %s" % (i, exc))
                continue
            vi = a.get("bufferView")
            if vi is None:
                continue
            try:
                buffer_view_slice(doc, self.binary, vi)
            except ValueError as exc:
                self.issue("error", "BUFFERVIEW_BOUNDS", "accessor %d: %s" % (i, exc))
                continue
            a2, fmt, comp_size, width, count = accessor_layout(doc, i)
            element = comp_size * width
            try:
                accessor_values(doc, self.binary, i) if count <= 200000 else None
            except ValueError as exc:
                self.issue("error", "ACCESSOR_READS_OUT_OF_VIEW",
                           "accessor %d: %s" % (i, exc))
        for i, view in enumerate(doc.get("bufferViews", [])):
            start = view.get("byteOffset", 0)
            length = view.get("byteLength", 0)
            if start < 0 or length < 0 or start + length > len(self.binary):
                self.issue("error", "BUFFERVIEW_BOUNDS",
                           "bufferView %d reads outside the BIN chunk" % i)

    def check_mesh_references(self):
        doc = self.doc
        meshes = doc.get("meshes", [])
        materials = doc.get("materials", [])
        nodes = doc.get("nodes", [])
        for ni, node in enumerate(nodes):
            mi = node.get("mesh")
            if mi is not None and not 0 <= mi < len(meshes):
                self.issue("error", "NODE_MESH_REF",
                           "node %d references missing mesh %d" % (ni, mi))
            skin = node.get("skin")
            if skin is not None and not 0 <= skin < len(doc.get("skins", [])):
                self.issue("error", "NODE_SKIN_REF",
                           "node %d references missing skin %d" % (ni, skin))
        for mi, mesh in enumerate(meshes):
            for pi, prim in enumerate(mesh.get("primitives", [])):
                attrs = prim.get("attributes", {})
                if "POSITION" not in attrs:
                    self.issue("error", "PRIMITIVE_NO_POSITION",
                               "mesh %d primitive %d has no POSITION attribute" % (mi, pi))
                for attr, ai in attrs.items():
                    if not isinstance(ai, int) or not 0 <= ai < len(doc.get("accessors", [])):
                        self.issue("error", "PRIMITIVE_ATTR_REF",
                                   "mesh %d primitive %d attribute %s references missing "
                                   "accessor %s" % (mi, pi, attr, ai))
                idx = prim.get("indices")
                if idx is not None:
                    if not 0 <= idx < len(doc.get("accessors", [])):
                        self.issue("error", "PRIMITIVE_INDEX_REF",
                                   "mesh %d primitive %d references missing index "
                                   "accessor %d" % (mi, pi, idx))
                    else:
                        try:
                            ct = doc["accessors"][idx].get("componentType")
                            if ct not in INDEX_COMPONENTS:
                                self.issue("error", "INDEX_COMPONENT_TYPE",
                                           "mesh %d primitive %d index accessor %d uses "
                                           "componentType %s (expected unsigned)" %
                                           (mi, pi, idx, ct))
                        except Exception:
                            pass
                mat = prim.get("material")
                if mat is not None and not 0 <= mat < len(materials):
                    self.issue("error", "PRIMITIVE_MATERIAL_REF",
                               "mesh %d primitive %d references missing material %d" %
                               (mi, pi, mat))
                if prim.get("mode", 4) != 4:
                    self.issue("info", "PRIMITIVE_MODE",
                               "mesh %d primitive %d uses non-triangle mode %d" %
                               (mi, pi, prim.get("mode", 4)))

    def check_node_hierarchy(self):
        doc = self.doc
        nodes = doc.get("nodes", [])
        parent = {}
        for i, node in enumerate(nodes):
            for child in node.get("children", []):
                if not isinstance(child, int) or not 0 <= child < len(nodes):
                    self.issue("error", "NODE_CHILD_REF",
                               "node %d has out-of-range child %r" % (i, child))
                    continue
                if child in parent:
                    self.issue("error", "NODE_MULTIPLE_PARENTS",
                               "node %d is referenced by more than one parent" % child)
                parent[child] = i
        WHITE, GRAY = 0, 1
        color = [WHITE] * len(nodes)

        def visit(i):
            if color[i] == GRAY:
                self.issue("error", "NODE_CYCLE", "node hierarchy contains a cycle at %d" % i)
                return
            if color[i] != WHITE:
                return
            color[i] = GRAY
            for child in nodes[i].get("children", []):
                if isinstance(child, int) and 0 <= child < len(nodes):
                    visit(child)
            color[i] = 2

        for i in range(len(nodes)):
            visit(i)

    def check_skins_and_animations(self):
        doc = self.doc
        nodes = doc.get("nodes", [])
        accessors = doc.get("accessors", [])
        for si, skin in enumerate(doc.get("skins", [])):
            joints = skin.get("joints", [])
            for j in joints:
                if not isinstance(j, int) or not 0 <= j < len(nodes):
                    self.issue("error", "SKIN_JOINT_REF",
                               "skin %d references missing joint node %r" % (si, j))
            ibm = skin.get("inverseBindMatrices")
            if ibm is not None:
                if not 0 <= ibm < len(accessors):
                    self.issue("error", "SKIN_IBM_REF",
                               "skin %d references missing inverseBindMatrices accessor" % si)
                else:
                    acc = accessors[ibm]
                    if acc.get("type") != "MAT4" or acc.get("count") != len(joints):
                        self.issue("error", "SKIN_IBM_LAYOUT",
                                   "skin %d inverseBindMatrices must be MAT4 x %d joints" %
                                   (si, len(joints)))
        for ai, anim in enumerate(doc.get("animations", [])):
            channels = anim.get("channels", [])
            samplers = anim.get("samplers", [])
            for ci, channel in enumerate(channels):
                target = channel.get("target", {})
                if not 0 <= target.get("node", -1) < len(nodes):
                    self.issue("error", "ANIM_TARGET_NODE",
                               "animation %d channel %d targets missing node %s" %
                               (ai, ci, target.get("node")))
                si = channel.get("sampler")
                if si is not None and not 0 <= si < len(samplers):
                    self.issue("error", "ANIM_SAMPLER_REF",
                               "animation %d channel %d references missing sampler %d" %
                               (ai, ci, si))
            for si, sampler in enumerate(samplers):
                inp = sampler.get("input")
                if inp is not None and 0 <= inp < len(accessors):
                    acc = accessors[inp]
                    if acc.get("type") != "SCALAR":
                        self.issue("error", "ANIM_INPUT_TYPE",
                                   "animation %d sampler %d input must be SCALAR" % (ai, si))
                    elif acc.get("min") is not None and acc.get("max") is not None:
                        if acc["min"][0] > acc["max"][0]:
                            self.issue("error", "ANIM_INPUT_RANGE",
                                       "animation %d sampler %d input min > max" % (ai, si))
            if not samplers:
                self.issue("warning", "ANIM_NO_SAMPLERS",
                           "animation %d has no samplers" % ai)
        self.stats["animations"] = len(doc.get("animations", []))
        self.stats["skins"] = len(doc.get("skins", []))

    def check_geometry(self):
        doc = self.doc
        binary = self.binary
        total_triangles = 0
        total_vertices = 0
        for mi, mesh in enumerate(doc.get("meshes", [])):
            for pi, prim in enumerate(mesh.get("primitives", [])):
                attrs = prim.get("attributes", {})
                pos_index = attrs.get("POSITION")
                if not isinstance(pos_index, int) or \
                        not 0 <= pos_index < len(doc.get("accessors", [])):
                    continue
                try:
                    positions = accessor_values(doc, binary, pos_index)
                except ValueError as exc:
                    self.issue("error", "POSITION_UNREADABLE",
                               "mesh %d primitive %d: %s" % (mi, pi, exc))
                    continue
                acc = doc["accessors"][pos_index]
                vertex_count = len(positions)
                total_vertices += vertex_count
                if acc.get("min") is None or acc.get("max") is None:
                    self.issue("error", "POSITION_MINMAX_MISSING",
                               "mesh %d primitive %d: POSITION accessor %d has no "
                               "min/max bounds" % (mi, pi, pos_index))
                if not all(finite_vec(p) for p in positions):
                    self.issue("error", "POSITION_NON_FINITE",
                               "mesh %d primitive %d: POSITION contains NaN or infinity" %
                               (mi, pi))
                mode = prim.get("mode", 4)
                idx_index = prim.get("indices")
                indices = None
                if idx_index is not None and isinstance(idx_index, int) and \
                        0 <= idx_index < len(doc.get("accessors", [])):
                    try:
                        indices = accessor_values(doc, binary, idx_index)
                    except ValueError as exc:
                        self.issue("error", "INDEX_UNREADABLE",
                                   "mesh %d primitive %d: %s" % (mi, pi, exc))
                if indices is not None:
                    bad = sum(1 for v in indices
                              if not isinstance(v, int) or v < 0 or v >= vertex_count)
                    if bad:
                        self.issue("error", "INDEX_OUT_OF_RANGE",
                                   "mesh %d primitive %d: %d indices reference missing "
                                   "vertices (vertex count %d)" %
                                   (mi, pi, bad, vertex_count))
                    if mode == 4:
                        total_triangles += len(indices) // 3
                elif mode == 4:
                    total_triangles += vertex_count // 3
                if "NORMAL" not in attrs:
                    self.issue("warning", "NORMAL_MISSING",
                               "mesh %d primitive %d: no NORMAL attribute" % (mi, pi))
                if "TEXCOORD_0" not in attrs:
                    self.issue("info", "UV_MISSING",
                               "mesh %d primitive %d: no TEXCOORD_0 (untextured)" %
                               (mi, pi))
        self.stats.update({"triangles": total_triangles, "vertices": total_vertices,
                           "meshes": len(doc.get("meshes", [])),
                           "nodes": len(doc.get("nodes", []))})

    def check_images(self):
        doc = self.doc
        views = doc.get("bufferViews", [])
        images = doc.get("images", [])
        total_bytes = 0
        mime_hist = {}
        missing_mime = 0
        for i, image in enumerate(images):
            vi = image.get("bufferView")
            if vi is not None:
                try:
                    _, length, _ = buffer_view_slice(doc, self.binary, vi)
                    total_bytes += length
                except ValueError as exc:
                    self.issue("error", "IMAGE_VIEW_BOUNDS",
                               "image %d: %s" % (i, exc))
            mime = image.get("mimeType")
            if image.get("uri") is None and mime is None:
                missing_mime += 1
                self.issue("error", "IMAGE_MIME_MISSING",
                           "image %d: embedded image has no mimeType" % i)
            elif mime:
                mime_hist[mime] = mime_hist.get(mime, 0) + 1
        largest = 0
        for image in images:
            vi = image.get("bufferView")
            if isinstance(vi, int) and 0 <= vi < len(views):
                largest = max(largest, views[vi].get("byteLength", 0))
        if images and total_bytes > 64 * 1024 * 1024:
            self.issue("warning", "IMAGE_PAYLOAD_HUGE",
                       "embedded images total %.1f MB; phone imports may fail" %
                       (total_bytes / (1024 * 1024),))
        if largest > 16 * 1024 * 1024:
            self.issue("warning", "IMAGE_SINGLE_HUGE",
                       "largest embedded image is %.1f MB" % (largest / (1024 * 1024),))
        self.stats.update({"images": len(images), "imageBytes": total_bytes,
                           "imageMime": mime_hist,
                           "imagesMissingMime": missing_mime})

    def check_materials(self):
        doc = self.doc
        materials = doc.get("materials", [])
        textures = doc.get("textures", [])
        images = doc.get("images", [])
        for ti, texture in enumerate(textures):
            src = texture.get("source")
            if src is not None and not 0 <= src < len(images):
                self.issue("error", "TEXTURE_IMAGE_REF",
                           "texture %d references missing image %d" % (ti, src))
        for mi, material in enumerate(materials):
            pbr = material.get("pbrMetallicRoughness", {})
            for key in ("baseColorTexture", "metallicRoughnessTexture"):
                tex = pbr.get(key)
                if tex is not None and not 0 <= tex.get("index", -1) < len(textures):
                    self.issue("error", "MATERIAL_TEXTURE_REF",
                               "material %d %s references missing texture" % (mi, key))
            for key in ("normalTexture", "occlusionTexture", "emissiveTexture"):
                tex = material.get(key)
                if tex is not None and not 0 <= tex.get("index", -1) < len(textures):
                    self.issue("error", "MATERIAL_TEXTURE_REF",
                               "material %d %s references missing texture" % (mi, key))
        self.stats["materials"] = len(materials)

    def diagnose(self):
        try:
            self.check_accessors()
            self.check_mesh_references()
            self.check_node_hierarchy()
            self.check_skins_and_animations()
            self.check_geometry()
            self.check_images()
            self.check_materials()
        except ValueError as exc:
            self.issue("error", "STRUCTURE", str(exc))
        return self

    # ---------- repairs ----------
    def fix_position_minmax(self):
        doc = self.doc
        fixed = 0
        for ai, acc in enumerate(doc.get("accessors", [])):
            if acc.get("type") != "VEC3" or acc.get("componentType") != 5126:
                continue
            if acc.get("min") is not None and acc.get("max") is not None:
                continue
            # Only compute bounds for POSITION accessors (those referenced as such).
            if not any(acc is doc["accessors"][p["attributes"]["POSITION"]]
                       for m in doc.get("meshes", [])
                       for p in m.get("primitives", [])
                       if isinstance(p.get("attributes", {}).get("POSITION"), int)):
                continue
            try:
                values = accessor_values(doc, self.binary, ai)
            except ValueError:
                continue
            clean = [p for p in values if finite_vec(p)]
            if not clean:
                continue
            mins = [min(p[i] for p in clean) for i in range(3)]
            maxs = [max(p[i] for p in clean) for i in range(3)]
            acc["min"] = [float(v) for v in mins]
            acc["max"] = [float(v) for v in maxs]
            fixed += 1
        if fixed:
            self.fixed.append("computed POSITION min/max for %d accessor(s)" % fixed)
        return fixed

    def fix_image_mime_types(self):
        doc = self.doc
        fixed = 0
        for image in doc.get("images", []):
            if image.get("uri") is not None or image.get("mimeType"):
                continue
            vi = image.get("bufferView")
            if not isinstance(vi, int) or not 0 <= vi < len(doc.get("bufferViews", [])):
                continue
            try:
                start, length, _ = buffer_view_slice(doc, self.binary, vi)
            except ValueError:
                continue
            mime = sniff_image_mime(bytes(self.binary[start:start + min(length, 64)]))
            if mime:
                image["mimeType"] = mime
                fixed += 1
        if fixed:
            self.fixed.append("sniffed mimeType for %d embedded image(s)" % fixed)
        return fixed

    def _append_accessor(self, values, component_type, value_type, target=None):
        """Append a packed accessor + bufferView at the end of BIN. Returns index."""
        width = TYPE_WIDTH[value_type]
        blob = bytearray()
        if component_type == 5126:  # floats (normals)
            for v in values:
                blob += struct.pack("<" + "f" * width, *[float(x) for x in v])
        else:
            comp = {5121: "B", 5123: "H", 5125: "I"}[component_type]
            for v in values:
                if value_type == "SCALAR":
                    blob += struct.pack("<" + comp, int(v))
                else:
                    blob += struct.pack("<" + comp * width, *[int(x) for x in v])
        offset = len(self.binary)
        offset += (-offset) % 4
        self.binary[len(self.binary):offset] = b"\x00" * (offset - len(self.binary))
        self.binary += blob
        view = {"buffer": 0, "byteOffset": offset, "byteLength": len(blob)}
        if target is not None:
            view["target"] = target
        self.doc.setdefault("bufferViews", []).append(view)
        accessor = {"bufferView": len(self.doc["bufferViews"]) - 1,
                    "componentType": component_type,
                    "count": len(values),
                    "type": value_type}
        if value_type == "VEC3" and component_type == 5126:
            accessor["min"] = [float(min(v[i] for v in values)) for i in range(3)]
            accessor["max"] = [float(max(v[i] for v in values)) for i in range(3)]
        self.doc.setdefault("accessors", []).append(accessor)
        return len(self.doc["accessors"]) - 1

    def fix_normals(self):
        doc = self.doc
        fixed = 0
        for mesh in doc.get("meshes", []):
            for prim in mesh.get("primitives", []):
                attrs = prim.get("attributes", {})
                if "NORMAL" in attrs:
                    continue
                pos_index = attrs.get("POSITION")
                if not isinstance(pos_index, int) or \
                        not 0 <= pos_index < len(doc.get("accessors", [])):
                    continue
                try:
                    positions = accessor_values(doc, self.binary, pos_index)
                except ValueError:
                    continue
                mode = prim.get("mode", 4)
                if mode != 4:
                    continue
                idx_index = prim.get("indices")
                if idx_index is not None:
                    try:
                        tri_indices = accessor_values(doc, self.binary, idx_index)
                    except ValueError:
                        continue
                else:
                    tri_indices = list(range(len(positions)))
                normals = [[0.0, 0.0, 0.0] for _ in positions]
                for t in range(0, len(tri_indices) - 2, 3):
                    i0, i1, i2 = tri_indices[t], tri_indices[t + 1], tri_indices[t + 2]
                    if not (0 <= i0 < len(positions) and 0 <= i1 < len(positions)
                            and 0 <= i2 < len(positions)):
                        continue
                    p0, p1, p2 = positions[i0], positions[i1], positions[i2]
                    if not (finite_vec(p0) and finite_vec(p1) and finite_vec(p2)):
                        continue
                    ux, uy, uz = (p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2])
                    vx, vy, vz = (p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2])
                    nx = uy * vz - uz * vy
                    ny = uz * vx - ux * vz
                    nz = ux * vy - uy * vx
                    for j in (i0, i1, i2):
                        normals[j][0] += nx
                        normals[j][1] += ny
                        normals[j][2] += nz
                out = []
                for n in normals:
                    length = math.sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2])
                    if length < 1e-12:
                        out.append([0.0, 0.0, 1.0])
                    else:
                        out.append([n[0] / length, n[1] / length, n[2] / length])
                accessor = self._append_accessor(out, 5126, "VEC3", target=34962)
                attrs["NORMAL"] = accessor
                fixed += 1
        if fixed:
            self.fixed.append("computed area-weighted smooth NORMAL for %d primitive(s)" %
                              fixed)
        return fixed

    def fix_invalid_triangles(self):
        doc = self.doc
        fixed = 0
        for mesh in doc.get("meshes", []):
            for prim in mesh.get("primitives", []):
                if prim.get("mode", 4) != 4:
                    continue
                idx_index = prim.get("indices")
                pos_index = prim.get("attributes", {}).get("POSITION")
                if not isinstance(pos_index, int):
                    continue
                try:
                    positions = accessor_values(doc, self.binary, pos_index)
                except ValueError:
                    continue
                finite = [finite_vec(p) for p in positions]
                vertex_count = len(positions)
                if idx_index is not None:
                    try:
                        indices = accessor_values(doc, self.binary, idx_index)
                    except ValueError:
                        continue
                else:
                    indices = list(range(len(positions)))
                if len(indices) % 3:
                    indices = indices[: len(indices) - len(indices) % 3]
                kept = []
                dropped = 0
                for t in range(0, len(indices), 3):
                    tri = indices[t:t + 3]
                    ok = all(isinstance(v, int) and 0 <= v < vertex_count and finite[v]
                             for v in tri)
                    if ok:
                        kept.extend(tri)
                    else:
                        dropped += 1
                if not dropped:
                    continue
                new_accessor = self._append_accessor(kept, 5125, "SCALAR", target=34963)
                prim["indices"] = new_accessor
                fixed += dropped
                self.fixed.append("dropped %d invalid triangle(s) (out-of-range/non-finite)"
                                  % dropped)
        if fixed:
            pass  # per-primitive messages already recorded
        return fixed

    def fix_non_finite_positions(self):
        doc = self.doc
        fixed = 0
        for mesh in doc.get("meshes", []):
            for prim in mesh.get("primitives", []):
                pos_index = prim.get("attributes", {}).get("POSITION")
                if not isinstance(pos_index, int) or \
                        not 0 <= pos_index < len(doc.get("accessors", [])):
                    continue
                try:
                    positions = accessor_values(doc, self.binary, pos_index)
                except ValueError:
                    continue
                if all(finite_vec(p) for p in positions):
                    continue
                clean = [[float(v) if math.isfinite(float(v)) else 0.0 for v in p]
                         for p in positions]
                accessor = self._append_float3_accessor(clean)
                prim["attributes"]["POSITION"] = accessor
                fixed += 1
        if fixed:
            self.fixed.append("zeroed NaN/inf components in %d POSITION accessor(s)"
                              % fixed)
        return fixed

    def _append_float3_accessor(self, values):
        blob = bytearray()
        for v in values:
            blob += struct.pack("<3f", float(v[0]), float(v[1]), float(v[2]))
        offset = len(self.binary)
        pad = (-offset) % 4
        self.binary += b"\x00" * pad
        offset += pad
        self.binary += blob
        view = {"buffer": 0, "byteOffset": offset, "byteLength": len(blob),
                "target": 34962}
        self.doc.setdefault("bufferViews", []).append(view)
        accessor = {"bufferView": len(self.doc["bufferViews"]) - 1,
                    "componentType": 5126, "count": len(values),
                    "type": "VEC3",
                    "min": [float(min(v[i] for v in values)) for i in range(3)],
                    "max": [float(max(v[i] for v in values)) for i in range(3)]}
        self.doc.setdefault("accessors", []).append(accessor)
        return len(self.doc["accessors"]) - 1

    def apply_fixes(self):
        self.fix_non_finite_positions()
        self.fix_invalid_triangles()
        self.fix_position_minmax()
        self.fix_image_mime_types()
        self.fix_normals()
        # Re-diagnose the repaired document so the report reflects reality.
        self.issues = []
        self.binary_check = None
        fresh = Doctor.__new__(Doctor)
        fresh.path = self.path
        fresh.doc = self.doc
        fresh.binary = self.binary
        fresh.issues = []
        fresh.fixed = []
        fresh.stats = {}
        fresh.diagnose()
        self.issues = fresh.issues
        self.stats = fresh.stats
        return self

    # ---------- output ----------
    def remaining_errors(self):
        return [i for i in self.issues if i.severity == "error"]

    def report_dict(self):
        return {
            "path": self.path,
            "stats": self.stats,
            "issues": [i.as_dict() for i in self.issues],
            "fixed": self.fixed,
            "errors": len(self.remaining_errors()),
            "warnings": len([i for i in self.issues if i.severity == "warning"]),
        }

    def print_report(self):
        print("GLB doctor: %s" % self.path)
        stats = self.stats
        print("  meshes=%d nodes=%d vertices=%d triangles=%d materials=%d images=%d" % (
            stats.get("meshes", 0), stats.get("nodes", 0),
            stats.get("vertices", 0), stats.get("triangles", 0),
            stats.get("materials", 0), stats.get("images", 0)))
        if stats.get("imageBytes"):
            print("  embedded image bytes: %.2f MB (%s)" % (
                stats["imageBytes"] / (1024 * 1024),
                ", ".join("%s x%d" % (k, v) for k, v in
                          sorted(stats.get("imageMime", {}).items())) or "no mime types"))
        if self.fixed:
            print("  repaired:")
            for line in self.fixed:
                print("    - %s" % line)
        counts = {}
        for issue in self.issues:
            counts[issue.severity] = counts.get(issue.severity, 0) + 1
        order = {"error": 0, "warning": 1, "info": 2}
        for severity in sorted(counts, key=lambda s: order.get(s, 3)):
            print("  %s (%d):" % (severity.upper(), counts[severity]))
            for issue in self.issues:
                if issue.severity == severity:
                    print("    - %s: %s" % (issue.code, issue.message))
        if not self.issues:
            print("  clean: no defects detected")


def main(argv=None):
    parser = argparse.ArgumentParser(description="Diagnose and safely repair GLB 2.0 files.")
    parser.add_argument("model")
    parser.add_argument("--fix", metavar="OUT.glb",
                        help="apply safe repairs and write the result to OUT.glb")
    parser.add_argument("--json", metavar="REPORT.json", help="also write a JSON report")
    args = parser.parse_args(argv)

    try:
        doctor = Doctor(args.model).diagnose()
    except ValueError as exc:
        print("GLB doctor: %s is not a readable GLB: %s" % (args.model, exc),
              file=sys.stderr)
        return 2

    if args.fix:
        doctor.apply_fixes()
        write_glb(args.fix, doctor.doc, doctor.binary)
        print("GLB doctor: wrote repaired model to %s" % args.fix)

    doctor.print_report()
    if args.json:
        Path(args.json).write_text(json.dumps(doctor.report_dict(), indent=2),
                                   encoding="utf-8")
    return 1 if doctor.remaining_errors() else 0


if __name__ == "__main__":
    sys.exit(main())
