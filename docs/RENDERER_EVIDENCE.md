# Renderer evidence schema v2

Renderer telemetry now distinguishes `GLB` from `AFHKIT01`. `assetImportMs` is the native steady-clock read/decode/load duration. `glbImportMs` and `afhumanKitImportMs` are format-specific aliases: the inapplicable field is -1, not zero. Reusing a live engine leaves import timing unmeasured (-1).

Persisted diagnostics and final telemetry carry asset format, installed base APK SHA-256, asset SHA-256 and an explicit kit hash/status. A GLB has `kitSha256Status=not_applicable`. Split APK installs retain the existing warning that a base-APK digest is not comparable to a published monolithic APK.

## Morph response, not channel inventory

The non-mutating native `jawOpen` probe measures full-weight sparse target displacement for AFHKIT01. For an AvatarForge FaceRig it evaluates the packed face kernels over loaded bind vertices using CPU shader-parity math. It records tested/affected render vertices and max/RMS displacement in **model coordinates**, not assumed metres. This is not an image-space measurement or proof that the GPU rendered those displacements. The existing Android PixelCopy face-change test remains separate.

Unsupported assets, absent native results and measured zero response have distinct statuses. Reused live rigs are not probed. Malformed/non-finite native evidence cannot claim a measured response.

## Resource sampling

Memory evidence records sample count/window, current and observed peak Java/native heap allocation, available/minimum/total system RAM and whether low-memory was observed. These are sampled values, not continuous peaks or GPU physical allocations.

Thermal evidence records timestamped Android framework status ordinals, availability, observed extrema and transitions. It does not report temperature in Celsius. Pre-API-29 devices explicitly report unsupported. History is bounded to 1,200 readings and labels truncation; aggregates describe the retained window.

## Local verification

- Native C++ build succeeded; 15 standard CTests passed.
- Optional real-bundle AFHKIT01 CTest passed with `AF_HUMAN_KIT_BUNDLE_PATH=app/src/androidTest/assets/af_human_kit.bin` (absolute path supplied to CMake). The probe test snapshots the live buffer by value and verifies byte-for-byte non-mutation.
- Host Kotlin main/test compilation succeeded; 37 tests passed using the repository's JUnit stand-in. The three existing org.json-dependent test classes, including `RendererTelemetryTest`, are compiled but excluded from host execution; Gradle/JUnit must run those in CI.
- Syntax-only check passed for all 53 app Kotlin files, including instrumentation sources. This does not type-check Compose or AndroidX instrumentation dependencies.
- All 55 JNI declarations matched; compiler Python tests passed 5/5 and GLB-auditor tests passed 9/9; `git diff --check` passed.
- CMake and zlib were installed/built only in ignored `build/` directories. No binaries are part of this change.

A full Android Gradle build and updated device/emulator smoke run are still required for this revision. Previous emulator results do not validate these new fields or assertions.
