#!/usr/bin/env python3
"""GLB / rig / animation audit — pure stdlib, no network, no external deps.

Checks a .glb against the 3D-Mega-Hub asset constraints (charter section 2) and the
photoreal prerequisites. Emits machine JSON + a human report.

Usage: python3 glb_audit.py <file.glb> [--json out.json] [--md out.md] [--stride 88]
Exit code: 0 if no FAIL, 1 if any FAIL.
"""
import json, struct, sys, math, os

COMP = {5120: ("b", 1), 5121: ("B", 1), 5122: ("h", 2), 5123: ("H", 2), 5125: ("I", 4), 5126: ("f", 4)}
NCOMP = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT2": 4, "MAT3": 9, "MAT4": 16}

def load_glb(path):
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 12:
        raise ValueError("file shorter than GLB header")
    magic, version, length = struct.unpack_from("<4sII", data, 0)
    if magic != b"glTF":
        raise ValueError("not a GLB (bad magic %r)" % magic)
    if version != 2:
        raise ValueError("glTF container version %d, expected 2" % version)
    if length > len(data):
        raise ValueError("header length %d exceeds file size %d" % (length, len(data)))
    off, js, binch = 12, None, None
    while off < min(length, len(data)):
        clen, ctype = struct.unpack_from("<II", data, off)
        chunk = data[off + 8: off + 8 + clen]
        if ctype == 0x4E4F534A:
            js = json.loads(chunk.decode("utf-8"))
        elif ctype == 0x004E4942:
            binch = chunk
        off += 8 + clen + ((4 - clen % 4) % 4 if clen % 4 else 0)
    if js is None:
        raise ValueError("no JSON chunk")
    return js, binch or b"", len(data)

def read_accessor(g, binch, idx):
    acc = g["accessors"][idx]
    fmt, csize = COMP[acc["componentType"]]
    n = NCOMP[acc["type"]]
    count = acc["count"]
    out = []
    if "bufferView" not in acc:
        return [[0.0] * n for _ in range(count)]  # sparse-only / implicit zeros
    bv = g["bufferViews"][acc["bufferView"]]
    base = bv.get("byteOffset", 0) + acc.get("byteOffset", 0)
    stride = bv.get("byteStride") or (csize * n)
    if base + stride * (count - 1) + csize * n > len(binch):
        raise ValueError("accessor %d reads past BIN chunk" % idx)
    for i in range(count):
        o = base + i * stride
        out.append(list(struct.unpack_from("<" + fmt * n, binch, o)))
    return out

def accessor_bytes(acc):
    _, csize = COMP[acc["componentType"]]
    return csize * NCOMP[acc["type"]]

class Audit:
    def __init__(self, path):
        self.path = path
        self.checks = []
        self.g, self.bin, self.size = load_glb(path)

    def add(self, cid, check, result, label, detail, severity=None):
        sev = severity or {"PASS": "info", "WARN": "medium", "FAIL": "high", "INFO": "info"}[result]
        self.checks.append({"id": cid, "check": check, "result": result,
                            "label": label, "severity": sev, "detail": detail})

    def run(self, stride_expect=88):
        g, binch = self.g, self.bin
        # --- container ---------------------------------------------------
        self.add("C1", "GLB container valid (magic, version 2, declared length)",
                 "PASS", "REAL + VERIFIED", "%d bytes, glTF 2.0" % self.size)
        gen = g.get("asset", {}).get("generator", "unknown")
        self.add("C2", "Asset provenance recorded", "INFO", "REAL + VERIFIED",
                 "generator=%s, version=%s" % (gen, g.get("asset", {}).get("version")))
        ext_used = g.get("extensionsUsed", [])
        ext_req = g.get("extensionsRequired", [])
        risky = [e for e in ext_req
                 if any(k in e.lower() for k in ("draco", "meshopt", "ktx2", "basisu"))]
        if risky:
            self.add("C3", "Compressed/encoded extensions required by asset", "WARN", "PARTIAL",
                     "required=%s — runtime must decode these before upload; verify on device" % risky)
        else:
            self.add("C3", "No compression/encoding extension blocks plain loading", "PASS",
                     "REAL + VERIFIED", "extensionsUsed=%s" % (ext_used or "none"))
        # --- geometry & influences --------------------------------------
        meshes = g.get("meshes", [])
        skins = g.get("skins", [])
        total_verts = 0
        instance_verts = 0
        unique_pos = set()
        pool_counts = {}
        max_inf_seen = 0
        bad_sums = 0
        bad_joint_idx = 0
        verts_checked = 0
        prim_count = 0
        no_tangent = 0
        no_normal = 0
        morph_targets = 0
        observed_stride = set()
        # --- position sanity --------------------------------------------
        nan_pos = 0
        for mi, mesh in enumerate(meshes):
            for pi, prim in enumerate(mesh.get("primitives", [])):
                prim_count += 1
                attrs = prim.get("attributes", {})
                if "POSITION" not in attrs:
                    self.add("P1", "Every primitive carries POSITION", "FAIL", "MISSING",
                             "primitive %d/%d has no POSITION attribute and cannot be drawn" % (mi, pi))
                    continue
                pos = g["accessors"][attrs["POSITION"]]
                # Primitives may share one POSITION accessor; summing per primitive over-reports
                # the pool size 12x on a 12-material mesh. Count each unique pool once.
                unique_pos.add(attrs["POSITION"])
                instance_verts += pos["count"]
                if attrs["POSITION"] not in pool_counts:
                    pool_counts[attrs["POSITION"]] = pos["count"]
                    total_verts += pos["count"]
                if not ("NORMAL" in attrs):
                    no_normal += 1
                if not ("TANGENT" in attrs):
                    no_tangent += 1
                for k in ("targets",):
                    if k in prim:
                        morph_targets += len(prim["targets"])
                # measured per-vertex stride from the layout actually present
                s = 0
                for name, aidx in attrs.items():
                    if name.startswith("JOINTS_") or name.startswith("WEIGHTS_"):
                        continue
                    s += accessor_bytes(g["accessors"][aidx])
                joint_sets = [n for n in attrs if n.startswith("JOINTS_")]
                weight_sets = [n for n in attrs if n.startswith("WEIGHTS_")]
                if joint_sets:
                    jacc = g["accessors"][attrs["JOINTS_0"]]
                    wacc = g["accessors"][attrs["WEIGHTS_0"]]
                    jn = NCOMP[jacc["type"]]
                    # af_vertex stores joints as uint16[4] and weights as float[4]
                    s += jn * (2 if jacc["componentType"] in (5121, 5123) else 4)
                    s += jn * 4
                    if len(joint_sets) > 1:
                        self.add("S6", "Influence set count", "FAIL", "PARTIAL",
                                 "JOINTS_1 present: more than four influences per vertex, which the "
                                 "af_vertex 88-byte layout does not carry without a decision record")
                    jd = read_accessor(g, binch, attrs["JOINTS_0"])
                    wd = read_accessor(g, binch, attrs["WEIGHTS_0"])
                    norm = 1.0
                    if wacc["componentType"] == 5121:
                        norm = 255.0
                    elif wacc["componentType"] == 5123:
                        norm = 65535.0
                    njoints = len(skins[0]["joints"]) if skins else 0
                    for jv, wv in zip(jd, wd):
                        verts_checked += 1
                        nz = sum(1 for x in wv if x > 0)
                        max_inf_seen = max(max_inf_seen, nz)
                        tot = sum(wv) / norm
                        if abs(tot - 1.0) > 5e-3:
                            bad_sums += 1
                        if njoints and max(jv) >= njoints:
                            bad_joint_idx += 1
                observed_stride.add(s)
                for v in read_accessor(g, binch, attrs["POSITION"]):
                    if any((x != x) or math.isinf(x) for x in v):
                        nan_pos += 1
        if prim_count:
            self.add("G1", "Textured shading prerequisites (NORMAL, TANGENT)",
                     "PASS" if (no_normal == 0 and no_tangent == 0) else "WARN",
                     "REAL + VERIFIED" if (no_normal == 0 and no_tangent == 0) else "MISSING",
                     "%d/%d primitives lack NORMAL, %d/%d lack TANGENT — without tangents, normal maps "
                     "and the skin micro-normal layer cannot be evaluated correctly"
                     % (no_normal, prim_count, no_tangent, prim_count))
        if verts_checked:
            self.add("S1", "Influences per vertex ≤ 4 (af_vertex constraint)",
                     "PASS" if max_inf_seen <= 4 else "FAIL",
                     "REAL + VERIFIED" if max_inf_seen <= 4 else "PARTIAL",
                     "max non-zero influences observed = %d over %d vertices" % (max_inf_seen, verts_checked))
            pct = 100.0 * bad_sums / verts_checked
            self.add("S2", "Skin weights normalised (sum ≈ 1.0, tol 5e-3)",
                     "PASS" if pct < 0.5 else ("WARN" if pct < 5 else "FAIL"),
                     "REAL + VERIFIED" if pct < 0.5 else "PARTIAL",
                     "%d of %d vertices out of tolerance (%.2f%%)" % (bad_sums, verts_checked, pct))
            self.add("S3", "Joint indices within skin joint count",
                     "PASS" if bad_joint_idx == 0 else "FAIL",
                     "REAL + VERIFIED" if bad_joint_idx == 0 else "PARTIAL",
                     "%d vertices reference a joint index beyond the skin" % bad_joint_idx)
        # af_vertex (88 B) is the ENGINE buffer, not the file layout: the importer expands
        # whatever the file carries into one af_vertex per vertex. So a file that is smaller
        # than 88 B is normal and rigid; a mismatch matters only when the file claims skinning.
        if verts_checked == 0:
            self.add("S4", "File layout vs af_vertex (engine buffer, 88 B)",
                     "INFO", "REAL + VERIFIED",
                     "file per-vertex size %s; no skinning attributes present, so the engine expands "
                     "each vertex into af_vertex at import — rigid mesh, no deformation" % sorted(observed_stride))
        else:
            ok = observed_stride == {stride_expect}
            self.add("S4", "Skinned file layout vs af_vertex (88 B)",
                     "PASS" if ok else "WARN", "REAL + VERIFIED" if ok else "PARTIAL",
                     "file per-vertex size %s vs af_vertex %d B — engine expands at import, but a "
                     "skinned source that disagrees needs a documented decision, not a silent change"
                     % (sorted(observed_stride), stride_expect))
        if nan_pos:
            self.add("S5", "No NaN/Inf in POSITION", "FAIL", "PARTIAL", "%d bad vertices" % nan_pos)
        else:
            self.add("S5", "No NaN/Inf in POSITION", "PASS", "REAL + VERIFIED", "all vertices finite")
        # --- skins ------------------------------------------------------
        if not skins:
            self.add("R1", "Skeleton present", "FAIL", "MISSING",
                     "no skins in file — static mesh only, no rig to deform")
        else:
            for si, sk in enumerate(skins):
                ibm = "inverseBindMatrices" in sk
                self.add("R1.%d" % si, "Skin %d: inverseBindMatrices + joints" % si,
                         "PASS" if ibm else "FAIL",
                         "REAL + VERIFIED" if ibm else "MISSING",
                         "%d joints, IBM %s, skeleton root %s"
                         % (len(sk.get("joints", [])), "present" if ibm else "ABSENT", sk.get("skeleton")))
        # --- rig naming (informational, hands are a quality subsystem) ---
        names = [n.get("name", "") for n in g.get("nodes", [])]
        hand_hits = [n for n in names if any(k in n.lower() for k in
                    ("thumb", "index", "middle", "ring", "pinky", "palm", "hand", "wrist"))]
        facs_hits = [n for n in names if any(k in n.lower() for k in
                     ("jaw", "eye", "brow", "lip", "mouth", "tongue", "cheek"))]
        self.add("R2", "Hand articulation bones present", "PASS" if len(hand_hits) >= 20 else "WARN",
                 "PARTIAL", "%d finger/hand bones found (%s)" % (len(hand_hits), ", ".join(hand_hits[:8]) or "none"))
        self.add("R3", "Facial bones present", "PASS" if facs_hits else "WARN", "PARTIAL",
                 "%d facial bones found" % len(facs_hits))
        # --- morph targets ---------------------------------------------
        self.add("F1", "Facial expression morph targets", "PASS" if morph_targets >= 30 else "WARN",
                 "PARTIAL", "%d morph targets; ARKit-52-class coverage needs ≥52 named shapes "
                 "with a mapping table to indices" % morph_targets)
        # --- animation --------------------------------------------------
        anims = g.get("animations", [])
        if not anims:
            self.add("A1", "Animation channels present", "WARN", "MISSING", "no animations in file")
        else:
            node_total = len(g.get("nodes", []))
            broken = 0
            clips = []
            for ai, an in enumerate(anims):
                clips.append(an.get("name", "clip%d" % ai))
                for ch in an.get("channels", []):
                    t = ch.get("target", {})
                    if "node" in t and not (0 <= t["node"] < node_total):
                        broken += 1
                    smp = an["samplers"][ch["sampler"]]
                    for a in (smp["input"], smp["output"]):
                        if not (0 <= a < len(g["accessors"])):
                            broken += 1
            self.add("A1", "Animation channels target existing nodes/accessors",
                     "PASS" if broken == 0 else "FAIL",
                     "REAL + VERIFIED" if broken == 0 else "PARTIAL",
                     "%d clips (%s), %d broken references" % (len(anims), ", ".join(clips[:5]), broken))
        # --- morph target conformance -----------------------------------
        # A morph target must have exactly one element per vertex: same count, POSITION deltas as
        # VEC3. A stale or renumbered accessor passes every other check while making the face inert.
        bad_targets = []
        for mi, mesh in enumerate(meshes):
            for pi, prim in enumerate(mesh.get("primitives", [])):
                if "POSITION" not in prim.get("attributes", {}):
                    continue
                vcount = g["accessors"][prim["attributes"]["POSITION"]]["count"]
                for ti, tgt in enumerate(prim.get("targets", [])):
                    for attr, aidx in tgt.items():
                        a = g["accessors"][aidx]
                        want = "VEC3" if attr in ("POSITION", "NORMAL") else NCOMP.get(a["type"]) and a["type"]
                        if a["count"] != vcount or a["type"] != want:
                            bad_targets.append("prim %d target %d %s: count=%d type=%s (want %d/%s)"
                                               % (pi, ti, attr, a["count"], a["type"], vcount, want))
        self.add("F2", "Morph targets conform to the vertex count",
                 "PASS" if not bad_targets else "FAIL",
                 "REAL + VERIFIED" if not bad_targets else "PARTIAL",
                 bad_targets[0] if bad_targets else "every target matches its primitive's vertex count")
        BLOCKING.add("F2")

        # --- materials and textures -------------------------------------
        mats = g.get("materials", [])
        pbr = sum(1 for m in mats if "pbrMetallicRoughness" in m)
        self.add("M1", "PBR metallic-roughness materials", "PASS" if mats and pbr == len(mats) else "WARN",
                 "REAL + VERIFIED" if mats and pbr == len(mats) else "MISSING",
                 "%d materials, %d with pbrMetallicRoughness" % (len(mats), pbr))
        imgs = g.get("images", [])
        self.add("M2", "Albedo / normal / roughness textures embedded", "PASS" if len(imgs) >= 3 else "WARN",
                 "REAL + VERIFIED" if len(imgs) >= 3 else "MISSING",
                 "%d images in file — photoreal skin needs at least albedo, normal and roughness/"
                 "specular, plus a separate eye and hair set" % len(imgs))
        # --- summary ----------------------------------------------------
        fails = [c for c in self.checks if c["result"] == "FAIL"]
        warns = [c for c in self.checks if c["result"] == "WARN"]
        verdict = "BLOCKED" if fails else ("PARTIAL" if warns else "REAL + VERIFIED")
        return {"file": os.path.basename(self.path), "bytes": self.size,
                "generator": g.get("asset", {}).get("generator"),
                "meshes": len(meshes), "primitives": prim_count, "vertices": total_verts,
                "vertex_instances": instance_verts,
                "skins": len(skins), "animations": len(anims), "materials": len(mats),
                "images": len(imgs), "morph_targets": morph_targets,
                "max_influences": max_inf_seen, "observed_stride": sorted(observed_stride),
                "primitives_without_normal": no_normal, "primitives_without_tangent": no_tangent,
                "fails": len(fails), "warns": len(warns), "verdict": verdict,
                "checks": self.checks}

BLOCKING = {"C1", "P1", "S1", "S2", "S3", "S5", "S6", "A1"}


def gate_failures(result):
    return [c for c in result["checks"] if c["id"] in BLOCKING and c["result"] == "FAIL"]


# A contract gate asks "is this file structurally safe to commit". A kit-readiness profile asks
# "can this file satisfy the product's avatar requirements today". Conflating them is how a clean
# exit gets mistaken for a green light, so they are separate verdicts over the same measurements.
KIT_MIN_JOINTS = 40
KIT_MIN_MORPHS = 52
KIT_MIN_IMAGES = 4


def kit_failures(result):
    """Readiness failures for an authored/imported avatar kit. Blocking by design."""
    out = []
    if result["fails"] and any(c["id"] in BLOCKING and c["result"] == "FAIL" for c in result["checks"]):
        for c in result["checks"]:
            if c["id"] in BLOCKING and c["result"] == "FAIL":
                out.append("contract: %s - %s" % (c["id"], c["check"]))
    if result["skins"] < 1:
        out.append("no skin: an imported kit must be skinned, not a static mesh")
    if result["max_influences"] < 1 or result["max_influences"] > 4:
        out.append("influences=%d: the runtime reads exactly four; more are truncated on import"
                   % result["max_influences"])
    if result["morph_targets"] < KIT_MIN_MORPHS:
        out.append("morphs=%d: below the %d ARKit channels"
                   % (result["morph_targets"], KIT_MIN_MORPHS))
    if result["primitives_without_tangent"] > 0:
        out.append("tangents: %d primitive(s) carry none; the importer does not generate them from UVs"
                   % result["primitives_without_tangent"])
    if result["images"] < KIT_MIN_IMAGES:
        out.append("textures=%d: below the %d maps (albedo, normal, roughness, curvature)"
                   % (result["images"], KIT_MIN_IMAGES))
    if result["animations"] < 1:
        out.append("clips=0: no animation to prove the skeleton retargets")
    return out


def to_md(r):
    L = ["# GLB audit — %s" % r["file"], "",
         "**Verdict:** `%s` · %d FAIL · %d WARN · %d vertices · %d skins · %d clips · %d morph targets"
         % (r["verdict"], r["fails"], r["warns"], r["vertices"], r["skins"], r["animations"], r["morph_targets"]),
         "", "| ID | Check | Result | Label | Detail |", "|---|---|---|---|---|"]
    for c in r["checks"]:
        L.append("| %s | %s | %s | `%s` | %s |" % (c["id"], c["check"], c["result"], c["label"],
                                                    c["detail"].replace("|", "/")))
    return "\n".join(L) + "\n"

def _run_cli():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    if not args:
        print("usage: glb_audit.py <file.glb> [--json out.json] [--md out.md] [--stride 88] [--gate]")
        return 2
    op = {}
    for i, a in enumerate(sys.argv):
        if a in ("--json", "--md", "--stride") and i + 1 < len(sys.argv):
            op[a] = sys.argv[i + 1]
    if not os.path.isfile(args[0]):
        print("error: no such file: %s" % args[0])
        return 2
    try:
        a = Audit(args[0])
        res = a.run(int(op.get("--stride", 88)))
    except Exception as exc:  # malformed container: a diagnostic, never a traceback
        print("error: cannot audit %s: %s" % (args[0], exc))
        return 2
    if "--json" in op:
        json.dump(res, open(op["--json"], "w"), indent=1)
    if "--md" in op:
        open(op["--md"], "w").write(to_md(res))
    print(to_md(res))
    profile = "kit" if "kit" in sys.argv else ("contract" if "--gate" in sys.argv else "none")
    if profile == "kit":
        bad = kit_failures(res)
        for b in bad:
            print("KIT BLOCKING: %s" % b)
        print("kit readiness: %s" % ("PASS" if not bad else "FAIL (%d)" % len(bad)))
        return 1 if bad else 0
    if "--gate" in sys.argv:
        bad = gate_failures(res)
        for c in bad:
            print("BLOCKING FAIL %s: %s - %s" % (c["id"], c["check"], c["detail"]))
        return 1 if bad else 0
    return 0 if res["fails"] == 0 else 1


if __name__ == "__main__":
    sys.exit(_run_cli())
