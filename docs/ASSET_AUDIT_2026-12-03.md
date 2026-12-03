# Asset audit — 3 December 2026 (independent)

**Base commit:** `d9cedc9` (`integration/avatarforge-renderer-port`) · **Branch:** `audit/asset-gate-v2`
**Scope:** all 12 remote heads, every committed GLB, the `af_vertex` contract, and one headless
generation run of the procedural pipeline.
**Device:** none. Nothing in this document is device-verified. No claim below is labelled
`REAL + VERIFIED` on hardware.

## 1. Method

- Fetched all 12 heads (`git fetch --depth=1 origin '+refs/heads/*:refs/remotes/origin/*'`).
- Per branch: file count, every `.glb`/`.gltf`, presence of the `(1,0,0)` tangent fallback in
  `af_engine.cpp`, presence of `uint16_t joints[4]` in `afcore.h`, presence of any asset gate.
- Deduplicated assets by Git blob SHA and measured each with `tools/glb_audit.py`.
- Built `afcore` from source on the host and ran every host test in
  `avatarforge-engine/src/test/cpp`.
- Ran the engine headlessly (`af_engine_create` → `af_engine_run_all` → `af_engine_export_glb`)
  and audited the GLB it produced.

## 2. Branch findings

| Finding | Evidence |
|---|---|
| `main` contains no engine at all — 20 files, no native code, no GLBs | `git ls-tree -r origin/main` |
| 11 code branches, **9 distinct `af_engine.cpp` variants** | md5 of the file per branch |
| Every code branch contains the `(1,0,0)` tangent fallback; none generates tangents | `grep 'v.tangent\[0\] = 1.0f'` per branch |
| No branch gates committed assets | no `glb_audit`, no asset workflow |
| Integration head moved `fa3f6f8` → `d9cedc9` during this work (another agent active) | branch timestamps |

## 3. Asset findings (10 unique blobs)

| Asset | Verts | Skins | Clips | Morphs | Images | Max influences | Branches |
|---|---|---|---|---|---|---|---|
| `female.glb` | 3,014 | 0 | 0 | 7 (body sliders) | 0 | 0 | 11 |
| `mylove_complete` / `mylove_true` / `mylove_preview` (one blob) | 3,014 | 0 | 0 | 7 | 1 | 0 | arena/4509a507 |
| `mylove_complete_textured` | 3,014 | 0 | 0 | 7 | 1 | 0 | arena/4509a507 |
| `rigged_test_figure.glb` | 240 | 1 | 3 | 0 | 0 | 1 | 4 |
| `humanoid_motion_pack.glb` | 384 | 1 | 5 | 0 | 0 | 1 | 4 |
| `AvatarForgeSkeleton.glb` | 24 | 1 | 15 | 52 | 0 | 1 | arena/089497bd |
| `CliplessRigged.glb` | 8 | 1 | 0 | 0 | 1 | 1 | arena/089497bd |
| `CesiumMan.glb` | 3,273 | 1 | 1 | 0 | 1 | 4 | arena/089497bd |
| `Fox.glb` | 1,728 | 1 | 3 | 0 | 1 | 4 | arena/089497bd |
| `AnimatedMorphCube.glb` | 24 | 0 | 1 | 2 | 0 | 0 | arena/089497bd |

**No first-party body is skinned.** The only 4-influence assets are third-party Khronos samples.
The only 52-morph asset is a 24-vertex test harness. "Textured" means one image on an unrigged mesh.

## 4. The `af_vertex` contract (measured, not assumed)

88 bytes exactly: `pos` 12 + `normal` 12 + `tangent` 16 + `uv` 8 + `color` 16 + `joints` 8
(`uint16[4]`) + `weights` 16 (`float[4]`) — `include/afcore.h:277`.

File stride is irrelevant to that number: the importer expands every file vertex into one
`af_vertex` (`af_glb_read.cpp:812-823`). A 32-byte file is normal.

## 5. Defect: tangents silently faked

`rebuildVertexBuffers` wrote `tangent = (1,0,0)`, `w = +1` for any mesh without a `TANGENT`
attribute. That basis is correct only for surfaces whose normal is exactly +Z. Every normal map
applied to any asset in section 3 therefore shaded incorrectly, with no error, no warning and no
test failure. Fixed on `audit/asset-gate-v2`; see `docs/HANDOVER_2026-12-03.md`.

## 6. What the procedural pipeline actually produces (measured)

A headless run (`seed=42`, female, 1.72 m, 28 y) on this commit:

```
verts=756158  indices=3005958  joints=71  blendshapes=52  materials=16  submeshes=12
export -> 74 MB GLB in 53 s (host, single-threaded, -O1)
```

Audited with `tools/glb_audit.py`:

| Property | Result |
|---|---|
| Tangents / normals on all 12 primitives | present (`G1` PASS) |
| Max influences per vertex | **4** (over 9,073,896 expanded vertices) |
| Weight sums | **0 of 9,073,896** out of tolerance |
| Joint indices | all within the 71-joint skin |
| Morph targets | **624** (52 ARKit channels × 12 primitives) |
| Hand/finger bones | **34** |
| Facial bones | 3 |
| Animation clips | 15 (idle, breathe, walk, jog, run, …) |
| Textures | 5 embedded (albedo, normal, rough/spec, …) |
| Gate verdict | PASS (0 blocking failures) |

**This corrects the previous audit.** The facial rig is not missing: 52 ARKit-compatible channels are
generated, baked and applied (`af_rig.h:18,33-36`, `af_engine.cpp:858-876`, `1188`). What is missing
is a *checked-in, device-verified* avatar — and quality evidence, not plumbing.

## 7. Limits of that evidence

- Numbers prove topology, rig, weights, morphs, textures and clips exist and are internally valid.
- They do **not** prove the avatar looks photoreal. No render was captured and no device was used.
- 756k vertices / 74 MB is far outside a phone frame budget; LOD and decimation are prerequisites,
  not polish.
- Host run only: no Android, no GPU, no thermal data.

## 8. Licensing (verified this date)

| Asset | Licence | Source |
|---|---|---|
| `Fox.glb` | Model CC0 (PixelMannen); rigging/animation CC-BY 4.0 (tomkranis); conversion CC-BY 4.0 (Asobo/scurest) | Khronos glTF-Sample-Assets README |
| `CesiumMan.glb` | CC-BY 4.0 **plus Cesium logo trademark** — logo makes it unsuitable for a product | same |
| `RiggedFigure.glb` | CC-BY 4.0 (Cesium) | same |
| `female.glb` | CC0 per source repo README at pinned revision; provenance and blob ID recorded in `THIRD_PARTY_NOTICES.md` | repo |

None of these is a photoreal human head. Any imported production avatar needs its own licence
clearance; Mixamo, Ready Player Me and MetaHuman terms were **not** verified here and must not be
assumed permissive.
