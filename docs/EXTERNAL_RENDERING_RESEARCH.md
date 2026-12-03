# External rendering research — source-level findings

**Date:** 3 December 2026 · **Auditor:** independent · **Method:** repositories read directly; only files actually
opened are cited. Anything not read is marked `UNVERIFIED` and is not used to justify a decision.

## 1. Ranked findings

| # | Project | Licence (verified how) | What it actually provides | Verdict |
|---|---|---|---|---|
| 1 | **google/filament** | Apache-2.0 (licence header in `filament/src/details/MorphTargetBuffer.h`, read) | Texture-backed GPU morph targets with **position and tangent** buffers (`getPositionsHandle`, `getTangentsHandle`, `setTangentsAt(short4*)`), a custom-morphing path, plus `gltfio` for Android glTF loading | **Adopt as reference; do not swap the renderer now** |
| 2 | **zeux/meshoptimizer** | **MIT** (`LICENSE.md` read in full) | Mesh simplification and vertex-cache/overdraw optimisation, C++, no dependencies | **Recommended**: the missing vertex-count reduction |
| 3 | **godotengine/godot** | MIT (project licence, not re-read this session) | `GLTFDocument` import/export; documented option to **generate tangents with Mikktspace** when a mesh has none; skin/bind-matrix model per mesh | **Reference for tangent policy and importer behaviour** |
| 4 | **KhronosGroup/glTF-Validator** | not read this session — `UNVERIFIED` | intended as the conformance oracle for `tools/glb_audit.py` | **Pending**: read before citing |
| 5 | three.js / Babylon.js / glTFast / Unreal | not read this session — `UNVERIFIED` | — | **Not used in any decision below** |

Two projects are deliberately excluded from the "reuse" list despite being named in the brief: nothing
about them was read here, and a recommendation without a source reference is a guess.

## 2. Filament — what is genuinely reusable

**Read:** `filament/src/details/MorphTargetBuffer.h`.

- Morph targets are stored as **textures** (`backend::TextureHandle`), not vertex attributes. Positions and
  tangents each get a handle; `setPositionsAt` accepts `float3` or `float4`, tangents are `short4`.
- There is an explicit `isCustomMorphingEnabled()` path, i.e. Filament supports driving morphs in a
  custom material rather than only built-in blending.
- Consequence for this codebase: **52 morph channels on 756k vertices cannot live as per-vertex
  attributes.** AvatarForge's analytic morphs are CPU-evaluated and re-uploaded; a texture-backed
  morph buffer is the technique that makes many channels affordable. That is an algorithm to borrow,
  not an engine to adopt.

**Not verified:** Android integration cost, `gltfio` morph support for *foreign* files, GLES 3.1
fallbacks, and whether Filament's `gltfio` would actually animate a kit-derived skeleton. Those require
building it, which needs the Android toolchain — `BLOCKED` here.

## 3. meshoptimizer — the piece that is actually missing

The measured bottleneck (see `RENDERING_ARCHITECTURE.md`) is **vertex count**, not triangle count:
index-only LOD leaves all 756,158 vertices in the buffer at 88 bytes each. meshoptimizer's simplifier
produces a genuinely smaller vertex set, and its vertex-cache optimiser reduces post-transform cache
misses — the two levers that index-only LOD cannot pull.

- Licence: **MIT**, verified from the licence file text (permissive, no notice obligation beyond the
  copyright line).
- Portability: C++, single library, no dependencies; builds for Android NDK without changes.
- Risk: simplification that ignores skin weights destroys deformation. Any use must be
  **influence-aware** — cluster vertices by dominant joint before collapsing, then re-validate
  influences and morph deltas against `tools/glb_audit.py`.

## 4. Khronos ecosystem — what the audit already does, and what it should adopt

`tools/glb_audit.py` re-implements a subset of glTF-Validator: container, accessor bounds, weights,
joint indices, animation references. The validator is the conformance oracle; until it is run against
the same fixtures, the audit tool is self-consistent but not **conformance**-verified. That is an honest
gap: `UNVERIFIED`.

## 5. What this research changes

1. **Do not replace AvatarForge with Filament.** The engine's own measured output is already valid
   (71 joints, 4 influences, 52 channels, 0 weight-sum violations); the problems are vertex budget and
   GPU morph cost, both addressable without a renderer swap and without an Android build.
2. **Borrow two things, specifically:** texture-backed morph storage (Filament's technique), and
   vertex-count simplification (meshoptimizer).
3. **Adopt Mikktspace-compatible tangent generation** — Godot's glTF importer documents the same policy
   my `af_tangent.h` implements (generate when absent), which is external corroboration that the fix is
   the correct default rather than a preference.

## 6. Confidence

| Claim | Label |
|---|---|
| Filament morph targets are texture-backed with position and tangent handles | `REAL + VERIFIED` (header read) |
| meshoptimizer is MIT | `REAL + VERIFIED` (licence read) |
| Godot documents Mikktspace generation for tangent-less meshes | `REAL + VERIFIED` (class reference read) |
| Filament could replace AvatarForge without losing functionality | `UNVERIFIED` — not built, not benchmarked |
| glTF-Validator agrees with `glb_audit.py` | `UNVERIFIED` — not run |
| Any of the above measured on an SM-S921B | `BLOCKED` — no device |
