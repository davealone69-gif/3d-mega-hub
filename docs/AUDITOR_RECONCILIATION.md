# Auditor reconciliation — two `tools/glb_audit.py` files, one merge

**Date:** 3 December 2026 · **Auditor:** independent · **Status:** recommendation, no code changed in either tool

Two branches now add a file at the same path, with the same name and different designs:

| | `audit/asset-gate-v2` (this branch) | `arena/317ee207` @ `c00c3cd` |
|---|---|---|
| `tools/glb_audit.py` | 324 lines | **1,266 lines** |
| Checks | 18 ids (`C1-C3, G1, S1-S6, R1-R3, F1, A1, M1-M2, P1`) | 16 ids (`C01-02, G01-04, S01-04, P01, F01-02, A01, M01-02`) |
| Test file | `test_glb_audit.py`, **20 cases** (11 fixtures + 6 kit + 3 diagnostics) | `test_glb_audit.py`, **9 cases** (unittest) |
| CLI | `--gate`, `--profile kit`, `--stride` | `--gate`, `--stride`, `--max-influences`, `--min-morph-targets`, `--min-images`, `--max-triangles`, `--weight-tolerance` |
| Blocking policy | narrow allow-list; readiness is a **separate profile** | `--gate` with configurable thresholds |
| Triangle budget | absent | **present** (`--max-triangles`, default 150,000) |
| Diagnostics | exit 2 on malformed/missing file | present (tested) |

Also duplicated: `.github/workflows/asset-audit.yml` (60 lines there, 61 here, same intent, different
job/step names). Landing both branches as-is produces **two CI jobs doing the same audit** and a
guaranteed conflict on both paths.

## What each side has that the other lacks

**Only `arena/317ee207` has:** a triangle budget — which matters, because 150,000 is the phone-budget
line my own audit measured the generated avatar against (756,158 verts is 5× over it). That check should
not be lost. It also has richer attribute checks (`G01-G04`) and configurable thresholds.

**Only this branch has:** the explicit split between a *contract* gate (structural safety, narrow
allow-list) and a *readiness profile* (skin, influences 1–4, ≥52 morphs, tangents on every primitive,
≥4 maps, ≥1 clip). That split exists because a single `--gate` exit was mistaken for readiness — the
error this whole review started from. It also has the 20-case matrix, which is what caught two real
defects in the auditor itself (an 8-influence mesh that was not blocking; a case-sensitive extension
match).

## Recommendation

**One tool, merged, not two.** Take `arena/317ee207`'s file as the base — it is the larger design and
its triangle budget is worth keeping — then port three things from this branch:

1. `--profile kit` as a **preset** over the existing threshold flags, so readiness stays a distinct
   verdict rather than a set of flags someone must remember to pass.
2. The narrow blocking allow-list, so quality shortfalls never block a commit.
3. This branch's 20-case test file as the suite (it is a superset: the 9 cases there are largely
   covered, and the negative fixtures are what make the gate trustworthy).

Whoever performs the merge should keep **one** workflow, not two: delete the other rather than rename
it, or the same audit runs twice on every PR.

## Until that merge happens

- Do not merge both branches.
- If `arena/317ee207` lands first, port `--profile kit` and the 20-case suite before relying on the gate
  for readiness. The threshold defaults there already block `<52` morphs and `<3` images when passed
  explicitly; they are not on by default.
- If this branch lands first, port `--max-triangles` before treating the gate as a device-budget guard.

## Verified for this note

- Both files exist at `c00c3cd` and on `audit/asset-gate-v2`; both suites were run here:
  `9/9` (unittest, 0.23 s) and `20/20` respectively. Neither count was taken on trust.
- The workflow files differ at 87 diff lines and share no job id.
- The compiler suite on `c00c3cd` was also reproduced: `4/4`.
