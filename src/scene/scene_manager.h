#pragma once
#include "core/localization.h"
// ─── SceneManager ─────────────────────────────────────────────────────────────
// Runtime scene graph host: owns the current scene tree, drives the per-frame
// update loop, and issues GX2 draw calls through GX2Renderer.
//
// Rendering strategy
// ──────────────────
//  Old path: SDL_RenderGeometry with CPU painter sort → ~11 FPS on menu.
//  New path:
//   1. Collect all visible MeshNode pointers into renderList_.
//   2. Compute MVP per node (global transform is cached with dirty flags).
//   3. Separate into opaqueList_ and alphaList_.
//   4. Render opaques front-to-back (GPU early-Z optimisation).
//   5. Render alpha meshes back-to-front (correct blending).
//   6. Hardware Z-test handles all depth ordering — no CPU sort of triangles.
//
// Dirty-transform cache
// ─────────────────────
//  Each Node carries a globalDirty flag.  getGlobalTransform() uses the cached
//  Mat4 unless globalDirty == true (set whenever the node's local transform is
//  written, and propagated to all children).  Static scene nodes never recompute
//  their global matrix after the first frame — a major CPU saving with 862 mesh
//  instances in main.layout.
//
// UI rendering
// ────────────
//  After the 3D scene pass, renderUi() iterates scene UI nodes and issues
//  GX2Renderer::drawUIFilledRect / drawUITexturedRect calls.  Depth is disabled
//  for this pass.

#include <string>
#include <vector>
#include <deque>
#include <cstddef>
#include <memory>
#include <algorithm>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <map>
#include <tuple>
#include "node.h"
#include "special_nodes.h"
#include "static_batch_members.h"
#include "visible_bounds.h"
#include "../gfx/gx2_renderer.h"
#include "../ui/ui_renderer.h"
#include "../ui/ui_layout.h"

// ─── DrawEntry — intermediate sort record ────────────────────────────────────
struct DrawEntry {
    MeshNode*        node     = nullptr;
    MeshGPUBuffer*   gpuBuf   = nullptr;
    Mat4             model;
    Vec4             modulate;
    GX2TextureEntry* texEntry = nullptr;
    Vec3 lightCenter{};
    float lightRadius=0;
    float            depth    = 0.0f; // view-space -Z for sorting
    bool             hasAlpha = false;
    bool             additiveBlend = false;
    bool             emissiveUnshaded = false;
    bool             flippedWinding = false;
};

struct StaticOpaqueBatch {
    StaticBatchMembers members;
    std::unique_ptr<MeshGPUBuffer> gpuBuf;
    GX2TextureEntry*               texEntry   = nullptr;
    uint32_t                       layerMask  = 0u;
    uint8_t                        cullMode   = 2u;
    int textureFilter=3;
    bool                           unshaded   = false;
    float                          visibilityRangeEnd = 0.0f;
    Vec3                           worldCenter = {0.0f, 0.0f, 0.0f};
    float radius = 0;
    float                          depth      = 0.0f;
};

// ─── SceneManager ─────────────────────────────────────────────────────────────
class SceneManager {
public:
    std::array<double,5> renderCpuMS{}; // refresh, batch, collect, draw, Label3D
    bool scriptTextEnabled = false;
    std::unique_ptr<Node> currentScene;
    std::string           pendingScene;

    explicit SceneManager(GX2Renderer* gfx) : gfx_(gfx) {}
    ~SceneManager() = default;

    void changeScene(const std::string& sceneName) { pendingScene = sceneName; }

    // ── Main loop interface ───────────────────────────────────────────────────
    void update(float dt);

    // ── Render TV frame (3D scene + UI overlay) ───────────────────────────────
    // Call order:
    //   gfx->beginFrame()
    //   gfx->beginSceneTV()
    //   sceneManager.renderTV(view, proj)
    //   gfx->endSceneTV()
    //   gfx->beginUITV()
    //   sceneManager.renderUiTV()
    //   gfx->endUITV()
    //   gfx->endFrame()
    void renderTV(const Mat4& view, const Mat4& proj, float fov=-1.0f, float nearClip=0.0f, float farClip=0.0f);
    std::function<void(const Mat4&,const Mat4&)> drawSkyBackground;
    void renderUiTV();

    // ── Render DRC frame (optional — same scene, different projection) ────────
    void renderDRC(const Mat4& view, const Mat4& proj);
    void renderDRCIndependent(const Mat4& view, const Mat4& proj,
                              float fov, float nearClip, float farClip, uint32_t cullMask);
    void renderLabels3D(Node* node, const Mat4& viewProj);
    void prepareParticleLighting(Node* emitter) { if (emitter) uploadObjectLights(emitter->globalPosition(),0xffffffffu); }
    // CPU per-particle lighting matching kRuntimeMeshPixelShader 1:1 (ambient + all
    // reaching omni/directional lights + ACES tonemap + sRGB). Allows shaded particles
    // (smoke, blood) to render via the 80-byte mesh-unshaded PS instead of the 3.4KB
    // 8-light PS, eliminating 50-100ms GPU fillrate collapses on overlapping quads.
    Vec3 evaluatePointLighting(const Vec3& worldPos, const Vec3& normal,
                               const Vec3& albedoSrgb, uint32_t mask = 0xFFFFFFFFu) const {
        if (!lightingEnabled_) return albedoSrgb;
        const Vec3 lin = {
            srgbToLinearChannel(albedoSrgb.x),
            srgbToLinearChannel(albedoSrgb.y),
            srgbToLinearChannel(albedoSrgb.z),
        };
        const float nLen2 = normal.x * normal.x + normal.y * normal.y + normal.z * normal.z;
        const float invN = (nLen2 > 1e-12f) ? (1.0f / std::sqrt(nLen2)) : 1.0f;
        const Vec3 N = {normal.x * invN, normal.y * invN, normal.z * invN};
        float diffR = lightAmbient_[0];
        float diffG = lightAmbient_[1];
        float diffB = lightAmbient_[2];
        static constexpr float kInvPi = 0.318309886f;
        for (const auto& L : sceneLights_) {
            if (!(L.cullMask & mask)) continue;
            float term = 0.0f;
            if (L.invRange < 0.0f) {
                term = std::max(0.0f, N.x * L.position[0] + N.y * L.position[1] + N.z * L.position[2]);
            } else {
                const float dx = L.position[0] - worldPos.x;
                const float dy = L.position[1] - worldPos.y;
                const float dz = L.position[2] - worldPos.z;
                const float distSq = dx * dx + dy * dy + dz * dz;
                const float invR = (L.invRange > 0.0f) ? L.invRange : 0.0001f;
                const float x2 = distSq * (invR * invR);
                if (x2 >= 1.0f) continue;
                const float ndl = N.x * dx + N.y * dy + N.z * dz;
                if (ndl <= 0.0f) continue;
                const float w = 1.0f - x2 * x2;
                const float safeD2 = std::max(distSq, 1e-8f);
                const float falloff = (L.attenuation == 1.0f) ? (1.0f / safeD2)
                                    : (L.attenuation == 2.0f) ? (1.0f / (safeD2 * std::sqrt(safeD2)))
                                    : std::pow(safeD2, -0.5f * (L.attenuation + 1.0f));
                term = ndl * w * w * falloff;
            }
            if (term > 0.0f) {
                const float s = kInvPi * term;
                diffR += L.color[0] * s;
                diffG += L.color[1] * s;
                diffB += L.color[2] * s;
            }
        }
        const Vec3 lit = {
            std::max(0.0f, lin.x * diffR) * lightExposure_,
            std::max(0.0f, lin.y * diffG) * lightExposure_,
            std::max(0.0f, lin.z * diffB) * lightExposure_,
        };
        const Vec3 mapped = acesTonemapCpu(lit);
        return {
            linearToSrgbChannel(mapped.x),
            linearToSrgbChannel(mapped.y),
            linearToSrgbChannel(mapped.z),
        };
    }
    void renderUiDRC();
    void captureStaticSceneState();
    void prepareStaticBatches() { rebuildStaticOpaqueBatches(); }
    // Call when new textures have been promoted so static batches are rebuilt
    // to replace placeholder (white) draws with the actual textured geometry.
    void markStaticBatchesDirty() { staticOpaqueBatchesDirty_ = true; }

    // Bridge for translated GDScript: `get_node(path)` → resolve in the current
    // scene (the transpiler emits g_scene->getNode(...) for node lookups).
    Node* getNode(const std::string& path) {
        return currentScene ? currentScene->getNode(path) : nullptr;
    }

    // Call this before directly replacing currentScene (i.e. when NOT using
    // the pendingScene path).  Frees all per-mesh GPU buffers from the cache
    // and resets static-batch state so the new scene starts clean.
    void releaseGPUResourcesForSceneSwitch() {
        if (gfx_) gfx_->releaseAllGPUBuffers();
        ++skinStateEpoch_;
        if (skinStateEpoch_ == 0u) skinStateEpoch_ = 1u;
        for (auto& pool : skinStatePool_) pool.clear();
        for (auto& retired : retiredStaticBatches_) retired.clear();
        neutralMeshes_.clear();
        staticOpaqueBatches_.clear();
        staticBatchSceneRoot_ = nullptr;
        staticOpaqueBatchesDirty_ = true;
        staticBatchGeneration_ = 0;
        clearFlatNodeCache();
    }
    void synchronizeAllProperties() {
        ensureFlatNodeCache();
        const size_t nCount = flatPropertyNodes_.size();
        Node* const* nodes = flatPropertyNodes_.data();
        for (size_t i = 0; i < nCount; ++i) {
            if (i + 6u < nCount) {
                const char* p = reinterpret_cast<const char*>(&nodes[i + 6u]->position);
                __builtin_prefetch(p, 0, 1);
                __builtin_prefetch(p + 32, 0, 1);
                __builtin_prefetch(p + 64, 0, 1);
                __builtin_prefetch(p + 96, 0, 1);
                __builtin_prefetch(p + 128, 0, 1);
            }
            nodes[i]->synchronizeProperties();
        }
    }

    // Set/get active camera
    CameraNode* activeCamera = nullptr;

    // ── Legacy UIRenderer bridge (font atlas rendering) ───────────────────────
    UIRenderer* uiRenderer = nullptr;

    // ── Dynamic lighting (Phase D) ────────────────────────────────────────────
    // The full world-space omni light set (energies already include any GL tweaks).
    // Each frame the nearest kMaxSceneLights are culled and uploaded to the renderer.
    void setLightData(const std::vector<GX2Renderer::SceneLight>& lights,
                      float ambientR, float ambientG, float ambientB,
                      float exposure, bool enabled, bool perObject = false) {
        sceneLights_ = lights;
        sceneLightBrightness_.resize(sceneLights_.size());
        for (size_t i = 0; i < sceneLights_.size(); ++i) {
            const auto& l = sceneLights_[i];
            sceneLightBrightness_[i] = std::abs(l.color[0]) + std::abs(l.color[1]) + std::abs(l.color[2]);
        }
        lightAmbient_[0] = ambientR; lightAmbient_[1] = ambientG; lightAmbient_[2] = ambientB;
        lightExposure_ = exposure;
        lightingEnabled_ = enabled;
        perObjectLighting_ = perObject;
        resetLightCache();
    }
    void setLightingEnabled(bool on) { lightingEnabled_ = on; }
    void setLightExposure(float e)   { lightExposure_ = e; }

private:
    GX2Renderer* gfx_;
    struct SkinDrawState {
        std::weak_ptr<int> lifetime;
        const Mesh* source = nullptr;
        std::vector<Vertex> vertices;
        Vec3 boundsMin{},boundsMax{};
        Vec3 poseLower{},poseUpper{};
        bool poseBoundsValid = false;
        uint64_t poseBoundsBoneSig = 0;
        bool hasBoneSig = false;
        uint64_t cachedBoneSig = 0;
        uint64_t paletteVersion = 0;
        uint32_t gpuPaletteEpoch = 0;
        void* gpuPaletteUBO = nullptr;
        int lastValidSlot = -1;
        std::vector<Mat4> palette;
        MeshGPUBuffer buffers[3];
        uint64_t uploadedBoneSig[3]{};
        uint64_t uploadedPaletteVer[3]{};
        const Mesh* uploadedSources[3]{};
        uint32_t lastBoundFrame[3]{};
    };
    // Each display can evaluate a different FP/TP pose in the same frame.
    // Pointer-stable deque pools + direct MeshNode::cachedSkinState[2] pointers
    // give O(1) lookup with zero per-mesh hash table traffic.
    std::array<std::deque<SkinDrawState>, 2> skinStatePool_;
    uint32_t skinStateEpoch_ = 1u;
    SkinDrawState& getOrCreateSkinState(MeshNode& node, unsigned viewIdx) {
        if (node.cachedSkinStateEpoch != skinStateEpoch_) {
            node.cachedSkinState[0] = nullptr;
            node.cachedSkinState[1] = nullptr;
            node.cachedSkinStateEpoch = skinStateEpoch_;
        }
        if (!node.cachedSkinState[viewIdx]) {
            skinStatePool_[viewIdx].emplace_back();
            node.cachedSkinState[viewIdx] = &skinStatePool_[viewIdx].back();
        }
        return *static_cast<SkinDrawState*>(node.cachedSkinState[viewIdx]);
    }
    const SkinDrawState* findSkinState(const MeshNode& node, unsigned viewIdx) const {
        if (node.cachedSkinStateEpoch != skinStateEpoch_) return nullptr;
        return static_cast<const SkinDrawState*>(node.cachedSkinState[viewIdx]);
    }
    unsigned skinViewIndex_=0;
    std::vector<Mat4> skinPaletteScratch_;
    Node* flatCacheRoot_ = nullptr;
    uint32_t flatCacheTopologyVersion_ = 0;
    uint32_t flatCachePropertyTrackVersion_ = 0;
    std::vector<Node*> flatAllNodes_;
    std::vector<Node*> flatPropertyNodes_; // tracked/script-accessible nodes only
    std::vector<Node*> flatProcessNodes_;
    std::vector<Node*> flatFollowBoneNodes_;
    std::vector<MeshNode*> flatMeshNodes_;
    std::vector<Node*> flatLabel3DNodes_;
    struct FlatMeshTreeEntry {
        Node* node = nullptr;
        uint32_t skipIndex = 0;
        uint8_t isMesh = 0;
    };
    std::vector<FlatMeshTreeEntry> flatMeshTree_;
    void clearFlatNodeCache() {
        flatCacheRoot_ = nullptr;
        flatCacheTopologyVersion_ = 0;
        flatCachePropertyTrackVersion_ = 0;
        flatAllNodes_.clear();
        flatPropertyNodes_.clear();
        flatProcessNodes_.clear();
        flatFollowBoneNodes_.clear();
        flatMeshNodes_.clear();
        flatLabel3DNodes_.clear();
        flatMeshTree_.clear();
    }
    void ensureFlatNodeCache() {
        const uint32_t topo = Node::getTopologyVersion();
        const uint32_t propVer = Node::getPropertyTrackVersion();
        if (flatCacheRoot_ == currentScene.get() && flatCacheTopologyVersion_ == topo) {
            if (flatCachePropertyTrackVersion_ == propVer) return;
            flatCachePropertyTrackVersion_ = propVer;
            flatPropertyNodes_.clear();
            for (Node* n : flatAllNodes_) {
                if (!n->isBoneNode && (n->isPropertyTracked() || n->scriptClass || n->scriptHost ||
                                       n->scriptInstance || n->ui.enabled || n->hasCustomProcess() ||
                                       n == activeCamera)) {
                    flatPropertyNodes_.push_back(n);
                }
            }
            return;
        }
        flatCacheRoot_ = currentScene.get();
        flatCacheTopologyVersion_ = topo;
        flatCachePropertyTrackVersion_ = propVer;
        flatAllNodes_.clear();
        flatPropertyNodes_.clear();
        flatProcessNodes_.clear();
        flatFollowBoneNodes_.clear();
        flatMeshNodes_.clear();
        flatLabel3DNodes_.clear();
        flatMeshTree_.clear();
        if (!currentScene) return;
        std::vector<Node*> stack;
        stack.reserve(256);
        stack.push_back(currentScene.get());
        while (!stack.empty()) {
            Node* n = stack.back();
            stack.pop_back();
            if (!n) continue;
            n->hasMeshSubtree = n->isMeshNode();
            flatAllNodes_.push_back(n);
            if (!n->isBoneNode && (n->isPropertyTracked() || n->scriptClass || n->scriptHost ||
                                   n->scriptInstance || n->ui.enabled || n->hasCustomProcess() ||
                                   n == activeCamera)) {
                flatPropertyNodes_.push_back(n);
            }
            if (n->hasCustomProcess()) flatProcessNodes_.push_back(n);
            if (n->followBone) flatFollowBoneNodes_.push_back(n);
            if (n->isMeshNode()) flatMeshNodes_.push_back(static_cast<MeshNode*>(n));
            if (n->ui.typeName == "Label3D") flatLabel3DNodes_.push_back(n);
            for (size_t i = n->children.size(); i > 0; --i) {
                stack.push_back(n->children[i - 1].get());
            }
        }
        // Reverse pre-order == post-order: propagate hasMeshSubtree up to root in O(N).
        for (size_t i = flatAllNodes_.size(); i > 0; --i) {
            Node* n = flatAllNodes_[i - 1];
            if (n->hasMeshSubtree && n->parent) {
                n->parent->hasMeshSubtree = true;
            }
        }
        // Build flat pre-order skip-tree over ONLY hasMeshSubtree nodes so
        // collectMeshes() skips ~7,500 non-mesh nodes and culls invisible subtrees in O(1).
        if (currentScene->hasMeshSubtree) {
            flatMeshTree_.reserve(flatMeshNodes_.size() * 2u + 32u);
            auto buildMeshTree = [&](const auto& rec, Node* n) -> void {
                if (!n || !n->hasMeshSubtree) return;
                const uint32_t idx = static_cast<uint32_t>(flatMeshTree_.size());
                flatMeshTree_.push_back({n, 0u, static_cast<uint8_t>(n->isMeshNode() ? 1u : 0u)});
                for (auto& c : n->children) {
                    if (c && c->hasMeshSubtree) rec(rec, c.get());
                }
                flatMeshTree_[idx].skipIndex = static_cast<uint32_t>(flatMeshTree_.size());
            };
            buildMeshTree(buildMeshTree, currentScene.get());
        }
    }
    struct FrustumCache {
        float fov = 60.0f;
        float nearClip = 0.1f;
        float farClip = 100.0f;
        float tanHalf = 0.57735f;
        float aspect = 16.0f / 9.0f;
        float padScaleX = 1.0f;
        float padScaleY = 1.0f;
    };
    MeshGPUBuffer* meshBuffer(MeshNode& node, const Mesh* mesh, const Mat4& modelView, const FrustumCache& fc, float cDepth, const SkinDrawState*& outSkinState);
    std::map<std::tuple<const Mesh*, float, float, float, float>, std::unique_ptr<Mesh>> neutralMeshes_;
    const Mesh* renderMesh(MeshNode& node) {
        if (!node.mesh || !node.activeMaterial()) return node.mesh;
        const auto* material = node.activeMaterial();
        if (node.mesh->allWhiteVertices &&
            material->uv1_offset.x == 0.0f && material->uv1_offset.y == 0.0f &&
            material->uv1_scale.x == 1.0f && material->uv1_scale.y == 1.0f) {
            return node.mesh;
        }
        auto& mesh = neutralMeshes_[{node.mesh, material->uv1_offset.x, material->uv1_offset.y, material->uv1_scale.x, material->uv1_scale.y}];
        if (!mesh) {
            mesh = std::make_unique<Mesh>(*node.mesh);
            for (auto& vertex : mesh->vertices) {
                for (auto& channel : vertex.color) channel = 255;
                vertex.uv.x = vertex.uv.x * material->uv1_scale.x + material->uv1_offset.x;
                vertex.uv.y = vertex.uv.y * material->uv1_scale.y + material->uv1_offset.y;
            }
            mesh->allWhiteVertices = true;
        }
        return mesh.get();
    }

    // ── Dynamic lighting state ────────────────────────────────────────────────
    std::vector<GX2Renderer::SceneLight> sceneLights_;
    std::vector<float> sceneLightBrightness_;
    float lightAmbient_[3] = {0.0f, 0.0f, 0.0f};
    float lightExposure_   = 1.0f;
    bool  lightingEnabled_ = false;
    bool perObjectLighting_ = false;
    void uploadObjectLights(Vec3 center, uint32_t mask, float radius = 0);
    void  uploadActiveLights(const Mat4& view);

    // ── Per-frame render lists ────────────────────────────────────────────────
    std::vector<DrawEntry> opaqueList_;
    std::vector<DrawEntry> alphaList_;
    std::vector<StaticOpaqueBatch> staticOpaqueBatches_;
    std::vector<StaticOpaqueBatch> retiredStaticBatches_[3];
    // Compact pre-uploaded per-pass UBO draw record (fits in 2 Espresso cache lines).
    struct PreparedDraw {
        const char* debugName = "static batch";
        const MeshGPUBuffer* gpuBuf = nullptr;
        void* meshUBO = nullptr;
        void* lightUBO = nullptr;
        GX2TextureEntry* texEntry = nullptr;
        float sortDepth = 0.0f;
        uint32_t layerMask = 0xFFFFFFFFu;
        GX2Renderer::LightShaderProfile lightProfile = GX2Renderer::LightShaderProfile::Full;
        uint8_t cullMode = 2u;
        uint8_t textureFilter = 3u;
        bool hasAlpha = false;
        bool additiveBlend = false;
        bool unshaded = false;
        bool alphaDepthWrite = false;
        bool flippedWinding = false;
    };
    std::vector<PreparedDraw> preparedDraws_;
    static float srgbToLinearChannel(float c) {
        c = std::max(c, 0.0f);
        return c * (c * (c * 0.305306011f + 0.682171111f) + 0.012522878f);
    }
    static float linearToSrgbChannel(float c) {
        c = std::clamp(c, 0.0f, 1.0f);
        const float s1 = std::sqrt(c);
        const float s2 = std::sqrt(s1);
        const float s3 = std::sqrt(s2);
        return std::clamp(0.585122381f * s1 + 0.783140355f * s2 - 0.368262736f * s3, 0.0f, 1.0f);
    }
    static Vec3 acesTonemapCpu(const Vec3& color) {
        constexpr float bias = 1.8f;
        constexpr float A = 0.0245786f, B = 0.000090537f, C = 0.983729f, D = 0.432951f, E = 0.238081f;
        const float r = (0.59719f * color.x + 0.35458f * color.y + 0.04823f * color.z) * bias;
        const float g = (0.07600f * color.x + 0.90834f * color.y + 0.01566f * color.z) * bias;
        const float b = (0.02840f * color.x + 0.13383f * color.y + 0.83777f * color.z) * bias;
        auto curve = [&](float x) { return (x * (x + A) - B) / (x * (C * x + D) + E); };
        const float cr = curve(r), cg = curve(g), cb = curve(b);
        const float invWt = (bias * (C * bias + D) + E) / (bias * (bias + A) - B);
        return {
            std::clamp(( 1.60475f * cr - 0.53108f * cg - 0.07367f * cb) * invWt, 0.0f, 1.0f),
            std::clamp((-0.10208f * cr + 1.10813f * cg - 0.00605f * cb) * invWt, 0.0f, 1.0f),
            std::clamp((-0.00327f * cr - 0.07276f * cg + 1.07602f * cb) * invWt, 0.0f, 1.0f),
        };
    }
    static void applyMaterialColor(const StandardMaterial3D* material, Vec4& modulate, bool& emissiveUnshaded) {
        emissiveUnshaded = false;
        if (!material) return;
        const Vec4 baseMod = modulate;
        modulate.x *= material->albedo_color.x;
        modulate.y *= material->albedo_color.y;
        modulate.z *= material->albedo_color.z;
        modulate.w *= material->albedo_color.w;
        if (material->emission_enabled && material->emission_energy > 0.0f) {
            const float ex = material->emission.x * material->emission_energy;
            const float ey = material->emission.y * material->emission_energy;
            const float ez = material->emission.z * material->emission_energy;
            if (std::max({ex, ey, ez}) > 0.001f) {
                const Vec3 lin{
                    srgbToLinearChannel(modulate.x) * 0.12f + srgbToLinearChannel(material->emission.x) * material->emission_energy * baseMod.x,
                    srgbToLinearChannel(modulate.y) * 0.12f + srgbToLinearChannel(material->emission.y) * material->emission_energy * baseMod.y,
                    srgbToLinearChannel(modulate.z) * 0.12f + srgbToLinearChannel(material->emission.z) * material->emission_energy * baseMod.z,
                };
                const Vec3 mapped = acesTonemapCpu(lin);
                modulate.x = linearToSrgbChannel(mapped.x);
                modulate.y = linearToSrgbChannel(mapped.y);
                modulate.z = linearToSrgbChannel(mapped.z);
                emissiveUnshaded = true;
            }
        }
    }

    static FrustumCache makeFrustumCache(float fov, float nearClip, float farClip, float aspect) {
        FrustumCache fc;
        fc.fov = fov;
        fc.nearClip = nearClip;
        fc.farClip = farClip;
        fc.aspect = aspect;
        fc.tanHalf = std::tan(fov * 0.008726646259971648f);
        const float tx = fc.tanHalf * aspect;
        fc.padScaleX = std::sqrt(1.0f + tx * tx);
        fc.padScaleY = std::sqrt(1.0f + fc.tanHalf * fc.tanHalf);
        return fc;
    }
    // Zero-allocation fixed-size open-addressed cache for per-object light UBOs.
    static constexpr size_t kLightCacheSlots = 512u;
    struct LightCacheEntry {
        uint64_t key = 0;
        void* block = nullptr;
        GX2Renderer::LightShaderProfile profile = GX2Renderer::LightShaderProfile::Full;
        uint32_t stamp = 0;
    };
    std::array<LightCacheEntry, kLightCacheSlots> lightCache_{};
    uint32_t lightCacheStamp_ = 1u;
    uint32_t lightBlockEpoch_ = 0u;
    void resetLightCache() {
        if (++lightCacheStamp_ == 0u) {
            for (auto& e : lightCache_) e.stamp = 0u;
            lightCacheStamp_ = 1u;
        }
    }
    const LightCacheEntry* findLightCache(uint64_t key) const {
        size_t idx = static_cast<size_t>((key * 11400714819323198485ULL) >> 55) & (kLightCacheSlots - 1u);
        for (size_t probe = 0; probe < 16u; ++probe) {
            const auto& slot = lightCache_[idx];
            if (slot.stamp != lightCacheStamp_) return nullptr;
            if (slot.key == key) return &slot;
            idx = (idx + 1u) & (kLightCacheSlots - 1u);
        }
        return nullptr;
    }
    void insertLightCache(uint64_t key, void* block, GX2Renderer::LightShaderProfile profile) {
        size_t idx = static_cast<size_t>((key * 11400714819323198485ULL) >> 55) & (kLightCacheSlots - 1u);
        for (size_t probe = 0; probe < 16u; ++probe) {
            auto& slot = lightCache_[idx];
            if (slot.stamp != lightCacheStamp_ || slot.key == key) {
                slot.key = key;
                slot.block = block;
                slot.profile = profile;
                slot.stamp = lightCacheStamp_;
                return;
            }
            idx = (idx + 1u) & (kLightCacheSlots - 1u);
        }
    }
    Node*                          staticBatchSceneRoot_ = nullptr;
    uint32_t                       staticBatchGeneration_ = 0;
    bool                           staticOpaqueBatchesDirty_ = true;
    bool staticBatchMembershipDirty_=false;

    // ── Helpers ───────────────────────────────────────────────────────────────
    void processNode(Node* node, float dt);
    void cleanupDeletedNodes(Node* node);
    void collectMeshes(Node* node,
                       const Mat4& view,
                       const FrustumCache& fc,
                       uint32_t camCullMask);
    void rebuildStaticOpaqueBatches();
    bool staticBatchTexturePending_ = false;
    void drawOpaquePass(const Mat4& view, const Mat4& proj, const FrustumCache& fc, uint32_t camCullMask);
    void drawAlphaPass(const Mat4& view, const Mat4& proj);

    // Compute combined modulate colour walking up the parent chain.
    static Vec4 computeModulate(const Node& node);

    // Frustum cull using the mesh AABB (sphere approximation, precomputed frustum trig).
    static bool meshVisible(const Mesh& mesh, const Mat4& modelView,
                             const FrustumCache& fc);

    void renderUiNode(Node* node, float tvWidth, float tvHeight);
    bool isUnsupportedPostProcessNode(const Node* node) const;
};

// ─── Inline SceneManager implementation ──────────────────────────────────────

inline Vec4 SceneManager::computeModulate(const Node& node) {
    Vec4 out = node.modulateColor;
    const Node* cur = node.parent;
    while (cur) {
        out.x *= cur->modulateColor.x;
        out.y *= cur->modulateColor.y;
        out.z *= cur->modulateColor.z;
        out.w *= cur->modulateColor.w;
        cur = cur->parent;
    }
    return out;
}

inline bool SceneManager::meshVisible(const Mesh& mesh, const Mat4& modelView,
                                       const FrustumCache& fc) {
    if (!mesh.hasBounds) return true;

    // Approximate world-space scale from modelView columns (squared -> single sqrt).
    const float sx2 = modelView.m[0]*modelView.m[0] + modelView.m[1]*modelView.m[1] + modelView.m[2]*modelView.m[2];
    const float sy2 = modelView.m[4]*modelView.m[4] + modelView.m[5]*modelView.m[5] + modelView.m[6]*modelView.m[6];
    const float sz2 = modelView.m[8]*modelView.m[8] + modelView.m[9]*modelView.m[9] + modelView.m[10]*modelView.m[10];
    const float maxScale = std::sqrt(std::max(sx2, std::max(sy2, sz2)));
    const float radius = mesh.localRadius * maxScale * 1.1f; // 10% pad

    const Vec4 cVS4 = mat4_transformVec4(modelView,
        {mesh.localCenter.x, mesh.localCenter.y, mesh.localCenter.z, 1.0f});
    const float cDepth = -cVS4.z;

    // Near/far plane cull.
    if (cDepth + radius < fc.nearClip) return false;
    if (cDepth - radius > fc.farClip)  return false;

    // Side-plane cull (only when centre is in front of camera).
    if (cDepth > 0.0001f) {
        const float halfH = cDepth * fc.tanHalf;
        const float halfW = halfH * fc.aspect;
        const float padX  = radius * fc.padScaleX;
        const float padY  = radius * fc.padScaleY;
        if (cVS4.x - padX > halfW)  return false;
        if (cVS4.x + padX < -halfW) return false;
        if (cVS4.y - padY > halfH)  return false;
        if (cVS4.y + padY < -halfH) return false;
    }
    return true;
}

inline void SceneManager::rebuildStaticOpaqueBatches() {
    static unsigned diagnostics=0;
    const bool trace=diagnostics++<8;
    const uint32_t generationBefore=Node::getStaticBatchMutationGeneration();
    if (trace) WHBLogPrintf("[Batch] rebuild #%u dirty=%u generation=%u previous=%u",
        diagnostics,staticOpaqueBatchesDirty_ ? 1u:0u,generationBefore,staticBatchGeneration_);
    if (trace) WHBLogPrintf("[Batch] source=%s",Node::getStaticBatchMutationSource().c_str());
    // A newly dynamic object (e.g. picking up the shotgun) invalidates batches.
    // Retain the previous GPU allocations until their frame page has retired.
    auto& retired = retiredStaticBatches_[gfx_->resourceFrameSlot()];
    for (auto& batch : staticOpaqueBatches_) retired.push_back(std::move(batch));
    staticOpaqueBatches_.clear();
    staticBatchSceneRoot_ = currentScene.get();
    staticBatchGeneration_ = Node::getStaticBatchMutationGeneration();
    staticOpaqueBatchesDirty_ = false;
    staticBatchTexturePending_ = false;

    if (!currentScene || !activeCamera) {
        return;
    }

    struct BatchKey {
        GX2TextureEntry* texEntry = nullptr;
        uint32_t layerMask = 0u;
        uint8_t cullMode = 2u;
        int textureFilter=3;
        bool unshaded = false;
        int visRangeKey = 0;
        uint64_t lightSetKey = 0u;
        int cellX=0, cellY=0, cellZ=0;

        bool operator==(const BatchKey& other) const {
            return texEntry == other.texEntry && layerMask == other.layerMask &&
                   cullMode == other.cullMode && textureFilter == other.textureFilter && unshaded == other.unshaded &&
                   visRangeKey == other.visRangeKey && lightSetKey == other.lightSetKey &&
                   cellX == other.cellX && cellY == other.cellY && cellZ == other.cellZ;
        }
    };

    struct BatchKeyHash {
        std::size_t operator()(const BatchKey& key) const {
            const auto texBits = static_cast<std::size_t>(
                reinterpret_cast<std::uintptr_t>(key.texEntry) >> 4);
            const std::size_t stateBits = (static_cast<std::size_t>(key.cullMode) << 1) | (key.unshaded ? 1u : 0u);
            const std::size_t lightBits = static_cast<std::size_t>(key.lightSetKey ^ (key.lightSetKey >> 32));
            return texBits ^ static_cast<std::size_t>(key.layerMask * 2654435761u) ^ (stateBits * 40503u) ^ (uint32_t(key.textureFilter)*3571u)
                 ^ (uint32_t(key.visRangeKey)*1640531527u) ^ (lightBits * 2246822519u)
                 ^ (uint32_t(key.cellX)*73856093u) ^ (uint32_t(key.cellY)*19349663u) ^ (uint32_t(key.cellZ)*83492791u);
        }
    };

    auto computeStaticLightSetKey = [&](Vec3 center, uint32_t mask, float radius, bool& allDirectional) -> uint64_t {
        allDirectional = true;
        if (!perObjectLighting_) return 0u;
        uint64_t key = 0u;
        size_t count = 0;
        const size_t nLights = sceneLights_.size();
        for (size_t i = 0; i < nLights; ++i) {
            const auto& light = sceneLights_[i];
            if (!(light.cullMask & mask)) continue;
            if (light.invRange >= 0.0f) {
                const float dx = light.position[0] - center.x;
                const float dy = light.position[1] - center.y;
                const float dz = light.position[2] - center.z;
                const float maxReach = light.range + radius;
                if (dx*dx + dy*dy + dz*dz >= maxReach * maxReach) continue;
                allDirectional = false;
            }
            if (count < GX2Renderer::kMaxSceneLights) {
                key |= static_cast<uint64_t>((i & 0xFFu) + 1u) << (count * 8u);
                ++count;
            }
        }
        return key;
    };

    struct CPUBatch {
        BatchKey              key;
        StaticBatchMembers members;
        std::vector<Vertex>   vertices;
        std::vector<uint16_t> indices;
        Vec3                  aabbMin = {0.0f, 0.0f, 0.0f};
        Vec3                  aabbMax = {0.0f, 0.0f, 0.0f};
        bool                  hasBounds = false;
    };

    std::vector<CPUBatch> cpuBatches;
    std::unordered_map<BatchKey, std::size_t, BatchKeyHash> latestBatchByKey;

    auto appendMeshToBatch = [&](MeshNode& mNode,
                                 const Mesh& mesh,
                                 const Mat4& model,
                                 const Vec4& modulate,
                                 GX2TextureEntry* texEntry,
                                 bool emissiveUnshaded) {
        const Vec3 localCenter={(mesh.aabbMin.x+mesh.aabbMax.x)*.5f,(mesh.aabbMin.y+mesh.aabbMax.y)*.5f,(mesh.aabbMin.z+mesh.aabbMax.z)*.5f};
        const Vec4 center=mat4_transformVec4(model,{localCenter.x,localCenter.y,localCenter.z,1});
        const float ax2 = model.m[0]*model.m[0] + model.m[1]*model.m[1] + model.m[2]*model.m[2];
        const float ay2 = model.m[4]*model.m[4] + model.m[5]*model.m[5] + model.m[6]*model.m[6];
        const float az2 = model.m[8]*model.m[8] + model.m[9]*model.m[9] + model.m[10]*model.m[10];
        const float worldRadius = mesh.localRadius * std::sqrt(std::max(ax2, std::max(ay2, az2)));
        const int visRangeKey = mNode.visibilityRangeEnd > 0.0f
            ? static_cast<int>(std::round(mNode.visibilityRangeEnd * 10.0f)) : 0;
        const bool isUnshaded = (mNode.renderShadingMode == 0) || emissiveUnshaded;
        bool allDir = true;
        const uint64_t lightSetKey = isUnshaded ? 0u
            : computeStaticLightSetKey({center.x, center.y, center.z}, mNode.renderLayerMask, worldRadius, allDir);
        // Group meshes by exact active light subset. Directional-only & unshaded
        // geometry need no tight spatial split; omni-lit geometry uses a centered
        // 36m cell (+18m offset so the tabletop around origin stays in one cell).
        const bool useSpatialCell = perObjectLighting_ && !isUnshaded && !allDir;
        const BatchKey key = {texEntry, mNode.renderLayerMask,
            static_cast<uint8_t>(mNode.renderCullMode), mNode.renderTextureFilter,
            isUnshaded, visRangeKey, lightSetKey,
            useSpatialCell ? int(std::floor((center.x + 18.0f) / 36.0f)) : 0,
            useSpatialCell ? int(std::floor((center.y + 18.0f) / 36.0f)) : 0,
            useSpatialCell ? int(std::floor((center.z + 18.0f) / 36.0f)) : 0};

        CPUBatch* batch = nullptr;
        auto it = latestBatchByKey.find(key);
        if (it != latestBatchByKey.end()) {
            CPUBatch& candidate = cpuBatches[it->second];
            if (candidate.vertices.size() + mesh.vertices.size()
                <= static_cast<std::size_t>(std::numeric_limits<uint16_t>::max())) {
                batch = &candidate;
            }
        }
        if (!batch) {
            cpuBatches.push_back(CPUBatch{});
            cpuBatches.back().key = key;
            latestBatchByKey[key] = cpuBatches.size() - 1;
            batch = &cpuBatches.back();
        }

        batch->members.add(mNode);
        const size_t vStart = batch->vertices.size();
        const size_t iStart = batch->indices.size();
        const uint16_t baseVertex = static_cast<uint16_t>(vStart);
        const size_t vCount = mesh.vertices.size();
        const size_t iCount = mesh.indices.size();
        batch->vertices.resize(vStart + vCount);
        batch->indices.resize(iStart + iCount);

        auto clampColor = [](float value) -> uint8_t {
            if (value <= 0.0f) return 0u;
            if (value >= 255.0f) return 255u;
            return static_cast<uint8_t>(value + 0.5f);
        };

        const float* mm = model.m;
        const float l0 = mm[0]*mm[0] + mm[1]*mm[1] + mm[2]*mm[2];
        const float l1 = mm[4]*mm[4] + mm[5]*mm[5] + mm[6]*mm[6];
        const float l2 = mm[8]*mm[8] + mm[9]*mm[9] + mm[10]*mm[10];
        const float d01 = mm[0]*mm[4] + mm[1]*mm[5] + mm[2]*mm[6];
        const float d02 = mm[0]*mm[8] + mm[1]*mm[9] + mm[2]*mm[10];
        const float d12 = mm[4]*mm[8] + mm[5]*mm[9] + mm[6]*mm[10];
        const bool orthonormal =
            std::fabs(l0 - 1.0f) < 1e-4f && std::fabs(l1 - 1.0f) < 1e-4f && std::fabs(l2 - 1.0f) < 1e-4f &&
            std::fabs(d01) < 1e-4f && std::fabs(d02) < 1e-4f && std::fabs(d12) < 1e-4f;
        float nm[9];
        if (orthonormal) {
            nm[0] = mm[0]; nm[1] = mm[4]; nm[2] = mm[8];
            nm[3] = mm[1]; nm[4] = mm[5]; nm[5] = mm[9];
            nm[6] = mm[2]; nm[7] = mm[6]; nm[8] = mm[10];
        } else {
            const Mat4 inverseModel = mat4_affineInverse(model);
            nm[0] = inverseModel.m[0]; nm[1] = inverseModel.m[1]; nm[2] = inverseModel.m[2];
            nm[3] = inverseModel.m[4]; nm[4] = inverseModel.m[5]; nm[5] = inverseModel.m[6];
            nm[6] = inverseModel.m[8]; nm[7] = inverseModel.m[9]; nm[8] = inverseModel.m[10];
        }
        const bool identityMod = (modulate.x == 1.0f && modulate.y == 1.0f && modulate.z == 1.0f && modulate.w == 1.0f);

        Vertex* dstV = batch->vertices.data() + vStart;
        const Vertex* srcV = mesh.vertices.data();
        Vec3 bMin = batch->aabbMin;
        Vec3 bMax = batch->aabbMax;
        bool hasB = batch->hasBounds;

        for (size_t vi = 0; vi < vCount; ++vi) {
            const Vertex& src = srcV[vi];
            Vertex& dst = dstV[vi];
            const float px = mm[0]*src.pos.x + mm[4]*src.pos.y + mm[8]*src.pos.z + mm[12];
            const float py = mm[1]*src.pos.x + mm[5]*src.pos.y + mm[9]*src.pos.z + mm[13];
            const float pz = mm[2]*src.pos.x + mm[6]*src.pos.y + mm[10]*src.pos.z + mm[14];
            dst.pos = {px, py, pz};
            dst.uv = src.uv;
            const Vec3& n = src.normal;
            Vec3 wn = {
                nm[0]*n.x + nm[1]*n.y + nm[2]*n.z,
                nm[3]*n.x + nm[4]*n.y + nm[5]*n.z,
                nm[6]*n.x + nm[7]*n.y + nm[8]*n.z,
            };
            dst.normal = orthonormal ? wn : wn.normalize();
            if (identityMod) {
                std::memcpy(dst.color, src.color, 4);
            } else {
                dst.color[0] = clampColor(static_cast<float>(src.color[0]) * modulate.x);
                dst.color[1] = clampColor(static_cast<float>(src.color[1]) * modulate.y);
                dst.color[2] = clampColor(static_cast<float>(src.color[2]) * modulate.z);
                dst.color[3] = clampColor(static_cast<float>(src.color[3]) * modulate.w);
            }
            if (!hasB) {
                bMin = bMax = dst.pos;
                hasB = true;
            } else {
                if (px < bMin.x) bMin.x = px; else if (px > bMax.x) bMax.x = px;
                if (py < bMin.y) bMin.y = py; else if (py > bMax.y) bMax.y = py;
                if (pz < bMin.z) bMin.z = pz; else if (pz > bMax.z) bMax.z = pz;
            }
        }
        batch->aabbMin = bMin;
        batch->aabbMax = bMax;
        batch->hasBounds = hasB;

        uint16_t* dstI = batch->indices.data() + iStart;
        const uint16_t* srcI = mesh.indices.data();
        for (size_t ii = 0; ii < iCount; ++ii) {
            dstI[ii] = static_cast<uint16_t>(baseVertex + srcI[ii]);
        }
    };

    std::function<void(Node*)> walk = [&](Node* node) {
        if (node) node->inStaticRenderBatch=false;
        if (!node || !node->visible) {
            return;
        }

        if (node->isMeshNode()) {
            auto* mNode = static_cast<MeshNode*>(node);
            if (!mNode->skinData && mNode->isRuntimeStatic() &&
                mNode->mesh &&
                mNode->renderLayerMask != 0u &&
                (mNode->renderLayerMask & activeCamera->cullMask) != 0u) {
                const Mesh* mesh = renderMesh(*mNode);
                if (mesh && !mesh->vertices.empty() && !mesh->indices.empty()) {
                    const auto* material = mNode->activeMaterial();
                    const std::string& texName = (material && !material->albedoTexturePath().empty())
                        ? material->albedoTexturePath()
                        : (mNode->overrideTexturePath.empty() ? mesh->textureName : mNode->overrideTexturePath);

                    bool deferForBgTex = false;
                    GX2TextureEntry* texEntry = nullptr;
                    if (!texName.empty()) {
                        texEntry = gfx_->textureCache.getCached(texName);
                        if (!texEntry) {
                            if (gfx_->textureCache.isBackgroundQueued(texName)) {
                                // Deferred Core-2 texture: leave unbatched until its phase finishes
                                // so scene load stays fast without triggering a sync read here.
                                staticBatchTexturePending_ = true;
                                deferForBgTex = true;
                            } else {
                                texEntry = gfx_->textureCache.getOrLoad(texName);
                                if (!texEntry && gfx_->textureCache.isTextureInFlight(texName)) {
                                    staticBatchTexturePending_ = true;
                                    deferForBgTex = true;
                                }
                            }
                        }
                        if (texEntry && !texEntry->valid) {
                            staticBatchTexturePending_ = true;
                            deferForBgTex = true;
                        }
                    }

                    if (!deferForBgTex) {
                        Vec4 materialModulate = computeModulate(*mNode);
                        materialModulate.w *= std::clamp(1.0f - mNode->transparency, 0.0f, 1.0f);
                        bool emissiveUnshaded = false;
                        applyMaterialColor(material, materialModulate, emissiveUnshaded);
                        const bool embeddedOpaque = (!material && mNode->renderMaterialTransparency == 0);
                        const bool hasAlpha = (!embeddedOpaque && texEntry && texEntry->hasAlpha) ||
                            mNode->blendMode != 0 || (material && material->transparency != 0) ||
                            (!material && mNode->renderMaterialTransparency > 0) || materialModulate.w < 0.999f;

                        if (!hasAlpha) {
                            appendMeshToBatch(*mNode,
                                              *mesh,
                                              mNode->getGlobalTransform(),
                                              materialModulate,
                                              texEntry,
                                              emissiveUnshaded);
                        }
                    }
                }
            }
        }

        for (auto& child : node->children) {
            walk(child.get());
        }
    };

    walk(currentScene.get());
    if (trace) WHBLogPrintf("[Batch] cpu_groups=%u generation_after=%u",unsigned(cpuBatches.size()),Node::getStaticBatchMutationGeneration());

    staticOpaqueBatches_.reserve(cpuBatches.size());
    for (CPUBatch& cpuBatch : cpuBatches) {
        if (cpuBatch.vertices.empty() || cpuBatch.indices.empty()) {
            continue;
        }

        auto gpuBuf = std::make_unique<MeshGPUBuffer>();
        gpuBuf->upload(cpuBatch.vertices.data(),
                       static_cast<uint32_t>(cpuBatch.vertices.size() * sizeof(Vertex)),
                       static_cast<uint32_t>(sizeof(Vertex)),
                       cpuBatch.indices.data(),
                       static_cast<uint32_t>(cpuBatch.indices.size() * sizeof(uint16_t)),
                       static_cast<uint32_t>(cpuBatch.indices.size()));
        if (!gpuBuf->valid) {
            continue;
        }

        StaticOpaqueBatch batch;
        batch.members=std::move(cpuBatch.members);
        batch.members.activate();
        batch.gpuBuf = std::move(gpuBuf);
        batch.texEntry = cpuBatch.key.texEntry;
        batch.layerMask = cpuBatch.key.layerMask;
        batch.cullMode = cpuBatch.key.cullMode; batch.textureFilter=cpuBatch.key.textureFilter;
        batch.unshaded = cpuBatch.key.unshaded;
        batch.visibilityRangeEnd = static_cast<float>(cpuBatch.key.visRangeKey) * 0.1f;
        if (cpuBatch.hasBounds) {
            batch.radius=(cpuBatch.aabbMax-cpuBatch.aabbMin).length()*.5f;
            batch.worldCenter = {
                (cpuBatch.aabbMin.x + cpuBatch.aabbMax.x) * 0.5f,
                (cpuBatch.aabbMin.y + cpuBatch.aabbMax.y) * 0.5f,
                (cpuBatch.aabbMin.z + cpuBatch.aabbMax.z) * 0.5f,
            };
        }
        staticOpaqueBatches_.push_back(std::move(batch));
    }
}

inline MeshGPUBuffer* SceneManager::meshBuffer(MeshNode& node, const Mesh* mesh, const Mat4& modelView, const FrustumCache& fc, float cDepth, const SkinDrawState*& outSkinState) {
    outSkinState = nullptr;
    if (!node.skinData) return gfx_->getOrCreateGPUBuffer(mesh);
    const size_t boneCount = node.skinBones.size();

    // Check once whether this skinned mesh and all its bones share node.parent
    // (Skeleton3D). When true, rigid ancestor motion (e.g. MP_Oscillate breathing
    // on user hands main parent, shotgun/briefcase movement) cancels out of
    // inverseMesh * boneWorld identically, so hashing ONLY local transform versions
    // keeps static-posed meshes (all 102 player hands!) at 0.00 ms CPU skinning.
    if (node.skinLocalCacheSafe == 0u) {
        Node* skel = node.parent;
        Node* bonesNode = skel ? skel->getNode("__bones") : nullptr;
        bool ok = (skel != nullptr);
        for (size_t j = 0; ok && j < boneCount; ++j) {
            Node* p = node.skinBones[j];
            bool under = false;
            while (p) {
                if (p == skel) { under = true; break; }
                p = p->parent;
            }
            if (!under) ok = false;
        }
        node.skinSkeletonRoot = ok ? skel : nullptr;
        node.skinBonesRoot = ok ? bonesNode : nullptr;
        node.skinLocalCacheSafe = ok ? 1u : 2u;
        node.isDistantDancerMesh = (node.name == "dancer_mesh_001");
        if (node.isDistantDancerMesh) {
            uint32_t h = 2166136261u;
            for (const Node* anc = node.parent; anc; anc = anc->parent) {
                for (char ch : anc->name) { h ^= static_cast<uint8_t>(ch); h *= 16777619u; }
            }
            node.dancerStaggerId = h;
        }
    }

    // Share one SkinDrawState (slot 0) between TV and DRC whenever neither the mesh
    // nor any of its bones has a per-view mirrored transform override.
    bool hasLocalViewOverride = node.hasViewTransform();
    if (!hasLocalViewOverride && node.skinBonesRoot && node.skinBonesRoot->hasViewTransform()) {
        hasLocalViewOverride = true;
    }
    if (!hasLocalViewOverride) {
        for (size_t j = 0; j < boneCount; ++j) {
            if (node.skinBones[j]->hasViewTransform()) {
                hasLocalViewOverride = true;
                break;
            }
        }
    }
    const unsigned effectiveViewIdx = hasLocalViewOverride ? skinViewIndex_ : 0u;
    auto& state = getOrCreateSkinState(node, effectiveViewIdx);
    outSkinState = &state;
    if (state.lifetime.expired()) {
        state.source = nullptr;
        state.palette.clear();
        state.hasBoneSig = false;
        state.poseBoundsValid = false;
        state.poseBoundsBoneSig = 0;
        state.cachedBoneSig = 0;
        state.paletteVersion = 0;
        state.lastValidSlot = -1;
        for (int s = 0; s < 3; ++s) {
            state.uploadedBoneSig[s] = 0;
            state.uploadedPaletteVer[s] = 0;
            state.uploadedSources[s] = nullptr;
            state.lastBoundFrame[s] = 0;
        }
        state.lifetime = node.lifetime;
    }

    const auto& usedBones = node.skinData->usedBones;
    uint64_t boneSig = 14695981039346656037ULL;
    if (node.skinLocalCacheSafe == 1u) {
        boneSig ^= static_cast<uint64_t>(node.getLocalTransformVersion());
        boneSig *= 1099511628211ULL;
        if (node.skinBonesRoot) {
            boneSig ^= static_cast<uint64_t>(node.skinBonesRoot->getLocalTransformVersion());
            boneSig *= 1099511628211ULL;
        }
        // Hash local transform versions of all bones in the skeleton (ancestor bone
        // rotations affect descendant usedBones while rigid parents above Skeleton3D do not).
        for (size_t j = 0; j < boneCount; ++j) {
            boneSig ^= static_cast<uint64_t>(node.skinBones[j]->getLocalTransformVersion());
            boneSig *= 1099511628211ULL;
        }
    } else {
        boneSig ^= static_cast<uint64_t>(node.getTransformVersion());
        boneSig *= 1099511628211ULL;
        for (uint16_t j : usedBones) {
            if (j < boneCount) {
                boneSig ^= static_cast<uint64_t>(node.skinBones[j]->getTransformVersion());
                boneSig *= 1099511628211ULL;
            }
        }
    }

    // Stagger silhouetted club background dancers across alternating frames once
    // they have a valid posed VBO (15 Hz close/mid, 10 Hz distant > 14 m) — cuts
    // club intro flythrough CPU skinning by ~2-2.5x on Espresso with smooth motion.
    if (node.isDistantDancerMesh &&
        state.hasBoneSig && state.source == mesh &&
        state.lastValidSlot >= 0 && state.lastValidSlot < 3 &&
        state.buffers[state.lastValidSlot].valid) {
        const uint32_t strideFrames = (cDepth > 14.0f) ? 3u : 2u;
        if (((gfx_->getFrameCount() + node.dancerStaggerId) % strideFrames) != 0u) {
            boneSig = state.cachedBoneSig;
        }
    }

    auto mulAffine = [](const Mat4& a, const Mat4& b) -> Mat4 {
        Mat4 r;
        const float* am = a.m;
        const float* bm = b.m;
        r.m[0]  = am[0]*bm[0] + am[4]*bm[1] + am[8]*bm[2];
        r.m[1]  = am[1]*bm[0] + am[5]*bm[1] + am[9]*bm[2];
        r.m[2]  = am[2]*bm[0] + am[6]*bm[1] + am[10]*bm[2];
        r.m[3]  = 0.0f;
        r.m[4]  = am[0]*bm[4] + am[4]*bm[5] + am[8]*bm[6];
        r.m[5]  = am[1]*bm[4] + am[5]*bm[5] + am[9]*bm[6];
        r.m[6]  = am[2]*bm[4] + am[6]*bm[5] + am[10]*bm[6];
        r.m[7]  = 0.0f;
        r.m[8]  = am[0]*bm[8] + am[4]*bm[9] + am[8]*bm[10];
        r.m[9]  = am[1]*bm[8] + am[5]*bm[9] + am[9]*bm[10];
        r.m[10] = am[2]*bm[8] + am[6]*bm[9] + am[10]*bm[10];
        r.m[11] = 0.0f;
        r.m[12] = am[0]*bm[12] + am[4]*bm[13] + am[8]*bm[14] + am[12];
        r.m[13] = am[1]*bm[12] + am[5]*bm[13] + am[9]*bm[14] + am[13];
        r.m[14] = am[2]*bm[12] + am[6]*bm[13] + am[10]*bm[14] + am[14];
        r.m[15] = 1.0f;
        return r;
    };

    const uint32_t curFrame = gfx_->getFrameCount() + 1u;
    const uint32_t slot = gfx_->resourceFrameSlot();
    const size_t expectedBytes = mesh->vertices.size() * sizeof(Vertex);

    // Dual-screen MP fast path: when DRC (skinViewIndex_ == 1) renders a skinned mesh
    // with the exact same bone signature that TV (skinViewIndex_ == 0) already evaluated,
    // first reject offscreen meshes (e.g. 21 upper-club dancers) using TV's cached
    // poseBounds in O(1), and otherwise reuse TV's immutable VBO directly (0 skinning, 0 memcpy).
    if (effectiveViewIdx == 1u) {
        if (const SkinDrawState* tvState = findSkinState(node, 0)) {
            if (!tvState->lifetime.expired()) {
                if (tvState->poseBoundsValid && tvState->poseBoundsBoneSig == boneSig &&
                    !visibleBoundsTan(tvState->poseLower, tvState->poseUpper, modelView, fc.tanHalf, fc.aspect, fc.nearClip, fc.farClip)) {
                    return nullptr;
                }
                const int tvSlot = tvState->lastValidSlot;
                if (tvState->hasBoneSig && tvState->cachedBoneSig == boneSig &&
                    tvState->source == mesh && tvSlot >= 0 && tvSlot < 3 &&
                    tvState->uploadedSources[tvSlot] == mesh &&
                    tvState->uploadedBoneSig[tvSlot] == boneSig && tvState->buffers[tvSlot].valid) {
                    if (tvState->poseBoundsValid &&
                        !visibleBoundsTan(tvState->poseLower, tvState->poseUpper, modelView, fc.tanHalf, fc.aspect, fc.nearClip, fc.farClip)) {
                        return nullptr;
                    }
                    const_cast<SkinDrawState*>(tvState)->lastBoundFrame[tvSlot] = curFrame;
                    outSkinState = tvState;
                    return const_cast<MeshGPUBuffer*>(&tvState->buffers[tvSlot]);
                }
            }
        }
    }

    if (state.poseBoundsValid && state.poseBoundsBoneSig == boneSig &&
        !visibleBoundsTan(state.poseLower, state.poseUpper, modelView, fc.tanHalf, fc.aspect, fc.nearClip, fc.farClip)) {
        return nullptr;
    }

    // Zero-copy immutable VBO reuse: when boneSig matches our last posed VBO in MEM2,
    // bind that slot directly with 0 memcpy, 0 GX2Invalidate, and 0 extra ring allocations.
    // Triple-buffer safety is guaranteed by lastBoundFrame[] when picking writeSlot below.
    if (state.hasBoneSig && state.cachedBoneSig == boneSig && state.source == mesh) {
        if (state.poseBoundsValid &&
            !visibleBoundsTan(state.poseLower, state.poseUpper, modelView, fc.tanHalf, fc.aspect, fc.nearClip, fc.farClip)) {
            return nullptr;
        }
        if (state.lastValidSlot >= 0 && state.lastValidSlot < 3 &&
            state.buffers[state.lastValidSlot].valid &&
            state.uploadedSources[state.lastValidSlot] == mesh &&
            state.uploadedBoneSig[state.lastValidSlot] == boneSig) {
            state.lastBoundFrame[state.lastValidSlot] = curFrame;
            return &state.buffers[state.lastValidSlot];
        }
        if (state.buffers[slot].valid && state.uploadedSources[slot] == mesh && state.uploadedBoneSig[slot] == boneSig) {
            state.lastValidSlot = static_cast<int>(slot);
            state.lastBoundFrame[slot] = curFrame;
            return &state.buffers[slot];
        }
    }

    const Mat4 inverseMesh = mat4_affineInverse(node.getGlobalTransformCached());
    auto& palette = skinPaletteScratch_;
    if (palette.size() < boneCount) palette.resize(boneCount);
    for (uint16_t j : usedBones) {
        if (j < boneCount) {
            palette[j] = mulAffine(mulAffine(inverseMesh, node.skinBones[j]->getGlobalTransformCached()), node.skinBindPoses[j]);
        }
    }
    Vec3 poseLower{}, poseUpper{};
    const bool havePoseBounds = content::skinPoseBounds(*node.skinData, palette, poseLower, poseUpper);
    if (havePoseBounds) {
        state.poseLower = poseLower;
        state.poseUpper = poseUpper;
        state.poseBoundsValid = true;
        state.poseBoundsBoneSig = boneSig;
        if (!visibleBoundsTan(poseLower, poseUpper, modelView, fc.tanHalf, fc.aspect, fc.nearClip, fc.farClip)) {
            return nullptr;
        }
    }

    bool changed = state.source != mesh || state.palette.size() < boneCount;
    if (!changed) {
        for (uint16_t j : usedBones) {
            if (j < boneCount && std::memcmp(palette[j].m, state.palette[j].m, sizeof(palette[j].m))) {
                changed = true; break;
            }
        }
    }

    // If palette values are identical (e.g. quantized / returning to rest pose), reuse
    // the already-uploaded valid slot without overwriting or copying any VBO.
    if (!changed && state.lastValidSlot >= 0 && state.lastValidSlot < 3 &&
        state.buffers[state.lastValidSlot].valid &&
        state.uploadedSources[state.lastValidSlot] == mesh &&
        state.uploadedPaletteVer[state.lastValidSlot] == state.paletteVersion &&
        state.paletteVersion != 0) {
        state.poseLower = poseLower;
        state.poseUpper = poseUpper;
        state.poseBoundsValid = havePoseBounds;
        if (havePoseBounds) state.poseBoundsBoneSig = boneSig;
        state.cachedBoneSig = boneSig;
        state.hasBoneSig = true;
        state.uploadedBoneSig[state.lastValidSlot] = boneSig;
        state.lastBoundFrame[state.lastValidSlot] = curFrame;
        return &state.buffers[state.lastValidSlot];
    }

    // Pick a triple-buffer writeSlot not bound to GPU in the last 2 frames so direct
    // deformation can never race with in-flight GPU draws of lastValidSlot.
    uint32_t writeSlot = slot;
    if (state.lastBoundFrame[writeSlot] != 0u &&
        (curFrame - state.lastBoundFrame[writeSlot]) < 3u) {
        uint32_t bestSlot = writeSlot;
        uint32_t oldestFrame = state.lastBoundFrame[writeSlot];
        for (uint32_t s = 0; s < 3u; ++s) {
            if (state.lastBoundFrame[s] == 0u) { bestSlot = s; break; }
            if (state.lastBoundFrame[s] < oldestFrame) {
                oldestFrame = state.lastBoundFrame[s];
                bestSlot = s;
            }
        }
        writeSlot = bestSlot;
    }
    auto& buffer = state.buffers[writeSlot];

    const bool canDirectDeform = changed
        && (state.source == mesh)
        && buffer.valid
        && (state.uploadedSources[writeSlot] == mesh)
        && (buffer.vboBytes == expectedBytes)
        && (node.skinData->vertices.size() == mesh->vertices.size());

    if (changed) {
        ++state.paletteVersion;
        if (canDirectDeform) {
            if (!content::deformSkinVertices(*node.skinData, palette,
                    buffer.vboData, sizeof(Vertex),
                    offsetof(Vertex, pos), offsetof(Vertex, normal), offsetof(Vertex, uv),
                    state.boundsMin, state.boundsMax,
                    /*writeUv=*/false, /*computeBounds=*/!havePoseBounds)) {
                return nullptr;
            }
            buffer.invalidateVBO();
        } else {
            if (state.source != mesh) {
                state.vertices = mesh->vertices;
                state.lastValidSlot = -1;
            }
            if (node.skinData->vertices.size() != state.vertices.size()) return nullptr;
            if (!content::deformSkinVertices(*node.skinData, palette,
                    state.vertices.data(), sizeof(Vertex),
                    offsetof(Vertex, pos), offsetof(Vertex, normal), offsetof(Vertex, uv),
                    state.boundsMin, state.boundsMax,
                    /*writeUv=*/true, /*computeBounds=*/!havePoseBounds)) {
                return nullptr;
            }
        }
        if (state.palette.size() < boneCount) state.palette.resize(boneCount);
        for (uint16_t j : usedBones) {
            if (j < boneCount) state.palette[j] = palette[j];
        }
        state.source = mesh;
        for (int s = 0; s < 3; ++s) state.uploadedBoneSig[s] = 0;
        if (canDirectDeform) {
            state.uploadedSources[writeSlot] = mesh;
            state.uploadedBoneSig[writeSlot] = boneSig;
            state.uploadedPaletteVer[writeSlot] = state.paletteVersion;
        }
    }

    state.poseLower = poseLower;
    state.poseUpper = poseUpper;
    state.poseBoundsValid = havePoseBounds;
    if (havePoseBounds) state.poseBoundsBoneSig = boneSig;
    state.cachedBoneSig = boneSig;
    state.hasBoneSig = true;

    // If the bone palette did not change and this ring slot already holds
    // vertices for state.paletteVersion, reuse buffer with zero memcpy/GX2Invalidate!
    const bool slotAlreadyMatchesPalette = !changed
        && buffer.valid
        && state.uploadedSources[writeSlot] == mesh
        && state.uploadedPaletteVer[writeSlot] == state.paletteVersion
        && state.paletteVersion != 0;
    if (slotAlreadyMatchesPalette) {
        state.uploadedBoneSig[writeSlot] = boneSig;
        state.lastValidSlot = static_cast<int>(writeSlot);
        state.lastBoundFrame[writeSlot] = curFrame;
        return &buffer;
    }

    if (!buffer.valid || state.uploadedSources[writeSlot] != mesh || state.uploadedBoneSig[writeSlot] != boneSig) {
        const void* srcVerts = state.vertices.data();
        if (!changed && state.lastValidSlot >= 0 && state.lastValidSlot < 3 &&
            state.uploadedSources[state.lastValidSlot] == mesh &&
            state.uploadedPaletteVer[state.lastValidSlot] == state.paletteVersion &&
            state.buffers[state.lastValidSlot].valid &&
            state.buffers[state.lastValidSlot].vboBytes == expectedBytes) {
            srcVerts = state.buffers[state.lastValidSlot].vboData;
        }
        if (!buffer.valid || buffer.vboBytes != expectedBytes || state.uploadedSources[writeSlot] != mesh) {
            buffer.upload(srcVerts, expectedBytes, sizeof(Vertex),
                mesh->indices.data(), mesh->indices.size() * sizeof(uint16_t), mesh->indices.size());
        } else {
            std::memcpy(buffer.vboData, srcVerts, expectedBytes);
            buffer.invalidateVBO();
        }
        state.uploadedSources[writeSlot] = mesh;
        state.uploadedBoneSig[writeSlot] = boneSig;
        state.uploadedPaletteVer[writeSlot] = state.paletteVersion;
    }
    state.lastValidSlot = static_cast<int>(writeSlot);
    state.lastBoundFrame[writeSlot] = curFrame;
    return &buffer;
}

inline void SceneManager::collectMeshes(Node* node,
                                         const Mat4& view,
                                         const FrustumCache& fc,
                                         uint32_t camCullMask) {
    if (!node || !node->isRenderVisible() || !node->hasMeshSubtree) return;

    auto processMeshNode = [&](MeshNode* mNode) {
        if (!mNode->mesh ||
            (mNode->inStaticRenderBatch && mNode->isRuntimeStatic()) ||
            mNode->renderLayerMask == 0u ||
            (mNode->renderLayerMask & camCullMask) == 0u) {
            return;
        }
        const Mesh* mesh = renderMesh(*mNode);
        if (mesh->vertices.empty() || mesh->indices.empty()) return;
        const Mat4& model = mNode->getGlobalTransformCached();
        const uint32_t tVer = mNode->getTransformVersion();
        if (mNode->cachedBoundsVer != tVer || mNode->cachedBoundsMesh != mesh) {
            const Vec3 lc = mesh->hasBounds ? mesh->localCenter : Vec3{0.0f, 0.0f, 0.0f};
            const float* mm = model.m;
            mNode->cachedWorldCenter = {
                mm[0]*lc.x + mm[4]*lc.y + mm[8]*lc.z  + mm[12],
                mm[1]*lc.x + mm[5]*lc.y + mm[9]*lc.z  + mm[13],
                mm[2]*lc.x + mm[6]*lc.y + mm[10]*lc.z + mm[14],
            };
            const float ax2 = mm[0]*mm[0] + mm[1]*mm[1] + mm[2]*mm[2];
            const float ay2 = mm[4]*mm[4] + mm[5]*mm[5] + mm[6]*mm[6];
            const float az2 = mm[8]*mm[8] + mm[9]*mm[9] + mm[10]*mm[10];
            mNode->cachedWorldRadius = mesh->localRadius * std::sqrt(std::max(ax2, std::max(ay2, az2)));
            const float det = mm[0] * (mm[5] * mm[10] - mm[6] * mm[9])
                            - mm[4] * (mm[1] * mm[10] - mm[2] * mm[9])
                            + mm[8] * (mm[1] * mm[6]  - mm[2] * mm[5]);
            mNode->cachedFlippedWinding = (det < 0.0f);
            mNode->cachedBoundsVer = tVer;
            mNode->cachedBoundsMesh = mesh;
        }

        // Fast view-space visibility & frustum reject BEFORE mat4_multiply(view, model).
        const Vec3& wc = mNode->cachedWorldCenter;
        const float* vm = view.m;
        const float vx = vm[0]*wc.x + vm[4]*wc.y + vm[8]*wc.z  + vm[12];
        const float vy = vm[1]*wc.x + vm[5]*wc.y + vm[9]*wc.z  + vm[13];
        const float vz = vm[2]*wc.x + vm[6]*wc.y + vm[10]*wc.z + vm[14];
        const float cDepth = -vz;

        if (mNode->visibilityRangeEnd > 0.0f) {
            const float distSq = vx*vx + vy*vy + vz*vz;
            if (distSq > mNode->visibilityRangeEnd * mNode->visibilityRangeEnd) return;
        }
        if (mesh->hasBounds && (!mNode->skinData || mNode->isDistantDancerMesh)) {
            // Static meshes use a 1.1x sphere; background club dancers dance in place
            // around rest origin so a 2.5x safety sphere culls offscreen dancers BEFORE
            // running mat4_affineInverse + 25 bone multiplies inside meshBuffer().
            // Other skinned characters (e.g. SP revive guy whose mixamorig_Hips translates
            // ~500 armature units away from rest origin) are accurately culled inside
            // meshBuffer() via skinPoseBounds() so they can never be falsely culled.
            const float radius = mNode->cachedWorldRadius * (mNode->skinData ? 2.5f : 1.1f);
            if (cDepth + radius < fc.nearClip || cDepth - radius > fc.farClip) return;
            if (cDepth > 0.0001f) {
                const float halfH = cDepth * fc.tanHalf;
                const float halfW = halfH * fc.aspect;
                const float padX  = radius * fc.padScaleX;
                const float padY  = radius * fc.padScaleY;
                if (vx - padX > halfW || vx + padX < -halfW ||
                    vy - padY > halfH || vy + padY < -halfH) return;
            }
        }

        const SkinDrawState* skinState = nullptr;
        MeshGPUBuffer* renderBuffer = nullptr;
        if (mNode->skinData) {
            const Mat4 modelView = mat4_multiply(view, model);
            renderBuffer = meshBuffer(*mNode, mesh, modelView, fc, cDepth, skinState);
        } else {
            renderBuffer = gfx_->getOrCreateGPUBuffer(mesh);
        }
        if (!renderBuffer) return;

        mNode->gpuBuffer = renderBuffer;
        Vec4 modulate = computeModulate(*mNode);
        modulate.w *= std::clamp(1.0f - (mNode->surfaceOwner ? mNode->surfaceOwner->transparency : mNode->transparency), 0.0f, 1.0f);
        const auto* material = mNode->activeMaterial();
        bool emissiveUnshaded = false;
        applyMaterialColor(material, modulate, emissiveUnshaded);
        const std::string& texName = (material && !material->albedoTexturePath().empty())
            ? material->albedoTexturePath()
            : (mNode->overrideTexturePath.empty() ? mesh->textureName : mNode->overrideTexturePath);

        GX2TextureEntry* texEntry = nullptr;
        if (!texName.empty()) {
            if (mNode->cachedTexResolved && mNode->cachedTexKey == texName) {
                texEntry = mNode->cachedTexEntry;
            } else {
                texEntry = gfx_->textureCache.getOrLoad(texName);
                if (texEntry || !gfx_->textureCache.isTextureInFlight(texName)) {
                    mNode->cachedTexEntry = texEntry;
                    mNode->cachedTexKey = texName;
                    mNode->cachedTexResolved = true;
                }
            }
        }

        if (!texName.empty() && (!texEntry || !texEntry->valid) &&
            gfx_->textureCache.isTextureInFlight(texName)) {
            return;
        }
        const bool embeddedOpaque = (!material && mNode->renderMaterialTransparency == 0);
        const bool hasAlpha = (!embeddedOpaque && texEntry && texEntry->hasAlpha) ||
            mNode->blendMode != 0 || (material && material->transparency != 0) ||
            (!material && mNode->renderMaterialTransparency > 0) ||
            modulate.w < 0.999f;

        DrawEntry entry;
        entry.node           = mNode;
        entry.gpuBuf         = mNode->gpuBuffer;
        entry.model          = model;
        entry.modulate       = modulate;
        entry.texEntry       = texEntry;
        entry.flippedWinding = mNode->cachedFlippedWinding;
        if (skinState) {
            Vec3 center = mesh->localCenter;
            float localRad = mesh->localRadius;
            if (skinState->poseBoundsValid) {
                center = (skinState->poseLower + skinState->poseUpper) * 0.5f;
                localRad = (skinState->poseUpper - skinState->poseLower).length() * 0.5f;
            } else if (!skinState->vertices.empty()) {
                center = (skinState->boundsMin + skinState->boundsMax) * 0.5f;
                localRad = (skinState->boundsMax - skinState->boundsMin).length() * 0.5f;
            }
            const Vec4 worldCenter = mat4_transformVec4(model, {center.x, center.y, center.z, 1.0f});
            const float ax2 = model.m[0]*model.m[0] + model.m[1]*model.m[1] + model.m[2]*model.m[2];
            const float ay2 = model.m[4]*model.m[4] + model.m[5]*model.m[5] + model.m[6]*model.m[6];
            const float az2 = model.m[8]*model.m[8] + model.m[9]*model.m[9] + model.m[10]*model.m[10];
            entry.lightCenter = {worldCenter.x, worldCenter.y, worldCenter.z};
            entry.lightRadius = localRad * std::sqrt(std::max(ax2, std::max(ay2, az2)));
        } else {
            entry.lightCenter = mNode->cachedWorldCenter;
            entry.lightRadius = mNode->cachedWorldRadius;
        }
        entry.depth = cDepth;
#if OPENBR_AUTO_PLAY
        if(mNode->name=="shotgun cut segment" && modulate.w>.02f && modulate.w<.98f) {
            static float previous=-1;
            if(std::abs(modulate.w-previous)>.2f) { previous=modulate.w;
                WHBLogPrintf("[Draw check] barrel alpha=%.3f alphaPass=%d static=%d texture=%s",modulate.w,hasAlpha,mNode->inStaticRenderBatch,texName.c_str()); }
        }
        if((mNode->name=="button mesh_a" || mNode->name=="release form1_003" || mNode->name=="baseplate main")) {
            static int probeCnt[3]={0,0,0};
            int idx = (mNode->name=="button mesh_a") ? 0 : (mNode->name=="release form1_003" ? 1 : 2);
            if (probeCnt[idx] < 3 && (probeCnt[idx] == 0 || mNode->getGlobalTransformCached().m[12] > -13.0f)) {
                ++probeCnt[idx];
                const Mat4& pm = model;
                const Mat4 inv = mat4_affineInverse(pm);
                Vec3 wn{inv.m[1], inv.m[5], inv.m[9]};
                wn = wn.normalize();
                const float det = pm.m[0]*(pm.m[5]*pm.m[10]-pm.m[6]*pm.m[9]) - pm.m[4]*(pm.m[1]*pm.m[10]-pm.m[2]*pm.m[9]) + pm.m[8]*(pm.m[1]*pm.m[6]-pm.m[2]*pm.m[5]);
                WHBLogPrintf("[KB probe] %s pos=(%.3f,%.3f,%.3f) colY=(%.3f,%.3f,%.3f) wn=(%.3f,%.3f,%.3f) det=%.5f flip=%d cull=%d flt=%d layer=%u static=%d tex=%s bound=%s mod=(%.2f,%.2f,%.2f,%.2f)",
                    mNode->name.c_str(), pm.m[12], pm.m[13], pm.m[14], pm.m[4], pm.m[5], pm.m[6],
                    wn.x, wn.y, wn.z, det, (int)entry.flippedWinding, mNode->renderCullMode, mNode->renderTextureFilter,
                    mNode->renderLayerMask, (int)mNode->inStaticRenderBatch, texName.c_str(),
                    (texEntry ? texEntry->debugName.c_str() : "null"), modulate.x, modulate.y, modulate.z, modulate.w);
            }
        }
#endif
        entry.hasAlpha = hasAlpha;
        entry.additiveBlend = (mNode->blendMode == 1);
        entry.emissiveUnshaded = emissiveUnshaded;
        if (hasAlpha) alphaList_.push_back(entry);
        else opaqueList_.push_back(entry);
    };

    if (node == currentScene.get()) {
        ensureFlatNodeCache();
        const FlatMeshTreeEntry* const entries = flatMeshTree_.data();
        const uint32_t count = static_cast<uint32_t>(flatMeshTree_.size());
        for (uint32_t i = 0; i < count; ) {
            const auto& e = entries[i];
            if (!e.node->isRenderVisible()) {
                i = e.skipIndex;
                continue;
            }
            if (e.isMesh) {
                processMeshNode(static_cast<MeshNode*>(e.node));
            }
            ++i;
        }
        return;
    }

    if (node->isMeshNode()) {
        processMeshNode(static_cast<MeshNode*>(node));
    }
    for (auto& child : node->children) {
        collectMeshes(child.get(), view, fc, camCullMask);
    }
}

inline void SceneManager::processNode(Node* node, float dt) {
    if (!node->visible) return;
    node->process(dt);
    for (auto& child : node->children) processNode(child.get(), dt);
}

inline void SceneManager::cleanupDeletedNodes(Node* node) {
    auto& kids = node->children;
    bool removedStaticNode = false;
    kids.erase(std::remove_if(kids.begin(), kids.end(),
        [&](const std::unique_ptr<Node>& c) {
            if (!c->isQueuedForDeletion) {
                return false;
            }
            removedStaticNode = true;
            return true;
        }),
        kids.end());
    if (removedStaticNode) {
        staticBatchMembershipDirty_ = true;
    }
    for (auto& child : kids) cleanupDeletedNodes(child.get());
}

inline void SceneManager::update(float dt) {
    if (!pendingScene.empty()) {
        currentScene = std::make_unique<Node>();
        currentScene->name = pendingScene;
        currentScene->ready();
        pendingScene.clear();
        activeCamera = nullptr;
        if (gfx_) gfx_->releaseAllGPUBuffers(); // free stale buffers for old scene
        neutralMeshes_.clear();
        staticOpaqueBatches_.clear();
        staticBatchSceneRoot_ = nullptr;
        staticOpaqueBatchesDirty_ = true;
        staticBatchGeneration_ = 0;
        clearFlatNodeCache();
    }
    if (currentScene) {
        ensureFlatNodeCache();
        for (Node* n : flatProcessNodes_) {
            if (n->is_visible_in_tree()) n->process(dt);
        }
        if (Node::hasQueuedDeletions()) {
            cleanupDeletedNodes(currentScene.get());
            Node::clearQueuedDeletions();
            Node::notifyTopologyChanged();
        }
    }
}

// ── Render helpers ────────────────────────────────────────────────────────────

inline void SceneManager::captureStaticSceneState() {
    if (!currentScene) {
        return;
    }
    currentScene->captureStaticBaseline();
    staticOpaqueBatchesDirty_ = true;
}

inline void SceneManager::uploadActiveLights(const Mat4& view) {
    if (!gfx_) return;

    const bool enabled = lightingEnabled_;
    if (!enabled) {
        gfx_->setSceneLights(nullptr, 0, lightAmbient_, lightExposure_, false);
        return;
    }

    // Use the actual display view, including MP cinematics and personal cameras.
    const Mat4 cameraWorld=mat4_affineInverse(view);
    const Vec3 camPos{cameraWorld.m[12],cameraWorld.m[13],cameraWorld.m[14]};

    const int total = static_cast<int>(sceneLights_.size());
    const int cap = GX2Renderer::kMaxSceneLights;
    // Score each light by its approximate influence at the camera: brightness (abs, so the
    // subtractive lamp still counts) weighted by how far into its range the camera sits. This
    // keeps the broad room-fill lamps (high energy, large range) — which actually light the
    // table/dealer — instead of grabbing whichever small item lamp is physically nearest.
    auto score = [&](int i) -> float {
        const GX2Renderer::SceneLight& L = sceneLights_[i];
        const float dx = L.position[0] - camPos.x;
        const float dy = L.position[1] - camPos.y;
        const float dz = L.position[2] - camPos.z;
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        const float range = (L.invRange > 0.0f) ? (1.0f / L.invRange) : 5.0f;
        const float reach = L.invRange < 0 ? 1.0f : std::max(0.0f, 1.0f - dist / range);
        const float lum = 0.3f * std::fabs(L.color[0]) +
                          0.6f * std::fabs(L.color[1]) +
                          0.1f * std::fabs(L.color[2]);
        return lum * reach;
    };

    std::vector<int> idx(total);
    for (int i = 0; i < total; ++i) idx[i] = i;
    if (total > cap) {
        std::partial_sort(idx.begin(), idx.begin() + cap, idx.end(),
            [&](int a, int b) { return score(a) > score(b); });
    }

    const int count = std::min(total, cap);
    GX2Renderer::SceneLight active[GX2Renderer::kMaxSceneLights];
    bool allFullMask = true;
    for (int i = 0; i < count; ++i) {
        active[i] = sceneLights_[idx[i]];
        if (active[i].cullMask != 0xFFFFFFFFu) allFullMask = false;
    }
    gfx_->setSceneLights(active, count, lightAmbient_, lightExposure_, true, allFullMask);
}

inline void SceneManager::uploadObjectLights(Vec3 center,uint32_t mask,float radius) {
    if (!perObjectLighting_) return;
    const size_t nLights = sceneLights_.size();

    // Fast path: collect all lights reaching the object first. When <= kMaxSceneLights
    // pass (true for >95% of scene objects), skip std::sqrt()/std::pow() ranking completely!
    size_t passIdx[64];
    size_t passCount = 0;
    bool overflowPass = false;
    for (size_t i = 0; i < nLights; ++i) {
        const auto& light = sceneLights_[i];
        if (!(light.cullMask & mask)) continue;
        if (light.invRange >= 0.0f) {
            const float dx = light.position[0] - center.x;
            const float dy = light.position[1] - center.y;
            const float dz = light.position[2] - center.z;
            const float distSq = dx * dx + dy * dy + dz * dz;
            const float maxReach = light.range + radius;
            if (distSq >= maxReach * maxReach) continue;
        }
        if (passCount < 64u) {
            passIdx[passCount++] = i;
        } else {
            overflowPass = true;
            break;
        }
    }

    std::array<size_t, GX2Renderer::kMaxSceneLights> chosen{};
    size_t count = 0;
    if (!overflowPass && passCount <= GX2Renderer::kMaxSceneLights) {
        count = passCount;
        for (size_t i = 0; i < count; ++i) chosen[i] = passIdx[i];
    } else {
        struct Candidate { float score; size_t index; };
        std::array<Candidate, GX2Renderer::kMaxSceneLights> best{};
        const size_t limit = overflowPass ? nLights : passCount;
        for (size_t k = 0; k < limit; ++k) {
            const size_t i = overflowPass ? k : passIdx[k];
            const auto& light = sceneLights_[i];
            if (overflowPass && !(light.cullMask & mask)) continue;
            float score = 0.0f;
            const float brightness = sceneLightBrightness_[i];
            if (light.invRange < 0.0f) {
                score = brightness;
            } else {
                const float dx = light.position[0] - center.x;
                const float dy = light.position[1] - center.y;
                const float dz = light.position[2] - center.z;
                const float distSq = dx * dx + dy * dy + dz * dz;
                const float maxReach = light.range + radius;
                if (distSq >= maxReach * maxReach) continue;
                const float distance = std::max(0.0f, std::sqrt(distSq) - radius);
                const float x = distance * light.invRange;
                if (x >= 1.0f) continue;
                const float x2 = x * x;
                const float window = 1.0f - x2 * x2;
                const float d = std::max(distance, 0.1f);
                const float divisor = (light.attenuation == 1.0f) ? d
                                    : (light.attenuation == 2.0f) ? (d * d)
                                    : std::pow(d, light.attenuation);
                score = brightness * window * window / divisor;
            }
            if (count == best.size() && score <= best[count - 1].score) continue;
            size_t position = 0;
            while (position < count && best[position].score >= score) ++position;
            const size_t next = std::min(count + 1, best.size());
            for (size_t j = next - 1; j > position; --j) best[j] = best[j - 1];
            best[position] = {score, i};
            count = next;
        }
        for (size_t i = 0; i < count; ++i) chosen[i] = best[i].index;
        // Sort ascending by light index so identical light subsets always share one UBO cache entry.
        std::sort(chosen.begin(), chosen.begin() + count);
    }

    if (lightBlockEpoch_ != gfx_->uniformBlockEpoch()) {
        resetLightCache();
        lightBlockEpoch_ = gfx_->uniformBlockEpoch();
    }
    const bool canPackKey = (nLights < 255u);
    uint64_t key = 0u;
    if (canPackKey) {
        for (size_t i = 0; i < count; ++i) {
            key |= static_cast<uint64_t>(chosen[i] + 1u) << (i * 8u);
        }
        if (const LightCacheEntry* cached = findLightCache(key)) {
            gfx_->reuseSceneLightBlock(cached->block, cached->profile);
            return;
        }
    }
    GX2Renderer::SceneLight active[GX2Renderer::kMaxSceneLights];
    for (size_t i = 0; i < count; ++i) active[i] = sceneLights_[chosen[i]];
    gfx_->setSceneLights(active, static_cast<int>(count), lightAmbient_, lightExposure_, lightingEnabled_, /*prefilteredByMask=*/true);
    if (canPackKey) {
        insertLightCache(key, gfx_->sceneLightBlock(), gfx_->sceneLightProfile());
    }
}

inline void SceneManager::drawOpaquePass(const Mat4& view, const Mat4& proj,
                                         const FrustumCache& fc, uint32_t camCullMask) {
    const Mat4 viewProj = mat4_multiply(proj, view);

    // Bind the per-frame light set for the pixel stage (both TV and DRC passes).
    if (gfx_) gfx_->bindSceneLights();

    const bool frontToBack = gfx_ && gfx_->isHwDepthActive();
    const float tx = fc.tanHalf * fc.aspect;
    const Mat4 idMat = Mat4::identity();
    static const Vec4 kWhiteMod{1.0f, 1.0f, 1.0f, 1.0f};
    const float* vm = view.m;

    // Phase 1 (CPU): cull static batches + pre-upload all light & mesh UBOs in one
    // contiguous slice. If the uniform ring wraps mid-pass, cleanly retry once from
    // the fresh epoch so neither meshUBO nor lightUBO can ever hold a stale pointer.
    for (int attempt = 0; attempt < 2; ++attempt) {
        preparedDraws_.clear();
        preparedDraws_.reserve(staticOpaqueBatches_.size() + opaqueList_.size());
        const uint32_t uboStart = gfx_->uniformBlockCursor();
        const uint32_t epochStart = gfx_->uniformBlockEpoch();
        gfx_->setDeferUniformFlush(true);

        void* staticBatchMeshUBO = nullptr;

        for (const StaticOpaqueBatch& batch : staticOpaqueBatches_) {
            if (!batch.gpuBuf || (batch.layerMask & camCullMask) == 0u) {
                continue;
            }
            const float bx = batch.worldCenter.x, by = batch.worldCenter.y, bz = batch.worldCenter.z;
            const float cx = vm[0]*bx + vm[4]*by + vm[8]*bz  + vm[12];
            const float cy = vm[1]*bx + vm[5]*by + vm[9]*bz  + vm[13];
            const float cz = vm[2]*bx + vm[6]*by + vm[10]*bz + vm[14];
            const float z = -cz, r = batch.radius;
            if (batch.visibilityRangeEnd > 0.0f) {
                const float maxDist = batch.visibilityRangeEnd + r;
                if (cx*cx + cy*cy + cz*cz > maxDist * maxDist) continue;
            }
            if (z + r < fc.nearClip || z - r > fc.farClip ||
                std::abs(cx) > z * tx + r * fc.padScaleX ||
                std::abs(cy) > z * fc.tanHalf + r * fc.padScaleY) continue;
            uploadObjectLights(batch.worldCenter, batch.layerMask, batch.radius);
            if (!staticBatchMeshUBO || gfx_->uniformBlockEpoch() != epochStart) {
                staticBatchMeshUBO = gfx_->uploadMeshUniformBlock(viewProj, idMat, kWhiteMod);
            }
            PreparedDraw d;
            d.debugName      = batch.members.debugName();
            d.gpuBuf         = batch.gpuBuf.get();
            d.meshUBO        = staticBatchMeshUBO;
            d.lightUBO       = gfx_->sceneLightBlock();
            d.lightProfile   = gfx_->sceneLightProfile();
            d.texEntry       = batch.texEntry;
            d.sortDepth      = z;
            d.layerMask      = batch.layerMask;
            d.cullMode       = batch.cullMode;
            d.textureFilter  = static_cast<uint8_t>(batch.textureFilter);
            d.hasAlpha       = false;
            d.unshaded       = batch.unshaded;
            d.flippedWinding = false;
            preparedDraws_.push_back(d);
        }

        for (const DrawEntry& e : opaqueList_) {
            uploadObjectLights(e.lightCenter, e.node->renderLayerMask, e.lightRadius);
            const Mat4 mvp = mat4_multiply(viewProj, e.model);
            PreparedDraw d;
            d.debugName      = e.node->name.c_str();
            d.gpuBuf         = e.gpuBuf;
            d.meshUBO        = gfx_->uploadMeshUniformBlock(mvp, e.model, e.modulate);
            d.lightUBO       = gfx_->sceneLightBlock();
            d.lightProfile   = gfx_->sceneLightProfile();
            d.texEntry       = e.texEntry;
            d.sortDepth      = e.depth;
            d.layerMask      = e.node->renderLayerMask;
            d.cullMode       = static_cast<uint8_t>(e.node->renderCullMode);
            d.textureFilter  = static_cast<uint8_t>(e.node->renderTextureFilter);
            d.hasAlpha       = false;
            d.unshaded       = (e.node->renderShadingMode == 0) || e.emissiveUnshaded;
            d.flippedWinding = e.flippedWinding;
            preparedDraws_.push_back(d);
        }

        gfx_->setDeferUniformFlush(false);
        if (gfx_->uniformBlockEpoch() != epochStart && attempt == 0) {
            continue;
        }
        gfx_->flushUniformBlockRange(uboStart);
        break;
    }

    // Coarse 5-band front-to-back depth bucketing + state sorting inside each band:
    // preserves Early-Z/Hi-Z occlusion (FP -> table -> room -> club -> exterior) while
    // minimizing GX2 shader, light UBO, texture, sampler, cull, and mesh UBO switches.
    if (frontToBack) {
        auto depthBand = [](float z) -> uint8_t {
            if (z < 1.5f) return 0u;
            if (z < 4.5f) return 1u;
            if (z < 15.0f) return 2u;
            if (z < 40.0f) return 3u;
            return 4u;
        };
        std::sort(preparedDraws_.begin(), preparedDraws_.end(),
            [&](const PreparedDraw& a, const PreparedDraw& b) {
                const uint8_t ba = depthBand(a.sortDepth), bb = depthBand(b.sortDepth);
                if (ba != bb) return ba < bb;
                const uint8_t sa = a.unshaded ? 0u : static_cast<uint8_t>(1u + static_cast<uint8_t>(a.lightProfile));
                const uint8_t sb = b.unshaded ? 0u : static_cast<uint8_t>(1u + static_cast<uint8_t>(b.lightProfile));
                if (sa != sb) return sa < sb;
                if (a.lightUBO != b.lightUBO) return a.lightUBO < b.lightUBO;
                if (a.texEntry != b.texEntry) return a.texEntry < b.texEntry;
                if (a.textureFilter != b.textureFilter) return a.textureFilter < b.textureFilter;
                const uint8_t ca = static_cast<uint8_t>((a.cullMode << 1) | (a.flippedWinding ? 1u : 0u));
                const uint8_t cb = static_cast<uint8_t>((b.cullMode << 1) | (b.flippedWinding ? 1u : 0u));
                if (ca != cb) return ca < cb;
                if (a.meshUBO != b.meshUBO) return a.meshUBO < b.meshUBO;
                return a.sortDepth < b.sortDepth;
            });
    } else {
        std::sort(preparedDraws_.begin(), preparedDraws_.end(),
            [](const PreparedDraw& a, const PreparedDraw& b) {
                return a.sortDepth > b.sortDepth;
            });
    }

    // Phase 2 (GPU): emit draw calls with zero per-draw GX2Invalidate stalls.
    for (const PreparedDraw& d : preparedDraws_) {
        gfx_->setGpuDrawLabel(d.debugName);
        if (perObjectLighting_ && d.lightUBO) gfx_->reuseSceneLightBlock(d.lightUBO, d.lightProfile);
        gfx_->drawMesh(d.gpuBuf, idMat, idMat, kWhiteMod, d.texEntry,
                       false, false, d.unshaded, false, d.layerMask, d.cullMode,
                       d.meshUBO, false, d.textureFilter,
                       nullptr, d.lightProfile, d.flippedWinding ? 1 : 0);
    }
}

inline void SceneManager::drawAlphaPass(const Mat4& view, const Mat4& proj) {
    if (alphaList_.empty()) return;
    const Mat4 viewProj = mat4_multiply(proj, view);
    const Mat4 idMat = Mat4::identity();
    static const Vec4 kWhiteMod{1.0f, 1.0f, 1.0f, 1.0f};

    std::sort(alphaList_.begin(), alphaList_.end(),
        [](const DrawEntry& a, const DrawEntry& b) { return a.depth > b.depth; });

    for (int attempt = 0; attempt < 2; ++attempt) {
        preparedDraws_.clear();
        preparedDraws_.reserve(alphaList_.size());
        const uint32_t uboStart = gfx_->uniformBlockCursor();
        const uint32_t epochStart = gfx_->uniformBlockEpoch();
        gfx_->setDeferUniformFlush(true);

        for (const DrawEntry& e : alphaList_) {
            uploadObjectLights(e.lightCenter, e.node->renderLayerMask, e.lightRadius);
            const Mat4 mvp = mat4_multiply(viewProj, e.model);
            PreparedDraw d;
            d.debugName       = e.node->name.c_str();
            d.gpuBuf          = e.gpuBuf;
            d.meshUBO         = gfx_->uploadMeshUniformBlock(mvp, e.model, e.modulate);
            d.lightUBO        = gfx_->sceneLightBlock();
            d.lightProfile    = gfx_->sceneLightProfile();
            d.texEntry        = e.texEntry;
            d.sortDepth       = e.depth;
            d.layerMask       = e.node->renderLayerMask;
            d.cullMode        = static_cast<uint8_t>(e.node->renderCullMode);
            d.textureFilter   = static_cast<uint8_t>(e.node->renderTextureFilter);
            d.hasAlpha        = true;
            if (const auto* material = e.node->activeMaterial()) d.alphaDepthWrite = (material->depth_draw_mode == 1);
            d.additiveBlend   = e.additiveBlend;
            d.unshaded        = (e.node->renderShadingMode == 0) || e.emissiveUnshaded;
            d.flippedWinding  = e.flippedWinding;
            preparedDraws_.push_back(d);
        }

        gfx_->setDeferUniformFlush(false);
        if (gfx_->uniformBlockEpoch() != epochStart && attempt == 0) {
            continue;
        }
        gfx_->flushUniformBlockRange(uboStart);
        break;
    }

    for (const PreparedDraw& d : preparedDraws_) {
        gfx_->setGpuDrawLabel(d.debugName);
        if (perObjectLighting_ && d.lightUBO) gfx_->reuseSceneLightBlock(d.lightUBO, d.lightProfile);
        gfx_->drawMesh(d.gpuBuf, idMat, idMat, kWhiteMod, d.texEntry,
                       true, d.additiveBlend, d.unshaded, false, d.layerMask, d.cullMode,
                       d.meshUBO, d.alphaDepthWrite, d.textureFilter,
                       nullptr, d.lightProfile, d.flippedWinding ? 1 : 0);
    }
}

inline void SceneManager::renderLabels3D(Node* node, const Mat4& viewProj) {
    if (!node || !uiRenderer) return;
    auto drawOneLabel = [&](Node* lbl) {
        const auto& ui = lbl->ui;
        std::string caption = localization::translate(scriptTextEnabled ? lbl->text : ui.text);
        if (lbl->max_lines_visible >= 0) {
            size_t end=0; int lines=0;
            while (end<caption.size() && lines<lbl->max_lines_visible) if (caption[end++]=='\n') ++lines;
            caption.resize(end);
        }
        if (scriptTextEnabled && (lbl->visible_characters >= 0 || lbl->visible_ratio < 1)) {
            size_t chars=0;
            for (unsigned char c : caption) if ((c&0xc0)!=0x80) ++chars;
            size_t count = lbl->visible_characters >= 0
                ? std::min(chars, static_cast<size_t>(lbl->visible_characters))
                : static_cast<size_t>(chars * std::clamp(lbl->visible_ratio, 0.0f, 1.0f));
            size_t offset=0, seen=0;
            while (offset<caption.size()) { if ((static_cast<unsigned char>(caption[offset])&0xc0)!=0x80 && seen++==count) break; ++offset; }
            caption.resize(offset);
        }
        Vec4 tint = computeModulate(*lbl);
        tint.x *= ui.fontColor.x; tint.y *= ui.fontColor.y; tint.z *= ui.fontColor.z;
        tint.w = std::clamp(tint.w * ui.fontColor.w * (1.0f - std::clamp(lbl->transparency, 0.0f, 1.0f)), 0.0f, 1.0f);
#if OPENBR_AUTO_PLAY
        if(lbl->name.find("letter_signed_joined_0")!=std::string::npos && !caption.empty()) {
            static unsigned count=0;
            if(count++<3) WHBLogPrintf("[Draw check] signature='%s' tint=(%.2f,%.2f,%.2f,%.2f) font=%s size=%d lines=%d ratio=%.2f",
                caption.c_str(),tint.x,tint.y,tint.z,tint.w,ui.fontResourcePath.c_str(),ui.fontSize,lbl->max_lines_visible,lbl->visible_ratio);
        }
        if(lbl->name=="text dealer" || lbl->name=="text you") {
            static float prevA[2]={-1.f,-1.f};
            int li = (lbl->name=="text dealer") ? 0 : 1;
            if (std::fabs(tint.w - prevA[li]) > 0.05f || (tint.w > 0.5f && prevA[li] <= 0.5f)) {
                prevA[li] = tint.w;
                const Mat4& lm = lbl->getGlobalTransformCached();
                WHBLogPrintf("[Label3D probe] %s caption='%s' vis=%d transp=%.3f modA=%.3f tint=(%.2f,%.2f,%.2f,%.2f) font=%s sz=%d px=%.4f pos=(%.2f,%.2f,%.2f) shaded=%d noDepth=%d",
                    lbl->name.c_str(), caption.c_str(), (int)lbl->visible, lbl->transparency, lbl->modulateColor.w,
                    tint.x, tint.y, tint.z, tint.w, ui.fontResourcePath.c_str(), ui.fontSize, ui.pixelSize,
                    lm.m[12], lm.m[13], lm.m[14], (int)ui.textShaded, (int)ui.textNoDepthTest);
            }
        }
#endif
        uiRenderer->drawText3D(caption, lbl->getGlobalTransformCached(), viewProj, tint,
            ui.fontResourcePath, ui.fontSize, ui.pixelSize, ui.horizontalAlignment,
            ui.verticalAlignment, ui.lineSpacing, ui.textShaded, ui.textNoDepthTest);
    };
    if (node == currentScene.get()) {
        ensureFlatNodeCache();
        for (Node* lbl : flatLabel3DNodes_) {
            bool vis = true;
            for (const Node* cur = lbl; cur; cur = cur->parent) {
                if (!cur->isRenderVisible()) { vis = false; break; }
            }
            if (vis) drawOneLabel(lbl);
        }
        return;
    }
    if (!node->isRenderVisible() || !node->hasLabel3DSubtree) return;
    if (node->ui.typeName == "Label3D") drawOneLabel(node);
    for (auto& child : node->children) renderLabels3D(child.get(), viewProj);
}

inline void SceneManager::renderTV(const Mat4& view, const Mat4& proj, float fov, float nearClip, float farClip) {
    skinViewIndex_=0;
    if (!currentScene || !activeCamera) return;
    OSTime perfStage=OSGetTime();
    auto stage=[&](unsigned i) { const OSTime now=OSGetTime(); renderCpuMS[i]=double(OSTicksToMicroseconds(now-perfStage))/1000.; perfStage=now; };
    // beginFrame waited for this page before any of its allocations are reused.
    retiredStaticBatches_[gfx_->resourceFrameSlot()].clear();
    resetLightCache();

    ensureFlatNodeCache();
    for (Node* n : flatFollowBoneNodes_) {
        if (n->followBone) n->setGlobalTransform(n->followBone->getGlobalTransformCached());
    }
    for (MeshNode* m : flatMeshNodes_) {
        if (!m->propertiesInitialized || (m->inStaticRenderBatch && m->isRuntimeStatic())) {
            m->refreshRuntimeProperties();
        }
    }
    stage(0);
    if (staticBatchSceneRoot_ != currentScene.get()) {
        staticOpaqueBatches_.clear();
        staticBatchSceneRoot_ = currentScene.get();
        staticOpaqueBatchesDirty_ = true;
        staticBatchGeneration_ = 0;
    }
    if (staticOpaqueBatchesDirty_) {
        rebuildStaticOpaqueBatches();
    } else if (staticBatchMembershipDirty_ ||
               staticBatchGeneration_ != Node::getStaticBatchMutationGeneration()) {
        auto& retired=retiredStaticBatches_[gfx_->resourceFrameSlot()];
        auto removed=std::remove_if(staticOpaqueBatches_.begin(),staticOpaqueBatches_.end(),
            [&](StaticOpaqueBatch& batch) {
                if (batch.members.unchanged()) return false;
                batch.members.detach();
                retired.push_back(std::move(batch));
                return true;
            });
        staticOpaqueBatches_.erase(removed,staticOpaqueBatches_.end());
        staticBatchGeneration_=Node::getStaticBatchMutationGeneration();
        staticBatchMembershipDirty_=false;
    }
    stage(1);

    opaqueList_.clear();
    alphaList_.clear();

    constexpr float kAspect = static_cast<float>(GX2Renderer::kTVWidth) /
                               GX2Renderer::kTVHeight;
    const FrustumCache fc = makeFrustumCache(fov>0 ? fov : activeCamera->fov, nearClip>0 ? nearClip : activeCamera->nearClip, farClip>0 ? farClip : activeCamera->farClip, kAspect);
    collectMeshes(currentScene.get(), view, fc, activeCamera->cullMask);
    stage(2);
    if (!perObjectLighting_) uploadActiveLights(view);   // once per frame; DRC reuses the same light set
    drawOpaquePass(view, proj, fc, activeCamera->cullMask);
    if (!gfx_->validateGpuStage("opaque meshes")) return;
    if (drawSkyBackground && gfx_ && gfx_->isHwDepthActive()) drawSkyBackground(view,proj);
    if (!gfx_->validateGpuStage("sky")) return;
    drawAlphaPass(view, proj);
    if (!gfx_->validateGpuStage("alpha meshes")) return;
    stage(3);
    renderLabels3D(currentScene.get(), mat4_multiply(proj, view));
    stage(4);
}

inline void SceneManager::renderDRC(const Mat4& view, const Mat4& proj) {
    if (!currentScene || !activeCamera) return;
    const FrustumCache fc = makeFrustumCache(activeCamera->fov, activeCamera->nearClip, activeCamera->farClip, GX2Renderer::kDRCAspect);
    drawOpaquePass(view, proj, fc, activeCamera->cullMask);
    if (!gfx_->validateGpuStage("opaque meshes")) return;
    if (drawSkyBackground && gfx_ && gfx_->isHwDepthActive()) drawSkyBackground(view,proj);
    drawAlphaPass(view, proj);
    renderLabels3D(currentScene.get(), mat4_multiply(proj, view));
}

inline void SceneManager::renderDRCIndependent(const Mat4& view, const Mat4& proj,
                                                float fov, float nearClip, float farClip, uint32_t cullMask) {
    skinViewIndex_=1;
    if (!currentScene || !activeCamera) return;
    opaqueList_.clear();
    alphaList_.clear();
    const FrustumCache fc = makeFrustumCache(fov, nearClip, farClip, GX2Renderer::kDRCAspect);
    collectMeshes(currentScene.get(), view, fc, cullMask);
    drawOpaquePass(view, proj, fc, cullMask);
    if (drawSkyBackground && gfx_ && gfx_->isHwDepthActive()) drawSkyBackground(view,proj);
    drawAlphaPass(view, proj);
    renderLabels3D(currentScene.get(), mat4_multiply(proj, view));
}

// ── UI rendering ──────────────────────────────────────────────────────────────

inline bool SceneManager::isUnsupportedPostProcessNode(const Node* n) const {
    const Node* cur = n;
    while (cur) {
        if (cur->name == "post processing" || cur->name == "BackBufferCopy"
                || cur->name == "vhs bleed" || cur->name == "vhs grain"
                || cur->name == "rect vhs bleed" || cur->name == "rect vhs grain") {
            return true;
        }
        cur = cur->parent;
    }
    return false;
}

inline bool shouldRenderUiBehindParent(const Node* node) {
    if (!node || !node->parent) {
        return false;
    }
    return node->name == "viewblocker"
        && node->parent->name == "ratchet"
        && node->parent->parent
        && node->parent->parent->name == "viewblocker parent";
}

// Recursive helper that collects UI nodes and draws them.
inline void SceneManager::renderUiNode(Node* node,
                                        float tvW, float tvH) {
    if (!node || !node->isRenderVisible() || !node->hasUiSubtree) return;

    // Fast path: avoid heap allocation & stable_sort when children share the same z_index
    // (true for >99% of scene nodes).
    bool needsZSort = false;
    if (node->children.size() > 1) {
        const int firstZ = node->children[0]->ui.zIndex;
        for (size_t i = 1; i < node->children.size(); ++i) {
            if (node->children[i]->ui.zIndex != firstZ) {
                needsZSort = true;
                break;
            }
        }
    }

    std::vector<Node*> sortedKids;
    if (needsZSort) {
        sortedKids.reserve(node->children.size());
        for (auto& child : node->children) {
            sortedKids.push_back(child.get());
        }
        std::stable_sort(sortedKids.begin(), sortedKids.end(),
            [](const Node* a, const Node* b) { return a->ui.zIndex < b->ui.zIndex; });
        for (Node* child : sortedKids) {
            if (shouldRenderUiBehindParent(child)) {
                renderUiNode(child, tvW, tvH);
            }
        }
    } else {
        for (auto& child : node->children) {
            if (shouldRenderUiBehindParent(child.get())) {
                renderUiNode(child.get(), tvW, tvH);
            }
        }
    }

    if (node->ui.enabled && !isUnsupportedPostProcessNode(node)) {
        const auto& ui = node->ui;
        const std::string& rawText = scriptTextEnabled ? node->text : ui.text;
        std::string fullText = (!rawText.empty() && (ui.typeName == "Label" || ui.typeName == "Button"))
            ? localization::translate(rawText)
            : rawText;
        if (node->max_lines_visible >= 0) {
            size_t end=0; int lines=0;
            while (end<fullText.size() && lines<node->max_lines_visible) if (fullText[end++]=='\n') ++lines;
            fullText.resize(end);
            if (!fullText.empty() && fullText.back() == '\n') fullText.pop_back();
        }
        size_t visibleCharLimit = std::numeric_limits<size_t>::max();
        if (scriptTextEnabled && (node->visible_characters >= 0 || node->visible_ratio < 1)) {
            size_t chars=0;
            for (unsigned char c : fullText) if ((c & 0xc0) != 0x80) ++chars;
            visibleCharLimit = node->visible_characters >= 0
                ? std::min(chars, static_cast<size_t>(node->visible_characters))
                : static_cast<size_t>(chars * std::clamp(node->visible_ratio, 0.0f, 1.0f));
        }
        const std::string& labelText = fullText;
        Vec4 modulate  = computeModulate(*node);
        modulate.x *= ui.selfModulate.x;
        modulate.y *= ui.selfModulate.y;
        modulate.z *= ui.selfModulate.z;
        modulate.w *= ui.selfModulate.w;

        // Combine ui.color into modulate
        Vec4 col;
        col.x = ui.color.x * modulate.x;
        col.y = ui.color.y * modulate.y;
        col.z = ui.color.z * modulate.z;
        col.w = ui.color.w * modulate.w;

        const UiWorldRect rect = uiWorldRect(node);
        const float x = rect.left;
        const float y = rect.top;
        const float w = std::max(0.0f, rect.right - rect.left);
        const float h = std::max(0.0f, rect.bottom - rect.top);

        if (ui.typeName == "Label3D") {
            // Drawn in the depth-tested 3D pass.
        } else if (ui.typeName == "ColorRect" || ui.typeName == "Panel") {
            if (w > 0.0f && h > 0.0f) {
                gfx_->drawUIFilledRect(x, y, w, h, col);
            }
        } else if (ui.typeName == "NinePatchRect" && !ui.texturePath.empty() && w>0 && h>0) {
            GX2TextureEntry* tex=gfx_->textureCache.getOrLoad(ui.texturePath);
            if(tex) {
                const auto scale=uiWorldScale(node);
                const float ml=ui.patchMargins.x, mt=ui.patchMargins.y, mr=ui.patchMargins.z, mb=ui.patchMargins.w;
                const float tw=float(tex->texture.surface.width),th=float(tex->texture.surface.height);
                const float xs[]={x,x+std::min(w*.5f,ml*ui.patchScale*scale.x),x+w-std::min(w*.5f,mr*ui.patchScale*scale.x),x+w};
                const float ys[]={y,y+std::min(h*.5f,mt*ui.patchScale*scale.y),y+h-std::min(h*.5f,mb*ui.patchScale*scale.y),y+h};
                const float us[]={0,ml/tw,1-mr/tw,1}; const float vs[]={0,mt/th,1-mb/th,1};
                for(int row=0;row<3;++row) for(int column=0;column<3;++column) {
                    if(row==1 && column==1 && !ui.patchDrawCenter) continue;
                    if(xs[column+1]<=xs[column] || ys[row+1]<=ys[row]) continue;
                    gfx_->drawUITexturedRect(xs[column],ys[row],xs[column+1]-xs[column],ys[row+1]-ys[row],
                        us[column],vs[row],us[column+1],vs[row+1],tex,col,0,true);
                }
            }
        } else if (ui.typeName == "TextureRect" && (node->texture || !ui.texturePath.empty()) && w > 0 && h > 0) {
            const auto* texture = static_cast<CompressedTexture2D*>(node->texture);
            GX2TextureEntry* tex = gfx_->textureCache.getOrLoad(texture ? texture->sourcePath : ui.texturePath);
            if (tex) {
                gfx_->drawUITexturedRect(x, y, w, h,
                                         0.0f, 0.0f, 1.0f, 1.0f,
                                         tex, col, uiWorldRotation(node),
                                         /*bilinear=*/true);   // smooth logos/images (not pixelated)
            } else {
                gfx_->drawUIFilledRect(x, y, w, h, col);
            }
        } else if ((ui.typeName == "Label" || ui.typeName == "Button")
                   && !labelText.empty() && uiRenderer) {
            // Delegate text rendering to UIRenderer (font atlas via GX2TextureCache).
            // UIRenderer::drawText issues drawUITexturedRect calls per glyph.
            const Vec2 worldScale = uiWorldScale(node);
            Vec4 textCol;
            textCol.x = ui.fontColor.x * modulate.x;
            textCol.y = ui.fontColor.y * modulate.y;
            textCol.z = ui.fontColor.z * modulate.z;
            textCol.w = ui.fontColor.w * modulate.w;
            const SDL_Color sdlCol = {
                static_cast<uint8_t>(std::min(255.0f, textCol.x * 255.0f)),
                static_cast<uint8_t>(std::min(255.0f, textCol.y * 255.0f)),
                static_cast<uint8_t>(std::min(255.0f, textCol.z * 255.0f)),
                static_cast<uint8_t>(std::min(255.0f, textCol.w * 255.0f)),
            };
            const Vec2 textScale = {
                std::max(0.001f, std::fabs(worldScale.x)),
                std::max(0.001f, std::fabs(worldScale.y)),
            };

            // Split into lines so multiline labels center vertically by total block height
            // and align horizontally per line (matching Godot Label with VC_CHARS_AFTER_SHAPING).
            std::vector<std::string> lines;
            {
                size_t pos = 0;
                while (true) {
                    const size_t nl = labelText.find('\n', pos);
                    if (nl == std::string::npos) {
                        lines.push_back(labelText.substr(pos));
                        break;
                    }
                    lines.push_back(labelText.substr(pos, nl - pos));
                    pos = nl + 1;
                }
            }

            const int lh    = uiRenderer->lineHeight(ui.fontResourcePath,
                                                     ui.fontSize, textScale);
            const int totalH = static_cast<int>(lines.size()) * lh;
            const int rectW  = static_cast<int>(rect.right - rect.left);
            const int rectH  = static_cast<int>(rect.bottom - rect.top);

            // Vertical alignment: 0=TOP, 1=CENTER, 2=BOTTOM
            float textY = y;
            if (ui.verticalAlignment == 1) {         // CENTER
                textY = rect.top + (rectH - totalH) / 2.0f;
            } else if (ui.verticalAlignment == 2) {  // BOTTOM
                textY = rect.bottom - totalH;
            }

            size_t charsEmitted = 0;
            for (size_t li = 0; li < lines.size(); ++li) {
                const std::string& fullLine = lines[li];
                // Horizontal alignment: 0=LEFT, 1=CENTER, 2=RIGHT (computed on full line)
                float lineX = x;
                if (ui.horizontalAlignment == 1 || ui.horizontalAlignment == 2) {
                    const int tw = uiRenderer->textWidth(fullLine, textScale,
                                                         ui.fontResourcePath, ui.fontSize);
                    if (ui.horizontalAlignment == 1) {      // CENTER
                        lineX = rect.left + (rectW - tw) / 2.0f;
                    } else {                                  // RIGHT
                        lineX = rect.right - tw;
                    }
                }

                if (visibleCharLimit == std::numeric_limits<size_t>::max()) {
                    if (!fullLine.empty()) {
                        uiRenderer->drawText(fullLine, lineX, textY + static_cast<float>(li * lh),
                                             textScale, sdlCol,
                                             ui.fontResourcePath, ui.fontSize);
                    }
                } else {
                    if (charsEmitted >= visibleCharLimit) break;
                    const size_t avail = visibleCharLimit - charsEmitted;
                    size_t lineChars = 0;
                    size_t byteEnd = 0;
                    while (byteEnd < fullLine.size()) {
                        if ((static_cast<unsigned char>(fullLine[byteEnd]) & 0xc0) != 0x80) {
                            if (lineChars == avail) break;
                            ++lineChars;
                        }
                        ++byteEnd;
                    }
                    if (byteEnd > 0) {
                        uiRenderer->drawText(fullLine.substr(0, byteEnd), lineX,
                                             textY + static_cast<float>(li * lh),
                                             textScale, sdlCol,
                                             ui.fontResourcePath, ui.fontSize);
                    }
                    charsEmitted += lineChars + 1; // +1 for the newline separator
                }
            }
        }
    }

    if (needsZSort) {
        for (Node* child : sortedKids) {
            if (shouldRenderUiBehindParent(child)) continue;
            renderUiNode(child, tvW, tvH);
        }
    } else {
        for (auto& child : node->children) {
            if (shouldRenderUiBehindParent(child.get())) continue;
            renderUiNode(child.get(), tvW, tvH);
        }
    }
}

inline void SceneManager::renderUiTV() {
    if (!currentScene) return;
    renderUiNode(currentScene.get(),
                 static_cast<float>(GX2Renderer::kTVWidth),
                 static_cast<float>(GX2Renderer::kTVHeight));
}

inline void SceneManager::renderUiDRC() {
    if (!currentScene) return;
    renderUiNode(currentScene.get(),
                 static_cast<float>(GX2Renderer::kDRCWidth),
                 static_cast<float>(GX2Renderer::kDRCHeight));
}
