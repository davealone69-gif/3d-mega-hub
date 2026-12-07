# Ellenith Bathory (El): head-first quality milestone

## Owner decisions

- Ellenith Bathory, El for short, is the primary character across this project.
- Owner clarification: **mylove**, **Vampire Queen** (including the spelling "vampire gueen"),
  and **Elenith** refer to this same avatar, not separate characters. Preserve original asset
  filenames/provenance; these identity aliases do not imply different GLBs are byte-identical
  or equally approved appearance versions. Image 27 remains the selected appearance anchor.
- The supplied Drive collection contains references for **one character's head only**. It is not
  her main character folder and does not define her body or complete wardrobe.
- Build a reusable 3D talking head first, keeping the eventual full-body character compatible.
- Supply requests/instructions to the owner before asking them to do preparation work.
- Private source images must not be committed, bundled in an APK or published in build evidence.

### Owner-selected appearance and realism anchors

The owner supplied images directly in the conversation and selected:

- **`image (27).jpg`: primary appearance anchor.** The owner's all-time favourite look across
  features, hair and makeup. In the supplied image: long, voluminous wavy deep-red hair, pale
  skin, red irises, burgundy eye makeup/lips and visible upper canine fangs. Preserve this look;
  do not substitute the final reference's haircut, face or styling.
- **`Vampire_Queen_Covered_Version (1).jpg`: final realism/finish target.** The instruction is
  to carry the preferred appearance from image 27 into this level of human-looking rendering.
  Its believable skin, eyes, individual hair strands and light response are quality references,
  not instructions to replace El's identity. This is an aspirational target, not achieved output.
- **Eye changes are desired.** Treat eye appearance as controlled states on the same character,
  not separate heads. Exact colours, glow strengths, triggers and transition timing remain to
  be agreed. Do not bake a single glowing-eye appearance into skin or scene lighting.
- Other supplied head images are secondary references for views/expressions. Do not average
  all faces together or treat blood, backgrounds, wardrobe or every depicted effect as mandatory.

Visual observations above are not measured 3D proportions or calibrated material colours. The
primary image has tilted-head perspective and dramatic lighting; do not bake those into a neutral
mesh or skin base colour. A neutral view and a true side-profile reference are still useful, but
additional reference collection should not override the owner's chosen appearance anchor.
No character age/lore is established here. Existing adult-only generation safeguards are unchanged.
Do not claim to have reconstructed El or reached the supplied images' quality.

## First implementation: consistent head review cameras

IMPLEMENTED IN SOURCE, with projection math VERIFIED ON HOST (not a phone-rendering result).

The talking stage offers Head front / Head 3/4 / Head profile. All three use a 26-degree vertical
field of view, zero pitch/roll, the same target and distance, and respect the viewport aspect.
The front direction follows the existing session's import orientation convention. This does not
infer an arbitrary external model's authored front axis.

Bounds source, in order:

1. Bind-pose vertices with at least 50% combined influence from recognised head/jaw/eye joints.
   This covers the AFHKIT01 head without requiring analytic FaceRig kernels.
2. Analytic FaceRig's head box, with a finite depth estimate instead of its depth half-space.
3. Complete asset bounds when neither is available. This supports static head assets, but a
   full-body mesh without recognised joints is intentionally framed as a whole asset, not guessed.

Fit uses the head AABB's enclosing sphere and the limiting horizontal/vertical viewing angle.
This keeps all three review angles at the same scale. Twelve percent fit margin is not proof of
clearance for arbitrary jaw animation or long hair. Bounds exclude neck-weighted vertices and
may exclude separately weighted hair. Existing bust/full-body camera presets remain available.
The prior general portrait preset and full-body renderer are not replaced.

This is review infrastructure, **not photorealism achieved**. No new skin maps, head mesh, hair,
eye geometry or reconstruction model has been delivered in this change.

## Next work, in order

### 1. Reference agreement (owner + asset review)

Use image 27 as the selected appearance anchor and the final Vampire Queen image as the
rendering-quality anchor. Select supplementary neutral/front/profile views only where they agree
with that appearance; flag discrepancies rather than silently blending them.
Review facial silhouette, nose/lip/chin shapes, eye placement, hairline and defining features.
Use the owner's chosen version rather than averaging inconsistent generated faces.
Confirm whether the character is original or an authorised likeness before any likeness work.

### 2. Authored head asset (currently MISSING for El)

- Neutral head/neck geometry with eyelid and lip edge loops; no baked perspective.
- Separate eyes/cornea, lashes/brows, mouth cavity, teeth and tongue.
- Owner-approved defining features; do not infer fangs or makeup from filenames alone.
- Texture inputs: de-lit skin base colour, tangent normal, spatial roughness and optional
  thickness/scattering masks. A dedicated 4K head set is an authoring target, not a requirement
  to blindly upload all maps uncompressed on the phone.
- Hair cards/groom with alpha and directional shading inputs; verify transparent sorting.
- Documented neck boundary, coordinate system, UVs and rig attachment so the same head can be
  attached to the later body. No independently scaled head/body copy.
- Licence/provenance recorded before any externally sourced asset is distributed.

### 3. Talking deformation and material validation

Verify jawOpen, blink left/right, lip closure, smile, funnel/pucker, eye look and tongue movement.
Channel names alone are not acceptance: check actual mesh response, mouth closure, teeth and
lip intersections and consistent identity while speaking. Do not rely on arbitrary GLB morph
support: the current native GLB reader does not restore general glTF morph targets. AFHKIT01's
sparse morph path and AvatarForge analytic face kernels are distinct existing supported routes.
General authored-head morph import is a separate integration task, not solved by these cameras.

Validate material/texture retention on the actual rendering path before tuning lighting.
Use neutral studio lighting first; dramatic lighting must not conceal missing geometry or maps.
Then evaluate skin specular response, eyes, hair coverage, lashes and lip wetness against anchors.

### 4. Acceptance evidence (not yet measured for El)

- Front, 3/4 and profile captures of the same loaded asset with unchanged lighting and lens.
- Neutral, blink, open jaw and short speech captures; no identity-changing mesh substitutions.
- Record APK/asset hashes, asset format, morph response and renderer errors.
- Record warm-up and sustained frame intervals, sampled memory and thermal status on SM-S921B.
- Emulator rendering evidence remains distinct from phone quality/performance evidence.

## Checks executed for this implementation

- Standalone C++17 camera regression: passed with `-Wall -Wextra -Werror`; covers wide/tall/square
  viewports, equal scale across angles, off-origin bounds, model-unit scaling and invalid inputs.
- Host Kotlin engine production/test compilation: passed; 37 stand-in tests passed. The existing
  three org.json test classes compile but are not executed by this host runner.
- App Kotlin syntax check: passed for 53 files; this is not Compose/AndroidX type checking.
- JNI signature parity: all 55 matched. No new JNI entry point or ABI layout was introduced.
- Full Android NDK/Gradle build and visual device checks: UNVERIFIED for this change.

## Selected model startup (owner request)

IMPLEMENTED IN SOURCE, not Android/device verified:
- Studio and chat resolve the same explicit `avatar_uri` selection, already persisted by
  file, URL and cloud imports. Null, missing or empty selections do not select another asset.
- Studio displays an import/unavailable state instead of constructing the bundled-sample
  viewer when there is no usable selected file. Clearing the selection does not restore a sample.
- Chat no longer falls back to the newest generated/downloaded file in `files/avatars/`.
  A missing model is reported, not replaced with a different identity. Its empty-state primary
  action opens Studio to import the owner's model, rather than generating a substitute.
- No private model or share-link key is included in the source/APK. Files downloaded into
  this development workspace do not automatically exist on the owner's phone. A one-time
  in-app import is necessary; that selection is then reused in rendering and chat.
- This selection change does not rig a static GLB, reduce its geometry, or establish load
  latency, successful GPU upload, likeness or lip-sync readiness.

Host checks: two selection-policy tests pass using the host JUnit stand-in; all 55 app Kotlin
files pass syntax parsing. These are not an Android build or renderer/device verification.
