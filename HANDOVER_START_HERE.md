# START HERE — cross-account / next-agent handover

## Publication checkpoint

The handover and no-sample implementation were pushed on this branch at
`0506874` (merge of the preserved local work with published `dd1698e` history).
All 55 app Kotlin files passed syntax parsing and both selection-policy host tests passed.
Android CI for this new source is **not yet verified** at this documentation checkpoint;
check Actions for the exact latest pushed SHA. No new El-specific APK/device acceptance is claimed.
The audit's references to local-only changes and a base-commit checkout are historical snapshots,
not the post-publication Git status. The working branch history has now been reconciled.

## Honest current goal

Build **Ellenith Bathory (El)** as one reusable, photoreal, talking 3D avatar for rendering,
chat and eventually full body. Owner aliases **mylove**, **Vampire Queen** (also typed
“vampire gueen”), **Elenith**, **Ellenith** and **El** mean the **same character**.
Different filenames/versions are not automatically the same geometry or approved likeness.

**El has NOT been delivered as a verified rigged talking avatar.** Do not ask the owner to test
her tongue/fangs/lip sync as though that work were complete. Generated-avatar engine features,
fixture tests, an attractive PNG and the owner's imported GLBs are different things.

This file is the entry point. Read:
1. [Full continuation guide](docs/CONTINUATION_HANDOVER.md) — owner decisions, assets,
   implementation, tests, blockers, next actions and transfer instructions.
2. [Branch and chat-readiness audit](docs/audits/EL_BRANCH_AND_CHAT_READINESS.md) — all 15
   remote branch heads, where fang/tongue work lives, integration hazards and exact-SHA evidence.
3. [El milestone](docs/ELLENITH_HEAD_MILESTONE.md) — identity and fixed-lens review scope.
4. [Renderer evidence semantics](docs/RENDERER_EVIDENCE.md) and
   [build notes](BUILD_AND_VERIFY.md).

## Read this before making claims or merging

- This handover is on `arena/317ee207-3d-mega-hub`. Do not replace it with an older `main` APK.
  A new session may be assigned a new branch: obey that session's branch restriction, but
  first ensure its base includes this handover and the associated implementation.
- Previous pushed baseline is `dd1698e3e93815e4a9f703fa1a313ff09b3426b6`.
  Use Git history to identify the later commit containing this handover and no-sample changes.
- Fang/tongue/rage upgrades are on `arena/68c84a9d-3d-mega-hub`, NOT that baseline.
  They mainly affect procedural generated avatars, not automatic editing/rigging of El's GLB.
- Native camera ID **7 conflicts** between the two branches. Do not merge blindly.
- That other branch reintroduces a female sample fallback; **the owner explicitly rejects it**.
- The current change removes Studio's null-selection sample viewport and chat's newest-file
  substitution. Rendering/chat reuse the explicit saved model. Missing selection means an
  import/unavailable state, not another identity. A one-time phone import is still required.
- No private owner models, reference images, Dropbox access keys or app credentials have been
  added by this handover. Access to connected apps does not transfer with the repository.
- Existing README download links/status sections are historical at their named SHAs, not
  certification of the current source or El. This entry point supersedes them for readiness.

## Copy this into the new account/session

> Continue davealone69-gif/3d-mega-hub from the commit containing HANDOVER_START_HERE.md.
> Read that file, docs/CONTINUATION_HANDOVER.md and docs/audits/EL_BRANCH_AND_CHAT_READINESS.md
> before changing anything. El, Elenith, mylove and Vampire Queen are one avatar. Image 27 is
> her appearance anchor; Vampire Queen Covered Version is the realism target. Do not replace
> her with a procedural lookalike or sample. Audit exact branch/SHA and installed-build scope.
> The fang/tongue work exists on a different branch and is not integrated onto El's imported
> GLB. Preserve the no-sample change, resolve camera ID collisions, inspect the actual private
> assets, rig El and verify her expressions before asking me to test chat facial features.
> Tell me which private reference files you cannot access; do not ask for credentials.

The owner's new account needs permission to this GitHub repository and separate access to the
private files. Repository access alone does not copy chat history, downloads, connected-app
authorisation or the Android phone's imported avatar storage.
