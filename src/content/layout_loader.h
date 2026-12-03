#pragma once
#include <unordered_map>

#include <array>
#include <cstdint>
#include <string>
#include <vector>
#include <iosfwd>

#include "scene_value.h"
#include "../audio/audio_bus_mixer.h"
#include "../audio/audio_low_pass.h"
#include "../audio/audio_server_properties.h"
#include "../core/project_settings.h"

namespace content {

struct LayoutEnvironment {
    std::string path;
    bool enabled = false;
    float brightness = 1, contrast = 1, saturation = 1;
    int backgroundMode = 0;
    std::string skyTexture; float skyEnergy=1; Vec3 skyRotation{};
    std::array<float,4> background{0,0,0,1};
    std::array<float,3> ambientColor{0,0,0};
    float ambientEnergy = 0, exposure = 1;
    int tonemapMode = 3;
    bool fogEnabled = false;
    float fogDensity=.01f, fogEnergy=1, fogHeight=0, fogHeightDensity=0;
    std::array<float,3> fogColor{.5f,.6f,.7f};
};
struct LayoutCamera {
    bool hasTransform = false;
    std::array<float, 12> transform = {
        1.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 1.0f,
        0.0f, 0.0f, 0.0f,
    };
    float fovDegrees = 65.5f;
    float nearClip = 0.1f;
    float farClip = 256.0f;
    uint32_t cullMask = 0xFFFFFFFFu;
    float lerpDuration = 0.7f;
    bool panSoundEnabled = false;
};

struct LayoutCameraSocket {
    std::string socketName;
    Vec3 pos = {0.0f, 0.0f, 0.0f};
    Vec3 rotDegrees = {0.0f, 0.0f, 0.0f};
    float fovDegrees = 65.5f;
};

struct LayoutInstance {
    std::string path;
    std::string meshFile;
    std::string overrideTexture; // optional: basename.bmp for material_override albedo
    int blendMode = 0; // Godot StandardMaterial3D blend_mode (0=mix, 1=add)
    uint32_t layers = 1u;
    bool visible = true;
    float visibilityRangeEnd = 0.0f; // Godot HLOD distance cull; 0 = always drawn
    std::array<float, 12> transform = {
        1.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 1.0f,
        0.0f, 0.0f, 0.0f,
    };
};

// Godot OmniLight3D, exported in world space (Phase D dynamic lighting).
struct LayoutLight {
    std::string path;
    float position[3]  = {0.0f, 0.0f, 0.0f};
    float color[3]     = {1.0f, 1.0f, 1.0f};
    float energy       = 1.0f;
    float range        = 5.0f;   // omni_range
    float attenuation  = 1.0f;   // omni_attenuation (Godot falloff exponent)
    bool  visible      = true;
    uint32_t cullMask = 0xFFFFFFFFu;
    bool negative = false, shadow = false, directional = false;
    float direction[3] = {0,0,1};
};

struct LayoutSkinBind { std::string bone; std::array<float,12> transform; };
struct LayoutSkin {
    std::string path, file, skeleton;
    std::vector<LayoutSkinBind> binds;
};
struct LayoutBoneAttachment { std::string path, skeleton, bone; };
struct LayoutBonePose { std::string skeleton, bone; std::array<float,12> transform; };
struct LayoutNode3D {
    std::string path;
    std::string type;
    std::string text;
    std::string fontResourcePath;
    Vec4 modulate = {1.0f, 1.0f, 1.0f, 1.0f};
    Vec4 fontColor = {1.0f, 1.0f, 1.0f, 1.0f};
    int fontSize = 16;
    float pixelSize = 0.005f;
    int horizontalAlignment = 1, verticalAlignment = 1;
    float lineSpacing = 0;
    bool shaded = false, noDepthTest = false;
    float transparency = 0.0f;
    bool visible = true;
    std::array<float, 12> transform = {
        1.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 1.0f,
        0.0f, 0.0f, 0.0f,
    };
};

struct LayoutNode {
    std::string path;
    std::string type;
    bool visible = true;
};

struct LayoutUiNode {
    bool authoredLayout = false;
    Vec4 anchors{}, offsets{};
    int growH = 1, growV = 1;
    std::unordered_map<std::string, Vec2> minimumByLocale;
    std::string path;
    std::string type;
    bool visible = true;
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;
    Vec2 scale = {1.0f, 1.0f};
    Vec2 pivot = {0.0f, 0.0f};
    float rotation = 0.0f;
    Vec4 modulate = {1.0f, 1.0f, 1.0f, 1.0f};
    Vec4 selfModulate = {1.0f, 1.0f, 1.0f, 1.0f};
    Vec4 color = {1.0f, 1.0f, 1.0f, 1.0f};
    Vec4 fontColor = {1.0f, 1.0f, 1.0f, 1.0f};
    int fontSize = 16;
    int horizontalAlignment = 0;
    int verticalAlignment = 0;
    int zIndex = 0;            // Godot CanvasItem.z_index — UI draw ordering
    int mouseFilter = 0, focusMode = 2;
    bool disabled = false;
    int maxLinesVisible = -1, visibleCharacters = -1;
    float visibleRatio = 1;
    Vec4 patchMargins{};
    float patchScale = 1;
    bool patchDrawCenter = true;
    std::string fontResourcePath;
    std::string texturePath;
    std::string text;
};

struct LayoutManagerBinding {
    std::string field;
    std::string kind;
    std::vector<std::string> stringValues; // node/string/audio/res + *_array of those
    std::vector<float> floatValues;        // float_array; vec3_array (flat x y z triples)
    std::vector<int> intValues;            // bool_array (0/1)
    Vec3 vec3Value = {0.0f, 0.0f, 0.0f};   // vec3; vec2 uses x/y
    float floatValue = 0.0f;
    int intValue = 0;
    bool boolValue = false;
};

struct LayoutManager {
    std::string path;
    std::string type;
    std::string scriptPath;
    std::vector<LayoutManagerBinding> bindings;
};

// A custom-script [sub_resource] from the scene (TrackInstance, RoundClass,
// ItemResource, …): the translated Resource class is constructed at runtime and
// its @export fields are applied from these props (same encoding as bindings).
struct LayoutResource {
    std::string id;         // Godot sub_resource id, e.g. "Resource_wun6k"
    std::string scriptPath; // e.g. "scripts/TrackInstance.gd"
    std::vector<LayoutManagerBinding> props;
};

// An AudioStreamPlayer(2D/3D) node: the runtime creates one audio-engine speaker
// per record so translated managers' AudioChannelHandle @exports bind to a real
// channel with the scene's exact stream/volume_db/pitch_scale.
struct LayoutSpeaker {
    std::string path;
    std::string streamPath;   // converted audio asset ("" = stream is a SubResource, unbound yet)
    float volumeDb = 0.0f;
    float pitchScale = 1.0f;
    std::string bus;
    bool autoplay = false;
    bool looping = false;
    int maxPolyphony = 1;
};

// A CollisionShape3D exported for runtime mouse-ray picking. bodyPath is the
// OWNING PhysicsBody node (what Godot intersect_ray reports as `collider`).
struct LayoutPhysicsState { std::string path; uint32_t layer=1, mask=1; bool disabled=false; };
struct LayoutCollider {
    enum Kind { BOX = 0, SPHERE, CAPSULE, CONCAVE, CYLINDER };
    std::string bodyPath, shapePath;
    int kind = BOX;
    std::array<float, 12> transform = {
        1.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 1.0f,
        0.0f, 0.0f, 0.0f,
    };
    Vec3 size = {1.0f, 1.0f, 1.0f};  // box full extents
    float radius = 0.5f;              // sphere/capsule
    float height = 1.0f;              // capsule
    std::vector<float> triangles;     // concave: 9 floats per triangle (local space)
};

struct LayoutMusicTrack {
    std::string trackName;
    std::string audioPath;
    std::string audioSecondLoopPath;
    int batchIndex = 0;
    float defaultLowPassHz = 0.0f;
    float bpmIncrement = 0.0f;
};

struct LayoutShakerSettings {
    float cameraIntensity = 1.0f;
    float cameraDuration = 0.3f;
    float textDelay = 0.03f;
    float textOffset1 = 0.0f;
    float textOffset2 = 1.0f;
    float shotgunDelay = 0.05f;
    float shotgunOffset1 = 0.015f;
    float shotgunOffset2 = 0.0f;
};

struct LayoutMaterial {
    std::string id, texture;
    Vec4 albedo{1, 1, 1, 1}, emission{0, 0, 0, 1};
    bool emissionEnabled = false;
    float energy = 1, metallic = 0, roughness = 1;
    int transparency = 0, depthDrawMode = 0;
};
struct LayoutChildOrder { std::string parent; std::vector<std::string> names; };
struct LayoutMaterialLink { std::string path, material; bool overrideAll = false; };
struct LayoutSurface { std::string path, owner; int index = 0; };

struct LayoutSignalConnection {
    std::string sourcePath;
    std::string targetPath;
    std::string signal;
    std::string method;
    unsigned emittedArguments = 0;
    unsigned unbindArguments = 0;
    bool once = false;
    bool deferred = false;
    std::vector<SceneValue> boundArguments;
};

struct LayoutMeshRender { std::string path; int cullMode=2, shadingMode=1, textureFilter=3, materialTransparency=-1; float transparency=0; };
struct LayoutParticles { std::string path, data; };
struct SceneLayout {
    std::vector<LayoutParticles> particles;
    std::vector<LayoutMeshRender> meshRender;
    std::vector<LayoutEnvironment> environments;
    std::vector<LayoutSignalConnection> signalConnections;
    std::vector<LayoutChildOrder> childOrders;
    std::vector<LayoutSurface> surfaces;
    std::vector<LayoutMaterial> materials;
    std::vector<LayoutMaterialLink> materialLinks;
    std::string prefabName;
    LayoutCamera camera;
    LayoutShakerSettings shakers;
    std::vector<LayoutCameraSocket> cameraSockets;
    std::vector<LayoutNode> genericNodes;
    std::vector<LayoutUiNode> uiNodes;
    std::vector<LayoutManager> managers;
    std::vector<LayoutResource> resources;
    std::vector<LayoutSpeaker> speakers;
    std::vector<AudioBusDefinition> audioBuses;
    std::vector<AudioLowPassDefinition> audioLowPass;
    std::vector<ExportedAudioProperty> audioServerProperties;
    std::vector<ExportedProjectSetting> projectSettings;
    std::vector<LayoutCollider> colliders;
    std::vector<LayoutPhysicsState> physicsStates;
    std::vector<LayoutMusicTrack> musicTracks;
    std::vector<LayoutNode3D> nodes;
    std::vector<LayoutInstance> instances;
    std::vector<LayoutLight> lights;
    std::vector<LayoutSkin> skins;
    std::vector<LayoutBoneAttachment> boneAttachments;
    std::vector<LayoutBonePose> bonePoses;
};

bool loadSceneLayout(std::istream& in, SceneLayout& out, std::string& error);
bool loadSceneLayoutFromBinary(const uint8_t* data, size_t size, SceneLayout& out, std::string& error);
bool saveSceneLayoutToBinaryFile(const std::string& path, const SceneLayout& layout, std::string& error);
bool loadSceneLayoutFromFile(const std::string& path, SceneLayout& out, std::string& error);
Mat4 transform3DToMat4(const std::array<float, 12>& tr);

} // namespace content
