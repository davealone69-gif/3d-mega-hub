#!/usr/bin/env python3
"""Tests for tools/decimate_glb.py: a budget reduction must not corrupt skin, morphs or indices.

Builds fixtures with test_glb_audit.build_glb, decimates them, and checks the invariants the runtime
depends on. Run: python3 tools/test_decimate_glb.py
"""
import json, os, struct, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from test_glb_audit import build_glb  # noqa: E402

DECIMATE = os.path.join(HERE, "decimate_glb.py")
AUDIT = os.path.join(HERE, "glb_audit.py")
fails = 0


def check(ok, what, detail=""):
    global fails
    print("%s  %-52s %s" % ("PASS" if ok else "FAIL", what, detail))
    if not ok:
        fails += 1


def load(path):
    d = open(path, "rb").read()
    jl = struct.unpack_from("<I", d, 12)[0]
    return json.loads(d[20:20 + jl])


def acc(g, binchunk, idx):
    a = g["accessors"][idx]
    n = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}[a["type"]]
    bv = g["bufferViews"][a["bufferView"]]
    base = bv.get("byteOffset", 0) + a.get("byteOffset", 0)
    fmt = {5126: "f", 5125: "I", 5123: "H"}[a["componentType"]]
    return [list(struct.unpack_from("<" + fmt * n, binchunk, base + i * 4 * n)) for i in range(a["count"])]


def main():
    tmp = tempfile.mkdtemp(prefix="decimate-tests-")
    src = os.path.join(tmp, "in.glb")
    dst = os.path.join(tmp, "out.glb")
    # 4 vertices, one skin, one morph target, tangents present
    open(src, "wb").write(build_glb(skin={}, tangent=True, morph=1, images=1, animation="good"))

    r = subprocess.run([sys.executable, DECIMATE, src, dst, "--max-vertices", "2"],
                       capture_output=True, text=True)
    check(r.returncode == 0, "decimator exits 0 on a valid asset", r.stderr.strip()[:60])

    g = load(dst)
    data = open(dst, "rb").read()
    jl = struct.unpack_from("<I", data, 12)[0]
    off = 20 + jl
    clen, ctype = struct.unpack_from("<II", data, off)
    binchunk = data[off + 8: off + 8 + clen]

    prim = g["meshes"][0]["primitives"][0]
    verts = g["accessors"][prim["attributes"]["POSITION"]]["count"]
    check(verts <= 2, "vertex count is within the budget", "verts=%d" % verts)

    idx = [v[0] for v in acc(g, binchunk, prim["indices"])]
    check(all(0 <= i < verts for i in idx), "every index is inside the new vertex range")
    tris = [tuple(idx[i:i + 3]) for i in range(0, len(idx) - 2, 3)]
    check(all(len(set(t)) == 3 for t in tris), "no degenerate triangles survive", "%d tris" % len(tris))

    if "WEIGHTS_0" in prim["attributes"]:
        w = acc(g, binchunk, prim["attributes"]["WEIGHTS_0"])
        sums = [sum(x) for x in w]
        check(all(abs(s - 1.0) < 5e-3 for s in sums), "surviving weights still sum to 1.0",
              "min=%.4f max=%.4f" % (min(sums), max(sums)))
        j = acc(g, binchunk, prim["attributes"]["JOINTS_0"])
        joints = g["skins"][0]["joints"]
        check(all(int(v) < len(joints) for row in j for v in row), "joint indices remain in range")

    check(len(g.get("skins", [])) == 1, "skin survives")
    check(len(g.get("animations", [])) == 1, "animation survives")
    check(len(g.get("images", [])) == 1, "image survives")

    # Primitives that share a vertex pool must also share their morph targets, or 12 materials
    # multiply the delta data 12 times (28 MB of the 45 MB in the real avatar).
    tgts = [t["POSITION"] for m in g["meshes"] for p_ in m["primitives"] for t in p_.get("targets", [])
            if "POSITION" in t]
    prims = [p_ for m in g["meshes"] for p_ in m["primitives"]]
    if len(prims) > 1 and tgts:
        check(len(set(tgts)) < len(tgts) or len(prims) == 1,
              "morph targets shared across primitives", "%d refs, %d unique" % (len(tgts), len(set(tgts))))

    # A budget at or above the vertex count must be a no-op: geometry survives untouched.
    dst2 = os.path.join(tmp, "out_whole.glb")
    subprocess.run([sys.executable, DECIMATE, src, dst2, "--max-vertices", "64"], check=True,
                   capture_output=True)
    g2 = load(dst2)
    d2 = open(dst2, "rb").read()
    prim2 = g2["meshes"][0]["primitives"][0]
    v2 = g2["accessors"][prim2["attributes"]["POSITION"]]["count"]
    i2 = g2["accessors"][prim2["indices"]]["count"]
    check(v2 == 4 and i2 == 6, "budget above the vertex count is a no-op", "verts=%d indices=%d" % (v2, i2))

    a = subprocess.run([sys.executable, AUDIT, dst, "--gate"], capture_output=True, text=True)
    check(a.returncode == 0, "auditor gate passes on the decimated output", "exit=%d" % a.returncode)

    print("\n%s (%d failure%s)" % ("ALL PASS" if not fails else "FAILED", fails, "" if fails == 1 else "s"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
