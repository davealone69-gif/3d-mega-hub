/*
 * ============================================================================================
 *  AvatarForge :: af_gl.cpp  --  the fallback renderer: EGL + OpenGL ES 3.1
 * ============================================================================================
 *
 *  Same shading model, same shader source, same frame structure as the Vulkan backend - this file
 *  is the other half of "runs on any Android device the app installs on":
 *
 *      EGL window surface -> MSAA HDR framebuffer -> resolve to HDR texture
 *                         -> bloom chain (down + additive up)
 *                         -> composite (exposure, ACES, vignette, dither, sRGB) -> window
 *      plus a depth-only shadow pass with a comparison-sampler map, exactly as in af_vk.cpp.
 *
 *  Differences from the Vulkan path, all of them API-mandated and commented where they matter:
 *      * objects are bound to the context instead of recorded into command buffers
 *      * multisampling is a framebuffer property here, so the HDR attachment is a multisampled
 *        renderbuffer that is blitted into a texture (GLES has no resolve-at-end-of-pass)
 *      * the Y direction is not flipped: GL's clip space already matches the shader's expectation
 *        (AF_CLIP_Y is +1 in the ES dialect), and the depth range is [-1,1] rather than [0,1]
 *      * glGenerateMipmap is used instead of a blit chain
 *
 *  The backend refuses to start below OpenGL ES 3.1 rather than silently degrading: the app's
 *  contract says the renderer needs a 3.1-class GPU, and pretending otherwise would ship a
 *  different (worse) image than the one the user was promised.
 */
#include "af_render.h"
#include "af_render_common.h"
#include "af_environment.h"
#include "af_shaders.h"
#include "../af_scene_bridge.h"
#include "af_avatar_lod.h"
#include "af_lod_select.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>            /* EGL_OPENGL_ES3_BIT_KHR */
#include <GLES3/gl31.h>
#ifdef __ANDROID__
#include <android/native_window.h>
#include <android/log.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace af {
namespace {

#ifdef __ANDROID__
#define AF_GL_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "AvatarForge", __VA_ARGS__)
#define AF_GL_LOGW(...) __android_log_print(ANDROID_LOG_WARN, "AvatarForge", __VA_ARGS__)
#define AF_GL_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "AvatarForge", __VA_ARGS__)
#else
#define AF_GL_LOGI(...) do { std::fprintf(stderr, "[AvatarForge INFO] " __VA_ARGS__); std::fprintf(stderr, "\n"); } while (0)
#define AF_GL_LOGW(...) do { std::fprintf(stderr, "[AvatarForge WARN] " __VA_ARGS__); std::fprintf(stderr, "\n"); } while (0)
#define AF_GL_LOGE(...) do { std::fprintf(stderr, "[AvatarForge ERROR] " __VA_ARGS__); std::fprintf(stderr, "\n"); } while (0)
#endif

/* Extension lookup by exact name. OpenGL ES 3.x keeps glGetString(GL_EXTENSIONS) and adds the
   indexed glGetStringi form; the indexed form is used because it compares whole names instead of
   searching one long string for a substring. */
bool hasGlExtension(const char* requested) {
    if (!requested || !*requested) return false;
    GLint count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    for (GLint i = 0; i < count; ++i) {
        const auto* extension = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, GLuint(i)));
        if (extension && std::strcmp(extension, requested) == 0) return true;
    }
    return false;
}

/* Optional synthetic unlit shader controlled at runtime via RendererOptions::debugMagenta. */
static constexpr const char* kDebugMagentaVertexShader = R"AFGLSL(#version 310 es
precision highp float;
layout(location = 0) in vec3 aPos;
layout(std140) uniform CameraBlock {
    mat4 uViewProj;
};
void main() {
    gl_Position = uViewProj * vec4(aPos, 1.0);
}
)AFGLSL";

static constexpr const char* kDebugMagentaFragmentShader = R"AFGLSL(#version 310 es
precision highp float;
layout(location = 0) out vec4 outColor;
void main() {
    outColor = vec4(1.0, 0.0, 1.0, 1.0);
}
)AFGLSL";

void logVertexAttribute(GLuint index, GLint expectedComponents, size_t expectedOffset) {
    GLint enabled = 0, size = 0, type = 0, normalized = 0, stride = 0, buffer = 0;
    void* pointer = nullptr;
    glGetVertexAttribiv(index, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled);
    glGetVertexAttribiv(index, GL_VERTEX_ATTRIB_ARRAY_SIZE, &size);
    glGetVertexAttribiv(index, GL_VERTEX_ATTRIB_ARRAY_TYPE, &type);
    glGetVertexAttribiv(index, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &normalized);
    glGetVertexAttribiv(index, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &stride);
    glGetVertexAttribiv(index, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &buffer);
    glGetVertexAttribPointerv(index, GL_VERTEX_ATTRIB_ARRAY_POINTER, &pointer);
    AF_GL_LOGI("VAO attr%u enabled=%d size=%d type=0x%x normalized=%d stride=%d buffer=%d offset=%zu expected(size=%d type=GL_FLOAT stride=%zu offset=%zu)",
               index, enabled, size, type, normalized, stride, buffer,
               reinterpret_cast<uintptr_t>(pointer), expectedComponents, sizeof(af_vertex), expectedOffset);
    if (!enabled || size != expectedComponents || type != GL_FLOAT || stride != sizeof(af_vertex) ||
        reinterpret_cast<uintptr_t>(pointer) != expectedOffset || buffer == 0) {
        AF_GL_LOGE("VAO attribute %u does not match af_vertex layout", index);
    }
}

bool compileShader(GLenum type, const char* source, const char* label, GLuint* out, std::string* error) {
    const GLuint shader = glCreateShader(type);
    if (!shader) {
        if (error) *error = std::string("glCreateShader failed for ") + label;
        return false;
    }
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        GLint len = 0;
        glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &len);
        std::string log(size_t(len > 1 ? len : 1), '\0');
        glGetShaderInfoLog(shader, len, nullptr, &log[0]);
        if (error) *error = std::string(label) + ": " + log;
        glDeleteShader(shader);
        return false;
    }
    *out = shader;
    return true;
}

class GlRenderer final : public Renderer {
public:
    bool init(ANativeWindow* window, const RendererOptions& options, std::string* error);
    ~GlRenderer() override;

    bool resize(int width, int height) override;
    void attachEngine(af_engine* engine) override;
    void invalidateMesh() override;
    void setCamera(const CameraState& camera) override { camera_ = camera; }
    void setOptions(const RendererOptions& options) override;
    RendererOptions options() const override { return options_; }
    void renderFrame(float deltaSeconds) override;
    void setSkeletonVisible(bool visible) override { skeletonVisible_ = visible; }
    void setFlatShading(bool flat) override { flatShading_ = flat; }
    void setHighlightRegion(int region) override { highlightRegion_ = region; }
    void setClip(int clip, float speed, bool loop) override;
    int currentClip() const override { return clip_; }
    float clipTime() const override { return clipTime_; }
    bool supportsSkinnedPlayback() const override { return skinBlockReady_ && skinUbo_ != 0; }
    bool setAnimation(int animation, float speed, bool loop) override;
    void setAnimationPlayback(float speed, bool loop, bool paused) override;
    void seekAnimation(float seconds) override;
    int currentAnimation() const override { return player_.state().animation; }
    float animationTime() const override { return player_.state().time; }
    bool crossFadeToAnimation(int animation, float fadeSeconds, float speed, bool loop) override;
    bool setAnimationOverlay(int animation, int mask, float weight, float speed, bool loop, float fadeSeconds) override;
    AnimationPlaybackState animationState() const override { return player_.state(); }
    bool supportsFaceAnimation() const override {
        return faceBlockReady_ && faceUbo_ != 0 && engine_ && af_engine_face_kernel_count(engine_) > 0;
    }
    bool setFaceWeights(const float* weights, int count) override;
    int faceKernelsActive() const override { return faceKernels_; }
    bool setPoseOverride(const float* eulerDeg3PerJoint, int jointCount,
                         const float* hipsOffset3, const float* ikChains20) override;
    bool captureOffscreenRgba(int width, int height, bool transparentCutout,
                              float deltaSeconds, std::vector<uint8_t>* outRgbaTopDown) override;
    void waitIdle() override { glFinish(); }
    RendererStats stats() const override { return stats_; }
    std::vector<uint8_t> readbackPixels() const override { return verificationPixels_; }
    RendererInfo info() const override { return info_; }

private:
    bool createContext(ANativeWindow* window, std::string* error);
    bool createPrograms(std::string* error);
    bool createTargets(std::string* error);
    bool createAtlas(std::string* error);
    void uploadAtlas(std::string* error);
    void ensureGeometryBuffers();
    void rebuildMaterialBlocks();
    void buildSkeletonLines();
    void updateScene(float deltaSeconds);
    void updateSceneGraph();
    void updateAnimation(float deltaSeconds);
    void updateSkinnedAnimation(float deltaSeconds);
    void uploadSkinBlock(bool active);
    bool canPlaySkinned(int animation) const;
    void leaveCpuClip();
    void updateFace();
    void selectFrameLod();
    void drawShadowPass();
    void drawForwardPass();
    void drawBloom();
    void drawComposite();
    void drawCompositeTo(GLuint targetFbo);
    void destroyTargets();
    void destroyAll();
    bool verifyResolvePath();
    bool makeFramebufferWithTexture(GLuint* fbo, GLuint* texture, int w, int h, GLenum internalFormat,
                                    GLenum format, GLenum type, bool depth);

    GLuint linkProgram(const char* vsName, const char* fsName, std::string* error);

    /* ---- EGL / context ---- */
    EGLDisplay display_ = EGL_NO_DISPLAY;
    EGLSurface surface_ = EGL_NO_SURFACE;
    EGLContext context_ = EGL_NO_CONTEXT;
    EGLConfig config_ = nullptr;
    int surfaceWidth_ = 0;
    int surfaceHeight_ = 0;
    uint32_t uboAlignment_ = 256;
    uint32_t cameraStride_ = 1024;
    uint32_t postStride_ = 256;

    /* ---- programs and uniform locations ---- */
    GLuint forwardProgram_ = 0, shadowProgram_ = 0, groundProgram_ = 0, lineProgram_ = 0;
    GLuint debugMagentaProgram_ = 0;
    GLuint bloomDownProgram_ = 0, bloomUpProgram_ = 0, compositeProgram_ = 0;
    GLuint avatarVao_ = 0, groundVao_ = 0, emptyVao_ = 0, lineVao_ = 0;

    /* ---- targets ---- */
    GLuint hdrFbo_ = 0, hdrTexture_ = 0;              /* resolved HDR image           */
    GLuint msaaFbo_ = 0, msaaColorRb_ = 0, msaaDepthRb_ = 0;
    GLuint shadowFbo_ = 0, shadowTexture_ = 0;
    GLuint bloomFbo_[5] = {0, 0, 0, 0, 0};
    GLuint bloomTexture_[5] = {0, 0, 0, 0, 0};
    int bloomWidth_[5] = {0, 0, 0, 0, 0};
    int bloomHeight_[5] = {0, 0, 0, 0, 0};
    int bloomLevels_ = 0;
    GLenum hdrInternalFormat_ = GL_RGBA16F;

    /* ---- buffers ---- */
    GLuint cameraUbo_ = 0, postUbo_ = 0, materialUbo_ = 0;
    GLuint vertexVbo_ = 0, indexIbo_ = 0, lodIndexIbo_ = 0, groundVbo_ = 0, lineVbo_ = 0;
    GLuint atlasTexture_[AF_TEX_COUNT] = {0, 0, 0, 0, 0};
    bool atlasUploaded_ = false;
    GLint64 vertexCapacity_ = 0, indexCapacity_ = 0, materialCapacity_ = 0, lineCapacity_ = 0;

    /* ---- uniform locations ---- */
    struct Uniforms {
        GLint baseColor = -1, normal = -1, metalRough = -1, occlusion = -1, subsurface = -1, shadow = -1;
        GLint source = -1, bloom = -1;
    } uForward_{}, uShadow_{}, uGround_{}, uLine_{}, uPost_{};

    /* ---- state ---- */
    RendererOptions options_{};
    RendererOptions activeTargetOptions_{};  /* last target set that completed successfully */
    RendererInfo info_{};
    RendererStats stats_{};
    std::vector<uint8_t> verificationPixels_;
    af_engine* engine_ = nullptr;
    CameraState camera_{};
    FrameScene scene_{};
    af_scene_bridge* sceneGraph_ = nullptr;
    AvatarLodSet avatarLods_;
    const af_engine* lodEngine_ = nullptr;
    const af_vertex* lodVertices_ = nullptr;
    const uint32_t* lodSourceIndices_ = nullptr;
    const af_submesh* lodSubmeshes_ = nullptr;
    int32_t lodVertexCount_ = -1, lodIndexCount_ = -1, lodSubmeshCount_ = -1;
    bool lodReady_ = false;
    /* Screen-space LOD selection state (af_lod_select.h). lodSelection_ is recomputed every frame
       in drawForwardPass; lastLodLevel_ carries the level drawn last frame so the selection can
       apply hysteresis, and is reset to -1 whenever the topology changes so a stale level cannot
       lower the bar for the first frame of a new mesh. */
    AvatarLodSelection lodSelection_{};
    int lastLodLevel_ = -1;
    bool lodSelectionLogged_ = false;
    int lodSelectionLoggedLevel_ = -1;
    std::vector<af_scene_draw> visibility_;
    bool visibilityReady_ = false;
    EnvironmentParams env_{};
    ShGlobal sh_{};
    bool meshDirty_ = true;
    int highlightRegion_ = -1;
    bool skeletonVisible_ = false;
    bool flatShading_ = false;
    int clip_ = -1;
    float clipSpeed_ = 1.0f;
    bool clipLoop_ = true;
    float clipTime_ = 0.0f;
    /* GPU skinning: one std140 block { mat4 joints[kMaxSkinJoints]; vec4 params; } at binding 3. */
    static constexpr int kMaxSkinJoints = 128;
    static constexpr GLuint kSkinBinding = 3;
    GLuint skinUbo_ = 0;
    bool skinBlockReady_ = false;      /* both avatar programs declare the block                 */
    bool skinActive_ = false;          /* the block currently holds a pose, params.x == 1        */
    bool cpuPosed_ = false;            /* setClip() left the CPU vertex stream away from bind    */
    /* What plays when: the blend stack, the overlay and their clocks (af_anim_player.h). */
    AnimationPlayer player_;
    std::vector<float> skinBlock_;
    bool poseOverrideActive_ = false;
    std::vector<float> poseEulerDeg_;
    int poseJointCount_ = 0;
    float poseHipsOffset_[3] = {0.0f, 0.0f, 0.0f};
    bool poseHasHipsOffset_ = false;
    float poseIkChains_[20] = {};
    bool poseHasIk_ = false;
    bool transparentClear_ = false;
    GLuint captureFbo_ = 0, captureTexture_ = 0;
    int captureWidth_ = 0, captureHeight_ = 0;
    /* Face animation: one std140 block { vec4 boxMin, boxMax, params; vec4 kernels[4 * 64]; } at
       binding 4, filled by af_engine_pack_face. params.x is the number of kernels. The rig has
       54 kernels, so every channel can be on at once and none is left out. */
    static constexpr int kMaxFaceKernels = 64;
    static constexpr int kFaceChannels = 52;
    static constexpr GLuint kFaceBinding = 4;
    GLuint faceUbo_ = 0;
    bool faceBlockReady_ = false;      /* both avatar programs declare the block                 */
    bool faceDirty_ = false;           /* the weights changed since the block was uploaded       */
    int faceKernels_ = 0;
    float faceWeights_[kFaceChannels] = {};
    float faceRage_ = 0.0f;
    std::vector<float> faceBlock_;
    int32_t vertexCount_ = 0;
    int32_t indexCount_ = 0;
    uint32_t materialStride_ = 256;
    int materialCount_ = 0;
    uint32_t lineVertexCount_ = 0;
    int drawCalls_ = 0;
    int triangles_ = 0;
    bool targetsDirty_ = false;
    bool contextLost_ = false;
    bool headlessPbuffer_ = false;
    bool geometryValid_ = false;
    bool vertexDumpLogged_ = false;
    bool cameraDumpLogged_ = false;
    bool drawDumpLogged_ = false;
    float cameraLogAccumulatorSeconds_ = 0.0f;
    GLenum lastDrawError_ = GL_NO_ERROR;

    /* ---- measured diagnostics (see RendererStats) ---- */
    void noteFrameGlError(GLenum error) { if (error != GL_NO_ERROR && frameGlError_ == GL_NO_ERROR) frameGlError_ = error; }
    GLenum frameGlError_ = GL_NO_ERROR;      /* first GL error seen during the current frame   */
    uint64_t lodIndexBytes_ = 0;             /* bytes requested for the LOD index buffer       */
    std::chrono::steady_clock::time_point lastPresentTime_{};
    bool havePresentTime_ = false;
};

/* ============================================================================================
 *  Context
 * ============================================================================================ */
bool GlRenderer::createContext(ANativeWindow* window, std::string* error) {
#ifdef __ANDROID__
    display_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
#else
    headlessPbuffer_ = (window == nullptr);
#ifdef EGL_VERSION_1_5
    if (headlessPbuffer_) {
        display_ = eglGetPlatformDisplay(0x31DD /* EGL_PLATFORM_SURFACELESS_MESA */, nullptr, nullptr);
    }
#endif
    if (display_ == EGL_NO_DISPLAY) {
        display_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    }
#endif
    if (display_ == EGL_NO_DISPLAY) { *error = "eglGetDisplay failed"; return false; }
    if (!eglInitialize(display_, nullptr, nullptr)) {
        /* Android counts eglInitialize/eglTerminate per process. Forget the display so that teardown
         * does not call eglTerminate for an initialisation that never succeeded: that would release
         * a reference owned by another user of the display (the UI toolkit or Filament). */
        display_ = EGL_NO_DISPLAY;
        *error = "eglInitialize failed";
        return false;
    }

    /* Require ES 3.1: ES3_BIT_KHR with a 3.x context, plus a depth buffer for the shadow pass and
       a window surface that EGL itself considers RGB-capable. Multisampling is done with
       renderbuffers (the window surface is only ever blitted to), so no MSAA config is needed. */
    const EGLint surfaceTypeBit = headlessPbuffer_ ? EGL_PBUFFER_BIT : EGL_WINDOW_BIT;
    const EGLint configAttribs[] = {
        EGL_SURFACE_TYPE, surfaceTypeBit,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,   /* ES 3.x renderable */
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
        EGL_DEPTH_SIZE, 24,
        EGL_NONE
    };
    EGLint configCount = 0;
    if (!eglChooseConfig(display_, configAttribs, &config_, 1, &configCount) || configCount == 0) {
        *error = "no EGL config with an ES3 renderable type and a 24-bit depth buffer";
        return false;
    }

    eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint contextAttribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    context_ = eglCreateContext(display_, config_, EGL_NO_CONTEXT, contextAttribs);
    if (context_ == EGL_NO_CONTEXT) { *error = "eglCreateContext(ES3) failed"; return false; }

#ifdef __ANDROID__
    surface_ = eglCreateWindowSurface(display_, config_, window, nullptr);
    if (surface_ == EGL_NO_SURFACE) { *error = "eglCreateWindowSurface failed"; return false; }
#else
    if (headlessPbuffer_) {
        const EGLint pbufAttribs[] = {EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE};
        surface_ = eglCreatePbufferSurface(display_, config_, pbufAttribs);
        if (surface_ == EGL_NO_SURFACE) { *error = "eglCreatePbufferSurface failed"; return false; }
    } else {
        surface_ = eglCreateWindowSurface(display_, config_, reinterpret_cast<EGLNativeWindowType>(window), nullptr);
        if (surface_ == EGL_NO_SURFACE) { *error = "eglCreateWindowSurface failed"; return false; }
    }
#endif

    if (!eglMakeCurrent(display_, surface_, surface_, context_)) {
        *error = "eglMakeCurrent failed";
        return false;
    }
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    eglQuerySurface(display_, surface_, EGL_WIDTH, &surfaceWidth_);
    eglQuerySurface(display_, surface_, EGL_HEIGHT, &surfaceHeight_);

    const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
    const char* rendererName = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    const char* vendor = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
    if (!version) { *error = "glGetString(GL_VERSION) returned null"; return false; }

    int major = 0, minor = 0;
    std::sscanf(version, "OpenGL ES %d.%d", &major, &minor);
    if (major * 10 + minor < 31) {
        *error = std::string("OpenGL ES 3.1 is required, this device reports: ") + version;
        return false;
    }

    GLint align = 256;
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &align);
    uboAlignment_ = uint32_t(align > 0 ? align : 256);
    auto alignUp = [](size_t bytes, uint32_t a) -> uint32_t {
        const uint32_t step = a >= 16u ? a : 16u;
        const uint32_t n = static_cast<uint32_t>(bytes);
        return ((n + step - 1u) / step) * step;
    };
    cameraStride_ = alignUp(sizeof(CameraUbo), uboAlignment_);
    postStride_ = alignUp(sizeof(PostUbo), uboAlignment_);
    materialStride_ = alignUp(sizeof(MaterialUbo), uboAlignment_);

    /* Floating-point colour attachments: ES 3.2 has them in core, ES 3.0/3.1 need the extension. */
    bool floatColour = (major > 3 || (major == 3 && minor >= 2)) ||
                       hasGlExtension("GL_EXT_color_buffer_float");
    const bool anisotropy = hasGlExtension("GL_EXT_texture_filter_anisotropic");
    hdrInternalFormat_ = floatColour ? GL_RGBA16F : GL_RGBA8;

    info_.backend = "gles31";
    info_.deviceName = rendererName ? rendererName : "unknown GPU";
    info_.apiVersion = version;
    info_.driver = vendor ? vendor : "unknown vendor";
    info_.supportsFloatHdr = floatColour;
    info_.supportsMsaa = true;
    info_.supportsShadows = true;
    info_.supportsAnisotropy = anisotropy;
    return true;
}

/* ============================================================================================
 *  Programs
 * ============================================================================================ */
GLuint GlRenderer::linkProgram(const char* vsName, const char* fsName, std::string* error) {
    const AfShaderGl* vs = afShaderGl(vsName, AF_STAGE_VERT);
    const AfShaderGl* fs = afShaderGl(fsName, AF_STAGE_FRAG);
    if (!vs || !fs) {
        *error = std::string("shader source missing for ") + vsName;
        return 0;
    }
    GLuint vsobj = 0, fsobj = 0;
    if (!compileShader(GL_VERTEX_SHADER, vs->source, vsName, &vsobj, error)) return 0;
    if (!compileShader(GL_FRAGMENT_SHADER, fs->source, fsName, &fsobj, error)) {
        glDeleteShader(vsobj);
        return 0;
    }
    const GLuint program = glCreateProgram();
    glAttachShader(program, vsobj);
    glAttachShader(program, fsobj);
    glLinkProgram(program);
    glDeleteShader(vsobj);
    glDeleteShader(fsobj);

    GLint ok = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) {
        GLint len = 0;
        glGetProgramiv(program, GL_INFO_LOG_LENGTH, &len);
        std::string log(size_t(len > 1 ? len : 1), '\0');
        glGetProgramInfoLog(program, len, nullptr, &log[0]);
        *error = std::string("link ") + vsName + "/" + fsName + ": " + log;
        glDeleteProgram(program);
        return 0;
    }
    return program;
}

bool GlRenderer::createPrograms(std::string* error) {
    if (!(forwardProgram_ = linkProgram("forward", "forward", error))) return false;
    if (!(shadowProgram_ = linkProgram("shadow", "shadow", error))) return false;
    if (!(groundProgram_ = linkProgram("ground", "ground", error))) return false;
    if (!(lineProgram_ = linkProgram("line", "line", error))) return false;
    if (!(bloomDownProgram_ = linkProgram("fullscreen", "bloom_down", error))) return false;
    if (!(bloomUpProgram_ = linkProgram("fullscreen", "bloom_up", error))) return false;
    if (!(compositeProgram_ = linkProgram("fullscreen", "composite", error))) return false;

    /* Temporary unlit avatar shader. Position attribute and CameraBlock binding match the PBR path. */
    {
        GLuint vs = 0;
        GLuint fs = 0;
        if (!compileShader(GL_VERTEX_SHADER, kDebugMagentaVertexShader,
                           "debug_magenta_vertex", &vs, error)) return false;
        if (!compileShader(GL_FRAGMENT_SHADER, kDebugMagentaFragmentShader,
                           "debug_magenta_fragment", &fs, error)) {
            glDeleteShader(vs);
            return false;
        }
        debugMagentaProgram_ = glCreateProgram();
        if (!debugMagentaProgram_) {
            glDeleteShader(vs);
            glDeleteShader(fs);
            if (error) *error = "glCreateProgram failed for debug magenta shader";
            return false;
        }
        glAttachShader(debugMagentaProgram_, vs);
        glAttachShader(debugMagentaProgram_, fs);
        glLinkProgram(debugMagentaProgram_);
        glDeleteShader(vs);
        glDeleteShader(fs);

        GLint linked = GL_FALSE;
        glGetProgramiv(debugMagentaProgram_, GL_LINK_STATUS, &linked);
        if (linked != GL_TRUE) {
            GLint logLength = 0;
            glGetProgramiv(debugMagentaProgram_, GL_INFO_LOG_LENGTH, &logLength);
            std::string log(static_cast<size_t>(logLength > 1 ? logLength : 1), '\0');
            glGetProgramInfoLog(debugMagentaProgram_, logLength, nullptr, log.data());
            if (error) *error = "Debug magenta shader link failed: " + log;
            glDeleteProgram(debugMagentaProgram_);
            debugMagentaProgram_ = 0;
            return false;
        }
        const GLuint cameraBlock = glGetUniformBlockIndex(debugMagentaProgram_, "CameraBlock");
        if (cameraBlock == GL_INVALID_INDEX) {
            if (error) *error = "Debug magenta shader has no CameraBlock";
            glDeleteProgram(debugMagentaProgram_);
            debugMagentaProgram_ = 0;
            return false;
        }
        glUniformBlockBinding(debugMagentaProgram_, cameraBlock, 0);
        AF_GL_LOGW("DEBUG_MAGENTA shader linked program=%u CameraBlock=%u",
                   debugMagentaProgram_, cameraBlock);
    }

    /* Uniform blocks are bound by index rather than relying on the layout(binding=) qualifier,
       which ES 3.1 accepts but not every driver implements identically. */
    const GLuint programs[8] = {forwardProgram_, shadowProgram_, groundProgram_, lineProgram_,
                                bloomDownProgram_, bloomUpProgram_, compositeProgram_,
                                debugMagentaProgram_};
    bool hasCameraBlock = false;
    for (GLuint p : programs) {
        const GLuint cameraIndex = glGetUniformBlockIndex(p, "CameraBlock");
        if (cameraIndex != GL_INVALID_INDEX) {
            glUniformBlockBinding(p, cameraIndex, 0);
            hasCameraBlock = true;
        }
        const GLuint materialIndex = glGetUniformBlockIndex(p, "MaterialBlock");
        if (materialIndex != GL_INVALID_INDEX) glUniformBlockBinding(p, materialIndex, 1);
        const GLuint postIndex = glGetUniformBlockIndex(p, "PostBlock");
        if (postIndex != GL_INVALID_INDEX) glUniformBlockBinding(p, postIndex, 2);
    }
    /* The skin block belongs to the two programs that draw the avatar's vertices. Skinned
       playback is offered only when both have it: a figure that moves while its shadow stays in
       the bind pose would be wrong on screen. */
    {
        const GLuint forwardSkin = glGetUniformBlockIndex(forwardProgram_, "AfSkinBlock");
        const GLuint shadowSkin = glGetUniformBlockIndex(shadowProgram_, "AfSkinBlock");
        if (forwardSkin != GL_INVALID_INDEX) glUniformBlockBinding(forwardProgram_, forwardSkin, kSkinBinding);
        if (shadowSkin != GL_INVALID_INDEX) glUniformBlockBinding(shadowProgram_, shadowSkin, kSkinBinding);
        skinBlockReady_ = forwardSkin != GL_INVALID_INDEX && shadowSkin != GL_INVALID_INDEX;
        AF_GL_LOGI("GPU skinning block: forward=%d shadow=%d ready=%d",
                   forwardSkin != GL_INVALID_INDEX ? 1 : 0, shadowSkin != GL_INVALID_INDEX ? 1 : 0,
                   skinBlockReady_ ? 1 : 0);
    }
    /* The face block, in the same two programs and for the same reason: a mouth that opens while
       its shadow stays shut would put the moved lip in the shadow of where it was. */
    {
        const GLuint forwardFace = glGetUniformBlockIndex(forwardProgram_, "AfFaceBlock");
        const GLuint shadowFace = glGetUniformBlockIndex(shadowProgram_, "AfFaceBlock");
        if (forwardFace != GL_INVALID_INDEX) glUniformBlockBinding(forwardProgram_, forwardFace, kFaceBinding);
        if (shadowFace != GL_INVALID_INDEX) glUniformBlockBinding(shadowProgram_, shadowFace, kFaceBinding);
        faceBlockReady_ = forwardFace != GL_INVALID_INDEX && shadowFace != GL_INVALID_INDEX;
        AF_GL_LOGI("Face animation block: forward=%d shadow=%d ready=%d",
                   forwardFace != GL_INVALID_INDEX ? 1 : 0, shadowFace != GL_INVALID_INDEX ? 1 : 0,
                   faceBlockReady_ ? 1 : 0);
    }
    if (!hasCameraBlock) {
        *error = "no program declared the CameraBlock uniform block (shader/ABI mismatch)";
        return false;
    }

    /* Sampler units. The GLES dialect of common.glsl declares the samplers without a binding
       qualifier, so the units are assigned here, next to the code that binds them.
       glUniform1i modifies the currently active program, so bind `p` before each assignment. */
    auto unit = [](GLuint p, const char* name, GLint value) {
        if (!p) return;
        glUseProgram(p);
        const GLint loc = glGetUniformLocation(p, name);
        if (loc >= 0) glUniform1i(loc, value);
    };
    unit(forwardProgram_, "uBaseColorTex", 0);
    unit(forwardProgram_, "uNormalTex", 1);
    unit(forwardProgram_, "uMetalRoughTex", 2);
    unit(forwardProgram_, "uOcclusionTex", 3);
    unit(forwardProgram_, "uSubsurfaceTex", 4);
    unit(forwardProgram_, "uShadowMap", 5);
    unit(groundProgram_, "uShadowMap", 5);
    unit(bloomDownProgram_, "uSourceTex", 6);
    unit(bloomUpProgram_, "uSourceTex", 6);
    unit(compositeProgram_, "uSourceTex", 6);
    unit(compositeProgram_, "uBloomTex", 7);
    unit(shadowProgram_, "uBaseColorTex", 0);   /* present only to keep the block uniform */
    glUseProgram(0);

    uForward_.baseColor = glGetUniformLocation(forwardProgram_, "uBaseColorTex");
    uForward_.normal = glGetUniformLocation(forwardProgram_, "uNormalTex");
    uForward_.metalRough = glGetUniformLocation(forwardProgram_, "uMetalRoughTex");
    uForward_.occlusion = glGetUniformLocation(forwardProgram_, "uOcclusionTex");
    uForward_.subsurface = glGetUniformLocation(forwardProgram_, "uSubsurfaceTex");
    uPost_.source = glGetUniformLocation(bloomDownProgram_, "uSourceTex");
    return true;
}

/* ============================================================================================
 *  Targets
 * ============================================================================================ */
bool GlRenderer::makeFramebufferWithTexture(GLuint* fbo, GLuint* texture, int w, int h,
                                            GLenum internalFormat, GLenum format, GLenum type,
                                            bool depth) {
    glGenTextures(1, texture);
    glBindTexture(GL_TEXTURE_2D, *texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GLint(internalFormat), w, h, 0, format, type, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenFramebuffers(1, fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *texture, 0);
    if (depth) {
        GLuint depthRb = 0;
        glGenRenderbuffers(1, &depthRb);
        glBindRenderbuffer(GL_RENDERBUFFER, depthRb);
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, 0, GL_DEPTH_COMPONENT24, w, h);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depthRb);
    }
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return status == GL_FRAMEBUFFER_COMPLETE;
}

/*
 * Device-level self-test: clear the multisampled colour buffer, run the exact MSAA->HDR resolve
 * blit the forward pass uses, and read one pixel back. Some GLES drivers report complete
 * framebuffers yet silently resolve multisampled float targets to black/garbage. Note that
 * EXT_color_buffer_float guarantees GL_RGBA + GL_FLOAT readback on GL_RGBA16F attachments,
 * whereas GL_RGBA8 guarantees GL_RGBA + GL_UNSIGNED_BYTE.
 */
bool GlRenderer::verifyResolvePath() {
    if (msaaFbo_ == 0 || hdrFbo_ == 0) return false;
    const int w = surfaceWidth_ > 0 ? surfaceWidth_ : 1080;
    const int h = surfaceHeight_ > 0 ? surfaceHeight_ : 1920;
    for (int drain = 0; drain < 16 && glGetError() != GL_NO_ERROR; ++drain) {}
    glBindFramebuffer(GL_FRAMEBUFFER, msaaFbo_);
    glViewport(0, 0, w, h);
    glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, msaaFbo_);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, hdrFbo_);
    glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, hdrFbo_);
    bool ok = false;
    if (hdrInternalFormat_ == GL_RGBA16F) {
        float fpixel[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        glReadPixels(0, 0, 1, 1, GL_RGBA, GL_FLOAT, fpixel);
        const GLenum readErr = glGetError();
        if (readErr == GL_NO_ERROR) {
            ok = std::fabs(fpixel[0] - 0.25f) <= 0.03f &&
                 std::fabs(fpixel[1] - 0.50f) <= 0.03f &&
                 std::fabs(fpixel[2] - 0.75f) <= 0.03f;
            if (!ok) {
                AF_GL_LOGE("Resolve self-test FAILED (RGBA16F): read (%.3f,%.3f,%.3f,%.3f)",
                           fpixel[0], fpixel[1], fpixel[2], fpixel[3]);
            }
        }
    } else {
        GLubyte pixel[4] = {0, 0, 0, 0};
        glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        const GLenum readErr = glGetError();
        if (readErr == GL_NO_ERROR) {
            ok = std::abs(int(pixel[0]) - 64) <= 4 &&
                 std::abs(int(pixel[1]) - 128) <= 4 &&
                 std::abs(int(pixel[2]) - 191) <= 4;
            if (!ok) {
                AF_GL_LOGE("Resolve self-test FAILED (RGBA8): read (%d,%d,%d,%d)",
                           int(pixel[0]), int(pixel[1]), int(pixel[2]), int(pixel[3]));
            }
        }
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glClearColor(0.024f, 0.028f, 0.036f, 1.0f);
    for (int drain = 0; drain < 16 && glGetError() != GL_NO_ERROR; ++drain) {}
    return ok;
}

bool GlRenderer::createTargets(std::string* error) {
    const int w = surfaceWidth_ > 0 ? surfaceWidth_ : 1080;
    const int h = surfaceHeight_ > 0 ? surfaceHeight_ : 1920;
    GLint maxSamples = 1;
    glGetIntegerv(GL_MAX_SAMPLES, &maxSamples);
    const int samples = std::max(1, std::min(options_.msaaSamples, int(maxSamples)));
    options_.msaaSamples = samples;

    /* Resolved HDR image, sampled by bloom and composite. */
    if (!makeFramebufferWithTexture(&hdrFbo_, &hdrTexture_, w, h, hdrInternalFormat_, GL_RGBA,
                                   hdrInternalFormat_ == GL_RGBA16F ? GL_HALF_FLOAT : GL_UNSIGNED_BYTE,
                                   false)) {
        *error = "HDR framebuffer incomplete (float colour buffers unavailable)";
        return false;
    }

    /* Multisampled renderbuffers the forward pass draws into; blitted into hdrFbo_ afterwards. */
    glGenFramebuffers(1, &msaaFbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, msaaFbo_);
    glGenRenderbuffers(1, &msaaColorRb_);
    glBindRenderbuffer(GL_RENDERBUFFER, msaaColorRb_);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, hdrInternalFormat_, w, h);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, msaaColorRb_);
    glGenRenderbuffers(1, &msaaDepthRb_);
    glBindRenderbuffer(GL_RENDERBUFFER, msaaDepthRb_);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_DEPTH_COMPONENT24, w, h);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, msaaDepthRb_);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        /* The device refused the requested sample count; drop both attachments to 1x and try once
           more. The old fallback accidentally allocated the depth renderbuffer with the HDR colour
           format, guaranteeing an incomplete FBO exactly when auto quality changed tier. */
        glBindRenderbuffer(GL_RENDERBUFFER, msaaDepthRb_);
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, 1, GL_DEPTH_COMPONENT24, w, h);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, msaaDepthRb_);
        glDeleteRenderbuffers(1, &msaaColorRb_);
        glGenRenderbuffers(1, &msaaColorRb_);
        glBindRenderbuffer(GL_RENDERBUFFER, msaaColorRb_);
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, 1, hdrInternalFormat_, w, h);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, msaaColorRb_);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            *error = "MSAA framebuffer incomplete even at 1x";
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            return false;
        }
        options_.msaaSamples = 1;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    /* Shadow map: sampled via non-shadow sampler2D in common.glsl's 5-tap manual PCF loop.
       In OpenGL ES 3.1, GL_DEPTH_COMPONENT24 without hardware compare requires GL_NEAREST
       filtering and GL_COMPARE_NONE to remain texture-complete. */
    const int shadowSize = options_.enableShadows ? options_.shadowMapSize : 512;
    glGenTextures(1, &shadowTexture_);
    glBindTexture(GL_TEXTURE_2D, shadowTexture_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, shadowSize, shadowSize, 0,
                 GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
    glGenFramebuffers(1, &shadowFbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, shadowFbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, shadowTexture_, 0);
    glDrawBuffers(0, nullptr);                  /* depth-only: no colour attachment at all */
    glReadBuffer(GL_NONE);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        *error = "shadow framebuffer incomplete";
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return false;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    /* Bloom chain. */
    bloomLevels_ = options_.enableBloom ? std::max(1, std::min(5, options_.bloomLevels)) : 0;
    int level = 0;
    for (int i = 0; i < bloomLevels_; ++i) {
        const int lw = std::max(1, w >> (i + 1));
        const int lh = std::max(1, h >> (i + 1));
        if (lw < 8 || lh < 8) break;
        if (!makeFramebufferWithTexture(&bloomFbo_[level], &bloomTexture_[level], lw, lh,
                                        hdrInternalFormat_, GL_RGBA,
                                        hdrInternalFormat_ == GL_RGBA16F ? GL_HALF_FLOAT
                                                                         : GL_UNSIGNED_BYTE,
                                        false)) {
            *error = "bloom framebuffer incomplete";
            return false;
        }
        bloomWidth_[level] = lw;
        bloomHeight_[level] = lh;
        ++level;
    }
    bloomLevels_ = level;
    stats_.bloomLevels = bloomLevels_;
    stats_.msaaSamples = options_.msaaSamples;
    stats_.shadowMapSize = options_.enableShadows ? options_.shadowMapSize : 0;

    /* Requested byte sizes of everything allocated above (see RendererStats::renderTargetBytes).
       options_.msaaSamples is the sample count that actually produced a complete framebuffer. */
    const uint64_t colourBpp = hdrInternalFormat_ == GL_RGBA16F ? 8u : 4u;
    const uint64_t pixels = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
    const uint64_t effectiveSamples = static_cast<uint64_t>(std::max(1, options_.msaaSamples));
    uint64_t targetBytes = pixels * colourBpp;                          /* resolved HDR texture   */
    targetBytes += pixels * colourBpp * effectiveSamples;               /* MSAA colour            */
    targetBytes += pixels * 4u * effectiveSamples;                      /* MSAA depth (D24 in 32) */
    targetBytes += static_cast<uint64_t>(shadowSize) * static_cast<uint64_t>(shadowSize) * 4u;
    for (int i = 0; i < bloomLevels_; ++i) {
        targetBytes += static_cast<uint64_t>(bloomWidth_[i]) * static_cast<uint64_t>(bloomHeight_[i]) * colourBpp;
    }
    stats_.renderTargetBytes = targetBytes;

    /* Verify MSAA->HDR resolve path and degrade gracefully if the driver resolves multisampled
       float targets to black. */
    if (!verifyResolvePath()) {
        if (options_.msaaSamples > 1) {
            AF_GL_LOGW("Resolve self-test failed at %dx MSAA; falling back to 1x MSAA",
                       options_.msaaSamples);
            options_.msaaSamples = 1;
            destroyTargets();
            return createTargets(error);
        }
        if (hdrInternalFormat_ == GL_RGBA16F) {
            AF_GL_LOGW("Resolve self-test failed on RGBA16F; falling back to RGBA8");
            hdrInternalFormat_ = GL_RGBA8;
            destroyTargets();
            return createTargets(error);
        }
        *error = "GPU resolve self-test failed on every target configuration";
        AF_GL_LOGE("FRAGILE: %s", error->c_str());
        destroyTargets();
        return false;
    }
    return true;
}

/* ============================================================================================
 *  Setup
 * ============================================================================================ */
bool GlRenderer::init(ANativeWindow* window, const RendererOptions& options, std::string* error) {
    options_ = options;
    if (!createContext(window, error)) return false;
    if (!createPrograms(error)) return false;

    /* Buffer objects must exist before glVertexAttribPointer captures them in a VAO. */
    glGenBuffers(1, &vertexVbo_);
    glGenBuffers(1, &groundVbo_);
    glGenBuffers(1, &lineVbo_);
    if (!vertexVbo_ || !groundVbo_ || !lineVbo_) {
        *error = "failed to allocate GLES vertex buffer names";
        return false;
    }

    glGenVertexArrays(1, &avatarVao_);
    glGenVertexArrays(1, &groundVao_);
    glGenVertexArrays(1, &emptyVao_);
    glGenVertexArrays(1, &lineVao_);

    /* Avatar VAO: exact canonical af_vertex layout. The forward shader consumes locations 0..6:
       JOINTS/WEIGHTS at byte offsets 64/72 feed the skin block when an animation plays. */
    static_assert(sizeof(af_vertex) == 88, "GLES vertex stride must remain 88 bytes");
    static_assert(offsetof(af_vertex, pos) == 0 && offsetof(af_vertex, normal) == 12 &&
                  offsetof(af_vertex, tangent) == 24 && offsetof(af_vertex, uv) == 40 &&
                  offsetof(af_vertex, color) == 48 && offsetof(af_vertex, joints) == 64 &&
                  offsetof(af_vertex, weights) == 72, "af_vertex field offsets changed");
    glBindVertexArray(avatarVao_);
    glBindBuffer(GL_ARRAY_BUFFER, vertexVbo_);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(af_vertex),
                          reinterpret_cast<const void*>(offsetof(af_vertex, pos)));
    logVertexAttribute(0, 3, offsetof(af_vertex, pos));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(af_vertex),
                          reinterpret_cast<const void*>(offsetof(af_vertex, normal)));
    logVertexAttribute(1, 3, offsetof(af_vertex, normal));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(af_vertex),
                          reinterpret_cast<const void*>(offsetof(af_vertex, tangent)));
    logVertexAttribute(2, 4, offsetof(af_vertex, tangent));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, sizeof(af_vertex),
                          reinterpret_cast<const void*>(offsetof(af_vertex, uv)));
    logVertexAttribute(3, 2, offsetof(af_vertex, uv));
    glEnableVertexAttribArray(4);
    glVertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, sizeof(af_vertex),
                          reinterpret_cast<const void*>(offsetof(af_vertex, color)));
    logVertexAttribute(4, 4, offsetof(af_vertex, color));
    /* Locations 5 and 6: the four joints and weights of each vertex, for GPU skinning. Joints
       are integers and must be bound with the I-pointer call, or the shader reads them as
       normalised floats. */
    glEnableVertexAttribArray(5);
    glVertexAttribIPointer(5, 4, GL_UNSIGNED_SHORT, sizeof(af_vertex),
                           reinterpret_cast<const void*>(offsetof(af_vertex, joints)));
    glEnableVertexAttribArray(6);
    glVertexAttribPointer(6, 4, GL_FLOAT, GL_FALSE, sizeof(af_vertex),
                          reinterpret_cast<const void*>(offsetof(af_vertex, weights)));
    const char* attributeNames[5] = {"aPos", "aNormal", "aTangent", "aUv", "aColor"};
    for (GLint i = 0; i < 5; ++i) {
        const GLint shaderLocation = glGetAttribLocation(forwardProgram_, attributeNames[i]);
        AF_GL_LOGI("Shader input %s -> location %d (expected %d)", attributeNames[i], shaderLocation, i);
        if (shaderLocation != i) AF_GL_LOGE("Shader input location mismatch for %s", attributeNames[i]);
    }
    AF_GL_LOGI("af_vertex layout: size=%zu pos=0 normal=12 tangent=24 uv=40 color=48 joints=64 weights=72; locations 5/6 = joints/weights (GPU skinning)",
               sizeof(af_vertex));
    const GLenum vaoSetupError = glGetError();
    if (vaoSetupError != GL_NO_ERROR) AF_GL_LOGE("VAO setup GL error=0x%x", vaoSetupError);
    glBindVertexArray(0);

    /* Ground VAO: positions only. */
    glBindVertexArray(groundVao_);
    glBindBuffer(GL_ARRAY_BUFFER, groundVbo_);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(float) * 3, nullptr);
    glBindVertexArray(0);

    /* Skeleton VAO: position + colour. */
    glBindVertexArray(lineVao_);
    glBindBuffer(GL_ARRAY_BUFFER, lineVbo_);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(float) * 7, nullptr);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(float) * 7,
                          reinterpret_cast<const void*>(sizeof(float) * 3));
    glBindVertexArray(0);

    const float quad[12] = {-1.0f, 0.0f, -1.0f, 1.0f, 0.0f, -1.0f,
                            -1.0f, 0.0f,  1.0f, 1.0f, 0.0f,  1.0f};
    glBindBuffer(GL_ARRAY_BUFFER, groundVbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);

    lineCapacity_ = GLint64(4096 * 28);
    glBindBuffer(GL_ARRAY_BUFFER, lineVbo_);
    glBufferData(GL_ARRAY_BUFFER, lineCapacity_, nullptr, GL_DYNAMIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    glGenBuffers(1, &cameraUbo_);
    glBindBuffer(GL_UNIFORM_BUFFER, cameraUbo_);
    glBufferData(GL_UNIFORM_BUFFER, GLsizeiptr(cameraStride_) * 2, nullptr, GL_DYNAMIC_DRAW);
    glGenBuffers(1, &postUbo_);
    glBindBuffer(GL_UNIFORM_BUFFER, postUbo_);
    glBufferData(GL_UNIFORM_BUFFER, GLsizeiptr(postStride_) * 16, nullptr, GL_DYNAMIC_DRAW);
    glGenBuffers(1, &materialUbo_);
    glBindBuffer(GL_UNIFORM_BUFFER, materialUbo_);
    glBufferData(GL_UNIFORM_BUFFER, GLsizeiptr(materialStride_) * 32, nullptr, GL_DYNAMIC_DRAW);
    materialCapacity_ = GLint64(materialStride_) * 32;
    glBindBuffer(GL_UNIFORM_BUFFER, 0);

    /* The skin block always has a buffer behind it: a draw with a declared uniform block and no
       buffer bound is an error, whether or not the shader reads the block. params.x == 0 means
       "do not skin", which is the state of every model that is not playing an animation. */
    skinBlock_.assign(static_cast<size_t>(kMaxSkinJoints) * 16 + 4, 0.0f);
    for (int j = 0; j < kMaxSkinJoints; ++j) {
        float* m = &skinBlock_[static_cast<size_t>(j) * 16];
        m[0] = m[5] = m[10] = m[15] = 1.0f;
    }
    glGenBuffers(1, &skinUbo_);
    glBindBuffer(GL_UNIFORM_BUFFER, skinUbo_);
    glBufferData(GL_UNIFORM_BUFFER, GLsizeiptr(skinBlock_.size() * sizeof(float)), skinBlock_.data(), GL_DYNAMIC_DRAW);
    glBindBuffer(GL_UNIFORM_BUFFER, 0);
    glBindBufferBase(GL_UNIFORM_BUFFER, kSkinBinding, skinUbo_);

    /* The face block, likewise always backed by a buffer. All zeros means "no kernels": the
       vertex shader then leaves every vertex where it is. */
    faceBlock_.assign(static_cast<size_t>(12 + kMaxFaceKernels * 16), 0.0f);
    glGenBuffers(1, &faceUbo_);
    glBindBuffer(GL_UNIFORM_BUFFER, faceUbo_);
    glBufferData(GL_UNIFORM_BUFFER, GLsizeiptr(faceBlock_.size() * sizeof(float)), faceBlock_.data(), GL_DYNAMIC_DRAW);
    glBindBuffer(GL_UNIFORM_BUFFER, 0);
    glBindBufferBase(GL_UNIFORM_BUFFER, kFaceBinding, faceUbo_);

    /* Atlas placeholders: 1x1 white, so the sampler bindings are always valid (the shaders gate
       every lookup on the material's has_*_tex flags). */
    const GLubyte white[4] = {255, 255, 255, 255};
    for (int i = 0; i < AF_TEX_COUNT; ++i) {
        glGenTextures(1, &atlasTexture_[i]);
        glBindTexture(GL_TEXTURE_2D, atlasTexture_[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }

    if (!createTargets(error)) return false;
    activeTargetOptions_ = options_;

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glFrontFace(GL_CCW);

    if (engine_) {
        uploadAtlas(error);
        rebuildMaterialBlocks();
    }
    return true;
}

/* ============================================================================================
 *  Geometry and atlas
 * ============================================================================================ */
void GlRenderer::ensureGeometryBuffers() {
    if (!engine_) {
        geometryValid_ = false;
        vertexCount_ = indexCount_ = 0;
        return;
    }
    const int32_t vcount = af_engine_vertex_count(engine_);
    const int32_t icount = af_engine_index_count(engine_);
    const af_vertex* verts = af_engine_vertices(engine_);
    const uint32_t* indices = af_engine_indices(engine_);
    const int32_t submeshCount = af_engine_submesh_count(engine_);
    const af_submesh* submeshes = af_engine_submeshes(engine_);
    auto rejectGeometry = [&](const char* reason) {
        geometryValid_ = false;
        vertexCount_ = vcount;
        indexCount_ = icount;
        meshDirty_ = false;
        std::fprintf(stderr, "[AvatarForge] GLES geometry rejected: %s\n", reason);
    };
    if (!meshDirty_ && geometryValid_ && vertexCount_ == vcount && indexCount_ == icount) return;
    if (vcount <= 0 || icount <= 0 || !verts || !indices) {
        rejectGeometry("missing vertices or triangle indices");
        return;
    }
    if (submeshCount < 0 || (submeshCount > 0 && !submeshes)) {
        rejectGeometry("invalid submesh table");
        return;
    }
    if (GLint64(vcount) > std::numeric_limits<GLsizeiptr>::max() / VertexLayout::stride ||
        GLint64(icount) > std::numeric_limits<GLsizeiptr>::max() / GLint64(sizeof(uint32_t))) {
        rejectGeometry("GPU buffer byte size overflows GLsizeiptr");
        return;
    }

    /* Validate CPU-side indices and every draw range before any GPU upload or draw. */
    for (int32_t i = 0; i < icount; ++i) {
        if (indices[i] >= static_cast<uint32_t>(vcount)) {
            rejectGeometry("index references a vertex outside the vertex buffer");
            return;
        }
    }
    for (int32_t i = 0; i < submeshCount; ++i) {
        const af_submesh& sm = submeshes[i];
        if (sm.index_offset < 0 || sm.index_count < 0 ||
            sm.index_offset > icount || sm.index_count > icount - sm.index_offset) {
            rejectGeometry("submesh index range exceeds the index buffer");
            return;
        }
        if (sm.vertex_offset < 0 || sm.vertex_count < 0 ||
            sm.vertex_offset > vcount || sm.vertex_count > vcount - sm.vertex_offset) {
            rejectGeometry("submesh vertex range exceeds the vertex buffer");
            return;
        }
        if (sm.index_count > 0 && sm.vertex_count == 0) {
            rejectGeometry("non-empty submesh has an empty vertex range");
            return;
        }
        const uint32_t firstVertex = static_cast<uint32_t>(sm.vertex_offset);
        const uint32_t vertexEnd = firstVertex + static_cast<uint32_t>(sm.vertex_count);
        for (int32_t j = 0; j < sm.index_count; ++j) {
            const uint32_t index = indices[sm.index_offset + j];
            if (index < firstVertex || index >= vertexEnd) {
                rejectGeometry("submesh index references a vertex outside its declared vertex range");
                return;
            }
        }
        if ((sm.index_count % 3) != 0) {
            rejectGeometry("triangle submesh index count is not divisible by three");
            return;
        }
    }
    geometryValid_ = true;

    const GLint64 vbytes = GLint64(vcount) * VertexLayout::stride;
    glBindBuffer(GL_ARRAY_BUFFER, vertexVbo_);
    if (vbytes > vertexCapacity_) {
        const GLint64 capacity = vbytes + vbytes / 4;
        for (int drain = 0; drain < 16 && glGetError() != GL_NO_ERROR; ++drain) {}
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(capacity), nullptr, GL_DYNAMIC_DRAW);
        const GLenum allocError = glGetError();
        if (allocError != GL_NO_ERROR) {
            geometryValid_ = false;
            meshDirty_ = true;
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            AF_GL_LOGE("Vertex buffer allocation failed: error=0x%x bytes=%lld",
                       static_cast<unsigned int>(allocError), static_cast<long long>(capacity));
            return;
        }
        vertexCapacity_ = capacity;
        vertexCount_ = 0;   /* force a full upload below */
    }
    if (meshDirty_ || vertexCount_ != vcount) {
        if (!vertexDumpLogged_) {
            AF_GL_LOGI("GPU upload: vertices=%d bytes=%lld stride=%zu expectedBytes=%lld",
                       vcount, static_cast<long long>(vbytes), sizeof(af_vertex),
                       static_cast<long long>(GLint64(vcount) * 88));
            const int dumpCount = vcount < 5 ? vcount : 5;
            for (int i = 0; i < dumpCount; ++i) {
                const af_vertex& v = verts[i];
                AF_GL_LOGI("GPU Vertex %d: POS(%.7g,%.7g,%.7g) | NORM(%.7g,%.7g,%.7g) | UV(%.7g,%.7g) | COLOR(%.5g,%.5g,%.5g,%.5g)",
                           i, v.pos[0], v.pos[1], v.pos[2], v.normal[0], v.normal[1], v.normal[2],
                           v.uv[0], v.uv[1], v.color[0], v.color[1], v.color[2], v.color[3]);
            }
            vertexDumpLogged_ = true;
        }
        for (int drain = 0; drain < 16 && glGetError() != GL_NO_ERROR; ++drain) {}
        glBufferSubData(GL_ARRAY_BUFFER, 0, GLsizeiptr(vbytes), verts);
        const GLenum uploadError = glGetError();
        if (uploadError != GL_NO_ERROR) {
            geometryValid_ = false;
            meshDirty_ = true;
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            AF_GL_LOGE("Vertex upload failed: error=0x%x bytes=%lld sourceVerts=%d",
                       static_cast<unsigned int>(uploadError), static_cast<long long>(vbytes), vcount);
            return;
        }
        vertexCount_ = vcount;
    }

    if (icount > 0 && indices) {
        const GLint64 ibytes = GLint64(icount) * sizeof(uint32_t);
        if (indexIbo_ == 0) glGenBuffers(1, &indexIbo_);
        if (indexIbo_ == 0) {
            geometryValid_ = false;
            meshDirty_ = true;
            AF_GL_LOGE("Index buffer allocation failed: glGenBuffers returned 0");
            return;
        }
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexIbo_);
        if (ibytes > indexCapacity_) {
            const GLint64 capacity = ibytes + ibytes / 4;
            for (int drain = 0; drain < 16 && glGetError() != GL_NO_ERROR; ++drain) {}
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(capacity), nullptr, GL_STATIC_DRAW);
            const GLenum allocError = glGetError();
            if (allocError != GL_NO_ERROR) {
                geometryValid_ = false;
                meshDirty_ = true;
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
                AF_GL_LOGE("Index buffer allocation failed: error=0x%x bytes=%lld",
                           static_cast<unsigned int>(allocError), static_cast<long long>(capacity));
                return;
            }
            indexCapacity_ = capacity;
            indexCount_ = 0;
        }
        if (meshDirty_ || indexCount_ != icount) {
            for (int drain = 0; drain < 16 && glGetError() != GL_NO_ERROR; ++drain) {}
            glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 0, GLsizeiptr(ibytes), indices);
            const GLenum uploadError = glGetError();
            if (uploadError != GL_NO_ERROR) {
                geometryValid_ = false;
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
                AF_GL_LOGE("Index upload failed: error=0x%x bytes=%lld sourceIndices=%d",
                           static_cast<unsigned int>(uploadError), static_cast<long long>(ibytes), icount);
                return;
            }
            indexCount_ = icount;
        }
    }
    vertexCount_ = vcount;
    indexCount_ = icount;

    /* Build index-only LODs once per imported topology. Animation may dirty the vertex stream
       every frame, but must not trigger a new simplification. LOD indices address live vertices. */
    const bool lodTopologyChanged = lodEngine_ != engine_ || lodVertices_ != verts ||
        lodSourceIndices_ != indices || lodSubmeshes_ != submeshes ||
        lodVertexCount_ != vcount || lodIndexCount_ != icount || lodSubmeshCount_ != submeshCount;
    if (lodTopologyChanged) {
        lodReady_ = false;
        avatarLods_.clear();
        /* A new topology has no previous level; start hysteresis and the change log fresh so the
           first frame of the new mesh is selected on its measurements alone. */
        lastLodLevel_ = -1;
        lodSelection_ = AvatarLodSelection{};
        lodSelectionLogged_ = false;
        lodSelectionLoggedLevel_ = -1;
        if (lodIndexIbo_) { glDeleteBuffers(1, &lodIndexIbo_); lodIndexIbo_ = 0; }
        lodIndexBytes_ = 0;
        lodEngine_ = engine_; lodVertices_ = verts; lodSourceIndices_ = indices;
        lodSubmeshes_ = submeshes; lodVertexCount_ = vcount;
        lodIndexCount_ = icount; lodSubmeshCount_ = submeshCount;
        const GLint64 sourceBytes = GLint64(icount) * GLint64(sizeof(uint32_t));
        /* Bound temporary CPU/GPU duplication on mobile; full-detail rendering remains fallback. */
        if (sourceBytes > 0 && sourceBytes <= 32LL * 1024LL * 1024LL &&
            avatarLods_.build(verts, static_cast<size_t>(vcount), indices,
                              static_cast<size_t>(icount), submeshes,
                              static_cast<size_t>(submeshCount)) && avatarLods_.levelCount() > 1) {
            const auto& lodIndices = avatarLods_.indices();
            const GLint64 lodBytes = static_cast<GLint64>(lodIndices.size()) * GLint64(sizeof(uint32_t));
            if (!lodIndices.empty() && lodBytes <= 64LL * 1024LL * 1024LL) {
                glGenBuffers(1, &lodIndexIbo_);
                if (lodIndexIbo_) {
                    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, lodIndexIbo_);
                    glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(lodBytes), lodIndices.data(), GL_STATIC_DRAW);
                    if (glGetError() == GL_NO_ERROR) {
                        lodReady_ = true;
                        lodIndexBytes_ = static_cast<uint64_t>(lodBytes);
                        AF_GL_LOGI("Avatar LOD ready: levels=%d sourceTriangles=%d lod1Triangles=%d lod2Triangles=%d",
                                   avatarLods_.levelCount(), icount / 3, avatarLods_.triangleCount(1),
                                   avatarLods_.levelCount() > 2 ? avatarLods_.triangleCount(2) : 0);
                    } else { glDeleteBuffers(1, &lodIndexIbo_); lodIndexIbo_ = 0; }
                }
            }
        }
        if (!lodReady_) AF_GL_LOGI("Avatar LOD unavailable; retaining original full-detail index buffer");
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    meshDirty_ = false;
    stats_.geometryBytes = static_cast<uint64_t>(vertexCapacity_) + static_cast<uint64_t>(indexCapacity_) + lodIndexBytes_;
}

void GlRenderer::uploadAtlas(std::string* error) {
    if (!engine_) return;
    const GLubyte white[4] = {255, 255, 255, 255};
    uint64_t atlasBytes = 0;   /* requested texel bytes including the generated mip chain */
    GLfloat maxAniso = 1.0f;
    if (info_.supportsAnisotropy) {
        glGetFloatv(0x84FF /* GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT */, &maxAniso);
        maxAniso = std::max(1.0f, std::min(16.0f, maxAniso));
    }
    for (int slot = 0; slot < AF_TEX_COUNT; ++slot) {
        af_texture tex{};
        if (af_engine_texture(engine_, slot, &tex) != AF_OK ||
            !tex.data || tex.width <= 0 || tex.height <= 0) {
            atlasBytes += 4u;  /* 1x1 RGBA8 placeholder */
            glBindTexture(GL_TEXTURE_2D, atlasTexture_[slot]);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
            continue;
        }

        const GLenum internal = (tex.channels == 1) ? GL_R8
                               : (slot == AF_TEX_BASE_COLOR) ? GL_SRGB8_ALPHA8 : GL_RGBA8;
        const GLenum format = (tex.channels == 1) ? GL_RED : GL_RGBA;
        glBindTexture(GL_TEXTURE_2D, atlasTexture_[slot]);
        glTexImage2D(GL_TEXTURE_2D, 0, GLint(internal), tex.width, tex.height, 0, format,
                     GL_UNSIGNED_BYTE, tex.data);
        glGenerateMipmap(GL_TEXTURE_2D);   /* GLES has this built in; the Vulkan path blits */
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        /* The generated chain must not collapse to magenta when a driver limits mip depth. */
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 12);
        {
            const uint64_t texelBytes = (tex.channels == 1) ? 1u : 4u;
            int mipW = tex.width, mipH = tex.height;
            for (int level = 0; level <= 12; ++level) {
                atlasBytes += static_cast<uint64_t>(mipW) * static_cast<uint64_t>(mipH) * texelBytes;
                if (mipW == 1 && mipH == 1) break;
                mipW = std::max(1, mipW / 2);
                mipH = std::max(1, mipH / 2);
            }
        }

        if (info_.supportsAnisotropy) {
            glTexParameterf(GL_TEXTURE_2D, 0x84FE /* GL_TEXTURE_MAX_ANISOTROPY_EXT */, maxAniso);
        }
    }
    atlasUploaded_ = true;
    stats_.textureBytes = atlasBytes;
    (void)error;
}

void GlRenderer::rebuildMaterialBlocks() {
    if (!engine_) return;
    const int submeshCount = af_engine_submesh_count(engine_);
    const af_submesh* submeshes = af_engine_submeshes(engine_);
    const af_material* materials = af_engine_materials(engine_);
    const int materialCount = af_engine_material_count(engine_);
    if (submeshCount <= 0 || !submeshes) { materialCount_ = 0; return; }

    const uint32_t alignStep = uboAlignment_ >= 16u ? uboAlignment_ : 16u;
    materialStride_ = ((static_cast<uint32_t>(sizeof(MaterialUbo)) + alignStep - 1u) / alignStep) * alignStep;
    const GLint64 needed = GLint64(submeshCount + 1) * materialStride_;
    glBindBuffer(GL_UNIFORM_BUFFER, materialUbo_);
    if (needed > materialCapacity_) {
        glBufferData(GL_UNIFORM_BUFFER, GLsizeiptr(needed * 2), nullptr, GL_DYNAMIC_DRAW);
        materialCapacity_ = needed * 2;
    }

    for (int i = 0; i < submeshCount; ++i) {
        const af_submesh& sm = submeshes[i];
        const af_material& m = (materials && sm.material_index >= 0 && sm.material_index < materialCount)
                                   ? materials[sm.material_index] : af_material{};
        MaterialUbo block{};
        block.baseColorFactor[0] = m.base_color_factor[0];
        block.baseColorFactor[1] = m.base_color_factor[1];
        block.baseColorFactor[2] = m.base_color_factor[2];
        block.baseColorFactor[3] = m.base_color_factor[3];
        block.pbr[0] = m.metallic;
        block.pbr[1] = m.roughness;
        block.pbr[2] = m.ior;
        block.pbr[3] = m.sheen;
        block.pbr2[0] = m.subsurface;
        block.pbr2[1] = m.anisotropic;
        block.pbr2[2] = float(materialKindForRegion(sm.region, m.metallic));
        block.pbr2[3] = m.has_normal_tex ? 1.0f : 0.0f;
        block.texFlags[0] = m.has_base_color_tex ? 1.0f : 0.0f;
        block.texFlags[1] = m.has_mr_tex ? 1.0f : 0.0f;
        block.texFlags[2] = m.has_ao_tex ? 1.0f : 0.0f;
        block.texFlags[3] = atlasUploaded_ ? 1.0f : 0.0f;
        block.region[0] = float(sm.region);
        block.region[1] = (highlightRegion_ >= 0 && sm.region == highlightRegion_) ? 1.0f : 0.0f;
        /* Eye regions additionally carry the uv extent of their atlas island plus a flag: the eye
           shader needs it to turn a refraction offset in metres into an atlas offset, so the iris
           parallax is right at whatever texture resolution the projector chose. */
        block.region[2] = irisUvExtent(engine_, sm);
        block.region[3] = (block.pbr2[2] == float(AF_KIND_EYE)) ? 1.0f : 0.0f;
        glBufferSubData(GL_UNIFORM_BUFFER, GLintptr(i) * materialStride_, sizeof(block), &block);
    }
    MaterialUbo ground{};
    ground.baseColorFactor[0] = ground.baseColorFactor[1] = ground.baseColorFactor[2] = 0.32f;
    ground.baseColorFactor[3] = 1.0f;
    ground.pbr[1] = 0.75f;
    ground.pbr[2] = 1.5f;
    ground.pbr2[2] = float(AF_KIND_GENERIC);
    ground.region[0] = -1.0f;
    glBufferSubData(GL_UNIFORM_BUFFER, GLintptr(submeshCount) * materialStride_, sizeof(ground), &ground);
    glBindBuffer(GL_UNIFORM_BUFFER, 0);
    materialCount_ = submeshCount;
}

void GlRenderer::buildSkeletonLines() {
    lineVertexCount_ = 0;
    if (!engine_ || !skeletonVisible_) return;
    const int J = af_engine_joint_count(engine_);
    if (J <= 0) return;
    std::vector<float> matrices(size_t(J) * 16);
    if (af_engine_joint_matrices(engine_, matrices.data(), J) != AF_OK) return;

    std::vector<float> verts;
    verts.reserve(size_t(J) * 2 * 7);
    for (int j = 0; j < J; ++j) {
        af_joint_info info{};
        if (af_engine_joint_info(engine_, j, &info) != AF_OK) continue;
        if (info.parent < 0 || info.parent >= J) continue;
        const float* a = &matrices[size_t(j) * 16];
        const float* b = &matrices[size_t(info.parent) * 16];
        float rgb[3] = {0.35f, 0.72f, 1.00f};
        if (info.flags & AF_JOINT_FACE) { rgb[0] = 1.00f; rgb[1] = 0.62f; rgb[2] = 0.18f; }
        if (info.flags & AF_JOINT_FINGER) { rgb[0] = 0.30f; rgb[1] = 1.00f; rgb[2] = 0.78f; }
        if (info.flags & AF_JOINT_TWIST) { rgb[0] = 0.78f; rgb[1] = 0.42f; rgb[2] = 1.00f; }
        verts.insert(verts.end(), {a[12], a[13], a[14], rgb[0], rgb[1], rgb[2], 1.0f});
        verts.insert(verts.end(), {b[12], b[13], b[14], rgb[0], rgb[1], rgb[2], 0.65f});
    }
    lineVertexCount_ = uint32_t(verts.size() / 7);
    if (lineVertexCount_ == 0) return;
    glBindBuffer(GL_ARRAY_BUFFER, lineVbo_);
    const GLsizeiptr bytes = GLsizeiptr(verts.size() * sizeof(float));
    if (GLint64(bytes) > lineCapacity_) {
        glBufferData(GL_ARRAY_BUFFER, bytes, verts.data(), GL_DYNAMIC_DRAW);
        lineCapacity_ = bytes;
    } else {
        glBufferSubData(GL_ARRAY_BUFFER, 0, bytes, verts.data());
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    /* The VAO captured the buffer binding at creation time (it was created before the first
       upload), which is fine because glVertexAttribPointer stores the binding, not the data. */
}

/* ============================================================================================
 *  Per-frame
 * ============================================================================================ */
void GlRenderer::updateSceneGraph() {
    visibilityReady_ = false;
    visibility_.clear();
    if (!engine_) return;
    /* Visibility is decided from each submesh's bind-pose bounds. While the vertex shader is
       moving the vertices (GPU skeletal skinning or facial blendshape kernels) those bounds are
       not where the geometry is, so nothing is culled and every submesh is drawn in full. */
    if (skinActive_ || faceKernels_ > 0) return;
    if (!sceneGraph_) sceneGraph_ = af_scene_bridge_create();
    if (!sceneGraph_) {
        AF_GL_LOGE("Could not allocate the imported scene visibility bridge");
        return;
    }

    const int submeshCount = af_engine_submesh_count(engine_);
    if (submeshCount < 0) return;
    std::vector<af_scene_draw> draws(static_cast<size_t>(submeshCount));
    const float eye[3] = {scene_.eye.x, scene_.eye.y, scene_.eye.z};
    int32_t drawCount = 0;
    int32_t culledCount = 0;
    const int32_t rc = af_scene_bridge_update(
        sceneGraph_, engine_, scene_.camera.viewProj, eye, 1.0f,
        draws.empty() ? nullptr : draws.data(), submeshCount, &drawCount, &culledCount);
    if (rc != AF_OK || drawCount < 0 || drawCount > submeshCount) {
        AF_GL_LOGW("Scene visibility unavailable (rc=%d); retaining validated full-submesh draw path", rc);
        return;
    }
    draws.resize(static_cast<size_t>(drawCount));
    visibility_.swap(draws);
    visibilityReady_ = true;
    (void)culledCount;
}

void GlRenderer::updateScene(float deltaSeconds) {
    if (std::isfinite(deltaSeconds) && deltaSeconds > 0.0f) {
        cameraLogAccumulatorSeconds_ += deltaSeconds;
    }
    env_.sunAzimuthDeg = options_.sunAzimuthDeg;
    env_.sunElevationDeg = options_.sunElevationDeg;
    env_.sunIntensity = options_.sunIntensity;
    env_.turbidity = options_.turbidity;
    env_.groundAlbedo = options_.groundAlbedo;
    env_.intensity = options_.environmentIntensity;
    projectToSh(env_, &sh_, 1024);

    modelBounds(engine_, scene_.modelMin, scene_.modelMax, &scene_.hasModel);
    if (skinActive_ && scene_.hasModel) {
        /* The bounds are those of the bind pose; a figure that is waving, kicking or jumping
           reaches outside them. Widen what the clip planes and the shadow map are fitted to. The
           floor stays where the bind pose stands. */
        scene_.modelMin[0] -= 0.60f; scene_.modelMax[0] += 0.60f;
        scene_.modelMin[2] -= 0.60f; scene_.modelMax[2] += 0.60f;
        scene_.modelMax[1] += 0.45f;
    } else if (faceKernels_ > 0 && scene_.hasModel) {
        /* Pad rest bounds slightly for GPU facial morphs (jaw drop, tongue protrusion, brow lift)
           so close-up portrait/macro near planes never clip moved vertices. */
        scene_.modelMin[0] -= 0.03f; scene_.modelMax[0] += 0.03f;
        scene_.modelMin[1] -= 0.04f; scene_.modelMax[1] += 0.03f;
        scene_.modelMin[2] -= 0.04f; scene_.modelMax[2] += 0.04f;
    }
    /* depthZeroToOne = false: GL clip space, which is also why the ES dialect of the shaders has
       AF_CLIP_Y = +1 and rescales the shadow lookup's z. */
    buildCameraUbo(&scene_, camera_, options_, env_, sh_, surfaceWidth_, surfaceHeight_, false);
    updateSceneGraph();

    /* Exact camera/frustum dump once per elapsed second, using the matrix uploaded this frame. */
    if (cameraLogAccumulatorSeconds_ >= 1.0f) {
        cameraLogAccumulatorSeconds_ = std::fmod(cameraLogAccumulatorSeconds_, 1.0f);
        AF_GL_LOGW(
            "CAMERA_DIAG target=(%.9g,%.9g,%.9g) eye=(%.9g,%.9g,%.9g) "
            "distance=%.9g fov=%.9g zNear=%.9g zFar=%.9g viewport=%dx%d",
            camera_.targetX, camera_.targetY, camera_.targetZ,
            scene_.eye.x, scene_.eye.y, scene_.eye.z,
            camera_.distance, camera_.fovDeg, scene_.nearPlane, scene_.farPlane,
            surfaceWidth_, surfaceHeight_);
        const float* vp = scene_.camera.viewProj;
        for (int row = 0; row < 4; ++row) {
            AF_GL_LOGW("CAMERA_DIAG viewProj.row%d=[%.9g, %.9g, %.9g, %.9g]",
                       row, vp[row], vp[4 + row], vp[8 + row], vp[12 + row]);
        }
        const float* view = scene_.camera.view;
        for (int row = 0; row < 4; ++row) {
            AF_GL_LOGW("CAMERA_DIAG view.row%d=[%.9g, %.9g, %.9g, %.9g]",
                       row, view[row], view[4 + row], view[8 + row], view[12 + row]);
        }
    }

    if (!cameraDumpLogged_) {
        bool matrixFinite = true;
        for (int i = 0; i < 16; ++i) matrixFinite = matrixFinite && std::isfinite(scene_.camera.viewProj[i]);
        AF_GL_LOGI("MVP/viewProj finite=%d target=(%.7g,%.7g,%.7g) distance=%.7g fov=%.7g viewport=%dx%d",
                   matrixFinite ? 1 : 0, camera_.targetX, camera_.targetY, camera_.targetZ,
                   camera_.distance, camera_.fovDeg, surfaceWidth_, surfaceHeight_);
        if (!matrixFinite) AF_GL_LOGE("Camera view-projection matrix contains NaN/Infinity");
        const af_vertex* cameraVerts = engine_ ? af_engine_vertices(engine_) : nullptr;
        const int32_t cameraVertexCount = engine_ ? af_engine_vertex_count(engine_) : 0;
        const int dumpCount = cameraVertexCount < 5 ? cameraVertexCount : 5;
        for (int i = 0; cameraVerts && i < dumpCount; ++i) {
            const float* m = scene_.camera.viewProj; // column-major, column vectors
            const af_vertex& v = cameraVerts[i];
            const float x = v.pos[0], y = v.pos[1], z = v.pos[2];
            const float cx = m[0]*x + m[4]*y + m[8]*z + m[12];
            const float cy = m[1]*x + m[5]*y + m[9]*z + m[13];
            const float cz = m[2]*x + m[6]*y + m[10]*z + m[14];
            const float cw = m[3]*x + m[7]*y + m[11]*z + m[15];
            AF_GL_LOGI("MVP clip vertex %d: (%.7g,%.7g,%.7g,%.7g) finite=%d nonzeroW=%d",
                       i, cx, cy, cz, cw,
                       (std::isfinite(cx) && std::isfinite(cy) && std::isfinite(cz) && std::isfinite(cw)) ? 1 : 0,
                       (std::isfinite(cw) && std::fabs(cw) > 1.0e-7f) ? 1 : 0);
        }
        cameraDumpLogged_ = true;
    }
    scene_.camera.envFlags[3] = flatShading_ ? 1.0f : 0.0f;
    scene_.camera.uiParams[0] = float(highlightRegion_);
    scene_.camera.uiParams[1] = highlightRegion_ >= 0 ? 1.0f : 0.0f;
    scene_.camera.uiParams[2] = float(options_.shadowSoftness) /
                                float(options_.shadowMapSize ? options_.shadowMapSize : 2048);
    scene_.camera.uiParams[3] = 1.0f / float(surfaceHeight_ ? surfaceHeight_ : 1);
    scene_.camera.ground[3] = faceRage_;
    scene_.camera.sunColor[3] = (scene_.hasModel && std::isfinite(scene_.modelMin[1]) && std::isfinite(scene_.modelMax[1]))
        ? (scene_.modelMin[1] + (scene_.modelMax[1] - scene_.modelMin[1]) * 0.92f)
        : 1.58f;

    glBindBuffer(GL_UNIFORM_BUFFER, cameraUbo_);
    const int frame = int(stats_.frames % 2);
    glBufferSubData(GL_UNIFORM_BUFFER, GLintptr(frame) * cameraStride_, sizeof(CameraUbo), &scene_.camera);
    glBindBuffer(GL_UNIFORM_BUFFER, 0);

    /* Post slices, laid out with postStride_ aligned to GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT. */
    if (bloomLevels_ > 0) {
        PostUbo p{};
        const float hdrThreshold = (hdrInternalFormat_ == GL_RGBA16F) ? 1.0f : 0.62f;
        for (int i = 0; i < bloomLevels_; ++i) {
            p.params[0] = (i == 0) ? hdrThreshold : 0.0f;
            p.params[1] = 0.5f;
            p.params[2] = p.params[3] = 0.0f;
            const int sw = (i == 0) ? surfaceWidth_ : bloomWidth_[i - 1];
            const int sh = (i == 0) ? surfaceHeight_ : bloomHeight_[i - 1];
            p.texel[0] = 1.0f / float(sw ? sw : 1);
            p.texel[1] = 1.0f / float(sh ? sh : 1);
            p.texel[2] = p.texel[3] = 0.0f;
            glBindBuffer(GL_UNIFORM_BUFFER, postUbo_);
            glBufferSubData(GL_UNIFORM_BUFFER, GLintptr(i) * postStride_, sizeof(PostUbo), &p);
        }
        for (int j = 0; j + 1 < bloomLevels_; ++j) {
            p.params[0] = p.params[1] = p.params[2] = p.params[3] = 0.0f;
            p.texel[0] = 1.0f / float(bloomWidth_[j] ? bloomWidth_[j] : 1);
            p.texel[1] = 1.0f / float(bloomHeight_[j] ? bloomHeight_[j] : 1);
            p.texel[2] = p.texel[3] = 0.0f;
            glBindBuffer(GL_UNIFORM_BUFFER, postUbo_);
            glBufferSubData(GL_UNIFORM_BUFFER, GLintptr(bloomLevels_ + j) * postStride_,
                            sizeof(PostUbo), &p);
        }
        glBindBuffer(GL_UNIFORM_BUFFER, 0);
    }
    PostUbo c{};
    c.params[2] = options_.enableBloom ? 0.055f : 0.0f;
    c.params[3] = options_.exposure;
    c.texel[0] = 1.0f / float(surfaceWidth_ ? surfaceWidth_ : 1);
    c.texel[1] = 1.0f / float(surfaceHeight_ ? surfaceHeight_ : 1);
    glBindBuffer(GL_UNIFORM_BUFFER, postUbo_);
    glBufferSubData(GL_UNIFORM_BUFFER, GLintptr(2 * bloomLevels_) * postStride_, sizeof(PostUbo), &c);
    glBindBuffer(GL_UNIFORM_BUFFER, 0);
    glBindBufferRange(GL_UNIFORM_BUFFER, 0, cameraUbo_, GLintptr(frame) * cameraStride_, sizeof(CameraUbo));
    glBindBufferRange(GL_UNIFORM_BUFFER, 2, postUbo_, 0, sizeof(PostUbo));

    rebuildMaterialBlocks();
    buildSkeletonLines();
}

void GlRenderer::uploadSkinBlock(bool active) {
    if (!skinUbo_) return;
    skinBlock_[static_cast<size_t>(kMaxSkinJoints) * 16] = active ? 1.0f : 0.0f;
    glBindBuffer(GL_UNIFORM_BUFFER, skinUbo_);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, GLsizeiptr(skinBlock_.size() * sizeof(float)), skinBlock_.data());
    glBindBuffer(GL_UNIFORM_BUFFER, 0);
    glBindBufferBase(GL_UNIFORM_BUFFER, kSkinBinding, skinUbo_);
    skinActive_ = active;
}

void GlRenderer::updateSkinnedAnimation(float deltaSeconds) {
    const int joints = af_engine_skin_joint_count(engine_);
    auto bindPose = [&]() {
        for (int j = 0; j < kMaxSkinJoints; ++j) {
            float* m = &skinBlock_[static_cast<size_t>(j) * 16];
            for (int k = 0; k < 16; ++k) m[k] = (k % 5 == 0) ? 1.0f : 0.0f;
        }
        uploadSkinBlock(false);
    };
    if (joints <= 0 || joints > kMaxSkinJoints || !supportsSkinnedPlayback()) {
        /* The model changed under the renderer, or it has more joints than the block holds. */
        player_.reset();
        if (skinActive_) bindPose();
        return;
    }
    af_animation_layer layers[AnimationPlayer::kMaxLayers];
    const int count = player_.advance(deltaSeconds, layers, AnimationPlayer::kMaxLayers);
    if (count == 0 && !poseOverrideActive_) {
        /* A fade to the rest pose has arrived: stop skinning, the vertex shader passes through. */
        if (skinActive_) bindPose();
        return;
    }
    int written = 0;
    if (poseOverrideActive_) {
        written = af_engine_evaluate_pose(
            engine_,
            count > 0 ? layers : nullptr, count,
            poseJointCount_ > 0 ? poseEulerDeg_.data() : nullptr, poseJointCount_,
            poseHasHipsOffset_ ? poseHipsOffset_ : nullptr,
            poseHasIk_ ? poseIkChains_ : nullptr,
            skinBlock_.data(), kMaxSkinJoints);
    } else {
        /* One clip at full weight goes the way it always went; anything more is blended. */
        const bool single = count == 1 && layers[0].weight >= 1.0f && layers[0].mask == AF_MASK_FULL_BODY;
        written = single
            ? af_engine_evaluate_animation(engine_, layers[0].animation, layers[0].time_seconds, skinBlock_.data(), kMaxSkinJoints)
            : af_engine_evaluate_layers(engine_, layers, count, skinBlock_.data(), kMaxSkinJoints);
    }
    if (written != joints) {
        AF_GL_LOGE("Pose/animation (%d layer(s), poseOverride=%d) could not be evaluated (rc=%d, joints=%d); returning to the bind pose",
                   count, poseOverrideActive_ ? 1 : 0, written, joints);
        player_.reset();
        poseOverrideActive_ = false;
        bindPose();
        return;
    }
    uploadSkinBlock(true);
}

bool GlRenderer::canPlaySkinned(int animation) const {
    if (!engine_ || !supportsSkinnedPlayback()) return false;
    if (animation >= af_engine_animation_count(engine_)) return false;
    const int joints = af_engine_skin_joint_count(engine_);
    return animation < 0 || (joints > 0 && joints <= kMaxSkinJoints);
}

/* The vertex shader skins the BIND pose. If setClip() deformed the CPU vertex stream, put it back
   first; that is one full upload, after which playback uploads only the skin block. */
void GlRenderer::leaveCpuClip() {
    if (clip_ < 0 && !cpuPosed_) return;
    clip_ = -1;
    clipTime_ = 0.0f;
    if (af_engine_apply_clip(engine_, AF_CLIP_REST, 0.0f) == AF_OK) meshDirty_ = true;
    cpuPosed_ = false;
}

bool GlRenderer::setAnimation(int animation, float speed, bool loop) {
    if (!canPlaySkinned(animation)) return false;
    leaveCpuClip();
    if (animation < 0) {
        /* Back to the bind pose at once: nothing is left playing, the overlay included. */
        player_.stop();
        return true;
    }
    player_.play(animation, af_engine_animation_duration(engine_, animation), speed, loop);
    return true;
}

bool GlRenderer::crossFadeToAnimation(int animation, float fadeSeconds, float speed, bool loop) {
    if (!canPlaySkinned(animation)) return false;
    leaveCpuClip();
    player_.crossFade(animation, animation >= 0 ? af_engine_animation_duration(engine_, animation) : 0.0f,
                      fadeSeconds, speed, loop);
    return true;
}

bool GlRenderer::setAnimationOverlay(int animation, int mask, float weight, float speed, bool loop, float fadeSeconds) {
    if (!canPlaySkinned(animation)) return false;
    if (animation >= 0 && (mask < 0 || mask >= AF_MASK_COUNT)) return false;
    leaveCpuClip();
    player_.setOverlay(animation, animation >= 0 ? af_engine_animation_duration(engine_, animation) : 0.0f,
                       mask, weight, speed, loop, fadeSeconds);
    return true;
}

void GlRenderer::setAnimationPlayback(float speed, bool loop, bool paused) {
    player_.setPlayback(speed, loop, paused);
}

void GlRenderer::seekAnimation(float seconds) {
    player_.seek(seconds);
}

bool GlRenderer::setFaceWeights(const float* weights, int count) {
    if (!supportsFaceAnimation()) return false;
    bool changed = false;
    for (int i = 0; i < kFaceChannels; ++i) {
        const float w = (weights && i < count && std::isfinite(weights[i])) ? weights[i] : 0.0f;
        if (w != faceWeights_[i]) { faceWeights_[i] = w; changed = true; }
    }
    if (changed) faceDirty_ = true;
    /* Live Vampire Rage shader scalar (0..1) driven automatically from feral snarl ARKit weights
       (browDown[0,1] + noseSneer[49,50] + lip snarl[33,34,47,48] + jawOpen[24]). Normal human
       expressions stay at 0.0 while Vampire Rage smoothly ramps 0.0 -> 1.0 at 60 FPS! */
    auto smooth01 = [](float e0, float e1, float x) {
        const float t = std::max(0.0f, std::min(1.0f, (x - e0) / (e1 - e0)));
        return t * t * (3.0f - 2.0f * t);
    };
    const float browDown = 0.5f * (faceWeights_[0] + faceWeights_[1]);
    const float jawOpen  = faceWeights_[24];
    const float lowerLip = 0.5f * (faceWeights_[33] + faceWeights_[34]);
    const float upperLip = 0.5f * (faceWeights_[47] + faceWeights_[48]);
    const float sneer    = 0.5f * (faceWeights_[49] + faceWeights_[50]);
    faceRage_ = smooth01(0.45f, 0.90f, sneer)
              * smooth01(0.45f, 0.90f, browDown)
              * smooth01(0.30f, 0.78f, 0.45f * upperLip + 0.30f * lowerLip + 0.25f * jawOpen);
    return true;
}

bool GlRenderer::setPoseOverride(const float* eulerDeg3PerJoint, int jointCount,
                                 const float* hipsOffset3, const float* ikChains20) {
    if ((!eulerDeg3PerJoint || jointCount <= 0) && !hipsOffset3 && !ikChains20) {
        poseOverrideActive_ = false;
        poseEulerDeg_.clear();
        poseJointCount_ = 0;
        poseHasHipsOffset_ = false;
        poseHasIk_ = false;
        return true;
    }
    if (!engine_ || !supportsSkinnedPlayback()) return false;
    const int skinJoints = af_engine_skin_joint_count(engine_);
    if (skinJoints <= 0 || skinJoints > kMaxSkinJoints) return false;
    leaveCpuClip();

    if (eulerDeg3PerJoint && jointCount > 0) {
        poseJointCount_ = std::min(jointCount, kMaxSkinJoints);
        poseEulerDeg_.assign(eulerDeg3PerJoint, eulerDeg3PerJoint + static_cast<size_t>(poseJointCount_) * 3u);
    } else {
        poseJointCount_ = 0;
        poseEulerDeg_.clear();
    }

    if (hipsOffset3) {
        poseHipsOffset_[0] = hipsOffset3[0];
        poseHipsOffset_[1] = hipsOffset3[1];
        poseHipsOffset_[2] = hipsOffset3[2];
        poseHasHipsOffset_ = true;
    } else {
        poseHasHipsOffset_ = false;
    }

    if (ikChains20) {
        std::memcpy(poseIkChains_, ikChains20, sizeof(poseIkChains_));
        poseHasIk_ = true;
    } else {
        poseHasIk_ = false;
    }

    poseOverrideActive_ = (poseJointCount_ > 0) || poseHasHipsOffset_ || poseHasIk_;
    return true;
}

/* Packs the kernels the present weights need and uploads them: at most 4 kB, and only when a
   weight has changed. */
void GlRenderer::updateFace() {
    if (!faceDirty_ || !faceUbo_) return;
    faceDirty_ = false;
    /* The engine lays the block out (box, count, kernels); a host test runs the shader's own
       afFaceDelta() on exactly these floats. With no engine or no face rig it is all zeros. */
    const int kernels = std::max(0, af_engine_pack_face_block(engine_, faceWeights_, kFaceChannels, faceBlock_.data(), kMaxFaceKernels));
    glBindBuffer(GL_UNIFORM_BUFFER, faceUbo_);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, GLsizeiptr(static_cast<size_t>(12 + kernels * 16) * sizeof(float)), faceBlock_.data());
    glBindBuffer(GL_UNIFORM_BUFFER, 0);
    glBindBufferBase(GL_UNIFORM_BUFFER, kFaceBinding, faceUbo_);
    faceKernels_ = kernels;
}

void GlRenderer::updateAnimation(float deltaSeconds) {
    if (!engine_) return;
    updateFace();
    if (player_.active() || poseOverrideActive_) {
        updateSkinnedAnimation(deltaSeconds);
        return;
    }
    if (skinActive_) uploadSkinBlock(false);     /* the player was reset: pass the vertices through */
    if (clip_ < 0) return;
    cpuPosed_ = true;
    const float duration = af_engine_clip_duration(engine_, clip_);
    if (duration <= 0.0f) return;
    clipTime_ += deltaSeconds * clipSpeed_;
    if (clipLoop_) {
        clipTime_ = std::fmod(clipTime_, duration);
        if (clipTime_ < 0.0f) clipTime_ += duration;
    } else if (clipTime_ > duration) {
        clipTime_ = duration;
    }
    if (af_engine_apply_clip(engine_, clip_, clipTime_) == AF_OK) meshDirty_ = true;
}

void GlRenderer::setClip(int clip, float speed, bool loop) {
    /* The CPU path and the skinned path must not both move the figure. */
    if (player_.active()) {
        player_.stop();
        uploadSkinBlock(false);
    }
    if (clip >= 0) cpuPosed_ = true;
    clip_ = clip;
    clipSpeed_ = speed;
    clipLoop_ = loop;
    clipTime_ = 0.0f;
    if (engine_ && clip_ >= 0 && af_engine_apply_clip(engine_, clip_, 0.0f) == AF_OK) meshDirty_ = true;
}

/* ============================================================================================
 *  Draw
 * ============================================================================================ */
void GlRenderer::selectFrameLod() {
    lodSelection_ = AvatarLodSelection{};
    if (!engine_ || !geometryValid_ || vertexCount_ <= 0 || indexCount_ <= 0) return;
    const af_submesh* submeshes = af_engine_submeshes(engine_);
    const int n = af_engine_submesh_count(engine_);
    const bool debugMagenta = options_.debugMagenta;
    if (lodReady_ && lodIndexIbo_ != 0 && !debugMagenta && avatarLods_.levelCount() > 1 &&
        avatarLods_.areasValid() && submeshes != nullptr && n > 0) {
        /* The REST bounds, not scene_.modelMin/modelMax: those are widened by 0.60 m on X and Z
           when skinning is active to keep posed limbs inside the frustum test, which would
           move the measured centre and shorten the view distance. */
        float restMin[3], restMax[3];
        bool hasRestBounds = false;
        modelBounds(engine_, restMin, restMax, &hasRestBounds);
        const float extent = hasRestBounds
            ? std::max(restMax[0] - restMin[0], std::max(restMax[1] - restMin[1], restMax[2] - restMin[2]))
            : 0.0f;
        if (hasRestBounds && extent > 1e-3f) {
            const float cx = 0.5f * (restMin[0] + restMax[0]);
            const float cy = 0.5f * (restMin[1] + restMax[1]);
            const float cz = 0.5f * (restMin[2] + restMax[2]);
            const float dx = cx - scene_.eye.x, dy = cy - scene_.eye.y, dz = cz - scene_.eye.z;
            const float viewDistance = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (std::isfinite(viewDistance) && viewDistance > 0.0f) {
                AvatarLodScreenMetrics metrics[kAvatarLodLevels];
                const int levels = avatarLods_.levelCount();
                bool allMeasured = true;
                for (int level = 0; level < levels && level < kAvatarLodLevels; ++level) {
                    metrics[level].viewportHeightPx = static_cast<float>(surfaceHeight_);
                    metrics[level].fovDeg = camera_.fovDeg;
                    metrics[level].viewDistanceM = viewDistance;
                    metrics[level].meanTriAreaM2 = avatarLods_.meanTriangleAreaM2(level);
                    if (!(metrics[level].meanTriAreaM2 > 0.0f)) allMeasured = false;
                }
                if (allMeasured && levels > 0 && levels <= kAvatarLodLevels) {
                    lodSelection_ = selectAvatarLodByScreenDensity(
                        metrics, levels, lastLodLevel_, kAvatarLodPixelEdgeTarget, kAvatarLodHysteresis);
                }
            }
        }
    }
    const bool useLodIndices = lodReady_ && lodIndexIbo_ != 0 && !debugMagenta && lodSelection_.measured;
    if (useLodIndices) lastLodLevel_ = lodSelection_.level;
    if (useLodIndices != lodSelectionLogged_ || lodSelection_.level != lodSelectionLoggedLevel_) {
        AF_GL_LOGI("Avatar LOD selected: level=%d of %d sourceTriangles=%d drawnTriangles=%d "
                   "pixelEdge=%.3f target=%.3f distance=%.3fm viewportH=%d fov=%.1f measured=%d",
                   lodSelection_.level, avatarLods_.levelCount(), indexCount_ / 3,
                   avatarLods_.triangleCount(lodSelection_.level), lodSelection_.pixelEdge,
                   lodSelection_.pixelEdgeTarget, camera_.distance, surfaceHeight_, camera_.fovDeg,
                   lodSelection_.measured ? 1 : 0);
        lodSelectionLogged_ = useLodIndices;
        lodSelectionLoggedLevel_ = lodSelection_.level;
    }
}

void GlRenderer::drawShadowPass() {
    if (!options_.enableShadows || !engine_ || !geometryValid_ || indexCount_ == 0) return;
    const int size = options_.shadowMapSize;
    glBindFramebuffer(GL_FRAMEBUFFER, shadowFbo_);
    glViewport(0, 0, size, size);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glClear(GL_DEPTH_BUFFER_BIT);

    /* Slope-scaled bias in ES via glPolygonOffset paired with the shader's normal-scaled bias. */
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(1.8f, 2.5f);
    glUseProgram(shadowProgram_);
    glBindVertexArray(avatarVao_);
    glBindBuffer(GL_ARRAY_BUFFER, vertexVbo_);

    /* Render the EXACT same LOD level into the shadow map that drawForwardPass() shades.
       Drawing a coarser shadow LOD against a finer forward LOD caused 4-10 mm chordal triangle
       protrusions through curved skin that cast polygonal self-shadow blotches across torso/limbs. */
    const bool useShadowLod = lodReady_ && lodIndexIbo_ != 0 && !options_.debugMagenta &&
                              lodSelection_.measured && lodSelection_.level > 0 &&
                              lodSelection_.level < avatarLods_.levelCount();
    if (useShadowLod) {
        const auto& shadowRanges = avatarLods_.level(lodSelection_.level).submeshes;
        const af_submesh* submeshes = af_engine_submeshes(engine_);
        const int submeshCount = af_engine_submesh_count(engine_);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, lodIndexIbo_);
        for (int i = 0; i < submeshCount && static_cast<size_t>(i) < shadowRanges.size(); ++i) {
            if (submeshes && isCorneaRegion(submeshes[i].region)) continue;
            const AvatarLodRange& range = shadowRanges[static_cast<size_t>(i)];
            if (range.indexCount == 0 || range.indexCount % 3 != 0) continue;
            if (range.firstIndex > avatarLods_.indices().size() ||
                range.indexCount > avatarLods_.indices().size() - range.firstIndex) {
                AF_GL_LOGE("Shadow LOD range rejected: submesh=%d first=%u count=%u total=%zu",
                           i, range.firstIndex, range.indexCount, avatarLods_.indices().size());
                continue;
            }
            glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(range.indexCount), GL_UNSIGNED_INT,
                           reinterpret_cast<const void*>(static_cast<uintptr_t>(range.firstIndex) * sizeof(uint32_t)));
            ++drawCalls_;
        }
    } else {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexIbo_);
        const af_submesh* submeshes = af_engine_submeshes(engine_);
        const int submeshCount = af_engine_submesh_count(engine_);
        if (submeshes && submeshCount > 0) {
            for (int i = 0; i < submeshCount; ++i) {
                if (isCorneaRegion(submeshes[i].region)) continue;
                if (submeshes[i].index_offset < 0 || submeshes[i].index_count <= 0) continue;
                glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(submeshes[i].index_count), GL_UNSIGNED_INT,
                               reinterpret_cast<const void*>(static_cast<uintptr_t>(submeshes[i].index_offset) * sizeof(uint32_t)));
                ++drawCalls_;
            }
        } else {
            glDrawElements(GL_TRIANGLES, indexCount_, GL_UNSIGNED_INT, nullptr);
            ++drawCalls_;
        }
    }
    glDisable(GL_POLYGON_OFFSET_FILL);
}

void GlRenderer::drawForwardPass() {
    const int frame = int(stats_.frames % 2);
    glBindFramebuffer(GL_FRAMEBUFFER, msaaFbo_);
    glViewport(0, 0, surfaceWidth_, surfaceHeight_);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    if (transparentClear_) {
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    } else {
        glClearColor(0.024f, 0.028f, 0.036f, 1.0f);
    }
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    glBindBufferRange(GL_UNIFORM_BUFFER, 0, cameraUbo_, GLintptr(frame) * cameraStride_, sizeof(CameraUbo));

    const GLboolean cullingWasEnabled = glIsEnabled(GL_CULL_FACE);
    const bool debugMagenta = options_.debugMagenta;

    /* ---- studio ground ---- */
    if (!debugMagenta && options_.groundPlane && !transparentClear_ && engine_ && vertexCount_ > 0) {
        glUseProgram(groundProgram_);
        glBindVertexArray(groundVao_);
        glBindBuffer(GL_ARRAY_BUFFER, groundVbo_);
        glBindBufferRange(GL_UNIFORM_BUFFER, 1, materialUbo_,
                          GLintptr(materialCount_) * materialStride_, sizeof(MaterialUbo));
        glActiveTexture(GL_TEXTURE5);
        glBindTexture(GL_TEXTURE_2D, shadowTexture_);
        glActiveTexture(GL_TEXTURE0);
        /* The ground quad strip winds clockwise from above; match Vulkan's VK_CULL_MODE_NONE. */
        glDisable(GL_CULL_FACE);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        if (cullingWasEnabled) glEnable(GL_CULL_FACE);
        ++drawCalls_;
    }

    /* ---- the avatar: one draw per submesh so each gets its own material block ---- */
    const bool avatarDrawable = engine_ && geometryValid_ && vertexCount_ > 0 && indexCount_ > 0;
    if (!avatarDrawable && stats_.frames % 120 == 0) {
        AF_GL_LOGW("Avatar draw skipped: engine=%d geometryValid=%d uploadedVerts=%d uploadedIndices=%d "
                   "engineVerts=%d engineIndices=%d sceneHasModel=%d",
                   engine_ ? 1 : 0, geometryValid_ ? 1 : 0, vertexCount_, indexCount_,
                   engine_ ? af_engine_vertex_count(engine_) : 0,
                   engine_ ? af_engine_index_count(engine_) : 0,
                   scene_.hasModel ? 1 : 0);
    }
    if (avatarDrawable) {
        const GLuint avatarProgram = debugMagenta ? debugMagentaProgram_ : forwardProgram_;
        if (!avatarProgram) {
            AF_GL_LOGE("Avatar draw aborted: selected shader program is zero");
            return;
        }
        glUseProgram(avatarProgram);
        if (debugMagenta) {
            glDisable(GL_CULL_FACE);
            AF_GL_LOGW("DEBUG_MAGENTA active: avatar PBR, textures, material UBO and culling bypassed");
        }
        glBindVertexArray(avatarVao_);
        glBindBuffer(GL_ARRAY_BUFFER, vertexVbo_);

        if (!debugMagenta) {
            for (int slot = 0; slot < AF_TEX_COUNT; ++slot) {
                glActiveTexture(GL_TEXTURE0 + slot);
                glBindTexture(GL_TEXTURE_2D, atlasTexture_[slot]);
            }
            glActiveTexture(GL_TEXTURE5);
            glBindTexture(GL_TEXTURE_2D, shadowTexture_);
            glActiveTexture(GL_TEXTURE0);
        }

        const af_submesh* submeshes = af_engine_submeshes(engine_);
        const int n = af_engine_submesh_count(engine_);

        /* lodSelection_ was computed at the start of the frame by selectFrameLod() so both
           drawShadowPass() and drawForwardPass() draw the identical LOD mesh. */
        const bool useLodIndices = lodReady_ && lodIndexIbo_ != 0 && !debugMagenta && lodSelection_.measured;
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, useLodIndices ? lodIndexIbo_ : indexIbo_);
        const int drawCount = visibilityReady_ ? static_cast<int>(visibility_.size()) : n;
        /* Two-pass forward draw: pass 0 draws opaque anatomy/sclera/iris/hair cards with depth
           writes on; pass 1 composites the transparent wet corneal dome shells with premultiplied
           alpha blending and depth writes disabled so catchlights float cleanly above the iris. */
        const int passCount = debugMagenta ? 1 : 2;
        for (int pass = 0; pass < passCount; ++pass) {
            const bool corneaPass = (pass == 1);
            if (corneaPass) {
                glEnable(GL_BLEND);
                glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
                glDepthMask(GL_FALSE);
            }
            for (int draw = 0; draw < drawCount; ++draw) {
                const af_scene_draw* visibleItem = visibilityReady_ ? &visibility_[static_cast<size_t>(draw)] : nullptr;
                const int i = visibleItem ? visibleItem->instance : draw;
                if (i < 0 || i >= n) continue;
                const af_submesh& sm = submeshes[i];
                const bool isCornea = isCorneaRegion(sm.region);
                if (!debugMagenta && isCornea != corneaPass) continue;
                size_t drawIndexOffset = visibleItem ? static_cast<size_t>(visibleItem->index_offset)
                                                      : static_cast<size_t>(sm.index_offset < 0 ? 0 : sm.index_offset);
                size_t drawIndexCount = visibleItem ? static_cast<size_t>(visibleItem->index_count)
                                                    : static_cast<size_t>(sm.index_count < 0 ? 0 : sm.index_count);
                if (!corneaPass && useLodIndices && avatarLods_.levelCount() > 1 &&
                    static_cast<size_t>(i) < avatarLods_.level(0).submeshes.size() && sm.index_count >= 768 &&
                    !isProtectedDetailRegion(sm.region)) {
                    /* Use the avatar-wide screen-density LOD level chosen above so adjacent scalp
                       and body submeshes never step independently, while protecting delicate eye
                       and hair/brow/lash card geometry at LOD0. */
                    const auto& ranges = avatarLods_.level(lodSelection_.level).submeshes;
                    if (static_cast<size_t>(i) < ranges.size() && ranges[static_cast<size_t>(i)].indexCount > 0) {
                        drawIndexOffset = ranges[static_cast<size_t>(i)].firstIndex;
                        drawIndexCount = ranges[static_cast<size_t>(i)].indexCount;
                    }
                } else if (useLodIndices && avatarLods_.levelCount() > 0 &&
                           static_cast<size_t>(i) < avatarLods_.level(0).submeshes.size()) {
                    const auto& ranges = avatarLods_.level(0).submeshes;
                    if (ranges[static_cast<size_t>(i)].indexCount > 0) {
                        drawIndexOffset = ranges[static_cast<size_t>(i)].firstIndex;
                        drawIndexCount = ranges[static_cast<size_t>(i)].indexCount;
                    }
                }
                /* Re-check immediately before converting the element offset to a byte pointer.
                   Validate against avatarLods_.indices().size() when lodIndexIbo_ is bound so
                   coarser LOD1/LOD2 streams appended after LOD0 are not falsely rejected. */
                const size_t elementBound = useLodIndices ? avatarLods_.indices().size()
                                                          : static_cast<size_t>(indexCount_);
                if (sm.index_offset < 0 || sm.index_count < 0 ||
                    drawIndexOffset > elementBound ||
                    drawIndexCount > elementBound - drawIndexOffset) {
                    geometryValid_ = false;
                    std::fprintf(stderr, "[AvatarForge] skipped invalid submesh draw range %d\n", i);
                    continue;
                }
                if (!debugMagenta) {
                    if (sm.region < 0 || isHairCardRegion(sm.region)) {
                        glDisable(GL_CULL_FACE);
                    } else if (cullingWasEnabled) {
                        glEnable(GL_CULL_FACE);
                    }
                    glBindBufferRange(GL_UNIFORM_BUFFER, 1, materialUbo_, GLintptr(i) * materialStride_,
                                      sizeof(MaterialUbo));
                }
                const size_t byteOffset = drawIndexOffset * sizeof(uint32_t);
                if (!drawDumpLogged_) {
                    AF_GL_LOGI("DrawElements submesh=%d mode=TRIANGLES count=%d indexType=UNSIGNED_INT indexOffset=%d byteOffset=%zu vertexRange=[%d,%d)",
                               i, sm.index_count, sm.index_offset, byteOffset, sm.vertex_offset,
                               sm.vertex_offset + sm.vertex_count);
                    drawDumpLogged_ = true;
                }
                GLenum preDrawError = GL_NO_ERROR;
                for (int drain = 0; drain < 16; ++drain) {
                    const GLenum pending = glGetError();
                    if (pending == GL_NO_ERROR) break;
                    if (preDrawError == GL_NO_ERROR) preDrawError = pending;
                }
                if (preDrawError != GL_NO_ERROR) {
                    if (preDrawError != lastDrawError_ || stats_.frames % 120 == 0) {
                        AF_GL_LOGE("GLES state error before avatar draw: error=0x%x submesh=%d frame=%llu",
                                   static_cast<unsigned int>(preDrawError), i,
                                   static_cast<unsigned long long>(stats_.frames));
                    }
                    lastDrawError_ = preDrawError;
                    noteFrameGlError(preDrawError);
                    ++stats_.failedDrawCalls;
                    continue;
                }
                glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(drawIndexCount), GL_UNSIGNED_INT,
                               reinterpret_cast<const void*>(byteOffset));
                const GLenum drawError = glGetError();
                if (drawError != GL_NO_ERROR) {
                    if (drawError != lastDrawError_ || stats_.frames % 120 == 0) {
                        AF_GL_LOGE("glDrawElements failed: error=0x%x submesh=%d count=%d offset=%d vao=%d",
                                   static_cast<unsigned int>(drawError), i, sm.index_count, sm.index_offset,
                                   static_cast<int>(avatarVao_));
                    }
                    lastDrawError_ = drawError;
                    noteFrameGlError(drawError);
                    ++stats_.failedDrawCalls;
                    continue;
                }
                lastDrawError_ = GL_NO_ERROR;
                ++drawCalls_;
                triangles_ += static_cast<int>(drawIndexCount / 3);
            }
            if (corneaPass) {
                glDepthMask(GL_TRUE);
                glDisable(GL_BLEND);
            }
        }
        if (cullingWasEnabled) glEnable(GL_CULL_FACE);
    }

    /* ---- skeleton overlay ---- */
    if (skeletonVisible_ && lineVertexCount_ >= 2) {
        glUseProgram(lineProgram_);
        glBindVertexArray(lineVao_);
        glBindBuffer(GL_ARRAY_BUFFER, lineVbo_);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        glDepthMask(GL_FALSE);
        glDrawArrays(GL_LINES, 0, GLsizei(lineVertexCount_));
        glDepthMask(GL_TRUE);
        glDisable(GL_BLEND);
        ++drawCalls_;
    }

    /* ---- resolve the MSAA buffer into the HDR texture ---- */
    glBindFramebuffer(GL_READ_FRAMEBUFFER, msaaFbo_);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, hdrFbo_);
    glBlitFramebuffer(0, 0, surfaceWidth_, surfaceHeight_, 0, 0, surfaceWidth_, surfaceHeight_,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void GlRenderer::drawBloom() {
    if (bloomLevels_ <= 0) return;
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_BLEND);
    glBindVertexArray(emptyVao_);

    for (int i = 0; i < bloomLevels_; ++i) {
        glBindFramebuffer(GL_FRAMEBUFFER, bloomFbo_[i]);
        glViewport(0, 0, bloomWidth_[i], bloomHeight_[i]);
        glUseProgram(bloomDownProgram_);
        glActiveTexture(GL_TEXTURE6);
        glBindTexture(GL_TEXTURE_2D, (i == 0) ? hdrTexture_ : bloomTexture_[i - 1]);
        glBindBufferRange(GL_UNIFORM_BUFFER, 2, postUbo_, GLintptr(i) * postStride_, sizeof(PostUbo));
        glDrawArrays(GL_TRIANGLES, 0, 3);
        ++drawCalls_;
    }
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    for (int i = 0; i + 1 < bloomLevels_; ++i) {
        glBindFramebuffer(GL_FRAMEBUFFER, bloomFbo_[i]);
        glViewport(0, 0, bloomWidth_[i], bloomHeight_[i]);
        glUseProgram(bloomUpProgram_);
        glActiveTexture(GL_TEXTURE6);
        glBindTexture(GL_TEXTURE_2D, bloomTexture_[i + 1]);
        glBindBufferRange(GL_UNIFORM_BUFFER, 2, postUbo_, GLintptr(bloomLevels_ + i) * postStride_,
                          sizeof(PostUbo));
        glDrawArrays(GL_TRIANGLES, 0, 3);
        ++drawCalls_;
    }
    glDisable(GL_BLEND);
}

void GlRenderer::drawComposite() {
    drawCompositeTo(0);
}

void GlRenderer::drawCompositeTo(GLuint targetFbo) {
    glBindFramebuffer(GL_FRAMEBUFFER, targetFbo);
    glViewport(0, 0, surfaceWidth_, surfaceHeight_);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_BLEND);
    glBindVertexArray(emptyVao_);
    glUseProgram(compositeProgram_);
    glActiveTexture(GL_TEXTURE6);
    glBindTexture(GL_TEXTURE_2D, hdrTexture_);
    glActiveTexture(GL_TEXTURE7);
    glBindTexture(GL_TEXTURE_2D, bloomLevels_ > 0 ? bloomTexture_[0] : hdrTexture_);
    glActiveTexture(GL_TEXTURE0);
    glBindBufferRange(GL_UNIFORM_BUFFER, 2, postUbo_, GLintptr(2 * bloomLevels_) * postStride_,
                      sizeof(PostUbo));
    glDrawArrays(GL_TRIANGLES, 0, 3);
    ++drawCalls_;
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    if (targetFbo == 0) {
        /* The window's default framebuffer has no depth; restore the state the next frame expects. */
        glClear(GL_DEPTH_BUFFER_BIT);
    }
}

bool GlRenderer::captureOffscreenRgba(int width, int height, bool transparentCutout,
                                      float deltaSeconds, std::vector<uint8_t>* outRgbaTopDown) {
    if (!outRgbaTopDown || contextLost_ || display_ == EGL_NO_DISPLAY || context_ == EGL_NO_CONTEXT) {
        return false;
    }
    const int targetW = std::max(64, std::min(2048, width));
    const int targetH = std::max(64, std::min(2048, height));

    if (eglGetCurrentContext() != context_) {
        if (eglMakeCurrent(display_, surface_, surface_, context_) != EGL_TRUE) {
            return false;
        }
    }

    if (targetsDirty_) {
        targetsDirty_ = false;
        destroyTargets();
        std::string err;
        if (!createTargets(&err)) return false;
        activeTargetOptions_ = options_;
    }

    if (targetW != surfaceWidth_ || targetH != surfaceHeight_) {
        if (!resize(targetW, targetH)) return false;
    }

    if (captureFbo_ == 0 || captureTexture_ == 0 || captureWidth_ != targetW || captureHeight_ != targetH) {
        if (captureFbo_) { glDeleteFramebuffers(1, &captureFbo_); captureFbo_ = 0; }
        if (captureTexture_) { glDeleteTextures(1, &captureTexture_); captureTexture_ = 0; }
        if (!makeFramebufferWithTexture(&captureFbo_, &captureTexture_, targetW, targetH,
                                        GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, false)) {
            return false;
        }
        captureWidth_ = targetW;
        captureHeight_ = targetH;
    }

    const bool prevSkeleton = skeletonVisible_;
    if (transparentCutout) skeletonVisible_ = false;
    transparentClear_ = transparentCutout;

    stats_.frames++;
    drawCalls_ = 0;
    triangles_ = 0;
    updateAnimation(deltaSeconds);
    updateScene(deltaSeconds);
    ensureGeometryBuffers();
    selectFrameLod();
    drawShadowPass();
    drawForwardPass();
    drawBloom();
    drawCompositeTo(captureFbo_);

    transparentClear_ = false;
    skeletonVisible_ = prevSkeleton;

    const size_t rowBytes = static_cast<size_t>(targetW) * 4u;
    std::vector<uint8_t> bottomUp(rowBytes * static_cast<size_t>(targetH));
    glBindFramebuffer(GL_FRAMEBUFFER, captureFbo_);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, targetW, targetH, GL_RGBA, GL_UNSIGNED_BYTE, bottomUp.data());
    const GLenum readErr = glGetError();
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (readErr != GL_NO_ERROR) {
        return false;
    }

    outRgbaTopDown->resize(rowBytes * static_cast<size_t>(targetH));
    for (int y = 0; y < targetH; ++y) {
        const uint8_t* srcRow = bottomUp.data() + static_cast<size_t>(targetH - 1 - y) * rowBytes;
        uint8_t* dstRow = outRgbaTopDown->data() + static_cast<size_t>(y) * rowBytes;
        std::memcpy(dstRow, srcRow, rowBytes);
    }
    return true;
}

void GlRenderer::renderFrame(float deltaSeconds) {
    const std::chrono::steady_clock::time_point frameStart = std::chrono::steady_clock::now();
    frameGlError_ = GL_NO_ERROR;
    stats_.framePresented = false;
    stats_.readbackValid = false;
    stats_.readbackNonBlackPixels = 0;
    stats_.readbackWidth = 0;
    stats_.readbackHeight = 0;
    stats_.glError = 0;
    stats_.eglError = 0;
    verificationPixels_.clear();
    if (contextLost_ || display_ == EGL_NO_DISPLAY) return;
    if (targetsDirty_) {
        targetsDirty_ = false;
        const RendererOptions rollback = activeTargetOptions_;
        destroyTargets();
        std::string error;
        if (createTargets(&error)) {
            activeTargetOptions_ = options_;
        } else {
            /* A quality transition is never allowed to turn a valid frame into an empty stage.
               Clean partial allocations and reconstruct the last known-good target set in the same
               frame. Only a lost EGL context may stop drawing. */
            destroyTargets();
            options_ = rollback;
            std::string rollbackError;
            if (!createTargets(&rollbackError)) {
                contextLost_ = true;
                return;
            }
            activeTargetOptions_ = options_;
        }
    }

    stats_.frames++;
    /* frameMs/fps are measured from successful presents at the end of this function. They used to
       be an exponential average of the caller's deltaSeconds seeded from zero, which reported
       thousands of FPS on the first frames and could never exceed the caller's clamp. */
    drawCalls_ = 0;
    triangles_ = 0;

    /* A resize between frames walks the whole target set; the window surface itself is resized by
       the compositor and picked up through eglQuerySurface. */
    int w = 0, h = 0;
    eglQuerySurface(display_, surface_, EGL_WIDTH, &w);
    eglQuerySurface(display_, surface_, EGL_HEIGHT, &h);
    if (w > 0 && h > 0 && (w != surfaceWidth_ || h != surfaceHeight_)) {
        if (!resize(w, h)) return;
    }

    /* Deform first: updateScene derives camera bounds and clipping planes from the live mesh. */
    updateAnimation(deltaSeconds);
    updateScene(deltaSeconds);
    ensureGeometryBuffers();

    stats_.nearPlane = scene_.nearPlane;
    stats_.farPlane = scene_.farPlane;
    stats_.minViewDepth = std::numeric_limits<float>::infinity();
    stats_.maxViewDepth = -std::numeric_limits<float>::infinity();
    int outsidePlane[6] = {0, 0, 0, 0, 0, 0};
    stats_.outsideCorners = 0;
    stats_.firstOutsideCorner = -1;
    stats_.firstOutsideViewX = stats_.firstOutsideViewY = stats_.firstOutsideViewZ = 0.0f;
    stats_.boundsAllCornersInDepthRange = scene_.hasModel;
    if (scene_.hasModel) {
        for (int corner = 0; corner < 8; ++corner) {
            const float x = (corner & 1) ? scene_.modelMax[0] : scene_.modelMin[0];
            const float y = (corner & 2) ? scene_.modelMax[1] : scene_.modelMin[1];
            const float z = (corner & 4) ? scene_.modelMax[2] : scene_.modelMin[2];
            const float* v = scene_.camera.view;
            const float vx = v[0]*x + v[4]*y + v[8]*z + v[12];
            const float vy = v[1]*x + v[5]*y + v[9]*z + v[13];
            const float vz = v[2]*x + v[6]*y + v[10]*z + v[14];
            const float depth = -vz;
            const bool depthInside = depth >= scene_.nearPlane && depth <= scene_.farPlane;
            stats_.boundsAllCornersInDepthRange = stats_.boundsAllCornersInDepthRange && depthInside;
            stats_.minViewDepth = std::min(stats_.minViewDepth, depth);
            stats_.maxViewDepth = std::max(stats_.maxViewDepth, depth);
            const float* m = scene_.camera.viewProj;
            const float cx = m[0]*x + m[4]*y + m[8]*z + m[12];
            const float cy = m[1]*x + m[5]*y + m[9]*z + m[13];
            const float cz = m[2]*x + m[6]*y + m[10]*z + m[14];
            const float cw = m[3]*x + m[7]*y + m[11]*z + m[15];
            if (cx < -cw) ++outsidePlane[0];
            if (cx >  cw) ++outsidePlane[1];
            if (cy < -cw) ++outsidePlane[2];
            if (cy >  cw) ++outsidePlane[3];
            if (cz < -cw) ++outsidePlane[4];
            if (cz >  cw) ++outsidePlane[5];
            const bool cornerOutside = !depthInside || cx < -cw || cx > cw || cy < -cw || cy > cw || cz < -cw || cz > cw;
            if (cornerOutside) {
                if (stats_.firstOutsideCorner < 0) {
                    stats_.firstOutsideCorner = corner;
                    stats_.firstOutsideViewX = vx;
                    stats_.firstOutsideViewY = vy;
                    stats_.firstOutsideViewZ = vz;
                }
                ++stats_.outsideCorners;
            }
        }
        bool rejectedByPlane = false;
        for (int count : outsidePlane) rejectedByPlane = rejectedByPlane || count == 8;
        const bool depthOverlap = stats_.maxViewDepth >= scene_.nearPlane &&
                                  stats_.minViewDepth <= scene_.farPlane;
        stats_.boundsInFrustum = !rejectedByPlane && depthOverlap &&
                                 std::isfinite(stats_.minViewDepth) &&
                                 std::isfinite(stats_.maxViewDepth);
    } else {
        stats_.boundsInFrustum = false;
        stats_.boundsAllCornersInDepthRange = false;
    }

    selectFrameLod();
    drawShadowPass();
    drawForwardPass();
    drawBloom();
    drawComposite();

    /* Deterministic test readback happens from the final default framebuffer, before presentation. */
    if (options_.verifyFramePixels) {
        glFinish();
        GLenum drawError = GL_NO_ERROR;
        for (GLenum err = glGetError(); err != GL_NO_ERROR; err = glGetError()) {
            if (drawError == GL_NO_ERROR) drawError = err;
        }
        stats_.glError = static_cast<int>(drawError);
        noteFrameGlError(drawError);
        if (drawError == GL_NO_ERROR && surfaceWidth_ > 0 && surfaceHeight_ > 0) {
            const size_t pixelCount = static_cast<size_t>(surfaceWidth_) * static_cast<size_t>(surfaceHeight_);
            verificationPixels_.resize(pixelCount * 4u);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glReadPixels(0, 0, surfaceWidth_, surfaceHeight_, GL_RGBA, GL_UNSIGNED_BYTE,
                         verificationPixels_.data());
            const GLenum readError = glGetError();
            if (readError == GL_NO_ERROR) {
                /* Count geometry against the sampled clear colour, not against pure black.
                   The renderer's dark blue-grey clear colour is itself above RGB 10. */
                const size_t cornerIndices[4] = {
                    0u,
                    static_cast<size_t>(surfaceWidth_ - 1),
                    static_cast<size_t>(surfaceHeight_ - 1) * static_cast<size_t>(surfaceWidth_),
                    pixelCount - 1u
                };
                uint8_t cornerR[4], cornerG[4], cornerB[4];
                for (int corner = 0; corner < 4; ++corner) {
                    const uint8_t* px = &verificationPixels_[cornerIndices[corner] * 4u];
                    cornerR[corner] = px[0];
                    cornerG[corner] = px[1];
                    cornerB[corner] = px[2];
                }
                std::sort(cornerR, cornerR + 4);
                std::sort(cornerG, cornerG + 4);
                std::sort(cornerB, cornerB + 4);
                const int backgroundR = (static_cast<int>(cornerR[1]) + cornerR[2]) / 2;
                const int backgroundG = (static_cast<int>(cornerG[1]) + cornerG[2]) / 2;
                const int backgroundB = (static_cast<int>(cornerB[1]) + cornerB[2]) / 2;
                int visible = 0;
                for (size_t i = 0; i < pixelCount; ++i) {
                    const uint8_t* px = &verificationPixels_[i * 4u];
                    const int dr = px[0] > backgroundR ? px[0] - backgroundR : backgroundR - px[0];
                    const int dg = px[1] > backgroundG ? px[1] - backgroundG : backgroundG - px[1];
                    const int db = px[2] > backgroundB ? px[2] - backgroundB : backgroundB - px[2];
                    const int maxDelta = std::max(dr, std::max(dg, db));
                    if (dr + dg + db >= 48 && maxDelta >= 16) ++visible;
                }
                stats_.readbackValid = true;
                stats_.readbackNonBlackPixels = visible;
                stats_.readbackWidth = surfaceWidth_;
                stats_.readbackHeight = surfaceHeight_;
            } else {
                stats_.glError = static_cast<int>(readError);
                noteFrameGlError(readError);
                verificationPixels_.clear();
            }
        }
    } else {
        /* Production path: one drain per frame so errors raised by the shadow, bloom and composite
           passes are counted too. The per-draw checks above only cover the avatar submeshes. The
           presentation contract is unchanged: this records errors, it does not veto the swap. */
        for (int drain = 0; drain < 16; ++drain) {
            const GLenum pending = glGetError();
            if (pending == GL_NO_ERROR) break;
            noteFrameGlError(pending);
        }
    }
    if (frameGlError_ != GL_NO_ERROR) {
        ++stats_.glErrorFrames;
        stats_.lastGlError = static_cast<int>(frameGlError_);
    }

    const std::chrono::steady_clock::time_point swapStart = std::chrono::steady_clock::now();
    const EGLBoolean swapped = eglSwapBuffers(display_, surface_);
    const std::chrono::steady_clock::time_point swapEnd = std::chrono::steady_clock::now();
    if (swapped != EGL_TRUE) {
        stats_.eglError = static_cast<int>(eglGetError());
        ++stats_.eglErrorFrames;
        if (stats_.eglError == EGL_CONTEXT_LOST || stats_.eglError == EGL_BAD_SURFACE) contextLost_ = true;
    } else {
        stats_.framePresented = stats_.glError == 0;
        if (stats_.framePresented) ++stats_.presentedFrames;
    }

    /* Measured timings. steady_clock only; see RendererStats. */
    const auto toMs = [](std::chrono::steady_clock::duration d) {
        return std::chrono::duration<float, std::milli>(d).count();
    };
    stats_.lastCpuMs = toMs(swapStart - frameStart);
    stats_.lastSwapMs = toMs(swapEnd - swapStart);
    stats_.lastFrameMs = stats_.lastCpuMs + stats_.lastSwapMs;
    stats_.cpuMs = stats_.cpuMs <= 0.0f ? stats_.lastCpuMs : stats_.cpuMs * 0.9f + stats_.lastCpuMs * 0.1f;
    if (stats_.framePresented) {
        if (havePresentTime_) {
            stats_.presentIntervalMs = toMs(swapEnd - lastPresentTime_);
            stats_.frameMs = stats_.frameMs <= 0.0f ? stats_.presentIntervalMs
                                                    : stats_.frameMs * 0.9f + stats_.presentIntervalMs * 0.1f;
            stats_.fps = stats_.frameMs > 0.001f ? 1000.0f / stats_.frameMs : 0.0f;
        }
        lastPresentTime_ = swapEnd;
        havePresentTime_ = true;
    }

    stats_.drawCalls = drawCalls_;
    stats_.triangles = triangles_;
    stats_.vertices = vertexCount_;
}

/* ============================================================================================
 *  Interface plumbing and teardown
 * ============================================================================================ */
void GlRenderer::setOptions(const RendererOptions& options) {
    const bool needsRebuild =
        options.msaaSamples != options_.msaaSamples ||
        options.enableShadows != options_.enableShadows ||
        (options.enableShadows && options.shadowMapSize != options_.shadowMapSize) ||
        options.enableBloom != options_.enableBloom ||
        (options.enableBloom && options.bloomLevels != options_.bloomLevels);
    options_ = options;
    if (needsRebuild && context_ != EGL_NO_CONTEXT) targetsDirty_ = true;
}

void GlRenderer::attachEngine(af_engine* engine) {
    engine_ = engine;
    if (sceneGraph_) {
        af_scene_bridge_destroy(sceneGraph_);
        sceneGraph_ = nullptr;
    }
    visibility_.clear();
    visibilityReady_ = false;
    meshDirty_ = true;
    if (lodIndexIbo_) { glDeleteBuffers(1, &lodIndexIbo_); lodIndexIbo_ = 0; }
    avatarLods_.clear(); lodReady_ = false;
    lodEngine_ = nullptr; lodVertices_ = nullptr; lodSourceIndices_ = nullptr; lodSubmeshes_ = nullptr;
    lodVertexCount_ = lodIndexCount_ = lodSubmeshCount_ = -1;
    atlasUploaded_ = false;
    vertexDumpLogged_ = false;
    cameraDumpLogged_ = false;
    drawDumpLogged_ = false;
    /* Another model: nothing of the last one's motion or expression carries over. The blocks on
       the GPU are brought in line by the next frame (updateAnimation). */
    player_.reset();
    std::memset(faceWeights_, 0, sizeof(faceWeights_));
    faceDirty_ = true;
    if (engine_ && context_ != EGL_NO_CONTEXT) {
        std::string error;
        uploadAtlas(&error);
        rebuildMaterialBlocks();
    }
}

void GlRenderer::invalidateMesh() { meshDirty_ = true; }

bool GlRenderer::resize(int width, int height) {
    if (context_ == EGL_NO_CONTEXT || width <= 0 || height <= 0) return false;
#ifndef __ANDROID__
    if (headlessPbuffer_ && (width != surfaceWidth_ || height != surfaceHeight_)) {
        const EGLint pbufAttribs[] = {EGL_WIDTH, width, EGL_HEIGHT, height, EGL_NONE};
        EGLSurface nextSurface = eglCreatePbufferSurface(display_, config_, pbufAttribs);
        if (nextSurface == EGL_NO_SURFACE) return false;
        if (!eglMakeCurrent(display_, nextSurface, nextSurface, context_)) {
            eglDestroySurface(display_, nextSurface);
            return false;
        }
        if (surface_ != EGL_NO_SURFACE) eglDestroySurface(display_, surface_);
        surface_ = nextSurface;
    }
#endif
    surfaceWidth_ = width;
    surfaceHeight_ = height;
    destroyTargets();
    std::string error;
    if (!createTargets(&error)) return false;
    activeTargetOptions_ = options_;
    return true;
}

void GlRenderer::destroyTargets() {
    auto dropFbo = [](GLuint* fbo, GLuint* tex) {
        if (*fbo) { glDeleteFramebuffers(1, fbo); *fbo = 0; }
        if (*tex) { glDeleteTextures(1, tex); *tex = 0; }
    };
    dropFbo(&hdrFbo_, &hdrTexture_);
    dropFbo(&shadowFbo_, &shadowTexture_);
    dropFbo(&captureFbo_, &captureTexture_);
    captureWidth_ = 0;
    captureHeight_ = 0;
    for (int i = 0; i < 5; ++i) dropFbo(&bloomFbo_[i], &bloomTexture_[i]);
    if (msaaFbo_) { glDeleteFramebuffers(1, &msaaFbo_); msaaFbo_ = 0; }
    if (msaaColorRb_) { glDeleteRenderbuffers(1, &msaaColorRb_); msaaColorRb_ = 0; }
    if (msaaDepthRb_) { glDeleteRenderbuffers(1, &msaaDepthRb_); msaaDepthRb_ = 0; }
    stats_.renderTargetBytes = 0;
}

void GlRenderer::destroyAll() {
    if (display_ != EGL_NO_DISPLAY && context_ != EGL_NO_CONTEXT) {
        const EGLBoolean madeCurrent = eglMakeCurrent(display_, surface_, surface_, context_);
        if (madeCurrent == EGL_TRUE) {
            destroyTargets();
            const GLuint programs[8] = {forwardProgram_, shadowProgram_, groundProgram_, lineProgram_,
                                        bloomDownProgram_, bloomUpProgram_, compositeProgram_,
                                        debugMagentaProgram_};
            for (GLuint p : programs) if (p) glDeleteProgram(p);
            const GLuint buffers[9] = {cameraUbo_, postUbo_, materialUbo_, vertexVbo_, indexIbo_, lodIndexIbo_, groundVbo_, skinUbo_, faceUbo_};
            for (GLuint b : buffers) if (b) glDeleteBuffers(1, &b);
            skinUbo_ = 0;
            faceUbo_ = 0;
            lodIndexIbo_ = 0;
            avatarLods_.clear();
            lodReady_ = false;
            lodEngine_ = nullptr; lodVertices_ = nullptr; lodSourceIndices_ = nullptr; lodSubmeshes_ = nullptr;
            lodVertexCount_ = lodIndexCount_ = lodSubmeshCount_ = -1;
            if (lineVbo_) glDeleteBuffers(1, &lineVbo_);
            for (int i = 0; i < AF_TEX_COUNT; ++i) if (atlasTexture_[i]) glDeleteTextures(1, &atlasTexture_[i]);
            const GLuint vaos[4] = {avatarVao_, groundVao_, emptyVao_, lineVao_};
            for (GLuint v : vaos) if (v) glDeleteVertexArrays(1, &v);
        } else {
            std::fprintf(stderr, "[AvatarForge] EGL teardown: make-current failed (0x%x); skipping GL deletes\n",
                         static_cast<unsigned int>(eglGetError()));
        }
        /* Unbind before destroying either EGL object. The render thread is the sole owner here. */
        if (eglGetCurrentContext() == context_) {
            if (eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) != EGL_TRUE) {
                std::fprintf(stderr, "[AvatarForge] EGL teardown: unbind failed (0x%x)\n",
                             static_cast<unsigned int>(eglGetError()));
            }
        }
    }
    if (sceneGraph_) {
        af_scene_bridge_destroy(sceneGraph_);
        sceneGraph_ = nullptr;
    }
    visibility_.clear();
    visibilityReady_ = false;
    if (display_ != EGL_NO_DISPLAY) {
        if (surface_ != EGL_NO_SURFACE && eglDestroySurface(display_, surface_) != EGL_TRUE) {
            std::fprintf(stderr, "[AvatarForge] EGL teardown: eglDestroySurface failed (0x%x)\n",
                         static_cast<unsigned int>(eglGetError()));
        }
        if (context_ != EGL_NO_CONTEXT && eglDestroyContext(display_, context_) != EGL_TRUE) {
            std::fprintf(stderr, "[AvatarForge] EGL teardown: eglDestroyContext failed (0x%x)\n",
                         static_cast<unsigned int>(eglGetError()));
        }
        eglTerminate(display_);
    }
    display_ = EGL_NO_DISPLAY;
    surface_ = EGL_NO_SURFACE;
    context_ = EGL_NO_CONTEXT;
}

GlRenderer::~GlRenderer() { destroyAll(); }

} /* namespace */

Renderer* createGlRenderer(ANativeWindow* window, const RendererOptions& options, std::string* error) {
    GlRenderer* r = new GlRenderer();
    if (!r->init(window, options, error)) {
        delete r;
        return nullptr;
    }
    return r;
}

} /* namespace af */

