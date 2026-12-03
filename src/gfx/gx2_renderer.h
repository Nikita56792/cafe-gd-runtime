#pragma once
// ─── GX2Renderer ──────────────────────────────────────────────────────────────
// Full hardware rendering backend for the Wii U GPU7.
//
// Replaces the SDL2 SDL_RenderGeometry path with direct GX2 draw calls:
//
//  ┌─────────────────────────────────────────────────────────────────┐
//  │ Old path (11 FPS)                                               │
//  │  per frame: alloc vector<SDL_Vertex>  → CPU painter-sort        │
//  │            → SDL_RenderGeometry (SDL GX2 wrapper overhead)      │
//  ├─────────────────────────────────────────────────────────────────┤
//  │ New path (target 60 FPS)                                        │
//  │  init: upload Mesh → MeshGPUBuffer (VBO+IBO in MEM2, once)     │
//  │  per frame: GX2SetAttribBuffer (pointer) → GX2DrawIndexedEx    │
//  │            hardware Z-test (no CPU sort), no alloc              │
//  └─────────────────────────────────────────────────────────────────┘
//
// Memory
// ──────
//  MEM1 (32 MB EDRAM): GX2ColorBuffer ×2 (TV + DRC) + GX2DepthBuffer ×1
//                       high bandwidth (~140 GB/s), minimal latency
//  MEM2 (DDR3):        textures, VBOs, IBOs
//
// Frame structure (per display)
// ─────────────────────────────
//  beginFrame()
//    beginScenePass()
//      [GX2 mesh draw calls — opaque front-to-back, then alpha back-to-front]
//    endScenePass()
//    beginUIPass()
//      [GX2 UI draw calls — depth disabled, blend enabled]
//    endUIPass()
//  endFrame()   ← WHBGfxFinishRender() → vsync + buffer swap
//
// Shader management
// ─────────────────
//  Two WHBGfxShaderGroup objects are loaded from .gsh binary files
//  (compiled from GLSL by latte-assembler at build time):
//    meshShader_ — src/gfx/shaders/mesh.vert + mesh.frag
//    uiShader_   — src/gfx/shaders/ui.vert   + ui.frag
//
// Cull mask / render layers
// ─────────────────────────
//  GX2Renderer respects the existing MeshNode::renderLayerMask /
//  CameraNode::cullMask contract.  Layer masking is done by the caller
//  (SceneManager) before invoking drawMesh().
//
// Thread safety
// ─────────────
//  GX2Renderer is not thread-safe.  All calls must be made from the
//  main game thread (Core 0).  The asset-loader thread (Core 2) must
//  upload VBOs/IBOs only between frames (before beginFrame).

#include <gx2/shaders.h>
#include <gx2/context.h>
#include <gx2/registers.h>
#include <gx2/draw.h>
#include <gx2/clear.h>
#include <gx2/state.h>
#include <gx2/event.h>
#include <gx2/mem.h>
#include <gx2/surface.h>
#include <gx2/swap.h>
#include <gx2/display.h>
#include <coreinit/thread.h>
#include <gx2r/buffer.h>
#include <gx2r/draw.h>
#include <proc_ui/procui.h>
#include <whb/gfx.h>

#include "cafeglsl_compiler.h"
#include "mesh_gpu_buffer.h"
#include "gx2_texture_cache.h"
#include "../content/skin_loader.h"
#include "../scene/special_nodes.h"
#include "../math/math.h"

#include <unordered_map>
#include <memory>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <malloc.h>
#include <string>
#include <sys/stat.h>
#include <gx2r/surface.h>
#include "openbr_cas_source.h"

// ─── Hardware bring-up diagnostics ────────────────────────────────────────────
// On real Wii U the main game renders black while the isolated openbr_gx2_hello
// triangle renders correctly. The two share the same WHBGfx begin/finish
// lifecycle, so the difference is *inside* the pass: clear colour, the
// raw-attribute-buffer draw path, uniform blocks and texture sampling.
//
// When OPENBR_GX2_DIAG is enabled the renderer:
//   • clears each display to a distinct, non-black colour, so a single hardware
//     test reveals whether the WHBGfx scan-out path reaches the panel at all;
//   • can draw a GX2R-backed reference triangle (drawDiagnosticTriangle) that
//     mirrors openbr_gx2_hello exactly but shares the solid UI shader. Comparing
//     it against drawUIFilledRect() (same shader, raw GX2SetAttribBuffer) isolates
//     the raw-buffer path from the GX2R path with no other variable changed.
//
// Set to 1 to re-enable the bring-up diagnostics (coloured clears, reference
// triangles, depth-state bisection). 0 = shipping path (real game, black clears).
#ifndef OPENBR_GX2_DIAG
#define OPENBR_GX2_DIAG 0
#endif

// ─── Hardware depth buffer ────────────────────────────────────────────────────
// Enabling the depth test on WHBGfx's own context state corrupts the whole render
// pass on real Wii U (proven by on-hardware bisection). The fix, matching the
// immaterial-wiiu-demo reference, is to render the 3D scene through OUR OWN
// GX2ContextState (GX2SetupContextStateEx) bound to WHBGfx's colour buffer plus a
// self-allocated MEM2 depth buffer. With OPENBR_HW_DEPTH=1 the scene pass uses
// real hardware Z-testing (correct occlusion); =0 falls back to painter's sort.
// HARDWARE FINDING: enabling the depth test on this console blanks the whole
// pass even through our own GX2ContextState + MEM2 depth buffer (tried WHBGfx
// context, own depth buffer, own context — all → black). Likely cause: depth-
// testing while rendering into WHBGfx's *colour* buffer; a real fix needs full
// render-to-own-colour-buffer + copy-to-scan. Until then this stays OFF and the
// renderer uses painter's sort (confirmed working on hardware).
// FINAL HARDWARE FINDING: enabling the depth test black-screens this console
// through EVERY approach tried — WHBGfx context, own MEM2 depth buffer, own
// GX2ContextState, and full render-to-own-colour-buffer + GX2CopyColorBufferToScanBuffer.
// The depth unit appears fundamentally incompatible with this display setup, so
// hardware depth stays OFF and the renderer uses painter's sort (confirmed
// working). Revisiting depth would need a from-scratch custom GX2 display path.
#ifndef OPENBR_HW_DEPTH
#define OPENBR_HW_DEPTH 0
#endif

// 2026-06-01 BREAKTHROUGH: the isolated hello_gx2 harness (two overlapping
// triangles, near z=0.25 drawn first, far z=0.75 drawn second) shows correct
// occlusion on real hardware when the depth test is enabled — so the depth UNIT
// is fine on this console. Every earlier failure used the heavyweight approach
// (own GX2ContextState + own colour buffer + GX2CopyColorBufferToScanBuffer); the
// hello harness instead uses the SIMPLE pattern: render into WHBGfx's own colour
// buffer, bind WHBGfx's own depth buffer (WHBGfxGetTVDepthBuffer), clear it with
// GX2ClearDepthStencilEx, re-assert colour+depth+viewport+scissor after the clear,
// and enable LEQUAL. OPENBR_WHB_DEPTH turns that hello-proven path on in the game
// (no own context, no copy-to-scan). Keep OPENBR_HW_DEPTH (the old heavyweight
// path) at 0. To disable HW depth and return to painter's sort, set this to 0.
#ifndef OPENBR_WHB_DEPTH
#define OPENBR_WHB_DEPTH 1
#endif

// Screen-space post-processing (render 3D scene to an offscreen sampleable colour
// buffer, then a full-screen shader pass: colour grade + posterization, matching the
// original's "Camera/post processing" chain). Set to 0 to render straight to the scan
// buffer with no post pass (e.g. if the offscreen path misbehaves on hardware).
#ifndef OPENBR_POST
#define OPENBR_POST 1
#endif

// ─── Vertex format (must match fetch shader attribute layout) ─────────────────
// This is the on-GPU layout of the existing Vertex struct in special_nodes.h.
//   offset  0 : position xyz  — FLOAT_32_32_32
//   offset 12 : uv xy         — FLOAT_32_32 (shader input aTexCoord0)
//   offset 20 : normal xyz    — FLOAT_32_32_32
//   offset 32 : color rgba    — UNORM_8_8_8_8
//   stride = 36 bytes
static_assert(sizeof(Vertex) == 36,
    "Vertex struct layout changed — update GX2 fetch shader attribute offsets");
static_assert(sizeof(SkinnedVertex) == 68,
    "SkinnedVertex struct layout changed — update GX2 skinned fetch shader attribute offsets");

// ─── GX2Renderer ─────────────────────────────────────────────────────────────
class GX2Renderer {
public:
    // Output resolution (TV). DRC uses half resolution.
    static constexpr uint32_t kTVWidth    = 1280u;
    static constexpr uint32_t kTVHeight   = 720u;
    static constexpr uint32_t kDRCWidth   = 854u;
    static constexpr uint32_t kDRCHeight  = 480u;
    static constexpr float    kTVAspect   = static_cast<float>(kTVWidth)  / kTVHeight;
    static constexpr float    kDRCAspect  = static_cast<float>(kDRCWidth) / kDRCHeight;

    // ── Lifecycle ─────────────────────────────────────────────────────────────
    // shaderDir: path that contains mesh.gsh and ui.gsh
    //            (e.g. "/vol/content/shaders" or "content/shaders")
    bool init(const char* shaderDir);
    void shutdown();

    // ── Per-frame API ─────────────────────────────────────────────────────────
    // Call beginFrame() once per game loop iteration, then:
    //  • Use beginSceneTV() / endSceneTV()   for TV 3D content
    //  • Use beginSceneDRC() / endSceneDRC() for DRC 3D content (optional)
    //  • Use beginUITV() / endUITV()         for TV 2D overlay
    //  • Use beginUIDRC() / endUIDRC()       for DRC 2D overlay
    // Finish with endFrame().
    void beginFrame();
    void beginSceneTV();
    void endSceneTV();
    void beginSceneDRC();
    void endSceneDRC();
    void applyLobbyEffects(int display, float time, const Vec2& resolution,
        float intensity, float transparency, bool bleed, bool grain);
    void beginUITV();
    void endUITV();
    void beginUIDRC();
    void endUIDRC();
    void flush() { GX2Flush(); }
    void endFrame();

    // Optional system overlay hooks (e.g. Wii U nn::swkbd) drawn after UI flush
    // and right before the TV/DRC scan buffer copy.
    std::function<void()> onOverlayTV;
    std::function<void()> onOverlayDRC;

    // Screen-space post-processing. resolvePostTV/DRC() run the full-screen grade pass
    // (offscreen scene -> scan colour buffer); call between the scene draws and the UI
    // pass. setPostEnabled() toggles it per scene (on in the game, off in the menu).
    void resolvePostTV();
    void resolvePostDRC();
    void resolvePostDRCIndependent();
    void snapshotPostTVToDRC();
    void drawProceduralSky(const Mat4& view, const Mat4& projection, float energy, float exposure, const Vec3& rotation, const Vec3& sun, float time);
    void drawSky(GX2TextureEntry* texture, const Mat4& view, const Mat4& projection, float energy, float exposure, const Vec3& rotation);
    void beginDRCPass();   // WHBGfxBeginRenderDRC only (DRC reuses the TV scene)
    void setPostEnabled(bool on) { postEnabled_ = on; }
    void setLightCas(bool on) { lightCasEnabled_ = on; }
    bool postActive() const { return OPENBR_POST && postReady_ && postEnabled_ && postShaderLoaded_; }
    bool postAvailable() const { return OPENBR_POST && postReady_ && postShaderLoaded_; }
    uint32_t uniformBlockEpoch() const { return uniformBlockEpoch_; }
    enum class LightShaderProfile : uint8_t {
        Full   = 0, // up to 8 lights, fog and directional support (CPU-prefiltered masks)
        Pow8   = 1, // up to 8 prefiltered omni lights, arbitrary decay, no fog, premul exposure
        Pow4   = 2, // up to 4 prefiltered omni lights, arbitrary decay, no fog, premul exposure
        Fast   = 3, // up to 4 prefiltered omni lights, decay in {1, 2}, no fog, premul exposure
        Pow2   = 4, // up to 2 prefiltered omni lights, arbitrary decay, no fog, premul exposure
        Fast2  = 5, // up to 2 prefiltered omni lights, decay in {1, 2}, no fog, premul exposure
        Att1_4 = 6, // up to 4 prefiltered omni lights, att == 1.0 (single RCP), no fog, premul exposure
        Att1_2 = 7, // up to 2 prefiltered omni lights, att == 1.0 (single RCP), no fog, premul exposure
        Att1_8 = 8, // up to 8 prefiltered omni lights, att == 1.0 (single RCP), no fog, premul exposure
        Att1_5 = 9, // up to 5 prefiltered omni lights, att == 1.0 (single RCP), no fog, premul exposure
        Att1_1 = 10, // 1 prefiltered omni light, att == 1.0 (single RCP), no fog, premul exposure
        Dir1   = 11, // 1 directional light, no fog, premul exposure
        Lit0   = 12, // 0 lights, ambient only, no fog, premul exposure
    };
    void* sceneLightBlock() const { return currentLightsBlock_; }
    LightShaderProfile sceneLightProfile() const { return currentLightProfile_; }
    void reuseSceneLightBlock(void* block, LightShaderProfile profile = LightShaderProfile::Full) {
        currentLightsBlock_ = block;
        currentLightProfile_ = profile;
    }

    // ── Animatable screen-grade parameters (driven by Phase C / main.cpp) ─────────
    // The brightness fades animate the WorldEnvironment adjustment_brightness (env);
    // revival also animates the vignette shader brightness (vig). Steady-state
    // env=1.49, vig=0.15 reproduce the gameplay look exactly.
    Vec4 sceneClearColor{0,0,0,1};
    void setSceneClearColor(const Vec4& color) { sceneClearColor = color; }
    void setEnvSaturation(float value) { envSaturation_ = value; }
    float envSaturation() const { return envSaturation_; }
    void setEnvContrast(float contrast) { envContrast_ = contrast; }
    void setEnvBrightness(float b)  { envBrightness_  = b; envBrTweening_ = false; }
    void setVignetteBrightness(float b) { postBrightness_ = b; vigBrTweening_ = false; }
    float getEnvBrightness() const  { return envBrightness_; }
    float getVignetteBrightness() const { return postBrightness_; }
    void setEnvAdjustEnabled(bool on)  { envAdjustEnabled_ = on; }
    void setPosterizeEnabled(bool on)  { postPosterEnabled_ = on; }
    void setSourceEnvironmentGrade(bool on) { sourceEnvironmentGrade_ = on; }
    void setVignetteEnabled(bool on) { vignetteEnabled_ = on; }

    // Linear brightness tweens (main.tscn AnimationLibrary tracks, transitions=1).
    void animateEnvBrightness(float from, float to, float seconds) {
        envBrFrom_ = from; envBrTo_ = to; envBrDur_ = seconds; envBrT_ = 0.0f;
        envBrightness_ = from; envBrTweening_ = (seconds > 0.0f);
        if (!envBrTweening_) envBrightness_ = to;
    }
    void animateVignetteBrightness(float from, float to, float seconds) {
        vigBrFrom_ = from; vigBrTo_ = to; vigBrDur_ = seconds; vigBrT_ = 0.0f;
        postBrightness_ = from; vigBrTweening_ = (seconds > 0.0f);
        if (!vigBrTweening_) postBrightness_ = to;
    }
    // "RESET" steady state (env 1.49, vignette 0.15).
    void resetPostBrightness() { setEnvBrightness(1.49f); setVignetteBrightness(0.15f); }
    // Advance active tweens; call once per frame with the frame delta.
    void updatePostAnimations(float dt) {
        if (envBrTweening_) {
            envBrT_ += dt;
            float k = (envBrDur_ > 0.0f) ? (envBrT_ / envBrDur_) : 1.0f;
            if (k >= 1.0f) { k = 1.0f; envBrTweening_ = false; }
            envBrightness_ = envBrFrom_ + (envBrTo_ - envBrFrom_) * k;
        }
        if (vigBrTweening_) {
            vigBrT_ += dt;
            float k = (vigBrDur_ > 0.0f) ? (vigBrT_ / vigBrDur_) : 1.0f;
            if (k >= 1.0f) { k = 1.0f; vigBrTweening_ = false; }
            postBrightness_ = vigBrFrom_ + (vigBrTo_ - vigBrFrom_) * k;
        }
    }

    // ── 3D mesh drawing ───────────────────────────────────────────────────────
    // gpuBuf    : persistent GPU buffers — call getOrCreateGPUBuffer() first.
    // mvp       : column-major MVP matrix (same convention as existing math.h).
    // modulate  : RGBA multiplier applied in the vertex shader.
    // texEntry  : texture handle from textureCache, or nullptr for untextured.
    // hasAlpha  : if true, alpha-blend is enabled; caller must sort back-to-front
    //             before issuing alpha draw calls (after all opaque calls).
    void drawMesh(const MeshGPUBuffer* gpuBuf,
                  const Mat4&          mvp,
                  const Mat4&          model,
                  const Vec4&          modulate,
                  GX2TextureEntry*     texEntry,
                  bool                 hasAlpha,
                  bool                 additiveBlend,
                  bool                 unshaded = false,
                  bool                 noDepthTest = false,
                  uint32_t             lightLayerMask = 0xFFFFFFFFu,
                  int cullMode=2,
                  void* preuploadedMeshUBO = nullptr, bool alphaDepthWrite = false, int textureFilter=3,
                  void* preuploadedLayerUBO = nullptr,
                  LightShaderProfile lightProfile = LightShaderProfile::Full,
                  int flippedWindingOverride = -1);

    // Batched UBO upload helpers: pre-populate uniform blocks for an entire render
    // pass without per-draw GX2Invalidate(), then flush the whole contiguous slice once.
    uint32_t uniformBlockCursor() const { return uniformBlockCursor_; }
    void setDeferUniformFlush(bool defer) { deferUniformFlush_ = defer; }
    void flushUniformBlockRange(uint32_t startCursor);
    void* uploadMeshUniformBlock(const Mat4& mvp, const Mat4& model, const Vec4& modulate);
    void* getOrUploadLayerBlock(uint32_t lightLayerMask);
    static constexpr uint32_t kMaxGpuSkinBones = 32u;
    void* uploadSkinPaletteBlock(const Mat4* palette, size_t boneCount);
    bool hasSkinnedMeshShader() const { return false; }
    void flushUIBatch();
    void flushUIPass();

    // ── Dynamic lighting (Phase D) ────────────────────────────────────────────
    // World-space omni light for the per-pixel mesh lighting pass.
    struct SceneLight {
        float position[3];
        float invRange;       // 1.0 / omni_range
        float color[3];       // light_color * light_energy (already combined)
        float attenuation;    // omni_attenuation (Godot falloff exponent)
        uint32_t cullMask = 0xFFFFFFFFu;
        float range = 5.0f;
    };
    // Upload the active light set for the frame (rebuilds the lights uniform block).
    // ambient: scene ambient*energy; exposure: tonemap exposure multiplier (calibration);
    // enabled=false renders fullbright (the lighting term is skipped in the shader).
    void setSceneLights(const SceneLight* lights, int count,
                        const float ambient[3], float exposure, bool enabled,
                        bool prefilteredByMask = false);
    // Bind the lights uniform block for the pixel stage; call once per scene pass
    // (before the mesh draws), for both TV and DRC.
    void bindSceneLights();
    void setSceneFog(bool enabled,const Vec4& color,float energy,float density,float height,float heightDensity,const Vec3& camera);
    // True when the hardware depth test is active (occlusion works). The SceneManager
    // uses this to sort opaque geometry FRONT-to-back so early-Z rejects occluded
    // fragments before the (expensive) lighting shader runs.
    bool isHwDepthActive() const { return hwDepthActive(); }
    // 8 nearest lights per frame. Kept modest to bound the mesh pixel-shader size
    // (CafeGLSL runtime compiler is memory-sensitive) and per-pixel cost.
    static constexpr int kMaxSceneLights = 8;

    // ── 2D UI drawing ─────────────────────────────────────────────────────────
    // All coordinates are screen pixels (0..1279, 0..719 for TV).
    // Both TV and DRC UI share the same shader; screen-size uniform distinguishes.
    void drawUIFilledRect(float x, float y, float w, float h, const Vec4& color);
    void drawUITexturedRect(float x, float y, float w, float h,
                            float u0, float v0, float u1, float v1,
                            GX2TextureEntry* texEntry, const Vec4& tint,
                            double angleDeg = 0.0,
                            bool bilinear = false);

#if OPENBR_GX2_DIAG
    // Bring-up diagnostic: draw a GX2R-backed reference triangle using the solid
    // UI shader. Byte-for-byte the openbr_gx2_hello draw model (GX2RBuffer +
    // GX2RSetAttributeBuffer + GX2DrawEx) so it shows on real hardware iff the
    // proven path works at that point in the main render loop. `slot` selects an
    // independent static buffer (0 or 1) so two triangles can coexist in one
    // frame; `ndcShiftX` shifts it horizontally in clip space to separate them.
    // No-op until the solid shader loads.
    static constexpr int kDiagTriSlots = 2;
    void drawDiagnosticTriangle(int slot = 0, float ndcShiftX = 0.0f);
    // Self-contained openbr_gx2_hello replica (see private section). Draws a
    // top-centre triangle; isolates shader-style/GX2SetShaderMode from environment.
    void drawHelloExactTriangle();
    // Apply a maskable subset of beginScene*'s per-frame GPU state, to bisect
    // which state call kills fragments on hardware. Bits:
    //   0x001 GX2SetColorBuffer + GX2SetDepthBuffer
    //   0x002 GX2SetViewport + GX2SetScissor
    //   0x004 GX2ClearDepthStencilEx
    //   0x008 GX2SetDepthOnlyControl(ENABLE, ENABLE, LEQUAL)
    //   0x010 GX2SetAlphaTest(DISABLE)
    //   0x020 GX2SetTargetChannelMasks(RGBA x8)
    //   0x040 GX2SetColorControl(COPY, ENABLE, DISABLE, ENABLE)
    //   0x080 GX2SetBlendControl(RT0, ONE, ZERO, ADD, ...)  [opaque]
    //   0x100 GX2SetCullOnlyControl(CCW, DISABLE, DISABLE)
    void diagApplySceneState(uint32_t mask, bool drc);
    bool     diagOwnDepthValid(bool drc) const { return diagOwnDepthReady_[drc ? 1 : 0]; }
    uint32_t diagOwnDepthSize(bool drc)  const { return diagOwnDepth_[drc ? 1 : 0].surface.imageSize; }
    static constexpr bool kDiagnosticsEnabled = true;
#else
    void drawDiagnosticTriangle(int = 0, float = 0.0f) {}
    void drawHelloExactTriangle() {}
    void diagApplySceneState(uint32_t, bool) {}
    static constexpr bool kDiagnosticsEnabled = false;
#endif

    // ── GPU buffer management ─────────────────────────────────────────────────
    // Returns a persistent MeshGPUBuffer for the given Mesh pointer identity.
    // Uploads data on first call; subsequent calls return the cached handle.
    MeshGPUBuffer* getOrCreateGPUBuffer(const Mesh* mesh);
    MeshGPUBuffer* getOrCreateSkinnedGPUBuffer(const Mesh* mesh, const content::SkinData* skin);
    void           releaseAllGPUBuffers();

    // ── Diagnostics ───────────────────────────────────────────────────────────
    void setGpuValidation(bool value) { gpuValidation_ = value; }
    void setGpuDrawLabel(const char* value) { gpuDrawLabel_ = value; }
    bool gpuFaulted() const { return gpuFaulted_; }
    bool validateGpuStage(const char* stage);
    bool retireSceneResources() {
        if(gx2DrainCompleted()) return true;
        gpuFaulted_=true;
        WHBLogPrintf("[GPU fault] scene resource retirement failed; old resources retained");
        return false;
    }
    void resetFaultedGpuForExit() {
        if (gpuFaulted_ || textureCache.hasTransferFailure()) {
            GX2ResetGPU(0);
            textureCache.discardPendingUploadsAfterGpuReset();
        }
    }
    uint32_t getFrameCount()    const { return frameCount_; }
    uint32_t resourceFrameSlot() const { return resourceFrameSlot_; }
    void setSceneViewportSize(uint32_t w, uint32_t h) {
        sceneViewportWidth_ = std::max(1u,w); sceneViewportHeight_ = std::max(1u,h);
    }
    void setDrcViewportSize(uint32_t w, uint32_t h) {
        drcViewportWidth_ = std::max(1u,w); drcViewportHeight_ = std::max(1u,h);
    }
    uint32_t getDrawCallCount() const { return drawCallCount_; }
    uint32_t getUIDrawCallCount() const { return uiDrawCallCount_; }
    const std::string& getLastInitError() const { return lastInitError_; }
    uint32_t getMeshMVPOffset() const { return meshUnif_MVP_offset; }
    uint32_t getMeshModOffset() const { return meshUnif_Modulate_offset; }
    uint32_t getMeshSamplerLoc() const { return meshUnif_Texture_loc; }
    uint32_t getUIScreenOffset() const { return uiUnif_ScreenSize_offset; }
    uint32_t getUIModOffset() const { return uiUnif_Modulate_offset; }
    uint32_t getUISamplerLoc() const { return uiUnif_Texture_loc; }
    bool getMeshUniformFallbackActive() const { return meshUniformFallbackActive_; }
    bool getMeshShaderProgramInvalidated() const { return meshShaderProgramInvalidated_; }
    bool getUIShaderProgramInvalidated() const { return uiShaderProgramInvalidated_; }
    bool getMeshFetchShaderInvalidated() const { return meshFetchShaderInvalidated_; }
    bool getUIFetchShaderInvalidated() const { return uiFetchShaderInvalidated_; }
    bool getUISolidShaderLoaded() const { return uiSolidShaderLoaded_; }
    bool getUISolidShaderProgramInvalidated() const { return uiSolidShaderProgramInvalidated_; }
    bool getUISolidFetchShaderInvalidated() const { return uiSolidFetchShaderInvalidated_; }
    bool getUsingCafeGLSLRuntimeShaders() const { return cafeGLSLRuntimeShaders_; }
    bool getMeshUsesUniformBlocks() const { return meshUsesUniformBlocks_; }
    bool getUIUsesUniformBlocks() const { return uiUsesUniformBlocks_; }
    uint32_t getLoadedMeshShaderBytes() const { return meshShaderFileBytes_; }
    uint32_t getLoadedUIShaderBytes() const { return uiShaderFileBytes_; }
    const std::string& getLoadedMeshShaderPath() const { return meshShaderPath_; }
    const std::string& getLoadedUIShaderPath() const { return uiShaderPath_; }

    // Write per-frame diagnostics to a FILE* on the first rendered frame.
    // Call from the game loop after beginSceneTV() on frame 1.
    void logFirstFrameDiagnostics(FILE* log) const;

    // Current UI coordinate-space dimensions (updated by beginUITV / beginUIDRC).
    float getUIScreenW() const { return currentScreenW_; }
    float getUIScreenH() const { return currentScreenH_; }

    // ── Texture cache (public for use by UIRenderer, font atlas) ─────────────
    GX2TextureCache textureCache;

private:
    enum class MeshShaderVariant : uint8_t {
        None = 0,
        Lit = 1,
        Unshaded = 2,
        LitFast = 3,
        LitPow4 = 4,
        LitFast2 = 5,
        LitPow2 = 6,
        LitPow8 = 7,
        LitAtt1_4 = 8,
        LitAtt1_2 = 9,
        LitAtt1_8 = 10,
        LitAtt1_5 = 11,
        LitAtt1_1 = 12,
        LitDir1 = 13,
        Lit0 = 14,
    };
    bool gpuValidation_ = false, gpuFaulted_ = false;
    const char* gpuDrawLabel_ = "unnamed";
    bool initialized_   = false;
    bool inScene_       = false;
    bool inUI_          = false;
    bool currentHasAlpha_ = false;
    MeshShaderVariant boundMeshVariant_ = MeshShaderVariant::None;
    const GX2FetchShader* boundFetchShader_ = nullptr;
    const GX2VertexShader* boundVertexShader_ = nullptr;
    const GX2PixelShader* boundPixelShader_ = nullptr;
    void* boundMeshUBO_ = nullptr;
    int boundShaderMode_ = -1;
    int boundBlendMode_ = -1; // 0=opaque, 1=alpha, 2=additive, 3=UI
    int boundDepthMode_ = -1; // 0=opaque-depth, 1=alpha-depth, 2=disabled, 3=alpha-depth-write
    int boundCullFront_ = -1;
    int boundCullBack_ = -1;
    GX2FrontFace boundFrontFace_ = GX2_FRONT_FACE_CCW;
    bool uiProgramBound_   = false;
    bool uiSolidProgramBound_ = false;
    bool meshTextureBound_ = false;
    bool uiTextureBound_   = false;
    bool lightingEnabled_  = false;
    bool postColorDirty_[2] = {true, true};
    GX2TextureEntry* boundMeshTexture_ = nullptr;
    int boundMeshFilter_=-1;
    GX2TextureEntry* boundUITexture_   = nullptr;
    bool             uiSamplerBilinear_ = false;  // current UI sampler mode (point vs bilinear)
    GX2TextureEntry* whiteTexture_     = nullptr;
    float currentScreenW_ = static_cast<float>(kTVWidth);
    float currentScreenH_ = static_cast<float>(kTVHeight);

    // ── GX2 render targets ────────────────────────────────────────────────────
    // WHBGfx manages scan (display) buffers and per-display depth buffers.
    // Keep the exact WHBGfx-owned structs instead of copying them; real
    // hardware is stricter about render-target state than Cemu.
    GX2DepthBuffer* tvDepthBuffer_ = nullptr;
    GX2DepthBuffer* drcDepthBuffer_ = nullptr;
    // WHBGfx-depth (hello-proven) path active: render into WHBGfx colour + bind
    // WHBGfx depth for real hardware Z-testing. Set true once createDepthBuffer()
    // has a valid WHBGfx depth surface.
    bool             whbDepthReady_ = false;
    bool            drcDepthAvailable_ = false;
    bool            hasForeground_ = true;
    bool            procCallbacksRegistered_ = false;

    // ── Screen-space post-processing (Godot "opengl post processing" + posterization).
    // The 3D scene is rendered into our own sampleable colour buffer postColor_[i]
    // (TV=0, DRC=1); a full-screen quad then samples it through the post shader and
    // writes the graded result into WHBGfx's scan-out colour buffer; the UI/HUD is
    // drawn on top afterwards (ungraded), matching the original's CanvasLayer order.
    GX2ColorBuffer  postColor_[2] {};
    GX2Texture      postTex_[2] {};
    bool            postColorReady_[2] = {false, false};
    bool            postColorGX2R_[2] = {false, false};
    bool            postReady_ = false;
    WHBGfxShaderGroup skyShader_{};
    WHBGfxShaderGroup proceduralSkyShader_{}, skyCopyShader_{};
    GX2ColorBuffer skyQuarterColor_[2]{};
    GX2DepthBuffer skyQuarterDepth_[2]{};
    GX2Texture skyQuarterTexture_[2]{};
    bool skyCacheValid_[2] = {false, false};
    float skyCacheTime_[2] = {-1e9f, -1e9f};
    float skyCacheKey_[2][14]{};
    int activeSceneDisplay_=0;
    WHBGfxShaderGroup lobbyBleedShader_{}, lobbyGrainShader_{};
    bool lobbyShadersLoaded_ = false;
    GX2Sampler skySampler_{};
    bool skyShaderLoaded_=false;
    WHBGfxShaderGroup postShader_{};
    WHBGfxShaderGroup postShaderNoCas_{};
    WHBGfxShaderGroup postShaderNoCasEnvOnly_{};
    WHBGfxShaderGroup postShaderLightCas_{};
    WHBGfxShaderGroup postShaderLightCasEnvOnly_{};
    bool            postShaderLoaded_ = false;
    bool            postShaderNoCasLoaded_ = false;
    bool            postShaderNoCasEnvOnlyLoaded_ = false;
    bool            postShaderLightCasLoaded_ = false;
    bool            postShaderLightCasEnvOnlyLoaded_ = false;
    bool            lightCasEnabled_ = false;
    uint32_t        postSamplerLoc_ = 0;
    uint32_t        postNoCasSamplerLoc_ = 0;
    uint32_t        postNoCasEnvOnlySamplerLoc_ = 0;
    uint32_t        postLightCasSamplerLoc_ = 0;
    uint32_t        postLightCasEnvOnlySamplerLoc_ = 0;
    void*           postFSVBO_ = nullptr;   // 3-vertex full-screen triangle (NDC vec2)
    GX2Sampler      postSampler_{};         // linear-clamp sampler for the scene texture
    // ── Animatable screen-grade parameters (1:1 with main.tscn) ───────────────────
    // Stage 1 — WorldEnvironment BCS (Environment_2mrtu). envBrightness_ is driven by
    // the brightness fade/revival animations (Phase C); steady-state 1.49.
    float           envBrightness_  = 1.49f;
    float           envContrast_    = 0.8f;
    float           envSaturation_  = 0.26f;
    bool            envAdjustEnabled_ = true;
    bool            sourceEnvironmentGrade_ = false;
    bool            vignetteEnabled_ = true;
    // Stage 2 — vignette.gdshader grade (ShaderMaterial_t87el). postBrightness_ is the
    // shader 'brightness' param (steady 0.15, animated only on revival).
    float           postBrightness_ = 0.15f;
    float           postContrast_   = 1.176f;
    float           postSaturation_ = 0.23f;
    float           postRedVal_     = 1.0f;
    float           postGreenVal_   = 1.0f;
    float           postBlueVal_    = 1.0f;
    float           postTintR_      = 1.0f;
    float           postTintG_      = 1.0f;
    float           postTintB_      = 1.0f;
    float           postTintA_      = 1.0f;
    float           postTintEffect_ = 0.0f;
    // Stage 3 — posterization (ShaderMaterial_w58bp), 7 levels per channel.
    float           postPosterR_    = 7.0f;
    float           postPosterG_    = 7.0f;
    float           postPosterB_    = 7.0f;
    bool            postPosterEnabled_ = true;
    bool            postEnabled_    = false; // toggled per-scene (game on, menu off)
    // ── Brightness tweens (Phase C: the AnimationLibrary brightness tracks) ───────
    // Linear scalar interpolation (Godot transitions=1) driving the two animatable
    // brightness uniforms at the original trigger points.
    float envBrFrom_ = 1.49f, envBrTo_ = 1.49f, envBrDur_ = 0.0f, envBrT_ = 0.0f;
    bool  envBrTweening_ = false;
    float vigBrFrom_ = 0.15f, vigBrTo_ = 0.15f, vigBrDur_ = 0.0f, vigBrT_ = 0.0f;
    bool  vigBrTweening_ = false;

    // ── Dynamic lighting uniform block (Phase D) ──────────────────────────────────
    // Dedicated double-buffered allocation (the lights block is 544 bytes — larger
    // than a uniform-ring slot — and is constant for the whole frame). Double buffered
    // so the GPU can read frame N's lights while the CPU writes frame N+1.
    Vec4 fogColorDensity_{0,0,0,0}, fogCameraHeight_{0,0,0,0};
    float fogHeightDensity_=0;
    static constexpr uint32_t kLightBlockWords = 20u + 2u * 4u * kMaxSceneLights;
    static constexpr uint32_t kLightBlockBytes = kLightBlockWords * sizeof(uint32_t);
    static constexpr uint32_t kLightBlockBindBytes = (kLightBlockBytes + 255u) & ~255u;
    void*    lightsUBO_[3] = {nullptr, nullptr, nullptr}; // third block is immutable fullbright
    uint32_t lightsUBOCursor_ = 0;
    void* currentLightsBlock_ = nullptr;
    LightShaderProfile currentLightProfile_ = LightShaderProfile::Full;
    bool     lightsReady_ = false;
    bool buildLightsUBO();

#if OPENBR_HW_DEPTH
    // Own scene context states (index 0 = TV, 1 = DRC) + self-allocated MEM2 depth
    // buffers, so the 3D scene pass can hardware-Z-test without the WHBGfx-context
    // corruption. See OPENBR_HW_DEPTH note above.
    GX2ContextState* sceneCtx_[2]   = {nullptr, nullptr};
    GX2DepthBuffer   sceneDepth_[2] {};
    GX2ColorBuffer   sceneColor_[2] {};   // own render targets (→ copied to scan)
    bool             sceneDepthReady_ = false;
    bool createSceneDepthAndContext();
    void destroySceneDepthAndContext();
#endif
    bool hwDepthActive() const {
#if OPENBR_WHB_DEPTH
        if (whbDepthReady_) return true;
#endif
#if OPENBR_HW_DEPTH
        return sceneDepthReady_;
#else
        return false;
#endif
    }

    // ── Shader groups ─────────────────────────────────────────────────────────
    WHBGfxShaderGroup meshShader_{};
    WHBGfxShaderGroup meshUnshadedShader_{};
    WHBGfxShaderGroup meshLitPow8Shader_{};
    WHBGfxShaderGroup meshLitFastShader_{};
    WHBGfxShaderGroup meshLitPow4Shader_{};
    WHBGfxShaderGroup meshLitFast2Shader_{};
    WHBGfxShaderGroup meshLitPow2Shader_{};
    WHBGfxShaderGroup meshLitAtt1_4Shader_{};
    WHBGfxShaderGroup meshLitAtt1_2Shader_{};
    WHBGfxShaderGroup meshLitAtt1_8Shader_{};
    WHBGfxShaderGroup meshLitAtt1_5Shader_{};
    WHBGfxShaderGroup meshLitAtt1_1Shader_{};
    WHBGfxShaderGroup meshLitDir1Shader_{};
    WHBGfxShaderGroup meshLit0Shader_{};
    WHBGfxShaderGroup uiShader_{};
    WHBGfxShaderGroup uiSolidShader_{};
    bool meshShaderLoaded_ = false;
    bool meshUnshadedShaderLoaded_ = false;
    bool meshLitPow8ShaderLoaded_ = false;
    bool meshLitFastShaderLoaded_ = false;
    bool meshLitPow4ShaderLoaded_ = false;
    bool meshLitFast2ShaderLoaded_ = false;
    bool meshLitPow2ShaderLoaded_ = false;
    bool meshLitAtt1_4ShaderLoaded_ = false;
    bool meshLitAtt1_2ShaderLoaded_ = false;
    bool meshLitAtt1_8ShaderLoaded_ = false;
    bool meshLitAtt1_5ShaderLoaded_ = false;
    bool meshLitAtt1_1ShaderLoaded_ = false;
    bool meshLitDir1ShaderLoaded_ = false;
    bool meshLit0ShaderLoaded_ = false;
    bool uiShaderLoaded_   = false;
    bool uiSolidShaderLoaded_ = false;
    bool cafeGLSLRuntimeShaders_ = false;
    bool offlineShaders_ = false;
    bool cafeGLSLCompilerActive_ = false;
    bool meshUsesUniformBlocks_ = false;
    bool uiUsesUniformBlocks_ = false;

    // Uniform register offsets (in 32-bit words, as returned by GX2 API)
    uint32_t  meshUnif_MVP_offset       = 0;
    uint32_t  meshUnif_Modulate_offset  = 0;
    uint32_t  meshUnif_Texture_loc      = 0;   // sampler location
    bool      meshUniformFallbackActive_ = false;
    bool      meshShaderProgramInvalidated_ = false;
    bool      uiShaderProgramInvalidated_ = false;
    bool      uiSolidShaderProgramInvalidated_ = false;
    bool      meshFetchShaderInvalidated_ = false;
    bool      uiFetchShaderInvalidated_ = false;
    bool      uiSolidFetchShaderInvalidated_ = false;
    uint32_t  meshShaderFileBytes_ = 0;
    uint32_t  uiShaderFileBytes_ = 0;
    std::string meshShaderPath_;
    std::string uiShaderPath_;

    uint32_t  uiUnif_ScreenSize_offset  = 0;
    uint32_t  uiUnif_Modulate_offset    = 0;
    uint32_t  uiUnif_Texture_loc        = 0;

    // ── Diagnostics ───────────────────────────────────────────────────────────
    uint32_t frameCount_      = 0;
    uint32_t drawCallCount_   = 0;  // 3D mesh draw calls this frame
    uint32_t uiDrawCallCount_ = 0;  // UI quad draw calls this frame
    std::string lastInitError_;

    // ── Per-mesh GPU buffer cache ─────────────────────────────────────────────
    std::unordered_map<const Mesh*, std::unique_ptr<MeshGPUBuffer>> gpuBufCache_;
    struct SkinnedBufKeyHash {
        size_t operator()(const std::pair<const Mesh*, const content::SkinData*>& k) const {
            const size_t h1 = std::hash<const void*>{}(k.first);
            const size_t h2 = std::hash<const void*>{}(k.second);
            return h1 ^ (h2 * 2654435761u + 0x9e3779b9u + (h1 << 6) + (h1 >> 2));
        }
    };
    std::unordered_map<std::pair<const Mesh*, const content::SkinData*>,
                       std::unique_ptr<MeshGPUBuffer>,
                       SkinnedBufKeyHash> skinnedGpuBufCache_;

    // ── UI quad ring buffer ───────────────────────────────────────────────────
    // Each draw call needs its own vertex data in GPU-visible memory.  A single
    // shared quad VBO causes GPU corruption: draw commands are queued and executed
    // asynchronously, so writing draw #N's data before draw #0 executes makes the
    // GPU read stale/wrong data → flickering glyphs and images.
    //
    // Fix: a ring buffer of kUIMaxQuads slots, each 64 bytes (4 vertices × 4 floats).
    // Each draw call claims the next slot.  The cursor resets to 0 at the start of
    // each UI pass (beginUITV / beginUIDRC), after WHBGfx has finished the previous
    // target pass.  Do not call GX2DrawDone() before WHBGfxFinishRenderTV/DRC on
    // real hardware: diagnostics showed that it can leave shader draws invisible
    // even though clears still reach scanout.
    //
    // NOTE: real Wii U is stricter than Cemu about attribute-buffer base alignment.
    // Keep every slot 256-byte aligned so each GX2SetAttribBuffer() base pointer
    // satisfies the same alignment as a normal VBO upload.
    static constexpr uint32_t kResourceFrames = 3u;
    uint32_t resourceFrameSlot_ = 0;
    OSTime resourceFrameStamp_[kResourceFrames]{};
    bool displayEnabled_ = false;
    uint32_t sceneViewportWidth_ = 1280u, sceneViewportHeight_ = 720u;
    uint32_t drcViewportWidth_ = kDRCWidth, drcViewportHeight_ = kDRCHeight;
    uint32_t actualSceneWidth_ = 0, actualSceneHeight_ = 0;
    uint32_t actualDrcWidth_ = 0, actualDrcHeight_ = 0;
    uint32_t postOutputWidth_ = 0,postOutputHeight_ = 0;
    static constexpr uint32_t kUIMaxQuads     = 8192u;
    static constexpr uint32_t kUIQuadStride   = 256u;
    static constexpr uint32_t kUIMaxBatchQuads = 1024u;
    static constexpr uint32_t kUIQuadVBOBytes = kUIMaxQuads * kUIQuadStride * kResourceFrames;
    static constexpr uint32_t kUIQuadIBOBytes = kUIMaxBatchQuads * 6u * sizeof(uint16_t);
    void*    uiQuadVBO_     = nullptr;
    void*    uiQuadIBO_     = nullptr;
    bool     uiQuadReady_   = false;
    uint32_t uiQuadCursor_  = 0;        // next free 256-byte slot in the ring buffer

    // Pending UI quad batch state (collapses consecutive textured glyphs / solid rects
    // into one contiguous GPU draw buffer and flushes the entire pass with ONE GX2Invalidate).
    enum class UIBatchKind : uint8_t { None = 0, Textured = 1, Solid = 2 };
    UIBatchKind      uiBatchKind_       = UIBatchKind::None;
    GX2TextureEntry* uiBatchTex_        = nullptr;
    bool             uiBatchBilinear_   = false;
    Vec4             uiBatchTint_       = {1.0f, 1.0f, 1.0f, 1.0f};
    uint32_t         uiBatchStartByte_  = 0;
    uint32_t         uiBatchQuadCount_  = 0;
    bool             deferUniformFlush_ = false;
    bool             uiDeferredActive_  = false;
    uint32_t         uiPassStartSlot_   = 0;
    uint32_t         uiPassUboStart_    = 0;
    uint32_t         uiPassEpochStart_  = 0;
    struct DeferredUIBatch {
        UIBatchKind kind = UIBatchKind::None;
        GX2TextureEntry* tex = nullptr;
        bool bilinear = false;
        uint32_t startByte = 0;
        uint32_t quadCount = 0;
        void* ubo = nullptr;
        uint32_t screenWBits = 0;
        uint32_t screenHBits = 0;
        Vec4 tint{};
    };
    std::vector<DeferredUIBatch> deferredUIBatches_;
    struct CachedUIUboEntry {
        uint32_t words[8]{};
        void* block = nullptr;
    };
    std::array<CachedUIUboEntry, 16> uiUboCache_{};
    size_t uiUboCacheCursor_ = 0;
    uint32_t uiUboCacheEpoch_ = ~0u;
    uint32_t cachedPostWords_[56]{};
    uint32_t cachedPostEpoch_ = ~0u;
    void* cachedPostBlock_ = nullptr;
    void beginDeferredUISubpass();
    void* getOrUploadUIUniforms(const uint32_t* words);
    void resetPassStateCache();
    void applyCullControl(GX2FrontFace frontFace, int cullFront, int cullBack);

    // ── CafeGLSL uniform block ring ──────────────────────────────────────────
    // Runtime CafeGLSL shaders use GX2 uniform blocks.  Blocks are GPU-visible
    // memory referenced by draw commands, so each draw gets its own 256-byte slot.
    static constexpr uint32_t kUniformBlockSlotBytes = GX2_UNIFORM_BLOCK_ALIGNMENT;
    static constexpr uint32_t kUniformBlockSlots = 8192u;
    static constexpr uint32_t kUniformBlockRingBytes = kUniformBlockSlotBytes * kUniformBlockSlots * kResourceFrames;
    void*    uniformBlockRing_ = nullptr;
    uint32_t uniformBlockCursor_ = 0;
    uint32_t uniformBlockEpoch_ = 0;
    uint32_t cachedLayerEpoch_=0, cachedUILayerEpoch_=0, cachedLightLayerMask_=0;
    void* cachedLayerBlock_=nullptr;
    void* boundLayerBlock_=nullptr;
    void* boundLightBlock_=nullptr;
    void* boundSkinBlock_=nullptr;
    void* cachedUIBlock_=nullptr;
    void* boundUIBlock_=nullptr;
    uint32_t cachedUIWords_[8]{};

#if OPENBR_GX2_DIAG
    // ── Bring-up diagnostic reference triangles ───────────────────────────────
    // GX2R-managed interleaved (x,y,r,g,b,a) buffers matching the solid UI shader
    // attribute layout. One per slot, built lazily, destroyed on shutdown.
    GX2RBuffer diagTriBuffer_[kDiagTriSlots]{};
    bool       diagTriReady_[kDiagTriSlots]{};
    bool buildDiagnosticTriangle(int slot, float ndcShiftX);
    void destroyDiagnosticTriangle();

    // ── "hello-exact" reference triangle ──────────────────────────────────────
    // A second, fully self-contained reference path that replicates
    // openbr_gx2_hello byte-for-byte INSIDE the main binary: hello's exact shader
    // source (#version 400, two separate vec4 attribute buffers), two GX2R
    // buffers, GX2DrawEx, and crucially NO GX2SetShaderMode call. It shares only
    // the already-initialised CafeGLSL compiler. If this triangle renders on
    // hardware but the solid-shader triangles do not, the cause is the shader
    // style / GX2SetShaderMode, not the binary environment.
    WHBGfxShaderGroup helloShader_{};
    bool       helloShaderReady_ = false;
    GX2RBuffer helloPosBuffer_{};
    GX2RBuffer helloColBuffer_{};
    bool       helloBuffersReady_ = false;
    bool buildHelloExactTriangle();
    void destroyHelloExactTriangle();

    // ── Own MEM2 depth buffers (depth-bug fix candidate) ──────────────────────
    // The WHBGfx depth buffer does not depth-test correctly on real hardware.
    // These are self-allocated like the immaterial-wiiu-demo reference. Index 0
    // = TV, 1 = DRC. Built lazily by diagGetOwnDepth().
    GX2DepthBuffer diagOwnDepth_[2]{};
    bool           diagOwnDepthReady_[2]{};
    GX2DepthBuffer* diagGetOwnDepth(bool drc);
    void destroyOwnDepthBuffers();
#endif

    // ── Helpers ───────────────────────────────────────────────────────────────
    bool loadShaderGroup(WHBGfxShaderGroup* group, const char* gshPath);
    bool loadOfflineShaders(const char* shaderDir);
    bool compileRuntimeShaderGroup(WHBGfxShaderGroup* group,
                                   const char* vertexSource,
                                   const char* pixelSource,
                                   const char* label);
    bool compileRuntimeShaders();
    void ensureCafeGLSLInstalledFromContent();
    bool createDepthBuffer();
    bool createPostColorBuffers();
    void destroyPostColorBuffers(bool gpuActive);
    bool createPostTargets();   // offscreen colour buffers + textures for post-processing
    bool compilePostShader();   // full-screen grade/posterize CafeGLSL shader
    bool buildPostFSBuffer();   // 3-vertex full-screen triangle VBO
    void destroyPostTargets(bool gpuActive = true);
    static uint32_t procCallbackReleased(void* context);
    static uint32_t procCallbackAcquired(void* context);
    void setStatePost();        // depth off, blend off, cull off — for the resolve pass
    void bindPostProgram(bool useCas, bool useLightCas = false);
    void uploadAndBindPostUniforms(int display = 0);
    // Bind the offscreen colour target (postColor_[i]) + the shared depth buffer for
    // the scene pass, clear both, and re-assert the targets. display: 0=TV, 1=DRC.
    void beginScenePostTarget(int display, GX2ColorBuffer* scanCB,
                              GX2DepthBuffer* depth, bool depthValid,
                              float vpW, float vpH, uint32_t vpWu, uint32_t vpHu);
    // Run the full-screen grade pass: postColor_[i] -> scanCB. display: 0=TV, 1=DRC.
    void resolvePost(int display, GX2ColorBuffer* scanCB, GX2ContextState* ctx,
                     float vpW, float vpH, uint32_t vpWu, uint32_t vpHu);
    bool buildContextStates();
    bool buildUIQuadBuffers();
    bool buildUniformBlockRing();
    void* uploadUniformBlock(const uint32_t* words, uint32_t wordCount);
    void bindCachedUIUniforms(const uint32_t* words);

    bool setupStandardMeshAttribs(WHBGfxShaderGroup* group, const char* label, bool hasNormal = true);
    bool setupSkinnedMeshAttribs(WHBGfxShaderGroup* group, const char* label, bool hasNormal = true);
    bool setupMeshShaderAttribs();
    bool setupUIShaderAttribs();
    bool setupUISolidShaderAttribs();
    void resolveUniformLocations();

    void setStateOpaque();
    void setStateAlpha();
    void setStateAdditive();
    void setStateUI();
    void ensureShaderMode(GX2ShaderMode mode);
    void bindMeshProgram(MeshShaderVariant variant = MeshShaderVariant::Lit);
    void bindUIProgram();
    void bindUISolidProgram();

    // Write a 4-vertex quad into the next ring-buffer slot.
    // Returns the byte offset of the slot so the caller can pass it to GX2SetAttribBuffer.
    // Flushes the GPU (GX2DrawDone) and wraps the cursor if the ring is exhausted.
    uint32_t fillUIQuad(float x, float y, float w, float h,
                        float u0, float v0, float u1, float v1,
                        float angleRad = 0.0f);
    uint32_t fillUISolidQuad(float x, float y, float w, float h,
                             const Vec4& color);
};

// ─── Implementation ───────────────────────────────────────────────────────────

namespace {

#include "runtime_shader_sources.h"

inline uint32_t gx2SwapF32(float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return __builtin_bswap32(bits);
}

inline long gx2FileSize(const char* path) {
    std::FILE* file = std::fopen(path, "rb");
    if (!file) {
        return -1;
    }
    std::fseek(file, 0, SEEK_END);
    const long size = std::ftell(file);
    std::fclose(file);
    return size;
}

inline bool gx2CopyFile(const char* srcPath, const char* dstPath) {
    std::FILE* src = std::fopen(srcPath, "rb");
    if (!src) {
        return false;
    }
    std::FILE* dst = std::fopen(dstPath, "wb");
    if (!dst) {
        std::fclose(src);
        return false;
    }
    uint8_t buffer[64 * 1024];
    bool ok = true;
    while (true) {
        const std::size_t got = std::fread(buffer, 1, sizeof(buffer), src);
        if (got > 0 && std::fwrite(buffer, 1, got, dst) != got) {
            ok = false;
            break;
        }
        if (got < sizeof(buffer)) {
            if (std::ferror(src)) {
                ok = false;
            }
            break;
        }
    }
    std::fflush(dst);
    std::fclose(dst);
    std::fclose(src);
    return ok;
}

} // namespace

inline void GX2Renderer::ensureCafeGLSLInstalledFromContent() {
    static constexpr const char* kContentRpl = "/vol/content/glslcompiler.rpl";
    static constexpr const char* kSdWiiU = "/vol/external01/wiiu";
    static constexpr const char* kSdLibs = "/vol/external01/wiiu/libs";
    static constexpr const char* kSdRpl = "/vol/external01/wiiu/libs/glslcompiler.rpl";

    const long srcSize = gx2FileSize(kContentRpl);
    if (srcSize <= 0) {
        WHBLogPrintf("GX2Renderer: CafeGLSL content RPL not present");
        return;
    }

    const long dstSize = gx2FileSize(kSdRpl);
    if (dstSize == srcSize) {
        WHBLogPrintf("GX2Renderer: CafeGLSL SD RPL already present (%ld bytes)", dstSize);
        return;
    }

    mkdir(kSdWiiU, 0777);
    mkdir(kSdLibs, 0777);
    const bool copied = gx2CopyFile(kContentRpl, kSdRpl);
    WHBLogPrintf("GX2Renderer: CafeGLSL self-install copied=%d src=%ld dst=%ld",
                 copied ? 1 : 0,
                 srcSize,
                 gx2FileSize(kSdRpl));
}

inline bool GX2Renderer::compileRuntimeShaderGroup(WHBGfxShaderGroup* group,
                                                   const char* vertexSource,
                                                   const char* pixelSource,
                                                   const char* label) {
    WHBLogPrintf("[Shader] compiling %s vertex (pixelFn=%p stack=%08x lo=%p hi=%p)", label,
        reinterpret_cast<void*>(GLSL_CompilePixelShader), OSGetStackPointer(),
        OSGetCurrentThread()->stackEnd, OSGetCurrentThread()->stackStart);
    static char errorLog[2048];
    std::memset(errorLog, 0, sizeof(errorLog));
    GX2VertexShader* vertexShader =
        GLSL_CompileVertexShader(vertexSource, errorLog, sizeof(errorLog),
                                 GLSL_COMPILER_FLAG_NONE);
    if (!vertexShader) {
        WHBLogPrintf("GX2Renderer: CafeGLSL %s vertex compile failed: %s", label, errorLog);
        return false;
    }

    std::memset(errorLog, 0, sizeof(errorLog));
    WHBLogPrintf("[Shader] compiling %s pixel", label);
    GX2PixelShader* pixelShader =
        GLSL_CompilePixelShader(pixelSource, errorLog, sizeof(errorLog),
                                GLSL_COMPILER_FLAG_NONE);
    if (!pixelShader) {
        WHBLogPrintf("GX2Renderer: CafeGLSL %s pixel compile failed: %s", label, errorLog);
        GLSL_FreeVertexShader(vertexShader);
        return false;
    }

    std::memset(group, 0, sizeof(*group));
    group->vertexShader = vertexShader;
    group->pixelShader = pixelShader;

    if (group->vertexShader && group->vertexShader->program && group->vertexShader->size) {
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER,
                      group->vertexShader->program,
                      group->vertexShader->size);
    }
    if (group->pixelShader && group->pixelShader->program && group->pixelShader->size) {
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER,
                      group->pixelShader->program,
                      group->pixelShader->size);
    }

    WHBLogPrintf("GX2Renderer: CafeGLSL %s compile OK VS=%u PS=%u vsMode=%u psMode=%u",
                 label,
                 group->vertexShader ? group->vertexShader->size : 0u,
                 group->pixelShader ? group->pixelShader->size : 0u,
                 group->vertexShader ? static_cast<unsigned>(group->vertexShader->mode) : 0u,
                 group->pixelShader ? static_cast<unsigned>(group->pixelShader->mode) : 0u);
    return true;
}

inline bool GX2Renderer::compileRuntimeShaders() {
    ensureCafeGLSLInstalledFromContent();
    if (!GLSL_Init()) {
        WHBLogPrintf("GX2Renderer: CafeGLSL unavailable, falling back to GFD shaders");
        return false;
    }

    cafeGLSLCompilerActive_ = true;
    const bool meshOk = compileRuntimeShaderGroup(&meshShader_,
                                                  kRuntimeMeshVertexShader,
                                                  kRuntimeMeshPixelShader,
                                                  "mesh");
    const bool uiOk = meshOk && compileRuntimeShaderGroup(&uiShader_,
                                                          kRuntimeUIVertexShader,
                                                          kRuntimeUIPixelShader,
                                                          "ui");
    const bool uiSolidOk = uiOk && compileRuntimeShaderGroup(&uiSolidShader_,
                                                             kRuntimeUISolidVertexShader,
                                                             kRuntimeUISolidPixelShader,
                                                             "ui-solid");
    if (!meshOk || !uiOk) {
        if (meshShader_.vertexShader) {
            GLSL_FreeVertexShader(meshShader_.vertexShader);
        }
        if (meshShader_.pixelShader) {
            GLSL_FreePixelShader(meshShader_.pixelShader);
        }
        if (uiShader_.vertexShader) {
            GLSL_FreeVertexShader(uiShader_.vertexShader);
        }
        if (uiShader_.pixelShader) {
            GLSL_FreePixelShader(uiShader_.pixelShader);
        }
        if (uiSolidShader_.vertexShader) {
            GLSL_FreeVertexShader(uiSolidShader_.vertexShader);
        }
        if (uiSolidShader_.pixelShader) {
            GLSL_FreePixelShader(uiSolidShader_.pixelShader);
        }
        std::memset(&meshShader_, 0, sizeof(meshShader_));
        std::memset(&uiShader_, 0, sizeof(uiShader_));
        std::memset(&uiSolidShader_, 0, sizeof(uiSolidShader_));
        GLSL_Shutdown();
        cafeGLSLCompilerActive_ = false;
        return false;
    }

    meshUnshadedShaderLoaded_ = compileRuntimeShaderGroup(&meshUnshadedShader_,
                                                          kRuntimeMeshUnshadedVertexShader,
                                                          kRuntimeMeshUnshadedPixelShader,
                                                          "mesh-unshaded");
    meshLitPow8ShaderLoaded_ = compileRuntimeShaderGroup(&meshLitPow8Shader_,
                                                         kRuntimeMeshVertexShader,
                                                         kRuntimeMeshLitPow8PixelShader,
                                                         "mesh-lit-pow8");
    meshLitFastShaderLoaded_ = compileRuntimeShaderGroup(&meshLitFastShader_,
                                                         kRuntimeMeshVertexShader,
                                                         kRuntimeMeshLitFastPixelShader,
                                                         "mesh-lit-fast");
    meshLitPow4ShaderLoaded_ = compileRuntimeShaderGroup(&meshLitPow4Shader_,
                                                         kRuntimeMeshVertexShader,
                                                         kRuntimeMeshLitPow4PixelShader,
                                                         "mesh-lit-pow4");
    meshLitFast2ShaderLoaded_ = compileRuntimeShaderGroup(&meshLitFast2Shader_,
                                                          kRuntimeMeshVertexShader,
                                                          kRuntimeMeshLitFast2PixelShader,
                                                          "mesh-lit-fast2");
    meshLitPow2ShaderLoaded_ = compileRuntimeShaderGroup(&meshLitPow2Shader_,
                                                         kRuntimeMeshVertexShader,
                                                         kRuntimeMeshLitPow2PixelShader,
                                                         "mesh-lit-pow2");
    meshLitAtt1_4ShaderLoaded_ = compileRuntimeShaderGroup(&meshLitAtt1_4Shader_,
                                                           kRuntimeMeshVertexShader,
                                                           kRuntimeMeshLitAtt1_4PixelShader,
                                                           "mesh-lit-att1-4");
    meshLitAtt1_2ShaderLoaded_ = compileRuntimeShaderGroup(&meshLitAtt1_2Shader_,
                                                           kRuntimeMeshVertexShader,
                                                           kRuntimeMeshLitAtt1_2PixelShader,
                                                           "mesh-lit-att1-2");
    meshLitAtt1_8ShaderLoaded_ = compileRuntimeShaderGroup(&meshLitAtt1_8Shader_,
                                                           kRuntimeMeshVertexShader,
                                                           kRuntimeMeshLitAtt1_8PixelShader,
                                                           "mesh-lit-att1-8");
    meshLitAtt1_5ShaderLoaded_ = compileRuntimeShaderGroup(&meshLitAtt1_5Shader_,
                                                           kRuntimeMeshVertexShader,
                                                           kRuntimeMeshLitAtt1_5PixelShader,
                                                           "mesh-lit-att1-5");
    meshLitAtt1_1ShaderLoaded_ = compileRuntimeShaderGroup(&meshLitAtt1_1Shader_,
                                                           kRuntimeMeshVertexShader,
                                                           kRuntimeMeshLitAtt1_1PixelShader,
                                                           "mesh-lit-att1-1");
    meshLitDir1ShaderLoaded_ = compileRuntimeShaderGroup(&meshLitDir1Shader_,
                                                         kRuntimeMeshDirVertexShader,
                                                         kRuntimeMeshLitDir1PixelShader,
                                                         "mesh-lit-dir1");
    meshLit0ShaderLoaded_ = compileRuntimeShaderGroup(&meshLit0Shader_,
                                                      kRuntimeMeshUnshadedVertexShader,
                                                      kRuntimeMeshLit0PixelShader,
                                                      "mesh-lit-0");

    cafeGLSLRuntimeShaders_ = true;
    meshUsesUniformBlocks_ = true;
    uiUsesUniformBlocks_ = true;
    meshShaderLoaded_ = true;
    uiShaderLoaded_ = true;
    uiSolidShaderLoaded_ = uiSolidOk;
    meshShaderProgramInvalidated_ = true;
    uiShaderProgramInvalidated_ = true;
    uiSolidShaderProgramInvalidated_ = uiSolidOk;
    meshShaderPath_ = "CafeGLSL runtime mesh";
    uiShaderPath_ = "CafeGLSL runtime ui";
    meshShaderFileBytes_ = static_cast<uint32_t>(std::strlen(kRuntimeMeshVertexShader) +
                                                 std::strlen(kRuntimeMeshPixelShader));
    uiShaderFileBytes_ = static_cast<uint32_t>(std::strlen(kRuntimeUIVertexShader) +
                                               std::strlen(kRuntimeUIPixelShader));
    if (!uiSolidOk) {
        WHBLogPrintf("GX2Renderer: CafeGLSL ui-solid unavailable; filled rects will use textured UI fallback");
    }
    return true;
}

inline bool GX2Renderer::loadOfflineShaders(const char* shaderDir) {
    struct Entry { WHBGfxShaderGroup* group; const char* name; };
    Entry entries[] = {
        {&meshShader_, "mesh"},
        {&meshUnshadedShader_, "mesh-unshaded"},
        {&meshLitPow8Shader_, "mesh-lit-pow8"},
        {&meshLitFastShader_, "mesh-lit-fast"},
        {&meshLitPow4Shader_, "mesh-lit-pow4"},
        {&meshLitFast2Shader_, "mesh-lit-fast2"},
        {&meshLitPow2Shader_, "mesh-lit-pow2"},
        {&meshLitAtt1_4Shader_, "mesh-lit-att1-4"},
        {&meshLitAtt1_2Shader_, "mesh-lit-att1-2"},
        {&meshLitAtt1_8Shader_, "mesh-lit-att1-8"},
        {&meshLitAtt1_5Shader_, "mesh-lit-att1-5"},
        {&meshLitAtt1_1Shader_, "mesh-lit-att1-1"},
        {&meshLitDir1Shader_, "mesh-lit-dir1"},
        {&meshLit0Shader_, "mesh-lit-0"},
        {&uiShader_, "ui"},
        {&uiSolidShader_, "ui-solid"},
        {&postShaderNoCas_, "post-native"},
        {&postShaderNoCasEnvOnly_, "post-native-envonly"},
        {&postShader_, "post-cas"},
        {&postShaderLightCas_, "post-cas-light"},
        {&postShaderLightCasEnvOnly_, "post-cas-light-envonly"},
        {&skyShader_, "sky"},
        {&proceduralSkyShader_, "procedural-sky"},
        {&skyCopyShader_, "sky-copy"},
        {&lobbyBleedShader_, "lobby-bleed"},
        {&lobbyGrainShader_, "lobby-grain"},
    };
    auto cleanup = [&] {
        for (auto& entry : entries) {
            if (entry.group->vertexShader || entry.group->pixelShader) WHBGfxFreeShaderGroup(entry.group);
            std::memset(entry.group, 0, sizeof(*entry.group));
        }
    };
    for (auto& entry : entries) {
        const std::string path = std::string(shaderDir) + "/native-" + entry.name + ".gsh";
        if (!loadShaderGroup(entry.group, path.c_str()) || !entry.group->vertexShader || !entry.group->pixelShader ||
            entry.group->vertexShader->mode != GX2_SHADER_MODE_UNIFORM_BLOCK ||
            entry.group->pixelShader->mode != GX2_SHADER_MODE_UNIFORM_BLOCK) {
            cleanup(); return false;
        }
    }
    for (auto* post : {&postShaderNoCas_, &postShaderNoCasEnvOnly_, &postShader_, &postShaderLightCas_, &postShaderLightCasEnvOnly_, &skyShader_, &proceduralSkyShader_, &skyCopyShader_, &lobbyBleedShader_, &lobbyGrainShader_}) {
        if (!WHBGfxInitShaderAttribute(post, "aPosition", 0, 0, GX2_ATTRIB_FORMAT_FLOAT_32_32)) {
            cleanup(); return false;
        }
        WHBGfxInitFetchShader(post);
        if (!post->fetchShader.program) { cleanup(); return false; }
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, post->fetchShader.program, post->fetchShader.size);
    }
    meshShaderLoaded_ = meshUnshadedShaderLoaded_ = meshLitPow8ShaderLoaded_ =
        meshLitFastShaderLoaded_ = meshLitPow4ShaderLoaded_ =
        meshLitFast2ShaderLoaded_ = meshLitPow2ShaderLoaded_ =
        meshLitAtt1_4ShaderLoaded_ = meshLitAtt1_2ShaderLoaded_ =
        meshLitAtt1_8ShaderLoaded_ = meshLitAtt1_5ShaderLoaded_ =
        meshLitAtt1_1ShaderLoaded_ = meshLitDir1ShaderLoaded_ =
        meshLit0ShaderLoaded_ = true;
    uiShaderLoaded_ = uiSolidShaderLoaded_ = true;
    meshUsesUniformBlocks_ = uiUsesUniformBlocks_ = true;
    postShaderLoaded_ = postShaderNoCasLoaded_ = postShaderNoCasEnvOnlyLoaded_ =
        postShaderLightCasLoaded_ = postShaderLightCasEnvOnlyLoaded_ = true;
    postSamplerLoc_ = postNoCasSamplerLoc_ = postNoCasEnvOnlySamplerLoc_ =
        postLightCasSamplerLoc_ = postLightCasEnvOnlySamplerLoc_ = 0;
    skyShaderLoaded_ = true;
    lobbyShadersLoaded_ = true;
    GX2InitSampler(&skySampler_, GX2_TEX_CLAMP_MODE_WRAP, GX2_TEX_XY_FILTER_MODE_LINEAR);
    offlineShaders_ = true;
    WHBLogPrintf("[Shader] loaded 26 precompiled CafeGLSL pairs; runtime compiler unnecessary");
    return true;
}

inline bool GX2Renderer::loadShaderGroup(WHBGfxShaderGroup* group,
                                          const char* gshPath) {
    // Read the .gsh binary from disk.
    std::FILE* fp = std::fopen(gshPath, "rb");
    if (!fp) {
        WHBLogPrintf("GX2Renderer: shader not found: %s", gshPath);
        return false;
    }
    std::fseek(fp, 0, SEEK_END);
    long sz = std::ftell(fp);
    std::fseek(fp, 0, SEEK_SET);
    if (sz <= 0) { std::fclose(fp); return false; }

    void* buf = memalign(64, static_cast<std::size_t>(sz));
    if (!buf) { std::fclose(fp); return false; }
    std::fread(buf, 1, static_cast<std::size_t>(sz), fp);
    std::fclose(fp);

    if (!WHBGfxLoadGFDShaderGroup(group, 0, buf)) {
        WHBLogPrintf("GX2Renderer: WHBGfxLoadGFDShaderGroup failed: %s", gshPath);
        free(buf);
        return false;
    }
    free(buf); // WHBGfx copied the data into GPU memory

    if (std::strstr(gshPath, "mesh.gsh")) {
        meshShaderPath_ = gshPath;
        meshShaderFileBytes_ = static_cast<uint32_t>(sz);
    } else if (std::strstr(gshPath, "ui.gsh")) {
        uiShaderPath_ = gshPath;
        uiShaderFileBytes_ = static_cast<uint32_t>(sz);
    }

    bool programsInvalidated = false;

    // Real Wii U requires the shader program uploads to be invalidated out of
    // the CPU cache before GPU fetch. Cemu is permissive here, but hardware can
    // silently render nothing when loaded GFD programs stay dirty in dcache.
    if (group->vertexShader && group->vertexShader->program && group->vertexShader->size) {
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER,
                      group->vertexShader->program,
                      group->vertexShader->size);
        programsInvalidated = true;
    }
    if (group->pixelShader && group->pixelShader->program && group->pixelShader->size) {
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER,
                      group->pixelShader->program,
                      group->pixelShader->size);
        programsInvalidated = true;
    }
    if (std::strstr(gshPath, "mesh.gsh")) {
        meshShaderProgramInvalidated_ = programsInvalidated;
    } else if (std::strstr(gshPath, "ui.gsh")) {
        uiShaderProgramInvalidated_ = programsInvalidated;
    }
    WHBLogPrintf("GX2Renderer: shader cache invalidated '%s' (VS=%u PS=%u)",
                 gshPath,
                 group->vertexShader ? group->vertexShader->size : 0u,
                 group->pixelShader ? group->pixelShader->size : 0u);
    return true;
}

inline bool GX2Renderer::createDepthBuffer() {
    // WHBGfxInit() creates and manages all render targets (TV/DRC color + depth)
    // inside its own MEM1 sub-heap.  Calling MEMGetBaseHeapHandle(MEM_BASE_HEAP_MEM1)
    // and then MEMAllocFromExpHeapEx crashes (SIGBUS / signal 10) because the base
    // MEM1 heap at 0xF4000000 has been consumed and invalidated by WHBGfxInit.
    // The correct approach is to obtain WHBGfx's already-allocated GX2DepthBuffer.
    tvDepthBuffer_ = WHBGfxGetTVDepthBuffer();
    if (!tvDepthBuffer_) {
        WHBLogPrintf("GX2Renderer: WHBGfxGetTVDepthBuffer() returned null");
        return false;
    }

    drcDepthBuffer_ = WHBGfxGetDRCDepthBuffer();
    if (drcDepthBuffer_) {
        drcDepthAvailable_ = true;
    } else {
        // Cemu may alias or omit the DRC depth buffer; keep a safe fallback so
        // emulation behaviour does not regress while hardware gets the correct
        // per-display buffer.
        drcDepthBuffer_ = tvDepthBuffer_;
        drcDepthAvailable_ = false;
        WHBLogPrintf("GX2Renderer: WHBGfxGetDRCDepthBuffer() returned null, falling back to TV depth buffer");
    }
    return true;
}

// ── Screen-space post-processing setup ──────────────────────────────────────────
inline bool GX2Renderer::createPostColorBuffers() {
    // One offscreen colour target per display, sized to the WHBGfx scan colour
    // buffer (so it matches the WHBGfx depth buffer dimensions and can share it).
    GX2ColorBuffer* scan[2] = { WHBGfxGetTVColourBuffer(), WHBGfxGetDRCColourBuffer() };
    bool anyReady = false;
    for (int i = 0; i < 2; ++i) {
        postColorReady_[i] = false;
        postColorGX2R_[i] = false;
        if (!scan[i]) {
            // DRC may be absent on some configs; TV is the one that must succeed.
            continue;
        }
        const uint32_t w = scan[i]->surface.width;
        const uint32_t h = scan[i]->surface.height;

        GX2ColorBuffer& c = postColor_[i];
        std::memset(&c, 0, sizeof(c));
        c.surface.use       = static_cast<GX2SurfaceUse>(GX2_SURFACE_USE_TEXTURE | GX2_SURFACE_USE_COLOR_BUFFER);
        c.surface.dim       = GX2_SURFACE_DIM_TEXTURE_2D;
        c.surface.width     = w;
        c.surface.height    = h;
        c.surface.depth     = 1;
        c.surface.mipLevels = 1;
        c.surface.format    = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
        c.surface.aa        = GX2_AA_MODE1X;
        c.surface.tileMode  = GX2_TILE_MODE_DEFAULT;
        c.viewNumSlices     = 1;
        GX2CalcSurfaceSizeAndAlignment(&c.surface);
        GX2InitColorBufferRegs(&c);
        // Use WHB's registered GX2R allocator to reach its MEM1 heap safely.
        // The base MEM1 heap handle is not valid after WHBGfx has partitioned it.
        const auto fastFlags=static_cast<GX2RResourceFlags>(GX2R_RESOURCE_BIND_TEXTURE |
            GX2R_RESOURCE_BIND_COLOR_BUFFER | GX2R_RESOURCE_USAGE_GPU_READ |
            GX2R_RESOURCE_USAGE_GPU_WRITE | GX2R_RESOURCE_USAGE_FORCE_MEM1);
        postColorGX2R_[i]=GX2RCreateSurface(&c.surface,fastFlags);
        if (!postColorGX2R_[i]) c.surface.image = memalign(c.surface.alignment, c.surface.imageSize);
        if (!c.surface.image) {
            WHBLogPrintf("GX2Renderer: post colour[%d] alloc failed (size=%u)", i, c.surface.imageSize);
            std::memset(&c, 0, sizeof(c));
            continue;
        }
        GX2InitColorBufferRegs(&c);
        std::memset(c.surface.image, 0, c.surface.imageSize);
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, c.surface.image, c.surface.imageSize);

        // Wrap the same surface as a sampleable texture.
        GX2Texture& t = postTex_[i];
        std::memset(&t, 0, sizeof(t));
        t.surface          = c.surface;
        t.surface.use      = GX2_SURFACE_USE_TEXTURE;
        t.viewFirstMip     = 0;
        t.viewNumMips      = 1;
        t.viewFirstSlice   = 0;
        t.viewNumSlices    = 1;
        t.compMap          = 0x00010203u;   // RGBA identity swizzle
        GX2InitTextureRegs(&t);

        postColorReady_[i] = true;
        postColorDirty_[i] = true;
        anyReady = true;
        WHBLogPrintf("GX2Renderer: post target[%d] ready %ux%u image=%p size=%u align=%u",
                     i, w, h, c.surface.image, c.surface.imageSize, c.surface.alignment);
        WHBLogPrintf("[Memory] post target[%d] %s",i,postColorGX2R_[i] ? "MEM1 eDRAM" : "MEM2 fallback");
    }
    return anyReady;
}

inline void GX2Renderer::destroyPostColorBuffers(bool gpuActive) {
    for (int i = 0; i < 2; ++i) {
        if (postColorGX2R_[i]) {
            if (gpuActive) {
                GX2RDestroySurfaceEx(&postColor_[i].surface, GX2R_RESOURCE_BIND_NONE);
            }
        } else if (postColor_[i].surface.image) {
            free(postColor_[i].surface.image);
        }
        postColorGX2R_[i] = false;
        std::memset(&postColor_[i], 0, sizeof(postColor_[i]));
        std::memset(&postTex_[i], 0, sizeof(postTex_[i]));
        postColorReady_[i] = false;
    }
}

inline uint32_t GX2Renderer::procCallbackReleased(void* context) {
    auto* self = static_cast<GX2Renderer*>(context);
    if (!self || !self->initialized_) return 0;
    if (self->hasForeground_) {
        GX2DrawDone();
        self->destroyPostColorBuffers(true);
        self->hasForeground_ = false;
    }
    return 0;
}

inline uint32_t GX2Renderer::procCallbackAcquired(void* context) {
    auto* self = static_cast<GX2Renderer*>(context);
    if (!self || !self->initialized_) return 0;
    self->hasForeground_ = true;
    self->tvDepthBuffer_ = WHBGfxGetTVDepthBuffer();
    self->drcDepthBuffer_ = WHBGfxGetDRCDepthBuffer();
    self->drcDepthAvailable_ = (self->drcDepthBuffer_ != nullptr);
    if (self->postReady_) {
        self->createPostColorBuffers();
    }
    return 0;
}

inline bool GX2Renderer::createPostTargets() {
    GX2ColorBuffer* scan[2] = { WHBGfxGetTVColourBuffer(), WHBGfxGetDRCColourBuffer() };
    const bool anyReady = createPostColorBuffers();

    for (int i=0;i<2;++i) {
        auto& c=skyQuarterColor_[i];
        c.surface.use=static_cast<GX2SurfaceUse>(GX2_SURFACE_USE_TEXTURE|GX2_SURFACE_USE_COLOR_BUFFER);
        c.surface.dim=GX2_SURFACE_DIM_TEXTURE_2D;
        c.surface.width=std::max(1u,scan[i] ? scan[i]->surface.width/4u : 1u);
        c.surface.height=std::max(1u,scan[i] ? scan[i]->surface.height/4u : 1u);
        c.surface.depth=1;c.surface.mipLevels=1;c.surface.format=GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
        c.surface.aa=GX2_AA_MODE1X;c.surface.tileMode=GX2_TILE_MODE_DEFAULT;c.viewNumSlices=1;
        GX2CalcSurfaceSizeAndAlignment(&c.surface);GX2InitColorBufferRegs(&c);
        c.surface.image=memalign(c.surface.alignment,c.surface.imageSize);
        if(!c.surface.image)return false;
        GX2InitColorBufferRegs(&c);
        auto& t=skyQuarterTexture_[i];t.surface=c.surface;t.surface.use=GX2_SURFACE_USE_TEXTURE;
        t.viewNumMips=1;t.viewNumSlices=1;t.compMap=0x00010203u;GX2InitTextureRegs(&t);
        auto& depth=skyQuarterDepth_[i];depth.surface=c.surface;
        depth.surface.image=nullptr;depth.surface.use=GX2_SURFACE_USE_DEPTH_BUFFER;
        depth.surface.format=GX2_SURFACE_FORMAT_FLOAT_R32;depth.viewNumSlices=1;depth.depthClear=1.f;
        GX2CalcSurfaceSizeAndAlignment(&depth.surface);GX2InitDepthBufferRegs(&depth);
        depth.surface.image=memalign(depth.surface.alignment,depth.surface.imageSize);
        if(!depth.surface.image)return false;
        GX2InitDepthBufferRegs(&depth);
    }
    // Linear-clamp sampler for sampling the scene render target.
    GX2InitSampler(&postSampler_, GX2_TEX_CLAMP_MODE_CLAMP, GX2_TEX_XY_FILTER_MODE_LINEAR);

    return anyReady;
}

inline bool GX2Renderer::buildPostFSBuffer() {
    // Oversized full-screen triangle in NDC (covers the viewport; excess clipped).
    static const float kTri[6] = {
        -1.0f, -1.0f,
         3.0f, -1.0f,
        -1.0f,  3.0f,
    };
    postFSVBO_ = memalign(kVBOAlignment, sizeof(kTri));
    if (!postFSVBO_) {
        WHBLogPrintf("GX2Renderer: post FS triangle alloc failed");
        return false;
    }
    std::memcpy(postFSVBO_, kTri, sizeof(kTri));
    DCFlushRange(postFSVBO_, sizeof(kTri));
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, postFSVBO_, sizeof(kTri));
    return true;
}

inline bool GX2Renderer::compilePostShader() {
    // Post-processing requires CafeGLSL (runtime compile + uniform blocks); the GFD
    // fallback path does not provide the post shader, so post stays off there.
    if (!cafeGLSLCompilerActive_) {
        WHBLogPrintf("GX2Renderer: post shader skipped (CafeGLSL compiler inactive)");
        return false;
    }

    // Compile the lightweight native-resolution post shader FIRST (tiny IR, zero CAS overhead).
    if (compileRuntimeShaderGroup(&postShaderNoCas_, kRuntimePostVertexShader,
                                  kRuntimePostNoCasPixelShader, "post-native")) {
        if (WHBGfxInitShaderAttribute(&postShaderNoCas_, "aPosition", 0, 0, GX2_ATTRIB_FORMAT_FLOAT_32_32)) {
            WHBGfxInitFetchShader(&postShaderNoCas_);
            if (postShaderNoCas_.fetchShader.program && postShaderNoCas_.fetchShader.size) {
                GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER,
                              postShaderNoCas_.fetchShader.program, postShaderNoCas_.fetchShader.size);
            }
            postNoCasSamplerLoc_ = 0;
            if (postShaderNoCas_.pixelShader) {
                for (uint32_t i = 0; i < postShaderNoCas_.pixelShader->samplerVarCount; ++i) {
                    const GX2SamplerVar& sv = postShaderNoCas_.pixelShader->samplerVars[i];
                    if (sv.name && std::strcmp(sv.name, "uScene") == 0) {
                        postNoCasSamplerLoc_ = sv.location;
                        break;
                    }
                }
            }
            postShaderNoCasLoaded_ = true;
        }
    }

    std::string postSource=kRuntimePostPixelShader;
    postSource.replace(postSource.find("// CAS_IMPLEMENTATION"),std::strlen("// CAS_IMPLEMENTATION"),kFidelityFXCasSource);
    if (!compileRuntimeShaderGroup(&postShader_, kRuntimePostVertexShader,
                                   postSource.c_str(), "post+FidelityFX CAS")) {
        return postShaderNoCasLoaded_;
    }
    const bool posOk = WHBGfxInitShaderAttribute(
        &postShader_, "aPosition", 0, 0, GX2_ATTRIB_FORMAT_FLOAT_32_32);
    if (!posOk) {
        WHBLogPrintf("GX2Renderer: post shader aPosition attribute missing");
        if (postShader_.vertexShader) GLSL_FreeVertexShader(postShader_.vertexShader);
        if (postShader_.pixelShader)  GLSL_FreePixelShader(postShader_.pixelShader);
        std::memset(&postShader_, 0, sizeof(postShader_));
        return postShaderNoCasLoaded_;
    }
    WHBGfxInitFetchShader(&postShader_);
    if (postShader_.fetchShader.program && postShader_.fetchShader.size) {
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER,
                      postShader_.fetchShader.program, postShader_.fetchShader.size);
    }
    // Resolve the scene sampler location.
    postSamplerLoc_ = 0;
    if (postShader_.pixelShader) {
        for (uint32_t i = 0; i < postShader_.pixelShader->samplerVarCount; ++i) {
            const GX2SamplerVar& sv = postShader_.pixelShader->samplerVars[i];
            if (sv.name && std::strcmp(sv.name, "uScene") == 0) {
                postSamplerLoc_ = sv.location;
                break;
            }
        }
    }
    postShaderLoaded_ = true;
    WHBLogPrintf("GX2Renderer: post shader ready (sampler uScene loc=%u, fetch=%u)",
                 postSamplerLoc_, postShader_.fetchShader.size);
    return true;
}

inline void GX2Renderer::destroyPostTargets(bool gpuActive) {
    for(int i=0;i<2;++i) {
        if(skyQuarterColor_[i].surface.image)free(skyQuarterColor_[i].surface.image);
        if(skyQuarterDepth_[i].surface.image)free(skyQuarterDepth_[i].surface.image);
        std::memset(&skyQuarterDepth_[i],0,sizeof(skyQuarterDepth_[i]));
        std::memset(&skyQuarterColor_[i],0,sizeof(skyQuarterColor_[i]));
        std::memset(&skyQuarterTexture_[i],0,sizeof(skyQuarterTexture_[i]));
    }
    for(auto* group:{&proceduralSkyShader_,&skyCopyShader_}) {
        if(group->pixelShader)WHBGfxFreeShaderGroup(group);
        std::memset(group,0,sizeof(*group));
    }
    destroyPostColorBuffers(gpuActive);
    if (postFSVBO_) { free(postFSVBO_); postFSVBO_ = nullptr; }
    if (lobbyShadersLoaded_) {
        WHBGfxFreeShaderGroup(&lobbyBleedShader_); WHBGfxFreeShaderGroup(&lobbyGrainShader_);
        lobbyShadersLoaded_ = false;
    }
    if (skyShaderLoaded_) { WHBGfxFreeShaderGroup(&skyShader_); std::memset(&skyShader_,0,sizeof(skyShader_)); skyShaderLoaded_=false; }
    if (postShaderLoaded_ && offlineShaders_) {
        WHBGfxFreeShaderGroup(&postShader_);
        std::memset(&postShader_, 0, sizeof(postShader_));
        postShaderLoaded_ = false;
    }
    if (postShaderLoaded_) {
        if (postShader_.fetchShaderProgram) {
            free(postShader_.fetchShaderProgram);
            postShader_.fetchShaderProgram = nullptr;
        }
        if (postShader_.vertexShader) GLSL_FreeVertexShader(postShader_.vertexShader);
        if (postShader_.pixelShader)  GLSL_FreePixelShader(postShader_.pixelShader);
        std::memset(&postShader_, 0, sizeof(postShader_));
        postShaderLoaded_ = false;
    }
    if (postShaderNoCasLoaded_ && offlineShaders_) {
        WHBGfxFreeShaderGroup(&postShaderNoCas_);
        std::memset(&postShaderNoCas_, 0, sizeof(postShaderNoCas_));
        postShaderNoCasLoaded_ = false;
    }
    if (postShaderNoCasLoaded_) {
        if (postShaderNoCas_.fetchShaderProgram) {
            free(postShaderNoCas_.fetchShaderProgram);
            postShaderNoCas_.fetchShaderProgram = nullptr;
        }
        if (postShaderNoCas_.vertexShader) GLSL_FreeVertexShader(postShaderNoCas_.vertexShader);
        if (postShaderNoCas_.pixelShader)  GLSL_FreePixelShader(postShaderNoCas_.pixelShader);
        std::memset(&postShaderNoCas_, 0, sizeof(postShaderNoCas_));
        postShaderNoCasLoaded_ = false;
    }
    if (postShaderLightCasLoaded_ && offlineShaders_) {
        WHBGfxFreeShaderGroup(&postShaderLightCas_);
        std::memset(&postShaderLightCas_, 0, sizeof(postShaderLightCas_));
        postShaderLightCasLoaded_ = false;
    }
    if (postShaderLightCasLoaded_) {
        if (postShaderLightCas_.fetchShaderProgram) {
            free(postShaderLightCas_.fetchShaderProgram);
            postShaderLightCas_.fetchShaderProgram = nullptr;
        }
        if (postShaderLightCas_.vertexShader) GLSL_FreeVertexShader(postShaderLightCas_.vertexShader);
        if (postShaderLightCas_.pixelShader)  GLSL_FreePixelShader(postShaderLightCas_.pixelShader);
        std::memset(&postShaderLightCas_, 0, sizeof(postShaderLightCas_));
        postShaderLightCasLoaded_ = false;
    }
    if (postShaderNoCasEnvOnlyLoaded_ && offlineShaders_) {
        WHBGfxFreeShaderGroup(&postShaderNoCasEnvOnly_);
        std::memset(&postShaderNoCasEnvOnly_, 0, sizeof(postShaderNoCasEnvOnly_));
        postShaderNoCasEnvOnlyLoaded_ = false;
    }
    if (postShaderLightCasEnvOnlyLoaded_ && offlineShaders_) {
        WHBGfxFreeShaderGroup(&postShaderLightCasEnvOnly_);
        std::memset(&postShaderLightCasEnvOnly_, 0, sizeof(postShaderLightCasEnvOnly_));
        postShaderLightCasEnvOnlyLoaded_ = false;
    }
    postReady_ = false;
}

#if OPENBR_HW_DEPTH
inline bool GX2Renderer::createSceneDepthAndContext() {
    GX2ColorBuffer* cb[2] = { WHBGfxGetTVColourBuffer(), WHBGfxGetDRCColourBuffer() };
    for (int i = 0; i < 2; ++i) {
        const uint32_t w = cb[i] ? cb[i]->surface.width  : (i ? kDRCWidth  : kTVWidth);
        const uint32_t h = cb[i] ? cb[i]->surface.height : (i ? kDRCHeight : kTVHeight);

        GX2DepthBuffer& d = sceneDepth_[i];
        std::memset(&d, 0, sizeof(d));
        d.surface.use       = GX2_SURFACE_USE_DEPTH_BUFFER;
        d.surface.dim       = GX2_SURFACE_DIM_TEXTURE_2D;
        d.surface.width     = w;
        d.surface.height    = h;
        d.surface.depth     = 1;
        d.surface.mipLevels = 1;
        d.surface.format    = GX2_SURFACE_FORMAT_FLOAT_R32;
        d.surface.aa        = GX2_AA_MODE1X;
        d.surface.tileMode  = GX2_TILE_MODE_DEFAULT;
        d.viewNumSlices     = 1;
        d.depthClear        = 1.0f;
        GX2CalcSurfaceSizeAndAlignment(&d.surface);
        GX2InitDepthBufferRegs(&d);
        d.surface.image = memalign(d.surface.alignment, d.surface.imageSize);
        if (!d.surface.image) {
            WHBLogPrintf("GX2Renderer: scene depth[%d] alloc failed (size=%u)", i, d.surface.imageSize);
            return false;
        }
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, d.surface.image, d.surface.imageSize);

        // Own colour render target. The depth test on this console only works when
        // we render into OUR OWN colour buffer (not WHBGfx's), then copy it to the
        // scan buffer. This is the immaterial-wiiu-demo pattern.
        GX2ColorBuffer& c = sceneColor_[i];
        std::memset(&c, 0, sizeof(c));
        c.surface.use       = static_cast<GX2SurfaceUse>(GX2_SURFACE_USE_TEXTURE | GX2_SURFACE_USE_COLOR_BUFFER);
        c.surface.dim       = GX2_SURFACE_DIM_TEXTURE_2D;
        c.surface.width     = w;
        c.surface.height    = h;
        c.surface.depth     = 1;
        c.surface.mipLevels = 1;
        c.surface.format    = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
        c.surface.aa        = GX2_AA_MODE1X;
        c.surface.tileMode  = GX2_TILE_MODE_DEFAULT;
        c.viewNumSlices     = 1;
        GX2CalcSurfaceSizeAndAlignment(&c.surface);
        GX2InitColorBufferRegs(&c);
        c.surface.image = memalign(c.surface.alignment, c.surface.imageSize);
        if (!c.surface.image) {
            WHBLogPrintf("GX2Renderer: scene colour[%d] alloc failed (size=%u)", i, c.surface.imageSize);
            return false;
        }
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, c.surface.image, c.surface.imageSize);

        sceneCtx_[i] = static_cast<GX2ContextState*>(
            memalign(GX2_CONTEXT_STATE_ALIGNMENT, sizeof(GX2ContextState)));
        if (!sceneCtx_[i]) {
            WHBLogPrintf("GX2Renderer: scene context[%d] alloc failed", i);
            return false;
        }
        GX2SetupContextStateEx(sceneCtx_[i], TRUE);
    }
    sceneDepthReady_ = true;
    WHBLogPrintf("GX2Renderer: HW depth ready (TV %ux%u, DRC %ux%u)",
                 sceneDepth_[0].surface.width, sceneDepth_[0].surface.height,
                 sceneDepth_[1].surface.width, sceneDepth_[1].surface.height);
    return true;
}

inline void GX2Renderer::destroySceneDepthAndContext() {
    for (int i = 0; i < 2; ++i) {
        if (sceneDepth_[i].surface.image) {
            free(sceneDepth_[i].surface.image);
        }
        std::memset(&sceneDepth_[i], 0, sizeof(sceneDepth_[i]));
        if (sceneColor_[i].surface.image) {
            free(sceneColor_[i].surface.image);
        }
        std::memset(&sceneColor_[i], 0, sizeof(sceneColor_[i]));
        if (sceneCtx_[i]) {
            free(sceneCtx_[i]);
            sceneCtx_[i] = nullptr;
        }
    }
    sceneDepthReady_ = false;
}
#endif

inline bool GX2Renderer::setupStandardMeshAttribs(WHBGfxShaderGroup* group, const char* label, bool hasNormal) {
    const bool posOk = WHBGfxInitShaderAttribute(
        group, "aPosition", 0,  0, GX2_ATTRIB_FORMAT_FLOAT_32_32_32);
    const bool uvOk = WHBGfxInitShaderAttribute(
        group, "aTexCoord0", 0, 12, GX2_ATTRIB_FORMAT_FLOAT_32_32);
    const bool colorOk = WHBGfxInitShaderAttribute(
        group, "aColor",    0, 32, GX2_ATTRIB_FORMAT_UNORM_8_8_8_8);
    const bool normalOk = hasNormal
        ? WHBGfxInitShaderAttribute(group, "aNormal", 0, 20, GX2_ATTRIB_FORMAT_FLOAT_32_32_32)
        : true;

    if (!posOk || !uvOk || !colorOk) {
        WHBLogPrintf("GX2Renderer: %s shader attributes missing (pos=%d uv=%d color=%d normal=%d)",
                     label, posOk ? 1 : 0, uvOk ? 1 : 0, colorOk ? 1 : 0, normalOk ? 1 : 0);
        return false;
    }

    WHBGfxInitFetchShader(group);
    if (group->fetchShader.program && group->fetchShader.size) {
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER,
                      group->fetchShader.program,
                      group->fetchShader.size);
        if (group == &meshShader_) meshFetchShaderInvalidated_ = true;
    }
    WHBLogPrintf("GX2Renderer: %s fetch shader invalidated size=%u",
                 label, group->fetchShader.size);
    return true;
}

inline bool GX2Renderer::setupSkinnedMeshAttribs(WHBGfxShaderGroup* group, const char* label, bool hasNormal) {
    const bool posOk     = WHBGfxInitShaderAttribute(group, "aPosition",  0,  0, GX2_ATTRIB_FORMAT_FLOAT_32_32_32);
    const bool uvOk      = WHBGfxInitShaderAttribute(group, "aTexCoord0", 0, 12, GX2_ATTRIB_FORMAT_FLOAT_32_32);
    const bool normalOk  = hasNormal
        ? WHBGfxInitShaderAttribute(group, "aNormal", 0, 20, GX2_ATTRIB_FORMAT_FLOAT_32_32_32)
        : true;
    const bool colorOk   = WHBGfxInitShaderAttribute(group, "aColor",     0, 32, GX2_ATTRIB_FORMAT_UNORM_8_8_8_8);
    const bool jointsOk  = WHBGfxInitShaderAttribute(group, "aJoints",    0, 36, GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32);
    const bool weightsOk = WHBGfxInitShaderAttribute(group, "aWeights",   0, 52, GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32);
    if (!posOk || !uvOk || !colorOk || !jointsOk || !weightsOk) {
        WHBLogPrintf("GX2Renderer: %s skinned shader attributes missing (pos=%d uv=%d col=%d norm=%d j=%d w=%d)",
                     label, posOk ? 1 : 0, uvOk ? 1 : 0, colorOk ? 1 : 0,
                     normalOk ? 1 : 0, jointsOk ? 1 : 0, weightsOk ? 1 : 0);
        return false;
    }
    WHBGfxInitFetchShader(group);
    if (!group->fetchShader.program) return false;
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER,
                  group->fetchShader.program,
                  group->fetchShader.size);
    WHBLogPrintf("GX2Renderer: %s fetch shader invalidated size=%u",
                 label, group->fetchShader.size);
    return true;
}

inline bool GX2Renderer::setupMeshShaderAttribs() {
    if (!setupStandardMeshAttribs(&meshShader_, "mesh", true)) return false;
    if (meshUnshadedShaderLoaded_ && !setupStandardMeshAttribs(&meshUnshadedShader_, "mesh-unshaded", false)) {
        WHBGfxFreeShaderGroup(&meshUnshadedShader_);
        std::memset(&meshUnshadedShader_, 0, sizeof(meshUnshadedShader_));
        meshUnshadedShaderLoaded_ = false;
    }
    if (meshLitPow8ShaderLoaded_ && !setupStandardMeshAttribs(&meshLitPow8Shader_, "mesh-lit-pow8", true)) {
        WHBGfxFreeShaderGroup(&meshLitPow8Shader_);
        std::memset(&meshLitPow8Shader_, 0, sizeof(meshLitPow8Shader_));
        meshLitPow8ShaderLoaded_ = false;
    }
    if (meshLitFastShaderLoaded_ && !setupStandardMeshAttribs(&meshLitFastShader_, "mesh-lit-fast", true)) {
        WHBGfxFreeShaderGroup(&meshLitFastShader_);
        std::memset(&meshLitFastShader_, 0, sizeof(meshLitFastShader_));
        meshLitFastShaderLoaded_ = false;
    }
    if (meshLitPow4ShaderLoaded_ && !setupStandardMeshAttribs(&meshLitPow4Shader_, "mesh-lit-pow4", true)) {
        WHBGfxFreeShaderGroup(&meshLitPow4Shader_);
        std::memset(&meshLitPow4Shader_, 0, sizeof(meshLitPow4Shader_));
        meshLitPow4ShaderLoaded_ = false;
    }
    if (meshLitFast2ShaderLoaded_ && !setupStandardMeshAttribs(&meshLitFast2Shader_, "mesh-lit-fast2", true)) {
        WHBGfxFreeShaderGroup(&meshLitFast2Shader_);
        std::memset(&meshLitFast2Shader_, 0, sizeof(meshLitFast2Shader_));
        meshLitFast2ShaderLoaded_ = false;
    }
    if (meshLitPow2ShaderLoaded_ && !setupStandardMeshAttribs(&meshLitPow2Shader_, "mesh-lit-pow2", true)) {
        WHBGfxFreeShaderGroup(&meshLitPow2Shader_);
        std::memset(&meshLitPow2Shader_, 0, sizeof(meshLitPow2Shader_));
        meshLitPow2ShaderLoaded_ = false;
    }
    if (meshLitAtt1_4ShaderLoaded_ && !setupStandardMeshAttribs(&meshLitAtt1_4Shader_, "mesh-lit-att1-4", true)) {
        WHBGfxFreeShaderGroup(&meshLitAtt1_4Shader_);
        std::memset(&meshLitAtt1_4Shader_, 0, sizeof(meshLitAtt1_4Shader_));
        meshLitAtt1_4ShaderLoaded_ = false;
    }
    if (meshLitAtt1_2ShaderLoaded_ && !setupStandardMeshAttribs(&meshLitAtt1_2Shader_, "mesh-lit-att1-2", true)) {
        WHBGfxFreeShaderGroup(&meshLitAtt1_2Shader_);
        std::memset(&meshLitAtt1_2Shader_, 0, sizeof(meshLitAtt1_2Shader_));
        meshLitAtt1_2ShaderLoaded_ = false;
    }
    if (meshLitAtt1_8ShaderLoaded_ && !setupStandardMeshAttribs(&meshLitAtt1_8Shader_, "mesh-lit-att1-8", true)) {
        WHBGfxFreeShaderGroup(&meshLitAtt1_8Shader_);
        std::memset(&meshLitAtt1_8Shader_, 0, sizeof(meshLitAtt1_8Shader_));
        meshLitAtt1_8ShaderLoaded_ = false;
    }
    if (meshLitAtt1_5ShaderLoaded_ && !setupStandardMeshAttribs(&meshLitAtt1_5Shader_, "mesh-lit-att1-5", true)) {
        WHBGfxFreeShaderGroup(&meshLitAtt1_5Shader_);
        std::memset(&meshLitAtt1_5Shader_, 0, sizeof(meshLitAtt1_5Shader_));
        meshLitAtt1_5ShaderLoaded_ = false;
    }
    if (meshLitAtt1_1ShaderLoaded_ && !setupStandardMeshAttribs(&meshLitAtt1_1Shader_, "mesh-lit-att1-1", true)) {
        WHBGfxFreeShaderGroup(&meshLitAtt1_1Shader_);
        std::memset(&meshLitAtt1_1Shader_, 0, sizeof(meshLitAtt1_1Shader_));
        meshLitAtt1_1ShaderLoaded_ = false;
    }
    if (meshLitDir1ShaderLoaded_ && !setupStandardMeshAttribs(&meshLitDir1Shader_, "mesh-lit-dir1", true)) {
        WHBGfxFreeShaderGroup(&meshLitDir1Shader_);
        std::memset(&meshLitDir1Shader_, 0, sizeof(meshLitDir1Shader_));
        meshLitDir1ShaderLoaded_ = false;
    }
    if (meshLit0ShaderLoaded_ && !setupStandardMeshAttribs(&meshLit0Shader_, "mesh-lit-0", false)) {
        WHBGfxFreeShaderGroup(&meshLit0Shader_);
        std::memset(&meshLit0Shader_, 0, sizeof(meshLit0Shader_));
        meshLit0ShaderLoaded_ = false;
    }
    return true;
}

inline bool GX2Renderer::setupUIShaderAttribs() {
    // UI vertex: vec2 position + vec2 UV = 16 bytes stride
    //   attrib 0: aPosition  — FLOAT_32_32 at offset 0
    //   attrib 1: aTexCoord0 — FLOAT_32_32 at offset 8
    const bool posOk = WHBGfxInitShaderAttribute(
        &uiShader_, "aPosition", 0, 0, GX2_ATTRIB_FORMAT_FLOAT_32_32);
    const bool uvOk = WHBGfxInitShaderAttribute(
        &uiShader_, "aTexCoord0", 0, 8, GX2_ATTRIB_FORMAT_FLOAT_32_32);

    if (!posOk || !uvOk) {
        WHBLogPrintf("GX2Renderer: UI shader attributes missing (pos=%d uv=%d)",
                     posOk ? 1 : 0, uvOk ? 1 : 0);
        return false;
    }

    WHBGfxInitFetchShader(&uiShader_);
    if (uiShader_.fetchShader.program && uiShader_.fetchShader.size) {
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER,
                      uiShader_.fetchShader.program,
                      uiShader_.fetchShader.size);
        uiFetchShaderInvalidated_ = true;
    }
    WHBLogPrintf("GX2Renderer: UI fetch shader invalidated size=%u",
                 uiShader_.fetchShader.size);
    for (uint32_t i = 0; i < uiShader_.numAttributes; ++i) {
        const GX2AttribStream& attr = uiShader_.attributes[i];
        WHBLogPrintf("GX2Renderer: UI attr[%u] loc=%u buf=%u off=%u fmt=%u type=%u mask=0x%08x swap=%u",
                     i,
                     attr.location,
                     attr.buffer,
                     attr.offset,
                     static_cast<unsigned>(attr.format),
                     static_cast<unsigned>(attr.type),
                     attr.mask,
                     static_cast<unsigned>(attr.endianSwap));
    }
    return true;
}

inline bool GX2Renderer::setupUISolidShaderAttribs() {
    if (!uiSolidShaderLoaded_) {
        return true;
    }

    // Solid UI vertex: vec2 NDC position + vec4 color = 24 bytes stride.
    // This path intentionally has no texture, no uniform block and no index
    // buffer; it mirrors the real-hardware-proven hello triangle draw model.
    const bool posOk = WHBGfxInitShaderAttribute(
        &uiSolidShader_, "aPosition", 0, 0, GX2_ATTRIB_FORMAT_FLOAT_32_32);
    const bool colorOk = WHBGfxInitShaderAttribute(
        &uiSolidShader_, "aColor", 0, 8, GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32);

    if (!posOk || !colorOk) {
        WHBLogPrintf("GX2Renderer: solid UI shader attributes missing (pos=%d color=%d)",
                     posOk ? 1 : 0, colorOk ? 1 : 0);
        WHBGfxFreeShaderGroup(&uiSolidShader_);
        uiSolidShaderLoaded_ = false;
        uiSolidShaderProgramInvalidated_ = false;
        uiSolidFetchShaderInvalidated_ = false;
        std::memset(&uiSolidShader_, 0, sizeof(uiSolidShader_));
        return true;
    }

    WHBGfxInitFetchShader(&uiSolidShader_);
    if (uiSolidShader_.fetchShader.program && uiSolidShader_.fetchShader.size) {
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER,
                      uiSolidShader_.fetchShader.program,
                      uiSolidShader_.fetchShader.size);
        uiSolidFetchShaderInvalidated_ = true;
    }
    WHBLogPrintf("GX2Renderer: solid UI fetch shader invalidated size=%u",
                 uiSolidShader_.fetchShader.size);
    for (uint32_t i = 0; i < uiSolidShader_.numAttributes; ++i) {
        const GX2AttribStream& attr = uiSolidShader_.attributes[i];
        WHBLogPrintf("GX2Renderer: solid UI attr[%u] loc=%u buf=%u off=%u fmt=%u type=%u mask=0x%08x swap=%u",
                     i,
                     attr.location,
                     attr.buffer,
                     attr.offset,
                     static_cast<unsigned>(attr.format),
                     static_cast<unsigned>(attr.type),
                     attr.mask,
                     static_cast<unsigned>(attr.endianSwap));
    }
    return true;
}

inline void GX2Renderer::resolveUniformLocations() {
    auto findPixelSamplerLocation = [](GX2PixelShader* shader, const char* name) -> uint32_t {
        if (!shader) {
            return 0;
        }
        for (uint32_t i = 0; i < shader->samplerVarCount; ++i) {
            const GX2SamplerVar& samplerVar = shader->samplerVars[i];
            if (samplerVar.name && std::strcmp(samplerVar.name, name) == 0) {
                return samplerVar.location;
            }
        }
        return 0;
    };

    // ── Mesh shader uniforms ──────────────────────────────────────────────────
    {
        GX2VertexShader* vs = meshShader_.vertexShader;
        GX2PixelShader*  ps = meshShader_.pixelShader;
        meshUniformFallbackActive_ = false;
        if (ps) for (uint32_t i=0; i<ps->uniformBlockCount; ++i) {
            const auto& block=ps->uniformBlocks[i];
            WHBLogPrintf("Mesh PS block %s offset=%u size=%u",block.name,block.offset,block.size);
        }
        if (vs) for (uint32_t i=0; i<vs->uniformBlockCount; ++i) {
            const auto& block=vs->uniformBlocks[i];
            WHBLogPrintf("Mesh VS block %s offset=%u size=%u",block.name,block.offset,block.size);
        }

        if (meshUsesUniformBlocks_) {
            meshUnif_MVP_offset = 0;
            meshUnif_Modulate_offset = 16;
            WHBLogPrintf("Mesh uniforms: CafeGLSL uniform block binding=0 MVP words=0..15 Mod=16..19");
        } else {
            const GX2UniformVar* uMVP = GX2GetVertexUniformVar(vs, "uMVP");
            if (uMVP) meshUnif_MVP_offset = uMVP->offset;

            const GX2UniformVar* uMod = GX2GetVertexUniformVar(vs, "uModulate");
            if (uMod) meshUnif_Modulate_offset = uMod->offset;

            // Canonical layout for this shader pair is:
            //   uMVP      -> reg 0..15
            //   uModulate -> reg 16..19
            // If reflection drops either uniform on hardware, use that layout
            // instead of letting the second upload overlap the MVP matrix.
            if (!uMVP || !uMod) {
                if (!uMVP) {
                    meshUnif_MVP_offset = 0;
                }
                if (!uMod) {
                    meshUnif_Modulate_offset = 16;
                }
                meshUniformFallbackActive_ = true;
                WHBLogPrintf("Mesh uniforms: reflection partial/missing, using fallback offsets MVP=%u Mod=%u",
                             meshUnif_MVP_offset,
                             meshUnif_Modulate_offset);
            }
        }

        meshUnif_Texture_loc = findPixelSamplerLocation(ps, "uTexture");
        WHBLogPrintf("Mesh uniforms: uMVP=%u uModulate=%u sampler=%u fallback=%u vsMode=%u psMode=%u",
                     meshUnif_MVP_offset,
                     meshUnif_Modulate_offset,
                     meshUnif_Texture_loc,
                     meshUniformFallbackActive_ ? 1u : 0u,
                     vs ? static_cast<unsigned>(vs->mode) : 0u,
                     ps ? static_cast<unsigned>(ps->mode) : 0u);
    }

    // ── UI shader uniforms ────────────────────────────────────────────────────
    {
        GX2VertexShader* vs = uiShader_.vertexShader;
        GX2PixelShader*  ps = uiShader_.pixelShader;

        if (uiUsesUniformBlocks_) {
            uiUnif_ScreenSize_offset = 0;
            uiUnif_Modulate_offset = 4;
            WHBLogPrintf("UI uniforms: CafeGLSL uniform block binding=0 Screen words=0..3 Mod=4..7");
        } else {
            const GX2UniformVar* uSS = GX2GetVertexUniformVar(vs, "uScreenSize");
            if (uSS) {
                uiUnif_ScreenSize_offset = uSS->offset;
                WHBLogPrintf("UI uniform uScreenSize: offset=%u", uSS->offset);
            } else {
                WHBLogPrintf("UI uniform uScreenSize: NOT FOUND!");
            }

            const GX2UniformVar* uMod = GX2GetVertexUniformVar(vs, "uModulate");
            if (uMod) {
                uiUnif_Modulate_offset = uMod->offset;
                WHBLogPrintf("UI uniform uModulate: offset=%u", uMod->offset);
            } else {
                WHBLogPrintf("UI uniform uModulate: NOT FOUND!");
            }
        }

        uiUnif_Texture_loc = findPixelSamplerLocation(ps, "uTexture");
        WHBLogPrintf("UI sampler uTexture: loc=%u", uiUnif_Texture_loc);

        // Log shader attribute info
        WHBLogPrintf("UI VS uniformBlockCount=%u uniformVarCount=%u",
                     vs ? vs->uniformBlockCount : 0,
                     vs ? vs->uniformVarCount : 0);
    }
}

inline bool GX2Renderer::buildContextStates() {
    // Do not pre-build/load full GX2ContextState blocks here.  WHBGfxBeginRenderTV
    // and WHBGfxBeginRenderDRC bind target-specific context state; loading a
    // separate full context after that can clobber the active framebuffer.
    // setState*() below changes only the registers needed for depth/blend/cull.
    return true;
}

inline bool GX2Renderer::buildUIQuadBuffers() {
    // UI quad: 4 vertices, each float[4] = {x, y, u, v}
    // Allocated once; overwritten per-draw via fillUIQuad().
    uiQuadVBO_ = memalign(kVBOAlignment, kUIQuadVBOBytes);
    if (!uiQuadVBO_) return false;
    std::memset(uiQuadVBO_, 0, kUIQuadVBOBytes);

    // Multi-quad index buffer: kUIMaxBatchQuads quads (two CCW triangles each).
    uiQuadIBO_ = memalign(kIBOAlignment, kUIQuadIBOBytes);
    if (!uiQuadIBO_) {
        free(uiQuadVBO_);
        uiQuadVBO_ = nullptr;
        return false;
    }
    uint16_t* indices = static_cast<uint16_t*>(uiQuadIBO_);
    for (uint32_t q = 0; q < kUIMaxBatchQuads; ++q) {
        const uint16_t base = static_cast<uint16_t>(q * 4u);
        indices[q * 6u + 0u] = base + 0u;
        indices[q * 6u + 1u] = base + 1u;
        indices[q * 6u + 2u] = base + 2u;
        indices[q * 6u + 3u] = base + 2u;
        indices[q * 6u + 4u] = base + 1u;
        indices[q * 6u + 5u] = base + 3u;
    }

    DCFlushRange(uiQuadVBO_, kUIQuadVBOBytes);
    DCFlushRange(uiQuadIBO_, kUIQuadIBOBytes);
    GX2Invalidate(GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER, uiQuadVBO_, kUIQuadVBOBytes);
    GX2Invalidate(GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER, uiQuadIBO_, kUIQuadIBOBytes);
    uiQuadReady_ = true;
    return true;
}

inline bool GX2Renderer::buildUniformBlockRing() {
    uniformBlockRing_ = memalign(kUniformBlockSlotBytes, kUniformBlockRingBytes);
    if (!uniformBlockRing_) {
        return false;
    }
    std::memset(uniformBlockRing_, 0, kUniformBlockRingBytes);
    DCFlushRange(uniformBlockRing_, kUniformBlockRingBytes);
    GX2Invalidate(GX2_INVALIDATE_MODE_UNIFORM_BLOCK,
                  uniformBlockRing_,
                  kUniformBlockRingBytes);
    uniformBlockCursor_ = 0;
    return true;
}

inline void* GX2Renderer::uploadUniformBlock(const uint32_t* words, uint32_t wordCount) {
    if (!uniformBlockRing_ || !words || wordCount == 0) {
        return nullptr;
    }
    const uint32_t slotCount = (wordCount*sizeof(uint32_t)+kUniformBlockSlotBytes-1)/kUniformBlockSlotBytes;
    if (slotCount>kUniformBlockSlots) return nullptr;
    if (uniformBlockCursor_+slotCount > kUniformBlockSlots) {
        GX2DrawDone();
        // Preserve the current light block before recycling the arena. Cached
        // scene selections are invalidated by the epoch; bind lights only after
        // all per-object uploads so no draw can retain an overwritten pointer.
        uint32_t savedLights[kLightBlockWords];
        const bool preserve=lightsReady_ && currentLightsBlock_;
        if (preserve) std::memcpy(savedLights,currentLightsBlock_,sizeof(savedLights));
        uniformBlockCursor_ = 0;
        ++uniformBlockEpoch_;
        if (preserve) currentLightsBlock_=uploadUniformBlock(savedLights,kLightBlockWords);
    }

    void* dst = static_cast<uint8_t*>(uniformBlockRing_) +
                (resourceFrameSlot_ * kUniformBlockSlots + uniformBlockCursor_) * kUniformBlockSlotBytes;
    uniformBlockCursor_ += slotCount;

    const uint32_t byteCount = wordCount * sizeof(uint32_t);
    const uint32_t totalBytes = kUniformBlockSlotBytes * slotCount;
    std::memcpy(dst, words, byteCount);
    if (totalBytes > byteCount) {
        std::memset(static_cast<uint8_t*>(dst) + byteCount, 0, totalBytes - byteCount);
    }
    if (!deferUniformFlush_) {
        DCFlushRange(dst, totalBytes);
        GX2Invalidate(GX2_INVALIDATE_MODE_UNIFORM_BLOCK,
                      dst,
                      totalBytes);
    }
    return dst;
}

inline void GX2Renderer::flushUniformBlockRange(uint32_t startCursor) {
    if (!uniformBlockRing_ || uniformBlockCursor_ <= startCursor) return;
    const uint32_t slotCount = uniformBlockCursor_ - startCursor;
    void* base = static_cast<uint8_t*>(uniformBlockRing_) +
                 (resourceFrameSlot_ * kUniformBlockSlots + startCursor) * kUniformBlockSlotBytes;
    const uint32_t totalBytes = slotCount * kUniformBlockSlotBytes;
    DCFlushRange(base, totalBytes);
    GX2Invalidate(GX2_INVALIDATE_MODE_UNIFORM_BLOCK, base, totalBytes);
}

inline void* GX2Renderer::uploadMeshUniformBlock(const Mat4& mvp, const Mat4& model, const Vec4& modulate) {
    if (!meshUsesUniformBlocks_) return nullptr;
    uint32_t block[52];
    // Fast orthonormal upper-3x3 check: for rigid/identity transforms, inverse(M)^T == M,
    // avoiding a full 4x4 affine inverse on every single draw call.
    const float* m = model.m;
    const float l0 = m[0]*m[0] + m[1]*m[1] + m[2]*m[2];
    const float l1 = m[4]*m[4] + m[5]*m[5] + m[6]*m[6];
    const float l2 = m[8]*m[8] + m[9]*m[9] + m[10]*m[10];
    const float d01 = m[0]*m[4] + m[1]*m[5] + m[2]*m[6];
    const float d02 = m[0]*m[8] + m[1]*m[9] + m[2]*m[10];
    const float d12 = m[4]*m[8] + m[5]*m[9] + m[6]*m[10];
    const bool orthonormal =
        std::fabs(l0 - 1.0f) < 1e-4f && std::fabs(l1 - 1.0f) < 1e-4f && std::fabs(l2 - 1.0f) < 1e-4f &&
        std::fabs(d01) < 1e-4f && std::fabs(d02) < 1e-4f && std::fabs(d12) < 1e-4f;
    if (orthonormal) {
        block[36] = gx2SwapF32(m[0]); block[37] = gx2SwapF32(m[1]); block[38] = gx2SwapF32(m[2]);  block[39] = 0u;
        block[40] = gx2SwapF32(m[4]); block[41] = gx2SwapF32(m[5]); block[42] = gx2SwapF32(m[6]);  block[43] = 0u;
        block[44] = gx2SwapF32(m[8]); block[45] = gx2SwapF32(m[9]); block[46] = gx2SwapF32(m[10]); block[47] = 0u;
        block[48] = 0u;               block[49] = 0u;               block[50] = 0u;                block[51] = gx2SwapF32(1.0f);
    } else {
        const Mat4 inverse = mat4_affineInverse(model);
        for (uint32_t col = 0; col < 4; ++col)
            for (uint32_t row = 0; row < 4; ++row)
                block[36 + col * 4 + row] = gx2SwapF32(inverse.m[row * 4 + col]);
    }
    for (uint32_t i = 0; i < 16; ++i) {
        block[i]      = gx2SwapF32(mvp.m[i]);
        block[16 + i] = gx2SwapF32(m[i]);
    }
    block[32] = gx2SwapF32(modulate.x);
    block[33] = gx2SwapF32(modulate.y);
    block[34] = gx2SwapF32(modulate.z);
    block[35] = gx2SwapF32(modulate.w);
    return uploadUniformBlock(block, 52);
}

inline void* GX2Renderer::uploadSkinPaletteBlock(const Mat4* palette, size_t boneCount) {
    if (!meshUsesUniformBlocks_ || !palette) return nullptr;
    uint32_t words[kMaxGpuSkinBones * 12u];
    const uint32_t one = gx2SwapF32(1.0f);
    const size_t n = std::min<size_t>(boneCount, kMaxGpuSkinBones);
    for (size_t b = 0; b < n; ++b) {
        const float* m = palette[b].m;
        uint32_t* dst = words + b * 12u;
        dst[0] = gx2SwapF32(m[0]); dst[1] = gx2SwapF32(m[4]); dst[2]  = gx2SwapF32(m[8]);  dst[3]  = gx2SwapF32(m[12]);
        dst[4] = gx2SwapF32(m[1]); dst[5] = gx2SwapF32(m[5]); dst[6]  = gx2SwapF32(m[9]);  dst[7]  = gx2SwapF32(m[13]);
        dst[8] = gx2SwapF32(m[2]); dst[9] = gx2SwapF32(m[6]); dst[10] = gx2SwapF32(m[10]); dst[11] = gx2SwapF32(m[14]);
    }
    for (size_t b = n; b < kMaxGpuSkinBones; ++b) {
        uint32_t* dst = words + b * 12u;
        std::memset(dst, 0, 12u * sizeof(uint32_t));
        dst[0] = one;
        dst[5] = one;
        dst[10] = one;
    }
    return uploadUniformBlock(words, kMaxGpuSkinBones * 12u);
}

inline void* GX2Renderer::getOrUploadLayerBlock(uint32_t lightLayerMask) {
    if (!meshUsesUniformBlocks_) return nullptr;
    if (!cachedLayerBlock_ || cachedLayerEpoch_ != uniformBlockEpoch_ || cachedLightLayerMask_ != lightLayerMask) {
        const uint32_t objectLayers[4] = {
            gx2SwapF32(float(lightLayerMask & 65535u)),
            gx2SwapF32(float(lightLayerMask >> 16)),
            0u,
            0u,
        };
        cachedLayerBlock_ = uploadUniformBlock(objectLayers, 4);
        cachedLightLayerMask_ = lightLayerMask;
        cachedLayerEpoch_ = uniformBlockEpoch_;
    }
    return cachedLayerBlock_;
}

inline void* GX2Renderer::getOrUploadUIUniforms(const uint32_t* words) {
    if (!uiUsesUniformBlocks_) return nullptr;
    if (uiUboCacheEpoch_ != uniformBlockEpoch_) {
        for (auto& e : uiUboCache_) e.block = nullptr;
        uiUboCacheCursor_ = 0u;
        uiUboCacheEpoch_ = uniformBlockEpoch_;
    }
    for (const auto& e : uiUboCache_) {
        if (e.block && std::memcmp(e.words, words, sizeof(e.words)) == 0) {
            return e.block;
        }
    }
    void* block = uploadUniformBlock(words, 8);
    if (block) {
        auto& slot = uiUboCache_[uiUboCacheCursor_ % uiUboCache_.size()];
        std::memcpy(slot.words, words, sizeof(slot.words));
        slot.block = block;
        ++uiUboCacheCursor_;
    }
    return block;
}

inline void GX2Renderer::bindCachedUIUniforms(const uint32_t* words) {
    if (!cachedUIBlock_ || cachedUILayerEpoch_!=uniformBlockEpoch_ ||
        std::memcmp(cachedUIWords_,words,sizeof(cachedUIWords_))) {
        cachedUIBlock_ = getOrUploadUIUniforms(words);
        cachedUILayerEpoch_=uniformBlockEpoch_;
        std::memcpy(cachedUIWords_,words,sizeof(cachedUIWords_));
    }
    if (cachedUIBlock_ && boundUIBlock_!=cachedUIBlock_) {
        GX2SetVertexUniformBlock(0, kUniformBlockSlotBytes, cachedUIBlock_);
        boundUIBlock_=cachedUIBlock_;
    }
}

// ── Dynamic lighting uniform block ──────────────────────────────────────────────
inline bool GX2Renderer::buildLightsUBO() {
    const uint32_t negOneBits = gx2SwapF32(-1.0f);
    for (int i = 0; i < 3; ++i) {
        lightsUBO_[i] = memalign(GX2_UNIFORM_BLOCK_ALIGNMENT, kLightBlockBindBytes);
        if (!lightsUBO_[i]) {
            return false;
        }
        std::memset(lightsUBO_[i], 0, kLightBlockBindBytes);   // uAmbient.w = 0 -> lighting off
        uint32_t* col = static_cast<uint32_t*>(lightsUBO_[i]) + 8u + 4u * kMaxSceneLights;
        for (int s = 0; s < kMaxSceneLights; ++s) {
            col[s * 4 + 3] = negOneBits; // finite -0.5*(att+1) for unused/fullbright slots
        }
        DCFlushRange(lightsUBO_[i], kLightBlockBindBytes);
        GX2Invalidate(GX2_INVALIDATE_MODE_UNIFORM_BLOCK,
                      lightsUBO_[i], kLightBlockBindBytes);
    }
    lightsUBOCursor_ = 0;
    currentLightsBlock_ = lightsUBO_[0];
    lightsReady_ = true;
    return true;
}

inline void GX2Renderer::setSceneLights(const SceneLight* lights, int count,
                                        const float ambient[3], float exposure, bool enabled,
                                        bool /*prefilteredByMask*/) {
    lightingEnabled_ = enabled;
    if (!lightsReady_) {
        return;
    }
    if (count < 0) count = 0;
    if (count > kMaxSceneLights) count = kMaxSceneLights;

    bool allOmni = true;
    bool allAtt1 = true;
    bool allSimpleDecay = true;
    for (int i = 0; i < count; ++i) {
        if (lights[i].invRange < 0.0f) allOmni = false;
        if (lights[i].attenuation != 1.0f) {
            allAtt1 = false;
            if (lights[i].attenuation != 2.0f) allSimpleDecay = false;
        }
    }
    const bool singleDir = (count == 1) && (lights[0].invRange < 0.0f);
    const bool usePremul = enabled && (fogColorDensity_.w <= 0.0f) && (allOmni || singleDir);
    const float expScale = usePremul ? exposure : 1.0f;

    uint32_t storage[kLightBlockWords]{};
    uint32_t* w = storage;

    // uAmbient (rgb, w = lightingEnable) + uParams (count, exposure, _, _).
    w[0] = gx2SwapF32((ambient ? ambient[0] : 0.0f) * expScale);
    w[1] = gx2SwapF32((ambient ? ambient[1] : 0.0f) * expScale);
    w[2] = gx2SwapF32((ambient ? ambient[2] : 0.0f) * expScale);
    w[3] = gx2SwapF32(enabled ? 1.0f : 0.0f);
    w[4] = gx2SwapF32(static_cast<float>(count));
    w[5] = gx2SwapF32(usePremul ? 1.0f : exposure);
    w[6] = gx2SwapF32(0.0f);
    w[7] = gx2SwapF32(0.0f);

    static constexpr float kInvPi = 0.318309886f;
    const float colScale = kInvPi * expScale;
    const uint32_t negOneBits = gx2SwapF32(-1.0f);
    uint32_t* pos = w + 8;                          // uLightPosR[0]
    uint32_t* col = w + 8 + 4u * kMaxSceneLights;   // uLightColA[0]
    for (int i = 0; i < kMaxSceneLights; ++i) {
        const int o = i * 4;
        if (i < count) {
            const float invR = lights[i].invRange < 0.0f ? -1.0f : (lights[i].invRange > 0.0f ? lights[i].invRange : 0.0001f);
            const float invR2 = (invR < 0.0f) ? -1.0f : (invR * invR);
            const float negHalfAttPlus1 = -0.5f * (lights[i].attenuation + 1.0f);
            pos[o + 0] = gx2SwapF32(lights[i].position[0]);
            pos[o + 1] = gx2SwapF32(lights[i].position[1]);
            pos[o + 2] = gx2SwapF32(lights[i].position[2]);
            pos[o + 3] = gx2SwapF32(invR2);
            col[o + 0] = gx2SwapF32(lights[i].color[0] * colScale);
            col[o + 1] = gx2SwapF32(lights[i].color[1] * colScale);
            col[o + 2] = gx2SwapF32(lights[i].color[2] * colScale);
            col[o + 3] = gx2SwapF32(negHalfAttPlus1);
        } else {
            pos[o + 0] = pos[o + 1] = pos[o + 2] = pos[o + 3] = 0u;
            col[o + 0] = col[o + 1] = col[o + 2] = 0u;
            col[o + 3] = negOneBits;
        }
    }

    const unsigned fogOffset = 8u + 8u * kMaxSceneLights;
    const float fogData[12] = {fogColorDensity_.x, fogColorDensity_.y, fogColorDensity_.z, fogColorDensity_.w,
        fogCameraHeight_.x, fogCameraHeight_.y, fogCameraHeight_.z, fogCameraHeight_.w, fogHeightDensity_, 0, 0, 0};
    for (unsigned i = 0; i < 12; ++i) storage[fogOffset + i] = gx2SwapF32(fogData[i]);
    currentLightsBlock_ = uploadUniformBlock(storage, kLightBlockWords);
    if (!usePremul) {
        currentLightProfile_ = LightShaderProfile::Full;
    } else if (count == 0) {
        currentLightProfile_ = LightShaderProfile::Lit0;
    } else if (singleDir) {
        currentLightProfile_ = LightShaderProfile::Dir1;
    } else if (count == 1) {
        currentLightProfile_ = allAtt1 ? LightShaderProfile::Att1_1
                             : (allSimpleDecay ? LightShaderProfile::Fast2 : LightShaderProfile::Pow2);
    } else if (count == 2) {
        currentLightProfile_ = allAtt1 ? LightShaderProfile::Att1_2
                             : (allSimpleDecay ? LightShaderProfile::Fast2 : LightShaderProfile::Pow2);
    } else if (count <= 4) {
        currentLightProfile_ = allAtt1 ? LightShaderProfile::Att1_4
                             : (allSimpleDecay ? LightShaderProfile::Fast : LightShaderProfile::Pow4);
    } else if (count == 5) {
        currentLightProfile_ = allAtt1 ? LightShaderProfile::Att1_5 : LightShaderProfile::Pow8;
    } else {
        currentLightProfile_ = allAtt1 ? LightShaderProfile::Att1_8 : LightShaderProfile::Pow8;
    }
}

inline void GX2Renderer::setSceneFog(bool enabled,const Vec4& color,float energy,float density,float height,float heightDensity,const Vec3& camera) {
    if (!enabled || density <= 0.0f) {
        fogColorDensity_ = {0.0f, 0.0f, 0.0f, 0.0f};
        fogCameraHeight_ = {camera.x, camera.y, camera.z, height};
        fogHeightDensity_ = 0.0f;
        return;
    }
    auto linear=[](float x) { return x<=.04045f ? x/12.92f : std::pow((x+.055f)/1.055f,2.4f); };
    fogColorDensity_={linear(color.x)*energy,linear(color.y)*energy,linear(color.z)*energy,density};
    fogCameraHeight_={camera.x,camera.y,camera.z,height}; fogHeightDensity_=heightDensity;
    {
        // Same ACES RRT/ODT fit as the mesh shader, before source BCS/post effects.
        auto aces=[](float r,float g,float b) {
            constexpr float e=1.8f;
            const float v[3]={(.59719f*r+.35458f*g+.04823f*b)*e,(.076f*r+.90834f*g+.01566f*b)*e,(.0284f*r+.13383f*g+.83777f*b)*e};
            auto fit=[](float x) { return (x*(x+.0245786f)-.000090537f)/(x*(.983729f*x+.432951f)+.238081f); };
            float t[3]={fit(v[0]),fit(v[1]),fit(v[2])}; const float white=fit(e);
            auto srgb=[](float x) { x=std::clamp(x,0.f,1.f); return x<=.0031308f ? x*12.92f : 1.055f*std::pow(x,1.f/2.4f)-.055f; };
            return Vec4{srgb((1.60475f*t[0]-.53108f*t[1]-.07367f*t[2])/white),srgb((-.10208f*t[0]+1.10813f*t[1]-.00605f*t[2])/white),srgb((-.00327f*t[0]-.07276f*t[1]+1.07602f*t[2])/white),1};
        };
        sceneClearColor=aces(fogColorDensity_.x,fogColorDensity_.y,fogColorDensity_.z);
    }
}

inline void GX2Renderer::bindSceneLights() {
    if (!lightsReady_ || !currentLightsBlock_) {
        return;
    }
    GX2SetPixelUniformBlock(0, kLightBlockBindBytes, currentLightsBlock_);
}

inline bool GX2Renderer::init(const char* shaderDir) {
    if (initialized_) return true;
    lastInitError_.clear();
    meshShaderProgramInvalidated_ = false;
    uiShaderProgramInvalidated_ = false;
    uiSolidShaderProgramInvalidated_ = false;
    meshFetchShaderInvalidated_ = false;
    uiFetchShaderInvalidated_ = false;
    uiSolidFetchShaderInvalidated_ = false;
    cafeGLSLRuntimeShaders_ = false;
    uiSolidShaderLoaded_ = false;
    meshUsesUniformBlocks_ = false;
    uiUsesUniformBlocks_ = false;
    meshShaderFileBytes_ = 0;
    uiShaderFileBytes_ = 0;
    meshShaderPath_.clear();
    uiShaderPath_.clear();

    WHBGfxInit();
    hasForeground_ = true;
    if (!procCallbacksRegistered_) {
        // Priority 200 runs before WHBGfx's GfxProcCallbackReleased (100) so our MEM1
        // postColor_ surfaces are freed while WHB's MEM1 heap is still valid.
        // Priority 50 runs after WHBGfx's GfxProcCallbackAcquired (100) so postColor_
        // is recreated in the fresh MEM1 heap on HOME -> Resume.
        ProcUIRegisterCallback(PROCUI_CALLBACK_RELEASE, &GX2Renderer::procCallbackReleased, this, 200);
        ProcUIRegisterCallback(PROCUI_CALLBACK_ACQUIRE, &GX2Renderer::procCallbackAcquired, this, 50);
        procCallbacksRegistered_ = true;
    }

    auto failInit = [&](const char* reason) -> bool {
        if (reason) {
            lastInitError_ = reason;
            WHBLogPrintf("%s", reason);
        }

        releaseAllGPUBuffers();

        if (whiteTexture_) {
            if (whiteTexture_->imageData) {
                free(whiteTexture_->imageData);
                whiteTexture_->imageData = nullptr;
            }
            delete whiteTexture_;
            whiteTexture_ = nullptr;
        }

        textureCache.releaseAll();

        if (uiQuadVBO_) { free(uiQuadVBO_); uiQuadVBO_ = nullptr; }
        if (uiQuadIBO_) { free(uiQuadIBO_); uiQuadIBO_ = nullptr; }
        uiQuadReady_ = false;
        uiQuadCursor_ = 0;
        if (uniformBlockRing_) { free(uniformBlockRing_); uniformBlockRing_ = nullptr; }
        uniformBlockCursor_ = 0;
        for (int li = 0; li < 3; ++li) {
            if (lightsUBO_[li]) { free(lightsUBO_[li]); lightsUBO_[li] = nullptr; }
        }
        lightsReady_ = false;
#if OPENBR_POST
        destroyPostTargets();
#endif
#if OPENBR_HW_DEPTH
        destroySceneDepthAndContext();
#endif
#if OPENBR_GX2_DIAG
        destroyDiagnosticTriangle();
        destroyHelloExactTriangle();
        destroyOwnDepthBuffers();
#endif

        if (meshShaderLoaded_) { WHBGfxFreeShaderGroup(&meshShader_); meshShaderLoaded_ = false; }
        if (meshUnshadedShaderLoaded_) { WHBGfxFreeShaderGroup(&meshUnshadedShader_); meshUnshadedShaderLoaded_ = false; }
        if (meshLitPow8ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitPow8Shader_); meshLitPow8ShaderLoaded_ = false; }
        if (meshLitFastShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitFastShader_); meshLitFastShaderLoaded_ = false; }
        if (meshLitPow4ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitPow4Shader_); meshLitPow4ShaderLoaded_ = false; }
        if (meshLitFast2ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitFast2Shader_); meshLitFast2ShaderLoaded_ = false; }
        if (meshLitPow2ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitPow2Shader_); meshLitPow2ShaderLoaded_ = false; }
        if (meshLitAtt1_4ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitAtt1_4Shader_); meshLitAtt1_4ShaderLoaded_ = false; }
        if (meshLitAtt1_2ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitAtt1_2Shader_); meshLitAtt1_2ShaderLoaded_ = false; }
        if (meshLitAtt1_8ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitAtt1_8Shader_); meshLitAtt1_8ShaderLoaded_ = false; }
        if (meshLitAtt1_5ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitAtt1_5Shader_); meshLitAtt1_5ShaderLoaded_ = false; }
        if (meshLitAtt1_1ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitAtt1_1Shader_); meshLitAtt1_1ShaderLoaded_ = false; }
        if (meshLitDir1ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitDir1Shader_); meshLitDir1ShaderLoaded_ = false; }
        if (meshLit0ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLit0Shader_); meshLit0ShaderLoaded_ = false; }
        if (uiShaderLoaded_)   { WHBGfxFreeShaderGroup(&uiShader_);   uiShaderLoaded_   = false; }
        if (uiSolidShaderLoaded_) { WHBGfxFreeShaderGroup(&uiSolidShader_); uiSolidShaderLoaded_ = false; }
        if (cafeGLSLCompilerActive_ && s_glslCompilerModule != nullptr) {
            GLSL_Shutdown();
            cafeGLSLCompilerActive_ = false;
        }

        tvDepthBuffer_ = nullptr;
        drcDepthBuffer_ = nullptr;
        drcDepthAvailable_ = false;
        boundMeshVariant_ = MeshShaderVariant::None;
        boundSkinBlock_ = nullptr;
        uiProgramBound_ = false;
        uiSolidProgramBound_ = false;
        meshTextureBound_ = false;
        uiTextureBound_ = false;
        boundMeshTexture_ = nullptr;
        boundUITexture_ = nullptr;
        meshShaderProgramInvalidated_ = false;
        uiShaderProgramInvalidated_ = false;
        uiSolidShaderProgramInvalidated_ = false;
        meshFetchShaderInvalidated_ = false;
        uiFetchShaderInvalidated_ = false;
        uiSolidFetchShaderInvalidated_ = false;
        cafeGLSLRuntimeShaders_ = false;
        uiSolidShaderLoaded_ = false;
        meshUsesUniformBlocks_ = false;
        uiUsesUniformBlocks_ = false;
        meshShaderFileBytes_ = 0;
        uiShaderFileBytes_ = 0;
        meshShaderPath_.clear();
        uiShaderPath_.clear();
        initialized_ = false;

        WHBGfxShutdown();
        return false;
    };

    // ── Depth buffer in MEM1 ──────────────────────────────────────────────────
    if (!createDepthBuffer()) return failInit("GX2Renderer: createDepthBuffer failed");

#if OPENBR_WHB_DEPTH
    // Enable the hello-proven HW depth path once WHBGfx's depth surface is valid.
    whbDepthReady_ = (tvDepthBuffer_ && tvDepthBuffer_->surface.image);
    WHBLogPrintf("GX2Renderer: WHB HW depth %s (tvDepth=%p image=%p drcDepth=%p drcAvail=%d)",
                 whbDepthReady_ ? "ENABLED" : "unavailable",
                 tvDepthBuffer_,
                 tvDepthBuffer_ ? tvDepthBuffer_->surface.image : nullptr,
                 drcDepthBuffer_,
                 drcDepthAvailable_ ? 1 : 0);
#endif

#if OPENBR_HW_DEPTH
    // Own scene context-state + MEM2 depth buffers for hardware Z-testing. Not
    // fatal: if allocation fails the renderer transparently falls back to the
    // painter's-sort (no-depth) path.
    if (!createSceneDepthAndContext()) {
        destroySceneDepthAndContext();
        WHBLogPrintf("GX2Renderer: HW depth unavailable, using painter's sort");
    }
#endif

    // ── Load shaders ──────────────────────────────────────────────────────────
    // Real hardware diagnostics proved CafeGLSL runtime shaders render reliably
    // where the current prebuilt GFD binaries can silently produce no fragments.
    // Keep GFD as the fallback to preserve the existing asset pipeline.
    char meshGsh[256], uiGsh[256];
    std::snprintf(meshGsh, sizeof(meshGsh), "%s/mesh.gsh", shaderDir);
    std::snprintf(uiGsh,   sizeof(uiGsh),   "%s/ui.gsh",   shaderDir);

    if (!loadOfflineShaders(shaderDir) && !compileRuntimeShaders()) {
        meshUsesUniformBlocks_ = false;
        uiUsesUniformBlocks_ = false;
        cafeGLSLRuntimeShaders_ = false;
        meshShaderLoaded_ = loadShaderGroup(&meshShader_, meshGsh);
        uiShaderLoaded_   = loadShaderGroup(&uiShader_,   uiGsh);
    }

    if (!meshShaderLoaded_ || !uiShaderLoaded_) {
        return failInit("GX2Renderer: shader load failed — check content/shaders/");
    }

    if (!setupMeshShaderAttribs() || !setupUIShaderAttribs() || !setupUISolidShaderAttribs()) {
        return failInit("GX2Renderer: shader attribute setup failed");
    }
    resolveUniformLocations();

    // Compile post-processing CafeGLSL shaders BEFORE large MEM2 buffer allocations
    // (UI batch VBO/IBO, uniform ring, offscreen targets) so glslcompiler.rpl always
    // runs on a clean, unfragmented MEM2 heap.
#if OPENBR_POST
    const bool postShaderOk = offlineShaders_ || compilePostShader();
#endif

    // ── Renderer state policy ─────────────────────────────────────────────────
    buildContextStates();

    // ── UI quad reusable GPU buffer ────────────────────────────────────────────
    if (!buildUIQuadBuffers()) return failInit("GX2Renderer: buildUIQuadBuffers failed");
    if ((meshUsesUniformBlocks_ || uiUsesUniformBlocks_) && !buildUniformBlockRing()) {
        return failInit("GX2Renderer: buildUniformBlockRing failed");
    }

    // ── Screen-space post-processing (offscreen RT + grade/posterize pass) ─────────
    // Not fatal: on failure the renderer transparently draws straight to the scan
    // buffer with no grade (postActive() stays false).
#if OPENBR_POST
    {
        const bool targetsOk = postShaderOk && createPostTargets();
        const bool fsOk      = targetsOk && buildPostFSBuffer();
        const bool shaderOk  = fsOk && postShaderOk;
        postReady_ = targetsOk && fsOk && shaderOk;
        if (postReady_) {
            WHBLogPrintf("GX2Renderer: post-processing ENABLED (TV=%d DRC=%d)",
                         postColorReady_[0] ? 1 : 0, postColorReady_[1] ? 1 : 0);
        } else {
            WHBLogPrintf("GX2Renderer: post-processing unavailable (targets=%d fs=%d shader=%d) — straight scan-out",
                         targetsOk ? 1 : 0, fsOk ? 1 : 0, shaderOk ? 1 : 0);
            destroyPostTargets();
        }
    }
#endif

    // ── Dynamic lighting uniform block (Phase D) ──────────────────────────────────
    // Allocated AFTER the runtime shader compiles so the CafeGLSL compiler runs with
    // the same heap state as the (proven) post path — the compiler is memory-sensitive.
    if (meshUsesUniformBlocks_ && !buildLightsUBO()) {
        return failInit("GX2Renderer: buildLightsUBO failed");
    }

    // ── Texture cache ──────────────────────────────────────────────────────────
    textureCache.init();
    auto* whitePixels = static_cast<uint8_t*>(memalign(64, 4));
    if (!whitePixels) {
        return failInit("GX2Renderer: failed to allocate fallback white texture");
    }
    whitePixels[0] = 0xFF;
    whitePixels[1] = 0xFF;
    whitePixels[2] = 0xFF;
    whitePixels[3] = 0xFF;
    whiteTexture_ = textureCache.createFromRGBA8(whitePixels, 1, 1, false);
    if (!whiteTexture_ || !whiteTexture_->valid) {
        return failInit("GX2Renderer: failed to create fallback white texture");
    }

    // Query actual render target dimensions from WHBGfx
    GX2ColorBuffer* tvCB = WHBGfxGetTVColourBuffer();
    GX2ColorBuffer* drcCB = WHBGfxGetDRCColourBuffer();
    uint32_t tvActualW = tvCB ? tvCB->surface.width : 0;
    uint32_t tvActualH = tvCB ? tvCB->surface.height : 0;
    uint32_t drcActualW = drcCB ? drcCB->surface.width : 0;
    uint32_t drcActualH = drcCB ? drcCB->surface.height : 0;

    initialized_ = true;
    lastInitError_.clear();
    WHBLogPrintf("GX2Renderer: initialised OK (TV %ux%u, depth D24S8 in MEM1)",
                 kTVWidth, kTVHeight);
    WHBLogPrintf("GX2Renderer: shader backend=%s meshUBO=%u uiUBO=%u solidUI=%u",
                 cafeGLSLRuntimeShaders_ ? "CafeGLSL runtime" : "GFD",
                 meshUsesUniformBlocks_ ? 1u : 0u,
                 uiUsesUniformBlocks_ ? 1u : 0u,
                 uiSolidShaderLoaded_ ? 1u : 0u);
    WHBLogPrintf("GX2Renderer: ACTUAL render targets - TV: %ux%u, DRC: %ux%u",
                 tvActualW, tvActualH, drcActualW, drcActualH);
    return true;
}

inline void GX2Renderer::shutdown() {
    if (!initialized_) return;
    initialized_ = false;
    const bool gpuActive = hasForeground_;

    releaseAllGPUBuffers();
    if (whiteTexture_) {
        if (whiteTexture_->imageData) {
            free(whiteTexture_->imageData);
            whiteTexture_->imageData = nullptr;
        }
        delete whiteTexture_;
        whiteTexture_ = nullptr;
    }
    textureCache.releaseAll(gpuActive);

    if (uiQuadVBO_) { free(uiQuadVBO_); uiQuadVBO_ = nullptr; }
    if (uiQuadIBO_) { free(uiQuadIBO_); uiQuadIBO_ = nullptr; }
    uiQuadReady_ = false;
    if (uniformBlockRing_) { free(uniformBlockRing_); uniformBlockRing_ = nullptr; }
    uniformBlockCursor_ = 0;
#if OPENBR_POST
    destroyPostTargets(gpuActive);
#endif
#if OPENBR_HW_DEPTH
    destroySceneDepthAndContext();
#endif
#if OPENBR_GX2_DIAG
    destroyDiagnosticTriangle();
    destroyHelloExactTriangle();
    destroyOwnDepthBuffers();
#endif

    if (meshShaderLoaded_) { WHBGfxFreeShaderGroup(&meshShader_); meshShaderLoaded_ = false; }
    if (meshUnshadedShaderLoaded_) { WHBGfxFreeShaderGroup(&meshUnshadedShader_); meshUnshadedShaderLoaded_ = false; }
    if (meshLitPow8ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitPow8Shader_); meshLitPow8ShaderLoaded_ = false; }
    if (meshLitFastShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitFastShader_); meshLitFastShaderLoaded_ = false; }
    if (meshLitPow4ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitPow4Shader_); meshLitPow4ShaderLoaded_ = false; }
    if (meshLitFast2ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitFast2Shader_); meshLitFast2ShaderLoaded_ = false; }
    if (meshLitPow2ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitPow2Shader_); meshLitPow2ShaderLoaded_ = false; }
    if (meshLitAtt1_4ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitAtt1_4Shader_); meshLitAtt1_4ShaderLoaded_ = false; }
    if (meshLitAtt1_2ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitAtt1_2Shader_); meshLitAtt1_2ShaderLoaded_ = false; }
    if (meshLitAtt1_8ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitAtt1_8Shader_); meshLitAtt1_8ShaderLoaded_ = false; }
    if (meshLitAtt1_5ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitAtt1_5Shader_); meshLitAtt1_5ShaderLoaded_ = false; }
    if (meshLitAtt1_1ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitAtt1_1Shader_); meshLitAtt1_1ShaderLoaded_ = false; }
    if (meshLitDir1ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLitDir1Shader_); meshLitDir1ShaderLoaded_ = false; }
    if (meshLit0ShaderLoaded_) { WHBGfxFreeShaderGroup(&meshLit0Shader_); meshLit0ShaderLoaded_ = false; }
    if (uiShaderLoaded_)   { WHBGfxFreeShaderGroup(&uiShader_);   uiShaderLoaded_   = false; }
    if (uiSolidShaderLoaded_) { WHBGfxFreeShaderGroup(&uiSolidShader_); uiSolidShaderLoaded_ = false; }
    if (cafeGLSLCompilerActive_ && s_glslCompilerModule != nullptr) {
        GLSL_Shutdown();
        cafeGLSLCompilerActive_ = false;
    }
    cafeGLSLRuntimeShaders_ = false;
    uiSolidShaderLoaded_ = false;
    meshUsesUniformBlocks_ = false;
    uiUsesUniformBlocks_ = false;
    meshShaderFileBytes_ = 0;
    uiShaderFileBytes_ = 0;
    meshShaderPath_.clear();
    uiShaderPath_.clear();

    // depthBuffer_.surface.image is owned by WHBGfx; do NOT free it here.
    // WHBGfxShutdown() releases all MEM1 render targets.

    WHBGfxShutdown();
    initialized_ = false;
}

// ── Frame lifecycle ───────────────────────────────────────────────────────────

inline void GX2Renderer::drawSky(GX2TextureEntry* texture, const Mat4& view, const Mat4& projection,
                                  float energy, float exposure, const Vec3& rotation) {
    if (!skyShaderLoaded_ || !texture || !texture->valid || !postFSVBO_) return;
    const Mat4 skyRotation=mat4_multiply(mat4_rotate(rotation.y,{0,1,0}),
        mat4_multiply(mat4_rotate(rotation.x,{1,0,0}),mat4_rotate(rotation.z,{0,0,1})));
    const Mat4 world=mat4_multiply(mat4_affineInverse(skyRotation),mat4_affineInverse(view));
    const float x=1.0f/projection.m[0], y=1.0f/projection.m[5];
    const float values[16]={world.m[0]*x,world.m[1]*x,world.m[2]*x,0,
        world.m[4]*y,world.m[5]*y,world.m[6]*y,0,-world.m[8],-world.m[9],-world.m[10],0,energy,exposure,0,0};
    uint32_t words[16]; for (unsigned i=0;i<16;++i) words[i]=gx2SwapF32(values[i]);
    void* uniforms=uploadUniformBlock(words,16); if (!uniforms) return;
    setStateOpaque();
    GX2SetDepthOnlyControl(isHwDepthActive() ? GX2_ENABLE : GX2_DISABLE,GX2_DISABLE,GX2_COMPARE_FUNC_LEQUAL);
    GX2SetCullOnlyControl(GX2_FRONT_FACE_CCW,GX2_DISABLE,GX2_DISABLE);
    ensureShaderMode(skyShader_.vertexShader->mode);
    GX2SetFetchShader(&skyShader_.fetchShader);
    GX2SetVertexShader(skyShader_.vertexShader); GX2SetPixelShader(skyShader_.pixelShader);
    GX2SetPixelUniformBlock(0, kUniformBlockSlotBytes, uniforms);
    GX2SetPixelTexture(&texture->texture,0); GX2SetPixelSampler(&skySampler_,0);
    GX2SetAttribBuffer(0,6*sizeof(float),2*sizeof(float),postFSVBO_);
    GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES,3,0,1);
    ++drawCallCount_;
    resetPassStateCache();
    setStateOpaque();
}

inline void GX2Renderer::drawProceduralSky(const Mat4& view,const Mat4& projection,
        float energy,float exposure,const Vec3& rotation,const Vec3& sun,float time) {
    const int d=activeSceneDisplay_;
    auto& quarter=skyQuarterColor_[d];
    if(!proceduralSkyShader_.pixelShader || !skyCopyShader_.pixelShader || !quarter.surface.image || !postFSVBO_)return;
    GX2ColorBuffer* target=d ? WHBGfxGetDRCColourBuffer() : WHBGfxGetTVColourBuffer();
#if OPENBR_HW_DEPTH
    if(sceneDepthReady_)target=&sceneColor_[d];
    else
#endif
    if(postActive() && postColorReady_[d])target=&postColor_[d];
    if(!target)return;
    const Mat4 skyRotation=mat4_multiply(mat4_rotate(rotation.y,{0,1,0}),
        mat4_multiply(mat4_rotate(rotation.x,{1,0,0}),mat4_rotate(rotation.z,{0,0,1})));
    const Mat4 inverseSky=mat4_affineInverse(skyRotation);
    const Mat4 world=mat4_multiply(inverseSky,mat4_affineInverse(view));
    // LIGHT0_DIRECTION stays in world space in Godot's SkyRD; rotating it
    // with EYEDIR a second time changes the authored sunrise azimuth.
    const Vec3 sourceSun=sun;
    const float x=1.f/projection.m[0],y=1.f/projection.m[5];
    const float values[20]={world.m[0]*x,world.m[1]*x,world.m[2]*x,0,
        world.m[4]*y,world.m[5]*y,world.m[6]*y,0,-world.m[8],-world.m[9],-world.m[10],0,
        energy,exposure,time,0,sourceSun.x,sourceSun.y,sourceSun.z,0};
    // Cache the heavy 29.9 KB procedural sky quarter-res pass across frames when camera
    // orientation/lighting is stable (clouds drift slowly, so >= 0.12 s refresh is smooth).
    const float key[14] = {
        values[0], values[1], values[2],
        values[4], values[5], values[6],
        values[8], values[9], values[10],
        energy, exposure, sourceSun.x, sourceSun.y, sourceSun.z
    };
    bool needRebuildSky = !skyCacheValid_[d] || std::fabs(time - skyCacheTime_[d]) >= 0.12f;
    if (!needRebuildSky) {
        for (int i = 0; i < 14; ++i) {
            if (std::fabs(key[i] - skyCacheKey_[d][i]) > 0.0025f) {
                needRebuildSky = true;
                break;
            }
        }
    }
    if (needRebuildSky) {
        uint32_t words[20];for(unsigned i=0;i<20;++i)words[i]=gx2SwapF32(values[i]);
        void* block=uploadUniformBlock(words,20);if(!block)return;
        setStateOpaque();GX2SetDepthOnlyControl(GX2_DISABLE,GX2_DISABLE,GX2_COMPARE_FUNC_ALWAYS);
        GX2SetCullOnlyControl(GX2_FRONT_FACE_CCW,GX2_DISABLE,GX2_DISABLE);
        GX2SetColorBuffer(&quarter,GX2_RENDER_TARGET_0);
        GX2SetDepthBuffer(&skyQuarterDepth_[d]);
        GX2SetViewport(0,0,quarter.surface.width,quarter.surface.height,0,1);
        GX2SetScissor(0,0,quarter.surface.width,quarter.surface.height);
        ensureShaderMode(proceduralSkyShader_.vertexShader->mode);
        GX2SetFetchShader(&proceduralSkyShader_.fetchShader);
        GX2SetVertexShader(proceduralSkyShader_.vertexShader);GX2SetPixelShader(proceduralSkyShader_.pixelShader);
        GX2SetPixelUniformBlock(0,kUniformBlockSlotBytes,block);
        GX2SetAttribBuffer(0,6*sizeof(float),2*sizeof(float),postFSVBO_);
        GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES,3,0,1);++drawCallCount_;
        GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER,quarter.surface.image,quarter.surface.imageSize);
        GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE,quarter.surface.image,quarter.surface.imageSize);
        skyCacheValid_[d] = true;
        skyCacheTime_[d] = time;
        std::memcpy(skyCacheKey_[d], key, sizeof(key));
    } else {
        setStateOpaque();
        GX2SetCullOnlyControl(GX2_FRONT_FACE_CCW,GX2_DISABLE,GX2_DISABLE);
    }
    GX2SetColorBuffer(target,GX2_RENDER_TARGET_0);
#if OPENBR_HW_DEPTH
    if(sceneDepthReady_) GX2SetDepthBuffer(&sceneDepth_[d]);
    else
#endif
    if(d ? drcDepthAvailable_ && drcDepthBuffer_ : tvDepthBuffer_!=nullptr)
        GX2SetDepthBuffer(d ? drcDepthBuffer_ : tvDepthBuffer_);
    GX2SetViewport(0,0,target->surface.width,target->surface.height,0,1);
    GX2SetScissor(0,0,target->surface.width,target->surface.height);
    GX2SetDepthOnlyControl(isHwDepthActive() ? GX2_ENABLE : GX2_DISABLE,GX2_DISABLE,GX2_COMPARE_FUNC_LEQUAL);
    ensureShaderMode(skyCopyShader_.vertexShader->mode);
    GX2SetFetchShader(&skyCopyShader_.fetchShader);
    GX2SetVertexShader(skyCopyShader_.vertexShader);GX2SetPixelShader(skyCopyShader_.pixelShader);
    GX2SetPixelTexture(&skyQuarterTexture_[d],0);GX2SetPixelSampler(&postSampler_,0);
    GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES,3,0,1);++drawCallCount_;
    resetPassStateCache();setStateOpaque();
}

inline bool GX2Renderer::validateGpuStage(const char* stage) {
    if (gpuFaulted_) return false;
    if (!gpuValidation_) return true;
    if (gx2DrainCompleted()) return true;
    gpuFaulted_=true;
    uint32_t swap=0,flip=0; OSTime lastFlip=0,lastVsync=0;
    GX2GetSwapStatus(&swap,&flip,&lastFlip,&lastVsync);
    WHBLogPrintf("[GPU fault] stage=%s draw=%s frame=%u variant=%u draws=%u ubo=%u submitted=%llu retired=%llu swap=%u flip=%u",
        stage,gpuDrawLabel_ ? gpuDrawLabel_ : "unnamed",frameCount_,unsigned(boundMeshVariant_),drawCallCount_,uniformBlockCursor_,
        (unsigned long long)GX2GetLastSubmittedTimeStamp(),(unsigned long long)GX2GetRetiredTimeStamp(),swap,flip);
    return false;
}

inline void GX2Renderer::beginFrame() {
    if(gpuFaulted_) return;
    textureCache.setDrawing(false);
    // WHB waits for scanout; CPU-written pages have their own retirement fences.
    // Do not add a second global drain before WHB: a failed GX2DrawDone is not a
    // completed frame, and repeated one-second retries hide the offending draw.
    const OSTime tWhb0 = OSGetTime();
    WHBGfxBeginRender();
    const double whbMs = double(OSTicksToMicroseconds(OSGetTime() - tWhb0)) / 1000.0;
    if (whbMs > 120.0) {
        uint32_t sc = 0, fc = 0;
        OSTime lf = 0, lv = 0;
        GX2GetSwapStatus(&sc, &fc, &lf, &lv);
        WHBLogPrintf("[GX2] slow WHBGfxBeginRender=%.1f ms swap=%u flip=%u frame=%u",
                     whbMs, sc, fc, frameCount_);
    }
    resourceFrameSlot_ = frameCount_ % kResourceFrames;
    if (resourceFrameStamp_[resourceFrameSlot_] > GX2GetRetiredTimeStamp())
        GX2WaitTimeStamp(resourceFrameStamp_[resourceFrameSlot_]);
    if (resourceFrameStamp_[resourceFrameSlot_] > GX2GetRetiredTimeStamp()) {
        gpuFaulted_=true;
        WHBLogPrintf("[GPU fault] resource page did not retire frame=%u page=%u submitted=%llu retired=%llu",
            frameCount_,resourceFrameSlot_,(unsigned long long)resourceFrameStamp_[resourceFrameSlot_],
            (unsigned long long)GX2GetRetiredTimeStamp());
        return; // retain page contents instead of writing over GPU-owned memory
    }
    ++uniformBlockEpoch_;
    drawCallCount_ = 0;
    uiDrawCallCount_ = 0;
    uniformBlockCursor_ = 0;
    uiQuadCursor_ = 0;
    ++frameCount_;
}

inline void GX2Renderer::beginSceneTV() {
    activeSceneDisplay_=0;
    textureCache.setDrawing(true);
    WHBGfxBeginRenderTV();
    GX2ColorBuffer* tvCB = WHBGfxGetTVColourBuffer();
    float vpW = tvCB ? static_cast<float>(tvCB->surface.width) : static_cast<float>(kTVWidth);
    float vpH = tvCB ? static_cast<float>(tvCB->surface.height) : static_cast<float>(kTVHeight);
    uint32_t vpW_u32 = tvCB ? tvCB->surface.width : kTVWidth;
    uint32_t vpH_u32 = tvCB ? tvCB->surface.height : kTVHeight;

#if OPENBR_HW_DEPTH
    if (sceneDepthReady_) {
        // Render into OUR OWN colour + depth buffers via our own context state.
        // Depth-testing into WHBGfx's colour buffer blanks the pass on hardware;
        // an own colour buffer (copied to scan in endUITV) avoids that. Clear with
        // GX2ClearColor/GX2ClearDepthStencilEx, then re-bind the targets (the clear
        // ops detach them), then set viewport/scissor.
        GX2SetContextState(sceneCtx_[0]);
        GX2ClearColor(&sceneColor_[0], sceneClearColor.x, sceneClearColor.y, sceneClearColor.z, sceneClearColor.w);
        GX2ClearDepthStencilEx(&sceneDepth_[0], 1.0f, 0, GX2_CLEAR_FLAGS_DEPTH);
        GX2SetColorBuffer(&sceneColor_[0], GX2_RENDER_TARGET_0);
        GX2SetDepthBuffer(&sceneDepth_[0]);
        GX2SetViewport(0.0f, 0.0f, vpW, vpH, 0.0f, 1.0f);
        GX2SetScissor(0, 0, vpW_u32, vpH_u32);
        resetPassStateCache();
        setStateOpaque();
        inScene_ = true;
        return;
    }
#endif

    // When post-processing is active the 3D scene renders into our offscreen colour
    // target (postColor_[0]); resolvePostTV() then grades it into the scan buffer.
    const bool post = postActive() && postColorReady_[0];
    const bool depthValid = (OPENBR_WHB_DEPTH && whbDepthReady_ && tvDepthBuffer_);
    if (post) {
        beginScenePostTarget(0, tvCB, tvDepthBuffer_, depthValid,
                             vpW, vpH, vpW_u32, vpH_u32);
    } else {
        // ── Render straight into WHBGfx's colour buffer (painter's OR WHBGfx-depth).
        if (tvCB) {
            GX2SetColorBuffer(tvCB, GX2_RENDER_TARGET_0);
        }
        GX2SetViewport(0.0f, 0.0f, vpW, vpH, 0.0f, 1.0f);
        GX2SetScissor(0, 0, vpW_u32, vpH_u32);
#if OPENBR_GX2_DIAG
        WHBGfxClearColor(0.10f, 0.22f, 0.42f, 1.0f);
#else
        WHBGfxClearColor(0.0f, 0.0f, 0.0f, 1.0f);
#endif

#if OPENBR_WHB_DEPTH
        if (whbDepthReady_ && tvDepthBuffer_) {
            // Hello-proven HW depth: clear WHBGfx's own depth buffer, then re-assert the
            // render target set (the clear detaches it) before drawing. setStateOpaque()
            // enables LEQUAL because hwDepthActive() is now true.
            GX2ClearDepthStencilEx(tvDepthBuffer_, 1.0f, 0, GX2_CLEAR_FLAGS_DEPTH);
            GX2SetContextState(WHBGfxGetTVContextState());
            GX2SetColorBuffer(tvCB, GX2_RENDER_TARGET_0);
            GX2SetDepthBuffer(tvDepthBuffer_);
            GX2SetViewport(0.0f, 0.0f, vpW, vpH, 0.0f, 1.0f);
            GX2SetScissor(0, 0, vpW_u32, vpH_u32);
        }
#endif
    }

    resetPassStateCache();
    setStateOpaque();
    inScene_ = true;
}

inline void GX2Renderer::endSceneTV() {
    // Keep the TV render target active for the following UI pass.  Finishing
    // here detaches the framebuffer before scene UI/menu draw calls.
    inScene_ = false;
}

inline void GX2Renderer::beginSceneDRC() {
    activeSceneDisplay_=1;
    textureCache.setDrawing(true);
    WHBGfxBeginRenderDRC();
    GX2ColorBuffer* drcCB = WHBGfxGetDRCColourBuffer();
    float vpW = drcCB ? static_cast<float>(drcCB->surface.width) : static_cast<float>(kDRCWidth);
    float vpH = drcCB ? static_cast<float>(drcCB->surface.height) : static_cast<float>(kDRCHeight);
    uint32_t vpW_u32 = drcCB ? drcCB->surface.width : kDRCWidth;
    uint32_t vpH_u32 = drcCB ? drcCB->surface.height : kDRCHeight;

#if OPENBR_HW_DEPTH
    if (sceneDepthReady_) {
        GX2SetContextState(sceneCtx_[1]);
        GX2ClearColor(&sceneColor_[1], sceneClearColor.x, sceneClearColor.y, sceneClearColor.z, sceneClearColor.w);
        GX2ClearDepthStencilEx(&sceneDepth_[1], 1.0f, 0, GX2_CLEAR_FLAGS_DEPTH);
        GX2SetColorBuffer(&sceneColor_[1], GX2_RENDER_TARGET_0);
        GX2SetDepthBuffer(&sceneDepth_[1]);
        GX2SetViewport(0.0f, 0.0f, vpW, vpH, 0.0f, 1.0f);
        GX2SetScissor(0, 0, vpW_u32, vpH_u32);
        resetPassStateCache();
        setStateOpaque();
        inScene_ = true;
        return;
    }
#endif

    // On Cemu drcDepthBuffer_ aliases the 1920x1080 TV depth (drcDepthAvailable_
    // false); binding that against the 854x480 DRC colour would mismatch, so the
    // GamePad falls back to painter's there. Real hardware has a valid DRC depth.
    const bool drcDepthValid = (OPENBR_WHB_DEPTH && whbDepthReady_ && drcDepthAvailable_ &&
                                drcDepthBuffer_ && drcDepthBuffer_->surface.image);
    const bool post = postActive() && postColorReady_[1];
    if (post) {
        beginScenePostTarget(1, drcCB, drcDepthBuffer_, drcDepthValid,
                             vpW, vpH, vpW_u32, vpH_u32);
    } else {
        if (drcCB) {
            GX2SetColorBuffer(drcCB, GX2_RENDER_TARGET_0);
        }
        GX2SetViewport(0.0f, 0.0f, vpW, vpH, 0.0f, 1.0f);
        GX2SetScissor(0, 0, vpW_u32, vpH_u32);
#if OPENBR_GX2_DIAG
        WHBGfxClearColor(0.32f, 0.10f, 0.42f, 1.0f);
#else
        WHBGfxClearColor(0.0f, 0.0f, 0.0f, 1.0f);
#endif

#if OPENBR_WHB_DEPTH
        if (drcDepthValid) {
            GX2ClearDepthStencilEx(drcDepthBuffer_, 1.0f, 0, GX2_CLEAR_FLAGS_DEPTH);
            GX2SetContextState(WHBGfxGetDRCContextState());
            GX2SetColorBuffer(drcCB, GX2_RENDER_TARGET_0);
            GX2SetDepthBuffer(drcDepthBuffer_);
            GX2SetViewport(0.0f, 0.0f, vpW, vpH, 0.0f, 1.0f);
            GX2SetScissor(0, 0, vpW_u32, vpH_u32);
        }
#endif
    }

    resetPassStateCache();
    setStateOpaque();
    inScene_ = true;
}

inline void GX2Renderer::endSceneDRC() {
    // Keep the DRC render target active for the following UI pass.
    inScene_ = false;
}

inline void GX2Renderer::beginUITV() {
    textureCache.setDrawing(true);
    resetPassStateCache();
    setStateUI();
    // Viewport covers the entire framebuffer (actual WHBGfx buffer size —
    // 1920x1080 on Cemu). The UI shader however maps coordinates against
    // the LOGICAL 1280x720 layout space the game was authored for, so
    // currentScreenW_/H_ stay at the logical TV dimensions. NDC -1..1 is
    // stretched to the full framebuffer by the viewport.
    GX2ColorBuffer* tvCB = WHBGfxGetTVColourBuffer();
    float vpW = tvCB ? static_cast<float>(tvCB->surface.width) : static_cast<float>(kTVWidth);
    float vpH = tvCB ? static_cast<float>(tvCB->surface.height) : static_cast<float>(kTVHeight);
    uint32_t vpW_u32 = tvCB ? tvCB->surface.width : kTVWidth;
    uint32_t vpH_u32 = tvCB ? tvCB->surface.height : kTVHeight;

#if OPENBR_HW_DEPTH
    // Keep rendering the UI into our own colour buffer (same context as the scene).
    if (sceneDepthReady_) {
        GX2SetColorBuffer(&sceneColor_[0], GX2_RENDER_TARGET_0);
    } else
#endif
    if (tvCB) {
        GX2SetColorBuffer(tvCB, GX2_RENDER_TARGET_0);
    }
    GX2SetViewport(0.0f, 0.0f, vpW, vpH, 0.0f, 1.0f);
    GX2SetScissor(0, 0, vpW_u32, vpH_u32);
    currentScreenW_ = static_cast<float>(kTVWidth);
    currentScreenH_ = static_cast<float>(kTVHeight);
    // TV and DRC must consume distinct slots: finishing a pass does not retire GPU reads.
    inUI_ = true;
    beginDeferredUISubpass();
}

inline void GX2Renderer::applyLobbyEffects(int display, float time, const Vec2& resolution,
        float intensity, float transparency, bool bleed, bool grain) {
    if (!lobbyShadersLoaded_ || !postColorReady_[display] || (!bleed && !grain)) return;
    GX2ColorBuffer* target = display ? WHBGfxGetDRCColourBuffer() : WHBGfxGetTVColourBuffer();
    GX2ContextState* ctx = display ? WHBGfxGetDRCContextState() : WHBGfxGetTVContextState();
#if OPENBR_HW_DEPTH
    if (sceneDepthReady_) {
        target = &sceneColor_[display];
        ctx = sceneCtx_[display];
    }
#endif
    if (!target) return;
    flushUIPass();
    auto* noise = textureCache.getOrLoad("lobby-noise.bmp");
    const bool noiseReady = noise && noise->valid;
    if(display==0 && frameCount_%120==0)WHBLogPrintf("[Lobby GPU] bleed=%d grain=%d noise_ready=%d intensity=%.3f alpha=%.3f",bleed,grain,noiseReady,intensity,transparency);
    const uint32_t data[8] = {gx2SwapF32(resolution.x), gx2SwapF32(resolution.y),
        gx2SwapF32(intensity), gx2SwapF32(transparency), gx2SwapF32(time),0,0,0};
    void* block = uploadUniformBlock(data,8);
    if (!block) {
        resetPassStateCache();
        setStateUI();
        beginDeferredUISubpass();
        return;
    }
    bool drewAny = false;
    for (int pass=0;pass<2;++pass) {
        if (!(pass ? grain && noiseReady && transparency>0.f : bleed)) continue;
        auto* shader = pass ? &lobbyGrainShader_ : &lobbyBleedShader_;
        // Reuse the display's completed scene target as a screen-texture copy.
        // The lobby renders the DRC scene independently, so TV reuse cannot
        // overwrite a scene texture still needed by the GamePad resolve.
        // GX2CopySurface detaches/clobbers context state and shader mode on
        // real Wii U hardware, so we MUST re-bind ctx and resetPassStateCache().
        GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER, target->surface.image,target->surface.imageSize);
        GX2CopySurface(&target->surface,0,0,&postColor_[display].surface,0,0);
        postColorDirty_[display] = true;
        GX2Invalidate(static_cast<GX2InvalidateMode>(GX2_INVALIDATE_MODE_COLOR_BUFFER|GX2_INVALIDATE_MODE_TEXTURE),
            postColor_[display].surface.image,postColor_[display].surface.imageSize);
        if (ctx) GX2SetContextState(ctx);
        resetPassStateCache();
        GX2SetColorBuffer(target,GX2_RENDER_TARGET_0);
        GX2SetViewport(0,0,float(target->surface.width),float(target->surface.height),0,1);
        GX2SetScissor(0,0,target->surface.width,target->surface.height);
        setStatePost();
        ensureShaderMode(shader->vertexShader->mode);
        GX2SetFetchShader(&shader->fetchShader); GX2SetVertexShader(shader->vertexShader);
        GX2SetPixelShader(shader->pixelShader);
        GX2SetPixelUniformBlock(0, kUniformBlockSlotBytes, block);
        GX2SetPixelTexture(&postTex_[display],0); GX2SetPixelSampler(&postSampler_,0);
        if (pass == 1 && noiseReady) { GX2SetPixelTexture(&noise->texture,1); GX2SetPixelSampler(&skySampler_,1); }
        GX2SetAttribBuffer(0,6*sizeof(float),2*sizeof(float),postFSVBO_);
        GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES,3,0,1);
        drewAny = true;
    }
    if (drewAny) {
        if (ctx) GX2SetContextState(ctx);
        GX2SetColorBuffer(target,GX2_RENDER_TARGET_0);
        GX2SetViewport(0,0,float(target->surface.width),float(target->surface.height),0,1);
        GX2SetScissor(0,0,target->surface.width,target->surface.height);
    }
    resetPassStateCache();
    setStateUI();
    beginDeferredUISubpass();
}

inline void GX2Renderer::endUITV() {
    flushUIPass();
    if (onOverlayTV) {
        onOverlayTV();
        if (GX2ContextState* ctx = WHBGfxGetTVContextState()) GX2SetContextState(ctx);
        resetPassStateCache();
    }
#if OPENBR_HW_DEPTH
    if (sceneDepthReady_) {
        // The whole TV frame (scene + UI) is in our own colour buffer; copy it to
        // the TV scan buffer for display. Replaces WHBGfxFinishRenderTV().
        GX2CopyColorBufferToScanBuffer(&sceneColor_[0], GX2_SCAN_TARGET_TV);
        inUI_ = false;
        return;
    }
#endif
    WHBGfxFinishRenderTV();
    inUI_ = false;
}

inline void GX2Renderer::beginUIDRC() {
    textureCache.setDrawing(true);
    resetPassStateCache();
    setStateUI();
    // DRC framebuffer is already 854x480 on Cemu, matching the logical
    // DRC layout. But the UI in this project is authored in TV
    // coordinates (1280x720) — menu/hud/etc. pass positions relative to
    // the TV layout, and the GamePad is expected to show the same image
    // scaled. So we keep currentScreenW_/H_ at the TV logical space so
    // the GamePad renders the same UI as the TV, just rasterised onto
    // the 854x480 DRC framebuffer.
    GX2ColorBuffer* drcCB = WHBGfxGetDRCColourBuffer();
    float vpW = drcCB ? static_cast<float>(drcCB->surface.width) : static_cast<float>(kDRCWidth);
    float vpH = drcCB ? static_cast<float>(drcCB->surface.height) : static_cast<float>(kDRCHeight);
    uint32_t vpW_u32 = drcCB ? drcCB->surface.width : kDRCWidth;
    uint32_t vpH_u32 = drcCB ? drcCB->surface.height : kDRCHeight;

#if OPENBR_HW_DEPTH
    if (sceneDepthReady_) {
        GX2SetColorBuffer(&sceneColor_[1], GX2_RENDER_TARGET_0);
    } else
#endif
    if (drcCB) {
        GX2SetColorBuffer(drcCB, GX2_RENDER_TARGET_0);
    }
    GX2SetViewport(0.0f, 0.0f, vpW, vpH, 0.0f, 1.0f);
    GX2SetScissor(0, 0, vpW_u32, vpH_u32);
    currentScreenW_ = static_cast<float>(kTVWidth);
    currentScreenH_ = static_cast<float>(kTVHeight);
    // Continue the TV cursor; both displays share the protected frame page.
    inUI_ = true;
    beginDeferredUISubpass();
}

inline void GX2Renderer::endUIDRC() {
    flushUIPass();
    if (onOverlayDRC) {
        onOverlayDRC();
        if (GX2ContextState* ctx = WHBGfxGetDRCContextState()) GX2SetContextState(ctx);
        resetPassStateCache();
    }
#if OPENBR_HW_DEPTH
    if (sceneDepthReady_) {
        GX2CopyColorBufferToScanBuffer(&sceneColor_[1], GX2_SCAN_TARGET_DRC);
        inUI_ = false;
        return;
    }
#endif
    WHBGfxFinishRenderDRC();
    inUI_ = false;
}

inline void GX2Renderer::endFrame() {
    textureCache.setDrawing(false);
    // Queue swap and flush. Resource pages retire through their GPU timestamps;
    // the next WHB frame waits for scanout before reusing colour/depth targets.
    // On the very first frame, wait once before enabling TV/DRC scanout (matches WHBGfxFinishRender).
    GX2SwapScanBuffers();
    GX2Flush();
    resourceFrameStamp_[resourceFrameSlot_] = GX2GetLastSubmittedTimeStamp();
    if (!displayEnabled_) {
        GX2DrawDone();
        displayEnabled_ = true;
    }
    GX2SetTVEnable(TRUE);
    GX2SetDRCEnable(TRUE);
}

// ── Screen-space post-processing runtime ────────────────────────────────────────

inline void GX2Renderer::beginScenePostTarget(int display, GX2ColorBuffer* /*scanCB*/,
                                              GX2DepthBuffer* depth, bool depthValid,
                                              float vpW, float vpH,
                                              uint32_t vpWu, uint32_t vpHu) {
    GX2ColorBuffer& cb = postColor_[display];
    if (display == 0) {
        vpWu = std::min(sceneViewportWidth_,cb.surface.width);
        vpHu = std::min(sceneViewportHeight_,cb.surface.height);
        vpW = float(vpWu); vpH = float(vpHu);
        if (actualSceneWidth_ != vpWu || actualSceneHeight_ != vpHu)
            WHBLogPrintf("[Render] 3D TV viewport=%ux%u output=%ux%u",vpWu,vpHu,cb.surface.width,cb.surface.height);
        actualSceneWidth_ = vpWu; actualSceneHeight_ = vpHu;
    } else {
        vpWu = std::min(drcViewportWidth_,cb.surface.width);
        vpHu = std::min(drcViewportHeight_,cb.surface.height);
        vpW = float(vpWu); vpH = float(vpHu);
        if (actualDrcWidth_ != vpWu || actualDrcHeight_ != vpHu)
            WHBLogPrintf("[Render] 3D DRC viewport=%ux%u output=%ux%u",vpWu,vpHu,cb.surface.width,cb.surface.height);
        actualDrcWidth_ = vpWu; actualDrcHeight_ = vpHu;
    }
    GX2ContextState* ctx = display ? WHBGfxGetDRCContextState() : WHBGfxGetTVContextState();

    // Clear the offscreen colour (+ shared depth), then re-assert the targets —
    // GX2Clear* can detach the active render target on real hardware.
    GX2ClearColor(&cb, sceneClearColor.x, sceneClearColor.y, sceneClearColor.z, sceneClearColor.w);
    if (depthValid && depth) {
        GX2ClearDepthStencilEx(depth, 1.0f, 0, GX2_CLEAR_FLAGS_DEPTH);
    }
    GX2SetContextState(ctx);
    GX2SetColorBuffer(&cb, GX2_RENDER_TARGET_0);
    if (depthValid && depth) {
        GX2SetDepthBuffer(depth);
    }
    GX2SetViewport(0.0f, 0.0f, vpW, vpH, 0.0f, 1.0f);
    GX2SetScissor(0, 0, vpWu, vpHu);
    postColorDirty_[display] = true;
    resetPassStateCache();
}

inline void GX2Renderer::setStatePost() {
    GX2SetDepthOnlyControl(GX2_DISABLE, GX2_DISABLE, GX2_COMPARE_FUNC_ALWAYS);
    GX2SetAlphaTest(GX2_DISABLE, GX2_COMPARE_FUNC_ALWAYS, 0.0f);
    GX2SetTargetChannelMasks(GX2_CHANNEL_MASK_RGBA, GX2_CHANNEL_MASK_RGBA,
                             GX2_CHANNEL_MASK_RGBA, GX2_CHANNEL_MASK_RGBA,
                             GX2_CHANNEL_MASK_RGBA, GX2_CHANNEL_MASK_RGBA,
                             GX2_CHANNEL_MASK_RGBA, GX2_CHANNEL_MASK_RGBA);
    GX2SetColorControl(GX2_LOGIC_OP_COPY, GX2_ENABLE, GX2_DISABLE, GX2_ENABLE);
    GX2SetBlendControl(GX2_RENDER_TARGET_0,
        GX2_BLEND_MODE_ONE, GX2_BLEND_MODE_ZERO, GX2_BLEND_COMBINE_MODE_ADD,
        GX2_DISABLE,
        GX2_BLEND_MODE_ONE, GX2_BLEND_MODE_ZERO, GX2_BLEND_COMBINE_MODE_ADD);
    GX2SetCullOnlyControl(GX2_FRONT_FACE_CCW, GX2_DISABLE, GX2_DISABLE);
}

inline void GX2Renderer::bindPostProgram(bool useCas, bool useLightCas) {
    const bool envOnly = !vignetteEnabled_ && !postPosterEnabled_;
    WHBGfxShaderGroup* grp = &postShader_;
    if (!useCas) {
        if (envOnly && postShaderNoCasEnvOnlyLoaded_) grp = &postShaderNoCasEnvOnly_;
        else if (postShaderNoCasLoaded_) grp = &postShaderNoCas_;
    } else if (useLightCas) {
        if (envOnly && postShaderLightCasEnvOnlyLoaded_) grp = &postShaderLightCasEnvOnly_;
        else if (postShaderLightCasLoaded_) grp = &postShaderLightCas_;
    }
    const GX2ShaderMode vsMode = grp->vertexShader
        ? grp->vertexShader->mode : GX2_SHADER_MODE_UNIFORM_REGISTER;
    ensureShaderMode(vsMode);
    GX2SetFetchShader(&grp->fetchShader);
    GX2SetVertexShader(grp->vertexShader);
    GX2SetPixelShader(grp->pixelShader);
    boundFetchShader_ = &grp->fetchShader;
    boundVertexShader_ = grp->vertexShader;
    boundPixelShader_ = grp->pixelShader;
    boundMeshVariant_ = MeshShaderVariant::None;
    boundMeshUBO_ = nullptr;
    boundLightBlock_ = nullptr;
    boundSkinBlock_ = nullptr;
    uiProgramBound_ = false;
    uiSolidProgramBound_ = false;
}

inline void GX2Renderer::uploadAndBindPostUniforms(int display) {
    uint32_t block[56];
    block[0]  = gx2SwapF32(sourceEnvironmentGrade_ ? envBrightness_ : envBrightness_ * (1.0f / 1.49f));
    block[1]  = gx2SwapF32(envContrast_);
    block[2]  = gx2SwapF32(envSaturation_);
    block[3]  = gx2SwapF32(envAdjustEnabled_ ? (sourceEnvironmentGrade_ ? 2.0f : 1.0f) : 0.0f);
    block[4]  = gx2SwapF32(postBrightness_);
    block[5]  = gx2SwapF32(postContrast_);
    block[6]  = gx2SwapF32(postSaturation_);
    block[7]  = gx2SwapF32(postTintEffect_);
    block[8]  = gx2SwapF32(postRedVal_);
    block[9]  = gx2SwapF32(postGreenVal_);
    block[10] = gx2SwapF32(postBlueVal_);
    block[11] = gx2SwapF32(vignetteEnabled_ ? 1.0f : 0.0f);
    block[12] = gx2SwapF32(postPosterR_);
    block[13] = gx2SwapF32(postPosterG_);
    block[14] = gx2SwapF32(postPosterB_);
    block[15] = gx2SwapF32(postPosterEnabled_ ? 1.0f : 0.0f);
    block[16] = gx2SwapF32(postTintR_);
    block[17] = gx2SwapF32(postTintG_);
    block[18] = gx2SwapF32(postTintB_);
    block[19] = gx2SwapF32(postTintA_);
    const uint32_t surfW = std::max(1u, postColor_[display].surface.width);
    const uint32_t surfH = std::max(1u, postColor_[display].surface.height);
    const uint32_t srcW = (display == 0)
        ? (actualSceneWidth_ ? actualSceneWidth_ : surfW)
        : (actualDrcWidth_ ? actualDrcWidth_ : surfW);
    const uint32_t srcH = (display == 0)
        ? (actualSceneHeight_ ? actualSceneHeight_ : surfH)
        : (actualDrcHeight_ ? actualDrcHeight_ : surfH);
    block[20] = gx2SwapF32(float(srcW) / surfW);
    block[21] = gx2SwapF32(float(srcH) / surfH);
    block[22] = gx2SwapF32(.5f / surfW);
    block[23] = gx2SwapF32(.5f / surfH);
    const float sx=float(srcW)/std::max(1u,postOutputWidth_);
    const float sy=float(srcH)/std::max(1u,postOutputHeight_);
    const float cas[12]={sx,sy,.5f*sx-.5f,.5f*sy-.5f,
        -1.f/(8.f-3.f*.4f),srcW<postOutputWidth_ ? 1.f : 0.f,8.f*sx,0,
        float(srcW),float(srcH),float(postOutputWidth_),float(postOutputHeight_)};
    for (unsigned i=0;i<12;++i) block[24+i]=gx2SwapF32(cas[i]);

    // Precompute exact brightnessMatrix(b) * contrastMatrix(c) * saturationMatrix(s)
    // verbatim from main player/vignette.gdshader once per frame on CPU instead of
    // per pixel across 2.48M fragments.
    const float b = postBrightness_;
    const float c = postContrast_;
    const float t = (1.0f - c) * 0.5f;
    const float s = postSaturation_;
    const float oms = 1.0f - s;
    const float lx = 0.3086f * oms;
    const float ly = 0.6094f * oms;
    const float lz = 0.0820f * oms;
    Mat4 mB = Mat4::identity();
    mB.m[12] = b; mB.m[13] = b; mB.m[14] = b;
    Mat4 mC = Mat4::identity();
    mC.m[0] = c; mC.m[5] = c; mC.m[10] = c;
    mC.m[12] = t; mC.m[13] = t; mC.m[14] = t;
    Mat4 mS = Mat4::identity();
    mS.m[0] = lx + s * postRedVal_;   mS.m[1] = lx;                     mS.m[2]  = lx;
    mS.m[4] = ly;                     mS.m[5] = ly + s * postGreenVal_; mS.m[6]  = ly;
    mS.m[8] = lz;                     mS.m[9] = lz;                     mS.m[10] = lz + s * postBlueVal_;
    const Mat4 vigMat = mat4_multiply(mat4_multiply(mB, mC), mS);
    for (unsigned i = 0; i < 16; ++i) block[36 + i] = gx2SwapF32(vigMat.m[i]);
    block[52] = gx2SwapF32(postPosterR_ > 0.0f ? (1.0f / postPosterR_) : 0.0f);
    block[53] = gx2SwapF32(postPosterG_ > 0.0f ? (1.0f / postPosterG_) : 0.0f);
    block[54] = gx2SwapF32(postPosterB_ > 0.0f ? (1.0f / postPosterB_) : 0.0f);
    block[55] = 0u;

    void* ub = nullptr;
    if (cachedPostBlock_ && cachedPostEpoch_ == uniformBlockEpoch_ &&
        std::memcmp(cachedPostWords_, block, sizeof(block)) == 0) {
        ub = cachedPostBlock_;
    } else {
        ub = uploadUniformBlock(block, 56);
        if (ub) {
            std::memcpy(cachedPostWords_, block, sizeof(block));
            cachedPostEpoch_ = uniformBlockEpoch_;
            cachedPostBlock_ = ub;
        }
    }
    if (ub) {
        GX2SetPixelUniformBlock(0, kUniformBlockSlotBytes, ub);
    }
}

inline void GX2Renderer::resolvePost(int display, GX2ColorBuffer* scanCB,
                                     GX2ContextState* ctx,
                                     float vpW, float vpH,
                                     uint32_t vpWu, uint32_t vpHu) {
    if (!postColorReady_[display] || !scanCB) {
        return;
    }
    // Flush the offscreen colour writes and invalidate the texture cache once so TV
    // and DRC passes sharing postColor_[0] don't repeat a full-surface invalidate.
    if (postColorDirty_[display]) {
        GX2Invalidate(static_cast<GX2InvalidateMode>(GX2_INVALIDATE_MODE_COLOR_BUFFER |
                                                     GX2_INVALIDATE_MODE_TEXTURE),
                      postColor_[display].surface.image,
                      postColor_[display].surface.imageSize);
        postColorDirty_[display] = false;
    }

    // Target the scan colour buffer (no depth); draw the full-screen grade triangle.
    GX2SetContextState(ctx);
    GX2SetColorBuffer(scanCB, GX2_RENDER_TARGET_0);
    GX2SetViewport(0.0f, 0.0f, vpW, vpH, 0.0f, 1.0f);
    GX2SetScissor(0, 0, vpWu, vpHu);
    setStatePost();
    postOutputWidth_=vpWu; postOutputHeight_=vpHu;
    const uint32_t surfW = std::max(1u, postColor_[display].surface.width);
    const uint32_t srcW = (display == 0)
        ? (actualSceneWidth_ ? actualSceneWidth_ : surfW)
        : (actualDrcWidth_ ? actualDrcWidth_ : surfW);
    // Keep AMD FidelityFX CAS on TV only; DRC uses fast single-tap bilinear upscale.
    const bool envOnly = !vignetteEnabled_ && !postPosterEnabled_;
    const bool useCas = (display == 0) && (srcW < postOutputWidth_);
    const bool useLightCas = useCas && lightCasEnabled_ && postShaderLightCasLoaded_;
    bindPostProgram(useCas, useLightCas);
    uploadAndBindPostUniforms(display);
    uint32_t sampLoc = postSamplerLoc_;
    if (!useCas) {
        if (envOnly && postShaderNoCasEnvOnlyLoaded_) sampLoc = postNoCasEnvOnlySamplerLoc_;
        else if (postShaderNoCasLoaded_) sampLoc = postNoCasSamplerLoc_;
    } else if (useLightCas) {
        if (envOnly && postShaderLightCasEnvOnlyLoaded_) sampLoc = postLightCasEnvOnlySamplerLoc_;
        else if (postShaderLightCasLoaded_) sampLoc = postLightCasSamplerLoc_;
    }
    GX2SetPixelTexture(&postTex_[display], sampLoc);
    GX2SetPixelSampler(&postSampler_, sampLoc);
    GX2SetAttribBuffer(0, 6 * sizeof(float), 2 * sizeof(float), postFSVBO_);
    GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES, 3, 0, 1);

    // Force a rebind of the scene/UI programs and textures next use.
    resetPassStateCache();
}

inline void GX2Renderer::snapshotPostTVToDRC() {
    // Copy the ungraded TV 3D offscreen target (postColor_[0]) into postColor_[1]
    // using a single textured quad so mp_lobby can overwrite postColor_[0] during
    // its TV VHS canvas passes without forcing DRC to re-render the 3D scene.
    if (!postReady_ || !postColorReady_[0] || !postColorReady_[1] || !uiQuadReady_ || !uiShaderLoaded_) {
        return;
    }
    if (postColorDirty_[0]) {
        GX2Invalidate(static_cast<GX2InvalidateMode>(GX2_INVALIDATE_MODE_COLOR_BUFFER |
                                                     GX2_INVALIDATE_MODE_TEXTURE),
                      postColor_[0].surface.image,
                      postColor_[0].surface.imageSize);
        postColorDirty_[0] = false;
    }
    const uint32_t dstW = postColor_[1].surface.width;
    const uint32_t dstH = postColor_[1].surface.height;
    actualDrcWidth_ = dstW;
    actualDrcHeight_ = dstH;
    const uint32_t surfW = std::max(1u, postColor_[0].surface.width);
    const uint32_t surfH = std::max(1u, postColor_[0].surface.height);
    const uint32_t srcW = actualSceneWidth_ ? actualSceneWidth_ : surfW;
    const uint32_t srcH = actualSceneHeight_ ? actualSceneHeight_ : surfH;
    const float u1 = static_cast<float>(srcW) / static_cast<float>(surfW);
    const float v1 = static_cast<float>(srcH) / static_cast<float>(surfH);

    GX2SetColorBuffer(&postColor_[1], GX2_RENDER_TARGET_0);
    GX2SetViewport(0.0f, 0.0f, static_cast<float>(dstW), static_cast<float>(dstH), 0.0f, 1.0f);
    GX2SetScissor(0, 0, dstW, dstH);
    setStatePost();
    bindUIProgram();
    if (uiUsesUniformBlocks_) {
        const uint32_t block[8] = {
            gx2SwapF32(1.0f), gx2SwapF32(1.0f), gx2SwapF32(0.0f), gx2SwapF32(0.0f),
            gx2SwapF32(1.0f), gx2SwapF32(1.0f), gx2SwapF32(1.0f), gx2SwapF32(1.0f),
        };
        bindCachedUIUniforms(block);
    } else {
        const float ss[4] = {1.0f, 1.0f, 0.0f, 0.0f};
        const float mod[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        GX2SetVertexUniformReg(uiUnif_ScreenSize_offset, 4, reinterpret_cast<const uint32_t*>(ss));
        GX2SetVertexUniformReg(uiUnif_Modulate_offset, 4, reinterpret_cast<const uint32_t*>(mod));
    }
    const uint32_t byteOff = fillUIQuad(0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, u1, v1, 0.0f);
    GX2SetPixelTexture(&postTex_[0], uiUnif_Texture_loc);
    GX2SetPixelSampler(&postSampler_, uiUnif_Texture_loc);
    GX2SetAttribBuffer(0, kUIQuadStride, 4u * sizeof(float), static_cast<uint8_t*>(uiQuadVBO_) + byteOff);
    GX2DrawIndexedEx(GX2_PRIMITIVE_MODE_TRIANGLES, 6u, GX2_INDEX_TYPE_U16, uiQuadIBO_, 0, 1);

    postColorDirty_[1] = true;
    resetPassStateCache();
}

inline void GX2Renderer::resolvePostTV() {
    if (!postActive() || !postColorReady_[0]) return;
    GX2ColorBuffer* tvCB = WHBGfxGetTVColourBuffer();
    if (!tvCB) return;
    const float vpW = static_cast<float>(tvCB->surface.width);
    const float vpH = static_cast<float>(tvCB->surface.height);
    resolvePost(0, tvCB, WHBGfxGetTVContextState(), vpW, vpH,
                tvCB->surface.width, tvCB->surface.height);
}

inline void GX2Renderer::resolvePostDRC() {
    // The GamePad shows the SAME 3D scene as the TV, rendered ONCE: sample the TV
    // offscreen buffer (postColor_[0]) and grade it into the DRC scan buffer, scaled to
    // the DRC resolution by the viewport. This avoids re-rendering the whole lit scene
    // a second time (the expensive part) — only the cheap full-screen grade runs twice.
    if (!postActive() || !postColorReady_[0]) return;
    GX2ColorBuffer* drcCB = WHBGfxGetDRCColourBuffer();
    if (!drcCB) return;
    const float vpW = static_cast<float>(drcCB->surface.width);
    const float vpH = static_cast<float>(drcCB->surface.height);
    resolvePost(0, drcCB, WHBGfxGetDRCContextState(), vpW, vpH,
                drcCB->surface.width, drcCB->surface.height);
}

inline void GX2Renderer::resolvePostDRCIndependent() {
    // Dual-screen local multiplayer: DRC rendered its OWN 3D scene from Player 2's
    // camera into postColor_[1]. Grade postColor_[1] into the DRC scan buffer.
    if (!postActive() || !postColorReady_[1]) return;
    GX2ColorBuffer* drcCB = WHBGfxGetDRCColourBuffer();
    if (!drcCB) return;
    const float vpW = static_cast<float>(drcCB->surface.width);
    const float vpH = static_cast<float>(drcCB->surface.height);
    resolvePost(1, drcCB, WHBGfxGetDRCContextState(), vpW, vpH,
                drcCB->surface.width, drcCB->surface.height);
}

inline void GX2Renderer::beginDRCPass() {
    // Set up the DRC render context without rendering the 3D scene (the TV scene is
    // reused via resolvePostDRC). Mirrors what beginSceneDRC does for WHBGfx bring-up.
    WHBGfxBeginRenderDRC();
}

inline void GX2Renderer::logFirstFrameDiagnostics(FILE* log) const {
    if (!log) return;

    GX2ColorBuffer* tvCB  = WHBGfxGetTVColourBuffer();
    GX2ColorBuffer* drcCB = WHBGfxGetDRCColourBuffer();
    GX2DepthBuffer* depCBTV = WHBGfxGetTVDepthBuffer();
    GX2DepthBuffer* depCBDRC = WHBGfxGetDRCDepthBuffer();

    const uint32_t tvW  = tvCB  ? tvCB->surface.width   : 0;
    const uint32_t tvH  = tvCB  ? tvCB->surface.height  : 0;
    const uint32_t drcW = drcCB ? drcCB->surface.width  : 0;
    const uint32_t drcH = drcCB ? drcCB->surface.height : 0;
    const uint32_t depTVW = depCBTV ? depCBTV->surface.width  : 0;
    const uint32_t depTVH = depCBTV ? depCBTV->surface.height : 0;
    const uint32_t depDRCW = depCBDRC ? depCBDRC->surface.width  : 0;
    const uint32_t depDRCH = depCBDRC ? depCBDRC->surface.height : 0;

    fprintf(log, "[GX2Diag] TV  colour buffer : %u x %u\n", tvW, tvH);
    fprintf(log, "[GX2Diag] DRC colour buffer : %u x %u\n", drcW, drcH);
    fprintf(log, "[GX2Diag] TV  depth  buffer : %u x %u\n", depTVW, depTVH);
    fprintf(log, "[GX2Diag] DRC depth  buffer : %u x %u%s\n",
            depDRCW, depDRCH, depCBDRC ? "" : " (fallback unavailable)");
    fprintf(log, "[GX2Diag] renderer depth ptrs: TV=%p DRC=%p\n",
            static_cast<void*>(tvDepthBuffer_),
            static_cast<void*>(drcDepthBuffer_));
    fprintf(log, "[GX2Diag] kTVWidth/kTVHeight : %u x %u (UI logical space)\n",
            kTVWidth, kTVHeight);
    fprintf(log, "[GX2Diag] kDRCWidth/kDRCHeight: %u x %u\n", kDRCWidth, kDRCHeight);
    fprintf(log, "[GX2Diag] kTVAspect : %.4f   kDRCAspect : %.4f\n",
            kTVAspect, kDRCAspect);

    // Scene viewport that will be used (same logic as beginSceneTV)
    const float sceneVpW = tvCB ? static_cast<float>(tvW) : static_cast<float>(kTVWidth);
    const float sceneVpH = tvCB ? static_cast<float>(tvH) : static_cast<float>(kTVHeight);
    fprintf(log, "[GX2Diag] scene viewport   : 0 0 %.0f %.0f\n", sceneVpW, sceneVpH);

    // UI pass viewport and shader uScreenSize
    fprintf(log, "[GX2Diag] UI viewport      : 0 0 %.0f %.0f\n", sceneVpW, sceneVpH);
    fprintf(log, "[GX2Diag] UI uScreenSize   : %.0f x %.0f  (NDC = pixel/this)\n",
            static_cast<float>(kTVWidth), static_cast<float>(kTVHeight));
    fprintf(log, "[GX2Diag] Mesh uniforms    : uMVP=%u uMod=%u sampler=%u vsMode=%u psMode=%u\n",
            meshUnif_MVP_offset,
            meshUnif_Modulate_offset,
            meshUnif_Texture_loc,
            meshShader_.vertexShader ? static_cast<unsigned>(meshShader_.vertexShader->mode) : 0u,
            meshShader_.pixelShader ? static_cast<unsigned>(meshShader_.pixelShader->mode) : 0u);
    fprintf(log, "[GX2Diag] UI uniforms      : uScreen=%u uMod=%u sampler=%u vsMode=%u psMode=%u\n",
            uiUnif_ScreenSize_offset,
            uiUnif_Modulate_offset,
            uiUnif_Texture_loc,
            uiShader_.vertexShader ? static_cast<unsigned>(uiShader_.vertexShader->mode) : 0u,
            uiShader_.pixelShader ? static_cast<unsigned>(uiShader_.pixelShader->mode) : 0u);
    fprintf(log, "[GX2Diag] Shader backend   : %s meshUBO=%u uiUBO=%u uniformRing=%p\n",
            cafeGLSLRuntimeShaders_ ? "CafeGLSL runtime" : "GFD",
            meshUsesUniformBlocks_ ? 1u : 0u,
            uiUsesUniformBlocks_ ? 1u : 0u,
            uniformBlockRing_);
    fprintf(log, "[GX2Diag] Solid UI shader  : loaded=%u progInv=%u fetchInv=%u\n",
            uiSolidShaderLoaded_ ? 1u : 0u,
            uiSolidShaderProgramInvalidated_ ? 1u : 0u,
            uiSolidFetchShaderInvalidated_ ? 1u : 0u);

    // Sanity: if TV colour buffer differs from kTVWidth x kTVHeight, the viewport
    // covers more pixels than the UI coordinate space, which is correct (NDC
    // stretches to fill the larger buffer).  Log a note so we can verify.
    if (tvW != kTVWidth || tvH != kTVHeight) {
        fprintf(log, "[GX2Diag] NOTE: TV buffer (%ux%u) != logical space (%ux%u) — "
                "Cemu is upscaling.  NDC [-1..1] maps to full %ux%u buffer.\n",
                tvW, tvH, kTVWidth, kTVHeight, tvW, tvH);
    }
    fflush(log);
}

// ── State switches ────────────────────────────────────────────────────────────

inline void GX2Renderer::resetPassStateCache() {
    boundMeshVariant_ = MeshShaderVariant::None;
    boundFetchShader_ = nullptr;
    boundVertexShader_ = nullptr;
    boundPixelShader_ = nullptr;
    boundMeshUBO_ = nullptr;
    boundShaderMode_ = -1;
    boundBlendMode_ = -1;
    boundDepthMode_ = -1;
    boundCullFront_ = -1;
    boundCullBack_ = -1;
    boundFrontFace_ = GX2_FRONT_FACE_CCW;
    uiProgramBound_ = false;
    uiSolidProgramBound_ = false;
    meshTextureBound_ = false;
    boundMeshTexture_ = nullptr;
    boundMeshFilter_ = -1;
    uiTextureBound_ = false;
    boundUITexture_ = nullptr;
    boundLightBlock_ = nullptr;
    boundLayerBlock_ = nullptr;
    boundUIBlock_ = nullptr;
    boundSkinBlock_ = nullptr;
    currentHasAlpha_ = false;
}

inline void GX2Renderer::applyCullControl(GX2FrontFace frontFace, int cullFront, int cullBack) {
    if (boundCullFront_ == cullFront && boundCullBack_ == cullBack && boundFrontFace_ == frontFace) {
        return;
    }
    boundFrontFace_ = frontFace;
    boundCullFront_ = cullFront;
    boundCullBack_ = cullBack;
    GX2SetCullOnlyControl(frontFace,
                          cullFront ? GX2_ENABLE : GX2_DISABLE,
                          cullBack ? GX2_ENABLE : GX2_DISABLE);
}

inline void GX2Renderer::setStateOpaque() {
    const int desiredDepth = hwDepthActive() ? 0 : 2;
    if (boundDepthMode_ != desiredDepth) {
        if (desiredDepth == 0) {
            GX2SetDepthOnlyControl(GX2_ENABLE, GX2_ENABLE, GX2_COMPARE_FUNC_LEQUAL);
        } else {
            GX2SetDepthOnlyControl(GX2_DISABLE, GX2_DISABLE, GX2_COMPARE_FUNC_ALWAYS);
        }
        boundDepthMode_ = desiredDepth;
    }
    if (boundBlendMode_ != 0) {
        GX2SetAlphaTest(GX2_DISABLE, GX2_COMPARE_FUNC_ALWAYS, 0.0f);
        GX2SetTargetChannelMasks(GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA);
        GX2SetColorControl(GX2_LOGIC_OP_COPY, GX2_ENABLE, GX2_DISABLE, GX2_ENABLE);
        GX2SetBlendControl(GX2_RENDER_TARGET_0,
            GX2_BLEND_MODE_ONE, GX2_BLEND_MODE_ZERO, GX2_BLEND_COMBINE_MODE_ADD,
            GX2_DISABLE,
            GX2_BLEND_MODE_ONE, GX2_BLEND_MODE_ZERO, GX2_BLEND_COMBINE_MODE_ADD);
        boundBlendMode_ = 0;
    }
    // Cull/front-face state is owned directly by drawMesh() to avoid redundant
    // double GX2SetCullOnlyControl() writes on every 3D draw call.
    currentHasAlpha_ = false;
}

inline void GX2Renderer::setStateAlpha() {
    const int desiredDepth = hwDepthActive() ? 1 : 2;
    if (boundDepthMode_ != desiredDepth) {
        if (desiredDepth == 1) {
            GX2SetDepthOnlyControl(GX2_ENABLE, GX2_DISABLE, GX2_COMPARE_FUNC_LEQUAL);
        } else {
            GX2SetDepthOnlyControl(GX2_DISABLE, GX2_DISABLE, GX2_COMPARE_FUNC_ALWAYS);
        }
        boundDepthMode_ = desiredDepth;
    }
    if (boundBlendMode_ != 1) {
        GX2SetAlphaTest(GX2_DISABLE, GX2_COMPARE_FUNC_ALWAYS, 0.0f);
        GX2SetTargetChannelMasks(GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA);
        GX2SetColorControl(GX2_LOGIC_OP_COPY, GX2_ENABLE, GX2_DISABLE, GX2_ENABLE);
        GX2SetBlendControl(GX2_RENDER_TARGET_0,
            GX2_BLEND_MODE_SRC_ALPHA, GX2_BLEND_MODE_INV_SRC_ALPHA, GX2_BLEND_COMBINE_MODE_ADD,
            GX2_ENABLE,
            GX2_BLEND_MODE_ONE,       GX2_BLEND_MODE_INV_SRC_ALPHA, GX2_BLEND_COMBINE_MODE_ADD);
        boundBlendMode_ = 1;
    }
    currentHasAlpha_ = true;
}

inline void GX2Renderer::setStateAdditive() {
    const int desiredDepth = hwDepthActive() ? 1 : 2;
    if (boundDepthMode_ != desiredDepth) {
        if (desiredDepth == 1) {
            GX2SetDepthOnlyControl(GX2_ENABLE, GX2_DISABLE, GX2_COMPARE_FUNC_LEQUAL);
        } else {
            GX2SetDepthOnlyControl(GX2_DISABLE, GX2_DISABLE, GX2_COMPARE_FUNC_ALWAYS);
        }
        boundDepthMode_ = desiredDepth;
    }
    if (boundBlendMode_ != 2) {
        GX2SetAlphaTest(GX2_DISABLE, GX2_COMPARE_FUNC_ALWAYS, 0.0f);
        GX2SetTargetChannelMasks(GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA);
        GX2SetColorControl(GX2_LOGIC_OP_COPY, GX2_ENABLE, GX2_DISABLE, GX2_ENABLE);
        GX2SetBlendControl(GX2_RENDER_TARGET_0,
            GX2_BLEND_MODE_SRC_ALPHA, GX2_BLEND_MODE_ONE, GX2_BLEND_COMBINE_MODE_ADD,
            GX2_ENABLE,
            GX2_BLEND_MODE_ONE, GX2_BLEND_MODE_ONE, GX2_BLEND_COMBINE_MODE_ADD);
        boundBlendMode_ = 2;
    }
    currentHasAlpha_ = true;
}

inline void GX2Renderer::setStateUI() {
    if (boundDepthMode_ != 2) {
        GX2SetDepthOnlyControl(GX2_DISABLE, GX2_DISABLE, GX2_COMPARE_FUNC_ALWAYS);
        boundDepthMode_ = 2;
    }
    if (boundBlendMode_ != 3) {
        GX2SetAlphaTest(GX2_DISABLE, GX2_COMPARE_FUNC_ALWAYS, 0.0f);
        GX2SetTargetChannelMasks(GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA);
        GX2SetColorControl(GX2_LOGIC_OP_COPY, GX2_ENABLE, GX2_DISABLE, GX2_ENABLE);
        GX2SetBlendControl(GX2_RENDER_TARGET_0,
            GX2_BLEND_MODE_SRC_ALPHA, GX2_BLEND_MODE_INV_SRC_ALPHA, GX2_BLEND_COMBINE_MODE_ADD,
            GX2_ENABLE,
            GX2_BLEND_MODE_ONE,       GX2_BLEND_MODE_INV_SRC_ALPHA, GX2_BLEND_COMBINE_MODE_ADD);
        boundBlendMode_ = 3;
    }
    applyCullControl(GX2_FRONT_FACE_CCW, 0, 0);
}

inline void GX2Renderer::ensureShaderMode(GX2ShaderMode mode) {
    const int desired = static_cast<int>(mode);
    if (boundShaderMode_ == desired) {
        return;
    }
    GX2SetShaderMode(mode);
    boundShaderMode_ = desired;
}

inline void GX2Renderer::bindMeshProgram(MeshShaderVariant variant) {
    if (variant == MeshShaderVariant::None) variant = MeshShaderVariant::Lit;
    if (variant == MeshShaderVariant::Unshaded && !meshUnshadedShaderLoaded_) variant = MeshShaderVariant::Lit;
    if (variant == MeshShaderVariant::Lit0 && !meshLit0ShaderLoaded_) variant = MeshShaderVariant::LitAtt1_1;
    if (variant == MeshShaderVariant::LitDir1 && !meshLitDir1ShaderLoaded_) variant = MeshShaderVariant::Lit;
    if (variant == MeshShaderVariant::LitAtt1_1 && !meshLitAtt1_1ShaderLoaded_) variant = MeshShaderVariant::LitAtt1_2;
    if (variant == MeshShaderVariant::LitAtt1_2 && !meshLitAtt1_2ShaderLoaded_) variant = MeshShaderVariant::LitFast2;
    if (variant == MeshShaderVariant::LitAtt1_4 && !meshLitAtt1_4ShaderLoaded_) variant = MeshShaderVariant::LitFast;
    if (variant == MeshShaderVariant::LitAtt1_5 && !meshLitAtt1_5ShaderLoaded_) variant = MeshShaderVariant::LitAtt1_8;
    if (variant == MeshShaderVariant::LitAtt1_8 && !meshLitAtt1_8ShaderLoaded_) variant = MeshShaderVariant::LitPow8;
    if (variant == MeshShaderVariant::LitFast2 && !meshLitFast2ShaderLoaded_) variant = MeshShaderVariant::LitFast;
    if (variant == MeshShaderVariant::LitPow2 && !meshLitPow2ShaderLoaded_) variant = MeshShaderVariant::LitPow4;
    if (variant == MeshShaderVariant::LitFast && !meshLitFastShaderLoaded_) variant = MeshShaderVariant::LitPow4;
    if (variant == MeshShaderVariant::LitPow4 && !meshLitPow4ShaderLoaded_) variant = MeshShaderVariant::LitPow8;
    if (variant == MeshShaderVariant::LitPow8 && !meshLitPow8ShaderLoaded_) variant = MeshShaderVariant::Lit;
    if (boundMeshVariant_ == variant) {
        return;
    }
    WHBGfxShaderGroup* grp = &meshShader_;
    if (variant == MeshShaderVariant::Unshaded) grp = &meshUnshadedShader_;
    else if (variant == MeshShaderVariant::Lit0) grp = &meshLit0Shader_;
    else if (variant == MeshShaderVariant::LitDir1) grp = &meshLitDir1Shader_;
    else if (variant == MeshShaderVariant::LitAtt1_1) grp = &meshLitAtt1_1Shader_;
    else if (variant == MeshShaderVariant::LitAtt1_2) grp = &meshLitAtt1_2Shader_;
    else if (variant == MeshShaderVariant::LitAtt1_4) grp = &meshLitAtt1_4Shader_;
    else if (variant == MeshShaderVariant::LitAtt1_5) grp = &meshLitAtt1_5Shader_;
    else if (variant == MeshShaderVariant::LitAtt1_8) grp = &meshLitAtt1_8Shader_;
    else if (variant == MeshShaderVariant::LitFast2) grp = &meshLitFast2Shader_;
    else if (variant == MeshShaderVariant::LitPow2) grp = &meshLitPow2Shader_;
    else if (variant == MeshShaderVariant::LitFast) grp = &meshLitFastShader_;
    else if (variant == MeshShaderVariant::LitPow4) grp = &meshLitPow4Shader_;
    else if (variant == MeshShaderVariant::LitPow8) grp = &meshLitPow8Shader_;

    // All 4-varying lit variants compile from identical kRuntimeMeshVertexShader;
    // share meshShader_'s fetch & vertex shader so switching between lit profiles
    // only updates the pixel shader!
    const bool usesShared4VaryingVS =
        (variant != MeshShaderVariant::Unshaded &&
         variant != MeshShaderVariant::Lit0 &&
         variant != MeshShaderVariant::LitDir1);
    const bool usesShared2VaryingVS =
        (variant == MeshShaderVariant::Unshaded || variant == MeshShaderVariant::Lit0) &&
        meshUnshadedShaderLoaded_;
    WHBGfxShaderGroup* vsGrp = usesShared4VaryingVS ? &meshShader_
                             : (usesShared2VaryingVS ? &meshUnshadedShader_ : grp);

    const GX2ShaderMode vsMode = vsGrp->vertexShader
        ? vsGrp->vertexShader->mode
        : GX2_SHADER_MODE_UNIFORM_REGISTER;
    ensureShaderMode(vsMode);
    if (boundFetchShader_ != &vsGrp->fetchShader) {
        GX2SetFetchShader(&vsGrp->fetchShader);
        boundFetchShader_ = &vsGrp->fetchShader;
    }
    if (boundVertexShader_ != vsGrp->vertexShader) {
        GX2SetVertexShader(vsGrp->vertexShader);
        boundVertexShader_ = vsGrp->vertexShader;
        boundMeshUBO_ = nullptr;
    }
    if (boundPixelShader_ != grp->pixelShader) {
        GX2SetPixelShader(grp->pixelShader);
        boundPixelShader_ = grp->pixelShader;
    }
    const bool wasLit = (boundMeshVariant_ != MeshShaderVariant::None &&
                         boundMeshVariant_ != MeshShaderVariant::Unshaded);
    const bool nowLit = (variant != MeshShaderVariant::Unshaded);
    if (!wasLit || !nowLit) {
        boundLightBlock_ = nullptr;
    }
    boundMeshVariant_ = variant;
    boundLayerBlock_ = boundSkinBlock_ = nullptr;
    uiProgramBound_ = false;
    uiSolidProgramBound_ = false;
}

inline void GX2Renderer::bindUIProgram() {
    if (uiProgramBound_) {
        return;
    }
    const GX2ShaderMode vsMode = uiShader_.vertexShader
        ? uiShader_.vertexShader->mode
        : GX2_SHADER_MODE_UNIFORM_REGISTER;
    const GX2ShaderMode psMode = uiShader_.pixelShader
        ? uiShader_.pixelShader->mode
        : vsMode;
    if (vsMode != psMode) {
        WHBLogPrintf("GX2Renderer: UI shader mode mismatch (vs=%u ps=%u)",
                     static_cast<unsigned>(vsMode),
                     static_cast<unsigned>(psMode));
    }
    ensureShaderMode(vsMode);
    GX2SetFetchShader(&uiShader_.fetchShader);
    GX2SetVertexShader(uiShader_.vertexShader);
    GX2SetPixelShader(uiShader_.pixelShader);
    boundFetchShader_ = &uiShader_.fetchShader;
    boundVertexShader_ = uiShader_.vertexShader;
    boundPixelShader_ = uiShader_.pixelShader;
    boundMeshUBO_ = nullptr;
    boundLightBlock_ = nullptr;
    uiProgramBound_ = true;
    boundUIBlock_=nullptr;
    uiSolidProgramBound_ = false;
    boundMeshVariant_ = MeshShaderVariant::None;
    boundSkinBlock_ = nullptr;
}

inline void GX2Renderer::bindUISolidProgram() {
    if (uiSolidProgramBound_ || !uiSolidShaderLoaded_) {
        return;
    }
    const GX2ShaderMode vsMode = uiSolidShader_.vertexShader
        ? uiSolidShader_.vertexShader->mode
        : GX2_SHADER_MODE_UNIFORM_REGISTER;
    const GX2ShaderMode psMode = uiSolidShader_.pixelShader
        ? uiSolidShader_.pixelShader->mode
        : vsMode;
    if (vsMode != psMode) {
        WHBLogPrintf("GX2Renderer: solid UI shader mode mismatch (vs=%u ps=%u)",
                     static_cast<unsigned>(vsMode),
                     static_cast<unsigned>(psMode));
    }
    ensureShaderMode(vsMode);
    GX2SetFetchShader(&uiSolidShader_.fetchShader);
    GX2SetVertexShader(uiSolidShader_.vertexShader);
    GX2SetPixelShader(uiSolidShader_.pixelShader);
    boundFetchShader_ = &uiSolidShader_.fetchShader;
    boundVertexShader_ = uiSolidShader_.vertexShader;
    boundPixelShader_ = uiSolidShader_.pixelShader;
    boundMeshUBO_ = nullptr;
    boundLightBlock_ = nullptr;
    uiSolidProgramBound_ = true;
    uiProgramBound_ = false;
    boundMeshVariant_ = MeshShaderVariant::None;
    boundSkinBlock_ = nullptr;
}

// ── 3D mesh drawing ───────────────────────────────────────────────────────────

inline void GX2Renderer::drawMesh(const MeshGPUBuffer* gpuBuf,
                                   const Mat4&          mvp,
                                   const Mat4&          model,
                                   const Vec4&          modulate,
                                   GX2TextureEntry*     texEntry,
                                   bool                 hasAlpha,
                                   bool                 additiveBlend,
                                   bool                 unshaded,
                                   bool                 noDepthTest,
                                   uint32_t             /*lightLayerMask*/,
                                   int cullMode,
                                   void* preuploadedMeshUBO, bool alphaDepthWrite, int textureFilter,
                                   void* /*preuploadedLayerUBO*/,
                                   LightShaderProfile lightProfile,
                                   int flippedWindingOverride) {
    if (gpuFaulted_ || !gpuBuf || !gpuBuf->valid || gpuBuf->indexCount == 0) return;

    // Switch blend state if transparency mode changes.
    if (!hasAlpha) {
        setStateOpaque();
    } else if (additiveBlend) {
        setStateAdditive();
    } else {
        setStateAlpha();
    }

    if (noDepthTest) {
        if (boundDepthMode_ != 2) {
            GX2SetDepthOnlyControl(GX2_DISABLE, GX2_DISABLE, GX2_COMPARE_FUNC_ALWAYS);
            boundDepthMode_ = 2;
        }
    } else if (hasAlpha && alphaDepthWrite && hwDepthActive()) {
        if (boundDepthMode_ != 3) {
            GX2SetDepthOnlyControl(GX2_ENABLE, GX2_ENABLE, GX2_COMPARE_FUNC_LEQUAL);
            boundDepthMode_ = 3;
        }
    }

    const bool effectivelyUnshaded = unshaded || (!lightingEnabled_ && fogColorDensity_.w <= 0.0f);
    MeshShaderVariant desiredVariant = MeshShaderVariant::Lit;
    if (effectivelyUnshaded && meshUnshadedShaderLoaded_) {
        desiredVariant = MeshShaderVariant::Unshaded;
    } else if (!unshaded && fogColorDensity_.w <= 0.0f) {
        switch (lightProfile) {
            case LightShaderProfile::Lit0:   desiredVariant = MeshShaderVariant::Lit0; break;
            case LightShaderProfile::Dir1:   desiredVariant = MeshShaderVariant::LitDir1; break;
            case LightShaderProfile::Att1_1: desiredVariant = MeshShaderVariant::LitAtt1_1; break;
            case LightShaderProfile::Att1_2: desiredVariant = MeshShaderVariant::LitAtt1_2; break;
            case LightShaderProfile::Att1_4: desiredVariant = MeshShaderVariant::LitAtt1_4; break;
            case LightShaderProfile::Att1_5: desiredVariant = MeshShaderVariant::LitAtt1_5; break;
            case LightShaderProfile::Att1_8: desiredVariant = MeshShaderVariant::LitAtt1_8; break;
            case LightShaderProfile::Fast2:  desiredVariant = MeshShaderVariant::LitFast2; break;
            case LightShaderProfile::Pow2:   desiredVariant = MeshShaderVariant::LitPow2; break;
            case LightShaderProfile::Fast:   desiredVariant = MeshShaderVariant::LitFast; break;
            case LightShaderProfile::Pow4:   desiredVariant = MeshShaderVariant::LitPow4; break;
            case LightShaderProfile::Pow8:   desiredVariant = MeshShaderVariant::LitPow8; break;
            default:                         desiredVariant = MeshShaderVariant::Lit; break;
        }
    }
    bindMeshProgram(desiredVariant);

    // Godot front faces use clockwise winding. Mirrored models reverse it.
    bool flippedWinding = false;
    if (flippedWindingOverride >= 0) {
        flippedWinding = (flippedWindingOverride != 0);
    } else {
        const float determinant = model.m[0] * (model.m[5] * model.m[10] - model.m[6] * model.m[9])
            - model.m[4] * (model.m[1] * model.m[10] - model.m[2] * model.m[9])
            + model.m[8] * (model.m[1] * model.m[6] - model.m[2] * model.m[5]);
        flippedWinding = (determinant < 0.0f);
    }
    applyCullControl(flippedWinding ? GX2_FRONT_FACE_CCW : GX2_FRONT_FACE_CW,
                     cullMode == 1 ? 1 : 0, cullMode == 0 ? 1 : 0);

    if (meshUsesUniformBlocks_) {
        void* uniformBlock = preuploadedMeshUBO ? preuploadedMeshUBO : uploadMeshUniformBlock(mvp, model, modulate);
        if (uniformBlock && boundMeshUBO_ != uniformBlock) {
            GX2SetVertexUniformBlock(0, kUniformBlockSlotBytes, uniformBlock);
            boundMeshUBO_ = uniformBlock;
        }
    } else {
        // uMVP: 16 float32 = mat4 column-major (matches our Mat4 layout).
        GX2SetVertexUniformReg(meshUnif_MVP_offset, 16,
                               reinterpret_cast<const uint32_t*>(mvp.m));

        // uModulate: 4 floats.
        const float mod4[4] = {modulate.x, modulate.y, modulate.z, modulate.w};
        GX2SetVertexUniformReg(meshUnif_Modulate_offset, 4,
                               reinterpret_cast<const uint32_t*>(mod4));
    }

    const bool boundUnshadedPS = (boundMeshVariant_ == MeshShaderVariant::Unshaded);
    if (!boundUnshadedPS) {
        void* lightBlock = unshaded ? lightsUBO_[2] : currentLightsBlock_;
        if (lightsReady_ && lightBlock && boundLightBlock_ != lightBlock) {
            GX2SetPixelUniformBlock(0, kLightBlockBindBytes, lightBlock);
            boundLightBlock_ = lightBlock;
        }
    }

    const bool textured = (texEntry != nullptr && texEntry->valid);
    GX2TextureEntry* boundTexture = textured ? texEntry : whiteTexture_;

    // Bind texture + sampler independently to avoid redundant sampler writes.
    if (boundTexture && boundTexture->valid) {
        if (!meshTextureBound_ || boundMeshTexture_ != boundTexture) {
            GX2SetPixelTexture(&boundTexture->texture, meshUnif_Texture_loc);
            boundMeshTexture_ = boundTexture;
            meshTextureBound_ = true;
        }
        if (boundMeshFilter_ != textureFilter) {
            GX2SetPixelSampler(&textureCache.materialSamplers[std::clamp(textureFilter,0,5)], meshUnif_Texture_loc);
            boundMeshFilter_ = textureFilter;
        }
    }

    // Bind vertex buffer.
    GX2SetAttribBuffer(0,
                       gpuBuf->vboBytes,
                       gpuBuf->vboStride,
                       gpuBuf->vboData);

    // Draw indexed.
    GX2DrawIndexedEx(GX2_PRIMITIVE_MODE_TRIANGLES,
                     gpuBuf->indexCount,
                     GX2_INDEX_TYPE_U16,
                     gpuBuf->iboData,
                     0,
                     1);
    ++drawCallCount_;
    if (gpuValidation_ && !validateGpuStage("mesh draw")) {
        WHBLogPrintf("[GPU draw data] vbo=%p bytes=%u stride=%u ibo=%p bytes=%u indices=%u tex=%p %ux%u format=%u tile=%u mips=%u",
            gpuBuf->vboData,gpuBuf->vboBytes,gpuBuf->vboStride,gpuBuf->iboData,gpuBuf->iboBytes,gpuBuf->indexCount,
            boundTexture ? boundTexture->imageData : nullptr,
            boundTexture ? boundTexture->texture.surface.width : 0u,boundTexture ? boundTexture->texture.surface.height : 0u,
            boundTexture ? unsigned(boundTexture->texture.surface.format) : 0u,
            boundTexture ? unsigned(boundTexture->texture.surface.tileMode) : 0u,
            boundTexture ? boundTexture->texture.surface.mipLevels : 0u);
        WHBLogPrintf("[GPU draw texture] %s",boundTexture ? boundTexture->debugName.c_str() : "none");
    }
}

// ── UI quad helpers ───────────────────────────────────────────────────────────

inline uint32_t GX2Renderer::fillUIQuad(float x, float y, float w, float h,
                                          float u0, float v0, float u1, float v1,
                                          float angleRad) {
    // Ring wrap: if we've exhausted all slots, sync the GPU and start over.
    if (uiQuadCursor_ >= kUIMaxQuads) {
        GX2DrawDone();
        uiQuadCursor_ = 0;
    }

    const uint32_t slot       = uiQuadCursor_++;
    const uint32_t byteOffset = (resourceFrameSlot_ * kUIMaxQuads + slot) * kUIQuadStride;

    // Corner positions (screen space). For a rotated control (Godot Control.rotation,
    // e.g. the spinning options vinyl) we rotate the four corners around the rect
    // centre — which equals the Godot pivot_offset for centre-pivoted sprites like
    // the vinyl (pivot 192,192 on a 384px texture). Positive angle is clockwise to
    // match Godot 2D (Y points down both here and in Godot screen space).
    float tlx = x,     tly = y;
    float trx = x + w, try_ = y;
    float blx = x,     bly = y + h;
    float brx = x + w, bry = y + h;
    if (angleRad != 0.0f) {
        const float cx = x + w * 0.5f;
        const float cy = y + h * 0.5f;
        const float cs = std::cos(angleRad);
        const float sn = std::sin(angleRad);
        const auto rot = [&](float& px, float& py) {
            const float dx = px - cx;
            const float dy = py - cy;
            px = cx + dx * cs - dy * sn;
            py = cy + dx * sn + dy * cs;
        };
        rot(tlx, tly); rot(trx, try_); rot(blx, bly); rot(brx, bry);
    }

    // Write quad vertices: TL, TR, BL, BR
    float* verts = reinterpret_cast<float*>(static_cast<uint8_t*>(uiQuadVBO_) + byteOffset);
    verts[0]  = tlx; verts[1]  = tly;  verts[2]  = u0; verts[3]  = v0; // TL
    verts[4]  = trx; verts[5]  = try_; verts[6]  = u1; verts[7]  = v0; // TR
    verts[8]  = blx; verts[9]  = bly;  verts[10] = u0; verts[11] = v1; // BL
    verts[12] = brx; verts[13] = bry;  verts[14] = u1; verts[15] = v1; // BR

    // Invalidate only this slot — avoids flushing the entire ring buffer per draw.
    DCFlushRange(static_cast<uint8_t*>(uiQuadVBO_) + byteOffset, kUIQuadStride);
    GX2Invalidate(GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER,
                  static_cast<uint8_t*>(uiQuadVBO_) + byteOffset, kUIQuadStride);
    return byteOffset;
}

inline uint32_t GX2Renderer::fillUISolidQuad(float x, float y, float w, float h,
                                             const Vec4& color) {
    if (uiQuadCursor_ >= kUIMaxQuads) {
        GX2DrawDone();
        uiQuadCursor_ = 0;
    }

    const uint32_t slot       = uiQuadCursor_++;
    const uint32_t byteOffset = (resourceFrameSlot_ * kUIMaxQuads + slot) * kUIQuadStride;

    const auto ndcX = [&](float px) -> float {
        return (px / currentScreenW_) * 2.0f - 1.0f;
    };
    const auto ndcY = [&](float py) -> float {
        return -((py / currentScreenH_) * 2.0f - 1.0f);
    };

    const float x0 = ndcX(x);
    const float x1 = ndcX(x + w);
    const float y0 = ndcY(y);
    const float y1 = ndcY(y + h);

    float* verts = reinterpret_cast<float*>(static_cast<uint8_t*>(uiQuadVBO_) + byteOffset);
    const float r = color.x;
    const float g = color.y;
    const float b = color.z;
    const float a = color.w;

    const float data[36] = {
        x0, y0, r, g, b, a,
        x1, y0, r, g, b, a,
        x0, y1, r, g, b, a,
        x0, y1, r, g, b, a,
        x1, y0, r, g, b, a,
        x1, y1, r, g, b, a,
    };
    std::memcpy(verts, data, sizeof(data));

    DCFlushRange(static_cast<uint8_t*>(uiQuadVBO_) + byteOffset, kUIQuadStride);
    GX2Invalidate(GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER,
                  static_cast<uint8_t*>(uiQuadVBO_) + byteOffset, kUIQuadStride);
    return byteOffset;
}

inline void GX2Renderer::beginDeferredUISubpass() {
    uiBatchKind_ = UIBatchKind::None;
    uiBatchTex_ = nullptr;
    uiBatchBilinear_ = false;
    uiBatchTint_ = {1.0f, 1.0f, 1.0f, 1.0f};
    uiBatchQuadCount_ = 0u;
    deferredUIBatches_.clear();
    uiPassStartSlot_ = uiQuadCursor_;
    uiPassUboStart_ = uniformBlockCursor_;
    uiPassEpochStart_ = uniformBlockEpoch_;
    uiDeferredActive_ = true;
    deferUniformFlush_ = true;
}

inline void GX2Renderer::flushUIBatch() {
    if (uiBatchKind_ == UIBatchKind::None || uiBatchQuadCount_ == 0 || !uiQuadReady_) {
        uiBatchKind_ = UIBatchKind::None;
        uiBatchQuadCount_ = 0;
        return;
    }
    const UIBatchKind kind = uiBatchKind_;
    const uint32_t quadCount = uiBatchQuadCount_;
    const uint32_t startByte = uiBatchStartByte_;
    uiBatchKind_ = UIBatchKind::None;
    uiBatchQuadCount_ = 0;

    if (uiDeferredActive_) {
        DeferredUIBatch b;
        b.kind = kind;
        b.tex = uiBatchTex_;
        b.bilinear = uiBatchBilinear_;
        b.startByte = startByte;
        b.quadCount = quadCount;
        b.screenWBits = gx2SwapF32(currentScreenW_);
        b.screenHBits = gx2SwapF32(currentScreenH_);
        b.tint = uiBatchTint_;
        if (kind == UIBatchKind::Textured && uiUsesUniformBlocks_) {
            const uint32_t words[8] = {
                b.screenWBits, b.screenHBits, gx2SwapF32(0.0f), gx2SwapF32(0.0f),
                gx2SwapF32(uiBatchTint_.x), gx2SwapF32(uiBatchTint_.y),
                gx2SwapF32(uiBatchTint_.z), gx2SwapF32(uiBatchTint_.w),
            };
            b.ubo = getOrUploadUIUniforms(words);
        }
        deferredUIBatches_.push_back(b);
        return;
    }

    if (kind == UIBatchKind::Textured) {
        const uint32_t usedBytes = quadCount * 4u * 4u * sizeof(float); // 64 bytes per quad
        const uint32_t flushBytes = (usedBytes + kUIQuadStride - 1u) & ~(kUIQuadStride - 1u);
        uint8_t* ptr = static_cast<uint8_t*>(uiQuadVBO_) + startByte;
        DCFlushRange(ptr, flushBytes);
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, ptr, flushBytes);

        bindUIProgram();
        if (uiUsesUniformBlocks_) {
            const uint32_t block[8] = {
                gx2SwapF32(currentScreenW_), gx2SwapF32(currentScreenH_), gx2SwapF32(0.0f), gx2SwapF32(0.0f),
                gx2SwapF32(uiBatchTint_.x), gx2SwapF32(uiBatchTint_.y), gx2SwapF32(uiBatchTint_.z), gx2SwapF32(uiBatchTint_.w),
            };
            bindCachedUIUniforms(block);
        } else {
            const float ss[4] = { currentScreenW_, currentScreenH_, 0.0f, 0.0f };
            GX2SetVertexUniformReg(uiUnif_ScreenSize_offset, 4, reinterpret_cast<const uint32_t*>(ss));
            const float mod[4] = {uiBatchTint_.x, uiBatchTint_.y, uiBatchTint_.z, uiBatchTint_.w};
            GX2SetVertexUniformReg(uiUnif_Modulate_offset, 4, reinterpret_cast<const uint32_t*>(mod));
        }
        const GX2Sampler* samp = uiBatchBilinear_ ? &textureCache.defaultSampler : &textureCache.uiSampler;
        if (uiBatchTex_ && uiBatchTex_->valid &&
            (!uiTextureBound_ || boundUITexture_ != uiBatchTex_ || uiSamplerBilinear_ != uiBatchBilinear_)) {
            GX2SetPixelTexture(&uiBatchTex_->texture, uiUnif_Texture_loc);
            GX2SetPixelSampler(samp, uiUnif_Texture_loc);
            boundUITexture_ = uiBatchTex_;
            uiTextureBound_ = true;
            uiSamplerBilinear_ = uiBatchBilinear_;
        }
        GX2SetAttribBuffer(0, flushBytes, 4 * sizeof(float), ptr);
        GX2DrawIndexedEx(GX2_PRIMITIVE_MODE_TRIANGLES, quadCount * 6u, GX2_INDEX_TYPE_U16,
                         uiQuadIBO_, 0, 1);
        ++uiDrawCallCount_;
    } else if (kind == UIBatchKind::Solid) {
        const uint32_t usedBytes = quadCount * 36u * sizeof(float); // 144 bytes per solid quad
        const uint32_t flushBytes = (usedBytes + kUIQuadStride - 1u) & ~(kUIQuadStride - 1u);
        uint8_t* ptr = static_cast<uint8_t*>(uiQuadVBO_) + startByte;
        DCFlushRange(ptr, flushBytes);
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, ptr, flushBytes);

        bindUISolidProgram();
        GX2SetAttribBuffer(0, flushBytes, 6 * sizeof(float), ptr);
        GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES, quadCount * 6u, 0, 1);
        ++uiDrawCallCount_;
    }
}

inline void GX2Renderer::flushUIPass() {
    flushUIBatch();
    if (!uiDeferredActive_) return;
    if (deferredUIBatches_.empty()) {
        deferUniformFlush_ = false;
        uiDeferredActive_ = false;
        return;
    }

    if (uiQuadCursor_ > uiPassStartSlot_ && uiQuadReady_) {
        uint8_t* vboStart = static_cast<uint8_t*>(uiQuadVBO_) +
            (resourceFrameSlot_ * kUIMaxQuads + uiPassStartSlot_) * kUIQuadStride;
        const uint32_t vboBytes = (uiQuadCursor_ - uiPassStartSlot_) * kUIQuadStride;
        DCFlushRange(vboStart, vboBytes);
        GX2Invalidate(GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER, vboStart, vboBytes);
    }

    const bool uboWrapped = (uniformBlockEpoch_ != uiPassEpochStart_);
    deferUniformFlush_ = false;
    flushUniformBlockRange(uboWrapped ? 0u : uiPassUboStart_);

    for (const DeferredUIBatch& b : deferredUIBatches_) {
        if (b.kind == UIBatchKind::Textured) {
            const uint32_t usedBytes = b.quadCount * 4u * 4u * sizeof(float);
            const uint32_t flushBytes = (usedBytes + kUIQuadStride - 1u) & ~(kUIQuadStride - 1u);
            uint8_t* ptr = static_cast<uint8_t*>(uiQuadVBO_) + b.startByte;

            bindUIProgram();
            if (uiUsesUniformBlocks_) {
                if (!uboWrapped && b.ubo) {
                    if (boundUIBlock_ != b.ubo) {
                        GX2SetVertexUniformBlock(0, kUniformBlockSlotBytes, b.ubo);
                        boundUIBlock_ = b.ubo;
                    }
                } else {
                    const uint32_t words[8] = {
                        b.screenWBits, b.screenHBits, gx2SwapF32(0.0f), gx2SwapF32(0.0f),
                        gx2SwapF32(b.tint.x), gx2SwapF32(b.tint.y), gx2SwapF32(b.tint.z), gx2SwapF32(b.tint.w),
                    };
                    bindCachedUIUniforms(words);
                }
            } else {
                const float mod[4] = {b.tint.x, b.tint.y, b.tint.z, b.tint.w};
                const uint32_t ssBits[4] = {b.screenWBits, b.screenHBits, 0u, 0u};
                GX2SetVertexUniformReg(uiUnif_ScreenSize_offset, 4, ssBits);
                GX2SetVertexUniformReg(uiUnif_Modulate_offset, 4, reinterpret_cast<const uint32_t*>(mod));
            }
            const GX2Sampler* samp = b.bilinear ? &textureCache.defaultSampler : &textureCache.uiSampler;
            if (b.tex && b.tex->valid &&
                (!uiTextureBound_ || boundUITexture_ != b.tex || uiSamplerBilinear_ != b.bilinear)) {
                GX2SetPixelTexture(&b.tex->texture, uiUnif_Texture_loc);
                GX2SetPixelSampler(samp, uiUnif_Texture_loc);
                boundUITexture_ = b.tex;
                uiTextureBound_ = true;
                uiSamplerBilinear_ = b.bilinear;
            }
            GX2SetAttribBuffer(0, flushBytes, 4u * sizeof(float), ptr);
            GX2DrawIndexedEx(GX2_PRIMITIVE_MODE_TRIANGLES, b.quadCount * 6u, GX2_INDEX_TYPE_U16,
                             uiQuadIBO_, 0, 1);
            ++uiDrawCallCount_;
        } else if (b.kind == UIBatchKind::Solid) {
            const uint32_t usedBytes = b.quadCount * 36u * sizeof(float);
            const uint32_t flushBytes = (usedBytes + kUIQuadStride - 1u) & ~(kUIQuadStride - 1u);
            uint8_t* ptr = static_cast<uint8_t*>(uiQuadVBO_) + b.startByte;

            bindUISolidProgram();
            GX2SetAttribBuffer(0, flushBytes, 6u * sizeof(float), ptr);
            GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES, b.quadCount * 6u, 0, 1);
            ++uiDrawCallCount_;
        }
    }

    deferredUIBatches_.clear();
    uiDeferredActive_ = false;
}

inline void GX2Renderer::drawUIFilledRect(float x, float y, float w, float h,
                                           const Vec4& color) {
    if (!uiQuadReady_ || w <= 0.0f || h <= 0.0f || color.w <= 0.0f) return;
    if (x + w <= 0.0f || y + h <= 0.0f || x >= currentScreenW_ || y >= currentScreenH_) return;

    if (uiSolidShaderLoaded_) {
        // Pack consecutive solid quads (144 bytes each) into one VBO slice + one GX2DrawEx.
        static constexpr uint32_t kSolidQuadBytes = 36u * sizeof(float);
        if (uiBatchKind_ != UIBatchKind::Solid || uiBatchQuadCount_ >= kUIMaxBatchQuads) {
            flushUIBatch();
        }
        const uint32_t nextUsedBytes = (uiBatchQuadCount_ + 1u) * kSolidQuadBytes;
        const uint32_t slotsNeeded = (nextUsedBytes + kUIQuadStride - 1u) / kUIQuadStride;
        const uint32_t batchStartSlot = (uiBatchKind_ == UIBatchKind::Solid)
            ? ((uiBatchStartByte_ / kUIQuadStride) - resourceFrameSlot_ * kUIMaxQuads)
            : uiQuadCursor_;
        if (batchStartSlot + slotsNeeded > kUIMaxQuads) {
            if (uiDeferredActive_) {
                flushUIPass();
                GX2DrawDone();
                uiQuadCursor_ = 0;
                beginDeferredUISubpass();
            } else {
                flushUIBatch();
                GX2DrawDone();
                uiQuadCursor_ = 0;
            }
        }
        if (uiBatchKind_ != UIBatchKind::Solid) {
            uiBatchKind_ = UIBatchKind::Solid;
            uiBatchStartByte_ = (resourceFrameSlot_ * kUIMaxQuads + uiQuadCursor_) * kUIQuadStride;
            uiBatchQuadCount_ = 0;
        }
        const uint32_t batchBaseSlot = (uiBatchStartByte_ / kUIQuadStride) - resourceFrameSlot_ * kUIMaxQuads;
        const uint32_t newEndSlot = batchBaseSlot + slotsNeeded;
        if (newEndSlot > uiQuadCursor_) uiQuadCursor_ = newEndSlot;

        const float x0 = (x / currentScreenW_) * 2.0f - 1.0f;
        const float x1 = ((x + w) / currentScreenW_) * 2.0f - 1.0f;
        const float y0 = -((y / currentScreenH_) * 2.0f - 1.0f);
        const float y1 = -(((y + h) / currentScreenH_) * 2.0f - 1.0f);
        const float data[36] = {
            x0, y0, color.x, color.y, color.z, color.w,
            x1, y0, color.x, color.y, color.z, color.w,
            x0, y1, color.x, color.y, color.z, color.w,
            x0, y1, color.x, color.y, color.z, color.w,
            x1, y0, color.x, color.y, color.z, color.w,
            x1, y1, color.x, color.y, color.z, color.w,
        };
        uint8_t* dst = static_cast<uint8_t*>(uiQuadVBO_) + uiBatchStartByte_ + uiBatchQuadCount_ * kSolidQuadBytes;
        std::memcpy(dst, data, kSolidQuadBytes);
        ++uiBatchQuadCount_;
        return;
    }

    drawUITexturedRect(x, y, w, h, 0.0f, 0.0f, 1.0f, 1.0f, whiteTexture_, color, 0.0, false);
}

inline void GX2Renderer::drawUITexturedRect(float x, float y, float w, float h,
                                             float u0, float v0, float u1, float v1,
                                             GX2TextureEntry* texEntry,
                                             const Vec4& tint,
                                             double angleRad,
                                             bool bilinear) {
    if (w <= 0.0f || h <= 0.0f || tint.w <= 0.0f) return;
    if (angleRad == 0.0) {
        if (x + w <= 0.0f || y + h <= 0.0f || x >= currentScreenW_ || y >= currentScreenH_) return;
    } else {
        const float halfDiag = 0.5f * std::sqrt(w * w + h * h);
        const float cx = x + w * 0.5f;
        const float cy = y + h * 0.5f;
        if (cx + halfDiag <= 0.0f || cy + halfDiag <= 0.0f ||
            cx - halfDiag >= currentScreenW_ || cy - halfDiag >= currentScreenH_) return;
    }
    if (!uiQuadReady_ || !texEntry || !texEntry->valid) {
        drawUIFilledRect(x, y, w, h, tint);
        return;
    }

    // Batch consecutive textured quads (64 bytes = 4 verts x 4 floats each) that share
    // texture, sampler mode, and tint color into ONE GX2Invalidate + ONE GX2DrawIndexedEx.
    static constexpr uint32_t kTexQuadBytes = 16u * sizeof(float);
    const bool sameState = (uiBatchKind_ == UIBatchKind::Textured)
        && (uiBatchTex_ == texEntry)
        && (uiBatchBilinear_ == bilinear)
        && (uiBatchTint_.x == tint.x && uiBatchTint_.y == tint.y
            && uiBatchTint_.z == tint.z && uiBatchTint_.w == tint.w)
        && (uiBatchQuadCount_ < kUIMaxBatchQuads);
    if (!sameState) {
        flushUIBatch();
    }

    const uint32_t nextUsedBytes = (uiBatchQuadCount_ + 1u) * kTexQuadBytes;
    const uint32_t slotsNeeded = (nextUsedBytes + kUIQuadStride - 1u) / kUIQuadStride;
    const uint32_t batchStartSlot = (uiBatchKind_ == UIBatchKind::Textured)
        ? ((uiBatchStartByte_ / kUIQuadStride) - resourceFrameSlot_ * kUIMaxQuads)
        : uiQuadCursor_;
    if (batchStartSlot + slotsNeeded > kUIMaxQuads) {
        if (uiDeferredActive_) {
            flushUIPass();
            GX2DrawDone();
            uiQuadCursor_ = 0;
            beginDeferredUISubpass();
        } else {
            flushUIBatch();
            GX2DrawDone();
            uiQuadCursor_ = 0;
        }
    }
    if (uiBatchKind_ != UIBatchKind::Textured) {
        uiBatchKind_ = UIBatchKind::Textured;
        uiBatchTex_ = texEntry;
        uiBatchBilinear_ = bilinear;
        uiBatchTint_ = tint;
        uiBatchStartByte_ = (resourceFrameSlot_ * kUIMaxQuads + uiQuadCursor_) * kUIQuadStride;
        uiBatchQuadCount_ = 0;
    }
    const uint32_t batchBaseSlot = (uiBatchStartByte_ / kUIQuadStride) - resourceFrameSlot_ * kUIMaxQuads;
    const uint32_t newEndSlot = batchBaseSlot + slotsNeeded;
    if (newEndSlot > uiQuadCursor_) uiQuadCursor_ = newEndSlot;

    float tlx = x,     tly = y;
    float trx = x + w, try_ = y;
    float blx = x,     bly = y + h;
    float brx = x + w, bry = y + h;
    const float ang = static_cast<float>(angleRad);
    if (ang != 0.0f) {
        const float cx = x + w * 0.5f;
        const float cy = y + h * 0.5f;
        const float cs = std::cos(ang);
        const float sn = std::sin(ang);
        const auto rot = [&](float& px, float& py) {
            const float dx = px - cx;
            const float dy = py - cy;
            px = cx + dx * cs - dy * sn;
            py = cy + dx * sn + dy * cs;
        };
        rot(tlx, tly); rot(trx, try_); rot(blx, bly); rot(brx, bry);
    }

    float* verts = reinterpret_cast<float*>(
        static_cast<uint8_t*>(uiQuadVBO_) + uiBatchStartByte_ + uiBatchQuadCount_ * kTexQuadBytes);
    verts[0]  = tlx; verts[1]  = tly;  verts[2]  = u0; verts[3]  = v0;
    verts[4]  = trx; verts[5]  = try_; verts[6]  = u1; verts[7]  = v0;
    verts[8]  = blx; verts[9]  = bly;  verts[10] = u0; verts[11] = v1;
    verts[12] = brx; verts[13] = bry;  verts[14] = u1; verts[15] = v1;
    ++uiBatchQuadCount_;
}

#if OPENBR_GX2_DIAG
// ── Bring-up diagnostic reference triangle ──────────────────────────────────────

inline bool GX2Renderer::buildDiagnosticTriangle(int slot, float ndcShiftX) {
    if (slot < 0 || slot >= kDiagTriSlots) {
        return false;
    }
    if (diagTriReady_[slot]) {
        return true;
    }
    // Interleaved x,y,r,g,b,a per vertex (stride 24) matching the solid UI shader
    // attribute layout: aPosition vec2 @0, aColor vec4 @8. NDC coordinates, so no
    // uniform block and no projection are involved.
    const float kTri[18] = {
        ndcShiftX - 0.30f, -0.55f,  1.00f, 0.25f, 0.25f, 1.0f,
        ndcShiftX + 0.00f,  0.60f,  0.25f, 1.00f, 0.35f, 1.0f,
        ndcShiftX + 0.30f, -0.55f,  0.30f, 0.45f, 1.00f, 1.0f,
    };

    GX2RBuffer& buf = diagTriBuffer_[slot];
    std::memset(&buf, 0, sizeof(buf));
    buf.flags = GX2R_RESOURCE_BIND_VERTEX_BUFFER |
                GX2R_RESOURCE_USAGE_CPU_READ |
                GX2R_RESOURCE_USAGE_CPU_WRITE |
                GX2R_RESOURCE_USAGE_GPU_READ;
    buf.elemSize = 6u * sizeof(float);
    buf.elemCount = 3u;
    if (!GX2RCreateBuffer(&buf)) {
        WHBLogPrintf("GX2Renderer: diag triangle[%d] GX2RCreateBuffer failed", slot);
        std::memset(&buf, 0, sizeof(buf));
        return false;
    }

    void* dst = GX2RLockBufferEx(&buf, GX2R_RESOURCE_BIND_NONE);
    if (!dst) {
        GX2RDestroyBufferEx(&buf, GX2R_RESOURCE_BIND_NONE);
        std::memset(&buf, 0, sizeof(buf));
        WHBLogPrintf("GX2Renderer: diag triangle[%d] GX2RLockBufferEx failed", slot);
        return false;
    }
    std::memcpy(dst, kTri, sizeof(kTri));
    GX2RUnlockBufferEx(&buf, GX2R_RESOURCE_BIND_NONE);
    diagTriReady_[slot] = true;
    WHBLogPrintf("GX2Renderer: diag triangle[%d] GX2R buffer ready (elemSize=%u count=%u ptr=%p shiftX=%.2f)",
                 slot, buf.elemSize, buf.elemCount, buf.buffer, ndcShiftX);
    return true;
}

inline void GX2Renderer::destroyDiagnosticTriangle() {
    for (int slot = 0; slot < kDiagTriSlots; ++slot) {
        if (GX2RBufferExists(&diagTriBuffer_[slot])) {
            GX2RDestroyBufferEx(&diagTriBuffer_[slot], GX2R_RESOURCE_BIND_NONE);
        }
        std::memset(&diagTriBuffer_[slot], 0, sizeof(diagTriBuffer_[slot]));
        diagTriReady_[slot] = false;
    }
}

inline void GX2Renderer::drawDiagnosticTriangle(int slot, float ndcShiftX) {
    if (!uiSolidShaderLoaded_) {
        return;
    }
    if (!buildDiagnosticTriangle(slot, ndcShiftX)) {
        return;
    }
    bindUISolidProgram();
    GX2RSetAttributeBuffer(&diagTriBuffer_[slot], 0, diagTriBuffer_[slot].elemSize, 0);
    GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES, 3, 0, 1);
    ++uiDrawCallCount_;
}

inline GX2DepthBuffer* GX2Renderer::diagGetOwnDepth(bool drc) {
    const int idx = drc ? 1 : 0;
    if (diagOwnDepthReady_[idx]) {
        return &diagOwnDepth_[idx];
    }
    GX2ColorBuffer* cb = drc ? WHBGfxGetDRCColourBuffer() : WHBGfxGetTVColourBuffer();
    const uint32_t w = cb ? cb->surface.width  : (drc ? kDRCWidth  : kTVWidth);
    const uint32_t h = cb ? cb->surface.height : (drc ? kDRCHeight : kTVHeight);

    GX2DepthBuffer& d = diagOwnDepth_[idx];
    std::memset(&d, 0, sizeof(d));
    d.surface.use       = GX2_SURFACE_USE_DEPTH_BUFFER;
    d.surface.dim       = GX2_SURFACE_DIM_TEXTURE_2D;
    d.surface.width     = w;
    d.surface.height    = h;
    d.surface.depth     = 1;
    d.surface.mipLevels = 1;
    d.surface.format    = GX2_SURFACE_FORMAT_FLOAT_R32;
    d.surface.aa        = GX2_AA_MODE1X;
    d.surface.tileMode  = GX2_TILE_MODE_DEFAULT;
    d.viewNumSlices     = 1;
    d.depthClear        = 1.0f;
    GX2CalcSurfaceSizeAndAlignment(&d.surface);
    GX2InitDepthBufferRegs(&d);
    d.surface.image = memalign(d.surface.alignment, d.surface.imageSize);
    if (!d.surface.image) {
        WHBLogPrintf("GX2Renderer: own depth %s alloc failed (size=%u)",
                     drc ? "DRC" : "TV", d.surface.imageSize);
        std::memset(&d, 0, sizeof(d));
        return nullptr;
    }
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, d.surface.image, d.surface.imageSize);
    diagOwnDepthReady_[idx] = true;
    WHBLogPrintf("GX2Renderer: own depth %s ready %ux%u image=%p size=%u align=%u",
                 drc ? "DRC" : "TV", w, h, d.surface.image,
                 d.surface.imageSize, d.surface.alignment);
    return &d;
}

inline void GX2Renderer::destroyOwnDepthBuffers() {
    for (int i = 0; i < 2; ++i) {
        if (diagOwnDepthReady_[i] && diagOwnDepth_[i].surface.image) {
            free(diagOwnDepth_[i].surface.image);
        }
        std::memset(&diagOwnDepth_[i], 0, sizeof(diagOwnDepth_[i]));
        diagOwnDepthReady_[i] = false;
    }
}

inline void GX2Renderer::diagApplySceneState(uint32_t mask, bool drc) {
    GX2ColorBuffer* cb = drc ? WHBGfxGetDRCColourBuffer() : WHBGfxGetTVColourBuffer();
    // 0x200 = use our own MEM2 depth buffer instead of the WHBGfx one.
    GX2DepthBuffer* db = (mask & 0x200u) ? diagGetOwnDepth(drc)
                                         : (drc ? drcDepthBuffer_ : tvDepthBuffer_);
    const GX2ClearFlags depthClearFlags = (mask & 0x200u) ? GX2_CLEAR_FLAGS_DEPTH
                                                          : GX2_CLEAR_FLAGS_BOTH;

    if (mask & 0x001u) {
        if (cb) GX2SetColorBuffer(cb, GX2_RENDER_TARGET_0);
        if (db) GX2SetDepthBuffer(db);
    }
    if (mask & 0x002u) {
        const uint32_t wu = cb ? cb->surface.width  : (drc ? kDRCWidth  : kTVWidth);
        const uint32_t hu = cb ? cb->surface.height : (drc ? kDRCHeight : kTVHeight);
        GX2SetViewport(0.0f, 0.0f, static_cast<float>(wu), static_cast<float>(hu), 0.0f, 1.0f);
        GX2SetScissor(0, 0, wu, hu);
    }
    if ((mask & 0x004u) && db) {
        GX2ClearDepthStencilEx(db, 1.0f, 0, depthClearFlags);
    }
    if (mask & 0x008u) {
        // 0x400 = compare ALWAYS (passes regardless of buffer contents) instead
        // of LEQUAL. Isolates "depth comparison/clear" from "depth buffer binding
        // breaks colour writes".
        const GX2CompareFunction cmp = (mask & 0x400u) ? GX2_COMPARE_FUNC_ALWAYS
                                                       : GX2_COMPARE_FUNC_LEQUAL;
        GX2SetDepthOnlyControl(GX2_ENABLE, GX2_ENABLE, cmp);
    }
    if (mask & 0x010u) {
        GX2SetAlphaTest(GX2_DISABLE, GX2_COMPARE_FUNC_ALWAYS, 0.0f);
    }
    if (mask & 0x020u) {
        GX2SetTargetChannelMasks(GX2_CHANNEL_MASK_RGBA, GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA, GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA, GX2_CHANNEL_MASK_RGBA,
                                 GX2_CHANNEL_MASK_RGBA, GX2_CHANNEL_MASK_RGBA);
    }
    if (mask & 0x040u) {
        GX2SetColorControl(GX2_LOGIC_OP_COPY, GX2_ENABLE, GX2_DISABLE, GX2_ENABLE);
    }
    if (mask & 0x080u) {
        GX2SetBlendControl(GX2_RENDER_TARGET_0,
            GX2_BLEND_MODE_ONE, GX2_BLEND_MODE_ZERO, GX2_BLEND_COMBINE_MODE_ADD,
            GX2_DISABLE,
            GX2_BLEND_MODE_ONE, GX2_BLEND_MODE_ZERO, GX2_BLEND_COMBINE_MODE_ADD);
    }
    if (mask & 0x100u) {
        GX2SetCullOnlyControl(GX2_FRONT_FACE_CCW, GX2_DISABLE, GX2_DISABLE);
    }
    if (mask & 0x800u) {
        // Re-establish the render targets AFTER the clears. GX2ClearDepthStencilEx
        // (and GX2ClearColor) can leave the active colour/depth target detached on
        // real hardware, so a following draw renders nowhere. immaterial-wiiu-demo
        // re-sets its context state here for the same reason.
        if (cb) GX2SetColorBuffer(cb, GX2_RENDER_TARGET_0);
        if (db) GX2SetDepthBuffer(db);
        const uint32_t wu = cb ? cb->surface.width  : (drc ? kDRCWidth  : kTVWidth);
        const uint32_t hu = cb ? cb->surface.height : (drc ? kDRCHeight : kTVHeight);
        GX2SetViewport(0.0f, 0.0f, static_cast<float>(wu), static_cast<float>(hu), 0.0f, 1.0f);
        GX2SetScissor(0, 0, wu, hu);
    }
}

inline bool GX2Renderer::buildHelloExactTriangle() {
    if (helloShaderReady_ && helloBuffersReady_) {
        return true;
    }
    if (!cafeGLSLCompilerActive_) {
        return false;   // compiler not loaded (GFD fallback path); nothing to do
    }

    // Hello's exact shader source. Note aColor=location 0, aPosition=location 1,
    // both vec4, exactly as openbr_gx2_hello compiles them.
    static constexpr const char* kVS = R"(
#version 400 core

layout(location = 0) in vec4 aColor;
layout(location = 1) in vec4 aPosition;

out vec4 vColor;

void main()
{
    gl_Position = vec4(aPosition);
    vColor = aColor;
}
)";
    static constexpr const char* kPS = R"(
#version 400 core

in vec4 vColor;
out vec4 FragColor;

void main()
{
    FragColor = vColor;
}
)";

    if (!helloShaderReady_) {
        char errorLog[1024] = {};
        GX2VertexShader* vs = GLSL_CompileVertexShader(kVS, errorLog, sizeof(errorLog),
                                                       GLSL_COMPILER_FLAG_NONE);
        if (!vs) {
            WHBLogPrintf("GX2Renderer: hello-exact VS compile failed: %s", errorLog);
            return false;
        }
        std::memset(errorLog, 0, sizeof(errorLog));
        GX2PixelShader* ps = GLSL_CompilePixelShader(kPS, errorLog, sizeof(errorLog),
                                                     GLSL_COMPILER_FLAG_NONE);
        if (!ps) {
            WHBLogPrintf("GX2Renderer: hello-exact PS compile failed: %s", errorLog);
            GLSL_FreeVertexShader(vs);
            return false;
        }

        std::memset(&helloShader_, 0, sizeof(helloShader_));
        helloShader_.vertexShader = vs;
        helloShader_.pixelShader = ps;
        if (vs->program && vs->size) {
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, vs->program, vs->size);
        }
        if (ps->program && ps->size) {
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, ps->program, ps->size);
        }

        const bool posOk = WHBGfxInitShaderAttribute(
            &helloShader_, "aPosition", 0, 0, GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32);
        const bool colOk = WHBGfxInitShaderAttribute(
            &helloShader_, "aColor", 1, 0, GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32);
        if (!posOk || !colOk) {
            WHBLogPrintf("GX2Renderer: hello-exact attribs missing (pos=%d color=%d)",
                         posOk ? 1 : 0, colOk ? 1 : 0);
            GLSL_FreeVertexShader(vs);
            GLSL_FreePixelShader(ps);
            std::memset(&helloShader_, 0, sizeof(helloShader_));
            return false;
        }
        WHBGfxInitFetchShader(&helloShader_);
        if (helloShader_.fetchShader.program && helloShader_.fetchShader.size) {
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER,
                          helloShader_.fetchShader.program,
                          helloShader_.fetchShader.size);
        }
        helloShaderReady_ = true;
        WHBLogPrintf("GX2Renderer: hello-exact shader ready VS=%u PS=%u vsMode=%u",
                     vs->size, ps->size, static_cast<unsigned>(vs->mode));
    }

    if (!helloBuffersReady_) {
        // Top-centre triangle, separate from the left/right solid ones.
        const float positions[12] = {
            -0.22f,  0.95f, 0.0f, 1.0f,
             0.00f,  0.55f, 0.0f, 1.0f,
             0.22f,  0.95f, 0.0f, 1.0f,
        };
        const float colors[12] = {
            1.0f, 0.85f, 0.10f, 1.0f,
            0.10f, 0.90f, 1.00f, 1.0f,
            1.00f, 0.20f, 0.85f, 1.0f,
        };

        auto makeBuf = [](GX2RBuffer& buf, const float* src) -> bool {
            std::memset(&buf, 0, sizeof(buf));
            buf.flags = GX2R_RESOURCE_BIND_VERTEX_BUFFER |
                        GX2R_RESOURCE_USAGE_CPU_READ |
                        GX2R_RESOURCE_USAGE_CPU_WRITE |
                        GX2R_RESOURCE_USAGE_GPU_READ;
            buf.elemSize = 4u * sizeof(float);
            buf.elemCount = 3u;
            if (!GX2RCreateBuffer(&buf)) {
                return false;
            }
            void* dst = GX2RLockBufferEx(&buf, GX2R_RESOURCE_BIND_NONE);
            if (!dst) {
                GX2RDestroyBufferEx(&buf, GX2R_RESOURCE_BIND_NONE);
                std::memset(&buf, 0, sizeof(buf));
                return false;
            }
            std::memcpy(dst, src, 12u * sizeof(float));
            GX2RUnlockBufferEx(&buf, GX2R_RESOURCE_BIND_NONE);
            return true;
        };

        if (!makeBuf(helloPosBuffer_, positions) || !makeBuf(helloColBuffer_, colors)) {
            WHBLogPrintf("GX2Renderer: hello-exact buffer create failed");
            return false;
        }
        helloBuffersReady_ = true;
        WHBLogPrintf("GX2Renderer: hello-exact buffers ready pos=%p col=%p",
                     helloPosBuffer_.buffer, helloColBuffer_.buffer);
    }
    return true;
}

inline void GX2Renderer::destroyHelloExactTriangle() {
    if (GX2RBufferExists(&helloPosBuffer_)) {
        GX2RDestroyBufferEx(&helloPosBuffer_, GX2R_RESOURCE_BIND_NONE);
    }
    if (GX2RBufferExists(&helloColBuffer_)) {
        GX2RDestroyBufferEx(&helloColBuffer_, GX2R_RESOURCE_BIND_NONE);
    }
    std::memset(&helloPosBuffer_, 0, sizeof(helloPosBuffer_));
    std::memset(&helloColBuffer_, 0, sizeof(helloColBuffer_));
    helloBuffersReady_ = false;
    if (helloShaderReady_) {
        // helloShader_ programs are owned by the CafeGLSL compiler; free via GLSL_*.
        if (helloShader_.fetchShaderProgram) {
            free(helloShader_.fetchShaderProgram);
            helloShader_.fetchShaderProgram = nullptr;
        }
        if (helloShader_.vertexShader) {
            GLSL_FreeVertexShader(helloShader_.vertexShader);
        }
        if (helloShader_.pixelShader) {
            GLSL_FreePixelShader(helloShader_.pixelShader);
        }
        std::memset(&helloShader_, 0, sizeof(helloShader_));
        helloShaderReady_ = false;
    }
}

inline void GX2Renderer::drawHelloExactTriangle() {
    if (!buildHelloExactTriangle()) {
        return;
    }
    // Exactly hello's drawTriangle, minus the clear (the pass already cleared).
    // Deliberately NO GX2SetShaderMode — hello does not call it.
    GX2SetFetchShader(&helloShader_.fetchShader);
    GX2SetVertexShader(helloShader_.vertexShader);
    GX2SetPixelShader(helloShader_.pixelShader);
    GX2RSetAttributeBuffer(&helloPosBuffer_, 0, helloPosBuffer_.elemSize, 0);
    GX2RSetAttributeBuffer(&helloColBuffer_, 1, helloColBuffer_.elemSize, 0);
    GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES, 3, 0, 1);
    ++uiDrawCallCount_;
    // The solid/mesh program-bound flags are now stale; force a rebind next use.
    boundMeshVariant_ = MeshShaderVariant::None;
    boundSkinBlock_ = nullptr;
    uiProgramBound_ = false;
    uiSolidProgramBound_ = false;
}
#endif // OPENBR_GX2_DIAG

// ── GPU buffer cache ──────────────────────────────────────────────────────────

inline MeshGPUBuffer* GX2Renderer::getOrCreateGPUBuffer(const Mesh* mesh) {
    if (!mesh) return nullptr;

    auto it = gpuBufCache_.find(mesh);
    if (it != gpuBufCache_.end()) return it->second.get();

    if (mesh->vertices.empty() || mesh->indices.empty()) return nullptr;

    auto buf = std::make_unique<MeshGPUBuffer>();
    buf->upload(
        mesh->vertices.data(),
        static_cast<uint32_t>(mesh->vertices.size() * sizeof(Vertex)),
        static_cast<uint32_t>(sizeof(Vertex)),
        mesh->indices.data(),
        static_cast<uint32_t>(mesh->indices.size() * sizeof(uint16_t)),
        static_cast<uint32_t>(mesh->indices.size()));

    MeshGPUBuffer* ptr = buf.get();
    gpuBufCache_[mesh] = std::move(buf);
    return ptr;
}

inline MeshGPUBuffer* GX2Renderer::getOrCreateSkinnedGPUBuffer(const Mesh* mesh, const content::SkinData* skin) {
    if (!mesh || !skin || mesh->vertices.empty() || mesh->indices.empty()) return nullptr;
    if (skin->influences != 4u || skin->vertices.size() != mesh->vertices.size()) return nullptr;

    const auto key = std::make_pair(mesh, skin);
    auto it = skinnedGpuBufCache_.find(key);
    if (it != skinnedGpuBufCache_.end()) return it->second.get();

    std::vector<SkinnedVertex> verts(mesh->vertices.size());
    for (size_t i = 0; i < verts.size(); ++i) {
        const auto& sv = skin->vertices[i];
        const auto& mv = mesh->vertices[i];
        SkinnedVertex& out = verts[i];
        out.pos    = sv.position;
        out.uv     = sv.uv;
        out.normal = sv.normal;
        std::memcpy(out.color, mv.color, 4);
        for (int k = 0; k < 4; ++k) {
            const float w = sv.weights[k];
            out.weights[k] = w;
            out.joints[k]  = (w > 0.0f && sv.bones[k] < kMaxGpuSkinBones)
                ? static_cast<float>(sv.bones[k])
                : 0.0f;
        }
    }

    auto buf = std::make_unique<MeshGPUBuffer>();
    buf->upload(
        verts.data(),
        static_cast<uint32_t>(verts.size() * sizeof(SkinnedVertex)),
        static_cast<uint32_t>(sizeof(SkinnedVertex)),
        mesh->indices.data(),
        static_cast<uint32_t>(mesh->indices.size() * sizeof(uint16_t)),
        static_cast<uint32_t>(mesh->indices.size()));

    MeshGPUBuffer* ptr = buf.get();
    skinnedGpuBufCache_[key] = std::move(buf);
    return ptr;
}

inline void GX2Renderer::releaseAllGPUBuffers() {
    skyCacheValid_[0] = false;
    skyCacheValid_[1] = false;
    gpuBufCache_.clear();
    skinnedGpuBufCache_.clear();
}
