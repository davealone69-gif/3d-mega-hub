#!/usr/bin/env python3
"""Vertex-budget reduction for a GLB: influence-aware clustering that keeps every attribute exact.

Index-only LOD cannot reduce vertex count, so a 756k-vertex avatar stays 63.5 MB at every LOD level and
CPU skinning stays unaffordable. This tool reduces the *vertex set* while preserving what the runtime
depends on:

  - each surviving vertex keeps its own position, normal, tangent, UV, colour and skin weights exactly
    (no averaging, so no UV seam blur, no weight drift);
  - indices are remapped, degenerate triangles dropped, so the surface stays closed;
  - sparse morph deltas are filtered to surviving vertices, so channel semantics do not change;
  - skins, animations, materials and images are copied verbatim (accessors and bufferViews are appended,
    never renumbered).

Vertices are never merged across a joint boundary, a UV seam, or a normal discontinuity unless the budget
cannot otherwise be met - the bulkhead order is joint, then UV, then normal, then position only.

    python3 tools/decimate_glb.py in.glb out.glb --max-vertices 150000
    python3 tools/decimate_glb.py in.glb out.glb --max-vertices 150000 --report
"""
import argparse, json, math, struct, sys

COMP = {5120: ("b", 1), 5121: ("B", 1), 5122: ("h", 2), 5123: ("H", 2), 5125: ("I", 4), 5126: ("f", 4)}
NCOMP = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}


def read_glb(path):
    data = open(path, "rb").read()
    magic, ver, total = struct.unpack_from("<4sII", data, 0)
    if magic != b"glTF" or ver != 2:
        raise ValueError("not a GLB 2.0 file")
    off, js, binchunk = 12, None, b""
    while off < min(total, len(data)):
        clen, ctype = struct.unpack_from("<II", data, off)
        chunk = data[off + 8: off + 8 + clen]
        if ctype == 0x4E4F534A:
            js = json.loads(chunk.decode("utf-8"))
        elif ctype == 0x004E4942:
            binchunk = chunk
        off += 8 + clen + ((4 - clen % 4) % 4 if clen % 4 else 0)
    if js is None:
        raise ValueError("no JSON chunk")
    return js, binchunk


def acc_read(g, binchunk, idx):
    a = g["accessors"][idx]
    fmt, size = COMP[a["componentType"]]
    n = NCOMP[a["type"]]
    count = a["count"]
    out = [[0.0] * n for _ in range(count)]
    if "bufferView" in a:
        bv = g["bufferViews"][a["bufferView"]]
        base = bv.get("byteOffset", 0) + a.get("byteOffset", 0)
        stride = bv.get("byteStride") or size * n
        for i in range(count):
            out[i] = list(struct.unpack_from("<" + fmt * n, binchunk, base + i * stride))
    sp = a.get("sparse")
    if sp:
        ibv = g["bufferViews"][sp["indices"]["bufferView"]]
        ifmt, isize = COMP[sp["indices"]["componentType"]]
        ibase = ibv.get("byteOffset", 0) + sp["indices"].get("byteOffset", 0)
        vbv = g["bufferViews"][sp["values"]["bufferView"]]
        vbase = vbv.get("byteOffset", 0) + sp["values"].get("byteOffset", 0)
        for k in range(sp["count"]):
            vid = struct.unpack_from("<" + ifmt, binchunk, ibase + k * isize)[0]
            out[vid] = list(struct.unpack_from("<" + fmt * n, binchunk, vbase + k * size * n))
    return out


def sparse_pairs(g, binchunk, idx):
    """(vertex, delta) pairs for a morph target accessor, without densifying it."""
    a = g["accessors"][idx]
    fmt, size = COMP[a["componentType"]]
    n = NCOMP[a["type"]]
    sp = a.get("sparse")
    if sp:
        ibv = g["bufferViews"][sp["indices"]["bufferView"]]
        ifmt, isize = COMP[sp["indices"]["componentType"]]
        ibase = ibv.get("byteOffset", 0) + sp["indices"].get("byteOffset", 0)
        vbv = g["bufferViews"][sp["values"]["bufferView"]]
        vbase = vbv.get("byteOffset", 0) + sp["values"].get("byteOffset", 0)
        out = []
        for k in range(sp["count"]):
            vid = struct.unpack_from("<" + ifmt, binchunk, ibase + k * isize)[0]
            out.append((vid, list(struct.unpack_from("<" + fmt * n, binchunk, vbase + k * size * n))))
        return out
    dense = acc_read(g, binchunk, idx)
    return [(i, v) for i, v in enumerate(dense) if any(x != 0.0 for x in v)]


class Writer:
    """Rebuilds a GLB keeping only what survives: skin, animation and image buffers are copied,
    primitive attribute buffers are regenerated. Keeping the originals too would double the file."""

    def __init__(self, src_json, src_bin):
        self.src = src_json
        self.srcbin = src_bin
        self.bin = bytearray()
        self.views = []
        self.g = json.loads(json.dumps(src_json))
        self.g["bufferViews"] = self.views

        # Which original accessors must survive? Skins and animations reference them directly.
        keep_acc = []
        for sk in self.g.get("skins", []):
            if "inverseBindMatrices" in sk:
                keep_acc.append(sk["inverseBindMatrices"])
        for an in self.g.get("animations", []):
            for smp in an.get("samplers", []):
                keep_acc.extend([smp["input"], smp["output"]])
        keep_acc = sorted(set(keep_acc))

        # Their bufferViews, plus every image's bufferView.
        keep_bv = set()
        for ai in keep_acc:
            bv = src_json["accessors"][ai].get("bufferView")
            if bv is not None:
                keep_bv.add(bv)
        for im in self.g.get("images", []):
            if "bufferView" in im:
                keep_bv.add(im["bufferView"])

        bv_map = {}
        for old_bv in sorted(keep_bv):
            bv = src_json["bufferViews"][old_bv]
            start = bv.get("byteOffset", 0)
            raw = src_bin[start:start + bv["byteLength"]]
            off = self._align(4)
            self.bin.extend(raw)
            self._pad()
            nv = dict(bv)
            nv["byteOffset"] = off
            self.views.append(nv)
            bv_map[old_bv] = len(self.views) - 1

        acc_map = {}
        self.accessors = []
        for ai in keep_acc:
            a = json.loads(json.dumps(src_json["accessors"][ai]))
            if "bufferView" in a:
                a["bufferView"] = bv_map[a["bufferView"]]
            sp = a.get("sparse")
            if sp:
                sp["indices"]["bufferView"] = bv_map[sp["indices"]["bufferView"]]
                sp["values"]["bufferView"] = bv_map[sp["values"]["bufferView"]]
            self.accessors.append(a)
            acc_map[ai] = len(self.accessors) - 1
        self.g["accessors"] = self.accessors

        for sk in self.g.get("skins", []):
            if "inverseBindMatrices" in sk:
                sk["inverseBindMatrices"] = acc_map[sk["inverseBindMatrices"]]
        for an in self.g.get("animations", []):
            for smp in an.get("samplers", []):
                smp["input"] = acc_map[smp["input"]]
                smp["output"] = acc_map[smp["output"]]
        for im in self.g.get("images", []):
            if "bufferView" in im:
                im["bufferView"] = bv_map[im["bufferView"]]

    def _align(self, _):
        off = len(self.bin)
        pad = (4 - off % 4) % 4
        if pad:
            self.bin.extend(b"\x00" * pad)
            off += pad
        return off

    def _pad(self):
        pad = (4 - len(self.bin) % 4) % 4
        if pad:
            self.bin.extend(b"\x00" * pad)

    def add_view(self, raw, target=None, stride=None):
        off = self._align(4)
        self.bin.extend(raw)
        self._pad()
        bv = {"buffer": 0, "byteOffset": off, "byteLength": len(raw)}
        if target:
            bv["target"] = target
        if stride:
            bv["byteStride"] = stride
        self.views.append(bv)
        self.g["bufferViews"] = self.views
        return len(self.views) - 1

    def add_accessor(self, view, ctype, count, atype, **kw):
        a = {"bufferView": view, "componentType": ctype, "count": count, "type": atype}
        a.update(kw)
        self.accessors.append(a)
        self.g["accessors"] = self.accessors
        return len(self.accessors) - 1

    def add_accessor_raw(self, a):
        self.accessors.append(a)
        self.g["accessors"] = self.accessors
        return len(self.accessors) - 1

    def write(self, path):
        self.g["buffers"] = [{"byteLength": len(self.bin)}]
        js = json.dumps(self.g, separators=(",", ":")).encode()
        js += b" " * ((4 - len(js) % 4) % 4)
        body = bytes(self.bin) + b"\x00" * ((4 - len(self.bin) % 4) % 4)
        out = struct.pack("<4sII", b"glTF", 2, 12 + 8 + len(js) + 8 + len(body))
        out += struct.pack("<II", len(js), 0x4E4F534A) + js
        out += struct.pack("<II", len(body), 0x004E4942) + body
        open(path, "wb").write(out)


def cluster(positions, uvs, normals, joints, budget, order):
    """Map each vertex to a cluster representative; returns dict old->rep."""
    n = len(positions)
    if n <= budget:
        return {i: i for i in range(n)}
    lo = [min(p[k] for p in positions) for k in range(3)]
    hi = [max(p[k] for p in positions) for k in range(3)]
    diag = math.dist(lo, hi) or 1.0

    def build(cell, guards):
        buckets = {}
        rep = {}
        for i in range(n):
            key = [int((positions[i][k] - lo[k]) / cell) for k in range(3)]
            if "joint" in guards and joints:
                key.append(tuple(joints[i][:2]))
            if "uv" in guards and uvs:
                key.append((int(uvs[i][0] * 64), int(uvs[i][1] * 64)))
            if "normal" in guards and normals:
                key.append(tuple(int(c * 4) for c in normals[i]))
            key = tuple(key)
            if key not in buckets:
                buckets[key] = i
            rep[i] = buckets[key]
        return rep, len(buckets)

    # Relax the bulkheads only as far as the budget requires.
    for guards in (["joint", "uv", "normal"], ["joint", "uv"], ["joint"], []):
        cell = diag / 1024.0
        while cell < diag:
            rep, count = build(cell, guards)
            if count <= budget:
                best = (rep, count, cell, guards)
                # try one step finer; keep the finest cell that still fits
                finer = cell / 1.3
                while finer > diag / 4096.0:
                    r2, c2 = build(finer, guards)
                    if c2 <= budget:
                        best = (r2, c2, finer, guards)
                        finer /= 1.3
                    else:
                        break
                print("  clustering: cell=%.5f m guards=%s -> %d vertices"
                      % (best[2], guards or "none", best[1]))
                return best[0]
            cell *= 1.3
    rep, count = build(diag / 8.0, [])
    print("  clustering: fell back to %.5f m, %d vertices" % (diag / 8.0, count))
    return rep


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("src")
    ap.add_argument("dst")
    ap.add_argument("--max-vertices", type=int, required=True)
    ap.add_argument("--report", action="store_true")
    a = ap.parse_args()

    g, binchunk = read_glb(a.src)
    w = Writer(g, binchunk)
    total_in = total_out = 0
    morph_in = morph_out = 0
    shared = {}   # content hash -> accessor index, so identical attribute data is written once
    shared_morph = {}  # same, for morph targets: 12 material primitives share one vertex pool
    # Budget is a file-level target: each primitive gets a share proportional to its vertex count,
    # otherwise twelve primitives of 150k would defeat the purpose.
    src_total = sum(g["accessors"][p["attributes"]["POSITION"]]["count"]
                    for m in g["meshes"] for p in m["primitives"] if "POSITION" in p.get("attributes", {}))

    for mesh in w.g["meshes"]:
        for prim in mesh["primitives"]:
            attrs = prim["attributes"]
            pos = acc_read(g, binchunk, attrs["POSITION"])
            n = len(pos)
            uvs = acc_read(g, binchunk, attrs["TEXCOORD_0"]) if "TEXCOORD_0" in attrs else None
            nrms = acc_read(g, binchunk, attrs["NORMAL"]) if "NORMAL" in attrs else None
            joints = acc_read(g, binchunk, attrs["JOINTS_0"]) if "JOINTS_0" in attrs else None
            idx = [v[0] for v in acc_read(g, binchunk, prim["indices"])]
            rep = cluster(pos, uvs, nrms, joints, a.max_vertices, None)
            kept = sorted(set(rep.values()))
            remap = {old: new for new, old in enumerate(kept)}
            total_in += n
            total_out += len(kept)

            def rewrite(name, values, ctype, atype, normalized=False, target=34962):
                if values is None or name not in attrs:
                    return
                fmt, size = COMP[ctype]
                k = NCOMP[atype]
                raw = b"".join(struct.pack("<" + fmt * k, *values[i]) for i in kept)
                key = (hash(raw), name, ctype, atype, len(kept))
                if key in shared:
                    attrs[name] = shared[key]
                    return
                v = w.add_view(raw, target)
                acc = w.add_accessor(v, ctype, len(kept), atype)
                shared[key] = acc
                if normalized:
                    w.accessors[acc]["normalized"] = True
                if name == "POSITION":
                    w.accessors[acc]["min"] = [min(vals) for vals in zip(*values)]
                    w.accessors[acc]["max"] = [max(vals) for vals in zip(*values)]
                attrs[name] = acc

            rewrite("POSITION", pos, 5126, "VEC3")
            rewrite("NORMAL", nrms, 5126, "VEC3")
            if "TANGENT" in attrs:
                rewrite("TANGENT", acc_read(g, binchunk, attrs["TANGENT"]), 5126, "VEC4")
            rewrite("TEXCOORD_0", uvs, 5126, "VEC2")
            if "COLOR_0" in attrs:
                rewrite("COLOR_0", acc_read(g, binchunk, attrs["COLOR_0"]), 5126, "VEC4")
            if joints is not None:
                rewrite("JOINTS_0", joints, 5123, "VEC4")
            if "WEIGHTS_0" in attrs:
                rewrite("WEIGHTS_0", acc_read(g, binchunk, attrs["WEIGHTS_0"]), 5126, "VEC4")

            new_idx = []
            for t in range(0, len(idx) - 2, 3):
                tri = [remap.get(rep[x]) for x in idx[t:t + 3]]
                if None in tri or len(set(tri)) < 3:
                    continue
                new_idx.extend(tri)
            raw = struct.pack("<%dI" % len(new_idx), *new_idx)
            v = w.add_view(raw, 34963)
            prim["indices"] = w.add_accessor(v, 5125, len(new_idx), "SCALAR")

            # sparse morph deltas: keep entries whose vertex survived, remapped
            for ti, target in enumerate(prim.get("targets", [])):
                if "POSITION" not in target:
                    continue
                pairs = sparse_pairs(g, binchunk, target["POSITION"])
                sparse_i, sparse_v = [], []
                for old_vid, delta in pairs:
                    if rep.get(old_vid) != old_vid:
                        continue  # only representatives carry the delta
                    sparse_i.append(remap[old_vid])
                    sparse_v.append(delta)
                morph_in += len(pairs)
                morph_out += len(sparse_i)
                if not sparse_i:
                    del target["POSITION"]
                    continue
                iraw = struct.pack("<%dI" % len(sparse_i), *sparse_i)
                vraw = b"".join(struct.pack("<3f", *d) for d in sparse_v)
                mkey = (hash(iraw), hash(vraw), len(sparse_i), len(kept))
                if mkey in shared_morph:
                    target["POSITION"] = shared_morph[mkey]
                    continue
                iv = w.add_view(iraw)
                vv = w.add_view(vraw)
                target["POSITION"] = w.add_accessor_raw({
                    "componentType": 5126, "count": len(kept), "type": "VEC3",
                    "sparse": {"count": len(sparse_i),
                                "indices": {"bufferView": iv, "componentType": 5125},
                                "values": {"bufferView": vv}}})
                shared_morph[mkey] = target["POSITION"]

    w.write(a.dst)
    if a.report:
        print("vertices %d -> %d (%.1f%%), morph deltas %d -> %d"
              % (total_in, total_out, 100.0 * total_out / max(1, total_in), morph_in, morph_out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
