#!/usr/bin/env python3
"""Fixture matrix for tools/glb_audit.py.

Each case builds a GLB, runs the auditor as a subprocess exactly as CI does, and asserts the exit
code plus the result of specific checks. The point is that every rule is proven to fire on an asset
that breaks it, and that quality warnings never block a structurally valid asset.

    python3 tools/test_glb_audit.py [--keep DIR]
Exit 0 when every case behaves as specified.
"""
import argparse, json, os, struct, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
AUDIT = os.path.join(HERE, "glb_audit.py")
REPO = os.path.dirname(HERE)


def build_glb(*, positions=None, normals=True, uv=True, tangent=False, skin=None, extra_joint_set=False,
              morph=0, animation="none", images=0, extensions=None, include_position=True,
              nan=False, material=True):
    """Assemble a GLB from a small parameter set. Every option exists to break one rule."""
    blobs, views, accessors = [], [], []

    def add(data):
        off = sum(len(b) for b in blobs)
        pad = (4 - len(data) % 4) % 4
        blobs.append(data + b"\x00" * pad)
        return off, len(data)

    def view(data, target=None):
        off, ln = add(data)
        v = {"buffer": 0, "byteOffset": off, "byteLength": ln}
        if target:
            v["target"] = target
        views.append(v)
        return len(views) - 1

    def acc(v, ctype, count, atype, **kw):
        a = {"bufferView": v, "componentType": ctype, "count": count, "type": atype}
        a.update(kw)
        accessors.append(a)
        return len(accessors) - 1

    verts = positions if positions is not None else [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]
    n = len(verts)
    if nan:
        verts = list(verts)
        verts[1] = (float("nan"), 0.0, 0.0)
    pos_raw = b"".join(struct.pack("<3f", *v) for v in verts)
    attributes = {}
    if include_position:
        xs = [v[0] for v in verts if v[0] == v[0]]
        ys = [v[1] for v in verts]
        zs = [v[2] for v in verts]
        attributes["POSITION"] = acc(view(pos_raw, 34962), 5126, n, "VEC3",
                                     min=[min(xs), min(ys), min(zs)], max=[max(xs), max(ys), max(zs)])
    else:
        view(pos_raw, 34962)
    if normals:
        attributes["NORMAL"] = acc(view(b"".join(struct.pack("<3f", 0, 0, 1) for _ in range(n)), 34962),
                                   5126, n, "VEC3")
    if tangent:
        attributes["TANGENT"] = acc(
            view(b"".join(struct.pack("<4f", 1, 0, 0, 1) for _ in range(n)), 34962), 5126, n, "VEC4")
    if uv:
        attributes["TEXCOORD_0"] = acc(
            view(b"".join(struct.pack("<2f", i / max(1, n - 1), 0.0) for i in range(n)), 34962),
            5126, n, "VEC2")
    if skin is not None:
        joints = [skin.get("joints", [0, 1, 0, 0])] * n
        weights = [skin.get("weights", [0.6, 0.4, 0.0, 0.0])] * n
        attributes["JOINTS_0"] = acc(view(b"".join(struct.pack("<4H", *j) for j in joints)), 5123,
                                     n, "VEC4")
        attributes["WEIGHTS_0"] = acc(view(b"".join(struct.pack("<4f", *w) for w in weights)),
                                      5126, n, "VEC4")
        if extra_joint_set:
            attributes["JOINTS_1"] = acc(view(b"".join(struct.pack("<4H", 0, 0, 0, 0) for _ in range(n))),
                                         5123, n, "VEC4")
            attributes["WEIGHTS_1"] = acc(view(b"".join(struct.pack("<4f", 0, 0, 0, 0) for _ in range(n))),
                                          5126, n, "VEC4")
    idx = acc(view(struct.pack("<6H", 0, 1, 2, 0, 2, 3), 34963), 5123, 6, "SCALAR")

    primitive = {"attributes": attributes, "indices": idx}
    if material:
        primitive["material"] = 0
    if morph:
        targets = []
        for _ in range(morph):
            targets.append({"POSITION": acc(view(b"".join(struct.pack("<3f", 0, 0, 0.01) for _ in range(n))),
                                            5126, n, "VEC3")})
        primitive["targets"] = targets

    nodes = [{"name": "Body", "mesh": 0}]
    skins = []
    if skin is not None:
        nodes += [{"name": "Bone_Hips"}, {"name": "Bone_Spine"}]
        nodes[0]["skin"] = 0
        ibm = acc(view(struct.pack("<16f", 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1) * 2), 5126, 2, "MAT4")
        skins = [{"joints": [1, 2], "inverseBindMatrices": ibm, "skeleton": 1}]

    animations = []
    if animation != "none":
        target_node = 1 if animation == "good" else 99
        t_in = acc(view(struct.pack("<2f", 0.0, 1.0)), 5126, 2, "SCALAR", min=[0.0], max=[1.0])
        t_out = acc(view(struct.pack("<8f", 0, 0, 0, 1, 0, 0, 0, 0)), 5126, 2, "VEC4")
        animations = [{"name": "Idle", "channels": [{"sampler": 0, "target": {"node": target_node, "path": "rotation"}}],
                       "samplers": [{"input": t_in, "output": t_out, "interpolation": "LINEAR"}]}]

    imgs = []
    for _ in range(images):
        imgs.append({"bufferView": view(b"\x89PNG\r\n\x1a\n"), "mimeType": "image/png"})

    doc = {"asset": {"version": "2.0", "generator": "glb_audit fixture matrix"},
           "scene": 0, "scenes": [{"nodes": [0]}], "nodes": nodes,
           "meshes": [{"name": "Mesh", "primitives": [primitive]}],
           "accessors": accessors, "bufferViews": views,
           "buffers": [{"byteLength": sum(len(b) for b in blobs)}]}
    if skins:
        doc["skins"] = skins
    if animations:
        doc["animations"] = animations
    if imgs:
        doc["images"] = imgs
    if material:
        doc["materials"] = [{"name": "Skin", "pbrMetallicRoughness": {"metallicFactor": 0.0, "roughnessFactor": 0.5}}]
    if extensions:
        doc["extensionsUsed"] = extensions
        doc["extensionsRequired"] = extensions

    js = json.dumps(doc, separators=(",", ":")).encode()
    js += b" " * ((4 - len(js) % 4) % 4)
    body = b"".join(blobs)
    out = struct.pack("<4sII", b"glTF", 2, 12 + 8 + len(js) + 8 + len(body))
    out += struct.pack("<II", len(js), 0x4E4F534A) + js
    out += struct.pack("<II", len(body), 0x004E4942) + body
    return out


# name, build kwargs, expected gate exit, {check id: expected result}
CASES = [
    ("rigid_valid_mesh", dict(), 0, {"S4": "INFO", "G1": "WARN", "S1": None}),
    ("skinned_four_influences", dict(skin={}), 0, {"S1": "PASS", "S2": "PASS", "S3": "PASS", "R1.0": "PASS"}),
    ("weights_do_not_sum_to_one", dict(skin={"weights": [0.3, 0.2, 0.0, 0.0]}), 1, {"S2": "FAIL"}),
    ("joint_index_beyond_skin", dict(skin={"joints": [0, 7, 0, 0]}), 1, {"S3": "FAIL"}),
    ("more_than_four_influences", dict(skin={}, extra_joint_set=True), 1, {"S6": "FAIL"}),
    ("nan_in_position", dict(nan=True), 1, {"S5": "FAIL"}),
    ("animation_targets_missing_node", dict(animation="broken"), 1, {"A1": "FAIL"}),
    ("primitive_without_position", dict(include_position=False), 1, {"P1": "FAIL"}),
    ("compressed_extension_required", dict(extensions=["KHR_draco_mesh_compression"]), 0, {"C3": "WARN"}),
    ("textured_without_tangents", dict(images=3), 0, {"G1": "WARN", "M2": "PASS"}),
    ("facial_morph_coverage", dict(morph=52), 0, {"F1": "PASS"}),
]


def run_case(tmp, name, kwargs, want_exit, want_checks):
    path = os.path.join(tmp, name + ".glb")
    with open(path, "wb") as f:
        f.write(build_glb(**kwargs))
    jpath = os.path.join(tmp, name + ".json")
    proc = subprocess.run([sys.executable, AUDIT, path, "--gate", "--json", jpath, "--md", os.path.join(tmp, name + ".md")],
                          capture_output=True, text=True)
    ok = proc.returncode == want_exit
    detail = "exit=%d (want %d)" % (proc.returncode, want_exit)
    if proc.returncode not in (0, 1):
        ok = False
        detail += " stderr=%r" % proc.stderr.strip()[:80]
    if ok and os.path.isfile(jpath):
        res = json.load(open(jpath))
        got = {c["id"]: c["result"] for c in res["checks"]}
        for cid, want in want_checks.items():
            if want is None:
                continue
            if cid not in got:
                ok = False
                detail += "; %s absent" % cid
            elif got[cid] != want:
                ok = False
                detail += "; %s=%s (want %s)" % (cid, got[cid], want)
    print("%s  %-34s %s" % ("PASS" if ok else "FAIL", name, detail))
    return ok


KIT_CASES = [
    ("kit_ready", dict(skin={}, tangent=True, morph=52, images=4, animation="good"), 0, ""),
    ("kit_no_tangents", dict(skin={}, tangent=False, morph=52, images=4, animation="good"), 1, "tangents"),
    ("kit_thirty_morphs", dict(skin={}, tangent=True, morph=30, images=4, animation="good"), 1, "morphs="),
    ("kit_one_texture", dict(skin={}, tangent=True, morph=52, images=1, animation="good"), 1, "textures="),
    ("kit_static_mesh", dict(tangent=True, morph=52, images=4, animation="good"), 1, "no skin"),
    ("kit_eight_influences", dict(skin={}, extra_joint_set=True, tangent=True, morph=52, images=4,
                                  animation="good"), 1, "contract:"),
]


def run_kit_case(tmp, name, kwargs, want_exit, want_msg):
    path = os.path.join(tmp, name + ".glb")
    with open(path, "wb") as f:
        f.write(build_glb(**kwargs))
    proc = subprocess.run([sys.executable, AUDIT, path, "--profile", "kit"], capture_output=True, text=True)
    ok = proc.returncode == want_exit
    detail = "exit=%d (want %d)" % (proc.returncode, want_exit)
    if want_msg and want_msg not in proc.stdout:
        ok = False
        detail += "; missing %r" % want_msg
    print("%s  %-34s %s" % ("PASS" if ok else "FAIL", name, detail))
    return ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--keep", default=None, help="write fixtures to this directory instead of a temp one")
    a = ap.parse_args()
    tmp = a.keep or tempfile.mkdtemp(prefix="glb-fixtures-")
    os.makedirs(tmp, exist_ok=True)
    failures = 0
    for name, kwargs, want_exit, want_checks in CASES:
        if not run_case(tmp, name, kwargs, want_exit, want_checks):
            failures += 1

    for name, kwargs, want_exit, want_msg in KIT_CASES:
        if not run_kit_case(tmp, name, kwargs, want_exit, want_msg):
            failures += 1

    # Malformed input is a diagnostic, never a traceback.
    bad = os.path.join(tmp, "not_a_glb.bin")
    open(bad, "wb").write(b"not a glb at all")
    r = subprocess.run([sys.executable, AUDIT, bad, "--gate"], capture_output=True, text=True)
    ok = r.returncode == 2 and "error:" in r.stdout and "Traceback" not in r.stderr
    print("%s  %-34s exit=%d" % ("PASS" if ok else "FAIL", "malformed_file_is_diagnostic", r.returncode))
    failures += 0 if ok else 1

    r = subprocess.run([sys.executable, AUDIT, os.path.join(tmp, "absent.glb")], capture_output=True, text=True)
    ok = r.returncode == 2 and "no such file" in r.stdout
    print("%s  %-34s exit=%d" % ("PASS" if ok else "FAIL", "missing_file_is_diagnostic", r.returncode))
    failures += 0 if ok else 1

    # The repository's own bundled asset must stay committable: warnings only, no blocking failure.
    real = os.path.join(REPO, "app/src/main/assets/models/female.glb")
    if os.path.isfile(real):
        r = subprocess.run([sys.executable, AUDIT, real, "--gate"], capture_output=True, text=True)
        ok = r.returncode == 0
        print("%s  %-34s exit=%d" % ("PASS" if ok else "FAIL", "bundled_female_glb_not_blocked", r.returncode))
        failures += 0 if ok else 1

    print("\n%s (%d case%s failed)  fixtures: %s" % ("ALL PASS" if not failures else "FAILED", failures,
                                                     "" if failures == 1 else "s", tmp))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
