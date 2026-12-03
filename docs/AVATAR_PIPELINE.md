# Avatar pipeline — decision, licensing, acceptance

**Date:** 3 December 2026 · **Status:** decision record + measured evidence · **Device:** none

## 1. Decision

**Procedural generation stays the parametric path. MakeHuman/MPFB2 is adopted as an offline
*authoring* source for the hero asset — not as runtime code and not as a linked dependency.**

The two are not in competition once licensing is read properly (§3): MPFB2's **output** is explicitly
free of any claim from the MakeHuman project, while its **code** is AGPL. Generating a GLB offline and
shipping only that GLB keeps the AGPL code out of the product entirely.

## 2. Evidence for procedural as the runtime path

Measured on this commit (`af_engine_create` → `af_engine_run_all` → `export_glb`):

```
756,158 verts · 1,001,986 tris · 71 joints · 52 ARKit channels · 5 texture maps · 15 clips
max 4 influences · 0 of 9,073,896 weight sums out of tolerance · all joint indices in range
74 MB GLB · 53 s on host
```

`REAL + VERIFIED` on host. What it proves: the rig, the weights, the morph machinery and the export are
real. What it does **not** prove: that the face looks human at one metre, or that it runs on a phone.
Both are `UNVERIFIED`.

## 3. Licensing, read rather than assumed

From `makehumancommunity/makehuman` `LICENSE.md` (read in full):

| Component | Licence | Consequence |
|---|---|---|
| MakeHuman **source code** (python, shaders, UI images) | **AGPL-3.0-or-later** | must not be linked into, or shipped with, the app; a network service built on it would also carry obligations |
| MakeHuman **bundled assets** (base mesh, proxies, targets, textures, clothes, poses) | **CC0-1.0** | usable and redistributable without attribution |
| **Output** (FBX/OBJ/DAE/MHX2 exports, MPFB integration output, script-generated data, renders) | **no claim by the project** | the exported avatar is ours to ship |
| Third-party assets from repositories | may differ | check per asset — this is the exception, not the rule |

`REAL + VERIFIED` for the quoted text. Note the trap: **"MPFB2 is CC0" is false as a statement about the
code.** The assets are CC0; the code is AGPL; the output is unencumbered. Anyone who ships the add-on
itself is in a different legal position from someone who ships an exported mesh.

MPFB2's own licence file was not readable at the expected path (`404`); treat its code licence as
`UNVERIFIED` until read. Anny remains **Apache-2.0** with a NOTICE obligation, per the compiler header.

## 4. Why not "just import a rigged GLB"

Already measured and recorded: the importer reads **no** morph targets (`grep -c morph af_glb_read.cpp`
→ 0) and renders a foreign skeleton static with joint count 0. A CC0 kit would therefore arrive as a
statue. Until that path is built (§6), an imported asset solves a problem the runtime cannot yet use.

## 5. Production avatar acceptance criteria

Both routes must satisfy the same bar. Measured, not intended:

1. Body geometry with clean edge loops at eyes, lips, nostrils, ears, fingers, toes.
2. Deformable skeleton; bind pose reproduces the rest mesh.
3. **Four influences maximum**, weights normalised (sum 1.0 ± 5e-3), every joint index in range.
4. Region-based weights — no single wrist bone driving metacarpals.
5. **≥52 facial morph channels on the actual face**, each finite at weight 1.0.
6. Jaw geometry, teeth, tongue, separate eyes, eye occlusion.
7. UV0 present; albedo, normal, roughness and at least one more map.
8. Separate hair material; garments sourced with their own licence.
9. Animation clips that bind by name and play.
10. LOD0 ≤150,000 vertices **with morphs and influences intact**.
11. Device: 30 fps p1 for 10 minutes on the SM-S921B, frame-time + memory + thermal captures.
12. Documented licence per component (`docs/ASSET_LICENCE_RECORD.md`).

Current state against this list: 1-4 `PARTIAL` on the procedural mesh, 5 `PARTIAL` (52 channels exist,
face quality unproven), 6 `PARTIAL` (3 facial bones only), 7 `PARTIAL` (5 maps, one shared 2048² atlas),
8 `MISSING`, 9 `REAL + VERIFIED` on host, 10 `MISSING`, 11 `BLOCKED`, 12 `PARTIAL`.

## 6. What must be built, in order

| # | Work | Blocked by |
|---|---|---|
| 1 | Influence-aware vertex reduction to ≤150k preserving morphs/weights | nothing — can be built and measured on host |
| 2 | Morph import for foreign GLBs (read `targets`, map names to channels) | needs engine work |
| 3 | Foreign skeleton adoption or retarget | needs engine work |
| 4 | Offline MPFB2 generation of one hero GLB, licence record per component | needs Blender ≥4.2 + MPFB2 data, not in this environment |
| 5 | Textures at portrait resolution; separate eye/hair sets | needs 4 |
| 6 | Device pass on SM-S921B | needs hardware |

## 7. Vertex budget — measured, not projected

`tools/decimate_glb.py` reduces the vertex set (influence-, UV- and normal-aware clustering; every
surviving vertex keeps its own attributes exactly; sparse morph deltas are filtered to survivors).

| | Source GLB | `--max-vertices 150000` |
|---|---|---|
| Unique vertices | 756,158 | **146,184** (−80.7 %) |
| Triangles | 1,001,986 | **123,154** (−87.7 %) |
| Morph targets | 52 per material primitive (624 total) | **unchanged** |
| Max influences | 4 | **4** |
| Weight sums out of tolerance | 0 | **0** |
| Skins / clips / images | 1 / 15 / 5 | **1 / 15 / 5** |
| File size | 74 MB | 44 MB |
| `--gate` | PASS | **PASS** |

`REAL + VERIFIED` for the numbers (host, `af_engine` export → decimator → `tools/glb_audit.py`). The
44 MB is now dominated by morph deltas (~16 MB) and five 2048² PNGs, not geometry — so the next budget
lever is texture compression (KTX2/Basis), not more decimation.

**Visual quality is `UNVERIFIED`:** 15 mm clustering with joint/UV/normal bulkheads is conservative, but
no frame has been rendered at 1 m and no device has drawn it.

### Size budget, measured end to end

| Stage | File | What changed |
|---|---|---|
| Engine export | **73.76 MB** | 756,158 verts, 52 morph targets per primitive |
| Vertex reduction | **45.0 MB** | 146,184 verts; **morph deltas were still duplicated once per material primitive** |
| + shared morph targets | **16.12 MB** | 624 targets → 52 shared accessors (−28 MB) |
| + KTX2/Basis textures | **15.04 MB** | 5 maps: 2.00 MB PNG → 0.93 MB ETC1S (−54 %) |

Composition of the 16.12 MB file: vertex attributes **10.04 MB** (62 %), morph deltas **2.53 MB** (16 %),
indices 1.41 MB (9 %), images 2.00 MB (12 %). After the KTX2 swap the images are 0.93 MB (6 %), so
**vertex data is now the dominant cost** — not textures, and not morphs.

Compressing textures was therefore worth ~1.1 MB of a 16 MB file. The 28 MB that mattered was duplicated
morph data, which no compression would have fixed.

**Two honest caveats on the KTX2 result.**
1. **Runtime cost:** the file declares `KHR_texture_basisu` as *required*, and this engine has no Basis
   Universal decoder. The file is smaller but **not loadable today** — a runtime decision, not a
   packaging one. The auditor reports it as `C3` WARN, never as a pass.
2. **Normal maps should not use ETC1S.** The normal map compressed 0.43 MB → 0.019 MB, a 96 % reduction
   that would visibly destroy surface detail. Correct treatment is **UASTC** for normals (~4× larger than
   ETC1S, still far smaller than PNG) and ETC1S only for albedo/roughness/occlusion. This run encoded
   everything with ETC1S to measure the size case, not to ship it.

## 8. Honest position

The repository does not contain a production humanoid, and nothing in this session creates one. What it
contains is: a working generator that produces the right *structure*, a measured cost problem, a written
licensing position that makes the MakeHuman output path legitimate, and the acceptance bar that any
candidate must clear. The next falsifiable step is item 1 — a ≤150k-vertex avatar with 52 intact morph
channels — because it can be measured here, without a phone.
