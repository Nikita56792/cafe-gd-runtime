#pragma once
#include "node.h"
#include "camera_projection.h"
#include "../content/skin_loader.h"
#include <cstdint>

// ─── Vertex ───────────────────────────────────────────────────────────────────
// Layout must exactly match the GX2 fetch-shader attribute declarations in
// gx2_renderer.h / mesh.vert.  Do NOT reorder or insert fields without
// updating the GX2 attrib stream setup.
//
//   offset  0 : position xyz   — float32×3  = 12 bytes
//   offset 12 : uv xy          — float32×2  =  8 bytes
//   offset 20 : normal xyz     — float32×3  = 12 bytes
//   offset 32 : color rgba     — uint8×4    =  4 bytes
//   stride  36 bytes
struct Vertex {
    Vec3    pos;        // model-space position
    Vec2    uv;
    Vec3    normal;
    uint8_t color[4];  // RGBA8, mapped to [0,1] by GX2_ATTRIB_FORMAT_UNORM_8_8_8_8
};
static_assert(sizeof(Vertex) == 36, "Vertex struct size changed — update GX2 attrib offsets");

// ─── SkinnedVertex (GPU vertex skinning, 4 influences) ────────────────────────
//   offset  0 : position xyz   — FLOAT_32_32_32
//   offset 12 : uv xy          — FLOAT_32_32
//   offset 20 : normal xyz     — FLOAT_32_32_32
//   offset 32 : color rgba     — UNORM_8_8_8_8
//   offset 36 : joints[4]      — FLOAT_32_32_32_32 (exact bone indices 0..31)
//   offset 52 : weights[4]     — FLOAT_32_32_32_32
//   stride  68 bytes
struct SkinnedVertex {
    Vec3    pos;
    Vec2    uv;
    Vec3    normal;
    uint8_t color[4];
    float   joints[4];
    float   weights[4];
};
static_assert(sizeof(SkinnedVertex) == 68, "SkinnedVertex struct size changed — update GX2 attrib offsets");

// ─── Mesh ─────────────────────────────────────────────────────────────────────
struct Mesh {
    std::vector<Vertex>   vertices;
    std::vector<uint16_t> indices;
    std::string           textureName; // empty → untextured
    Vec3                  aabbMin = {0.0f, 0.0f, 0.0f};
    Vec3                  aabbMax = {0.0f, 0.0f, 0.0f};
    Vec3                  localCenter = {0.0f, 0.0f, 0.0f};
    float                 localRadius = 0.0f;
    bool                  hasBounds = false;
    bool                  allWhiteVertices = false;
};

// Forward declaration — avoids pulling <gfx/mesh_gpu_buffer.h> into all consumers.
struct MeshGPUBuffer;
struct GX2TextureEntry;

// ─── MeshNode ─────────────────────────────────────────────────────────────────
class MeshNode : public Node {
public:
    std::shared_ptr<content::SkinData> skinData;
    std::vector<Node*> skinBones;
    std::vector<Mat4> skinBindPoses;
    Mesh*           mesh              = nullptr;
    uint32_t        renderLayerMask   = 1u;
    std::string     overrideTexturePath; // baseName.bmp from material_override albedo
    int renderCullMode=2, renderShadingMode=1, renderTextureFilter=3, renderMaterialTransparency=-1;
    int             blendMode         = 0;  // Godot StandardMaterial3D blend_mode

    // Persistent GX2 GPU buffer & cached texture lookup for this mesh.
    // Populated on first render; avoids per-frame unordered_map<std::string> lookups.
    MeshGPUBuffer*   gpuBuffer = nullptr;
    GX2TextureEntry* cachedTexEntry = nullptr;
    std::string      cachedTexKey;
    bool             cachedTexResolved = false;

    // Cached world bounding sphere + winding sign keyed by transformVersion.
    uint32_t         cachedBoundsVer = 0u;
    const Mesh*      cachedBoundsMesh = nullptr;
    Vec3             cachedWorldCenter{};
    float            cachedWorldRadius = 0.0f;
    bool             cachedFlippedWinding = false;
    void*            cachedSkinState[2] = {nullptr, nullptr};
    uint32_t         cachedSkinStateEpoch = 0u;
    Node*            skinSkeletonRoot = nullptr;
    Node*            skinBonesRoot = nullptr;
    uint8_t          skinLocalCacheSafe = 0u; // 0=unchecked, 1=skeleton-local safe, 2=world fallback
    bool             isDistantDancerMesh = false;
    uint32_t         dancerStaggerId = 0u;

    void set_layer_mask(int mask) override {
        renderLayerMask = static_cast<uint32_t>(mask); Node::set_layer_mask(mask);
    }
    void set_layer_mask_value(int layer, bool enabled) override {
        if (layer < 1 || layer > 32) return;
        const uint32_t bit = 1u << (layer - 1);
        renderLayerMask = enabled ? renderLayerMask | bit : renderLayerMask & ~bit;
        Node::set_layer_mask_value(layer, enabled);
    }
    bool propertiesInitialized = false;
    StandardMaterial3D* lastMaterial = nullptr;
    Vec4 lastAlbedo{1, 1, 1, 1};
    Vec4 lastEmission{0, 0, 0, 1};
    bool lastEmissionEnabled = false;
    float lastEmissionEnergy = 1.0f;
    uint32_t lastLayerMask = 1;
    void* lastTexture = nullptr;
    void refreshRuntimeProperties() {
        auto* material = activeMaterial();
        const Vec4 color = material ? material->albedo_color : Vec4{1, 1, 1, 1};
        const Vec4 emiss = material ? material->emission : Vec4{0, 0, 0, 1};
        const bool emOn = material ? material->emission_enabled : false;
        const float emEnergy = material ? material->emission_energy : 1.0f;
        void* tex = material ? material->albedo_texture : nullptr;
        if (material != lastMaterial || color.x != lastAlbedo.x || color.y != lastAlbedo.y ||
                color.z != lastAlbedo.z || color.w != lastAlbedo.w ||
                emOn != lastEmissionEnabled || emEnergy != lastEmissionEnergy ||
                emiss.x != lastEmission.x || emiss.y != lastEmission.y || emiss.z != lastEmission.z ||
                renderLayerMask != lastLayerMask || tex != lastTexture) {
            if (propertiesInitialized) markRuntimeDynamic();
            lastMaterial = material; lastAlbedo = color; lastEmission = emiss;
            lastEmissionEnabled = emOn; lastEmissionEnergy = emEnergy;
            lastLayerMask = renderLayerMask; lastTexture = tex;
        }
        propertiesInitialized = true;
    }
    Node* surfaceOwner = nullptr;
    StandardMaterial3D* activeMaterial() const {
        const Node* owner = surfaceOwner ? surfaceOwner : this;
        const StandardMaterial3D* mo = owner->material_override;
        if (mo && (mo != &owner->defaultMaterial ||
                mo->albedo_color.x != 1 || mo->albedo_color.y != 1 ||
                mo->albedo_color.z != 1 || mo->albedo_color.w != 1 || mo->albedo_texture != nullptr ||
                mo->emission_enabled ||
                mo->uv1_offset.x != 0 || mo->uv1_offset.y != 0 ||
                mo->uv1_scale.x != 1 || mo->uv1_scale.y != 1))
            return owner->material_override;
        return surfaceMaterial ? surfaceMaterial : authoredMaterial;
    }
    bool isMeshNode() const override { return true; }
};

class CameraNode : public Node {
public:
    CameraNode() { fov = 60.0f; }
    float nearClip = 0.1f;
    float farClip = 100.0f;
    uint32_t cullMask = 0xFFFFFFFFu;
    
    Mat4 getViewMatrix() const {
        return mat4_affineInverse(cameraWorldTransform(*this));
    }
    
    Mat4 getProjectionMatrix(float aspect) const {
        return mat4_perspective(fov * 0.017453292519943295f, aspect, nearClip, farClip);
    }
};
