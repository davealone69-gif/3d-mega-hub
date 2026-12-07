# Branch and El chat-readiness audit

> Publication follow-up: the audited local no-sample changes and handover were subsequently
> preserved, merged with the published current-branch history and pushed at `0506874`.
> Local-HEAD/dirty-tree and local-only observations below describe the audit-time snapshot.
> The feature split and absence of El-specific facial verification remain unresolved.

## Verdict

**The owner's El is not a verified talking avatar.** Earlier statements about adding tongue,
fangs and vampire controls conflated work on another branch, procedural generated avatars,
and the owner's imported GLBs. Those are three different facts and must not be presented as one.
There is currently no valid acceptance test asking the owner to verify El's working fangs/tongue
in chat. Generic chat/TTS/import plumbing is not completion of the requested character.

Scope: fetched all current remote branch heads and full history; inspected ancestry, relevant
commits, oral geometry/shader/UI code, bundled asset tree, and selected exact-SHA CI runs.
This was a read-only branch audit: no checkout, reset, merge, commit, push, or APK publication.
Counts below are ancestry counts, NOT counts of missing features or independent patches.
This is not a full line-by-line review of every historical commit and does not prove patch equivalence.

## Actual repository state

- Current branch remains `arena/317ee207-3d-mega-hub`.
- Local committed HEAD: `ebde5ea42db4cffbbd9564039df6d638f8313377`.
- Current remote head: `dd1698e3e93815e4a9f703fa1a313ff09b3426b6` (local HEAD is 9 commits behind).
- The worktree has the previously pushed implementation materialized as modified/untracked files.
  A blob-by-blob comparison against the remote tree found **no missing remote files** and only
  four differing existing files: `AvatarStudioScreen.kt`, `MainActivity.kt`,
  `TalkingAvatarStage.kt`, and `docs/ELLENITH_HEAD_MILESTONE.md`.
  `ActiveAvatarSelection.kt` and its test are additional local-only files.
- Therefore the long dirty status is not evidence that the nine pushed commits or their code
  were lost. Conversely, a local dirty tree is not a clean checkout of the pushed commit.
- The no-sample/shared-selection changes are local-only and are not part of the checked CI SHA.
- The installed APK's commit is unknown. A release/build existing does not identify the APK
  currently installed on the owner's phone.

## All current remote heads

`Current-only / branch-only` compares the current pushed head against that row's branch.

| Branch | Tip | Current-only / branch-only | Audit finding |
|---|---|---:|---|
| `arena/089497bd-3d-mega-hub` | `58aced0` | 148 / 63 | Older animation/import and male-generation line; ancestry diverges. Do not infer all 63 commits are missing features. |
| `arena/1535c8f6-3d-mega-hub` | `6c9c139` | 58 / 0 | Tip is already an ancestor of the current pushed branch. |
| `arena/1a5b3043-3d-mega-hub` | `758bcfb` | 91 / 0 | Tip is already an ancestor; includes earlier animation module. |
| `arena/25bd4008-3d-mega-hub` | `b79a7d0` | 138 / 70 | Divergent toolchain/app/CI work; requires patch-level review, not bulk merge. |
| `arena/317ee207-3d-mega-hub` | `dd1698e` | 0 / 0 | Current session remote: AFHKIT01, evidence and head-review work; not the fang/rage branch. |
| `arena/33f12efd-3d-mega-hub` | `8df593e` | 289 / 5 | Older Samsung/black-viewport fixes; tip not contained by ancestry. Equivalent fixes not exhaustively checked. |
| `arena/4509a507-3d-mega-hub` | `4f506fc` | 9 / 5 | Separate mylove preview/preset/export line. Photoreal preview commit adds a PNG, not a photoreal working avatar. |
| `arena/5423b392-3d-mega-hub` | `9c7f4da` | 117 / 0 | Tip is already an ancestor; PR #18 merged to integration. |
| `arena/68c84a9d-3d-mega-hub` | `dcf1dd5` | 9 / 22 | 22 branch-only commits: fang/tongue/rage, likeness, intake/doctor, bundled-model fallback. Needs selective integration. |
| `arena/69f20785-3d-mega-hub` | `5756369` | 138 / 4 | Four branch-only animation UI/state and emulator diagnostic commits; equivalent changes not exhaustively checked. |
| `arena/e2006c1b-3d-mega-hub` | `ebde5ea` | 9 / 0 | Current local HEAD/base; all of its committed history is in current remote. |
| `audit/asset-gate-v2` | `48c327a` | 115 / 46 | Separate tangent/audit/decimation/KTX2 tooling line; PR #20 open. Check runtime format compatibility before adoption. |
| `fix/mega-hub-candidate-hardening` | `41c3069` | 437 / 29 | Historical hardening branch, not current product baseline. |
| `integration/avatarforge-renderer-port` | `b8402cc` | 115 / 9 | Nine branch-only commits are evidence documentation; integration is not the union of the active feature branches. |
| `main` | `fa9fc36` | 516 / 0 | Ancestor, 516 commits behind current pushed branch by ancestry; PR #9 remains open. |

## Where the promised features actually are

| Feature | Commit | Current remote contains commit? | Actual scope |
|---|---|---|---|
| Chat stage, speech controller, visemes and word sync | `f54b864` | Yes | Plumbing to drive compatible face channels; not an automatic external-GLB facial rig |
| Sculpted upper canine fangs and open-mouth tongue selector | `4ba4b61` | No | On `arena/68c84a9d-3d-mega-hub`; procedural generator geometry/options |
| Fang/tongue expression presets | `c25bfd1` | No | Expression controls and procedural character work on that branch |
| Fangs macro camera | `3f38c9b` | No | Camera/UI, not added geometry |
| Isolated tongueOut kernel | `4d3c5c5` | No | Analytic face-rig/shader kernel; no automatic creation of missing tongue geometry |
| Lower canine fangs / vampire rage | `72cbe18` | No | Generated anatomy and shader/expression changes |
| Chat Calm-to-Rage / fangs framing / speech moods | `cd8d7e9` | No | UI/controller work on the separate branch |
| Optional bundled El selection | `dcf1dd5` | No | Picks `models/elenith.glb` IF shipped; otherwise falls back to `models/female.glb` |

Confirmed source details:
- On the fang branch, `BodyField::teethShape` builds the upper/lower fang SDFs and
  `tongueShape` builds the tongue. `applyOralShapes` returns immediately unless `openMouth`
  is enabled. This is generation-time anatomy, not an imported-mesh editor.
- Its `af_rig.cpp` stamps a `tongueOut` analytic deformation kernel. A channel name/kernel does
  not establish that an arbitrary imported face has correct topology or oral geometry.
- Current native session creation reuses a generated live engine only when the path is in
  `LiveRigRegistry`; otherwise it imports the asset. Setting `allowLiveRig = true` alone does
  not manufacture a compatible mouth rig for an external GLB.
- The fang branch's tracked main-assets tree contains **female.glb, not elenith.glb**.
  The optional-El helper is not evidence that the private El model was actually shipped.
- The separate mylove commit `4f506fc` adds a photoreal-preview PNG. Its own commit message
  distinguishes that preview from a roughly 445 KB demo GLB. It is not proof of an equivalent
  photoreal rendered/animated model. That line also selects a different appearance reference;
  it must not silently override the owner's image-27 appearance anchor.

## Integration hazards found

1. **Camera ID collision:** current branch uses native ID 7 for `HEAD_FRONT`; fang branch uses
   7 for `MOUTH_MACRO`. A blind merge can send the wrong camera command. Preserve existing
   IDs and append a distinct ID, updating Kotlin, JNI and parity tests together.
2. **Sample fallback regression:** importing `dcf1dd5` wholesale reintroduces precisely the
   fallback to the unwanted female sample that the owner asked to remove.
3. **Separate ownership of features:** the current branch has AFHKIT01 loader/evidence and
   head-review work that the fang branch does not contain (9 current-only commits). Replacing
   the current branch with the fang branch would drop that committed line.
4. **Appearance drift:** the mylove line and procedural vampire presets are not automatic
   approval to replace El's face/hair identity with another generated preset.
5. **Imported geometry:** merging generator fangs does not add editable separate teeth,
   tongue, eyelids, eyes, skin weights or blendshapes to the owner's downloaded GLBs.

## Evidence: what passed and what did not

### Current pushed head `dd1698e`

[Android CI run 47600372887](https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47600372887)
completed successfully: debug build, lint, unit tests, native regressions, R8 check, Python
model self-test and the instrumented renderer-smoke job. The GLB asset gate
[47600373237](https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47600373237) also passed.

This establishes the gated code/fixtures at that SHA. It does not verify the private El GLBs,
which are not bundled into those tests. AFHKIT01 jawOpen displacement/pixel checks concern
the test kit, not proof of El's lip sync or tongue/fangs.

### Fang branch head `dcf1dd5`

Its Android CI [47604525283](https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47604525283),
generated-runtime workflow [47604529180](https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47604529180)
and phone-test publication [47605788306](https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47605788306)
report success at exact SHA `dcf1dd51ca44dfd9a59704cc781db9f18dc59dcd`.
Source includes procedural fang SDF/region checks and generated mesh teeth/tongue assertions.
The inspected generated-runtime test is a generated-avatar visibility/motion test, not an El
speech/tongue/fang acceptance test. No claim is made here that those specific oral checks were
visually verified on the owner's phone or that an installed APK has these commits.

### Owner assets already structurally audited

The supplied head and four-shot GLBs have no skins or morphs. The legless GLB has 2,536,538
vertices, 4,979,416 triangles, one 8192-square colour JPEG, no exported normals, no skeleton,
weights, morphs or clips. Those facts do not rule out sculpted teeth/tongue inside the geometry;
the assets have not yet been visually inspected in cross-section/rotation to establish that.
They DO rule out claiming an authored facial rig is already present in these files.

## What the owner should (and should not) be testing

- No request to test El speaking, exposing fangs, or extending her tongue is justified yet.
- On an identified existing APK, chat/TTS/network and model import/display are infrastructure
  tests only. They must be labelled as such, not presented as progress proof of El's face rig.
- The owner does not need to supply more base meshes right now. Already supplied files are
  sufficient to begin actual visual geometry inspection and choose a working source.

## Required completion path (not done by this audit)

1. Reconcile the current branch's local commit bookkeeping without resetting or losing the
   local no-sample changes; retain the current branch identity.
2. Selectively integrate relevant tongue/fang/expression changes ON THIS branch, resolving
   native camera IDs and excluding the sample fallback. Do not bulk replace the app.
3. Visually inspect El's actual geometry; establish oral cavity, eyes, teeth/fangs and tongue
   components, workable face topology and a phone-appropriate geometry/texture budget.
4. Build/map and validate the actual El facial rig while preserving image-27 identity and the
   shared head/full-body avatar. Keep source models private.
5. Gate neutral/open jaw, blink, lip closure, smile, phoneme sequence, tongueOut and fang
   visibility on that exact asset. Require screenshots/short capture plus asset and APK hashes;
   test no texture tearing, teeth penetration, neck/body or hair deformation regressions.
6. Push the exact current-branch result and verify Android CI before asking for phone tests.
   Only then provide a labelled El-specific acceptance checklist.

No private assets, embedded sharing keys or connector downloads are included in this audit file.
