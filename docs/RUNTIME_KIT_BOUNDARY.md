# Runtime kit boundary — what the loader owes the engine

**Date:** 3 December 2026 · **Author:** independent asset auditor · **Status:** interface contract, no code
**Companion:** `docs/KIT_COMPATIBILITY_SPIKE.md`, `docs/ASSET_AUDIT_2026-12-03.md`

The CC0 spike reported a local bundle of 19,158 base vertices, 55 bones, 125 joint groups, 52 facial and
48 body morphs. That branch is **not on the remote**, so none of those numbers have been independently
verified here. What *is* verifiable is the bundle format the compiler writes, and therefore exactly what
a loader must produce. This document is that contract, so the loader work and the engine work can
proceed without guessing at each other's assumptions.

## 1. Bundle format, measured from the compiler

From `tools/compile_cc0_human_kit.py` on `arena/4509a507`:

```
MAGIC = b"AFHKIT01"
header:  magic(8) | meta_len u32 | gpu_verts u32 | gpu_indices u32 | morph_count u32
meta:    JSON (names, counts, quantization scale)
verts:   per vertex  <fffffI>  px py pz u v base_vid             = 24 B
skin:    per vertex  <HHHHHHHH> joint0..3 u16, weight0..3 unorm16 = 16 B
indices: u32[]
morphs:  per target   count u32, then count × <Hhhh> vid u16, dx dy dz int16   (8 B per delta)
```

Four consequences that decide the loader's obligations:

1. **No normals and no tangents.** The bundle carries position, UV and a base-vertex index only.
   Both must be generated at load.
2. **Weights are unorm16**, normalised before quantisation (`w × 65535`). Rounding means the four
   weights will not sum to exactly 1.0 in float; the engine's own runtime validator rejects
   `sum < 0.99`, so the loader *must* renormalise, not just divide by 65535.
3. **Morph deltas are sparse and quantised** at 1/100,000 m per LSB (±327.67 mm range). The loader must
   read `quantization_meters_per_lsb` from the meta block rather than hard-coding it.
4. **The skeleton is not stored as a hierarchy.** The compiler embeds `joint-*` cube vertex index
   groups so joint centres follow the morph deformation, computed at load by centroid. There is no bone
   tree, no bind pose and no inverse bind matrices in the bundle. The loader must construct all three.

## 2. What the loader must emit

The engine consumes one `af_vertex` per vertex, exactly 88 bytes
(`pos` 12 + `normal` 12 + `tangent` 16 + `uv` 8 + `color` 16 + `joints` 8 + `weights` 16). From the
bundle above, the loader owes:

| Field | Source | Loader obligation |
|---|---|---|
| `pos` | bundle | direct copy |
| `uv` | bundle | direct copy |
| `color` | — | write `(1,1,1,1)`; the engine treats it as a tint multiplier |
| `normal` | **absent** | generate area-weighted normals from indices |
| `tangent` | **absent** | generate from UVs — `af_tangent.h` on this branch already does exactly this |
| `joints` | bundle | direct copy (`uint16[4]`, compatible) |
| `weights` | bundle unorm16 | divide by 65535 **and renormalise** |
| morph table | bundle, 52 + 48 channels | build a target table; nothing in the engine reads foreign morphs today |

## 3. What must exist in the engine, and who owns it

Coordination proposal — stated as ownership so two agents do not edit the same lines:

| Work | Files | Owner | Why it blocks the kit |
|---|---|---|---|
| Kit loader (bundle → `af_vertex` + skeleton + morph table) | new `af_kit_loader.{h,cpp}` | engine owner | nothing consumes `AFHKIT01` today |
| Foreign skeleton adoption (or retarget to the 71-joint rig) | importer / `af_rig` / `af_retarget` | engine owner | a foreign skeleton is shown static, joint count 0 |
| Morph application for non-native targets | `af_engine` | engine owner | `af_glb_read.cpp` contains zero `morph` references |
| Tangents/normals generation at load | `af_tangent.h` (exists) + normals | **shared, mine to hand over** | bundle has neither |
| Asset gate for the compiled result | `tools/glb_audit.py` | mine | applies once a GLB is rendered from the kit |
| Coverage/licence record per component | `docs/` | mine | MPFB2 CC0-1.0, Anny Apache-2.0, hair/garments pending |

Merge order that avoids collisions: **loader + skeleton + morphs first** (engine owner, new files),
**tangent/normal generation second** (mine, one header), **gate wiring last** (mine, new files). The only
shared files are `afcore.h` (new entry point) and `CMakeLists.txt` (new source) — both single-line
additions, and neither is in the audit branch's diff except the test target.

## 4. Acceptance tests the loader must pass

1. Vertex count and index count match the bundle header; no NaN positions.
2. Every `af_vertex` is 88 bytes (`static_assert(sizeof(af_vertex) == 88)`), four influences, weights
   summing to 1.0 within 5e-3 after renormalisation.
3. Every joint index < joint count, before and after any morph is applied.
4. Normals unit length and outward; tangents unit length and perpendicular to their normal, handedness
   ±1 — the same 12 assertions `af_tangent_test.cpp` already runs on generated meshes.
5. Applying each of the 100 morph channels at weight 1.0 produces finite positions and a re-validated
   skin (joint indices still in range).
6. Skeleton: bind pose reproduces the rest mesh; `af_engine_validate_deformed_mesh` returns a clean
   report at bind pose and at a 90° elbow.
7. Device: 30 fps p1 for 10 minutes on the SM-S921B with frame-time, memory and thermal captures.
   **Nothing above substitutes for this.**

## 5. Open questions I cannot answer from here

1. **The spike branch is local.** `arena/317ee207-3d-mega-hub` is absent from the remote (13 heads
   checked), so 55 bones / 125 joint groups / 52+48 morphs are the spike author's measurements, not mine.
2. **Which suite produced "GLB-auditor tests 9/9"?** The auditor's own matrix on this branch is 14 cases
   at `6d39fd3` and 20 at `d985e78`; 9 matches neither. Likely a different script or an earlier base —
   worth naming before it is cited as evidence.
3. **Are the 48 body morphs intended to ship at runtime?** 7 body sliders is what the current exporter
   writes. 100 channels on 19k vertices is cheap in memory but needs a UI contract and a morph table the
   engine does not have.
4. **55 bones vs the engine's 71.** If the kit keeps its own skeleton, the built-in 15 clips do not bind;
   if it retargets, that is `af_retarget` work. This is a design decision, not a detail.
5. **Hair and garments are absent by design.** With the body at 26,756 triangles, the kit is currently a
   nude base mesh; nothing here addresses coverage, and separately licensed hair/outfit assets are still
   unsourced.

## 6. Verified vs. recommended

- **Verified here:** the bundle layout, quantisation and the absence of normals, tangents and a stored
  skeleton (§1); the `af_vertex` obligations (§2); that no consumer for `AFHKIT01` exists.
- **Recommended:** the ownership split and merge order (§3), the acceptance tests (§4).
- **Unverified:** every number the spike reported, plus any runtime or device behaviour. No device was
  reachable for this work.
