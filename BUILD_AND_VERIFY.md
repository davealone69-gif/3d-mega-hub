# 3D Mega Hub: build and verification

Current status and results live in [README.md](README.md). This file describes how the app is built, what each automated gate proves, and how to verify a build on the phone.

## Render routes

| Content | Renderer | Notes |
|---|---|---|
| Generated and imported GLBs | `AvatarForgeSurfaceView` and native AvatarForge OpenGL ES renderer | OpenGL ES only. The Vulkan backend source stays in the tree but is not compiled into `libafrender.so`, and the library does not link `libvulkan.so` (CMake option `AF_ENABLE_VULKAN`, off). The release gate reads the library's dependencies back from the APK. Foreign GLBs remain static in this native importer; generated AvatarForge GLBs retain their supported rig/clip route. |
| Imported `AFHKIT01` human-kit files | Same `AvatarForgeSurfaceView`; AFHKIT01 validator → JNI memory loader → existing `afcore`/GLES renderer | Implemented and passed Android CI emulator smoke in run [47081040502](https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47081040502); owner-phone runtime/performance remain unverified. The current test fixture has a 55-joint rig, 52 name-mapped ARKit morphs and 48 additional body targets, but no embedded animation clips or image textures. Import is bounded to 64 MiB. |
| Bundled sample `female.glb` and external multi-material/multi-clip GLBs | `FilamentPreviewView` (Filament core and gltfio) | OpenGL ES first. Filament tries its own Vulkan backend only if its OpenGL ES start-up fails. AFHKIT01 is not routed to Filament. |

Filament is initialised with `Filament.init()` and `Gltfio.init()` on the main thread before any Filament object is created. `filament-utils-android` is not a dependency.

## AFHKIT01 import path — PARTIAL / CI emulator verified; owner device UNVERIFIED

- Document-picker imports are sniffed by the eight-byte `AFHKIT01` magic. Kit files receive a fixed-header and size check, are copied into app-private `files/avatars/` with a `.afhuman` extension, and are passed to `nativeCreateHumanKit`; ordinary files still go through the existing bounded GLB validator and texture preparation.
- The C++ decoder validates the complete payload, expands seam-split render geometry, preserves body/tongue submeshes, derives normals/tangents, restores four-influence skinning and expands sparse morph deltas. The native file read and Kotlin preflight use a 64 MiB cap.
- The Android bridge maps the 52 ARKit channel names to matching AFHKIT01 morph records and applies them through AvatarForge's engine before invalidating the GLES vertex buffer. `TalkingAvatarStage` detects a saved kit and selects this same load path. Android CI run [47081040502](https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47081040502) compiled the app and passed the emulator AFHKIT01 morph-pixel test; the owner phone remains untested.
- The test-only 1,636,944-byte source fixture lives in `app/src/androidTest/assets/af_human_kit.bin`; its attribution and digest are in `app/src/androidTest/assets/AF_HUMAN_KIT_LICENSE.txt`. It is not packaged as a production app asset.
- Host `afhuman_kit_runtime` verifies the native decoder/engine contract. Android CI run [47081040502](https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47081040502) passed the instrumentation test that imports through `MainActivity`, verifies `SurfaceView` pixels and 52 face-channel names, compares PixelCopy output for `jawOpen`, exercises camera movement, and checks session cleanup. This emulator fixture pass does not establish owner-phone performance or visual quality.
- Current AFHKIT01 fixture has no image textures, hair, covered outfit or embedded animation clips. A user may retarget an external motion pack through existing UI, but that is not an embedded clip or an Android-verified animation result.

## Renderer session rules

One render thread owns the EGL context, the engine, the renderer and the `ANativeWindow` for the life of a surface.

- A **valid frame** is one that was presented by `eglSwapBuffers()` and drew in-frustum model geometry (draw calls and triangles above zero).
- The session **fails** only if frames come back for 15 seconds without a single valid frame. The failure text, with the frame counters and GL/EGL error codes, stays on screen as the final status.
- A session that presents valid frames slowly keeps running and reports its measured numbers.
- If a running session stops producing valid frames for 15 seconds it reports that and keeps retrying.
- A C++ exception in the renderer does not abort the app. The JNI entry points that create a session, draw a frame or resize turn it into a Java exception, which the render thread reports as the renderer failure before it tears the session down.
- A renderer failure and a teardown failure are reported together in the final status. Neither replaces the other.
- The UI thread never waits for the render thread. When a screen closes, Android can take the Surface away while a frame is still being drawn; that frame is counted as "cut off by surface shutdown" with its EGL code, not as an error. A failed swap while the session is meant to be rendering is an error.
- Visible-pixel verification (debug builds) needs three presented frames. The render thread then finishes the frame's GPU work, asks PixelCopy for the real SurfaceView, and holds the next frame until the copy is answered. The background sampled at the four corners is subtracted and at least 5,000 geometry pixels are required.
- Generated AvatarForge GLBs retain their supported skeleton and clip path (the tracked historical emulator run covered that route; it is not current-head evidence). Other foreign GLBs are static in the AvatarForge importer: it does not apply their foreign skeleton, clips or morph targets. Generated avatars use the engine's analytic GPU FaceRig. AFHKIT01 is a separate custom path with a 55-joint rig and 52 name-mapped source facial morphs; its import and `jawOpen` PixelCopy change passed the CI emulator test in run [47081040502](https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47081040502), not a user-phone performance or visual-quality test.

## Measured diagnostics

The numbers under the Avatar viewport are measured on the device about once per second.

| Number | How it is measured |
|---|---|
| Frame rate, frame-interval p50/p95/p99/max | `System.nanoTime()` between successful presents, over the last 240 frames |
| Render-call p50/p95/max | `System.nanoTime()` around the native render call |
| Last frame CPU and swap time | `steady_clock` inside the renderer, split at `eglSwapBuffers()` |
| Draw calls, triangles, vertices | The renderer's counters for the frame |
| GLB import, renderer init, first frame | `steady_clock` around each native step |
| GPU bytes for textures, geometry and render targets | Sizes the renderer requested from the driver. Not physical GPU memory. |
| Native and Java heap | `Debug.getNativeHeapAllocatedSize()` and `Runtime` |
| GL-error frames, EGL swap failures, failed draws | `glGetError()` drained every frame; `eglSwapBuffers()` results |
| Frames cut off by surface shutdown | A swap that failed after Android had asked the session to stop; reported separately from errors |
| Native sessions created and destroyed | Counters in the JNI layer |

A value that has not been measured is shown as "not measured", never as zero time.

Below the measured numbers the panel shows three identity lines: the app version, build type, phone model and Android version; the SHA-256 of the installed APK; and the SHA-256 of the GLB on screen. An APK installed directly from its file is stored unchanged, so the APK line equals the published SHA-256 of that file. For an install from an app bundle the line says that the value is not comparable.

Files written to `Downloads/3D Mega Hub Diagnostics`:

- `renderer_diagnostics.json` at each renderer checkpoint, including the latest measured snapshot.
- `renderer_telemetry.json` with the final measured numbers when a viewport closes.
- `imported_glb_diagnostic.png`, `generated_avatar_diagnostic.png` or `failed_render.png` from the PixelCopy check (debug builds).

Both JSON files carry a `build` block (application ID, version, debuggable flag, SHA-256 and size of the installed APK, split-install flag, device manufacturer and model, Android release and API level, ABI) and `assetSha256`. A saved report therefore names the APK, the phone and the file it measured.

**Settings → Previous app exits** shows Android's own record of crashes, native crashes and ANRs from earlier runs (Android 11 and newer).

## Automated gates

A gate proves only what it ran on. An emulator pass is not a phone pass.

| Gate | Workflow | What it proves |
|---|---|---|
| Native regression (CTest) | `android.yml` runs all registered host tests (16 in the current checkout, including `generation_contract_regression`, `animation_system` GLSL-vs-CPU FaceRig parity, `animation_roundtrip`, `avatar_lod_select_regression`, and `afhuman_kit_runtime`); `avatarforge-diagnostic-apk.yml` runs six targeted suites | Sampling, determinism, 3D4ME fabric & iris presets, PBR normal/subsurface floors, GLB parsing, WebP handling, camera frustum, region-aware LOD, scene visibility, animation retargeting/blending, GPU/CPU facial parity, and AFHKIT01 decoder/engine contracts on a host build |
| JNI / Kotlin parity & CI failure parser | `android.yml` (`model-tools` job) | `tools/check_jni_kotlin_parity.py` verifies all 47 Kotlin `external fun` signatures against C++ JNI definitions; `tools/test_ci_report_test_failures.py` verifies CI crash/JUnit reporting |
| Importer robustness (CTest `glb_import_robustness`) | same | 8,000 deterministic mutations of a valid GLB (truncation, wrong lengths, changed numbers, flipped bytes, swapped tokens) are each rejected with an error or accepted; the test fails on a crash, and on an accepted file whose index or submesh range lies outside its buffers |
| Unit tests, lint, debug APK, R8 | `android.yml` | The app compiles, unit logic passes, lint is clean, the release minifies |
| AvatarForge GLES renderer smoke | `android.yml` | Run [47081040502](https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47081040502) finished **SUCCESS** after rerunning its initially failed renderer-smoke job. The CI emulator passed four imported SurfaceView assets (bundled GLB, AFHKIT01, WebP and JPEG), the generated-avatar diagnostic and the glTF clip test. |
| AFHKIT01 engine/runtime core | Host `afhuman_kit_runtime` CTest | **Passed on host** for the local bundle: format tables, 88-byte vertex ABI, four influences, body/tongue submeshes, all 100 morphs, all 52 name-mapped facial channels, tongue deformation and arm pose. This does not compile JNI, draw Android pixels or establish device quality. |
| AFHKIT01 Android import/render | `AvatarForgeRendererSmokeTest#cc0AfHumanKitLoadsThroughProductionSurfaceViewAndExposesFaceChannels` | **Passed on the CI emulator** in run [47081040502](https://github.com/davealone69-gif/3d-mega-hub/actions/runs/47081040502), after rerunning the initially failed smoke job. The six-test gate required AFHKIT01 import/pixels, 52 channel names, a `jawOpen` PixelCopy delta, camera motion and native-session cleanup. No owner-device evidence is recorded. |
| Imported rigged file with clips | `android.yml`, same job (since `ff9e6ba`) | `GlbClipPreviewTest`: a generated rigged figure with three clips opens in the glTF viewer through the real app; the viewer lists the clips by the names in the file; a tap on a clip's chip chooses that clip; the picture differs between two times of a clip and is the same again on return. The script requires six tests and the test's `CLIP_PREVIEW_EVIDENCE` line. Pause, loop, speed and the seek slider are not tested |
| Model tools self-test | `android.yml` (since `ff9e6ba`) | `tools/glb_figures/test_figures_to_clips.py`: a generated showcase file of four figures in one animation track is converted to one figure with a clip per motion, and the result is checked (24 checks) |
| Generated avatar, direct | `avatarforge-diagnostic-apk.yml`, `avatarforge-generated-runtime.yml` | Native generation, mesh validation, OpenGL ES draw and pixel readback |
| Generated avatar through the production surface | same | Generate, export, import and render full-screen through `AvatarForgeSurfaceView`, with PixelCopy proof |
| Native exception barrier | `avatarforge-generated-runtime.yml` | Real C++ exceptions thrown inside the JNI barrier arrive as Java exceptions with the right text, and native code keeps running afterwards |
| Debug APK inspection | `avatarforge-diagnostic-apk.yml` | The debug APK that is published for the phone test is read back before the emulator tests run: application ID, version, SDK levels, debuggable flag, ABIs, library set, library dependencies, signature and signing certificate. A mismatch fails the job. The log prints `APK_INSPECTION`, and `APK_CHAIN` shows that the inspected file and the uploaded file are the same |
| Downloaded-APK verification | `avatarforge-diagnostic-apk.yml` | A separate job downloads the published artifact on another machine, inspects the APK again, and checks that it is the file that was built, inspected and run by the production render test of the same commit and workflow run. Any broken link fails the job |
| Phone-test APK publication | `publish-phone-test-apk.yml`, started by hand for one commit | It builds nothing. It checks again that the latest finished run of each of the four workflows succeeded for that commit, that the diagnostic run and Android CI built the commit itself with no job skipped, and that the diagnostic run recorded `chain_complete=true` for this commit and this run. It then takes the APK from that run's artifact, compares its SHA-256 with the record, attaches it to a pre-release, downloads it again from there without credentials and compares once more. A failed check publishes nothing; a release whose download differs is deleted. The rules are exercised by a self-test in the same run |
| Report identity | every emulator job that renders | The job log prints the identity block from the saved report and compares the APK SHA-256 the app reports for itself with the APK file that was installed. Printed as evidence, not enforced |
| Signed release preview | `release-preview.yml` | Package name, versions, SDK levels, ABI set, required libraries and both signatures are read back from the APK and AAB and compared with the Gradle configuration. A second clean build, made without the Gradle build cache, must be byte-identical for both files; when it is not, the gate fails and names the part of the file that differs |
| Emulator launch, debug and signed release | `release-preview.yml` | Install, launch, Filament sample loads and presents a frame, no crash or ANR. The signed, minified release APK is the same file whose hash was verified |

The signed-preview gate also reads the dependencies of every packaged native library back from the APK with `readelf`. It fails if `libafrender.so`, `libafcore.so` or `libmega_hub_avatarforge.so` links `libvulkan.so`, or if `libafrender.so` does not link `libGLESv3.so`.

Each emulator job prints the measured renderer evidence in its log and uploads logcat, the diagnostics files and a SHA-256 manifest.

## Evidence rules

These are the owner's rules for using diagnostics as evidence. They are kept as written.

**A passing diagnostic is reusable evidence for the exact APK, asset and device state it measured. It is not a reason to rebuild repeatedly.**

- If source code, build configuration, native libraries or packaged assets have not changed, do not rebuild just to repeat a passing diagnostic. Reuse the report and only rerun a diagnostic when the asset, device state, renderer lifecycle or suspected failure condition changes.
- After a coherent batch of source changes, perform one consolidated validation cycle against the exact resulting commit: native/unit tests, Android build/lint/R8, relevant renderer instrumentation, emulator install/launch and artifact capture. Do not build between individual edits in the same batch.
- A successful build proves compilation/package assembly only. A renderer diagnostic proves only the checks it actually performs. The diagnostic must identify its APK/source commit, asset hash, device/API/backend, capture method, thresholds and result before it can be reused as evidence.
- A previous APK's passing diagnostics do not validate changed source code. A newly built APK still needs one install/runtime validation on the target device before that new APK is called phone-verified.
- A generated-avatar diagnostic must not be used as a substitute for imported-GLB verification. Imported GLBs must independently pass actual surface capture and visible-pixel checks.
- FRAME_PRESENTED means EGL presented frames; it does not mean visible geometry was verified. PIXELS_VERIFIED requires a successful PixelCopy capture and at least 5,000 foreground geometry pixels after background subtraction. FAILED, capture timeout, missing screenshot or missing report must remain failures, not be silently converted into passes.
- In debug builds, imported GLBs use the same PixelCopy visible-pixel gate as the generated diagnostic. A zero count from a report without pixel verification enabled is NOT MEASURED, not proof of an invisible model.
- Preserve failure artifacts and diagnose them before another code change. Do not rerun an unchanged failing test repeatedly unless the next run changes one defined variable or captures missing evidence.

| Result in a report | What it proves | What it does not prove |
|---|---|---|
| STARTING | Renderer worker began | EGL or model loading |
| RENDERER_ACTIVE | Native renderer session and GLES context initialized | Geometry drawn or visible |
| FRAME_PRESENTED | Required EGL swaps, draw calls, triangles and frustum checks observed | Pixels reached the displayed surface |
| PIXELS_VERIFIED | PixelCopy captured foreground geometry above threshold | Model quality, correct appearance controls, animation or long-session stability |
| FAILED | A required diagnostic stage failed | Root cause, until failure details are inspected |

### Test APK readiness gate

The owner's gate, kept as written:

> A test APK is **READY** only when every condition below is independently proven for the same current PR head commit:
>
> 1. The production generated-GLB-to-GLES `SurfaceView` runtime instrumentation test passes on that exact head. A generated-avatar unit test, basic pixel test, imported-GLB test, emulator install-only smoke, or unrelated green check is not a substitute.
> 2. Every required Android build job passes on that exact head, including the required Android compilation, unit/lint/R8/native and renderer test jobs configured for this PR.
> 3. A fresh APK artifact is produced by a workflow run for that exact head. A stale artifact or artifact from a different SHA is rejected.
> 4. Download the artifact and verify the APK itself: package/application ID, signing certificate/signature, and APK SHA-256. Record the exact artifact URL, source commit, package, signing identity and digest.
> 5. Correlate workflow run head SHA, test result, artifact provenance and APK inspection. If any link is missing or ambiguous, status remains **PARTIAL**, **UNVERIFIED** or **BLOCKED**, never READY.
>
> Do not merge PR #9 to `main`. Do not send a readiness notification until all five conditions are satisfied. On the first fully verified ready APK, notify the owner with the exact commit SHA, direct artifact download link, APK SHA-256 and production render-test evidence, then stop monitoring.

How the workflows prove each condition:

| Condition | Proof | Where to read it |
|---:|---|---|
| 1 | `GeneratedAvatarRuntimeTest#generatedAvatarExportedGlbMustRenderThroughProductionSurfaceView` passes | `avatarforge-diagnostic-apk.yml`, job "Build debug APK and verify generated avatar pixels": `PIXELS_VERIFIED` and the test's PASS line |
| 2 | Unit tests, lint, R8, debug APK, native regression and the render smoke pass | `android.yml`, all six jobs |
| 3 | The debug APK is uploaded by the run that built and tested it | Artifact `3D-Mega-Hub-generated-avatar-diagnostic-debug-apk` of that run |
| 4 | A second job downloads the artifact on another machine and inspects the APK: application ID, version, SDK levels, ABIs, library dependencies, signature, certificate, SHA-256 | Job "Download the published debug APK and verify it": `APK_INSPECTION` |
| 5 | The same job checks that the downloaded file is the file the build job inspected, the file named in `SHA256SUMS`, and the APK the app reported for itself while the production render test ran, and that the build record names this commit and this workflow run | `DOWNLOAD_VERIFY … chain_complete=true` |

Two limits follow from how Git and GitHub work, and they are stated wherever a result is reported:

- A commit cannot contain the results of its own workflow runs. The record for a head commit is written into the pull request description after its runs have finished. The README gives the results for the commit before it, and `git diff --stat <that commit>..HEAD` shows what changed since.
- A workflow started by a pull request builds GitHub's merge of the head into the base branch, and reports that merge commit as its source. A workflow started by hand on the branch builds the head commit itself. The debug APK for the phone comes from a run started on the branch, so its record names the head commit.

Each CI job builds its own debug APK and signs it with a debug key created on that runner, so debug APKs from different jobs have different SHA-256 values even for the same commit. Only the one artifact named in the readiness record matches the SHA-256 published there.

**How the APK reaches the phone.** The gate asks for a direct download link. A workflow artifact is not one: it downloads only for a signed-in GitHub account and arrives as a zip. `publish-phone-test-apk.yml` therefore attaches the verified file to a pre-release named `phone-test-<first seven characters of the commit>`, as `3D-Mega-Hub-debug-<commit>.apk`. The pre-release is public, like the repository and its earlier debug builds. The readiness record gives that link.

The workflow publishes the APK of a commit only while that commit is the head of the branch, or while the head differs from it in documents and in the publishing files alone. Adding the publishing step is itself a commit, and under the evidence rules above a commit that changes no source, build configuration, native library or packaged asset is no reason to rebuild. Any other difference makes the workflow refuse: the four workflows then have to run on the head, and that commit is published instead.

## Local commands

```bash
# Native engine on a host machine (CMake 3.22+, a C++17 compiler, zlib)
cmake -S avatarforge-engine/src/main/cpp -B build/host -DBUILD_TESTING=ON
cmake --build build/host --parallel 2
ctest --test-dir build/host --output-on-failure

# AFHKIT01 compiler regression and the local host integration probe
python3 tools/test_compile_cc0_human_kit.py
python3 tools/compile_cc0_human_kit.py \
  --source build/cc0-human-kit/anny-0.6.2-py3-none-any.whl \
  --out build/cc0-human-kit/af_human_kit.bin \
  --summary-json build/cc0-human-kit/af_human_kit_manifest.json
cmake --build build/host --target af_kit_runtime_test --parallel 2
ctest --test-dir build/host --output-on-failure -R '^afhuman_kit_runtime$'
python3 tools/glb_audit.py build/host/af_human_kit_runtime.glb --gate

# The Android validator and production SurfaceView integration still require JDK/SDK + emulator/device
./gradlew :avatarforge-engine:testDebugUnitTest :app:compileDebugKotlin
./gradlew :app:connectedDebugAndroidTest

# The same tests under AddressSanitizer and UndefinedBehaviorSanitizer, then a longer robustness run
SAN="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"
cmake -S avatarforge-engine/src/main/cpp -B build/asan -DBUILD_TESTING=ON -DAF_OPT_FLAGS=-O1 \
  -DCMAKE_CXX_FLAGS="$SAN" -DCMAKE_SHARED_LINKER_FLAGS="$SAN" -DCMAKE_EXE_LINKER_FLAGS="$SAN"
cmake --build build/asan --parallel 2
ASAN_OPTIONS=detect_leaks=1:allocator_may_return_null=1 \
  build/asan/af_glb_import_robustness_test app/src/main/assets/models/female.glb 30000 1337

# Android (JDK 21, Android SDK 35, NDK 26.1.10909125, CMake 3.22.1)
./gradlew :app:testDebugUnitTest :app:lintDebug :app:assembleDebug
./gradlew :app:connectedDebugAndroidTest        # needs a device or emulator

# Signed release (needs your keystore; never commit it)
ANDROID_RELEASE_STORE_FILE=/path/to/keystore.jks \
ANDROID_RELEASE_STORE_PASSWORD=... ANDROID_RELEASE_KEY_ALIAS=... ANDROID_RELEASE_KEY_PASSWORD=... \
./gradlew :app:assembleRelease :app:bundleRelease
bash .github/scripts/verify-release.sh verify \
  app/build/outputs/apk/release/app-release.apk \
  app/build/outputs/bundle/release/app-release.aab release-check
```

A release build without all four signing values stops with a `BLOCKED` message. No unsigned release is produced.

## Phone gate: Samsung SM-S921B

Only the owner can run this. Use the debug APK named in the readiness record at the top of the open pull request: it is the file that passed the emulator gates, and its source commit, SHA-256, application ID and signing certificate are recorded there. The record links to it as a direct download: the file is the `.apk` itself and no GitHub sign-in is needed. The debug build is the one that carries the on-screen diagnostics and the visible-pixel check.

1. Uninstall any earlier build, then download the APK and open it to install. Each CI debug APK is signed with its own throwaway key, so Android refuses to install it over an earlier build. If the phone blocks the installation, allow the browser to install unknown apps, and switch off Auto Blocker under Settings, Security and privacy.
2. Open **Avatar**. The bundled sample should appear in the viewport.
3. Tap **Import GLB**, choose a GLB, and wait for the viewport to show it.
4. Check the line **Installed APK SHA-256** under the measured numbers against the SHA-256 published for the APK you downloaded. If they differ, stop: a different build is installed.
5. Read **Measured renderer diagnostics** under the viewport after about ten seconds. Note the frame rate, the p95 frame interval, GLB import time, the GPU byte figures and the error line. The error line should read zero for all three counters. "1 cut off by surface shutdown" in the saved file is normal.
6. Drag to orbit, pinch to zoom and double-tap to reset. The camera line should change and the frame counter should keep rising.
7. Tap **Generate avatar**, wait for it to finish, and repeat steps 5 and 6.
8. Leave the Avatar tab and return, rotate the phone, and send the app to the background and back, three times each. The "Native sessions" line should show created and destroyed staying one apart while the viewport is open.
9. Open **Settings** and read **Previous app exits**. It should report no crashes, native crashes or ANRs.
10. Copy `renderer_telemetry.json` and `renderer_diagnostics.json` from `Downloads/3D Mega Hub Diagnostics`.

**AFHKIT01 is a separate optional gate.** The APK does not ship a production human-kit asset. Generate the local bundle with the documented compiler and transfer that exact file to the phone; import it through the document picker. Record the asset SHA-256, APK identity, device/API/backend, renderer status, 52 exposed face-channel names, PixelCopy capture, and native session counters. Then apply `jawOpen` / speech lip-sync and confirm the rendered pixels change. A host CTest pass, visible neutral frame, or animation/pose control alone does not prove facial morph rendering. No SM-S921B AFHKIT01 result exists yet; keep that result **UNVERIFIED** until captured.

The two files name the APK, the phone and the asset they measured, so they are the evidence. Until they are supplied, phone rendering, performance and lifecycle stay **UNVERIFIED**.
