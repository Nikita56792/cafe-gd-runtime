#pragma once
#include "settings_bridge.h"
// ─── godot_compat.h ──────────────────────────────────────────────────────────
// Stub implementations for Godot engine APIs that appear in generated code but
// have no direct equivalent on Wii U.  These are safe no-ops / minimal
// implementations that allow the code to compile without removing any logic.
//
// Included automatically by every generated .cpp via IMPL_PREAMBLE.
// ─────────────────────────────────────────────────────────────────────────────

#include <string>
#include <fstream>
#include <cmath>
#include <cctype>
#include <cstdint>
#include <unordered_map>
#include <algorithm>
#include <vector>
#include "app_controller.h"   // g_app forward declared here
#include "timer_queue.h"
#include "godot_file_access.h"
#include "godot_json.h"
#include "project_settings.h"
#include "../audio/audio_server_properties.h"
#include "frame_clock.h"
#include "random_range.h"
#include "input_singleton.h"
#include "localization.h"
#include "../math/math.h"     // Vec4 (for Color → Vec4 conversion)

// ─── Math helpers ─────────────────────────────────────────────────────────────

inline float degToRad(float d)  { return d * 0.017453292519943295f; }
inline float radToDeg(float r)  { return r * 57.29577951308232f; }
inline float lerpFloat(float a, float b, float t) { return a + (b - a) * t; }
inline float snapToGrid(float v, float step) {
    if (step == 0.0f) return v;
    return std::floor(v / step + 0.5f) * step;
}

// List initialization captures the bounds and step once, in source order.
struct GdIntRange {
    int first;
    int limit;
    int step;

    struct End {};

    struct Iterator {
        // A final step can cross the bounds of the backend's int type.
        std::int64_t current;
        int limit;
        int step;

        int operator*() const { return static_cast<int>(current); }
        void operator++() { current += step; }
        bool operator!=(End) const {
            return step > 0 ? current < limit : step < 0 && current > limit;
        }
    };

    Iterator begin() const { return {first, limit, step}; }
    End end() const { return {}; }
};

namespace godot {

// ─── Math ────────────────────────────────────────────────────────────────────

inline float dbToLinear(float db) {
    return std::pow(10.0f, db / 20.0f);
}
inline float linearToDb(float linear) {
    if (linear <= 0.0f) return -80.0f;
    return 20.0f * std::log10(linear);
}

// ─── FileAccess ───────────────────────────────────────────────────────────────

inline bool fileExists(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return f.good();
}

// ─── OS ───────────────────────────────────────────────────────────────────────

struct _OS {
    // Shell execution, URI open — all no-ops on Wii U
    void shell_open(const std::string& /*uri*/) {}
    void open_midi_inputs() {}
    std::string get_locale() const { return "EN"; }
    bool has_feature(const std::string& /*feat*/) const { return false; }
    GdArray<std::string> get_cmdline_args() const { return {}; }
    void set_environment(const std::string&, const std::string&) {}
    void delay_msec(int) {}
};
inline _OS OS;

// ─── Input (stub — real input handled by InputManager) ───────────────────────

struct _Input {
    bool isActionPressed(const std::string& /*a*/)       const { return false; }
    bool isActionJustPressed(const std::string& /*a*/)   const { return false; }
    bool isActionJustReleased(const std::string& /*a*/)  const { return false; }
    bool isKeyPressed(int /*key*/)                       const { return false; }
    float getActionStrength(const std::string& /*a*/)    const { return 0.0f; }
    void set_mouse_mode(int /*mode*/)                          {}
};
inline _Input _input_stub;

// ─── Color ────────────────────────────────────────────────────────────────────
// Color is defined in math/math.h (global namespace) so generated headers see it.

} // namespace godot

// ─── Input action check — used by generated event handlers ───────────────────

inline bool _is_action_pressed(const std::string& /*action*/) { return false; }

// ─── Tween stub ───────────────────────────────────────────────────────────────
// Generated code occasionally references Tween methods.

struct Tween {
    void kill() {}
    void set_ease(int /*e*/)  {}
    void set_trans(int /*t*/) {}
    bool is_valid() const { return false; }
};

// ─── Free-function GDScript stubs ────────────────────────────────────────────
// GDScript has `get_tree()` as a built-in method of Node.  Generated code that
// calls it as a free function will find this stub.

Node* gd_get_node(const std::string& path);
inline Node* gd_scene_root() { return gd_get_node("."); }
inline GdArray<Node*> SceneTree::RootProxy::getChildrenArray() const {
    GdArray<Node*> out;
    if (Node* r = gd_scene_root()) out.push_back(r);
    return out;
}
inline SceneTree* get_tree() { static SceneTree tree; return &tree; }

inline std::string var_to_str(const Variant& value) {
    return value.asString();
}

// ColorRect / PackedScene / ENetMultiplayerPeer are defined in scene/node.h so
// generated *headers* can see them (member declarations).

// GDScript `x in collection` membership test.
template<typename T, typename C>
inline bool gd_in(const T& v, const C& c) {
    return std::find(std::begin(c), std::end(c), v) != std::end(c);
}
inline bool gd_in(const std::string& sub, const std::string& s) {
    return s.find(sub) != std::string::npos;
}
template<typename K, typename V>
inline bool gd_in(const K& key, const std::unordered_map<std::string, V>& m) {
    return m.find(key) != m.end();
}
inline bool gd_in(const std::string& key, const GdDict& d) { return d.has(key); }
inline bool gd_in(const char* key, const GdDict& d) { return d.has(key ? std::string(key) : std::string()); }
inline bool gd_in(const Variant& key, const GdDict& d) { return d.has(key); }

// GDScript string format `"...%s..." % value` / `% [a, b, ...]`. Replaces each
// %s/%d placeholder with the next argument's text (best-effort, left to right).
inline std::string _gd_fmt_one(std::string fmt, const std::string& arg) {
    std::size_t p = fmt.find("%s");
    if (p == std::string::npos) p = fmt.find("%d");
    if (p != std::string::npos) fmt.replace(p, 2, arg);
    return fmt;
}
inline std::string operator%(const std::string& fmt, const std::string& arg) {
    return _gd_fmt_one(fmt, arg);
}
inline std::string operator%(const std::string& fmt, const char* arg) {
    return _gd_fmt_one(fmt, arg ? std::string(arg) : std::string());
}
inline std::string operator%(const std::string& fmt, int arg) {
    return _gd_fmt_one(fmt, std::to_string(arg));
}
inline std::string operator%(const std::string& fmt, const Variant& arg) {
    return _gd_fmt_one(fmt, arg.toStr());
}
inline std::string operator%(const char* fmt, const std::string& arg) {
    return _gd_fmt_one(fmt ? std::string(fmt) : std::string(), arg);
}
inline std::string operator%(const char* fmt, const Variant& arg) {
    return _gd_fmt_one(fmt ? std::string(fmt) : std::string(), arg.toStr());
}
inline std::string operator%(const std::string& fmt, const std::vector<std::string>& args) {
    std::string out = fmt;
    for (const auto& a : args) out = _gd_fmt_one(out, a);
    return out;
}
// GDScript `fmt % [a, b, ...]` — a brace-init-list can't be an operator operand,
// so the postfix script rewrites `% {a, b}` to `% GdFmtArgs{a, b}`. GdFmtArgs is
// constructible from any Variant-convertible elements (string/int/float/…).
struct GdFmtArgs {
    std::vector<Variant> items;
    GdFmtArgs(std::initializer_list<Variant> v) : items(v) {}
};
inline std::string operator%(const std::string& fmt, const GdFmtArgs& args) {
    std::string out = fmt;
    for (const auto& a : args.items) out = _gd_fmt_one(out, a.toStr());
    return out;
}
inline std::string operator%(const char* fmt, const GdFmtArgs& args) {
    return std::string(fmt ? fmt : "") % args;
}

// GDScript str(v): printable string for any value. Variant routes through toStr()
// so a Variant holding a number/bool stringifies correctly (std::to_string(Variant)
// would be ambiguous via its int/float/bool conversions).
inline std::string gd_str(const std::string& s) { return s; }
inline std::string gd_str(const char* s)        { return s ? std::string(s) : std::string(); }
inline std::string gd_str(bool b)               { return b ? "true" : "false"; }
inline std::string gd_str(int v)                { return std::to_string(v); }
inline std::string gd_str(long v)               { return std::to_string(v); }
inline std::string gd_str(unsigned v)           { return std::to_string(v); }
inline std::string gd_str(float v)              { return std::to_string(v); }
inline std::string gd_str(double v)             { return std::to_string(v); }
inline std::string gd_str(const Variant& v)     { return v.toStr(); }
// print() of a Dictionary / Array — GDScript shows the contents; a compact
// placeholder is enough for the port's debug log (exact dump wired if needed).
template<typename V>
inline std::string gd_str(const std::unordered_map<std::string, V>& m) {
    std::string s = "{"; bool first = true;
    for (auto& p : m) { if (!first) s += ", "; first = false; s += p.first + ":" + gd_str(p.second); }
    return s + "}";
}
inline std::string gd_str(const GdDict& m) {
    std::string s = "{"; bool first = true;
    for (auto& p : m) { if (!first) s += ", "; first = false; s += p.first + ":" + gd_str(p.second); }
    return s + "}";
}
template<typename A, typename B, typename... Rest>
inline std::string gd_str(const A& a, const B& b, const Rest&... rest) {
    std::string out = gd_str(a) + gd_str(b);
    ((out += gd_str(rest)), ...);
    return out;
}
inline std::string gd_left(const std::string& s, int n) {
    if (n <= 0 || s.empty()) return {};
    std::size_t i = 0;
    int chars = 0;
    while (i < s.size() && chars < n) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        std::size_t step = 1;
        if ((c & 0xE0u) == 0xC0u) step = 2;
        else if ((c & 0xF0u) == 0xE0u) step = 3;
        else if ((c & 0xF8u) == 0xF0u) step = 4;
        if (i + step > s.size()) break;
        i += step;
        ++chars;
    }
    return s.substr(0, i);
}
inline std::string gd_right(const std::string& s, int n) {
    if (n <= 0 || s.empty()) return {};
    std::vector<std::size_t> starts;
    for (std::size_t i = 0; i < s.size(); ) {
        starts.push_back(i);
        const unsigned char c = static_cast<unsigned char>(s[i]);
        std::size_t step = 1;
        if ((c & 0xE0u) == 0xC0u) step = 2;
        else if ((c & 0xF0u) == 0xE0u) step = 3;
        else if ((c & 0xF8u) == 0xF0u) step = 4;
        i += std::min(step, s.size() - i);
    }
    const std::size_t k = static_cast<std::size_t>(n);
    if (k >= starts.size()) return s;
    return s.substr(starts[starts.size() - k]);
}
inline float clamp(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline double clamp(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float clamp(const Variant& v, float lo, float hi) { return clamp(v.asFloat(), lo, hi); }
inline float gd_clamp(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline double gd_clamp(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float gd_clamp(const Variant& v, float lo, float hi) { return gd_clamp(v.asFloat(), lo, hi); }
inline std::string gd_pad_zeros(std::string s, int digits) {
    if (digits > 0 && static_cast<int>(s.size()) < digits)
        s.insert(0, static_cast<std::size_t>(digits) - s.size(), '0');
    return s;
}
inline int gd_to_int(int v) { return v; }
inline int gd_to_int(float v) { return static_cast<int>(v); }
inline int gd_to_int(double v) { return static_cast<int>(v); }
inline int gd_to_int(bool v) { return v ? 1 : 0; }
inline int gd_to_int(const Variant& v) { return v.asInt(); }
inline int gd_to_int(const std::string& s) {
    if (s.empty()) return 0;
    char* end = nullptr;
    long r = std::strtol(s.c_str(), &end, 10);
    return end == s.c_str() ? 0 : static_cast<int>(r);
}
inline int gd_to_int(const char* s) { return s ? gd_to_int(std::string(s)) : 0; }
template<typename T>
inline std::string gd_str(const std::vector<T>& a) {
    std::string s = "["; bool first = true;
    for (auto& e : a) { if (!first) s += ", "; first = false; s += gd_str(e); }
    return s + "]";
}

// GDScript TranslationServer.get_locale(): the active UI locale (two-letter or
// region code, e.g. "EN"/"FR"). Drives per-language layout tweaks. Defaults to
// English; the real locale is bound from save/options at the wiring phase.
inline std::string gd_get_locale() { return localization::locale; }
inline bool gd_set_locale(const std::string& language) { return localization::select(language); }

// Godot ConfigFile — INI-style settings/config persistence (OpenBRConfig, the
// match-fixing "gamblings" store). 1:1 stub: in-memory section→key→Variant; the
// real disk backend is bound at the wiring phase.
struct ConfigFile {
    std::unordered_map<std::string, std::unordered_map<std::string, Variant>> data;
    int  load(const std::string&) { return 0; }            // OK
    int  save(const std::string&) { return 0; }
    void set_value(const std::string& sec, const std::string& key, const Variant& v) { data[sec][key] = v; }
    Variant get_value(const std::string& sec, const std::string& key, const Variant& def = {}) {
        auto s = data.find(sec);
        if (s == data.end()) return def;
        auto k = s->second.find(key);
        return k == s->second.end() ? def : k->second;
    }
    bool has_section(const std::string& sec) const { return data.count(sec) != 0; }
    bool has_section_key(const std::string& sec, const std::string& key) const {
        auto s = data.find(sec); return s != data.end() && s->second.count(key) != 0; }
    GdArray<std::string> get_sections() const {
        GdArray<std::string> out; for (auto& p : data) out.push_back(p.first); return out; }
    GdArray<std::string> get_section_keys(const std::string& sec) const {
        GdArray<std::string> out; auto s = data.find(sec);
        if (s != data.end()) for (auto& p : s->second) out.push_back(p.first); return out; }
    void erase_section(const std::string& sec) { data.erase(sec); }
    void erase_section_key(const std::string& sec, const std::string& key) {
        auto s = data.find(sec); if (s != data.end()) s->second.erase(key); }
    void clear() { data.clear(); }
};

// ── Physics raycast (Camera3D picking) ───────────────────────────────────────
// MouseRaycast does: get_world_3d().direct_space_state.intersect_ray(
//   PhysicsRayQueryParameters3D.create(project_ray_origin(m), project_position(m,d)))
// then reads result.collider / .position / .normal. Real implementations live in
// main.cpp (ScenePicking over the layout's exported CollisionShape3D geometry +
// the active runtime camera) behind these bridges. Free functions because
// GDScript calls them on implicit self.
struct PhysicsRayQueryParameters3D;
Vec3    gd_camera_ray_origin(const Vec2& screen);
Vec3    gd_camera_project_position(const Vec2& screen, float depth);
Vec3    gd_camera_ray_origin_for(Node* cam, const Vec2& screen);
Vec3    gd_camera_project_position_for(Node* cam, const Vec2& screen, float depth);
Variant gd_intersect_ray(const PhysicsRayQueryParameters3D* query);
Variant gd_intersect_ray_for_player(const PhysicsRayQueryParameters3D* query, int userId);

// Migration gates (per-system flip seams, defined in main.cpp). Generated code
// is patched by postfix_generated.sh to consult these where a translated system
// would hand control to a system that is still hand-written.
bool gd_round_flow_migrated();

struct PhysicsRayQueryParameters3D {
    Vec3 from{0, 0, 0}, to{0, 0, 0};
    uint32_t collision_mask = 0xFFFFFFFFu;
    bool collide_with_areas = false, collide_with_bodies = true;
    static PhysicsRayQueryParameters3D* create(const Vec3& f, const Vec3& t,
                                               uint32_t mask = 0xFFFFFFFFu) {
        return new PhysicsRayQueryParameters3D{f, t, mask};
    }
};
struct PhysicsDirectSpaceState3D {
    Variant intersect_ray(const PhysicsRayQueryParameters3D* q) { return gd_intersect_ray(q); }
};
struct World3D { PhysicsDirectSpaceState3D* direct_space_state = nullptr; };
inline World3D* get_world_3d() {
    static PhysicsDirectSpaceState3D state;
    static World3D world{ &state };
    return &world;
}
inline Vec3 project_ray_origin(const Vec2& p)      { return gd_camera_ray_origin(p); }
inline Vec3 project_position(const Vec2& p, float d) { return gd_camera_project_position(p, d); }
inline Vec3 project_ray_normal(const Vec2& p) {
    const Vec3 o = gd_camera_ray_origin(p);
    const Vec3 q = gd_camera_project_position(p, 1.0f);
    Vec3 d = {q.x - o.x, q.y - o.y, q.z - o.z};
    const float len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    if (len > 1e-12f) { d.x /= len; d.y /= len; d.z /= len; }
    return d;
}

// GDScript lerp(a, b, t) is generic over floats AND vectors. The Vec3 overload is
// the exact match for real Vec3 args (keeps the 1:1 vector result); everything else
// (floats, ints, Variants) routes through the Variant overload — which lerps as Vec3
// when a Variant holds a Vec3 (hand/shotgun position tweens), else as a float. A
// plain `double` overload is omitted on purpose: it makes mixed-arg calls ambiguous.
inline Vec3 gd_lerp(const Vec3& a, const Vec3& b, double t) { return vec3_lerp(a, b, (float)t); }
inline Vec4 gd_lerp(const Vec4& a, const Vec4& b, double t) {
    float f = (float)t;
    return {a.x + (b.x - a.x) * f, a.y + (b.y - a.y) * f, a.z + (b.z - a.z) * f, a.w + (b.w - a.w) * f};
}
inline Color gd_lerp(const Color& a, const Color& b, double t) {
    float f = (float)t;
    return Color(a.r + (b.r - a.r) * f, a.g + (b.g - a.g) * f, a.b + (b.b - a.b) * f, a.a + (b.a - a.a) * f);
}
inline Variant gd_lerp(const Variant& a, const Variant& b, double t) {
    if (a.isVec4() || b.isVec4()) return gd_lerp(a.asVec4(), b.asVec4(), t);
    if (a.isVec3() || b.isVec3()) return vec3_lerp(a.asVec3(), b.asVec3(), (float)t);
    return Variant(a.asFloat() + (b.asFloat() - a.asFloat()) * (float)t);
}

// GDScript ease(x, curve): Godot's easing curve remap of x∈[0,1]. Mirrors the
// engine implementation so animation/lerp timing matches 1:1.
inline double gd_ease(double x, double curve) { return godot_ease(x, curve); }

// GDScript `Input` singleton. Action/key queries route to the port's real
// InputManager through these bridge functions (defined in main.cpp, where
// g_input is complete — same pattern as gd_get_node). Mouse-mode / cursor
// calls are no-ops on Wii U.

// GDScript String methods (the postfix script rewrites `expr.to_upper()` etc.
// to these free functions since std::string lacks them).
inline std::string gd_to_upper(std::string s) { for (auto& c : s) c = (char)std::toupper((unsigned char)c); return s; }
inline std::string gd_to_lower(std::string s) { for (auto& c : s) c = (char)std::tolower((unsigned char)c); return s; }
// GDScript String.replace(from, to) — replaces ALL occurrences (std::string has no
// such method; the postfix rewrites `s.replace(a,b)` chains to nested gd_replace()).
inline std::string gd_replace(std::string s, const std::string& from, const std::string& to) {
    if (from.empty()) return s;
    std::size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}
inline std::string gd_strip_edges(std::string s) {
    std::size_t b = s.find_first_not_of(" \t\r\n");
    std::size_t e = s.find_last_not_of(" \t\r\n");
    return (b == std::string::npos) ? std::string() : s.substr(b, e - b + 1);
}
inline bool gd_begins_with(const std::string& s, const std::string& p) { return s.rfind(p, 0) == 0; }
inline bool gd_ends_with(const std::string& s, const std::string& p) {
    return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}

// Godot translation lookup. Real localisation maps a key to display text; the
// stub returns the key so generated dialogue code compiles and shows the key
// until the string table is wired at integration time.
inline std::string tr(const std::string& key) { return localization::translate(key); }

// Godot Node.get_process_delta_time(): seconds since last frame.
inline float get_process_delta_time() { return frame_clock::process_delta; }

// Godot global math helpers used by translated code.
inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline int   clampi(int v, int lo, int hi)       { return v < lo ? lo : (v > hi ? hi : v); }
inline float lerpf(float a, float b, float t)    { return a + (b - a) * t; }
inline float absf(float v)                        { return v < 0 ? -v : v; }
inline int   absi(int v)                           { return v < 0 ? -v : v; }
inline float maxf(float a, float b)               { return a > b ? a : b; }
inline float minf(float a, float b)               { return a < b ? a : b; }
inline float deg_to_rad(float d)                  { return d * 0.01745329252f; }
inline float rad_to_deg(float r)                  { return r * 57.2957795131f; }

template <typename T>
inline bool is_instance_valid(T* ptr) {
    return ptr != nullptr;
}

template <typename T>
inline bool is_instance_valid(const T&) {
    return false;
}

struct _RenderingServerData {
    // Source scripts use device validity to select their RD or Compatibility
    // scene setup. Follow the exported project renderer, rather than forcing GL
    // merely because the native GX2 backend has no Godot RenderingDevice object.
    void* get_rendering_device() const {
        const auto method=ProjectSettings::get_setting("rendering/renderer/rendering_method", "gl_compatibility").asString();
        return method == "gl_compatibility" ? nullptr : const_cast<_RenderingServerData*>(this);
    }
};
inline _RenderingServerData RenderingServer;

// InputEventKey is defined in core/timer_queue.h (included above) so generated
// headers can see it too.

constexpr int KEY_BACK = 8;

// Godot Control.mouse_filter enum (accessed as `Control.MOUSE_FILTER_*`; the
// transpiler strips the `Control.` prefix to these globals).
constexpr int MOUSE_FILTER_STOP = 0, MOUSE_FILTER_PASS = 1, MOUSE_FILTER_IGNORE = 2;
// Control.size_flags presets used by a few layouts.
constexpr int SIZE_SHRINK_BEGIN = 0, SIZE_FILL = 1, SIZE_EXPAND = 2,
              SIZE_EXPAND_FILL = 3, SIZE_SHRINK_CENTER = 4, SIZE_SHRINK_END = 8;

template <typename T>
inline bool godot_is_type(const Variant& /*value*/) {
    return false;
}
// `node is SomeType` over a real pointer. The port collapses most Godot node
// classes to Node and builds without RTTI, so this can't dynamic_cast; treat a
// non-null pointer as matching (the scene structure guarantees the type at the
// sites that test it). Refined where a concrete subclass check matters at wiring.
template <typename T, typename U>
inline bool godot_is_type(U* ptr) { return ptr != nullptr; }

#include "scene/script_type.h"

// InputEvent hierarchy: real discrimination via InputEvent::kind (events are
// synthesized by ManagerInputRouter in main.cpp with the right tag). Matches
// Godot semantics: InputEventMouse is the base of MouseButton/MouseMotion.
template <>
inline bool godot_is_type<InputEventMouse, InputEvent>(InputEvent* e) {
    return e && (e->kind == InputEvent::KIND_MOUSE ||
                 e->kind == InputEvent::KIND_MOUSE_BUTTON ||
                 e->kind == InputEvent::KIND_MOUSE_MOTION);
}
template <>
inline bool godot_is_type<InputEventMouseButton, InputEvent>(InputEvent* e) {
    return e && e->kind == InputEvent::KIND_MOUSE_BUTTON;
}
template <>
inline bool godot_is_type<InputEventMouseMotion, InputEvent>(InputEvent* e) {
    return e && e->kind == InputEvent::KIND_MOUSE_MOTION;
}
template <>
inline bool godot_is_type<InputEventKey, InputEvent>(InputEvent* e) {
    return e && e->kind == InputEvent::KIND_KEY;
}
template <>
inline bool godot_is_type<InputEventScreenTouch, InputEvent>(InputEvent* e) {
    return e && e->kind == InputEvent::KIND_SCREEN_TOUCH;
}
template <>
inline bool godot_is_type<InputEventScreenDrag, InputEvent>(InputEvent* e) {
    return e && e->kind == InputEvent::KIND_SCREEN_DRAG;
}
template <>
inline bool godot_is_type<InputEventJoypadButton, InputEvent>(InputEvent* e) {
    return e && e->kind == InputEvent::KIND_JOYPAD_BUTTON;
}
template <>
inline bool godot_is_type<InputEventJoypadMotion, InputEvent>(InputEvent* e) {
    return e && e->kind == InputEvent::KIND_JOYPAD_MOTION;
}

// ─── Global OS / DisplayServer / Time / Engine / Viewport / GlobalSteam ──────
using godot::OS;

struct _DisplayServerData {
    std::string clipboard;
    std::string clipboard_get() const { return clipboard; }
    void clipboard_set(const std::string& v) { clipboard = v; }
};
inline _DisplayServerData DisplayServer;

struct _TimeData {
    std::string get_time_string_from_system() const { return "00:00:00"; }
    uint64_t get_ticks_msec() const { return 0; }
};
inline _TimeData Time;

struct _EngineData {
    float time_scale = 1.0f;
    void set_time_scale(float s) { time_scale = s; if (g_app) g_app->setTimeScale(s); }
};
inline _EngineData Engine;

struct _ViewportData {
    template<typename F> void connect(const std::string& sig, F&& cb) {
        if (sig == "gui_focus_changed") {
            if constexpr (std::is_invocable_v<F&, Node*>) {
                focus_runtime::changed.connect([cb = std::forward<F>(cb)]() mutable { cb(focus_runtime::get()); });
            } else {
                focus_runtime::changed.connect(std::forward<F>(cb));
            }
        }
    }
    Node* gui_get_focus_owner() const { return focus_runtime::get(); }
};
inline _ViewportData* get_viewport() { static _ViewportData vp; return &vp; }

inline PackedByteArray var_to_bytes(const Variant&) { return {}; }
inline Variant bytes_to_var(const PackedByteArray&) { return {}; }

// GlobalSteam — local offline Wii U dual-screen multiplayer identity & lobby state.
// Replaces Steam P2P with in-process local 2-player routing (TV + GamePad).
struct GlobalSteamData {
    static constexpr int PACKET_READ_LIMIT = 32;
    int appid = 2835570;
    Variant DATA;
    int LOBBY_ID = 0;
    GdArray<Variant> LOBBY_MEMBERS = {};
    GdArray<int> USER_ID_LIST_TO_IGNORE = {};
    bool LOBBY_INVITE_ARG = false;
    int STEAM_ID = 1001;
    std::string STEAM_NAME = "Player 1";
    bool ONLINE = true;
    int HOST_ID = 1001;
    bool is_lobby_friends_only = true;
    int lobby_player_limit = 2;

    // Wii U local dual-screen multiplayer state (TV = index 0, GamePad/DRC = index 1)
    bool local_dual_screen = true;
    int local_player_ids[2] = {1001, 1002};
    std::string local_player_names[2] = {"Player 1", "Player 2"};
    Node* local_player_props[2] = {nullptr, nullptr};
    // Per-screen post-process & pause overrides (so death greyscale/mute and
    // pause menus affect ONLY the relevant player's screen on TV or GamePad).
    float screen_saturation[2] = {-1.0f, -1.0f}; // <0 = use scene default
    float screen_brightness[2] = {-1.0f, -1.0f}; // <0 = use scene default
    CompressedTexture2D* screen_cursor[2] = {nullptr, nullptr};
    Vec2 screen_cursor_hotspot[2] = {{12.0f, 0.0f}, {12.0f, 0.0f}};
    int pause_owner_screen = -1;                 // -1 = closed, 0 = TV, 1 = DRC
    bool intro_split_active = false;             // true while MP intro plays per-socket camera tracks
    std::string intro_animator_path;

    std::string get_player_name(int user_id) const {
        for (const auto& m : LOBBY_MEMBERS) {
            if (m["steam_id"].asInt() == user_id) return m["steam_name"].asString();
        }
        if (user_id == local_player_ids[0]) return local_player_names[0];
        if (user_id == local_player_ids[1]) return local_player_names[1];
        return "PLAYER";
    }
    int screen_for_user(int user_id) const {
        if (user_id == local_player_ids[0]) return 0;
        if (user_id == local_player_ids[1]) return 1;
        return -1;
    }
    int screen_index_for_user(int user_id) const { return screen_for_user(user_id); }
    bool is_local_player(int user_id) const {
        return user_id == local_player_ids[0] || (local_dual_screen && user_id == local_player_ids[1]);
    }
    void configureOfflineLocalLobby(int tvId, const std::string& tvName,
                                    int drcId, const std::string& drcName) {
        if (tvId <= 0) tvId = 1001;
        if (drcId <= 0 || drcId == tvId) {
            drcId = (tvId < 0x3FFFFFFF) ? (tvId + 1) : 1;
        }
        local_dual_screen = true;
        local_player_ids[0] = tvId;
        local_player_ids[1] = drcId;
        local_player_names[0] = tvName;
        local_player_names[1] = drcName;
        STEAM_ID = tvId;
        HOST_ID = tvId;
        STEAM_NAME = tvName;
        ONLINE = true;
        LOBBY_ID = 1;
        lobby_player_limit = 2;
        is_lobby_friends_only = true;
        LOBBY_MEMBERS.clear();
        LOBBY_MEMBERS.push_back(Variant(GdDict{{"steam_id", tvId}, {"steam_name", tvName}}));
        LOBBY_MEMBERS.push_back(Variant(GdDict{{"steam_id", drcId}, {"steam_name", drcName}}));
    }
};
inline GlobalSteamData GlobalSteam;

// ─── Node method stubs ────────────────────────────────────────────────────────
// Some generated code calls methods that don't exist on the runtime Node class
// (they're Godot 4 MeshInstance3D / VisualInstance3D methods).  We provide
// no-op stubs via free functions so the code compiles.

inline void _stub_set_surface_override_material(void* /*node*/, int /*surf*/, void* /*mat*/) {}

// Macro to silence "no member named set_surface_override_material"
// Used in blinker_branch.cpp and similar files.
// We can't easily add it to Node without breaking other things, so we use a
// no-op forwarding macro here that catches the ->method() pattern.
// (If the pointer is a Node*, these calls already fail to compile; stub them.)

// ─── self / node pointer ──────────────────────────────────────────────────────
// GDScript `self` → `this`.  Some transpiler output also emits `node` directly
// (from get_parent() mapping) when `self` isn't the right target.
// Both are safe aliases for `this` inside class method bodies.
#ifndef self
#define self this
#endif
// NOTE: `node` as a bare identifier is NOT aliased here because it conflicts with
// the `Node` class name in scope.  Files that emit `node->parent` instead of
// `this->parent` are marked TRANSPILER: and require manual fix.
// The GODOT_API_MAP translate get_parent() → node->parent is intentional when
// `node` refers to an @onready ref or param named `node`.

// ─── Godot autoload singletons ────────────────────────────────────────────────
// In Godot, autoload scripts become global singletons accessible by class name.
// Mirror that pattern here: each is a global instance declared extern.
// In C++, a variable can shadow a class name at the same scope; qualified-name
// lookup (ClassName::method) still resolves to the class, so method definitions
// in generated .cpp files continue to compile correctly.

// Include the full generated GlobalVariables class so extern below is not incomplete.
// generated/global_variables.h → core/timer_queue.h → core/open_br_global.h (no cycle).
#include "../generated/global_variables.h"
extern GlobalVariables GlobalVariables;  // global singleton (defined in main.cpp)

// ── Other Godot autoloads referenced as instances in generated code ───────────
// These are lightweight stubs so that GlobalVariables.field-style accesses compile.

struct _OpenBRConfigData {
    bool controller_enabled = false;
    bool colorblind = false;
    mutable std::unordered_map<std::string,std::unordered_map<std::string,Variant>> values;
    mutable std::string loadedRoot;
    void load() const {
        if(loadedRoot == godot_files::userRoot || godot_files::userRoot.empty()) return;
        loadedRoot = godot_files::userRoot; values.clear();
        auto file=FileAccess::open("user://options.ini",FileAccess::READ);
        if(!file) return;
        std::istringstream lines(file->get_as_text());
        std::string line,section;
        while(std::getline(lines,line)) {
            line=gd_strip_edges(line);
            if(line.empty() || line[0]==';' || line[0]=='#') continue;
            if(line.front()=='[' && line.back()==']') { section=line.substr(1,line.size()-2); continue; }
            auto equal=line.find('=');
            if(equal!=std::string::npos) values[section][gd_strip_edges(line.substr(0,equal))]=JSON::parse_string(gd_strip_edges(line.substr(equal+1)));
        }
    }
    void save() const {
        auto file=FileAccess::open("user://options.ini",FileAccess::WRITE);
        if(!file) return;
        for(const auto& [section,entries]:values) {
            file->store_string("["+section+"]\n");
            for(const auto& [key,value]:entries) file->store_string(key+"="+JSON::stringify(value)+"\n");
            file->store_string("\n");
        }
    }
    template<class T> T fetch(const std::string& section,const std::string& key,const T& fallback) const {
        load(); const auto group=values.find(section);
        if(group==values.end()) return fallback;
        const auto found=group->second.find(key);
        if(found==group->second.end()) return fallback;
        return static_cast<T>(found->second);
    }
    std::string fetch(const std::string& section,const std::string& key,const char* fallback) const {
        return fetch(section,key,std::string(fallback));
    }
    std::string fetch(const std::string& section,const std::string& key) const {
        return fetch(section,key,std::string{});
    }
    template<class T> void put(const std::string& section,const std::string& key,const T& value) {
        load(); values[section][key]=Variant(value); save();
    }
    bool hasKey(const std::string& section,const std::string& key) const {
        load(); auto group=values.find(section); return group!=values.end() && group->second.count(key);
    }
    std::vector<std::string> keys(const std::string& section) const {
        load(); std::vector<std::string> result;
        if(auto group=values.find(section);group!=values.end()) for(const auto& entry:group->second) result.push_back(entry.first);
        std::sort(result.begin(),result.end()); return result;
    }
    void remove(const std::string& section,const std::string& key) { load(); values[section].erase(key); save(); }
    void removeSection(const std::string& section) { load(); values.erase(section); save(); }
};
extern _OpenBRConfigData OpenBRConfig;

struct _SceneChangerData {
    void change_scene(const std::string& s) { if (g_app) g_app->reloadScene(s); }
    void change(const std::string& s) { change_scene(s); }
};
extern _SceneChangerData SceneChanger;

struct _InputMapData {
    bool has_action(const std::string& /*a*/) const { return false; }
    std::vector<std::string> get_actions() const { return {}; }
    std::vector<Variant> action_get_events(const std::string& action) const {
#ifdef __WIIU__
        if (action == "exit game") {
            return {Variant("-"), Variant("-(Controller)")};
        }
#endif
        const std::string display = settings_bridge::bindingText ? settings_bridge::bindingText(action) : std::string{};
        const auto split = display.find(", ");
        return {Variant(display.substr(0,split)),Variant((split==std::string::npos ? display : display.substr(split+2)) + " (Controller)")};
    }
    void action_erase_events(const std::string& /*action*/) {}

    template <typename T>
    void action_add_event(const std::string& /*action*/, const T& /*value*/) {}
};
extern _InputMapData InputMap;

// Platform viewport size used by the source's aspect-ratio layout adjustment.
struct PlatformWindow { Vec2 size{1280,720}; };
inline PlatformWindow* get_window() { static PlatformWindow window; return &window; }
template<class T> decltype(auto) gd_iter(T&& items) { return std::forward<T>(items); }
inline GdArray<int> gd_iter(int count) { GdArray<int> result; for (int i=0;i<count;++i) result.push_back(i); return result; }
inline Node* gd_node(Node* value) { return value; }
inline Node* gd_node(const Variant& value) { return static_cast<Node*>(value); }
inline void gd_dispatch_action(Node* handler,const std::string& action) {
    if (!handler) return;
    if (handler->scriptInstance) handler = handler->scriptInstance;
    if (auto method = handler->resolveScriptMethod("action",1)) {
        Variant value(action); runtime_owner::Guard guard(handler->lifetime);
        method(std::span<const Variant>(&value,1));
    }
}

inline CompressedTexture2D* gd_load_texture(const std::string& path) {
    static std::unordered_map<std::string,std::unique_ptr<CompressedTexture2D>> textures;
    auto& texture = textures[path];
    if (!texture) texture = std::make_unique<CompressedTexture2D>(path);
    return texture.get();
}

template<class T> auto gd_number(T value) { return value; }
inline double gd_number(const Variant& value) { return value.asDouble(); }
template<class T,class U> auto gd_max(T a,U b) {
    using R = std::common_type_t<decltype(gd_number(a)),decltype(gd_number(b))>;
    return std::max(static_cast<R>(gd_number(a)),static_cast<R>(gd_number(b)));
}
template<class T,class U> auto gd_min(T a,U b) {
    using R = std::common_type_t<decltype(gd_number(a)),decltype(gd_number(b))>;
    return std::min(static_cast<R>(gd_number(a)),static_cast<R>(gd_number(b)));
}
template<class T> double gd_log(T value) { return std::log(static_cast<double>(gd_number(value))); }
template<class T,class U> double gd_pow(T a,U b) { return std::pow(static_cast<double>(gd_number(a)),static_cast<double>(gd_number(b))); }
