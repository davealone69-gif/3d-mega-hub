# CC0 authored-kit integration — compatibility spike plan

**Written:** 3 December 2026 · **Author:** independent asset auditor · **Status:** plan, no engine change
**Correction of record:** an earlier chat assessment implied that 52 morph targets plus a matching order
would be enough for a kit to animate, and that a clean `--gate` exit meant kit readiness. Both were
wrong on this codebase. This document replaces those claims.

## 1. What the checkout actually does with a foreign GLB

Verified by reading the code, on `audit/asset-gate-v2` (base `d9cedc9`):

| Capability | State | Evidence a coordinator can re-run |
|---|---|---|
| Import morph targets | **not read at all** | `grep -c morph avatarforge-engine/src/main/cpp/src/af_glb_read.cpp` → `0` |
| Import a foreign skeleton | shown **static**, joint count 0, channels not applied | documented in `afcore.h` (import block) and `docs/NEURAL_CORE_MASTER_PLAN.md:245-251` on `arena/4509a507`; code `AF_ASSET_FOREIGN_SKELETON_STATIC` |
| Influences read on import | **exactly four**; `JOINTS_1`/`WEIGHTS_1` never read | `af_glb_read.cpp:804-830` |
| Tangents on import | taken from the file; no UV-derived generation | `af_glb_read.cpp:761-764`, fallback `:730` |
| Tangent generation for generated bodies | added on this branch (`af_tangent.h`, 17 lines in `rebuildVertexBuffers`) | `af_tangent_test.cpp`, 12 assertions |
| Kit compiler | `tools/compile_cc0_human_kit.py` → `AFHKIT01`, present on `arena/4509a507` and `arena/e2006c1b` **only** | `git ls-tree -r <branch> \| grep compile_cc0` |
| Compiled bundle / runtime loader | **absent in every checkout inspected** | no `AFHKIT01` file, no loader symbol in `afcore.h` |

Consequence: **an authored kit cannot animate on this runtime today**, regardless of how many morph
targets it ships. Matching the canonical blendshape order is necessary but far from sufficient —
nothing reads the targets, and nothing adopts the skeleton.

## 2. Licensing is per asset, not per kit

The compiler's own header states its provenance:

- MakeHuman Community / MPFB2 — **CC0 1.0**
- NAVER Labs Europe `anny` — **Apache-2.0** (attribution + `NOTICE` obligation, *not* public domain)

So "CC0 kit" is a shorthand, not a licence. Before any candidate is used, record in one file:
source repository, exact version/SHA, licence per component, and whether each of the following is
covered — base mesh, topology/targets, weights, **maps**, **hair**, **garments**, eye/teeth geometry,
and any bundled sample content. Keep the `NOTICE` and licence texts with the asset. Images used as
style references (the Vampire Queen set) are not geometry and do not satisfy any of this.

## 3. The gate is not a readiness verdict — so there is now a second profile

`--gate` blocks structural faults only (container, influences > 4, weight sums, joint indices, NaN,
broken animation references, missing `POSITION`). It deliberately does not block "not photoreal yet".

`--profile kit` is a separate, stricter verdict over the same measurements. It blocks unless:

| Requirement | Threshold |
|---|---|
| Skinned | at least one skin |
| Influences | 1–4 inclusive |
| Morph targets | ≥ 52 |
| Tangents | present on every primitive |
| Textures | ≥ 4 maps |
| Animation clips | ≥ 1 |
| Contract | zero blocking contract failures |

```bash
python3 tools/glb_audit.py candidate.glb --profile kit     # readiness, exit 1 on any gap
python3 tools/glb_audit.py candidate.glb --gate            # commit safety only
```

Measured today: the engine's own generated avatar **passes** the kit profile (4 influences, 52 channels,
5 maps, tangents, 15 clips). The bundled `female.glb` **fails 6 of 6** readiness criteria. That is the
distinction the single `--gate` exit was hiding.

## 4. Spike steps (one candidate, measured, in order)

1. **Pin the candidate.** Source repo, version/SHA, licence per component (§2). No pin, no spike.
2. **Gate it.** `--gate` must exit 0. A structural failure ends the spike; do not "work around" it.
3. **Measure the contract.** Record vertices, triangles, influences max, morph count, image count and
   total texture memory, joint count, clip count. Produce the numbers, not impressions.
4. **Readiness.** `--profile kit` result, with the failing lines kept verbatim.
5. **Prove the runtime path in this order**, because each step gates the next:
   a. geometry + materials render at all (existing path);
   b. **skeleton adoption or retarget** — today a foreign skeleton is static, so this is the first
      real engineering task, not a configuration step;
   c. **morph import** — nothing reads foreign morph targets today; this is new code in the importer;
   d. **tangents** — the kit must ship them, or the importer must generate them (the UV-derived
      generator on this branch covers generated bodies only);
   e. **LOD** — one decimated chain that preserves morph channels and four influences.
6. **Device acceptance — the only bar that counts.** On the SM-S921B: 30 fps **p1** sustained for
   **10 minutes**, with a frame-time trace, a memory series and battery/thermal readings captured, plus
   100 % crops of skin, eyes, teeth and a hand. Until those artefacts exist, the spike is
   `UNVERIFIED` no matter how green the host tests are.

## 5. Decision rule

- **Proceed** only if steps 1–6 all produce artefacts.
- **Partial pass** (renders, but no skeleton/morph path) means the kit is a **quality reference** for
  the procedural generator, not a production asset. That outcome is still valuable and costs little.
- **Fail at step 2** means discard and pick another candidate; no importer work is justified.

## 6. What would have to be built, if the spike succeeds

| Work | Where | Why the order matters |
|---|---|---|
| Foreign-skeleton adoption or retarget to the 71-joint rig | importer + `af_rig`/`af_retarget` | without it the kit is a statue |
| Morph-target import (read `targets`, map names → channels) | `af_glb_read.cpp`, `af_engine` | without it a 52-shape face is inert |
| Tangent generation on import when absent | importer, reusing `af_tangent.h` | without it normal maps mis-shade |
| LOD chain with morph + weight preservation | offline or engine | 756k vertices / 74 MB does not ship |
| Kit loader for `AFHKIT01` | runtime | the compiler's output has no consumer today |

None of this is started here. It is a scope estimate for the coordinator, not a change.

## 7. What is verified vs. what is recommended

- **Verified:** the code facts in §1, the readiness thresholds in §3 and their test cases, the
  licence statements in §2 as written in the compiler header.
- **Recommended:** the spike order in §4, the decision rule in §5, the device bar in §6.
- **Not verified:** any candidate kit's actual contents, any runtime behaviour, any device frame rate.
  A kit that passes the profile is still only *plausible* until step 6 produces artefacts.
