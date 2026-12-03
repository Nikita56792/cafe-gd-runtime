#pragma once

#include <vector>
#include <string>
#include <memory>
#include <functional>
#include <cstdint>
#include <cstring>
#include "../math/math.h"
#include "../core/timer_queue.h"
#include "../core/texture_resource.h"

Mat4 mat4_rotateQuat(const Quat& q);

// Forward declarations
class SceneManager;
class AutoplayRuntime;
struct AudioStream;
class Node;
namespace focus_runtime {
    inline Node* focused = nullptr;
    inline std::weak_ptr<int> lifetime;
    inline GodotSignal changed;
    inline Node* get() { return lifetime.expired() ? nullptr : focused; }
    inline void reset() { focused = nullptr; lifetime.reset(); changed.disconnect(); }
}
struct InputEvent;   // core/timer_queue.h — for the Node lifecycle input hooks

// Godot engine classes referenced by translated code (header-visible so member
// declarations in generated headers resolve). Behaviour wired at integration.
// ColorRect (Control) — dialogue/CRT overlays animate color + transform.
struct ColorRect {
    Vec4 color = {1.0f, 1.0f, 1.0f, 1.0f};
    bool visible = true;
    Vec3 scale{1.0f, 1.0f, 1.0f};
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 rotation_degrees{0.0f, 0.0f, 0.0f};
    Vec4 modulateColor = {1.0f, 1.0f, 1.0f, 1.0f};
    Vec2 size{0.0f, 0.0f};
    Vec2 pivot_offset{0.0f, 0.0f};
    int  mouse_filter = 0;
};
namespace prefab_runtime {
    inline std::function<Node*(const std::string&)> instantiate;
    inline std::function<void(Node*, const std::string&)> playAnimation;
}
struct PackedScene {
    std::string sourcePath;
    Node* instantiate();
};
struct ENetMultiplayerPeer {
    int create_server(int, int = 32) { return 0; }
    int create_client(const std::string&, int) { return 0; }
    int get_connection_status() const { return 0; }
    void close() {}
};
// Multiplayer lobby manager — full definition in generated/m_p__lobby_manager.h.
class LobbyManager;

// Godot Environment resource — the post-processing adjustments (BCS) the port's
// offscreen-RT grade reads: brightness / contrast / saturation. Driven by managers
// for the win/lose/defib colour grades.
struct Environment {
    bool  adjustment_enabled    = false;
    float adjustment_brightness = 1.0f;
    float adjustment_contrast   = 1.0f;
    float adjustment_saturation = 1.0f;
    int   background_mode       = 0;
    Vec4  background_color      = {0, 0, 0, 1};
    Vec4  ambient_light_color   = {0, 0, 0, 1};
    float ambient_light_energy  = 1.0f;
    float tonemap_exposure      = 1.0f;
    int   tonemap_mode          = 0;
    std::string sky_texture;
    float sky_energy = 1;
    Vec3 sky_rotation{};
    bool  ssao_enabled = false, glow_enabled = false, fog_enabled = false;
    Vec4 fog_light_color = {.5f,.6f,.7f,1};
    float fog_density=.01f, fog_light_energy=1, fog_height=0, fog_height_density=0;
};
// WorldEnvironment node — owns the active Environment.
struct WorldEnvironment { Environment* environment = nullptr; };

// Godot material resource (StandardMaterial3D / ShaderMaterial / BaseMaterial3D).
// Managers animate albedo_color (shell brass/live/blank tint, key flash, etc.).
struct StandardMaterial3D {
    enum { SHADING_MODE_PER_VERTEX = 2, SPECULAR_DISABLED = 2 };
    int shading_mode = 1, specular_mode = 0;
    Vec4  albedo_color    = {1.0f, 1.0f, 1.0f, 1.0f};
    Vec4  emission        = {0.0f, 0.0f, 0.0f, 1.0f};
    bool  emission_enabled = false;
    float emission_energy = 1.0f;
    float metallic = 0.0f, roughness = 1.0f;
    Vec3 uv1_offset{0, 0, 0}, uv1_scale{1, 1, 1};
    std::string texturePath;
    void* albedo_texture  = nullptr;   // Texture2D resource (bound at wiring)
    void* texture         = nullptr;
    int   transparency    = 0;
    int depth_draw_mode = 0;
    template<typename T> void set(const std::string& name, const T& value) {
        if constexpr (std::is_pointer_v<T>) {
            if (name == "albedo_texture") albedo_texture = value;
        } else if constexpr (std::is_same_v<T, Vec4>) {
            if (name == "albedo_color") albedo_color = value;
        }
    }
    const std::string& albedoTexturePath() const {
        auto* resource = static_cast<CompressedTexture2D*>(albedo_texture);
        return resource ? resource->sourcePath : texturePath;
    }
    int  get(const std::string&) const { return 0; }
    void set_shader_parameter(const std::string&, ...) {}
};

class Node {
public:
    struct UiData {
        bool enabled = false;
        std::string typeName;
        float left = 0.0f;
        float top = 0.0f;
        float right = 0.0f;
        float bottom = 0.0f;
        mutable bool layoutCacheValid = false;
        mutable std::string layoutCacheLocale;
        mutable Vec4 layoutCacheRect{};
        bool authoredLayout = false;
        Vec4 anchors{}, offsets{};
        int growH = 1, growV = 1;
        std::unordered_map<std::string, Vec2> minimumByLocale;
        Vec2 basePosition2D = {0.0f, 0.0f};
        Vec2 animOffset2D = {0.0f, 0.0f};
        Vec2 scale2D = {1.0f, 1.0f};
        Vec2 pivot = {0.0f, 0.0f};
        float rotation = 0.0f;
        Vec4 selfModulate = {1.0f, 1.0f, 1.0f, 1.0f};
        Vec4 color = {1.0f, 1.0f, 1.0f, 1.0f};
        Vec4 fontColor = {1.0f, 1.0f, 1.0f, 1.0f};
        int fontSize = 16;
        float pixelSize = 0.005f, lineSpacing = 0;
        bool textShaded = false, textNoDepthTest = false;
        int horizontalAlignment = 0;
        int verticalAlignment = 0;
        int zIndex = 0;            // Godot CanvasItem.z_index — UI draw ordering
        Vec4 patchMargins{};
        float patchScale = 1;
        bool patchDrawCenter = true;

        std::string fontResourcePath;
        std::string texturePath;
        std::string text;
    };

    std::string name;
    Node* parent = nullptr;
    Node* followBone = nullptr;
    Node* scriptHost = nullptr;
    Node* scriptInstance = nullptr;
    AutoplayRuntime* boundAutoplay = nullptr;
    std::vector<std::unique_ptr<Node>> children;
    // Hot dirty-propagation fields packed right next to `children` so
    // markRenderDirtyRecursive() touches 1 Espresso cache line per node.
    uint32_t renderVersion_ = 1;
    uint32_t transformVersion_ = 1;
    uint32_t localTransformVersion_ = 1;
    mutable bool globalDirty_ = true;
    bool staticBaselineCaptured_ = false;
    bool runtimeMutated_ = false;
    bool inStaticRenderBatch = false;
    bool propertyTracked_ = false;
    // Translated-script class name ("InteractionBranch", …) set by the manager
    // factory on constructed manager/Resource objects; null on plain scene nodes.
    // godot_is_type<T>(Node*) discriminates on it (the port builds without RTTI).
    const char* scriptClass = nullptr;
    
    // Hot synchronized transform/visual block — kept contiguous with propertySnapshot_
    // in identical field order so synchronizeProperties() runs branchless XOR-OR
    // over 18 float words + 1 bool.
    Vec3 position = {0.0f, 0.0f, 0.0f};
    Quat rotation = {0.0f, 0.0f, 0.0f, 1.0f};
    Vec3 scale = {1.0f, 1.0f, 1.0f};
    Vec3 rotation_degrees = {0.0f, 0.0f, 0.0f};
    Vec4 modulateColor = {1.0f, 1.0f, 1.0f, 1.0f};
    float transparency = 0.0f;   // 0 opaque … 1 transparent
    bool visible = true;
    struct PropertySnapshot {
        Vec3 position{0,0,0};
        Quat rotation{0,0,0,1};
        Vec3 scale{1,1,1};
        Vec3 euler{0,0,0};
        Vec4 modulate{1,1,1,1};
        float transparency = 0;
        bool visible = true;
    } propertySnapshot_;

    // Transient local-space hover-lift offset applied by PickupIndicator /
    // MP_PickupIndicator when obj == collider. ScenePicking retains the resting
    // collider pose alongside the lifted pose while hovering so edge rays never
    // lose the target and oscillate up/down.
    Vec3 pickingHoverOffset = {0.0f, 0.0f, 0.0f};
    // Local display selection is independent of the authored/animated visibility.
    bool viewVisible = true;
    bool emitting = true;
    bool isBoneNode = false;
    bool hasMeshSubtree = false;
    bool hasUiSubtree = false;
    bool hasLabel3DSubtree = false;
    // Godot GeometryInstance3D.visibility_range_end (HLOD distance cull): when > 0,
    // this mesh is drawn only while the camera is within this distance. Per-MESH
    // (does not propagate to children) — matches Godot. 0 = always drawn.
    float visibilityRangeEnd = 0.0f;
    UiData ui;
    
    // Observers never retain a raw node past destruction (dynamic items/shells).
    std::shared_ptr<int> lifetime = std::make_shared<int>(0);
    std::function<void()> onAttached;
    virtual ~Node() { lifetime.reset(); notifyTopologyChanged(); }
    void notifyAttached() {
        if (onAttached) { auto callback = std::move(onAttached); callback(); }
        for (auto& child : children) child->notifyAttached();
    }
    
    // Lifecycle methods
    virtual bool isMeshNode() const { return false; }
    virtual bool hasCustomProcess() const { return false; }
    virtual void ready() {}
    virtual void process(float dt) {}
    void markUiSubtree() {
        for (Node* n = this; n && !n->hasUiSubtree; n = n->parent) n->hasUiSubtree = true;
    }
    void markLabel3DSubtree() {
        for (Node* n = this; n && !n->hasLabel3DSubtree; n = n->parent) n->hasLabel3DSubtree = true;
    }
    // NB: translated-manager lifecycle (init/update/onInput) is NOT made virtual
    // here — some managers' init()/onInput() are coroutines (co::Task, when the
    // GDScript _ready/_input awaits), which can't override a `void` virtual. The
    // Phase-3 manager runtime drives them through per-class thunks created by the
    // generated factory (which knows the concrete type and co::detach()es the
    // coroutine ones). See generated/manager_factory.* .
    
    // Transform math — bitwise float comparison via std::memcpy avoids strict-aliasing
    // and out-of-subobject UB while compiling to branchless word XOR-OR under -O3.
    inline void synchronizeProperties() {
        auto bitDiff = [](float a, float b) -> uint32_t {
            uint32_t ua = 0, ub = 0;
            std::memcpy(&ua, &a, sizeof(uint32_t));
            std::memcpy(&ub, &b, sizeof(uint32_t));
            return ua ^ ub;
        };
        const auto& s = propertySnapshot_;
        uint32_t diff = static_cast<uint32_t>(visible != s.visible);
        diff |= bitDiff(position.x, s.position.x) | bitDiff(position.y, s.position.y) | bitDiff(position.z, s.position.z);
        diff |= bitDiff(rotation.x, s.rotation.x) | bitDiff(rotation.y, s.rotation.y) | bitDiff(rotation.z, s.rotation.z) | bitDiff(rotation.w, s.rotation.w);
        diff |= bitDiff(scale.x, s.scale.x) | bitDiff(scale.y, s.scale.y) | bitDiff(scale.z, s.scale.z);
        diff |= bitDiff(rotation_degrees.x, s.euler.x) | bitDiff(rotation_degrees.y, s.euler.y) | bitDiff(rotation_degrees.z, s.euler.z);
        diff |= bitDiff(modulateColor.x, s.modulate.x) | bitDiff(modulateColor.y, s.modulate.y) | bitDiff(modulateColor.z, s.modulate.z) | bitDiff(modulateColor.w, s.modulate.w);
        diff |= bitDiff(transparency, s.transparency);
        if (diff == 0u) [[likely]] {
            return;
        }
        synchronizePropertiesSlow();
    }
    void synchronizePropertiesSlow();
    void synchronizeTreeProperties();
    Mat4 getLocalTransform() const;
    // View-only pose: public gameplay transforms remain the owner's FP pose.
    void setViewTransform(const Mat4& pose);
    void clearViewTransform();
    bool hasViewTransform() const { return hasViewTransform_; }
    void setViewVisible(bool v);
    void clearViewVisible();
    bool isRenderVisible() const { return viewVisible && (hasViewVisible_ ? viewVisibleValue_ : visible); }
    Mat4 getGlobalTransform() const;
    // Fast O(1) render-pass transform lookup (safe after synchronizeTreeProperties()).
    const Mat4& getGlobalTransformCached() const;
    void setLocalTransformMatrix(const Mat4& transform);
    void clearLocalTransformMatrix();
    Vec3 getLocalPosition() const;
    void setLocalPosition(const Vec3& p);
    Quat getLocalRotationQuaternion() const;
    void setLocalRotationQuaternion(const Quat& q);
    Vec3 getLocalScale() const;
    void setLocalScale(const Vec3& s);
    void setVisible(bool v);
    void setModulateColor(const Vec4& c);
    void setModulateAlpha(float a);
    void captureStaticBaseline();
    void markRuntimeDynamic() { markRenderDirty(false, true); }
    bool isRuntimeStatic() const { return staticBaselineCaptured_ && !runtimeMutated_; }
    uint32_t getRenderVersion() const { return renderVersion_; }
    uint32_t getTransformVersion() const { return transformVersion_; }
    uint32_t getLocalTransformVersion() const { return localTransformVersion_; }
    bool isPropertyTracked() const { return propertyTracked_; }
    void markPropertyTracked();
    static uint32_t getPropertyTrackVersion();
    static void setPropertyLookupTracking(bool enabled);
    static bool isPropertyLookupTracking();
    static void beginBatchedDirty();
    static void endBatchedDirty();
    static uint32_t getStaticBatchMutationGeneration();
    static const std::string& getStaticBatchMutationSource();
    static uint32_t getTopologyVersion();
    static void notifyTopologyChanged();
    static bool hasQueuedDeletions();
    static void clearQueuedDeletions();

    // Tree operations
    void addChild(std::unique_ptr<Node> child);
    // Godot add_child(node): the translated code instantiates a node (raw Node*,
    // e.g. from PackedScene.instantiate()) then adds it; take ownership here.
    void addChild(Node* child) { if (child) addChild(std::unique_ptr<Node>(child)); }
    void removeChild(Node* child);
    void queueFree();
    bool is_queued_for_deletion() const { return isQueuedForDeletion; }
    
    Node* getNode(const std::string& path);
    Node* getScriptNode(const std::string& path) {
        Node* found = getNode(path);
        return found && found->scriptInstance ? found->scriptInstance : found;
    }
    std::string nodePathFor(const std::string& path) {
        Node* node = getNode(path);
        std::string result;
        for (; node && node->parent; node = node->parent)
            result = node->name + (result.empty() ? "" : "/" + result);
        return result;
    }
    Node* findChild(const std::string& search_name);
    // Godot get_node(path) on a node (relative / variable-arg form). Absolute
    // "/root/..." string-literal calls are routed to g_scene by the transpiler.
    Node* get_node(const std::string& path) { return getNode(path); }
    bool  has_node(const std::string& path) { return getNode(path) != nullptr; }
    // Godot Object.emit_signal("name", …) — no-op until signal wiring; the named
    // signal members (GodotSignal) carry the real callbacks once bound.
    template<typename... A> void emit_signal(const std::string& name, A&&... args) {
        signal(name).emit(std::forward<A>(args)...);
    }
    using ScriptMethod = std::function<bool(std::span<const Variant>)>;
    void registerScriptMethod(std::string name, std::size_t arity, ScriptMethod method) {
        if (!scriptMethods_) scriptMethods_ = std::make_unique<ScriptMethods>();
        (*scriptMethods_)[std::move(name)] = {arity, std::move(method)};
    }
    ScriptMethod resolveScriptMethod(const std::string& name, std::size_t arity) const {
        if (!scriptMethods_) return {};
        const auto found = scriptMethods_->find(name);
        if (found == scriptMethods_->end() || found->second.arity != arity) return {};
        return found->second.method;
    }
    GodotSignal* declaredSignal(const std::string& name) const {
        const auto found = declaredSignals_.find(name);
        return found != declaredSignals_.end() ? found->second : nullptr;
    }
    void registerSignal(const std::string& name, GodotSignal* value) {
        declaredSignals_[name] = value;
    }
    GodotSignal& signal(const std::string& name) {
        const auto it = declaredSignals_.find(name);
        return it != declaredSignals_.end() ? *it->second : builtinSignals_[name];
    }

    // ── Godot Node3D / Control API used by translated managers ───────────────
    // Label3D / Label / Button display text (managers write the dialogue, HP
    // counter, round display, signature display). The renderer reads ui.text;
    // keep both in sync at the integration/wiring phase.
    std::string text;
    // Per-instance material override (albedo_color animated for the signature-key
    // flash, shell brass/live/blank tints, etc.). Every node OWNS one so translated
    // managers can write through it unconditionally (Godot semantics — a
    // GeometryInstance3D's override is always assignable). The renderer reads its
    // own material path until the material-wiring phase connects them. Never null.
    StandardMaterial3D defaultMaterial;
    StandardMaterial3D* material_override = &defaultMaterial;
    StandardMaterial3D* surfaceMaterial = nullptr;
    StandardMaterial3D* authoredMaterial = nullptr;
    std::vector<Node*> meshSurfaces;

    int   get_child_count() const { return scriptHost ? scriptHost->get_child_count() : static_cast<int>(children.size()); }
    Node* get_child(int i) {
        if(scriptHost) return scriptHost->get_child(i);
        Node* c = (i >= 0 && i < static_cast<int>(children.size())) ? children[i].get() : nullptr;
        if (c && isPropertyLookupTracking()) c->markPropertyTracked();
        return c;
    }
    // Godot get_children() → an Array of node refs. Returns raw Node* (not the
    // owning unique_ptr) so translated code can copy/index/append it like a
    // GDScript Array (the unique_ptr `children` vector itself is non-copyable).
    GdArray<Node*> getChildrenArray() {
        if(scriptHost) return scriptHost->getChildrenArray();
        GdArray<Node*> out;
        out.reserve(children.size());
        const bool track = isPropertyLookupTracking();
        for (auto& c : children) {
            if (track) c->markPropertyTracked();
            out.push_back(c.get());
        }
        return out;
    }
    void grab_focus();
    bool has_focus() const { return focus_runtime::get() == this; }
    void release_focus();
    void  add_to_group(const std::string&) {}
    void  remove_from_group(const std::string&) {}
    bool  is_in_group(const std::string&) const { return false; }
    // Godot CanvasItem.hide()/show() — toggle visibility.
    void  hide() { visible = false; markPropertyTracked(); }
    void  show() { visible = true; markPropertyTracked(); }
    // Godot Object.connect("signal", callable) — signal wiring is bound at the
    // integration phase; accept any args so translated connects compile.
    template<typename F> void connect(const std::string& name, F&& callback) {
        signal(name).connect(std::forward<F>(callback));
    }
    void disconnect(const std::string& name) { signal(name).disconnect(); }
    struct ScriptMethodEntry { std::size_t arity = 0; ScriptMethod method; };
    using ScriptMethods = std::unordered_map<std::string, ScriptMethodEntry>;
    std::unique_ptr<ScriptMethods> scriptMethods_;
    std::unordered_map<std::string, GodotSignal*> declaredSignals_;
    std::unordered_map<std::string, GodotSignal> builtinSignals_;
    // Camera3D ray helpers (mouse picking). Members hide the godot_compat free
    // functions in translated manager methods, so they must route to the SAME
    // real camera bridges (defined in main.cpp over the active runtime camera).
    Vec3 project_ray_origin(const Vec2& p) const;   // node.cpp -> gd_camera_ray_origin
    Vec3 project_ray_normal(const Vec2& p) const;   // node.cpp -> normalized camera ray
    // Custom node methods reached through an untyped Node* ref (button/anim).
    void Press() {}
    virtual void OnRightClick() {}
    virtual void OnMouseWheelUp() {}
    virtual void OnMouseWheelDown() {}
    virtual void Revert() {}
    void play(const std::string& anim) {
        if (prefab_runtime::playAnimation) prefab_runtime::playAnimation(this, anim);
    }
    void add_child(Node* c) { addChild(c); }
    void append_text(const std::string& s) { text += s; }
    void add_text(const std::string& s) { text += s; }
    void remove_paragraph(int) {}
    int  get_paragraph_count() const { return 0; }
    void scroll_to_line(int) {}
    int  cast_shadow = 1;
    void restart() { emitting = true; emit_signal("restart"); }
    void set_process_internal(bool) {}
    int process_priority = 0;
    bool is_visible_in_tree() const {
        for (const Node* n = this; n; n = n->parent) if (!n->visible) return false;
        return true;
    }
    void call_deferred(const std::string&, ...) {}
    void rotate_object_local(const Vec3& axis, float radians) {
        const float deg = radians * 57.29577951308232f;
        rotation_degrees.x += axis.x * deg;
        rotation_degrees.y += axis.y * deg;
        rotation_degrees.z += axis.z * deg;
        markRenderDirty(true, true);
    }
    void rotate_y(float radians) {
        rotation_degrees.y += radians * 57.29577951308232f;
        markRenderDirty(true, true);
    }
    std::string sub_alias;
    int focus_mode = 2;
    int max_lines_visible = -1;
    Vec2 vhsResolution{320,240};
    float vhsIntensity = .5f, vhsTransparency = 1.f;
    enum { LOBBY_TYPE_FRIENDS_ONLY = 1, LOBBY_TYPE_PUBLIC = 2 };
    void create_lobby(int, int) {}

    // Physics-body bits (CollisionObject3D) — toggled to enable/disable raycast
    // targets. Stored; the port's interaction uses its own picking.
    uint32_t collision_layer = 1u;
    uint32_t collision_mask  = 1u;
    bool     monitoring      = true;
    bool     disabled        = false;
    void set_collision_layer_value(int layer, bool enabled) {
        if (layer < 1 || layer > 32) return;
        const uint32_t bit = 1u << (layer - 1);
        collision_layer = enabled ? collision_layer | bit : collision_layer & ~bit;
    }
    void set_collision_mask_value(int layer, bool enabled) {
        if (layer < 1 || layer > 32) return;
        const uint32_t bit = 1u << (layer - 1);
        collision_mask = enabled ? collision_mask | bit : collision_mask & ~bit;
    }
    void set_deferred(const std::string&, ...) {}
    void set_physics_process(bool) {}
    void set_process(bool) {}

    Environment environmentState;
    Environment* environment = &environmentState;
    Vec4& color = ui.color;
    Vec4& self_modulate = ui.selfModulate;
    bool shadow_enabled = true;

    // GeometryInstance3D / Node3D extras animated by managers. (modulate is
    // rewritten to modulateColor by the postfix script.)
    // (moved to hot synchronized block above)
    bool     top_level       = false;

    // Camera3D.fov / current — animated by CameraManager zoom/lerp and MP intro/outro.
    float fov = 75.0f;
    bool  current = false;
    Vec2  size{0.0f, 0.0f};
    Vec2  pivot_offset{0.0f, 0.0f};
    // Light3D properties (Light3D/OmniLight3D alias to Node) — BPM/blinker lights.
    float light_energy = 1.0f;
    Vec4  light_color  = {1.0f, 1.0f, 1.0f, 1.0f};
    float omni_range   = 5.0f;
    // Sprite3D / TextureRect texture resource (bound at wiring).
    void* texture      = nullptr;

    // Label / RichTextLabel typewriter + Control / Sprite offset properties
    // (DialogueManager reveals text via visible_characters/visible_ratio; CRT and
    // item labels use v_offset/h_offset; Control hit-testing uses mouse_filter).
    int   visible_characters = -1;   // -1 = show all (Godot default)
    float visible_ratio      = 1.0f;
    float get_visible_ratio() const;
    float v_offset           = 0.0f;
    float h_offset           = 0.0f;
    int   mouse_filter       = 0;

    // Godot remove_child(node): detach without freeing (port frees on queueFree).
    void remove_child(Node* c) { removeChild(c); }

    // Subclass fields reached through an untyped get_child()/node ref (Node*),
    // e.g. dealer AI does `ch[c].get_child(1).itemName`, interaction code reads
    // `branch.interactionAllowed`, pickup reads `indicator.whichSide`. The concrete
    // subclasses (InteractionBranch / PickupIndicator / item branches) declare
    // their own; these base copies let the dynamic (untyped) accesses compile and
    // are kept in sync at the wiring phase.
    std::string itemName;
    bool        isPlayerSide      = false;
    bool        interactionAllowed = true;
    bool        interactionInvalid = false;
    int         dealerGridIndex   = 0;
    int         itemGridIndex     = 0;
    Node* dealerGridName = nullptr;
    std::string whichSide;
    bool        hasBegun          = false;   // animation/sequence guard nodes
    bool        snapping_to_max   = false;
    bool        snapping_to_min   = false;
    int         local_grid_index  = 0;
    int         socket_number     = 0;
    int         item_id           = 0;
    std::string which_hand_to_grab_with;
    virtual void SnapToMax() {}                // crt/slider node method
    virtual void SnapToMin() {}                // MP pickup indicator snap-min
    std::string alias;
    std::string alias_right_click;
    std::string alias_scroll_up;
    std::string alias_scroll_down;
    AudioStream* sound_pickup      = nullptr;        // item pickup/placedown SFX handles
    AudioStream* sound_placeDown   = nullptr;
    bool        lerpEnabled       = false;
    int         locationInDynamicArray = 0;
    int         activeIndex       = 0;        // dealer-grid slot index (PickupIndicator)

    // Godot global_transform / global_position (the API map emits these names).
    Mat4 globalTransform() { return getGlobalTransform(); }
    void setGlobalTransform(const Mat4& transform);
    void setGlobalPosition(const Vec3& position);
    Vec3 globalPosition() {
        const Mat4 m = getGlobalTransform();
        return {m.m[12], m.m[13], m.m[14]};
    }

    // ── Stub methods for Godot 4 MeshInstance3D / VisualInstance3D API ────────
    // Generated code may call these; they are no-ops on the Wii U runtime.
    void set_surface_override_material(int surface, StandardMaterial3D* mat) {
        if (surface >= 0 && static_cast<size_t>(surface) < meshSurfaces.size() && meshSurfaces[surface])
            meshSurfaces[surface]->surfaceMaterial = mat;
    }
    virtual void set_layer_mask(int mask) {
        for (Node* surface : meshSurfaces) if (surface && surface != this) surface->set_layer_mask(mask);
    }
    virtual void set_layer_mask_value(int layer, bool enabled) {
        for (Node* surface : meshSurfaces) if (surface && surface != this) surface->set_layer_mask_value(layer, enabled);
    }
    StandardMaterial3D* get_active_material(int index) {
        if (index >= 0 && static_cast<size_t>(index) < meshSurfaces.size()) {
            Node* surface = meshSurfaces[index];
            return surface->surfaceMaterial ? surface->surfaceMaterial : surface->authoredMaterial;
        }
        return material_override ? material_override : authoredMaterial;
    }
    int castShadow = 1;
    void set_cast_shadows_setting(int mode) { castShadow = mode; }
    void set_skeleton_path(const std::string& /*path*/) {}
    
    template<typename T>
    T* getNodeAs(const std::string& path) {
        return dynamic_cast<T*>(getNode(path));
    }
    
    SceneManager* getSceneManager();

protected:
    bool isQueuedForDeletion = false;
    bool hasViewTransform_ = false;
    Mat4 viewTransform_ = Mat4::identity();
    bool hasViewVisible_ = false;
    bool viewVisibleValue_ = true;
    bool hasLocalMatrixOverride = false;
    Mat4 localMatrixOverride = Mat4::identity();
    mutable Mat4 cachedGlobalTransform_ = Mat4::identity();

    void markRenderDirty(bool transformDirty, bool runtimeMutation);
    static void markRenderDirtyRecursive(Node* node,
                                         uint32_t generation,
                                         bool transformDirty,
                                         bool runtimeMutation,
                                         bool& staticBatchMembershipChanged);
    friend class SceneManager;
};

// Godot PackedScene.instantiate(): return a fresh node. The real packed-scene
// content (shell/pickup prefabs) is bound at the wiring phase; the caller takes
// ownership and typically add_child()s it immediately.
inline Node* PackedScene::instantiate() {
    return prefab_runtime::instantiate ? prefab_runtime::instantiate(sourcePath) : nullptr;
}

// Godot engine node classes collapse to the port's Node. Aliases let `node is X`
// / `node as X` (godot_is_type<X>, casts) name a valid type. Var declarations of
// these types are already mapped to Node* by the transpiler's GODOT_TYPE_MAP.
using Node3D            = Node;
using Node2D            = Node;
using CanvasItem        = Node;
using Control           = Node;
using StaticBody3D      = Node;
using RigidBody3D       = Node;
using CharacterBody3D   = Node;
using Area3D            = Node;
using CollisionShape3D  = Node;
using CollisionObject3D = Node;
using MeshInstance3D    = Node;
using Camera3D          = Node;
using Label3D           = Node;
using Label             = Node;
using Sprite3D          = Node;
using Sprite2D          = Node;
using Marker3D          = Node;
using Button            = Node;
using Light3D           = Node;
using OmniLight3D       = Node;
using SpotLight3D       = Node;
using DirectionalLight3D = Node;
using RichTextLabel      = Node;
using CanvasLayer        = Node;
using TextureRect        = Node;
using GeometryInstance3D = Node;
using VisualInstance3D   = Node;
using VBoxContainer      = Node;
using HBoxContainer      = Node;
using MarginContainer    = Node;
using ScrollContainer    = Node;
using PanelContainer     = Node;
struct Image {
    enum { FORMAT_RGBA8 = 5, INTERPOLATE_LANCZOS = 4 };
    static Image* create_from_data(int, int, bool, int, const PackedByteArray&) { return new Image(); }
    void resize(int, int, int = 0) {}
};
struct ImageTexture {
    static ImageTexture* create_from_image(Image*) { return new ImageTexture(); }
};
struct Curve {
    float sample(float t) const { return t; }
    float sample_baked(float t) const { return t; }
};

// Control widgets used by the match-fixing (custom-match) editor UI. Node
// subclasses so they keep visible/position/etc. Behaviour wired at integration.
struct ItemList : Node {
    std::vector<std::string> items;
    GdArray<int> selected;
    int item_count = 0;
    void add_item(const std::string& text, ...) { items.push_back(text); item_count = items.size(); }
    void remove_item(int i) { if(i>=0 && i<item_count) items.erase(items.begin()+i); item_count=items.size(); }
    void clear() { items.clear(); selected.clear(); item_count=0; }
    void select(int i, bool single = true) { if(i>=0 && i<item_count) { if(single) selected.clear(); if(!selected.has(i)) selected.push_back(i); } }
    void deselect_all() { selected.clear(); }
    int get_item_count() const { return item_count; }
    std::string get_item_text(int i) const { return i>=0 && i<item_count ? items[i] : std::string{}; }
    void set_item_text(int i,const std::string& value) { if(i>=0 && i<item_count) items[i]=value; }
    GdArray<int> get_selected_items() const { return selected; }
};
struct TabContainer : Node {
    std::unordered_map<int,std::string> tabTitles;
    void set_tab_title(int i, const std::string& title) { tabTitles[i] = title; }
    int appliedTab = -1;
    bool hasCustomProcess() const override { return true; }
    void process(float) override {
        if (appliedTab == current_tab) return;
        int i=0;
        for (auto& child:children) if(child->ui.enabled) child->setVisible(i++ == current_tab);
        appliedTab = current_tab;
    }
    int current_tab = 0;
    int  get_tab_count() const { return get_child_count(); }
    void set_current_tab(int t) { current_tab = t; process(0); }
    int  get_current_tab() const { return current_tab; }
};
struct TextEdit : Node {
    std::string get_text() const { return text; }       // text inherited from Node
    void set_text(const std::string& t) { text = t; }
    void clear() { text.clear(); }
    void backspace() { if (!text.empty()) { size_t i = text.size()-1; while (i && (static_cast<unsigned char>(text[i]) & 0xc0) == 0x80) --i; text.erase(i); } }
    void insert_text_at_caret(const std::string& t) { text += t; }
};
struct EngineCheckBox : Node { bool button_pressed = false; void set_pressed(bool p) { button_pressed = p; } };
using CheckBox = EngineCheckBox;   // Godot's spelling; the game uses `Checkbox`
