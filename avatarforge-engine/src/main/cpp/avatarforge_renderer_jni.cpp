#include <jni.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>

#include "afcore.h"
#include "avatarforge_live_rig.h"
#include "avatarforge_studio_life.h"
#include "render/af_render.h"
#include "render/af_render_common.h"
#include "render/af_portrait_camera.h"
#include <cctype>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
/* Process-wide lifetime accounting. A session is counted once it has been handed to Java and
   again when its destructor has released the renderer, engine and ANativeWindow. created minus
   destroyed is therefore the number of native sessions Java still owns; a value that does not
   return to zero after every surface has gone is a native resource leak. */
std::atomic<int64_t> gSessionsCreated{0};
std::atomic<int64_t> gSessionsDestroyed{0};

using SteadyClock = std::chrono::steady_clock;
int64_t microsBetween(SteadyClock::time_point from, SteadyClock::time_point to) {
    return std::chrono::duration_cast<std::chrono::microseconds>(to - from).count();
}

struct NativeAvatarSession {
    ANativeWindow* window = nullptr;
    std::shared_ptr<af_engine> liveEngine;
    af_engine* engine = nullptr;
    af::Renderer* renderer = nullptr;
    int width = 0;
    int height = 0;
    af::CameraState camera{};
    af::CameraState targetCamera{};
    af::CameraState initialCamera{};
    bool cameraGliding = false;
    af::RendererOptions baseOptions{};
    int32_t activeLightingPreset = 0;
    float lightRotationOffsetDeg = 0.0f;
    af::StudioMicroLifeState microLife{};
    bool userFaceOverride = false;
    bool allForeignSubmeshes = false;
    bool isLiveRig = false;
    bool isHumanKit = false;
    int32_t highlightedRegion = -1;
    float boundsMin[3] = {0.0f, 0.0f, 0.0f};
    float boundsMax[3] = {0.0f, 1.75f, 0.0f};
    float minDistance = 0.05f;
    float maxDistance = 100.0f;
    std::string sourceGlbPath;
    std::string verificationReport;
    /* Measured with steady_clock in nativeCreate/nativeRender; -1 means "not measured". */
    int64_t importMicros = -1;        /* format-specific read/decode/import; -1 if reused    */
    int64_t poseMicros = -1;          /* initial AF_CLIP_REST for skinned imports            */
    int64_t rendererInitMicros = -1;  /* Renderer::create + resize + attach                   */
    int64_t createMicros = -1;        /* the whole nativeCreate call                          */
    int64_t firstFrameMicros = -1;    /* the first renderFrame(): shader/geometry/LOD upload  */
    int64_t framesRequested = 0;
    bool countedAsCreated = false;
    ~NativeAvatarSession() {
        // Renderer may still reference both the engine buffers and the native window.
        if (renderer) {
            renderer->waitIdle();
            renderer->attachEngine(nullptr);
            delete renderer;
            renderer = nullptr;
        }
        if (liveEngine) {
            engine = nullptr;
            liveEngine.reset();
        } else if (engine) {
            af_engine_destroy(engine);
            engine = nullptr;
        }
        if (window) {
            ANativeWindow_release(window);
            window = nullptr;
        }
        if (countedAsCreated) gSessionsDestroyed.fetch_add(1, std::memory_order_relaxed);
    }
};

/* Hands a fully constructed session to Java and records it in the lifetime counters. */
jlong publishSession(std::unique_ptr<NativeAvatarSession>& session) {
    session->countedAsCreated = true;
    gSessionsCreated.fetch_add(1, std::memory_order_relaxed);
    return reinterpret_cast<jlong>(session.release());
}

void throwState(JNIEnv* env, const std::string& message) {
    jclass type = env->FindClass("java/lang/IllegalStateException");
    if (type) {
        env->ThrowNew(type, message.c_str());
        env->DeleteLocalRef(type);
    }
}

/* Reports a C++ exception to Java without allocating native memory: the exception may well be
   std::bad_alloc. A Java exception that is already pending is the first cause and is kept. */
void throwNativeFailure(JNIEnv* env, const char* where, const char* detail) noexcept {
    if (env->ExceptionCheck()) return;
    char message[512];
    std::snprintf(message, sizeof(message), "%s failed with a native exception: %s",
                  where, (detail && *detail) ? detail : "no description");
    jclass type = env->FindClass("java/lang/IllegalStateException");
    if (type) {
        env->ThrowNew(type, message);
        env->DeleteLocalRef(type);
    }
}

/*
 * A C++ exception must never unwind into the JVM: that aborts the whole app. The engine's C API
 * already catches its own exceptions, but the renderer does not, and it allocates hundreds of
 * megabytes of geometry and level-of-detail buffers for a large avatar. Every entry point that
 * runs renderer code goes through this barrier. The exception becomes an IllegalStateException;
 * the Kotlin render thread reports it as the renderer failure and tears the session down.
 */
template <typename Result, typename Body>
Result jniBarrier(JNIEnv* env, const char* where, Result fallback, Body&& body) noexcept {
    try {
        return body();
    } catch (const std::bad_alloc&) {
        throwNativeFailure(env, where, "out of native memory (std::bad_alloc)");
    } catch (const std::exception& failure) {
        throwNativeFailure(env, where, failure.what());
    } catch (...) {
        throwNativeFailure(env, where, "unknown C++ exception");
    }
    return fallback;
}

jlong createImportedSession(JNIEnv* env, jobject surface, jstring assetPath, jint width, jint height,
                            jboolean preferVulkan, jboolean allowLiveRig, bool loadHumanKit);
jlong createGeneratedSession(JNIEnv* env, jobject surface, jint width, jint height, bool debugMagenta);
}

extern "C" JNIEXPORT jlong JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeCreate(
    JNIEnv* env, jobject, jobject surface, jstring glbPath, jint width, jint height,
    jboolean preferVulkan, jboolean allowLiveRig) {
    return jniBarrier<jlong>(env, "AvatarForge renderer start", 0, [&]() -> jlong {
        return createImportedSession(env, surface, glbPath, width, height, preferVulkan, allowLiveRig, false);
    });
}

extern "C" JNIEXPORT jlong JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeCreateHumanKit(
    JNIEnv* env, jobject, jobject surface, jstring kitPath, jint width, jint height,
    jboolean preferVulkan) {
    return jniBarrier<jlong>(env, "AFHKIT01 AvatarForge renderer start", 0, [&]() -> jlong {
        return createImportedSession(env, surface, kitPath, width, height, preferVulkan, JNI_FALSE, true);
    });
}

namespace {
jlong createImportedSession(JNIEnv* env, jobject surface, jstring glbPath, jint width, jint height,
                            jboolean preferVulkan, jboolean allowLiveRig, bool loadHumanKit) {
    if (!surface || !glbPath || width <= 0 || height <= 0) {
        throwState(env, "AvatarForge renderer requires a Surface, asset path and non-zero size");
        return 0;
    }
    /* Copy the path and give the JNI characters back at once, so that no later failure, a C++
       exception included, can leave them pinned. */
    const char* pathChars = env->GetStringUTFChars(glbPath, nullptr);
    if (!pathChars) return 0;
    std::string pathCopy;
    try {
        pathCopy = pathChars;
    } catch (...) {
        env->ReleaseStringUTFChars(glbPath, pathChars);
        throw;
    }
    env->ReleaseStringUTFChars(glbPath, pathChars);
    const char* path = pathCopy.c_str();
    const SteadyClock::time_point createStart = SteadyClock::now();

    std::unique_ptr<NativeAvatarSession> session(new (std::nothrow) NativeAvatarSession());
    if (!session) {
        throwState(env, "Unable to allocate AvatarForge render session");
        return 0;
    }

    session->window = ANativeWindow_fromSurface(env, surface);
    if (!session->window) {
        throwState(env, "Android could not provide a native window for the AvatarForge surface");
        return 0;
    }
    session->width = width;
    session->height = height;
    if (!loadHumanKit) session->sourceGlbPath = pathCopy;

    if (!loadHumanKit && allowLiveRig == JNI_TRUE) {
        auto live = af::LiveRigRegistry::acquireForPath(pathCopy);
        if (live && af_engine_submesh_count(live.get()) > 0) {
            session->liveEngine = std::move(live);
            session->engine = session->liveEngine.get();
            session->isLiveRig = true;
            session->importMicros = -1; /* an existing live rig was reused; no import was measured */
            float zeroWeights[52] = {};
            af_engine_apply_blendshapes(session->engine, zeroWeights, 52);
        }
    }

    if (!session->engine) {
        af_spec spec{};
        af_spec_init(&spec);
        const int32_t createResult = af_engine_create(&spec, nullptr, &session->engine);
        if (createResult != AF_OK || !session->engine) {
            throwState(env, "af_engine_create failed: " + std::to_string(createResult));
            return 0;
        }

        const SteadyClock::time_point importStart = SteadyClock::now();
        int32_t importResult = AF_ERR_IO;
        if (loadHumanKit) {
            std::unique_ptr<std::FILE, decltype(&std::fclose)> input(std::fopen(path, "rb"), &std::fclose);
            if (!input) {
                throwState(env, std::string("Could not open AFHKIT01 file: ") + path);
                return 0;
            }
            if (std::fseek(input.get(), 0, SEEK_END) != 0) {
                throwState(env, "Could not seek in AFHKIT01 file");
                return 0;
            }
            const long byteCount = std::ftell(input.get());
            if (byteCount <= 0 || byteCount > 64L * 1024L * 1024L ||
                std::fseek(input.get(), 0, SEEK_SET) != 0) {
                throwState(env, "AFHKIT01 file is empty, exceeds the 64 MiB Android limit, or could not be rewound");
                return 0;
            }
            std::vector<uint8_t> bundle(static_cast<size_t>(byteCount));
            if (std::fread(bundle.data(), 1, bundle.size(), input.get()) != bundle.size()) {
                throwState(env, "AFHKIT01 file ended during its bounded read");
                return 0;
            }
            importResult = af_engine_load_afhuman_kit_from_memory(session->engine, bundle.data(), bundle.size());
        } else {
            importResult = af_engine_import_glb(session->engine, path);
        }
        session->importMicros = microsBetween(importStart, SteadyClock::now());
        const std::string importError = af_engine_last_error(session->engine)
            ? af_engine_last_error(session->engine) : "";
        if (importResult != AF_OK) {
            const char* format = loadHumanKit ? "AFHKIT01" : "GLB";
            throwState(env, std::string("AvatarForge ") + format + " load failed (" +
                            std::to_string(importResult) + "): " + importError);
            return 0;
        }
        session->isHumanKit = loadHumanKit;
    }

    /* Apply the initial skin pose before reading submesh bounds for camera framing.
       Static GLBs have no joints and keep their original import path. */
    if (loadHumanKit || af_engine_joint_count(session->engine) > 0) {
        const SteadyClock::time_point poseStart = SteadyClock::now();
        const int32_t poseResult = af_engine_apply_clip(session->engine, AF_CLIP_REST, 0.0f);
        session->poseMicros = microsBetween(poseStart, SteadyClock::now());
        if (poseResult != AF_OK) {
            const char* poseError = af_engine_last_error(session->engine);
            throwState(env, "Applying initial AF_CLIP_REST before GLES camera framing failed (" +
                            std::to_string(poseResult) + "): " +
                            (poseError ? poseError : ""));
            return 0;
        }
    }

    const int32_t submeshCount = af_engine_submesh_count(session->engine);
    const af_submesh* submeshes = af_engine_submeshes(session->engine);
    if (submeshCount <= 0 || !submeshes) {
        throwState(env, "AvatarForge imported no renderable submeshes");
        return 0;
    }
    bool allForeignSubmeshes = true;
    for (int32_t i = 0; i < submeshCount; ++i) {
        if (submeshes[i].region >= 0) {
            allForeignSubmeshes = false;
            break;
        }
    }

    af::RendererOptions options{};
    /* Vulkan-first on hardware Android GPUs (Xclipse 940, Adreno, Mali, Immortalis) with
       automatic GLES 3.1 fallback on software emulators or when Vulkan is unavailable. */
    options.preferVulkan = (preferVulkan == JNI_TRUE);
    options.quality = af::QualityPreset::HIGH;
    options.msaaSamples = 4;
    options.shadowMapSize = 2048;
    options.shadowSoftness = 1.65f;
    options.enableBloom = true;
    options.enableSss = true;
    if (allForeignSubmeshes) {
        // Standard glTF 2.0 assets (§3.4) face +Z; studio portrait key + fill lighting for yawDeg = 0.
        options.sunAzimuthDeg = 152.0f;
        options.sunElevationDeg = 28.0f;
        options.sunIntensity = 1.35f;
        options.environmentIntensity = 0.82f;
        options.exposure = 0.82f;
    } else {
        options.sunAzimuthDeg = 34.0f;
        options.sunElevationDeg = 28.0f;
        options.sunIntensity = 1.35f;
        options.environmentIntensity = 0.82f;
        options.exposure = 0.82f;
    }
    std::string rendererError;
    const SteadyClock::time_point rendererStart = SteadyClock::now();
    session->renderer = af::Renderer::create(session->window, options, &rendererError);
    if (!session->renderer) {
        throwState(env, "AvatarForge renderer creation failed: " + rendererError);
        return 0;
    }
    if (!session->renderer->resize(width, height)) {
        throwState(env, "AvatarForge renderer rejected the Android surface dimensions");
        return 0;
    }
    session->renderer->attachEngine(session->engine);
    session->renderer->invalidateMesh();
    session->rendererInitMicros = microsBetween(rendererStart, SteadyClock::now());

    // Fit the imported asset, not a hard-coded 1.75 m avatar. This handles tiny props,
    // large scenes and GLBs whose origin is far from their actual geometry.
    float boundsMin[3] = { 1.0e30f, 1.0e30f, 1.0e30f };
    float boundsMax[3] = { -1.0e30f, -1.0e30f, -1.0e30f };
    for (int32_t i = 0; i < submeshCount; ++i) {
        for (int axis = 0; axis < 3; ++axis) {
            boundsMin[axis] = std::min(boundsMin[axis], submeshes[i].bounds_min[axis]);
            boundsMax[axis] = std::max(boundsMax[axis], submeshes[i].bounds_max[axis]);
        }
    }
    const float cx = 0.5f * (boundsMin[0] + boundsMax[0]);
    const float cy = 0.5f * (boundsMin[1] + boundsMax[1]);
    const float cz = 0.5f * (boundsMin[2] + boundsMax[2]);
    const float dx = boundsMax[0] - boundsMin[0];
    const float dy = boundsMax[1] - boundsMin[1];
    const float dz = boundsMax[2] - boundsMin[2];
    const float radius = std::max(0.0001f, 0.5f * std::sqrt(dx*dx + dy*dy + dz*dz));
    const float aspect = static_cast<float>(width) / static_cast<float>(height);
    const float halfVertical = 28.0f * 3.14159265358979323846f / 360.0f;
    const float tanHalfV = std::max(0.01f, std::tan(halfVertical));
    const float tanHalfH = std::max(0.01f, tanHalfV * aspect);
    const float halfPlanExtent = std::max(0.0001f, 0.5f * std::max(dx, dz));
    const float halfHeightExtent = std::max(0.0001f, 0.5f * dy);
    const float fitDistH = halfPlanExtent / tanHalfH + 0.5f * dz;
    const float fitDistV = halfHeightExtent / tanHalfV + 0.5f * dz;
    af::CameraState camera{};
    camera.yawDeg = allForeignSubmeshes ? 0.0f : 180.0f;
    camera.targetX = cx;
    camera.targetY = cy;
    camera.targetZ = cz;
    camera.fovDeg = 28.0f;
    camera.distance = std::max(fitDistH, fitDistV) * 1.12f;
    session->baseOptions = options;
    session->allForeignSubmeshes = allForeignSubmeshes;
    for (int axis = 0; axis < 3; ++axis) {
        session->boundsMin[axis] = boundsMin[axis];
        session->boundsMax[axis] = boundsMax[axis];
    }
    session->camera = camera;
    session->targetCamera = camera;
    session->initialCamera = camera;
    session->cameraGliding = false;
    session->minDistance = std::max(0.02f, radius * 0.25f);
    session->maxDistance = std::max(session->minDistance * 8.0f, camera.distance * 6.0f);
    // buildCameraUbo derives near/far from the imported model bounds each frame.
    // Keep clipping-plane policy in one place instead of maintaining a second camera contract.
    session->renderer->setCamera(camera);
    session->createMicros = microsBetween(createStart, SteadyClock::now());
    return publishSession(session);
}

jlong createGeneratedSession(JNIEnv* env, jobject surface, jint width, jint height, bool debugMagenta) {
    if (!surface || width <= 0 || height <= 0) {
        throwState(env, "Generated-avatar verification requires a valid Surface and non-zero size");
        return 0;
    }
    std::unique_ptr<NativeAvatarSession> session(new (std::nothrow) NativeAvatarSession());
    if (!session) {
        throwState(env, "Unable to allocate generated-avatar native session");
        return 0;
    }
    session->window = ANativeWindow_fromSurface(env, surface);
    if (!session->window) {
        throwState(env, "Android could not provide a native window for the verification surface");
        return 0;
    }
    session->width = width;
    session->height = height;

    /* This exact engine handle is generated, validated, attached and rendered below. */
    af_spec spec{};
    af_spec_init(&spec);
    spec.seed = 1337;
    const int32_t createResult = af_engine_create(&spec, nullptr, &session->engine);
    if (createResult != AF_OK || !session->engine) {
        throwState(env, "af_engine_create failed: " + std::to_string(createResult));
        return 0;
    }

    static constexpr const char* kPrompt =
        "Adult woman, athletic build, 175 cm tall, medium dark hair, black t-shirt and jeans";
    af_spec resolved{};
    const int32_t matched = af_engine_analyze_prompt(session->engine, kPrompt, &resolved);
    if (matched < 0) {
        const char* error = af_engine_last_error(session->engine);
        throwState(env, std::string("Prompt analysis failed: ") + (error ? error : "unknown error"));
        return 0;
    }
    if (resolved.seed != 1337 || resolved.sex != AF_SEX_FEMALE ||
        resolved.build != AF_BUILD_ATHLETIC || resolved.hair_style != AF_HAIR_MEDIUM ||
        /* "black t-shirt and jeans" is the T-shirt outfit, which is built with jeans. The parser
           used to answer "jeans and jacket" here, and this check used to require that answer. */
        resolved.outfit != AF_OUTFIT_TSHIRT ||
        !std::isfinite(resolved.height_m) || std::fabs(resolved.height_m - 1.75f) > 0.001f) {
        throwState(env, "Prompt parser did not resolve the exact expected spec: seed=" +
            std::to_string(resolved.seed) + " sex=" + std::to_string(resolved.sex) +
            " build=" + std::to_string(resolved.build) + " hair=" +
            std::to_string(resolved.hair_style) + " outfit=" +
            std::to_string(resolved.outfit) + " height_m=" + std::to_string(resolved.height_m));
        return 0;
    }
    const int32_t generationResult = af_engine_run_all(session->engine);
    if (generationResult != AF_OK) {
        const char* error = af_engine_last_error(session->engine);
        throwState(env, "Procedural generation failed (" + std::to_string(generationResult) +
                        "): " + (error ? error : ""));
        return 0;
    }
    const int32_t poseResult = af_engine_apply_clip(session->engine, AF_CLIP_REST, 0.0f);
    if (poseResult != AF_OK) {
        const char* error = af_engine_last_error(session->engine);
        throwState(env, "Applying AF_CLIP_REST failed (" + std::to_string(poseResult) +
                        "): " + (error ? error : ""));
        return 0;
    }

    char meshReport[2048] = {};
    const int32_t meshResult = af_engine_validate_deformed_mesh(
        session->engine, meshReport, static_cast<int32_t>(sizeof(meshReport)));
    if (meshResult != AF_OK) {
        throwState(env, std::string("Generated mesh validation failed: ") + meshReport);
        return 0;
    }
    af_stats engineStats{};
    const int32_t statsResult = af_engine_stats(session->engine, &engineStats);
    if (statsResult != AF_OK) {
        throwState(env, "af_engine_stats failed: " + std::to_string(statsResult));
        return 0;
    }
    const af_vertex* vertices = af_engine_vertices(session->engine);
    const int32_t vertexCount = af_engine_vertex_count(session->engine);
    float minY = std::numeric_limits<float>::infinity();
    float maxY = -std::numeric_limits<float>::infinity();
    for (int32_t i = 0; i < vertexCount; ++i) {
        minY = std::min(minY, vertices[i].pos[1]);
        maxY = std::max(maxY, vertices[i].pos[1]);
    }
    const float generatedHeight = maxY - minY;
    if (engineStats.triangle_count <= 0 || engineStats.vertex_count <= 0 ||
        engineStats.joint_count <= 0 || engineStats.blendshape_count <= 0 ||
        !std::isfinite(generatedHeight) || generatedHeight <= 0.0f) {
        throwState(env, "Generated-avatar engine returned invalid live geometry metrics: triangles=" +
            std::to_string(engineStats.triangle_count) + " vertices=" +
            std::to_string(engineStats.vertex_count) + " joints=" +
            std::to_string(engineStats.joint_count) + " blendshapes=" +
            std::to_string(engineStats.blendshape_count) + " height_m=" +
            std::to_string(generatedHeight) + "; mesh=" + meshReport);
        return 0;
    }

    af::RendererOptions options{};
    options.preferVulkan = false;
    options.quality = af::QualityPreset::HIGH;
    options.msaaSamples = 4;
    options.shadowMapSize = 2048;
    options.shadowSoftness = 1.65f;
    options.enableBloom = !debugMagenta;
    options.enableSss = true;
    options.sunAzimuthDeg = 34.0f;
    options.sunElevationDeg = 28.0f;
    options.sunIntensity = 1.35f;
    options.environmentIntensity = 0.82f;
    options.exposure = 0.82f;
    options.groundPlane = false; // Pixel threshold must measure the avatar, not a studio floor.
    options.verifyFramePixels = true;
    options.debugMagenta = debugMagenta;
    std::string rendererError;
    session->renderer = af::Renderer::create(session->window, options, &rendererError);
    if (!session->renderer) {
        throwState(env, "Generated-avatar GLES renderer creation failed: " + rendererError);
        return 0;
    }
    const af::RendererInfo rendererInfo = session->renderer->info();
    if (rendererInfo.backend != "gles31") {
        throwState(env, "Generated-avatar test requires GLES 3.1, got backend=" + rendererInfo.backend);
        return 0;
    }
    if (!session->renderer->resize(width, height)) {
        throwState(env, "Generated-avatar renderer rejected the verification surface dimensions");
        return 0;
    }
    session->renderer->attachEngine(session->engine);
    session->renderer->invalidateMesh();

    const int32_t submeshCount = af_engine_submesh_count(session->engine);
    const af_submesh* submeshes = af_engine_submeshes(session->engine);
    if (submeshCount <= 0 || !submeshes) {
        throwState(env, "Procedural generation produced no renderable submeshes");
        return 0;
    }
    float boundsMin[3] = {1.0e30f, 1.0e30f, 1.0e30f};
    float boundsMax[3] = {-1.0e30f, -1.0e30f, -1.0e30f};
    for (int32_t i = 0; i < submeshCount; ++i) {
        for (int axis = 0; axis < 3; ++axis) {
            boundsMin[axis] = std::min(boundsMin[axis], submeshes[i].bounds_min[axis]);
            boundsMax[axis] = std::max(boundsMax[axis], submeshes[i].bounds_max[axis]);
        }
    }
    const float cx = 0.5f * (boundsMin[0] + boundsMax[0]);
    const float cy = 0.5f * (boundsMin[1] + boundsMax[1]);
    const float cz = 0.5f * (boundsMin[2] + boundsMax[2]);
    const float dx = boundsMax[0] - boundsMin[0];
    const float dy = boundsMax[1] - boundsMin[1];
    const float dz = boundsMax[2] - boundsMin[2];
    const float radius = std::max(0.0001f, 0.5f * std::sqrt(dx*dx + dy*dy + dz*dz));
    const float aspect = static_cast<float>(width) / static_cast<float>(height);
    const float halfVertical = 32.0f * 3.14159265358979323846f / 360.0f;
    const float halfHorizontal = std::atan(std::tan(halfVertical) * aspect);
    const float limitingHalfAngle = std::max(0.01f, std::min(halfVertical, halfHorizontal));
    af::CameraState camera{};
    camera.targetX = cx;
    camera.targetY = cy;
    camera.targetZ = cz;
    camera.fovDeg = 32.0f;
    camera.distance = radius / std::sin(limitingHalfAngle) * 1.15f;
    session->renderer->setCamera(camera);

    session->verificationReport = std::string("prompt=") + kPrompt +
        " seed=1337 parser_matches=" + std::to_string(matched) +
        " resolved_sex=" + std::to_string(resolved.sex) +
        " resolved_build=" + std::to_string(resolved.build) +
        " resolved_hair=" + std::to_string(resolved.hair_style) +
        " resolved_outfit=" + std::to_string(resolved.outfit) +
        " renderer_backend=" + rendererInfo.backend +
        " height_m=" + std::to_string(generatedHeight) +
        " blendshapes=" + std::to_string(engineStats.blendshape_count) +
        " " + meshReport;
    return publishSession(session);
}
} // namespace

extern "C" JNIEXPORT jlong JNICALL
Java_com_davemega_hub_avatarforge_GeneratedAvatarRuntimeTest_nativeCreateGenerated(
    JNIEnv* env, jobject, jobject surface, jint width, jint height) {
    return jniBarrier<jlong>(env, "Generated-avatar renderer start", 0, [&]() -> jlong {
        return createGeneratedSession(env, surface, width, height, false);
    });
}

extern "C" JNIEXPORT jlong JNICALL
Java_com_davemega_hub_avatarforge_GeneratedAvatarRuntimeTest_nativeCreateGeneratedDebug(
    JNIEnv* env, jobject, jobject surface, jint width, jint height, jboolean debugMagenta) {
    return jniBarrier<jlong>(env, "Generated-avatar renderer start", 0, [&]() -> jlong {
        return createGeneratedSession(env, surface, width, height, debugMagenta == JNI_TRUE);
    });
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_davemega_hub_avatarforge_GeneratedAvatarRuntimeTest_nativeRenderGenerated(
    JNIEnv* env, jobject, jlong handle, jfloat deltaSeconds) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer) return JNI_FALSE;
    return jniBarrier<jboolean>(env, "Generated-avatar frame", JNI_FALSE, [&]() -> jboolean {
        session->renderer->renderFrame(deltaSeconds);
        return session->renderer->stats().framePresented ? JNI_TRUE : JNI_FALSE;
    });
}

extern "C" JNIEXPORT jintArray JNICALL
Java_com_davemega_hub_avatarforge_GeneratedAvatarRuntimeTest_nativeGetVerificationStats(
    JNIEnv* env, jobject, jlong handle) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer || !session->engine) return nullptr;
    const af::RendererStats rs = session->renderer->stats();
    af_stats es{};
    af_engine_stats(session->engine, &es);
    const jint values[16] = {
        rs.frames, rs.drawCalls, rs.triangles, rs.vertices,
        rs.framePresented ? 1 : 0, rs.boundsInFrustum ? 1 : 0,
        rs.readbackValid ? 1 : 0, rs.readbackNonBlackPixels,
        rs.readbackWidth, rs.readbackHeight, es.joint_count, es.blendshape_count,
        rs.presentedFrames, rs.boundsAllCornersInDepthRange ? 1 : 0,
        rs.firstOutsideCorner, rs.outsideCorners
    };
    jintArray result = env->NewIntArray(16);
    if (result) env->SetIntArrayRegion(result, 0, 16, values);
    return result;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_davemega_hub_avatarforge_GeneratedAvatarRuntimeTest_nativeGetVerificationReport(
    JNIEnv* env, jobject, jlong handle) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer) return env->NewStringUTF("invalid native verification session");
    const af::RendererStats rs = session->renderer->stats();
    char details[1024];
    std::snprintf(details, sizeof(details),
        " framePresented=%d presentedFrames=%d boundsInFrustum=%d allDepthCornersInRange=%d "
        "firstOutsideCorner=%d outsideCorners=%d firstOutsideView=(%.6f,%.6f,%.6f) "
        "viewDepth=[%.6f,%.6f] clip=[%.6f,%.6f] "
        "readbackValid=%d readbackNonBlackPixels=%d readbackSize=%dx%d glError=0x%x eglError=0x%x",
        rs.framePresented ? 1 : 0, rs.presentedFrames, rs.boundsInFrustum ? 1 : 0,
        rs.boundsAllCornersInDepthRange ? 1 : 0, rs.firstOutsideCorner, rs.outsideCorners,
        rs.firstOutsideViewX, rs.firstOutsideViewY, rs.firstOutsideViewZ,
        rs.minViewDepth, rs.maxViewDepth, rs.nearPlane, rs.farPlane,
        rs.readbackValid ? 1 : 0, rs.readbackNonBlackPixels,
        rs.readbackWidth, rs.readbackHeight, rs.glError, rs.eglError);
    return env->NewStringUTF((session->verificationReport + details).c_str());
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_davemega_hub_avatarforge_GeneratedAvatarRuntimeTest_nativeGetReadbackPixels(
    JNIEnv* env, jobject, jlong handle) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer) return nullptr;
    const std::vector<uint8_t> pixels = session->renderer->readbackPixels();
    if (pixels.empty() || pixels.size() > static_cast<size_t>(std::numeric_limits<jsize>::max())) return nullptr;
    jbyteArray result = env->NewByteArray(static_cast<jsize>(pixels.size()));
    if (result) env->SetByteArrayRegion(result, 0, static_cast<jsize>(pixels.size()),
                                        reinterpret_cast<const jbyte*>(pixels.data()));
    return result;
}

extern "C" JNIEXPORT void JNICALL
Java_com_davemega_hub_avatarforge_GeneratedAvatarRuntimeTest_nativeDestroyGenerated(
    JNIEnv*, jobject, jlong handle) {
    delete reinterpret_cast<NativeAvatarSession*>(handle);
}
/* Fault injection for the instrumented test of the exception barrier. Real C++ exceptions are
   thrown inside the same jniBarrier that the renderer entry points use: kind 1 is a
   std::runtime_error, 2 a std::bad_alloc, 3 a non-standard exception, anything else returns 7. */
extern "C" JNIEXPORT jint JNICALL
Java_com_davemega_hub_avatarforge_GeneratedAvatarRuntimeTest_nativeBarrierSelfTest(
    JNIEnv* env, jobject, jint kind) {
    return jniBarrier<jint>(env, "Barrier self-test", -1, [&]() -> jint {
        if (kind == 1) throw std::runtime_error("injected std::runtime_error");
        if (kind == 2) throw std::bad_alloc();
        if (kind == 3) throw 42;
        return 7;
    });
}

extern "C" JNIEXPORT void JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeResize(
    JNIEnv* env, jobject, jlong handle, jint width, jint height) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer || width <= 0 || height <= 0) return;
    jniBarrier<int>(env, "AvatarForge renderer resize", 0, [&]() -> int {
        session->width = width;
        session->height = height;
        session->renderer->resize(width, height);
        return 0;
    });
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeRender(
    JNIEnv* env, jobject, jlong handle, jfloat deltaSeconds) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer) return JNI_FALSE;
    return jniBarrier<jboolean>(env, "AvatarForge frame", JNI_FALSE, [&]() -> jboolean {
        if (session->cameraGliding) {
            session->cameraGliding = af::stepCameraGlide(&session->camera, session->targetCamera, deltaSeconds);
            session->renderer->setCamera(session->camera);
        }
        if (!session->userFaceOverride && session->engine &&
            (session->isHumanKit || session->renderer->supportsFaceAnimation())) {
            const float relYaw = session->allForeignSubmeshes
                ? af::wrapAngleDeltaDeg(session->camera.yawDeg, session->initialCamera.yawDeg)
                : af::wrapAngleDeltaDeg(session->initialCamera.yawDeg, session->camera.yawDeg);
            std::array<float, 52> weights{};
            if (session->microLife.step(deltaSeconds, relYaw, session->camera.pitchDeg, &weights)) {
                if (session->isHumanKit) {
                    if (af_engine_apply_blendshapes(session->engine, weights.data(), 52) == AF_OK) {
                        session->renderer->invalidateMesh();
                    }
                } else {
                    session->renderer->setFaceWeights(weights.data(), 52);
                }
            }
        }
        if (session->framesRequested++ == 0) {
            const SteadyClock::time_point firstStart = SteadyClock::now();
            session->renderer->renderFrame(deltaSeconds);
            session->firstFrameMicros = microsBetween(firstStart, SteadyClock::now());
        } else {
            session->renderer->renderFrame(deltaSeconds);
        }
        return session->renderer->stats().framePresented ? JNI_TRUE : JNI_FALSE;
    });
}

/*
 * Measured renderer metrics for the diagnostics panel and the persisted report. The element order
 * is a contract with AvatarForgeSurfaceView.Metrics; element 0 is the layout version and the
 * Kotlin side refuses any other version or length instead of guessing. Durations are microseconds
 * (-1 = not measured), byte counts are the sizes requested from the driver, and nothing here is
 * derived from the caller's frame delta.
 */
extern "C" JNIEXPORT jlongArray JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeGetMetrics(
    JNIEnv* env, jobject, jlong handle) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer || !session->engine) return nullptr;
    const af::RendererStats stats = session->renderer->stats();
    const auto micros = [](float milliseconds) { return static_cast<jlong>(std::llround(static_cast<double>(milliseconds) * 1000.0)); };
    const jlong values[32] = {
        1,                                                        /*  0 layout version            */
        static_cast<jlong>(session->importMicros),                /*  1                           */
        static_cast<jlong>(session->poseMicros),                  /*  2                           */
        static_cast<jlong>(session->rendererInitMicros),          /*  3                           */
        static_cast<jlong>(session->createMicros),                /*  4                           */
        static_cast<jlong>(session->firstFrameMicros),            /*  5                           */
        micros(stats.lastCpuMs),                                  /*  6                           */
        micros(stats.lastSwapMs),                                 /*  7                           */
        micros(stats.presentIntervalMs),                          /*  8                           */
        static_cast<jlong>(stats.vertices),                       /*  9 uploaded vertices         */
        static_cast<jlong>(stats.triangles),                      /* 10 triangles drawn this frame */
        static_cast<jlong>(stats.drawCalls),                      /* 11                           */
        static_cast<jlong>(stats.textureBytes),                   /* 12                           */
        static_cast<jlong>(stats.geometryBytes),                  /* 13                           */
        static_cast<jlong>(stats.renderTargetBytes),              /* 14                           */
        static_cast<jlong>(stats.msaaSamples),                    /* 15                           */
        static_cast<jlong>(stats.shadowMapSize),                  /* 16                           */
        static_cast<jlong>(stats.bloomLevels),                    /* 17                           */
        static_cast<jlong>(stats.qualityLevel),                   /* 18                           */
        static_cast<jlong>(stats.glErrorFrames),                  /* 19                           */
        static_cast<jlong>(stats.lastGlError),                    /* 20                           */
        static_cast<jlong>(stats.eglErrorFrames),                 /* 21                           */
        static_cast<jlong>(stats.failedDrawCalls),                /* 22                           */
        static_cast<jlong>(std::llround(static_cast<double>(session->camera.yawDeg) * 1000.0)),    /* 23 */
        static_cast<jlong>(std::llround(static_cast<double>(session->camera.pitchDeg) * 1000.0)),  /* 24 */
        static_cast<jlong>(std::llround(static_cast<double>(session->camera.distance) * 1.0e6)),   /* 25 */
        static_cast<jlong>(af_engine_vertex_count(session->engine)),                               /* 26 */
        static_cast<jlong>(af_engine_index_count(session->engine) / 3),                            /* 27 */
        static_cast<jlong>(af_engine_submesh_count(session->engine)),                              /* 28 */
        static_cast<jlong>(af_engine_joint_count(session->engine)),                                /* 29 */
        static_cast<jlong>(gSessionsCreated.load(std::memory_order_relaxed)),                      /* 30 */
        static_cast<jlong>(gSessionsDestroyed.load(std::memory_order_relaxed))                     /* 31 */
    };
    jlongArray result = env->NewLongArray(32);
    if (result) env->SetLongArrayRegion(result, 0, 32, values);
    return result;
}

/*
 * One non-mutating morph probe, distinct from channel inventory. Wire order:
 * {layout version, AF result, channel index, tested vertices, affected vertices,
 *  max displacement in model units, RMS displacement in model units}.
 */
extern "C" JNIEXPORT jdoubleArray JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeGetMorphResponse(
    JNIEnv* env, jobject, jlong handle) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->engine || session->isLiveRig) return nullptr;

    char names[52][64] = {};
    int32_t channel = -1;
    if (af_engine_blendshape_names(names, 52) == 52) {
        for (int32_t index = 0; index < 52; ++index) {
            if (std::strcmp(names[index], "jawOpen") == 0) {
                channel = index;
                break;
            }
        }
    }
    af_morph_response response{};
    int32_t resultCode = channel >= 0
        ? af_engine_measure_face_morph_response(session->engine, channel, &response)
        : static_cast<int32_t>(AF_ERR_UNSUPPORTED);
    if (channel < 0) channel = -1;
    const jdouble values[7] = {
        1.0,
        static_cast<jdouble>(resultCode),
        static_cast<jdouble>(channel),
        static_cast<jdouble>(response.vertices_tested),
        static_cast<jdouble>(response.vertices_affected),
        static_cast<jdouble>(response.max_displacement),
        static_cast<jdouble>(response.rms_displacement)
    };
    jdoubleArray result = env->NewDoubleArray(7);
    if (result) env->SetDoubleArrayRegion(result, 0, 7, values);
    return result;
}

/* Process-wide {created, destroyed} native session counters; valid with no live session. */
extern "C" JNIEXPORT jlongArray JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeRendererRuntime_nativeSessionCounters(JNIEnv* env, jobject) {
    const jlong values[2] = {
        static_cast<jlong>(gSessionsCreated.load(std::memory_order_relaxed)),
        static_cast<jlong>(gSessionsDestroyed.load(std::memory_order_relaxed))
    };
    jlongArray result = env->NewLongArray(2);
    if (result) env->SetLongArrayRegion(result, 0, 2, values);
    return result;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeGetInfo(
    JNIEnv* env, jobject, jlong handle) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer) return env->NewStringUTF("invalid|no renderer session");
    const af::RendererInfo info = session->renderer->info();
    const std::string value = info.backend + "|" + info.apiVersion + "|" + info.deviceName;
    return env->NewStringUTF(value.c_str());
}

extern "C" JNIEXPORT jintArray JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeGetStats(
    JNIEnv* env, jobject, jlong handle) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer) return nullptr;
    const af::RendererStats stats = session->renderer->stats();
    const jint values[9] = {
        static_cast<jint>(stats.frames),
        static_cast<jint>(stats.drawCalls),
        static_cast<jint>(stats.triangles),
        stats.framePresented ? 1 : 0,
        static_cast<jint>(stats.presentedFrames),
        stats.boundsInFrustum ? 1 : 0,
        static_cast<jint>(stats.outsideCorners),
        static_cast<jint>(stats.glError),
        static_cast<jint>(stats.eglError)
    };
    jintArray result = env->NewIntArray(9);
    if (result) env->SetIntArrayRegion(result, 0, 9, values);
    return result;
}

extern "C" JNIEXPORT void JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeOrbitCamera(
    JNIEnv*, jobject, jlong handle, jfloat deltaYawDeg, jfloat deltaPitchDeg, jfloat zoomScale) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer) return;
    session->cameraGliding = false;
    if (std::isfinite(deltaYawDeg)) {
        session->camera.yawDeg = std::fmod(session->camera.yawDeg + deltaYawDeg + 360.0f, 360.0f);
    }
    if (std::isfinite(deltaPitchDeg)) {
        session->camera.pitchDeg = std::max(-85.0f, std::min(85.0f, session->camera.pitchDeg + deltaPitchDeg));
    }
    if (std::isfinite(zoomScale) && zoomScale > 0.0f) {
        session->camera.distance = std::max(session->minDistance,
                                            std::min(session->maxDistance, session->camera.distance * zoomScale));
    }
    session->targetCamera = session->camera;
    session->renderer->setCamera(session->camera);
}

extern "C" JNIEXPORT void JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativePanCamera(
    JNIEnv*, jobject, jlong handle, jfloat deltaRightFrac, jfloat deltaUpFrac) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer) return;
    if (!std::isfinite(deltaRightFrac) || !std::isfinite(deltaUpFrac)) return;
    session->cameraGliding = false;
    const float spanY = std::max(0.10f, session->boundsMax[1] - session->boundsMin[1]);
    const float spanX = std::max(0.10f, session->boundsMax[0] - session->boundsMin[0]);
    const float spanZ = std::max(0.10f, session->boundsMax[2] - session->boundsMin[2]);
    const float scale = std::max(0.08f, session->camera.distance * 0.65f);
    const float yawRad = session->camera.yawDeg * 0.017453292519943295f;
    /* Camera looks from (sin(yaw), 0, cos(yaw)) toward target; screen-right is (cos(yaw), 0, -sin(yaw)). */
    const float rx = std::cos(yawRad);
    const float rz = -std::sin(yawRad);
    session->camera.targetX += rx * deltaRightFrac * scale;
    session->camera.targetZ += rz * deltaRightFrac * scale;
    session->camera.targetY += deltaUpFrac * scale;
    const float cx = 0.5f * (session->boundsMin[0] + session->boundsMax[0]);
    const float cz = 0.5f * (session->boundsMin[2] + session->boundsMax[2]);
    session->camera.targetX = std::max(cx - spanX * 1.2f, std::min(cx + spanX * 1.2f, session->camera.targetX));
    session->camera.targetZ = std::max(cz - spanZ * 1.2f, std::min(cz + spanZ * 1.2f, session->camera.targetZ));
    session->camera.targetY = std::max(session->boundsMin[1] - spanY * 0.15f,
                                       std::min(session->boundsMax[1] + spanY * 0.15f, session->camera.targetY));
    session->targetCamera = session->camera;
    session->renderer->setCamera(session->camera);
}

extern "C" JNIEXPORT void JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeResetCamera(
    JNIEnv*, jobject, jlong handle) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer) return;
    session->targetCamera = session->initialCamera;
    session->cameraGliding = true;
}

namespace {
/* Prefer the actual head-weighted bind vertices (AFHKIT01 has sparse morphs, not analytic face
   kernels). Recognise only explicit head/jaw/eye joints; never guess a head from body height. */
bool fitSessionHeadReview(NativeAvatarSession* session, float yawOffset, af::CameraState* camera) {
    if (!session->engine) return false;
    const int joints = af_engine_joint_count(session->engine);
    std::vector<uint8_t> headJoints(static_cast<size_t>(std::max(0, joints)), 0);
    for (int index = 0; index < joints; ++index) {
        af_joint_info joint{};
        if (af_engine_joint_info(session->engine, index, &joint) != AF_OK) continue;
        std::string name(joint.name);
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        const size_t separator = name.find_last_of(":|");
        if (separator != std::string::npos) name = name.substr(separator + 1);
        headJoints[static_cast<size_t>(index)] = name == "head" || name == "jaw" ||
            name == "lefteye" || name == "righteye" || name == "eye.l" || name == "eye.r";
    }
    float minimum[3] = {INFINITY, INFINITY, INFINITY};
    float maximum[3] = {-INFINITY, -INFINITY, -INFINITY};
    int selected = 0;
    const af_vertex* vertices = af_engine_vertices_rest(session->engine);
    const int count = af_engine_vertex_count(session->engine);
    if (vertices) for (int index = 0; index < count; ++index) {
        const af_vertex& vertex = vertices[index];
        float influence = 0.0f;
        for (int slot = 0; slot < 4; ++slot) {
            if (vertex.joints[slot] < headJoints.size() && headJoints[vertex.joints[slot]]) {
                influence += vertex.weights[slot];
            }
        }
        if (influence < 0.5f || !std::isfinite(vertex.pos[0]) ||
            !std::isfinite(vertex.pos[1]) || !std::isfinite(vertex.pos[2])) continue;
        ++selected;
        for (int axis = 0; axis < 3; ++axis) {
            minimum[axis] = std::min(minimum[axis], vertex.pos[axis]);
            maximum[axis] = std::max(maximum[axis], vertex.pos[axis]);
        }
    }
    if (selected < 3) {
        if (af_engine_face_kernel_count(session->engine) <= 0) {
            // An unrigged head can still be reviewed. Without head metadata, frame the entire
            // asset rather than guessing where a face lies in an arbitrary imported model.
            return af::fitPortraitReview(session->boundsMin, session->boundsMax,
                session->width, session->height, session->initialCamera.yawDeg, yawOffset, camera);
        }
        const float none[1] = {};
        float block[28] = {};
        af_engine_pack_face_block(session->engine, none, 1, block, 1);
        const float halfWidth = (block[4] - block[0]) * 0.5f;
        minimum[0] = block[0]; maximum[0] = block[4];
        minimum[1] = block[1]; maximum[1] = block[5];
        // The analytic face box is a depth half-space, not physical head depth.
        minimum[2] = session->initialCamera.targetZ - halfWidth;
        maximum[2] = session->initialCamera.targetZ + halfWidth;
    }
    return af::fitPortraitReview(minimum, maximum, session->width, session->height,
                                 session->initialCamera.yawDeg, yawOffset, camera);
}
} // namespace

extern "C" JNIEXPORT void JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeSetCameraPreset(
    JNIEnv* env, jobject, jlong handle, jint presetId) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer) return;
    af::CameraState cam = session->initialCamera;
    const float baseYaw = session->initialCamera.yawDeg;
    const float dy = std::max(0.05f, session->boundsMax[1] - session->boundsMin[1]);
    const float dz = std::max(0.05f, session->boundsMax[2] - session->boundsMin[2]);
    switch (presetId) {
        case 7: // Head review: front, three-quarter, profile; same lens/scale for comparison.
        case 8:
        case 9: {
            jniBarrier<int>(env, "Head review framing", 0, [&]() -> int {
                const float offset = presetId == 8 ? -35.0f : (presetId == 9 ? 90.0f : 0.0f);
                if (fitSessionHeadReview(session, offset, &cam)) {
                    // Do not apply body-derived distance clamps to a head review camera.
                    session->targetCamera = cam;
                    session->cameraGliding = true;
                }
                return 0;
            });
            return; // Unsupported head bounds leave the current view intact.
        }
        case 1: { // Portrait / Face close-up (frames dual-mesh eyes, 3D brows/lashes, hair cards)
            cam.targetY = session->boundsMin[1] + dy * 0.875f;
            cam.yawDeg = std::fmod(baseYaw - 12.0f + 360.0f, 360.0f);
            cam.pitchDeg = 2.0f;
            cam.fovDeg = 26.0f;
            cam.distance = std::max(session->minDistance, std::max(dy * 0.36f, dz * 1.45f));
            break;
        }
        case 2: { // 3/4 Hero
            cam.yawDeg = std::fmod(baseYaw - 34.0f + 360.0f, 360.0f);
            cam.pitchDeg = 6.0f;
            cam.distance = std::max(session->minDistance, session->initialCamera.distance * 0.88f);
            break;
        }
        case 3: { // Side Profile
            cam.yawDeg = std::fmod(baseYaw + 90.0f, 360.0f);
            cam.pitchDeg = 3.0f;
            cam.distance = std::max(session->minDistance, session->initialCamera.distance * 0.92f);
            break;
        }
        case 4: { // Back View
            cam.yawDeg = std::fmod(baseYaw + 180.0f, 360.0f);
            cam.pitchDeg = 4.0f;
            cam.distance = std::max(session->minDistance, session->initialCamera.distance * 0.96f);
            break;
        }
        case 5: { // Bust / Upper Portrait (showcases sculpted clavicles, neck, shoulders & face)
            cam.targetY = session->boundsMin[1] + dy * 0.80f;
            cam.yawDeg = std::fmod(baseYaw - 18.0f + 360.0f, 360.0f);
            cam.pitchDeg = 3.5f;
            cam.fovDeg = 26.0f;
            cam.distance = std::max(session->minDistance, std::max(dy * 0.56f, dz * 1.85f));
            break;
        }
        case 6: { // Eyes Macro (ultra close-up on corneal catchlights, refractive iris, 3D lashes & Cupid's bow)
            cam.targetY = session->boundsMin[1] + dy * 0.895f;
            cam.yawDeg = std::fmod(baseYaw - 6.0f + 360.0f, 360.0f);
            cam.pitchDeg = 1.0f;
            cam.fovDeg = 22.0f;
            cam.distance = std::max(session->minDistance, std::max(dy * 0.24f, dz * 1.05f));
            break;
        }
        default: // 0 = Full Body
            break;
    }
    cam.distance = std::max(session->minDistance, std::min(session->maxDistance, cam.distance));
    session->targetCamera = cam;
    session->cameraGliding = true;
}

namespace {
void applyStudioLighting(NativeAvatarSession* session) {
    if (!session || !session->renderer) return;
    af::RendererOptions opt = session->baseOptions;
    const float baseAz = session->baseOptions.sunAzimuthDeg;
    switch (session->activeLightingPreset) {
        case 1: { // Golden Hour
            opt.sunAzimuthDeg = baseAz + 32.0f;
            opt.sunElevationDeg = 12.0f;
            opt.sunIntensity = 1.85f;
            opt.turbidity = 4.2f;
            opt.environmentIntensity = 0.72f;
            opt.exposure = 0.88f;
            opt.enableBloom = true;
            break;
        }
        case 2: { // Dramatic Rim
            opt.sunAzimuthDeg = baseAz + 138.0f;
            opt.sunElevationDeg = 22.0f;
            opt.sunIntensity = 2.10f;
            opt.turbidity = 2.2f;
            opt.environmentIntensity = 0.36f;
            opt.exposure = 0.78f;
            opt.enableBloom = true;
            break;
        }
        case 3: { // Soft Overcast
            opt.sunAzimuthDeg = baseAz;
            opt.sunElevationDeg = 62.0f;
            opt.sunIntensity = 0.78f;
            opt.turbidity = 5.2f;
            opt.environmentIntensity = 1.15f;
            opt.exposure = 0.86f;
            opt.enableBloom = false;
            break;
        }
        case 4: { // Rembrandt Portrait (classic 45° chiaroscuro key lighting sculpting cheek triangle)
            opt.sunAzimuthDeg = baseAz + 48.0f;
            opt.sunElevationDeg = 38.0f;
            opt.sunIntensity = 1.75f;
            opt.turbidity = 2.8f;
            opt.environmentIntensity = 0.44f;
            opt.exposure = 0.86f;
            opt.enableBloom = true;
            break;
        }
        case 5: { // Noir Rim (moody high-contrast silhouette rim & specular highlight showcase)
            opt.sunAzimuthDeg = baseAz + 158.0f;
            opt.sunElevationDeg = 16.0f;
            opt.sunIntensity = 2.35f;
            opt.turbidity = 2.0f;
            opt.environmentIntensity = 0.24f;
            opt.exposure = 0.76f;
            opt.enableBloom = true;
            break;
        }
        case 6: { // Cyber Neon (sculpted portrait key + vivid specular bloom for dyed hair & cyberware)
            opt.sunAzimuthDeg = baseAz + 64.0f;
            opt.sunElevationDeg = 28.0f;
            opt.sunIntensity = 2.05f;
            opt.turbidity = 2.1f;
            opt.environmentIntensity = 0.36f;
            opt.exposure = 0.84f;
            opt.enableBloom = true;
            break;
        }
        default: // 0 = Studio
            break;
    }
    opt.sunAzimuthDeg = std::fmod(opt.sunAzimuthDeg + session->lightRotationOffsetDeg + 720.0f, 360.0f);
    session->renderer->setOptions(opt);
}
}

extern "C" JNIEXPORT void JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeSetLightingPreset(
    JNIEnv*, jobject, jlong handle, jint presetId) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer) return;
    session->activeLightingPreset = presetId;
    applyStudioLighting(session);
}

extern "C" JNIEXPORT void JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeSetLightRotation(
    JNIEnv*, jobject, jlong handle, jfloat offsetDeg) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer || !std::isfinite(offsetDeg)) return;
    session->lightRotationOffsetDeg = std::fmod(offsetDeg + 720.0f, 360.0f);
    applyStudioLighting(session);
}

extern "C" JNIEXPORT void JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeSetLiveMicroLife(
    JNIEnv*, jobject, jlong handle, jboolean enabled) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session) return;
    session->microLife.enabled = (enabled == JNI_TRUE);
    session->microLife.hasAppliedOnce = false;
}

extern "C" JNIEXPORT void JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeSetInspectionModes(
    JNIEnv*, jobject, jlong handle, jboolean showSkeleton, jboolean flatShading) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer) return;
    session->renderer->setSkeletonVisible(showSkeleton == JNI_TRUE);
    session->renderer->setFlatShading(flatShading == JNI_TRUE);
}

extern "C" JNIEXPORT jintArray JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeGetCapabilities(
    JNIEnv* env, jobject, jlong handle) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    jint values[3] = {0, 0, 0};
    if (session && session->engine) {
        values[0] = static_cast<jint>(af_engine_joint_count(session->engine));
        af_stats stats{};
        if (af_engine_stats(session->engine, &stats) == AF_OK) {
            values[1] = static_cast<jint>(stats.blendshape_count);
        }
        values[2] = session->isLiveRig ? 1 : 0;
    }
    jintArray out = env->NewIntArray(3);
    if (out) env->SetIntArrayRegion(out, 0, 3, values);
    return out;
}

extern "C" JNIEXPORT void JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeSetAnimationClip(
    JNIEnv*, jobject, jlong handle, jint clipId, jfloat speed, jboolean loop) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer || !session->engine) return;
    if (af_engine_joint_count(session->engine) <= 0) return;
    const int32_t safeClip = std::clamp<int32_t>(clipId, AF_CLIP_REST, AF_CLIP_COUNT - 1);
    const float safeSpeed = std::isfinite(speed) ? std::clamp(speed, 0.1f, 3.0f) : 1.0f;
    session->renderer->setClip(safeClip, safeSpeed, loop == JNI_TRUE);
}

extern "C" JNIEXPORT void JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeApplyExpression(
    JNIEnv*, jobject, jlong handle, jint expressionId) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer || !session->engine) return;
    if (af_engine_joint_count(session->engine) <= 0) return;
    session->microLife.setExpressionPreset(expressionId);
    if (!session->isLiveRig) {
        if (af_engine_apply_blendshapes(session->engine, session->microLife.targetExpression.data(), 52) == AF_OK) {
            session->renderer->invalidateMesh();
        }
    }
}

extern "C" JNIEXPORT jfloatArray JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativePickRegion(
    JNIEnv* env, jobject, jlong handle, jfloat normX, jfloat normY) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    jfloat result[2] = {-1.0f, 0.0f};
    if (session && session->renderer && session->engine && session->width > 0 && session->height > 0 &&
        std::isfinite(normX) && std::isfinite(normY)) {
        const af::CameraState& cam = session->camera;
        const float aspect = static_cast<float>(session->width) / static_cast<float>(session->height);
        const float yaw = cam.yawDeg * 3.14159265358979323846f / 180.0f;
        const float pitch = cam.pitchDeg * 3.14159265358979323846f / 180.0f;
        const float dist = cam.distance < 0.3f ? 0.3f : cam.distance;
        const af::Vec3 target{cam.targetX, cam.targetY, cam.targetZ};
        const af::Vec3 eye{
            cam.targetX + dist * std::cos(pitch) * std::sin(yaw),
            cam.targetY + dist * std::sin(pitch),
            cam.targetZ + dist * std::cos(pitch) * std::cos(yaw)
        };
        const af::Vec3 forward = af::vnormalize(af::vsub(target, eye));
        const af::Vec3 worldUp{0.0f, 1.0f, 0.0f};
        af::Vec3 right = af::vcross(forward, worldUp);
        if (af::vdot(right, right) < 1e-10f) right = af::Vec3{1.0f, 0.0f, 0.0f};
        else right = af::vnormalize(right);
        const af::Vec3 camUp = af::vcross(right, forward);
        const float safeFov = std::isfinite(cam.fovDeg) ? std::clamp(cam.fovDeg, 10.0f, 120.0f) : 32.0f;
        const float tanHalfV = std::tan(safeFov * 3.14159265358979323846f / 360.0f);
        const float ndcX = std::clamp(normX, 0.0f, 1.0f) * 2.0f - 1.0f;
        const float ndcY = 1.0f - std::clamp(normY, 0.0f, 1.0f) * 2.0f;
        const af::Vec3 rayDir = af::vnormalize(
            af::vadd(af::vadd(forward, af::vscale(right, ndcX * aspect * tanHalfV)),
                     af::vscale(camUp, ndcY * tanHalfV)));

        const float origArr[3] = {eye.x, eye.y, eye.z};
        const float dirArr[3] = {rayDir.x, rayDir.y, rayDir.z};
        float hitDist = 0.0f;
        const int32_t hitRegion = af::pickRegion(session->engine, origArr, dirArr, &hitDist, nullptr);
        if (hitRegion >= 0 && hitRegion == session->highlightedRegion) {
            session->highlightedRegion = -1;
            hitDist = 0.0f;
        } else {
            session->highlightedRegion = hitRegion;
        }
        session->renderer->setHighlightRegion(session->highlightedRegion);
        result[0] = static_cast<jfloat>(session->highlightedRegion);
        result[1] = session->highlightedRegion >= 0 ? hitDist : 0.0f;
    }
    jfloatArray out = env->NewFloatArray(2);
    if (out) env->SetFloatArrayRegion(out, 0, 2, result);
    return out;
}

extern "C" JNIEXPORT void JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeClearHighlight(
    JNIEnv*, jobject, jlong handle) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer) return;
    session->highlightedRegion = -1;
    session->renderer->setHighlightRegion(-1);
}

extern "C" JNIEXPORT void JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeWaitIdle(
    JNIEnv*, jobject, jlong handle) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (session && session->renderer) session->renderer->waitIdle();
}

/*
 * Frames the face (focus 1) or the whole model again (focus 0). The face is where the face rig
 * says it is, so this answers false for a model without one. The view direction is set to the
 * front; the user can orbit and zoom from there as before.
 */
extern "C" JNIEXPORT jboolean JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeFocusCamera(
    JNIEnv*, jobject, jlong handle, jint focus) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer) return JNI_FALSE;
    if (focus != 1) {
        session->camera = session->initialCamera;
        session->targetCamera = session->initialCamera;
        session->cameraGliding = false;
        session->renderer->setCamera(session->camera);
        return JNI_TRUE;
    }
    if (!session->engine || af_engine_face_kernel_count(session->engine) <= 0) return JNI_FALSE;
    const float none[1] = {0.0f};
    float block[12 + 16] = {0};
    af_engine_pack_face_block(session->engine, none, 1, block, 1);
    /* The box spans the head from side to side and from under the chin to over the crown. In
       depth it is the whole half-space in front of the head, so depth says nothing: the orbit
       target keeps the depth of the model's centre. */
    const float width = block[4] - block[0], height = block[5] - block[1];
    if (!(width > 0.0f && height > 0.0f) || session->width <= 0 || session->height <= 0) return JNI_FALSE;
    af::CameraState camera = session->initialCamera;
    camera.targetX = 0.5f * (block[0] + block[4]);
    camera.targetY = 0.5f * (block[1] + block[5]);
    camera.pitchDeg = 2.0f;
    const float aspect = static_cast<float>(session->width) / static_cast<float>(session->height);
    const float tanHalfV = std::max(0.01f, std::tan(camera.fovDeg * 3.14159265358979323846f / 360.0f));
    const float tanHalfH = std::max(0.01f, tanHalfV * aspect);
    /* Head and shoulders: the face box takes a little over half of the smaller screen dimension. */
    const float fit = std::max(0.5f * height / tanHalfV, 0.5f * width / tanHalfH) * 1.7f;
    camera.distance = std::max(session->minDistance, std::min(session->maxDistance, fit));
    session->targetCamera = camera;
    session->cameraGliding = true;
    session->camera = camera;
    session->cameraGliding = false;
    session->renderer->setCamera(session->camera);
    return JNI_TRUE;
}

/*
 * Built-in animation of the model in this session. The list is what the engine can play on the
 * skeleton it holds (af_engine_animation_*): every clip of an avatar this engine generated or
 * exported, nothing for a file whose skeleton it did not adopt. It is empty too when the backend
 * cannot skin on the GPU, because the alternative - re-posing and re-uploading every vertex each
 * frame - is not usable on a million-triangle avatar. All of these run on the render thread.
 */
extern "C" JNIEXPORT jobjectArray JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeGetAnimations(
    JNIEnv* env, jobject, jlong handle) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    jclass stringClass = env->FindClass("java/lang/String");
    if (!stringClass) return nullptr;
    int count = 0;
    if (session && session->engine && session->renderer &&
        session->renderer->supportsSkinnedPlayback() &&
        af_engine_skin_joint_count(session->engine) > 0) {
        count = std::max(0, af_engine_animation_count(session->engine));
    }
    jobjectArray result = env->NewObjectArray(count, stringClass, nullptr);
    if (!result) return nullptr;
    for (int i = 0; i < count; ++i) {
        char name[96] = {0};
        if (af_engine_animation_name(session->engine, i, name, static_cast<int32_t>(sizeof(name))) <= 0) {
            std::snprintf(name, sizeof(name), "animation %d", i + 1);
        }
        const float duration = af_engine_animation_duration(session->engine, i);
        const std::string entry = std::string(name) + "|" + std::to_string(std::isfinite(duration) ? duration : 0.0f);
        jstring text = env->NewStringUTF(entry.c_str());
        if (!text) return result;
        env->SetObjectArrayElement(result, i, text);
        env->DeleteLocalRef(text);
    }
    return result;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeSetAnimation(
    JNIEnv* env, jobject, jlong handle, jint animation, jfloat speed, jboolean loop) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer) return JNI_FALSE;
    return jniBarrier<jboolean>(env, "AvatarForge animation", JNI_FALSE, [&]() -> jboolean {
        return session->renderer->setAnimation(static_cast<int>(animation), speed, loop == JNI_TRUE)
            ? JNI_TRUE : JNI_FALSE;
    });
}

extern "C" JNIEXPORT void JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeSetAnimationPlayback(
    JNIEnv*, jobject, jlong handle, jfloat speed, jboolean loop, jboolean paused) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer) return;
    session->renderer->setAnimationPlayback(speed, loop == JNI_TRUE, paused == JNI_TRUE);
}

extern "C" JNIEXPORT void JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeSeekAnimation(
    JNIEnv*, jobject, jlong handle, jfloat seconds) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer) return;
    session->renderer->seekAnimation(seconds);
}

extern "C" JNIEXPORT jfloat JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeGetAnimationTime(
    JNIEnv*, jobject, jlong handle) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer) return 0.0f;
    return session->renderer->animationTime();
}

/*
 * What the list of nativeGetAnimations cannot say, five ints per animation in the same order:
 * looping (the last pose is the first again), source (0 built in, 1 retargeted from a file),
 * moves_root, travels (the source walked away and the drift was taken out), frames.
 */
extern "C" JNIEXPORT jintArray JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeGetAnimationInfo(
    JNIEnv* env, jobject, jlong handle) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    int count = 0;
    if (session && session->engine && session->renderer &&
        session->renderer->supportsSkinnedPlayback() &&
        af_engine_skin_joint_count(session->engine) > 0) {
        count = std::max(0, af_engine_animation_count(session->engine));
    }
    std::vector<jint> values(static_cast<size_t>(count) * 5, 0);
    for (int i = 0; i < count; ++i) {
        af_animation_info info;
        if (af_engine_animation_info(session->engine, i, &info) != AF_OK) continue;
        jint* out = &values[static_cast<size_t>(i) * 5];
        out[0] = info.looping;
        out[1] = info.source;
        out[2] = info.moves_root;
        out[3] = info.travels;
        out[4] = info.frames;
    }
    jintArray result = env->NewIntArray(static_cast<jsize>(values.size()));
    if (result && !values.empty()) env->SetIntArrayRegion(result, 0, static_cast<jsize>(values.size()), values.data());
    return result;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeCrossFadeAnimation(
    JNIEnv* env, jobject, jlong handle, jint animation, jfloat fadeSeconds, jfloat speed, jboolean loop) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer) return JNI_FALSE;
    return jniBarrier<jboolean>(env, "AvatarForge animation crossfade", JNI_FALSE, [&]() -> jboolean {
        return session->renderer->crossFadeToAnimation(static_cast<int>(animation), fadeSeconds, speed, loop == JNI_TRUE)
            ? JNI_TRUE : JNI_FALSE;
    });
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeSetAnimationOverlay(
    JNIEnv* env, jobject, jlong handle, jint animation, jint mask, jfloat weight, jfloat speed, jboolean loop,
    jfloat fadeSeconds) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer) return JNI_FALSE;
    return jniBarrier<jboolean>(env, "AvatarForge animation overlay", JNI_FALSE, [&]() -> jboolean {
        return session->renderer->setAnimationOverlay(static_cast<int>(animation), static_cast<int>(mask), weight, speed,
                                                      loop == JNI_TRUE, fadeSeconds)
            ? JNI_TRUE : JNI_FALSE;
    });
}

/*
 * Playback as the renderer has it, 18 floats: animation, time, duration, speed, loop, paused,
 * finished, loops, fading, fadingFrom, fadeProgress, transitions, overlayAnimation, overlayMask,
 * overlayWeight, overlayTime, layers of the last frame, face kernels of the last frame.
 */
extern "C" JNIEXPORT jfloatArray JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeGetAnimationState(
    JNIEnv* env, jobject, jlong handle) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    jfloat values[18] = {-1.0f, 0, 0, 1.0f, 1.0f, 0, 0, 0, 0, -1.0f, 1.0f, 0, -1.0f, 0, 0, 0, 0, 0};
    if (session && session->renderer) {
        const af::AnimationPlaybackState state = session->renderer->animationState();
        values[0] = static_cast<jfloat>(state.animation);
        values[1] = state.time;
        values[2] = state.duration;
        values[3] = state.speed;
        values[4] = state.loop ? 1.0f : 0.0f;
        values[5] = state.paused ? 1.0f : 0.0f;
        values[6] = state.finished ? 1.0f : 0.0f;
        values[7] = static_cast<jfloat>(state.loops);
        values[8] = state.fading ? 1.0f : 0.0f;
        values[9] = static_cast<jfloat>(state.fadingFrom);
        values[10] = state.fadeProgress;
        values[11] = static_cast<jfloat>(state.transitions);
        values[12] = static_cast<jfloat>(state.overlayAnimation);
        values[13] = static_cast<jfloat>(state.overlayMask);
        values[14] = state.overlayWeight;
        values[15] = state.overlayTime;
        values[16] = static_cast<jfloat>(state.layers);
        values[17] = static_cast<jfloat>(session->renderer->faceKernelsActive());
    }
    jfloatArray result = env->NewFloatArray(18);
    if (result) env->SetFloatArrayRegion(result, 0, 18, values);
    return result;
}

/*
 * The face. nativeGetFaceChannels: the names of the 52 channels, or nothing when this model's
 * face cannot be animated (a file from elsewhere, an avatar exported before the face rig was
 * written into the file, or a backend without the face block).
 */
extern "C" JNIEXPORT jobjectArray JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeGetFaceChannels(
    JNIEnv* env, jobject, jlong handle) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    jclass stringClass = env->FindClass("java/lang/String");
    if (!stringClass) return nullptr;
    char names[64][64];
    int count = 0;
    if (session && session->engine && session->renderer &&
        (session->isHumanKit || session->renderer->supportsFaceAnimation())) {
        count = std::max(0, std::min(64, af_engine_blendshape_names(names, 64)));
    }
    jobjectArray result = env->NewObjectArray(count, stringClass, nullptr);
    if (!result) return nullptr;
    for (int i = 0; i < count; ++i) {
        names[i][63] = 0;
        jstring text = env->NewStringUTF(names[i]);
        if (!text) return result;
        env->SetObjectArrayElement(result, i, text);
        env->DeleteLocalRef(text);
    }
    return result;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeSetFaceWeights(
    JNIEnv* env, jobject, jlong handle, jfloatArray weights) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->engine || !session->renderer) return JNI_FALSE;

    if (session->isHumanKit) {
        jfloat values[52] = {0};
        const jsize count = weights ? std::min<jsize>(52, env->GetArrayLength(weights)) : 52;
        if (weights && count > 0) env->GetFloatArrayRegion(weights, 0, count, values);
        if (env->ExceptionCheck()) return JNI_FALSE;
        return jniBarrier<jboolean>(env, weights ? "AFHKIT01 face morph weights" : "AFHKIT01 face morph reset",
                                    JNI_FALSE, [&]() -> jboolean {
            const int32_t rc = af_engine_apply_blendshapes(session->engine, values, static_cast<int32_t>(count));
            if (rc != AF_OK) return JNI_FALSE;
            session->userFaceOverride = (weights != nullptr);
            session->renderer->invalidateMesh();
            return JNI_TRUE;
        });
    }

    if (!weights) {
        session->userFaceOverride = false;
        jfloat zeros[52] = {0};
        return jniBarrier<jboolean>(env, "AvatarForge face weights reset", JNI_FALSE, [&]() -> jboolean {
            return session->renderer->setFaceWeights(zeros, 52) ? JNI_TRUE : JNI_FALSE;
        });
    }
    jfloat values[64] = {0};
    const jsize count = std::min<jsize>(64, env->GetArrayLength(weights));
    if (count > 0) env->GetFloatArrayRegion(weights, 0, count, values);
    if (env->ExceptionCheck()) return JNI_FALSE;
    session->userFaceOverride = true;
    return jniBarrier<jboolean>(env, "AvatarForge face weights", JNI_FALSE, [&]() -> jboolean {
        return session->renderer->setFaceWeights(values, static_cast<int>(count)) ? JNI_TRUE : JNI_FALSE;
    });
}

/*
 * Adds the animations of another humanoid GLB to the model of this session, retargeted onto its
 * skeleton (af_engine_import_motions). Runs on the render thread, between frames: the engine
 * belongs to it. The answer is one line,
 *   rc|source joints|recognised|mapped|animations in the file|added|compatible|message
 * and the caller reads the animation list again when rc is 0.
 */
extern "C" JNIEXPORT jstring JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeImportMotions(
    JNIEnv* env, jobject, jlong handle, jstring path) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    af_motion_import_report report;
    std::memset(&report, 0, sizeof(report));
    int32_t rc = AF_ERR_INVALID_ARG;
    if (!session || !session->engine || !session->renderer || !path) {
        std::snprintf(report.message, sizeof(report.message), "The renderer is not running.");
    } else if (!session->renderer->supportsSkinnedPlayback()) {
        std::snprintf(report.message, sizeof(report.message), "This device's renderer cannot play skeletal animation.");
        rc = AF_ERR_UNSUPPORTED;
    } else {
        const char* chars = env->GetStringUTFChars(path, nullptr);
        if (chars) {
            rc = jniBarrier<int32_t>(env, "AvatarForge motion import", static_cast<int32_t>(AF_ERR_INTERNAL), [&]() -> int32_t {
                const int32_t importRc = af_engine_import_motions(session->engine, chars, &report);
                if (importRc == AF_OK && report.animations_added > 0 && !session->sourceGlbPath.empty()) {
                    const std::string tmpPath = session->sourceGlbPath + ".motions.part";
                    if (af_engine_export_glb(session->engine, tmpPath.c_str()) == AF_OK) {
                        if (std::rename(tmpPath.c_str(), session->sourceGlbPath.c_str()) != 0) {
                            std::remove(tmpPath.c_str());
                        }
                    } else {
                        std::remove(tmpPath.c_str());
                    }
                }
                return importRc;
            });
            env->ReleaseStringUTFChars(path, chars);
        } else {
            std::snprintf(report.message, sizeof(report.message), "The file path could not be read.");
        }
    }
    if (env->ExceptionCheck()) return nullptr;
    report.message[sizeof(report.message) - 1] = 0;
    /* The separator must not occur in the message, and NewStringUTF wants plain ASCII or valid
       modified UTF-8: file names from elsewhere are not to be trusted with either. */
    for (char* c = report.message; *c; ++c) {
        if (*c == '|' || static_cast<unsigned char>(*c) < 0x20 || static_cast<unsigned char>(*c) >= 0x7f) *c = '?';
    }
    const std::string line = std::to_string(rc) + "|" + std::to_string(report.source_joints) + "|" +
        std::to_string(report.recognised_joints) + "|" + std::to_string(report.mapped_joints) + "|" +
        std::to_string(report.animations_in_file) + "|" + std::to_string(report.animations_added) + "|" +
        std::to_string(report.compatible) + "|" + report.message;
    return env->NewStringUTF(line.c_str());
}

extern "C" JNIEXPORT jobjectArray JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeGetJointNames(
    JNIEnv* env, jobject, jlong handle) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    jclass stringClass = env->FindClass("java/lang/String");
    if (!stringClass) return nullptr;
    int count = 0;
    if (session && session->engine && session->renderer && session->renderer->supportsSkinnedPlayback()) {
        count = std::max(0, std::min(128, static_cast<int>(af_engine_joint_count(session->engine))));
    }
    jobjectArray result = env->NewObjectArray(count, stringClass, nullptr);
    if (!result) return nullptr;
    for (int i = 0; i < count; ++i) {
        af_joint_info info{};
        if (af_engine_joint_info(session->engine, i, &info) != AF_OK) {
            info.name[0] = '\0';
        }
        info.name[sizeof(info.name) - 1] = '\0';
        jstring text = env->NewStringUTF(info.name);
        if (!text) return result;
        env->SetObjectArrayElement(result, i, text);
        env->DeleteLocalRef(text);
    }
    return result;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeSetPoseOverride(
    JNIEnv* env, jobject, jlong handle, jfloatArray eulerDeg, jfloatArray hipsOffset, jfloatArray ikChains) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer) return JNI_FALSE;

    std::vector<jfloat> eulerBuf;
    int jointCount = 0;
    if (eulerDeg) {
        const jsize len = env->GetArrayLength(eulerDeg);
        if (len >= 3) {
            const jsize clamped = std::min<jsize>(128 * 3, (len / 3) * 3);
            eulerBuf.resize(static_cast<size_t>(clamped));
            env->GetFloatArrayRegion(eulerDeg, 0, clamped, eulerBuf.data());
            if (env->ExceptionCheck()) return JNI_FALSE;
            jointCount = static_cast<int>(clamped / 3);
        }
    }

    jfloat hipsBuf[3] = {0.0f, 0.0f, 0.0f};
    bool hasHips = false;
    if (hipsOffset && env->GetArrayLength(hipsOffset) >= 3) {
        env->GetFloatArrayRegion(hipsOffset, 0, 3, hipsBuf);
        if (env->ExceptionCheck()) return JNI_FALSE;
        hasHips = (std::fabs(hipsBuf[0]) > 1e-5f || std::fabs(hipsBuf[1]) > 1e-5f || std::fabs(hipsBuf[2]) > 1e-5f);
    }

    jfloat ikBuf[20] = {};
    bool hasIk = false;
    if (ikChains && env->GetArrayLength(ikChains) >= 20) {
        env->GetFloatArrayRegion(ikChains, 0, 20, ikBuf);
        if (env->ExceptionCheck()) return JNI_FALSE;
        for (int c = 0; c < 4; ++c) {
            if (ikBuf[c * 5] > 0.0005f) { hasIk = true; break; }
        }
    }

    return jniBarrier<jboolean>(env, "AvatarForge pose override", JNI_FALSE, [&]() -> jboolean {
        return session->renderer->setPoseOverride(
            jointCount > 0 ? eulerBuf.data() : nullptr,
            jointCount,
            hasHips ? hipsBuf : nullptr,
            hasIk ? ikBuf : nullptr
        ) ? JNI_TRUE : JNI_FALSE;
    });
}

extern "C" JNIEXPORT jintArray JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeCaptureOffscreenFrame(
    JNIEnv* env, jobject, jlong handle, jint width, jint height, jboolean transparentCutout, jfloat deltaSeconds) {
    auto* session = reinterpret_cast<NativeAvatarSession*>(handle);
    if (!session || !session->renderer || width <= 0 || height <= 0) return nullptr;

    const int targetW = std::max(64, std::min(2048, static_cast<int>(width)));
    const int targetH = std::max(64, std::min(2048, static_cast<int>(height)));
    std::vector<uint8_t> rgba;
    const jboolean ok = jniBarrier<jboolean>(env, "AvatarForge offscreen capture", JNI_FALSE, [&]() -> jboolean {
        if (session->cameraGliding) {
            session->camera = session->targetCamera;
            session->cameraGliding = false;
            session->renderer->setCamera(session->camera);
        }
        if (deltaSeconds > 0.0f && !session->userFaceOverride && session->engine &&
            (session->isHumanKit || session->renderer->supportsFaceAnimation())) {
            const float relYaw = session->allForeignSubmeshes
                ? af::wrapAngleDeltaDeg(session->camera.yawDeg, session->initialCamera.yawDeg)
                : af::wrapAngleDeltaDeg(session->initialCamera.yawDeg, session->camera.yawDeg);
            std::array<float, 52> weights{};
            if (session->microLife.step(deltaSeconds, relYaw, session->camera.pitchDeg, &weights)) {
                if (session->isHumanKit) {
                    if (af_engine_apply_blendshapes(session->engine, weights.data(), 52) == AF_OK) {
                        session->renderer->invalidateMesh();
                    }
                } else {
                    session->renderer->setFaceWeights(weights.data(), 52);
                }
            }
        }
        return session->renderer->captureOffscreenRgba(
            targetW, targetH, transparentCutout == JNI_TRUE, std::max(0.0f, deltaSeconds), &rgba
        ) ? JNI_TRUE : JNI_FALSE;
    });
    if (ok != JNI_TRUE) return nullptr;

    const size_t pixelCount = static_cast<size_t>(targetW) * static_cast<size_t>(targetH);
    if (rgba.size() != pixelCount * 4u) return nullptr;

    std::vector<jint> argb(pixelCount);
    for (size_t i = 0; i < pixelCount; ++i) {
        const uint32_t r = rgba[i * 4u + 0];
        const uint32_t g = rgba[i * 4u + 1];
        const uint32_t b = rgba[i * 4u + 2];
        const uint32_t a = rgba[i * 4u + 3];
        argb[i] = static_cast<jint>((a << 24u) | (r << 16u) | (g << 8u) | b);
    }
    jintArray out = env->NewIntArray(static_cast<jsize>(pixelCount));
    if (out) env->SetIntArrayRegion(out, 0, static_cast<jsize>(pixelCount), argb.data());
    return out;
}

extern "C" JNIEXPORT void JNICALL
Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_nativeDestroy(
    JNIEnv*, jobject, jlong handle) {
    delete reinterpret_cast<NativeAvatarSession*>(handle);
}

