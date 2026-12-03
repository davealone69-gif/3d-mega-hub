# CC0 human-kit compiler and native-loader prototype

**Checkout:** `davealone69-gif/3d-mega-hub`, active branch `arena/317ee207-3d-mega-hub`
**Source base:** `c00c3cd50471c67f245c6c4baf6a3d46add75252` (the work in this record is uncommitted unless stated otherwise)
**Date:** 2026-12-02 UTC
**Status:** **PARTIAL** — a genuine source human mesh and AFHKIT01 native import path now exist in source; Android build/device verification and production-quality content remain missing.

This is an authored human-asset pipeline experiment, not a photoreal or shippable avatar claim. It does not replace the procedural AvatarForge generator, any owner-provided `mylove.glb`, or its derivatives.

## Source and licensing evidence

- Source archive: `anny-0.6.2-py3-none-any.whl`, 47,711,600 bytes, SHA-256 `bad70bdc2be0dfa9880d60129c3a1339678f08f493184f637dc2825c3e27b8d2`.
- The inspected wheel's Anny distribution code declares Apache-2.0; its included MPFB2 data declares CC0-1.0; the included Face Units / `faceunits01` data declares CC0-1.0. The build manifest records the selected paths and hashes for `METADATA`, the Anny license, and `anny/data/mpfb2/LICENSE.md`. Separately, the upstream [`naver/anny` v0.6.2 LICENSE at commit `8f35dc2df1c4062fd2fae86734f9705de50c0c2b`](https://github.com/naver/anny/blob/8f35dc2df1c4062fd2fae86734f9705de50c0c2b/LICENSE) labels Anny code Apache-2.0; this does not independently prove the wheel's source provenance.
- These are upstream declarations, **not an independent legal opinion or release clearance**. Recheck the exact source release and each model, rig, target, texture, plugin, and redistribution term before product, commercial, store, or public model distribution. The Android instrumentation fixture has a separate note at [`app/src/androidTest/assets/AF_HUMAN_KIT_LICENSE.txt`](../app/src/androidTest/assets/AF_HUMAN_KIT_LICENSE.txt).

## Compiler output and structural measurements

The deterministic compiler is [`tools/compile_cc0_human_kit.py`](../tools/compile_cc0_human_kit.py). Its synthetic regression suite is [`tools/test_compile_cc0_human_kit.py`](../tools/test_compile_cc0_human_kit.py). The local bundle is ignored build output at `build/cc0-human-kit/af_human_kit.bin`; a copy used only by Android instrumentation is `app/src/androidTest/assets/af_human_kit.bin`.

| Measure | Current compiled fixture |
|---|---:|
| AFHKIT01 bytes | 1,636,944 |
| Base-mesh vertices | 19,158 |
| Body render vertices | 14,517 |
| Separate helper-tongue render vertices | 253 |
| Total render vertices | 14,770 |
| Body triangles / helper tongue triangles / total | 26,756 / 448 / 27,204 |
| Weighted rig joints | 55 |
| Morph records | 52 ARKit + 48 body = 100 |
| Helper-joint groups | 125 |
| Vertex format contract | four influences; `af_vertex` remains byte-exact 88 bytes |

The separate helper tongue is closed, has positive signed volume, receives its own tongue material/submesh, and is targeted by `arkit:tongueOut`. The source bundle provides UVs, rig data, and sparse morph deltas. The loader derives normals and tangents.

The bundle does **not** contain authored image textures, a PBR image-map set, hair, an outfit, or animation clips. The body is an untextured base body, not the owner's covered Gothic/vampire style target. The helper tongue and material factors do not make the kit production-ready.

## Native loader and app routing implemented in this checkout

- `avatarforge-engine/src/main/cpp/src/af_kit_loader.{h,cpp}` decodes the bounded AFHKIT01 format, validates header and geometry ranges, expands four-weight skinning into the existing 88-byte vertex ABI, generates normals/tangents, preserves region/material submeshes, and expands sparse morph targets.
- `af_engine_load_afhuman_kit_from_memory` installs the kit into the existing AvatarForge engine. The public 52-channel ARKit order is mapped by target name; no Filament or browser renderer replaces the native engine.
- `avatarforge-engine/src/main/cpp/avatarforge_renderer_jni.cpp` has an AFHKIT01 file-load entry point. The native file read is bounded at 64 MiB. Kit facial channel weights are applied through the engine's actual sparse morph data and invalidate the GLES vertex stream; normal GLB loading remains on the existing path.
- `avatarforge-engine/src/main/java/com/davemega/hub/avatarforge/AfHumanKitValidator.kt` performs a cheap bounded header gate; the C++ decoder remains authoritative for payload validation.
- `app/src/main/java/com/davemega/hub/MainActivity.kt` recognizes AFHKIT01 content from a document URI, validates/copies it into app-private avatar storage, and retains the existing bounded GLB validation/preparation path. `AvatarStudioScreen.kt` chooses the renderer by content; `TalkingAvatarStage.kt` recognizes saved AFHKIT01 assets as well.
- The Android importer/renderer path compiled and passed the AFHKIT01 emulator smoke in Android CI run [47081040502](https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47081040502), including the 52-channel check and `jawOpen` PixelCopy assertion. This is CI-emulator evidence, not owner-phone or sustained-performance proof. The production APK does **not** package the human kit; the checked-in 1.6 MB bundle is an `androidTest` fixture only.

## Verification recorded

### Host/source checks already completed

- `python3 tools/test_compile_cc0_human_kit.py`: **5/5 passed**.
- `python3 tools/test_glb_audit.py`: **9/9 passed**.
- Targeted native test `afhuman_kit_runtime`: **passed** after adding channel-name mapping (0.77 s on this host run). It audits body and tongue topology, both render submeshes/materials, all four skin influences, all 100 morphs, each named ARKit channel against its matching source target, tongue displacement, and arm pose deformation.
- Runtime probe measurements: `tongueOut` moved the rendered tongue surface 0.0275 m at weight 1; a 90-degree `lowerarm_l` pose displaced the rendered mesh 0.365356 m.
- The full host CTest suite after the name-based face-channel mapping changes completed at **16/16 passed** in 532.76 s, including `afhuman_kit_runtime`; this is host-only evidence.
- The host runtime GLB static gate: **0 failures, 2 warnings** (no animation clips and no textures). It verifies static structure, not device rendering or visual quality.

### Android CI and remaining device verification

- Android CI run [47081040502](https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47081040502) on commit `f7d9712` finished **SUCCESS** after rerunning its initially failed renderer-smoke job. Unit tests (including `AfHumanKitValidatorTest`), debug APK assembly, lint, R8, host native CTest, model-tools checks and the instrumented renderer gate all passed.
- The final renderer-smoke attempt passed six tests, including the AFHKIT01 production SurfaceView case. The script required the 52 face-channel marker, `jawOpen` PixelCopy evidence, imported-asset pixel verification, camera-orbit evidence and native-session cleanup. This is CI-emulator evidence only.
- No owner Samsung SM-S921B run, sustained performance, or thermal measurement was performed. The local shell also remains without Java/JDK or a configured Android SDK. Do not describe this as owner-phone or S24 performance verification.

## Reproduction

The source wheel is ignored under `build/cc0-human-kit/`; it is not fetched by the compiler test. To rebuild the local output when the wheel is available:

```bash
python3 tools/test_compile_cc0_human_kit.py
python3 tools/compile_cc0_human_kit.py \
  --source build/cc0-human-kit/anny-0.6.2-py3-none-any.whl \
  --out build/cc0-human-kit/af_human_kit.bin \
  --summary-json build/cc0-human-kit/af_human_kit_manifest.json
python3 tools/glb_audit.py build/host/af_human_kit_runtime.glb --gate
```

For host C++ validation use the repository's host CMake build and run `afhuman_kit_runtime`; for the Android fixture, verify the source-output and `app/src/androidTest/assets/af_human_kit.bin` SHA-256 values match the fixture note before updating it.

## Remaining production gates

1. Preserve the passing emulator evidence from [Android CI run 47081040502](https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47081040502); rerun that gate for any future runtime or test changes.
2. Run AFHKIT01 on the owner's Samsung SM-S921B and archive the APK identity, asset hash, PixelCopy/morph report and native-session telemetry; no owner-device evidence exists yet.
3. Author or license distinct hair and covered clothing assets, add texture/PBR maps, and preserve each component's provenance. Do not claim the untextured base is a full human character.
4. Add a deliberate animation source/clip set and test it on the 55-joint rig; current kit has no embedded clips. Retargeting is a separate user action, not bundled animation evidence.
5. Profile import memory, GPU upload, facial morph cost, frame pacing, LOD and thermal behavior on the S24. The 30-FPS-for-10-minutes target remains **UNVERIFIED**.
6. Conduct the specified licensing review before redistributing a production asset; do not mistake the upstream CC0 declarations for blanket legal approval.
