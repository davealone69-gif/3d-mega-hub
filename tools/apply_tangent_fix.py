#!/usr/bin/env python3
"""Port the generated-tangent fix to whichever branch you are on.

Line-number patches do not travel between these branches (the include block and file set differ per
branch), so this anchors on code instead: it edits only the three sites in rebuildVertexBuffers, and
it is idempotent - running it twice changes nothing.

    python3 tools/apply_tangent_fix.py            # apply to the repo containing this script
    python3 tools/apply_tangent_fix.py --check    # report what would change, edit nothing
    python3 tools/apply_tangent_fix.py --root DIR # repo root, when running from elsewhere
Exit 0 when the fix is present (applied now or already), 1 when an anchor is missing.
"""
import argparse, os, shutil, sys

TANGENT_HEADER = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..",
                              "avatarforge-engine", "src", "main", "cpp", "src", "af_tangent.h")

ENGINE_REL = os.path.join("avatarforge-engine", "src", "main", "cpp", "src", "af_engine.cpp")

INCLUDE_ANCHOR = '#include "af_rig.h"'
INCLUDE_ADD = '#include "af_rig.h"\n#include "af_tangent.h"'

ASSIGN_ANCHOR = "    out.assign(n, af_vertex{});"
ASSIGN_ADD = """    out.assign(n, af_vertex{});
    /* Meshes that arrive without a TANGENT attribute get a real basis derived from their UVs,
       once per rebuild. Previously every such vertex received (1,0,0) with handedness +1, which
       is only a tangent for surfaces whose normal is +Z, so any normal map lit incorrectly and
       did so silently. Empty when the mesh already carries tangents. */
    std::vector<Vec4> generatedTangents;
    if (m.tangents.size() != n && !m.uvs.empty() && !m.indices.empty()) {
        af::computeTangents(m.positions, m.normals, m.uvs, m.indices, &generatedTangents);
    }"""

OLD_FALLBACK = """        } else {
            v.tangent[0] = 1.0f; v.tangent[3] = 1.0f;
        }"""
NEW_FALLBACK = """        } else if (generatedTangents.size() == n) {
            v.tangent[0] = generatedTangents[i].x; v.tangent[1] = generatedTangents[i].y;
            v.tangent[2] = generatedTangents[i].z; v.tangent[3] = generatedTangents[i].w;
        } else {
            /* No UVs or no indices at all: a stable perpendicular is still better than a fixed
               +X that is wrong for every face not looking down -Z. */
            const Vec3 fb = af::perpendicularTo(nrm.normalizedOr(Vec3(0, 1, 0)));
            v.tangent[0] = fb.x; v.tangent[1] = fb.y; v.tangent[2] = fb.z; v.tangent[3] = 1.0f;
        }"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args()
    root = os.path.abspath(a.root)
    engine = os.path.join(root, ENGINE_REL)
    if not os.path.isfile(engine):
        print("error: not an engine checkout: %s" % engine)
        return 1

    src = open(engine, encoding="utf-8").read()
    header = os.path.normpath(os.path.join(root, "avatarforge-engine/src/main/cpp/src/af_tangent.h"))
    steps = []

    if "#include \"af_tangent.h\"" in src and "generatedTangents" in src:
        print("already patched: %s" % engine)
        return 0 if os.path.isfile(header) or a.check else 1

    if INCLUDE_ANCHOR not in src:
        print("error: anchor missing: %s" % INCLUDE_ANCHOR)
        return 1
    if ASSIGN_ANCHOR not in src:
        print("error: anchor missing: rebuildVertexBuffers assignment")
        return 1
    if OLD_FALLBACK not in src:
        print("error: the (1,0,0) fallback is not in this file - it may already be fixed differently; "
              "inspect before applying")
        return 1

    new = src.replace(INCLUDE_ANCHOR, INCLUDE_ADD, 1)
    new = new.replace(ASSIGN_ANCHOR, ASSIGN_ADD, 1)
    new = new.replace(OLD_FALLBACK, NEW_FALLBACK, 1)
    steps = ["include af_tangent.h", "compute tangents once per rebuild", "use generated tangents"]

    print(("would apply: " if a.check else "applying: ") + ", ".join(steps))
    if a.check:
        return 0
    if not os.path.isfile(header):
        print("error: af_tangent.h not found next to af_engine.cpp: %s" % header)
        return 1
    open(engine, "w", encoding="utf-8").write(new)
    print("patched %s" % engine)
    return 0


if __name__ == "__main__":
    sys.exit(main())
