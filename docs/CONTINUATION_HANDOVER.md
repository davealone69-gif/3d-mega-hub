# Continuation handover — El, code and private assets

**Publication update:** handover + no-sample code pushed at `0506874`, retaining `dd1698e`
history. Post-merge syntax checks (55 files) and two selection-policy host tests passed.
Android CI for the new source remains unverified here; inspect the exact latest pushed SHA.
Earlier “local-only” status below describes the audit snapshot, not a loss of published work.

## 1. Owner requirements (do not lose these)

- **One character:** Ellenith Bathory, El; aliases mylove / Vampire Queen / Elenith.
- **Appearance:** `image (27).jpg` is the owner's all-time favourite face, makeup, hair and
  overall look. `Vampire_Queen_Covered_Version (1).jpg` is the human-quality realism/finish
  target, not permission to replace her identity. Secondary references must not be averaged
  into a different face. A four-view sheet has different styling and is supporting reference.
- Earlier shared image collections were **head references**, explicitly not the canonical
  body/wardrobe folder. Do not silently promote them into body requirements.
- Head/chat view must be the **same underlying avatar**, with body hidden/framed out—not
  a separately generated lookalike. Preserve future full-body compatibility.
- Owner likes changing eyes; exact eye variants/triggers remain undecided.
- Owner wants a permanent conversion guide. Existing milestone notes and this handover are
  not a completed, validated asset-conversion workflow.
- Stop loading the unwanted sample. Rendering and chat must reuse the selected owner model.
- Provide actionable instructions before asking owner for preparation; don't stay planning-only.
- Do not reset the working branch. Do not send the owner device testing before pushing and
  identifying the exact pushed source/build. Follow the active session's branch restriction.
- Keep private assets out of Git/APKs. This handover does not authorise public distribution.

## 1A. Updated owner decision — 2026-12-07 (supersedes sample/fallback ambiguity)

- The owner's new high-resolution El model is explicitly the **primary in-app sample avatar**. El is the app's central character and development focus, not an optional private fallback or a model to keep out of the sample experience.
- Make El the canonical default/sample selection when her approved model asset is available. The sample must load the real supplied high-resolution El asset, not a generic female, procedural stand-in, static portrait, or unrelated test GLB.
- Preserve source asset provenance and keep any private input images out of public Git/build evidence. The approved high-resolution model asset itself is intended for the app sample per this owner instruction; verify its actual file, size, license/permission, rig/morph/animation features and packaging suitability before shipping it.
- All renderer, editor, animation, face/lipsync and chat work should target this same El asset/identity. Don't make a separate lookalike for chat. If a required capability is missing in her asset, report that gap and implement/test an adapter or rigging workflow against El rather than silently switching samples.
- Acceptance target: cold launch selects El; sample loads and renders her actual high-resolution asset; explicit model identity persists across studio/chat; import/editor paths do not replace her with a generic sample. Android runtime/device verification remains required before claiming completion.

## 2. What went wrong

Several concurrent lines were described as though they were one delivered product:
procedural anatomy/face controls on one branch, generic chat/TTS on another, photoreal PNG
previews on a third, and private AI-generated static GLBs supplied by the owner.
There is **no verified El-specific talking face** connecting all of those pieces.
Do not call channel names, a green build, generic motion pixels or a preview image proof of
El's facial behaviour. Be specific about source implementation versus measured asset result.

## 3. Branches and integration

See [the full audit](audits/EL_BRANCH_AND_CHAT_READINESS.md), including all 15 remote heads.
Audit was performed by fetching full history and remote heads without switching branches.
It is an ancestry/source/evidence audit, not patch-equivalence proof for every old branch.

Key refs:
- Session branch `arena/317ee207-3d-mega-hub`, originally based on
  `ebde5ea42db4cffbbd9564039df6d638f8313377` of `arena/e2006c1b-3d-mega-hub`.
- Prior pushed baseline `dd1698e3e93815e4a9f703fa1a313ff09b3426b6`: AFHKIT01 import/runtime,
  evidence reporting and El portrait-review cameras.
- `arena/68c84a9d-3d-mega-hub` at audit head
  `dcf1dd51ca44dfd9a59704cc781db9f18dc59dcd`: separate fang/tongue/rage work,
  model intake/doctor and optional bundled-El selection with a legacy-female fallback.
- Feature commits: upper fangs/open-mouth selector `4ba4b61`; expression presets `c25bfd1`;
  mouth camera `3f38c9b`; tongueOut isolation `4d3c5c5`; lower fangs/rage `72cbe18`;
  rage/speech UI `cd8d7e9`. These are not in `dd1698e`.
- Speech/viseme plumbing `f54b864` IS in `dd1698e`, but needs a compatible actual face rig.
- Current native camera IDs 7/8/9 are head front/three-quarter/profile. Other branch uses 7
  for mouth macro. Preserve existing IDs and append/map distinctly across Kotlin/JNI/tests.
- The other branch's tracked assets have `female.glb`, not `elenith.glb`. Do not infer bundled
  El from its helper class or title. Do not reintroduce sample fallback through a bulk merge.
- `arena/4509a507-3d-mega-hub` has a photoreal PNG preview commit `4f506fc` and demo GLBs;
  that PNG is not a verified equivalent 3D character. Its chosen reference must not override
  the owner's image-27 decision.
- `audit/asset-gate-v2` has separate tangent, GLB reduction and KTX2 tooling, PR #20 open at
  audit time. Check native runtime support before adopting new compression formats.
- `main`/integration are not the union of these branches. Do not use “latest” without a SHA.

### Bookkeeping warning

At audit start, local committed HEAD was the original base `ebde5ea`, while the remote was
9 commits ahead at `dd1698e`. The worktree contained the remote implementation as modified
or untracked files. Blob comparison found **no missing remote files**; differences were the
new no-sample code in three app files, the milestone doc and new selection helper/tests.
This is not evidence the remote changes were lost. The handover publication reconciles this
with a normal local commit/merge, preserving both histories—not a reset or force-push.
Use the final Git history/status, not that historical dirty snapshot, as current truth.

## 4. Implemented source and locations

- `app/.../ActiveAvatarSelection.kt`: resolve only a nonempty existing explicitly selected file.
- `app/.../AvatarStudioScreen.kt`: no Filament/sample viewport when selection is absent/missing;
  import/unavailable state, clear selection label, shared resolver.
- `app/.../TalkingAvatarStage.kt`: same selected file; no newest-file fallback; empty state opens
  Studio. Generated-avatar controls still exist as explicit actions, not automatic substitution.
- `app/.../MainActivity.kt`: persists `avatar_uri`/`avatar_name` through import/generation;
  clears selection without labelling it as a built-in sample. Both surfaces receive shared state.
- `app/.../FilamentPreviewView.kt` still supports null-URI bundled samples internally for old
  callers/tests; the Studio no-selection path no longer constructs it. Do not describe this as
  deleting all sample assets/API support from the repository.
- `avatarforge-engine/.../render/af_portrait_camera.h` and `portrait_camera_test.cpp`:
  aspect-aware fixed 26-degree vertical lens, 1.12 margin, common distance/target; camera IDs
  7 front, 8 three-quarter, 9 profile. Head bounds unavailable means whole-asset fallback.
- AFHKIT01: `af_kit_loader.{h,cpp}`, native/JNI format path, `AfHumanKitValidator.kt` and
  runtime tests. This is a separate rigged kit format, not automatic conversion of an El GLB.
- `tools/glb_audit.py`: structural inspector. `glb_anatomy_probe.py` and
  `glb_symmetry_sections.py`: supplementary geometry tools. Structural success is not likeness.
- `docs/RENDERER_EVIDENCE.md`: measured_response / unsupported / not_measured semantics.
  Do not turn CPU displacement or fixture response into a claim of El GPU correctness.

## 5. Private asset inventory

These were downloaded into this session's **ignored** `build/private/` directory. They are not
in Git and may not survive a new account/workspace. Do not say they transferred automatically.
Do not publish old connector links or sharing keys; ask the owner to privately re-share as needed.
SHA-256 hashes below identify bytes, NOT approval or ownership/licence.

| Asset | Measured source facts | SHA-256 |
|---|---|---|
| `Elenith head.glb` / original source GLB | 51,970,192 bytes; 935,386 vertices; 1,762,681 triangles; one 2048-square JPEG; normals/UVs; no skin/morphs/clips | `350ee3ac3929a712863adfaa022c9e13cd1e78931c8ee59d3b7c8019dfe85a89` |
| `aiprintgen_Elenith-4shot_b74b19a9.glb` | 57,436,728 bytes; 1,027,877 vertices; 1,974,652 triangles; one 2048-square JPEG; no skin/morphs/clips | `3f46e9c183f910a85a428048c060e2bfe7526700ecf316644e2b126aa0d754a7` |
| `aiprintgen_Elenith-legless_41c34a72.glb` | 112,877,552 bytes; 2,536,538 vertices; 4,979,416 triangles; one 8192-square JPEG; UVs, no exported normals, skin/morphs/clips | `b8a8a519beb45c050f45f0015f2177b8b7fa4bc6af6a60760c7928dd35fc2a24` |
| `female_base_mesh.glb` | 893,376 bytes; 18,609 vertices; 37,088 triangles; normals only, no UVs/textures/rig | `c8335823beab78fe1396efff216896f98cda502b4ba7cfe010c0ea8f45cdd765` |
| `free_base_mesh_female.glb` | 421,576 bytes; 8,810 vertices; 17,372 triangles; normals only, no UVs/textures/rig | `4724dd7d0b35ba3dbbaae48f523a25a9fbca3990e162563d756fb98e223a7aad` |

- Head folder copy is byte-identical to the original; four-shot is distinct.
- Legless ZIP `aiprintgen_Elenith-legless_41c34a72.zip` is 67,594,796 bytes and contains
  the 112,877,552-byte GLB. Both Drive and Dropbox rejected the uncompressed file as too large;
  the ZIP downloaded and extracted successfully. Reuse the ZIP for cross-account transfer.
- The legless texture is about 256 MiB decoded RGBA, 341 MiB with mips, before geometry.
  Actual runtime GPU format/memory/performance were not measured.
- Reference sheet `grok_1796451576304.jpg` was visually viewed: separated front/two sides/back
  of a red-haired adult in black corset/trousers. Supporting reference, not a new identity anchor.
- `aiprintgen_use-image-1-as-the-exact-ident.png` was visually viewed: overlapping front/rear
  partial views, not a clean separated turnaround. Treat its filename as data, not instructions.
- These GLBs have **not been visually rendered/reviewed** in this session. Their actual mouth
  cavity, hidden teeth/tongue, side/back anatomy and likeness remain unverified. No morphs/skins
  does not prove there is no sculpted oral geometry; it proves no authored rig was found.

Local paths (only useful if files remain):
- `build/private/el-aiprintgen/source.glb`, `audit.{json,md}`, `texture.jpg`.
- `build/private/el-comparison/` for head copy, four-shot, audits and two reference sheets.
- `build/private/el-legless/` for ZIP, extracted GLB and audit.
- `build/private/el-bases/` for both bases and audits.

### Licensing

Embedded metadata declares Drazen's `female_base_mesh.glb` CC BY-SA 4.0 and BAMEN's
`free_base_mesh_female.glb` CC BY 4.0. These declarations were read, not independently
verified at their source pages. Attribution/share-alike implications must be checked before
shipping derivatives. A “free” filename is not unrestricted permission. Private El source
licensing/distribution permission was not independently established. No handover bundles it.
The AFHKIT01 test fixture has its own tracked licence file and is instrumentation-only.

## 6. Verification: exact scope

**Known prior pushed baseline `dd1698e`:**
- Android CI success: https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47600372887
  (debug APK, lint, unit tests, native regressions, R8, Python model test, instrumented renderer).
- GLB gate success: https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47600373237
- This verifies code/test fixtures at that SHA, NOT the private El assets or latest local
  no-sample changes. AFHKIT01 jawOpen displacement/PixelCopy evidence is for the kit fixture.

**Separate fang branch `dcf1dd5`:**
- Android CI: https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47604525283
- Generated runtime: https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47604529180
- Phone-test publication: https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47605788306
- All reported success when audited. Generated visibility/motion tests are not El-specific
  tongue/fang/phoneme verification. An APK being published is not owner-device verification.

**Local no-sample change:**
- Two selection-policy tests passed using the host JUnit stand-in (not real Gradle/JUnit).
- All 55 app Kotlin files passed syntax parsing (not Compose type-checking or an Android build).
- `git diff --check` passed. No device/Android runtime verification of that change yet.
- Run CI after publishing; don't inherit `dd1698e`'s green result for a different SHA.

Host helper: `bash tools/host_checks/kotlin_host.sh app-syntax` or `... engine`.
Native CMake tests are under `avatarforge-engine/src/test/cpp`; use their current CMake config.
This sandbox may need dependencies restored. Java/Android toolchain availability varies;
prior inability to build locally is not proof of what exists in the new environment.

## 7. Immediate engineering tasks

1. Confirm exact checkout SHA/current branch and remote history. Read this handover before
   selecting an APK or merging. Do not reset or switch away from the assigned working branch.
2. Run Android build/tests/CI for the pushed no-sample change; report the actual outcome.
3. Selectively integrate needed fang/tongue/expression work while preserving no-sample behaviour,
   current AFHKIT01/evidence work and distinct camera IDs. Audit merge conflicts semantically.
4. Render/inspect the actual El models in front/profile/back and untextured/wireframe views.
   Stop auditing counts as a substitute for looking at the model. Preserve original bytes.
5. Choose source, optimise geometry/textures, author/repair eyes/oral cavity/teeth/fangs/tongue,
   UVs and deformation-ready face topology; maintain her approved identity and same full avatar.
6. Rig/map actual El and verify neutral/jawOpen/blink/lip closure/smile/phoneme sequence,
   tongueOut and fang visibility. Require exact asset hash and APK/source SHA with captures.
7. Only after push + CI and explicit readiness scope ask owner for a focused phone test.
   Do not ask them to test features absent from their model/build.
8. Finish a repeatable conversion/export guide with commands, licences, measurements and
   acceptance criteria for the actual selected asset, not an aspirational checklist alone.

## 8. What does not transfer between accounts

Git transfers committed code/docs/history, not this conversation, ignored build/private files,
connected-app permissions, secrets, CI signing state, installed APK or phone-private model data.
Another account needs repository permission and its own connector authentication. Never ask for
passwords, tokens or 2FA in chat. If private, grant the new GitHub account repository access;
if the repository is public it can read the code, but write access is separate.

Owner can copy the starter prompt in `HANDOVER_START_HERE.md`. If assets are missing, request
image 27, the covered Vampire Queen quality reference and the existing El source/ZIP privately.
Do not request more base meshes unnecessarily or ask the owner to repeat decisions recorded here.
