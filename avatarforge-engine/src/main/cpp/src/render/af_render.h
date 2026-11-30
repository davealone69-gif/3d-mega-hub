/*
 * ============================================================================================
 *  AvatarForge :: af_render.h  --  custom real-time renderer (Vulkan primary, GLES 3.1 fallback)
 * ============================================================================================
 *
 *  This renderer is written from scratch against the Khronos APIs. There is no game engine, no
 *  scene-graph library, no third-party renderer and no shader pack: every pipeline, every
 *  descriptor, every render target and every line of GLSL in this directory is part of the
 *  AvatarForge source tree.
 *
 *  Architecture
 *  ------------
 *      Renderer (abstract)                 af_render.h      <- this file; the app/JNI talks to this
 *        ├── VulkanRenderer                af_vk.cpp        <- VK 1.0/1.1 core, no extensions required
 *        └── GlRenderer                    af_gl.cpp        <- EGL + OpenGL ES 3.1
 *
 *      create() probes Vulkan first (on Android: VK_KHR_android_surface via ANativeWindow); if the
 *      device exposes no usable Vulkan device, it falls back to GLES 3.1. If neither initialises,
 *      create() returns nullptr with an explanation - the app then reports "no GPU backend"
 *      instead of pretending to render. There is no software rasteriser fake.
 *
 *  Lighting model (identical in both backends - same GLSL, two syntax targets)
 *  ---------------------------------------------------
 *      * direct   : one directional sun, GGX specular, Smith visibility, 5-tap PCF shadow map
 *      * ambient  : analytic sky model (see af_environment.h) projected to 9 SH coefficients on
 *                   the CPU, giving true directional diffuse irradiance, not a constant ambient
 *      * specular IBL : 16-sample GGX importance sampling of the same analytic sky plus the
 *                   Karis analytic DFG approximation - no prefiltered cubemap, no LUT texture
 *      * skin     : sub-surface scattering - wrapped diffuse + thickness-driven translucency
 *                   (red-biased, from the baked subsurface map) + fresnel-weighted single scatter
 *      * eyes     : cornea at IOR 1.376 with real refraction of the view ray into the globe,
 *                   iris sampled where the refracted ray lands, limbal darkening, wet specular
 *      * hair     : Kajiya-Kay style anisotropic specular along the tangent with a shifted
 *                   secondary lobe, energy-conserving against the diffuse term
 *      * cloth    : sheen lobe (Charlie distribution) plus the standard PBR lobes
 *      * metal    : full metallic path (no diffuse, tinted F0) for armour and equipment
 *      * post     : threshold + 4-level dual-filter bloom, ACES filmic tonemap, vignette,
 *                   ordered dither to kill banding, sRGB encode
 *
 *  Coordinate frame and units are the engine's: +Y up, -Z forward, metres, and the model already
 *  sits on y = 0, so the renderer never moves the mesh.
 */
#ifndef AF_RENDER_H
#define AF_RENDER_H

#include <cstdint>
#include <string>
#include <vector>

#include "../../include/afcore.h"
#include "../af_anim_player.h"

/* ANativeWindow is opaque to us; forward declaration keeps this header usable in host builds. */
struct ANativeWindow;

namespace af {

/* ------------------------------------------------------------------ configuration --------- */

/* Quality presets the UI and the SDK both use. `AUTO` measures the device: it starts from the
   middle preset and steps *down* at runtime if the smoothed frame time exceeds the 30 FPS
   budget (thermal/battery awareness - see Renderer::renderFrame()). */
enum class QualityPreset { AUTO = 0, LOW = 1, MEDIUM = 2, HIGH = 3 };

struct RendererOptions {
    QualityPreset quality      = QualityPreset::AUTO;
    bool  preferVulkan         = true;   /* false forces the GLES path (settings toggle)      */
    bool  enableShadows        = true;
    bool  enableBloom          = false;
    bool  enableSss            = true;   /* sub-surface scattering on skin/lips                */
    int   msaaSamples          = 4;      /* 1/2/4/8 accepted; backend clamps to what it supports */
    int   shadowMapSize        = 2048;   /* square; 1024/2048/4096                             */
    int   bloomLevels          = 4;

    /* Environment. Defaults are a clear late-afternoon studio exterior - the look the reference
       renders in docs/ were made with. All parameters are live-editable from the viewer. */
    float sunAzimuthDeg        = 42.0f;
    float sunElevationDeg      = 38.0f;
    float sunIntensity         = 1.5f;   /* irradiance multiplier, pre-tonemap HDR             */
    float turbidity            = 2.6f;   /* atmospheric turbidity, 1.8..6.0                    */
    float groundAlbedo         = 0.28f;
    float exposure             = 0.65f;
    float environmentIntensity = 0.65f;
    float shadowSoftness       = 1.0f;   /* PCF radius in texels                               */
    bool  groundPlane          = true;   /* draws the contact-shadow plane under the figure    */
    bool  verifyFramePixels    = false;  /* diagnostic readback; enabled only by runtime tests */
    bool  debugMagenta         = false;  /* synthetic unlit magenta pass; opt-in test only     */
};

struct CameraState {
    float yawDeg    = 180.0f;   /* orbit around +Y; 180 looks at the model's front (-Z)       */
    float pitchDeg  = 4.0f;     /* + looks down                                               */
    float distance  = 3.0f;     /* metres from the orbit target                               */
    float targetX   = 0.0f;     /* imported model bounds centre                               */
    float targetY   = 0.95f;    /* orbit target height                                         */
    float targetZ   = 0.0f;     /* imported model bounds centre                               */
    float fovDeg    = 32.0f;    /* vertical field of view                                     */
    float rollDeg   = 0.0f;
};

/* Per-frame statistics the UI shows and the diagnostics report persists.
 *
 * Every timing below is MEASURED with std::chrono::steady_clock inside renderFrame(). None of
 * them is derived from the caller-supplied deltaSeconds (which the app clamps for animation and
 * therefore cannot describe a slow frame). A value of 0 means "not measured yet", never "fast".
 * The GLES backend fills all of them; the Vulkan backend (not selected by the app) only fills the
 * legacy frameMs/fps pair from deltaSeconds and leaves the measured fields at 0. */
struct RendererStats {
    float frameMs        = 0.0f;   /* GLES: smoothed wall time between successful presents (EMA,
                                      seeded with the first measured interval; 0 until two frames
                                      have been presented)                                     */
    float cpuMs          = 0.0f;   /* GLES: smoothed lastCpuMs (EMA seeded with the first sample) */
    float fps            = 0.0f;   /* 1000 / frameMs, 0 while frameMs is unmeasured            */
    float lastCpuMs      = 0.0f;   /* this frame: renderFrame() entry -> just before the swap   */
    float lastSwapMs     = 0.0f;   /* this frame: time spent inside eglSwapBuffers()            */
    float lastFrameMs    = 0.0f;   /* this frame: lastCpuMs + lastSwapMs                        */
    float presentIntervalMs = 0.0f;/* wall time between the two most recent successful presents */
    int   drawCalls      = 0;
    int   triangles      = 0;
    int   vertices       = 0;
    int   shadowMapSize  = 0;
    int   msaaSamples    = 1;
    int   bloomLevels    = 0;
    /* GPU memory figures are the byte sizes this renderer REQUESTED from the driver (format x
       dimensions x samples, including mip chains). A driver may pad, compress or defer them, so
       they are an accounting of requests, not a measurement of physical GPU memory. */
    uint64_t textureBytes = 0;       /* avatar material atlas textures, full mip chains          */
    uint64_t geometryBytes = 0;      /* vertex + index + LOD index buffer capacities             */
    uint64_t renderTargetBytes = 0;  /* HDR, MSAA colour/depth, shadow map and bloom chain        */
    /* Error accounting for the production path. glError below is only populated by the
       verifyFramePixels readback path; these counters are maintained on every frame. */
    int   glErrorFrames  = 0;      /* frames in which glGetError() returned at least one error  */
    int   lastGlError    = 0;      /* most recent non-zero GL error code, 0 if none ever        */
    int   eglErrorFrames = 0;      /* frames whose eglSwapBuffers() failed                      */
    int   failedDrawCalls = 0;     /* avatar draws skipped or failed because of a GL error      */
    int   qualityLevel   = 2;      /* effective QualityPreset after automatic stepping        */
    int   frames         = 0;
    bool  framePresented = false; /* true only after a successful EGL swap / backend present */
    bool  boundsInFrustum = false;
    bool  boundsAllCornersInDepthRange = false;
    int   firstOutsideCorner = -1, outsideCorners = 0, presentedFrames = 0;
    float minViewDepth = 0.0f, maxViewDepth = 0.0f, nearPlane = 0.0f, farPlane = 0.0f;
    float firstOutsideViewX = 0.0f, firstOutsideViewY = 0.0f, firstOutsideViewZ = 0.0f;
    bool  readbackValid = false;
    int   readbackNonBlackPixels = 0, readbackWidth = 0, readbackHeight = 0;
    int   glError = 0, eglError = 0;
};

struct RendererInfo {
    std::string backend;      /* "vulkan" | "gles31"                                     */
    std::string deviceName;   /* e.g. "Adreno (TM) 650"                                  */
    std::string apiVersion;   /* e.g. "Vulkan 1.1.0" / "OpenGL ES 3.2"                   */
    std::string driver;       /* driver version string, shown in the health screen       */
    bool supportsShadows = false;
    bool supportsMsaa    = false;
    bool supportsFloatHdr = false;
    bool supportsAnisotropy = false;
};

/* ------------------------------------------------------------------ the renderer ---------- */
/*
 *  Ownership: one Renderer per surface. All methods must be called from the thread that created
 *  it (the app runs a dedicated render thread that owns the ANativeWindow). attachEngine() does
 *  not copy the mesh; the renderer reads the engine's buffers directly and uploads them to GPU
 *  memory when invalidateMesh() says the geometry/pose changed.
 */
class Renderer {
public:
    /* Creates a backend for `window`. On failure returns nullptr and fills *error with a
       human-readable reason (shown verbatim by AvatarEngine.health()). */
    static Renderer* create(ANativeWindow* window, const RendererOptions& options, std::string* error);

    virtual ~Renderer() {}

    /* Surface size in pixels. Safe to call every frame with the current size; the backend
       recreates swapchain/framebuffers only when the size actually changed. */
    virtual bool resize(int width, int height) = 0;

    /* Points the renderer at an engine handle. The handle stays owned by the caller and must
       outlive the renderer. Passing nullptr detaches (renders an empty stage). */
    virtual void attachEngine(af_engine* engine) = 0;

    /* Marks the vertex buffer stale: call after apply_pose / apply_clip / apply_blendshapes,
       after any stage that rebuilds geometry, or after a texture re-bake. */
    virtual void invalidateMesh() = 0;

    virtual void setCamera(const CameraState& camera) = 0;
    virtual void setOptions(const RendererOptions& options) = 0;
    virtual RendererOptions options() const = 0;

    /* Renders one frame and presents it. `deltaSeconds` drives the automatic quality
       controller and any time-based effects (the environment sun has no animation, so the
       figure itself is animated by the engine's clips, not by the renderer). */
    virtual void renderFrame(float deltaSeconds) = 0;

    /* Viewer overlays. Both are real draws in the same pass:
         skeleton  - line list of the 71 joints with a per-bone-class colour ramp
         flat      - facet shading (derivative normals) for inspection of the extracted mesh */
    virtual void setSkeletonVisible(bool visible) = 0;
    virtual void setFlatShading(bool flat) = 0;

    /* Highlights one af_region (or -1 for none) by tinting its submesh. Used by the region
       inspector: the UI taps the surface, does a CPU ray cast, and asks for the region name. */
    virtual void setHighlightRegion(int region) = 0;

    /* Plays one of the kernel's 15 authored clips. The renderer owns the playback clock: every
       frame it advances the phase, calls af_engine_apply_clip() and re-uploads the deformed
       vertex stream, so a clip plays at the display rate with no per-frame work on the UI thread
       and no Kotlin/native round trip. `clip` is an af_clip id; AF_CLIP_REST or -1 stops playback
       and returns the figure to the bind pose. */
    virtual void setClip(int clip, float speed, bool loop) = 0;
    virtual int   currentClip() const = 0;
    virtual float clipTime() const = 0;

    /* GPU-skinned playback of the animations the attached model carries (af_engine_animation_*).
       The bind-pose vertices stay on the GPU; each frame the renderer evaluates one skin matrix
       per joint (af_engine_evaluate_animation) and the vertex shader blends with them, so playing
       an animation uploads a few kilobytes per frame instead of the whole vertex buffer, which is
       what setClip() does and what makes it unusable on a million-triangle avatar.
       `animation` indexes af_engine_animation_name(); -1 returns the figure to its bind pose.
       A backend without it keeps these defaults and reports no support. */
    virtual bool  supportsSkinnedPlayback() const { return false; }
    virtual bool  setAnimation(int animation, float speed, bool loop) {
        (void)animation; (void)speed; (void)loop;
        return false;
    }
    virtual void  setAnimationPlayback(float speed, bool loop, bool paused) { (void)speed; (void)loop; (void)paused; }
    virtual void  seekAnimation(float seconds) { (void)seconds; }
    virtual int   currentAnimation() const { return -1; }
    virtual float animationTime() const { return 0.0f; }

    /* Blending, on the same skinned path (af_anim_player.h holds the clocks and the rules).
       crossFadeToAnimation: `animation` starts and fades in over `fadeSeconds` on top of whatever
       plays, the rest pose included; -1 fades back to the rest pose.
       setAnimationOverlay: a second animation on the joints of `mask` (an af_joint_mask), over
       the base one - a wave over a walk. One that does not loop leaves by itself at its end;
       -1 fades the present overlay out.
       Both return false when the backend cannot skin or the index is not an animation. */
    virtual bool  crossFadeToAnimation(int animation, float fadeSeconds, float speed, bool loop) {
        (void)animation; (void)fadeSeconds; (void)speed; (void)loop;
        return false;
    }
    virtual bool  setAnimationOverlay(int animation, int mask, float weight, float speed, bool loop, float fadeSeconds) {
        (void)animation; (void)mask; (void)weight; (void)speed; (void)loop; (void)fadeSeconds;
        return false;
    }
    virtual AnimationPlaybackState animationState() const { return AnimationPlaybackState{}; }

    /* Face animation: weights for the 52 ARKit channels, in af_engine_blendshape_names order.
       The renderer keeps them until they are set again, packs the kernels that have an effect
       (af_engine_pack_face) and its vertex shader displaces the face before skinning; nothing is
       uploaded per vertex. False when the model has no face rig or the backend has no support.
       faceKernelsActive: how many kernels the last frame evaluated. */
    virtual bool  supportsFaceAnimation() const { return false; }
    virtual bool  setFaceWeights(const float* weights, int count) {
        (void)weights; (void)count;
        return false;
    }
    virtual int   faceKernelsActive() const { return 0; }

    /* Interactive Pose Mode & 2-bone analytic limb IK over the GPU skinning block.
       Passing nullptr/0 clears all pose overrides and hands control back to AnimationPlayer. */
    virtual bool  setPoseOverride(const float* eulerDeg3PerJoint, int jointCount,
                                  const float* hipsOffset3, const float* ikChains20) {
        (void)eulerDeg3PerJoint; (void)jointCount; (void)hipsOffset3; (void)ikChains20;
        return false;
    }

    /* Renders a deterministic offscreen RGBA8 frame at `(width, height)` (with optional alpha=0
       silhouette cutout when `transparentCutout` is true) and writes top-down RGBA8 bytes into
       `outRgbaTopDown`. Window targets automatically restore on the next `renderFrame()`. */
    virtual bool  captureOffscreenRgba(int width, int height, bool transparentCutout,
                                       float deltaSeconds, std::vector<uint8_t>* outRgbaTopDown) {
        (void)width; (void)height; (void)transparentCutout; (void)deltaSeconds; (void)outRgbaTopDown;
        return false;
    }

    /* Waits for the GPU to idle. Needed before the engine frees or rebuilds buffers that the
       renderer may still be reading (e.g. before af_engine_destroy or a geometry rebuild). */
    virtual void waitIdle() = 0;

    virtual RendererStats stats() const = 0;
    /* GLES verification pixels are RGBA8 from the presented default framebuffer. Backends that
       do not expose CPU readback return an empty vector without changing their render contract. */
    virtual std::vector<uint8_t> readbackPixels() const { return {}; }
    virtual RendererInfo info() const = 0;
};

/* ------------------------------------------------------------------ CPU-side picking ------ */
/*
 *  Ray/avatar intersection used by "tap the model to inspect a region". Brute force over the
 *  engine's index buffer with a slab test and a back-face-culled Möller-Trumbore; ~0.4 M
 *  triangles is a few milliseconds on a mid-range phone, and it runs on the UI thread only in
 *  response to a tap, so no acceleration structure is warranted.
 *
 *  `rayOrigin` / `rayDir` are in world space (the same space as af_engine_vertices()) and the
 *  ray direction must be normalised. Returns the af_region hit, or -1. `outDistance` and
 *  `outPoint` (3 floats) may be null.
 */
int pickRegion(const af_engine* engine, const float rayOrigin[3], const float rayDir[3],
               float* outDistance, float* outPoint);

} /* namespace af */

#endif /* AF_RENDER_H */

