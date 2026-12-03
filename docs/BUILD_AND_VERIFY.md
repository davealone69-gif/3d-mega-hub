# Build and verify — commands, evidence, blockers

**Date:** 3 December 2026 · **Branch:** `audit/asset-gate-v2` (remote head `677923c`) · **Base:** `d9cedc9`

## 1. What can be built here, and what cannot

| Target | Status | Why |
|---|---|---|
| `afcore` (native engine, host) | **REAL + VERIFIED** | builds with g++ 12, zlib |
| 8 host test suites, 139 assertions | **REAL + VERIFIED** | `tools/host_tests.sh` |
| `tools/glb_audit.py` (20 cases) | **REAL + VERIFIED** | `python3 tools/test_glb_audit.py` |
| `tools/test_ci_workflow.py` (25 checks) | **REAL + VERIFIED** | executes the workflow run step |
| Headless avatar generation (74 MB GLB) | **REAL + VERIFIED** | `af_engine_run_all` → `export_glb`, 53 s |
| LOD measurement (index-only) | **REAL + VERIFIED** | LOD1 41.8 %, LOD2 28.0 % of LOD0 triangles; vertex buffer unchanged |
| Vertex-budget reduction | **REAL + VERIFIED** (host) | 756,158 → 146,184 verts, 1,001,986 → 123,154 tris, 52 morphs and 4 influences intact |
| Shared morph targets across primitives | **REAL + VERIFIED** (host) | 624 duplicated targets → 52 shared accessors, −28 MB |
| KTX2/Basis texture swap | **REAL + VERIFIED** (host, size only) | 5 maps 2.00 MB → 0.93 MB; GLB 16.12 → **15.04 MB**; requires a Basis decoder the engine lacks |
| Android APK / AAB | **BLOCKED** | no Android SDK/NDK or Gradle in this environment; no signing keystore |
| Device verification (SM-S921B) | **BLOCKED** | no hardware, no adb |
| 52-morph hero humanoid from MPFB2 | **BLOCKED** | needs Blender ≥4.2 and MPFB2 asset data, neither present |
| Kit runtime loader | `MISSING` | engine work, not started |

**A signed APK, a signed AAB and device evidence are therefore not deliverables this session produces,
and no document here claims otherwise.** Reporting them as done would be the one failure mode the
charter forbids.

## 2. Commands

```bash
# native engine + all host tests (no CMake required)
tools/host_tests.sh                     # 8 suites, 139 assertions

# asset auditor: contract gate and kit readiness
python3 tools/glb_audit.py <asset>.glb --gate
python3 tools/glb_audit.py <asset>.glb --profile kit
python3 tools/test_glb_audit.py         # 20 cases

# CI workflow validation (structure + executes the run step)
python3 tools/test_ci_workflow.py       # 25 checks

# port the tangent fix to another branch head
python3 tools/apply_tangent_fix.py --root <checkout>
tools/cross_branch_check.sh             # 11/11 code branches apply + compile
```

## 3. Measured results on this branch

| Check | Result |
|---|---|
| Host suites | 8/8 pass — normal 10, tangent 12, LOD 7, camera 57, glb extension 12, imported PBR 31, native sampling 7, scene visibility 3 |
| Auditor fixtures | 20/20 — blocks bad weights, out-of-range joints, >4 influences, NaN, broken animation refs, missing POSITION; warns without blocking on quality |
| CI workflow | 25/25 — YAML, triggers, permissions, glob match, run step green on real assets and red on a malformed one |
| Cross-branch | 11/11 code branches: applies, compiles, one file changed, idempotent |
| Generated avatar | 756,158 verts / 71 joints / 52 blendshapes; `--gate` PASS; `--profile kit` PASS |
| LOD | LOD0 1,001,986 tri; LOD1 41.8 %; LOD2 28.0 %; vertex buffer unchanged at 63.5 MB |

## 4. Reproduction of prior work

Both suites from `arena/317ee207` (`c00c3cd`) were re-run here rather than trusted: auditor **9/9**,
compiler **4/4**. Their commit changes no `app/` or `avatarforge-engine/` file. The kit bundle header
remains `UNVERIFIED` — `compile_cc0_human_kit.py` needs `MPFB2/base.obj`, absent from the repository.

## 5. CI reality

`.github/workflows/asset-audit.yml` exists in the branch, but the Creao GitHub App **cannot write under
`.github/workflows/`**, so the committed copy is staged at `docs/ci/asset-audit.workflow.yml` with a
header note. It must be moved by a token with `workflow` scope. Until then, CI execution is
`UNVERIFIED` — the workflow has been validated locally by executing its run step, not by GitHub running
it.

## 6. Outstanding failures

1. No device evidence: 30 fps p1 / 10 minutes, frame-time, memory, thermal — all untested.
2. 756k vertices / 63.5 MB buffer — over any phone budget; LOD cannot fix it (index-only).
3. Morph import and foreign skeleton — `MISSING` in the engine.
4. Duplicate `tools/glb_audit.py` and workflow between branches — see `docs/AUDITOR_RECONCILIATION.md`.
5. No signed artifacts — keystore not available.
