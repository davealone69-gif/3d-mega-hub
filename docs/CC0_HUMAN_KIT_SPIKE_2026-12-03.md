# CC0 human-kit compiler spike

**Scope:** first reproducible step toward the user-authorized, candidate-specific CC0 authored-kit prototype; it does **not** select a production asset path. This spike compiles and validates source data; it does **not** integrate a runtime loader or claim visual quality/device performance.

## Input provenance

- Source: `anny-0.6.2-py3-none-any.whl`, downloaded from PyPI into ignored `build/` for this local test.
- Size: 47,711,600 bytes.
- SHA-256: `bad70bdc2be0dfa9880d60129c3a1339678f08f493184f637dc2825c3e27b8d2` (checked against the PyPI file digest).
- The PyPI JSON `info.license` field was empty. The wheel contains an Apache-2.0 license for Anny code and an MPFB2 `LICENSE.md` marked CC0; its included README declares the `faceunits01` data CC0 as well. The compiler now records the exact source hash and hashes of embedded license/metadata evidence. This is provenance, **not legal clearance**; verify the exact source release and all redistributed components before shipping.

## Measured compiler output

The compiler produced `build/cc0-human-kit/af_human_kit.bin`, which is ignored build output and is not committed.

| Measure | Result |
|---|---:|
| AFHKIT01 bundle | 1,625,112 bytes |
| Base vertices | 19,158 |
| UV-seam-split render vertices | 14,517 |
| Triangles | 26,756 |
| Weighted bones / serialized rig definitions | 55 / 55 |
| Parsed joint-helper groups | 125 |
| Facial / body morph records | 52 / 48 |
| Nonzero morph deltas | 74,438 total; maximum 2,543 in one morph |
| Skin table | max 4 active influences; 0 out-of-range weighted joints; all UNORM16 rows sum to 65,535 within 1 |
| Render payload | no normals, tangents, images, hair, or clothing |

The body topology, rig definition, helper-joint vertex groups, skin weights, and morph records were checked by parsing the compiled bundle. The compiler previously put only the **count** of helper groups in the header; it now serializes the group indices and the matching rig definitions into the metadata. A source digest and license-evidence hashes are recorded too.

## Reproduction and tests

```bash
python3 tools/test_compile_cc0_human_kit.py
python3 tools/compile_cc0_human_kit.py \
  --source build/cc0-human-kit/anny-0.6.2-py3-none-any.whl \
  --out build/cc0-human-kit/af_human_kit.bin \
  --summary-json build/cc0-human-kit/af_human_kit_manifest.json
```

The synthetic compiler regression suite has **4 tests** and does not download or execute third-party code. It checks bundle offsets, top-four weights, rig/bone consistency, joint-helper serialization, license provenance hashes, and rejects incomplete 52-target or mismatched-rig inputs.

## What this does not solve

- `AFHKIT01` has no runtime reader in the app/engine, so the compiled bundle cannot yet be displayed by the product.
- This body-only source has no textures, tangent frames, hair, or outfit. It is not the supplied Vampire Queen covered look and is not a photoreal avatar.
- Imported GLB morphs and foreign skeleton animation are not applied by the native AvatarForge import path. A runtime adapter/loader or a separate supported rendering path is still required.
- No mesh render, face-quality review, LOD comparison, SM-S921B run, sustained-30-FPS measurement, or thermal test was performed.

## Next integration milestone

Add a runtime path only after the project coordinator confirms where it belongs while the other agent's engine work is active. The first demo should load one bundle, apply a known face morph and body shape, pose a shoulder/hand, and render with valid skin material data; it should preserve the existing procedural mode. Then add a covered outfit/hair source with separately documented licensing, produce LODs, and run the SM-S921B 30-FPS-for-10-minutes acceptance trace. Do not ship the local wheel or compiled bundle as a product asset without the license/redistribution review.
