# Rendering architecture — current state, measured defects, proposed direction

**Date:** 3 December 2026 · **Base:** `d9cedc9` + `audit/asset-gate-v2` · **Device:** none — every runtime
statement below is host-only and labelled accordingly.

## 1. What the engine does today (read from source)

```
spec ──▶ af_field (SDF anatomy) ──▶ af_isosurface ──▶ Mesh {positions, normals, tangents, uvs, indices}
                                                              │
                                    af_rig  (71 joints, region-gated top-4 weights, 52 analytic channels)
                                                              ▼
                          rebuildVertexBuffers ──▶ af_vertex[756,158] (88 B)  ──▶ GL upload
                                                              │
                    pose + blendshape weights ──▶ CPU skinning (LBS) ──▶ submesh bounds refreshed
                                                              ▼
                          AvatarLodSet (index-only, 3 levels) ──▶ 12 draw calls
```

Verified details:

- `af_vertex` is exactly **88 bytes**: pos 12 + normal 12 + tangent 16 + uv 8 + colour 16 +
  joints 8 (`uint16[4]`) + weights 16.
- CPU skinning with **four influences**, weights renormalised, joint indices validated at load
  (`af_engine.cpp:1815-1845`).
- Submesh bounds are **refreshed after deformation** (`af_engine.cpp:992-1034`) — culling is not stale.
- Tangents are now **generated from UVs** when absent (`af_tangent.h`), and normals are **generated
  from the index buffer** when absent (`af_normal.h`), in that dependency order.
- LOD is **index-only**: no vertex is averaged, so morphs and weights survive every level.

## 2. Measured cost at the production mesh size

Headless run, seed 42, female, 1.72 m, `-O1` host build:

```
vertices 756,158   triangles 1,001,986   submeshes 12   joints 71   blendshapes 52   clips 15
vertex buffer 63.5 MB @ 88 B/vertex
LOD0 1,001,986 tri (100.0%)   LOD1 418,566 (41.8%)   LOD2 280,101 (28.0%)
```

**The defect this exposes:** index-only LOD cuts triangles but leaves **756,158 vertices and 63.5 MB
identical at every level**. With CPU skinning, every animated frame re-evaluates and re-uploads the whole
buffer. At 30 fps that is ~22.7 million vertex-skin evaluations per second plus a 63.5 MB/frame upload
path — no phone will do it. The fix is vertex-count reduction (and, later, GPU skinning), not more index
LODs.

## 3. Defects, separated from asset problems

| # | Statement | Label |
|---|---|---|
| 1 | Meshes without `TANGENT` shaded with a fixed `(1,0,0)` basis | **fixed** — `af_tangent.h`, 12 assertions |
| 2 | Meshes without `NORMAL` shaded with a constant `(0,1,0)` | **fixed** — `af_normal.h`, 10 assertions |
| 3 | Imported GLB morph targets are never read (`grep -c morph af_glb_read.cpp` → 0) | `MISSING` |
| 4 | Imported skeletons render static (joint count 0, channels unapplied) | `MISSING` |
| 5 | Import reads only four influences; `JOINTS_1` ignored | `PARTIAL` by design, but silent |
| 6 | LOD cannot reduce vertex count | `PARTIAL` — architectural |
| 7 | 1.0 M triangles / 63.5 MB buffer at LOD0 | `PARTIAL` — over budget |
| 8 | Anything about frame rate, black frames or thermals on the SM-S921B | `BLOCKED` — no device |

## 4. The historical black-render evidence, handled honestly

A previous record describes SwiftShader presenting 2 frames of a **1,626,176-triangle** LOD0 with 29 draw
calls and `glError=0x0`. My measurement of the current engine is **1,001,986 triangles** — a different
number, so that observation does not describe this build and cannot be used as its root cause.

What can be said: a submitted frame with no GL error and no visible pixels is consistent with (a) a
software rasteriser timing out or being killed, (b) the drawable size being zero, (c) geometry outside
the frustum, or (d) a shader writing to a different target. Discriminating between them needs a frame
capture or a device trace, neither of which exists here. `BLOCKED`.

The one thing I will assert: **a submitted frame is not a rendered avatar**, and a `glError=0x0` is not
evidence of correct output.

## 5. Proposed direction (no renderer swap)

1. **Vertex reduction first** — influence-aware simplification to a LOD0 ≤150,000 vertices, validated by
   `glb_audit.py` (`--profile kit` plus a triangle budget). This is the single change that turns 63.5 MB
   into ≲13 MB and makes CPU skinning plausible.
2. **Then GPU skinning or morph-as-texture** — Filament's `MorphTargetBuffer` shows the shape of the
   solution: morph deltas in textures, not attributes. Adopt the technique if profiling on device
   demands it, which cannot be decided here.
3. **Then shadows and IBL refinement** — current IBL is a built skybox colour plus a default indirect
   light; a real HDR environment is the largest visual win per unit of work.
4. **Do not replace Filament/AvatarForge wholesale.** No evidence exists that the current renderer is the
   limiter; the limiter is measured: vertex count and morph evaluation cost.

## 6. What would falsify this plan

- A device frame-time trace showing the renderer is shader-bound rather than skin-bound.
- A 150k-vertex LOD that fails a visual gate at 1 m (then the budget must rise, not the pipeline change).
- Evidence that `gltfio` already solves morphs and skinning on GLES 3.1 for foreign files, which would
  make the importer work redundant.
