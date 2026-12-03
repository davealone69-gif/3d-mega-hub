# Photoreal-avatar readiness: repository-aware audit

**Date:** 2026-12-02 UTC<br>
**Checkout:** `davealone69-gif/3d-mega-hub`, active branch `arena/317ee207-3d-mega-hub`, starting commit `ebde5ea`<br>
**Question:** what is actually present in this repository, what can be measured without a user-supplied avatar, and what is still needed for a credible photoreal upgrade?

## Verdict

- **Audit of a user-provided LOD0 avatar: BLOCKED.** No target `avatar.glb`/`avatar.fbx`, owner screenshot, or load logcat was attached in this turn. The repository does contain bundled fixtures and a generated AvatarForge export; neither is the user's photo-real target asset.
- **Repository/source audit: REAL + VERIFIED on host.** This checkout is available and was inspected. Contrary to the external run report's evidence inventory, the project has a substantial native avatar pipeline, a tangent-space/PBR renderer path, face morph generation, and hand/finger joints.
- **Static-auditor instrument: REAL + VERIFIED on host.** Added [`tools/glb_audit.py`](../tools/glb_audit.py), its synthetic fixture, and nine regression tests. It reports 16 checks and now has an explicit `--gate` mode for blocking runtime-contract failures while leaving readiness warnings advisory.
- **Photoreal capability: PARTIAL.** Tangents, normal maps, a subsurface term, skin/eye/hair shader paths, PBR maps, a 71-joint rig, and 52 generated face channels exist in source. The primary avatar is still procedurally constructed and painted; those engineering features do not make its anatomy, facial loops, groom, or textures scan-authored. No target-device render or performance result was produced in this audit.

The supplied report is a useful readiness checklist, but several of its architecture findings describe a different or older code snapshot. The source findings below should be used for this checkout.

## Visual target supplied after the audit

Three user-provided portrait references now clarify the intended look. This is a **style target**, not a request to identify or reproduce a real person's identity; the source images remain outside the repository.

- Adult woman, front and slight three-quarter views; pale neutral skin, long center-parted copper/auburn hair, defined eyeliner, and deep red lipstick. The earlier portraits show a lingerie variant with a black floral-lace underwire bra and matching high-cut briefs, black choker, sheer lace sleeves/gloves, and fine straps.
- The later Dropbox image, `Vampire_Queen_Covered_Version.jpg`, supplies a more covered Gothic-vampire variant: a black lace high-neck choker and bodice, sheer lace sleeves, dark eye makeup with narrow red tear-like streaks, deep red lips, and subtle red chest adornments. It is a cropped portrait; it does not establish full-body proportions or the back/side garment construction.
- Dark studio/candlelit setting, soft frontal key light with restrained rim light, visible lace pattern, natural skin highlights, and strand-level hair detail rather than a plastic gloss.
- Useful comparisons: front and three-quarter portraits at consistent framing, then a full-body view for body/outfit proportions. These are uncalibrated style references—not reliable tape measurements or a licensed 3D source.

The nearest existing garment preset is `AF_OUTFIT_LACE_LINGERIE` (outfit 15), currently described as a sleeveless lace teddy with garters and stockings. That is related but not the exact bra/brief or more covered bodice, sheer-sleeve, and choker constructions in the references. Existing image analysis is documented as coarse framing/colour analysis, not face reconstruction or multi-view mesh recovery. The images therefore clarify the desired appearance, but do not unblock an asset audit or provide the authored base mesh, rig, UVs, or textures needed for a photo-grade result.

## Evidence and scope

| Evidence | Observed result | Scope/status |
|---|---|---|
| `avatarforge-engine/src/main/cpp/include/afcore.h` and `src/render/af_gl.cpp` | `af_vertex` is 88 bytes; the renderer asserts offsets for position, normal, tangent, UV, color, four 16-bit joint indices, and four float weights | REAL + VERIFIED in source |
| `avatarforge-engine/src/main/cpp/src/af_glb.cpp` | Generated GLBs contain position/normal/tangent/UV, four joint indices and weights, skin/inverse binds, sparse face morphs, animations, PBR materials and five embedded texture maps | REAL + VERIFIED in source and generated host export |
| `avatarforge-engine/src/main/cpp/src/render/af_shaders_gl.h` | Tangent-space normal perturbation and skin-scattering/dual-lobe code are present | IMPLEMENTED IN SOURCE; this turn did not build GLES or run an Android renderer |
| `app/src/main/assets/models/female.glb` | 418,312-byte bundled fixture: 3,014 vertices, 5,520 triangles, seven body-shape morphs, no skin, no clips, no images | REAL + VERIFIED by the static auditor; it is not a production avatar |
| `app/src/androidTest/assets/rigged_test_figure.glb` and `humanoid_motion_pack.glb` | Small rig/animation test files without production skin textures or facial coverage | REAL + VERIFIED by the static auditor; test assets only |
| Temporary default `af_host_probe` GLB | 651,802 unique POSITION-accessor vertices, 1,163,510 triangles, 71 joints, 52 face morph targets, 17 clips, 16 materials, five 2048×2048 PNG maps | REAL + VERIFIED on host; temporary output under ignored `build/`, not committed or visually approved |
| AFHKIT01 custom loader and engine route (`af_kit_loader.cpp`, `af_engine.cpp`, JNI) | Source decoder, body/tongue submeshes, 55-joint skin, 100 sparse morphs and name-based mapping for the 52 ARKit face channels; `afhuman_kit_runtime` passes | REAL + VERIFIED for host decoder/engine contracts; no GLES frame or Android runtime proof |
| AFHKIT01 Android import/routing and test fixture | URI validation/copy and SurfaceView routing are implemented in source; 1,636,944-byte fixture is present under `app/src/androidTest/assets/` with a separate license note | CI Android build and instrumentation **PASSED** on emulator in run [47081040502](https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47081040502), including 52 face channels and `jawOpen` PixelCopy delta; no owner-phone or performance proof; fixture is not a production asset |
| SM-S921B run, supplied target GLB, or target-device logcat | None available | BLOCKED / not measured |

## Corrected findings against the external report

1. **The 88-byte layout is real and is not an underfilled 44-byte production vertex.** `af_vertex` includes tangent space and color as well as skin attributes. The generated GLB's canonical accessor payload measured 72 bytes per vertex because it omits optional `COLOR_0`; the native importer supplies white when vertex color is absent. GLB accessors may be separate—the glTF file does not need one interleaved 88-byte record. The auditor reports source payload and native layout separately to prevent that false comparison.
2. **Tangents and normal mapping are present.** All ten generated-export primitives had `TANGENT`; the generated file embeds normal maps. The shader has a tangent-space perturbation path. Thus “no tangent → no normal map” is not true for this branch's generated export. Runtime appearance still needs a renderer capture.
3. **Subsurface code exists.** The GLB contains a subsurface map and the GLES shader source includes thickness/scattering logic. This is not a measurement that the current shader looks photographic on the phone; it is source capability only.
4. **Four influences are a confirmed contract limit, not a proven single largest realism cause.** The native vertex and current export use four influences. The generated host export had no joint-index errors, no weight-sum errors, and at most four active influences. An 8-influence variant would affect layout, importer, shader, memory traffic, and tests; no 4-vs-8 A/B has been performed on the target device, so this audit does not choose one.
5. **The generated avatar has hand/finger rig coverage and face channels.** The host export contains 34 hand/finger-named joints and 52 named ARKit-compatible morph targets. The mesh's face channels are analytic displacements rather than sculpted scans, so count and name are not evidence of believable expressions. The native GLB reader still does not apply arbitrary foreign morph targets. AFHKIT01 is a separate custom bundle loader: it name-maps the kit's 52 channels in the host engine test, but this does not establish generic GLB morph support. Filament v1.71.6 source exposes morph-target names through [`FilamentAsset.getMorphTargetNames`](https://github.com/google/filament/blob/ab65c099438ead4fabf496706da4aa3e0a272472/android/gltfio-android/src/main/java/com/google/android/filament/gltfio/FilamentAsset.java#L208) and handles glTF animation `WEIGHTS` channels in [`Animator.cpp`](https://github.com/google/filament/blob/ab65c099438ead4fabf496706da4aa3e0a272472/libs/gltfio/src/Animator.cpp#L494) (tag `v1.71.6`, commit `ab65c099438ead4fabf496706da4aa3e0a272472`); that library capability does not prove this app exposes or plays facial morph animation in its Filament UI.
6. **The product's real limiting gap remains authored content and owner-device proof, not absence of every runtime interface.** The generated body/head/clothing remain the signed-distance-field and procedural-paint output in `af_field.cpp` / `af_texture.cpp`. The repo now contains the AFHKIT01 compiler, a custom native decoder, engine morph/pose integration, JNI entry point, and document-import/renderer routing. The native host regression verifies bundle ingestion, geometry, materials/submeshes, morph mapping and pose deformation. The compiled copy under ignored `build/` is distinct from the 1,636,944-byte instrumentation fixture in `app/src/androidTest/assets/`; that fixture is test-only and is not packaged in the production APK. Android CI run [47081040502](https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47081040502) compiled the path and passed its emulator test for import pixels, 52 face channels and a `jawOpen` PixelCopy delta. That narrow fixture result is not a photoreal-quality assessment or proof on the owner's phone; no SM-S921B or sustained-performance result exists. Measurements, provenance caveats, and content gaps are recorded in [`docs/CC0_HUMAN_KIT_SPIKE_2026-12-03.md`](CC0_HUMAN_KIT_SPIKE_2026-12-03.md).
7. **The fixture in the supplied report is not the product avatar.** The bundled `female.glb` has seven macro-shape targets but no skeleton, animation or texture images. The repository's rigged fixtures are deliberately low-detail. Auditing one of them cannot stand in for an owner-supplied LOD0 model.

## Default generated-export measurements

The static auditor measured one default full-quality host export. Because ten material-split primitives reference the same POSITION accessor, the sum of per-primitive vertex references is 6,518,020; the unique POSITION accessor count is 651,802. The former is not the actual unique vertex-buffer count.

| Measurement | Result |
|---|---:|
| Unique positions / triangles | 651,802 / 1,163,510 |
| Skin | 71 joints; inverse-bind matrices present; max 4 active influences; 0 weight sums outside 1 ± 0.01; 0 out-of-range joint indices |
| Face | 52 named morph targets; 17 clips, 164 animation channels |
| Materials and images | 16 materials; five 2048×2048 PNG images (base color, normal, metallic-roughness, occlusion, subsurface) |
| Conservative decoded texture estimate | 83,886,080 bytes without mipmaps; 111,848,106 bytes with a full mip chain, assuming RGBA8 for every image |
| Auditor result | **PASS WITH WARNINGS**: 0 structural/skin/morph/material failures; one geometry-budget warning because the source GLB has over 150,000 triangles |
| Host generation/export time | 20.89 s generation and 1.54 s export in this host run; not a phone measurement |

The renderer source contains screen-space LOD selection, but a static GLB audit does not measure which LOD the app draws. The warning is about the exported source mesh, not a claim about current device frame time.

## Auditor deliverables and verification

- [`tools/glb_audit.py`](../tools/glb_audit.py): dependency-free GLB 2.0 static audit with 16 checks, JSON/Markdown output, reference thresholds, and explicit `--gate` mode. Invalid structure, skin contracts, indices, finite-data checks, animation references, and more than four active influences block; readiness and complexity warnings do not.
- [`tools/glb_audit_selftest_fixture.py`](../tools/glb_audit_selftest_fixture.py): makes a small valid-but-incomplete fixture, an out-of-range-joint negative control, or a normalized five-influence negative control.
- [`tools/test_glb_audit.py`](../tools/test_glb_audit.py): nine tests covering warning-only gate pass, five-influence and bad-joint gate failures, malformed containers, normalized integer weights, and report output.
- [`docs/GLB_AUDIT_SELFTEST_REPORT.md`](GLB_AUDIT_SELFTEST_REPORT.md): captured synthetic-fixture results. The valid fixture has **0 FAIL / 6 WARN / exit 0**; negative controls catch invalid joint indices and over-limit active influences.
- `.github/workflows/asset-audit.yml` runs auditor tests and gates every tracked GLB independently of Android build/lint jobs. The regression suite also remains in `.github/workflows/android.yml`'s Python model-tools job.

Command for a supplied asset:

```bash
python3 tools/glb_audit.py avatar.glb --gate --json audit.json --md audit.md --stride 88
```

Warnings are not necessarily invalid GLB errors. The 88-byte comparison is a native runtime-layout reference; hand/face name census is heuristic; image memory is an RGBA8 estimate; and none of the checks rates visual likeness or renderer quality.

## Verification in this turn

| Check | Result |
|---|---|
| `python3 tools/test_glb_audit.py` | **9/9 passed**, including gate pass/fail controls |
| `python3 tools/test_compile_cc0_human_kit.py` | **5/5 passed**; synthetic tests only, no third-party source is downloaded in CI |
| `python3 -m py_compile` for the auditor, fixture generator, tests, and CC0 compiler | **Passed** |
| Asset-gate run over tracked repository GLBs | **3/3 passed** (`female.glb`, `rigged_test_figure.glb`, `humanoid_motion_pack.glb`) |
| Host-generated default GLB with `--gate` | **Passed**; the separate static readiness audit still reports the geometry-budget warning |
| Anny 0.6.2 source-wheel compile and AFHKIT01 host integration | **Completed**; source digest verified; 1,636,944-byte bundle with 52 face morphs, 48 body morphs, 55 weighted bones, and 125 joint groups. Host decoder/engine regression passes; Android CI pixel/morph evidence is listed separately; no visual-quality or owner-device performance result |
| Full host C++ CTest after AFHKIT01 face-channel mapping | **16/16 passed** in 532.76 s, including `afhuman_kit_runtime`, generation-contract, sampling, anthropometry, GLB robustness, LOD and animation regressions; host-only evidence |
| Android CI run [47081040502](https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47081040502) on `f7d9712` | **SUCCESS** after rerunning the initially failed renderer-smoke job. Unit tests, debug APK, lint, R8, host CTest, model-tools and emulator instrumentation passed; AFHKIT01 verified 52 face channels and a `jawOpen` PixelCopy delta. No owner SM-S921B render or thermal evidence |

## External asset-gate handover reviewed

The user-shared `audit-asset-gate-v2-handover.zip` passed its included SHA-256 checks. Its audit and patch are based on `audit/asset-gate-v2` at `d9cedc9`, while this active checkout is based on `ebde5ea`; the handover's generated-avatar counts and branch-specific conclusions were therefore not substituted for the measurements above. The asset-gate behavior was adapted to the current auditor and verified against this checkout's three tracked GLBs and the earlier host-generated export.

The handover also proposes generated tangent code in `avatarforge-engine/src/main/cpp`. That engine change was not applied because AvatarForge engine source remains outside the requested implementation scope. No other branch was checked out, and the package patch was not applied wholesale.

## Recommended next step

The candidate-specific CC0 spike now has a custom native loader and a passing Android CI emulator import/morph test; procedural generation remains in place, and the production authoring path is still undecided. The next device gate is the owner's SM-S921B: record APK and asset identity, PixelCopy/morph output, native-session telemetry, frame pacing and thermal behavior. The emulator pass does not establish those phone results. In parallel, identify a covered hair/outfit source with its own license evidence. For an audit of a production candidate, provide its exact LOD0 `avatar.glb` and load logcat. Keep the four-influence contract until a same-asset 4-vs-8 test can be compared on the target device; do not infer that increasing influences alone will make the avatar photoreal.
