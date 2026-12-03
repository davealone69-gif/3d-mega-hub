# Avatar strategy — procedural vs imported (decision record)

**Date:** 3 December 2026 · **Author:** independent asset auditor (`audit/asset-gate-v2`) · **Base:** `d9cedc9`
**Status:** recommendation, for the project coordinator to accept or reject. It changes no code.

Facts below are measured on this commit; recommendations are labelled as such. Nothing here is
device-verified.

## 1. Decision

**Pursue procedural generation as the production path. Keep imported GLBs as test fixtures only.**

The procedural pipeline already emits what a production avatar needs — a 71-joint skeleton, 4
influences, 52 ARKit channels, 5 baked texture maps and 15 clips in one self-contained GLB — and it
does so from first-party code with no third-party asset licence to clear. Imported assets do not
solve any problem the engine has not already solved, and each one adds a licence obligation the
project must carry forever.

## 2. Verified facts

| Fact | Measurement |
|---|---|
| `af_engine_run_all` produces a complete avatar | 756,158 verts, 3,005,958 indices, 71 joints, 52 blendshapes, 16 materials, 12 submeshes, 15 clips, 5 textures |
| Rig is 4-influence and normalised | max 4 influences over 9,073,896 expanded vertices; 0 out of tolerance |
| Facial rig exists and is ARKit-shaped | 52 named channels (`af_rig.h:33-36`), 624 sparse morph targets in the export |
| Hands are fully articulated | 34 finger/hand bones |
| Tangents are exported | present on all 12 primitives |
| Export is heavy | 74 MB GLB, 53 s on host at `-O1` |
| No first-party asset in the repo is skinned | 10 unique blobs, max 1 influence on first-party rigs |
| Only 4-influence assets are third-party samples | `CesiumMan`, `Fox` |
| Sample licences | Fox CC0 + CC-BY 4.0; CesiumMan CC-BY 4.0 with a Cesium trademark logo; RiggedFigure CC-BY 4.0 |

## 3. Why procedural is technically preferable

1. **It already satisfies the contract.** The hard parts — region-gated 4-influence weighting,
   ARKit-shaped morphs, sparse morph export, tangent generation, baked PBR maps — are implemented and
   exercised on every run.
2. **It is parametric.** Height, build, measurements, melanin, age and hair are inputs. A thousand
   avatars cost a seed, not a licence.
3. **No third-party asset obligation.** No attribution to carry, no trademark to avoid, no
   redistribution restriction on shipped geometry.
4. **Determinism.** Same seed ⇒ same avatar, which makes render regressions testable.
5. **It matches the product.** An avatar generator that cannot vary the avatar is not the product
   described in the README.

## 4. What can be reused as-is

- `af_anatomy`, `af_field`, `af_isosurface` — SDF body construction and extraction.
- `af_rig` — skeleton (71 joints), region-gated top-4 weights, 52 ARKit channels.
- `af_uv`, `af_texture` — unwrap and the five baked maps (pore noise, erythema, albedo modulation).
- `af_hair_cards`, `af_glb` — hair geometry; self-contained GLB export with sparse morphs.
- `tools/glb_audit.py` — the asset gate this audit added.

## 5. What must genuinely be developed

1. **LOD and decimation.** 756k vertices cannot ship on an SM-S921B. Target a decimated LOD chain
   that preserves the 52 morph channels and 4-influence weights, with a measured quality gate.
2. **Facial detail beyond channels.** 3 facial bones plus analytic blendshapes is plumbing, not
   expression quality. Eyelid closure, lip roll, jaw volume and tongue/teeth occlusion need work.
3. **Skin fidelity.** Pores, subsurface response and specular lobes exist in source; their visual
   result at 1 m is unproven and must be captured and compared on device.
4. **Hair.** Card-based hair needs a sorting and alpha-to-coverage path that survives a phone GPU.
5. **Performance.** Frame budget, thermal behaviour and memory on the actual SM-S921B — none measured.

## 6. Dependencies and licensing

- Engine code is first-party; no new dependency is required for the procedural path.
- `z` (zlib) is already used for PNG; no change.
- The AvatarForge donor repo has no root `LICENSE` file per `docs/DONOR_BASELINE.md` — clarify before
  treating donor code as licensed, and keep this engine's provenance documented as it is today.
- Imported assets: Fox CC0 + CC-BY 4.0, CesiumMan CC-BY 4.0 *with a Cesium logo* (not shippable),
  RiggedFigure CC-BY 4.0. None is a photoreal head. Mixamo / Ready Player Me / MetaHuman terms were
  not verified here and must not be assumed permissive.

## 7. First demonstrable milestone

**One generated avatar, device-verified, inside a phone budget.**

Acceptance:
1. `af_engine_run_all` → decimated LOD0 ≤150,000 vertices, 52 morph channels and 4 influences intact
   (gate: 0 blocking failures; `morphs ≥ 52`; `max_influences ≥ 2`).
2. Installed on the SM-S921B, camera around the head at 0.5 m; 100 % crop captures for skin, eyes,
   teeth and hand.
3. 30 fps p1 sustained for 10 minutes with a recorded frame-time trace and flat memory.
4. Screenshots and trace attached to the report — without them the milestone is `UNVERIFIED`.

## 8. Deferred, deliberately

- Any imported production avatar (licence work with no demonstrated benefit).
- Vulkan-specific work.
- Gaze/blink conversational behaviour, speech input, viseme extraction — after the render path is
  stable, as the README already orders it.
- Multi-avatar library and generation queue.

## 9. If the coordinator overrides this

Then the imported path must start with a licence clearance file per asset (source, SHA, licence,
attribution text, redistribution permission), and the asset must pass the same gate: 4 influences,
52 morphs, tangents, textures, clips. Until that exists, no imported asset is a candidate — the
existing samples are fixtures, not candidates.
