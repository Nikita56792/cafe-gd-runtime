#pragma once
#include "runtime_owner.h"
#include <deque>
#include <functional>
#include <string>
#include <variant>
#include <vector>
#include <unordered_map>
#include <algorithm>
#include <cstdint>
#include <cctype>
#include <coroutine>
#include <span>
#include <limits>

// Pull in game-wide globals (OpenBRGlobal) for all generated translation units.
#include "open_br_global.h"
// Vec2/Vec3 — so a Variant (untyped GDScript var) can cache a position/transform
// (e.g. SignatureManager.origpos_shotgun) and round-trip back to node->position.
#include "../math/math.h"

// A Variant can hold a node ref (e.g. a raycast result's `collider`); the pointer
// member only needs a forward declaration here.
class Node;
struct InputEvent;

// ─── Handle types ────────────────────────────────────────────────────────────
// Thin integer handles used by generated code to refer to audio channels,
// timers, and tweens.  Value 0 / -1 = invalid / unused.

using AudioChannelHandle = int;
using TimerHandle        = int;
using TweenHandle        = int;

// ─── Variant ─────────────────────────────────────────────────────────────────
// Minimal Godot-Variant stand-in used by generated update()/onInput() sigs.
// Can hold bool, int, float, or string.  For _process(delta), the value is
// always a float — retrieve it with var.asFloat().

struct GdDict;

struct Variant {
    using Array = GdArray<Variant>;
    using Dictionary = GdDict;
    using ArrayRef = std::shared_ptr<Array>;
    using DictionaryRef = std::shared_ptr<Dictionary>;
    using Storage = std::variant<std::monostate, bool, int, int64_t, float, double,
                                 std::string, Vec3, Vec2, Vec4, ArrayRef, DictionaryRef, Node*, InputEvent*>;
    Storage value;

    Variant() = default;
    Variant(std::nullptr_t) {}
    Variant(Node* v) : value(v) {}
    Variant(InputEvent* v) : value(v) {}
    Variant(bool v) : value(v) {}
    Variant(int v) : value(v) {}
    Variant(int64_t v) : value(v) {}
    Variant(std::size_t v) : value(static_cast<int64_t>(v)) {}
    Variant(float v) : value(v) {}
    Variant(double v) : value(v) {}
    Variant(const char* v) : value(std::string(v)) {}
    Variant(std::string v) : value(std::move(v)) {}
    Variant(const Vec3& v) : value(v) {}
    Variant(const Vec2& v) : value(v) {}
    Variant(const Vec4& v) : value(v) {}
    Variant(const Color& v) : value(Vec4{v.r, v.g, v.b, v.a}) {}
    Variant(const Array& v) : value(std::make_shared<Array>(v)) {}
    Variant(Dictionary v);
    Variant(std::unordered_map<std::string, Variant> v);
    template<typename T, typename = std::enable_if_t<!std::is_same_v<T, Variant>>>
    Variant(const GdArray<T>& v) {
        auto arr = std::make_shared<Array>();
        arr->reserve(v.size());
        for (const auto& e : v) arr->push_back(Variant(e));
        value = std::move(arr);
    }

    double asDouble() const {
        return std::visit([](const auto& item) -> double {
            if constexpr (std::is_arithmetic_v<std::decay_t<decltype(item)>>) return static_cast<double>(item);
            return 0.0;
        }, value);
    }
    float asFloat() const { return static_cast<float>(asDouble()); }
    int asInt() const {
        // C++ float-to-integer conversion is undefined outside the integer range.
        const double number = asDouble();
        if (!std::isfinite(number)) return 0;
        return static_cast<int>(std::clamp(number,
            static_cast<double>(std::numeric_limits<int>::min()),
            static_cast<double>(std::numeric_limits<int>::max())));
    }
    bool asBool() const;
    const Array* array() const {
        if (auto* items = std::get_if<ArrayRef>(&value)) return items->get();
        return nullptr;
    }
    const Dictionary* dictionary() const {
        if (auto* items = std::get_if<DictionaryRef>(&value)) return items->get();
        return nullptr;
    }
    bool isNil() const { return std::holds_alternative<std::monostate>(value); }
    std::string asString() const {
        if (auto* s = std::get_if<std::string>(&value)) return *s;
        return {};
    }
    // GDScript str(v): a printable string for the held value (int/float/bool/…),
    // not just the string alternative. Used by gd_str() / string concatenation.
    std::string toStr() const {
        return std::visit([](const auto& v) -> std::string {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, std::string>) return v;
            else if constexpr (std::is_same_v<T, bool>)   return v ? "true" : "false";
            else if constexpr (std::is_same_v<T, Vec3>)
                return "(" + std::to_string(v.x) + ", " + std::to_string(v.y) + ", " + std::to_string(v.z) + ")";
            else if constexpr (std::is_same_v<T, Vec2>)
                return "(" + std::to_string(v.x) + ", " + std::to_string(v.y) + ")";
            else if constexpr (std::is_arithmetic_v<T>) return std::to_string(v);
            else if constexpr (std::is_same_v<T, ArrayRef>) return "[Array]";
            else if constexpr (std::is_same_v<T, DictionaryRef>) return "{Dictionary}";
            else return "<null>";
        }, value);
    }
    Vec3 asVec3() const {
        if (auto* p = std::get_if<Vec3>(&value)) return *p;
        return {0.0f, 0.0f, 0.0f};
    }
    Vec2 asVec2() const {
        if (auto* p = std::get_if<Vec2>(&value)) return *p;
        return {0.0f, 0.0f};
    }
    Vec4 asVec4() const {
        if (auto* p = std::get_if<Vec4>(&value)) return *p;
        return {0.0f, 0.0f, 0.0f, 1.0f};
    }
    bool isVec3() const { return std::holds_alternative<Vec3>(value); }
    bool isVec2() const { return std::holds_alternative<Vec2>(value); }
    bool isVec4() const { return std::holds_alternative<Vec4>(value); }

    operator float()       const { return asFloat(); }
    operator int()         const { return asInt(); }
    // Direct size_t conversion so `array[variant]` (a Variant used as an index)
    // isn't ambiguous between the int/float/bool conversions for operator[](size_t).
    operator std::size_t() const { return (std::size_t)asInt(); }
    operator bool()        const { return asBool(); }
    operator std::string() const { return asString(); }
    operator Vec3()        const { return asVec3(); }
    operator Vec2()        const { return asVec2(); }
    operator Vec4()        const { return asVec4(); }
    operator Color()       const { Vec4 v = asVec4(); return Color(v.x, v.y, v.z, v.w); }
    Node* asNode() const { if (auto ptr = std::get_if<Node*>(&value)) return *ptr; return nullptr; }
    operator Node*() const { return asNode(); }
    template<typename T>
        requires (!std::is_void_v<T> && !std::is_same_v<T, Node> && requires { sizeof(T); } && std::is_base_of_v<Node, T>)
    operator T*() const { return static_cast<T*>(asNode()); }
    operator Array() const { return array() ? *array() : Array{}; }
    operator Dictionary() const;
    operator std::unordered_map<std::string, Variant>() const;

    // The transpiler's `.`→`->` member-access pass can't tell a Variant value
    // from a pointer, so it may emit `v->asFloat()`. Let `->` resolve to self so
    // both `v.asFloat()` and `v->asFloat()` compile.
    Variant*       operator->()       { return this; }
    const Variant* operator->() const { return this; }

    // Needed by GdArray<Variant>::has/find/erase (std::find) and `==` comparisons.
    bool operator==(const Variant& o) const;
    bool operator!=(const Variant& o) const { return !(*this == o); }
    bool operator==(const GdDict& o) const;
    bool operator!=(const GdDict& o) const { return !(*this == o); }
    bool operator<(const Variant& o) const { return asDouble() < o.asDouble(); }
    bool operator<=(const Variant& o) const { return asDouble() <= o.asDouble(); }
    bool operator>(const Variant& o) const { return asDouble() > o.asDouble(); }
    bool operator>=(const Variant& o) const { return asDouble() >= o.asDouble(); }

    // Numeric compound-assignment for a Variant used as a counter/scalar (the
    // implicit conversions make `variant -= 1` etc. ambiguous otherwise).
    double operator-() const { return -asDouble(); }
    friend double operator+(const Variant& a,const Variant& b) { return a.asDouble()+b.asDouble(); }
    friend double operator*(const Variant& a,const Variant& b) { return a.asDouble()*b.asDouble(); }
    friend double operator-(const Variant& a,const Variant& b) { return a.asDouble()-b.asDouble(); }
    friend double operator/(const Variant& a,const Variant& b) { return a.asDouble()/b.asDouble(); }
    friend double operator/(double a,const Variant& b) { return a/b.asDouble(); }
    friend double operator-(double a,const Variant& b) { return a-b.asDouble(); }
    friend double operator+(double a,const Variant& b) { return a+b.asDouble(); }
    friend double operator+(const Variant& a,double b) { return a.asDouble()+b; }
    friend double operator+(const Variant& a,int b) { return a.asDouble()+b; }
    friend double operator+(const Variant& a,float b) { return a.asDouble()+b; }
    friend double operator+(int a,const Variant& b) { return a+b.asDouble(); }
    friend double operator+(float a,const Variant& b) { return a+b.asDouble(); }
    friend Vec3 operator+(const Vec3& a, const Variant& b) { return a + b.asVec3(); }
    friend Vec3 operator-(const Vec3& a, const Variant& b) { return a - b.asVec3(); }
    friend Vec3 operator+(const Variant& a, const Vec3& b) { return a.asVec3() + b; }
    friend Vec3 operator-(const Variant& a, const Vec3& b) { return a.asVec3() - b; }
    friend float& operator+=(float& a, const Variant& b) { a += b.asFloat(); return a; }
    friend float& operator-=(float& a, const Variant& b) { a -= b.asFloat(); return a; }
    Variant& operator+=(double d) { value = asFloat() + (float)d; return *this; }
    Variant& operator-=(double d) { value = asFloat() - (float)d; return *this; }
    Variant& operator*=(double d) { value = asFloat() * (float)d; return *this; }
    Variant& operator/=(double d) { value = asFloat() / (float)d; return *this; }

    // Explicit numeric comparisons so `variant <op> <number>` isn't ambiguous
    // between the implicit int/float/bool conversions.
    bool operator< (double o) const { return asFloat() <  o; }
    bool operator<=(double o) const { return asFloat() <= o; }
    bool operator> (double o) const { return asFloat() >  o; }
    bool operator>=(double o) const { return asFloat() >= o; }
    friend bool operator>(double a,const Variant& b) { return a>b.asDouble(); }
    friend bool operator<(double a,const Variant& b) { return a<b.asDouble(); }
    friend bool operator>=(double a,const Variant& b) { return a>=b.asDouble(); }
    friend bool operator<=(double a,const Variant& b) { return a<=b.asDouble(); }
    bool operator==(int o) const { return asInt() == o; }
    bool operator!=(int o) const { return asInt() != o; }
    friend bool operator==(int a, const Variant& b) { return a == b.asInt(); }
    friend bool operator!=(int a, const Variant& b) { return a != b.asInt(); }
    bool operator==(const std::string& o) const { return asString() == o; }
    bool operator!=(const std::string& o) const { return asString() != o; }
    friend bool operator==(const std::string& a, const Variant& b) { return a == b.asString(); }
    friend bool operator!=(const std::string& a, const Variant& b) { return a != b.asString(); }
    bool operator==(const char* o) const { return asString() == o; }
    bool operator!=(const char* o) const { return asString() != o; }
    bool operator==(std::nullptr_t) const { return isNil(); }
    bool operator!=(std::nullptr_t) const { return !isNil(); }

    Variant* begin() { return const_cast<Variant*>(std::as_const(*this).begin()); }
    Variant* end() { return const_cast<Variant*>(std::as_const(*this).end()); }
    const Variant* begin() const {
        const auto* items = array();
        return items && !items->empty() ? items->data() : this;
    }
    const Variant* end() const {
        const auto* items = array();
        return items && !items->empty() ? items->data() + items->size() : this;
    }
    std::size_t size() const;
    bool empty() const { return size() == 0; }
    bool is_empty() const { return empty(); }
    Variant& operator=(std::initializer_list<Variant> items) { value = std::make_shared<Array>(items); return *this; }
    Variant& operator[](int index) { return (*this)[static_cast<std::size_t>(index)]; }
    Variant operator[](int index) const { return (*this)[static_cast<std::size_t>(index)]; }
    Variant& operator[](std::size_t index) {
        auto* items = std::get_if<ArrayRef>(&value);
        if (items && *items && index < (*items)->size()) return (**items)[index];
        static Variant invalid; invalid = Variant{}; return invalid;
    }
    Variant& operator[](const std::string& key);
    Variant& operator[](const char* key) { return (*this)[std::string(key)]; }
    Variant& operator[](const Variant& key) {
        if (std::holds_alternative<std::string>(key.value)) return (*this)[key.asString()];
        return (*this)[static_cast<std::size_t>(key.asInt())];
    }
    Variant operator[](std::size_t index) const {
        const auto* items = array();
        return items && index < items->size() ? (*items)[index] : Variant{};
    }
    Variant get(const std::string& key, const Variant& fallback) const;
    Variant get(const std::string& key) const { return get(key, Variant{}); }
    Variant operator[](const std::string& key) const { return get(key); }
    Variant operator[](const char* key) const { return get(key); }
    Variant operator[](const Variant& key) const {
        if (std::holds_alternative<std::string>(key.value)) return get(key.asString());
        return (*this)[static_cast<std::size_t>(key.asInt())];
    }
    GdArray<Variant> values() const;
    GdArray<Variant> keys() const;
    Variant duplicate(bool deep = false) const;
    void shuffle() { if (auto* items = std::get_if<ArrayRef>(&value); items && *items) (*items)->shuffle(); }
    void sort() { if (auto* items = std::get_if<ArrayRef>(&value); items && *items) (*items)->sort(); }
    Variant pick_random() const { const auto* items = array(); return items ? items->pick_random() : Variant{}; }
    void remove_at(int i) { if (auto* items = std::get_if<ArrayRef>(&value); items && *items) (*items)->remove_at(i); }
    void clear();
    Node* get_child(int index) const;
    int get_child_count() const;
    GdArray<Variant> getChildrenArray() const;
    bool is_action_pressed(const std::string&, bool = false) const { return false; }
    bool is_action(const std::string&) const { return false; }
    void push_back(const Variant& item) {
        if (std::holds_alternative<std::monostate>(value)) value = std::make_shared<Array>();
        if (auto* items = std::get_if<ArrayRef>(&value); items && *items) (*items)->push_back(item);
    }
    void append(const Variant& item) { push_back(item); }
    void erase(const Variant& key);
    bool has(const Variant& key) const { return count(key) > 0; }
    int count(const Variant& key) const;
    // Permissive string/node accessors for untyped-Variant edge cases.
    std::string to_upper() const { std::string s = asString(); for (auto& c : s) c = (char)::toupper((unsigned char)c); return s; }
    std::string to_lower() const { std::string s = asString(); for (auto& c : s) c = (char)::tolower((unsigned char)c); return s; }
    // GDScript String methods used on untyped (Variant) path/text vars.
    std::string as_text()    const { return asString(); }
    int rfind(const std::string& s) const {
        auto p = asString().rfind(s); return p == std::string::npos ? -1 : (int)p; }
    int find(const std::string& s) const {
        auto p = asString().find(s);  return p == std::string::npos ? -1 : (int)p; }
    std::string left(int n)  const { std::string s = asString(); return s.substr(0, n < 0 ? 0 : (std::size_t)n); }
    std::string right(int n) const { std::string s = asString(); n = n < 0 ? 0 : n; return (std::size_t)n >= s.size() ? s : s.substr(s.size() - n); }
    std::string trim_suffix(const std::string& suf) const {
        std::string s = asString();
        return (s.size() >= suf.size() && s.compare(s.size()-suf.size(), suf.size(), suf)==0)
               ? s.substr(0, s.size()-suf.size()) : s; }
    std::string trim_prefix(const std::string& pre) const {
        std::string s = asString();
        return (s.rfind(pre, 0) == 0) ? s.substr(pre.size()) : s; }
    Node* parent = nullptr;
    Mat4 globalTransform() const { return Mat4::identity(); }
    void queueFree();
    void play(const std::string&) {}
    void stop() {}

    // ── Permissive "dynamic node view" ──────────────────────────────────────
    // Untyped GDScript vars (typed Variant here) sometimes hold a Node and are
    // accessed with Node3D / Label / Control properties through a path the
    // node-type inference can't see (loop vars, get_child() chains, signal args).
    // These settable fields / no-op methods let such dynamic access COMPILE; the
    // correct Node* is restored during behaviour wiring (the value is unused at
    // runtime on a real Variant).
    Vec3        position{0, 0, 0};
    Vec3        scale{1, 1, 1};
    Vec3        rotation_degrees{0, 0, 0};
    Vec4        modulateColor{1, 1, 1, 1};
    bool        visible = true;
    int         visible_characters = -1;
    float       visible_ratio = 1.0f;
    float       v_offset = 0.0f;
    float       h_offset = 0.0f;
    float       fov = 75.0f;
    int         mouse_filter = 0;
    std::string text;
    // Godot physics raycast result keys (intersect_ray() returns a Dictionary;
    // here a Variant): collider/normal/position. position is above; the rest:
    Node*       collider = nullptr;
    Vec3        normal{0, 0, 0};
    float       cutoff_hz = 5000.0f;   // AudioEffectFilter (low-pass) cutoff
    float       light_energy = 1.0f;   // when a Variant aliases a Light3D
    void*       texture = nullptr;
    // Stats-dictionary keys read back via GDScript dict.key dot-access from a
    // FileAccess.get_var() Variant (EndingManager stats screen). Bound at wiring.
    int shots_fired = 0, shells_ejected = 0, doors_kicked = 0, cigs_smoked = 0,
        rounds_beat = 0, total_cash = 0, ml_drank = 0, cigarettes_smoked = 0;
    int activeIndex = 0;   // when a Variant aliases a grid PickupIndicator
    template<typename... A> void connect(A&&...) {}
    void Press() {}
    void restart() {}
    void grab_focus() {}
    void hide() {}
    void show() {}
    Variant get_animation() const { return {}; }
};

// Insertion-ordered Godot 4 Dictionary (preserves key order so dict.values()[0/1/3]
// matches Godot's exact packet category / alias / packet_id layout).
struct GdDict {
    using value_type = std::pair<std::string, Variant>;
    std::vector<value_type> entries;

    GdDict() = default;
    GdDict(std::initializer_list<value_type> init) {
        entries.reserve(init.size());
        for (const auto& kv : init) insert_or_assign(kv.first, kv.second);
    }
    GdDict(const std::unordered_map<std::string, Variant>& m) {
        entries.reserve(m.size());
        for (const auto& kv : m) insert_or_assign(kv.first, kv.second);
    }

    GdDict* operator->() { return this; }
    const GdDict* operator->() const { return this; }

    auto begin() { return entries.begin(); }
    auto end() { return entries.end(); }
    auto begin() const { return entries.begin(); }
    auto end() const { return entries.end(); }
    std::size_t size() const { return entries.size(); }
    bool empty() const { return entries.empty(); }
    bool is_empty() const { return entries.empty(); }
    void clear() { entries.clear(); }

    auto find(const std::string& key) {
        return std::find_if(entries.begin(), entries.end(),
                            [&](const value_type& kv) { return kv.first == key; });
    }
    auto find(const std::string& key) const {
        return std::find_if(entries.begin(), entries.end(),
                            [&](const value_type& kv) { return kv.first == key; });
    }
    std::size_t count(const std::string& key) const { return find(key) != entries.end() ? 1u : 0u; }
    bool has(const std::string& key) const { return find(key) != entries.end(); }
    bool has(const Variant& key) const { return has(key.asString()); }

    void insert_or_assign(std::string key, Variant val) {
        auto it = find(key);
        if (it != entries.end()) it->second = std::move(val);
        else entries.emplace_back(std::move(key), std::move(val));
    }

    Variant& operator[](const std::string& key) {
        auto it = find(key);
        if (it != entries.end()) return it->second;
        entries.emplace_back(key, Variant{});
        return entries.back().second;
    }
    Variant& operator[](const char* key) { return (*this)[std::string(key ? key : "")]; }
    Variant& operator[](const Variant& key) { return (*this)[key.asString()]; }
    Variant operator[](const std::string& key) const {
        auto it = find(key);
        return it != entries.end() ? it->second : Variant{};
    }
    Variant operator[](const char* key) const { return (*this)[std::string(key ? key : "")]; }
    Variant operator[](const Variant& key) const { return (*this)[key.asString()]; }

    Variant get(const std::string& key, const Variant& fallback = {}) const {
        auto it = find(key);
        return it != entries.end() ? it->second : fallback;
    }
    void erase(const std::string& key) {
        auto it = find(key);
        if (it != entries.end()) entries.erase(it);
    }
    void erase(const char* key) { if (key) erase(std::string(key)); }
    void erase(const Variant& key) { erase(key.asString()); }

    GdArray<Variant> keys() const {
        GdArray<Variant> out;
        out.reserve(entries.size());
        for (const auto& kv : entries) out.push_back(Variant(kv.first));
        return out;
    }
    GdArray<Variant> values() const {
        GdArray<Variant> out;
        out.reserve(entries.size());
        for (const auto& kv : entries) out.push_back(kv.second);
        return out;
    }
    GdDict duplicate(bool deep = false) const {
        if (!deep) return *this;
        GdDict copy;
        copy.entries.reserve(entries.size());
        for (const auto& kv : entries) copy.entries.emplace_back(kv.first, kv.second.duplicate(true));
        return copy;
    }

    bool operator==(const GdDict& o) const {
        if (entries.size() != o.entries.size()) return false;
        for (const auto& kv : entries) {
            auto it = o.find(kv.first);
            if (it == o.entries.end() || it->second != kv.second) return false;
        }
        return true;
    }
    bool operator!=(const GdDict& o) const { return !(*this == o); }
    bool operator==(std::nullptr_t) const { return false; }
    bool operator!=(std::nullptr_t) const { return true; }
    operator std::unordered_map<std::string, Variant>() const {
        std::unordered_map<std::string, Variant> out;
        for (const auto& kv : entries) out[kv.first] = kv.second;
        return out;
    }
};

inline Variant::Variant(Dictionary v) : value(std::make_shared<Dictionary>(std::move(v))) {}
inline Variant::Variant(std::unordered_map<std::string, Variant> v) : value(std::make_shared<Dictionary>(v)) {}
inline bool Variant::asBool() const {
    return std::visit([](const auto& item) -> bool {
        using T = std::decay_t<decltype(item)>;
        if constexpr (std::is_arithmetic_v<T>) return item != 0;
        else if constexpr (std::is_same_v<T, std::string>) return !item.empty();
        else if constexpr (std::is_same_v<T, ArrayRef> || std::is_same_v<T, DictionaryRef>)
            return item && !item->empty();
        else if constexpr (std::is_same_v<T, Vec3> || std::is_same_v<T, Vec2>) return true;
        else return false;
    }, value);
}
inline Variant::operator Dictionary() const { return dictionary() ? *dictionary() : Dictionary{}; }
inline Variant::operator std::unordered_map<std::string, Variant>() const {
    return dictionary() ? static_cast<std::unordered_map<std::string, Variant>>(*dictionary())
                        : std::unordered_map<std::string, Variant>{};
}
inline bool Variant::operator==(const Variant& o) const {
    if (auto* a = dictionary()) {
        if (auto* b = o.dictionary()) return *a == *b;
        return false;
    }
    if (auto* a = array()) {
        if (auto* b = o.array()) return *a == *b;
        return false;
    }
    return value == o.value;
}
inline bool Variant::operator==(const GdDict& o) const {
    if (const auto* d = dictionary()) return *d == o;
    return isNil() && o.empty();
}
inline std::size_t Variant::size() const {
    if (const auto* items = array()) return items->size();
    if (const auto* items = dictionary()) return items->size();
    return 0;
}
inline Variant& Variant::operator[](const std::string& key) {
    if (auto* items = std::get_if<DictionaryRef>(&value); items && *items) return (**items)[key];
    if (isNil()) {
        value = std::make_shared<Dictionary>();
        return (**std::get_if<DictionaryRef>(&value))[key];
    }
    static Variant invalid; invalid = Variant{}; return invalid;
}
inline Variant Variant::get(const std::string& key, const Variant& fallback) const {
    if (const auto* items = dictionary()) return items->get(key, fallback);
    return fallback;
}
inline GdArray<Variant> Variant::values() const {
    if (const auto* items = dictionary()) return items->values();
    return {};
}
inline GdArray<Variant> Variant::keys() const {
    if (const auto* items = dictionary()) return items->keys();
    return {};
}
inline Variant Variant::duplicate(bool deep) const {
    if (const auto* d = dictionary()) return Variant(d->duplicate(deep));
    if (const auto* a = array()) {
        if (!deep) return Variant(*a);
        Array copy; copy.reserve(a->size());
        for (const auto& e : *a) copy.push_back(e.duplicate(true));
        return Variant(std::move(copy));
    }
    return *this;
}
inline void Variant::clear() {
    if (auto* items = std::get_if<ArrayRef>(&value); items && *items) (*items)->clear();
    if (auto* items = std::get_if<DictionaryRef>(&value); items && *items) (*items)->clear();
}
inline void Variant::erase(const Variant& key) {
    if (auto* items = std::get_if<ArrayRef>(&value); items && *items) (*items)->erase(key);
    if (auto* items = std::get_if<DictionaryRef>(&value); items && *items) (*items)->erase(key.asString());
}
inline int Variant::count(const Variant& key) const {
    if (const auto* items = array()) return static_cast<int>(std::count(items->begin(), items->end(), key));
    const std::string name = key.asString();
    if (const auto* items = dictionary()) return static_cast<int>(items->count(name));
    if (name == "collider" || name == "position" || name == "normal") return collider ? 1 : 0;
    return 0;
}

// GDScript string-builder over Variants (e.g. `for l in chararray: fullstring += l`).
// Variant's many implicit conversions make `std::string += Variant` ambiguous, so
// route it through asString() explicitly.
inline std::string& operator+=(std::string& s, const Variant& v) { return s += v.toStr(); }
inline std::string  operator+ (const std::string& s, const Variant& v) { return s + v.toStr(); }
inline std::string  operator+ (const Variant& v, const std::string& s) { return v.toStr() + s; }
inline std::string  operator+ (const Variant& v, const char* s) { return v.toStr() + s; }
inline std::string  operator+ (const char* s, const Variant& v) { return s + v.toStr(); }
// Numeric binary ops on a Variant scalar (disambiguate the implicit conversions).
inline double operator/ (const Variant& v, double d) { return v.asFloat() / d; }
inline double operator* (const Variant& v, double d) { return v.asFloat() * d; }
inline double operator- (const Variant& v, double d) { return v.asFloat() - d; }
inline double operator* (double d, const Variant& v) { return d * v.asFloat(); }

// ─── Godot value-type stand-ins used in generated method SIGNATURES ──────────
// Kept here (not godot_compat.h) so generated *headers* see them — they include
// co_task.h → timer_queue.h. godot_compat.h includes timer_queue.h too, so these
// are defined exactly once. Behaviour stubs; real input/signal routing is wired
// at integration time.
struct InputEvent {
    // Runtime type tag — the port builds without RTTI, so `event is InputEventX`
    // (godot_is_type) discriminates on this. KIND_MOUSE_BUTTON/_MOTION also count
    // as InputEventMouse (Godot hierarchy).
    enum Kind {
        KIND_GENERIC = 0, KIND_KEY, KIND_MOUSE, KIND_MOUSE_BUTTON,
        KIND_MOUSE_MOTION, KIND_SCREEN_TOUCH, KIND_SCREEN_DRAG,
        KIND_JOYPAD_BUTTON, KIND_JOYPAD_MOTION,
    };
    int  kind = KIND_GENERIC;
    bool pressed = false;
    Vec2 position{0, 0};   // pointer position (mouse/touch events)
    Vec2 velocity{0, 0};   // mouse motion velocity
    Vec2 relative{0, 0};   // relative motion
    int  button_index = 0; // mouse/joypad button (base copy so a generic InputEvent* reads it)
    int  keycode = 0;      // key (base copy so a generic InputEvent* reads it)
    int  scancode = 0;
    int  axis = 0;         // joypad axis
    float axis_value = 0.0f;
    int  player_index = -1; // -1 = broadcast, 0 = TV player, 1 = DRC/GamePad player
    // Godot actions THIS event maps to (an event is one key/button edge; the
    // dispatcher fills the matching action names). is_action_* test membership.
    std::vector<std::string> actions;
    bool hasAction(const std::string& a) const {
        for (const auto& s : actions) if (s == a) return true;
        return false;
    }
    bool is_pressed() const { return pressed; }
    bool is_action_pressed(const std::string& a, bool = false) const { return pressed && hasAction(a); }
    bool is_action_released(const std::string& a) const { return !pressed && hasAction(a); }
    bool is_action(const std::string& a) const { return hasAction(a); }
};
struct InputEventKey : InputEvent {
    InputEventKey() { kind = KIND_KEY; }
    std::string as_text_key_label() const { return {}; }
};
// Godot mouse button event + button-index constants (the desktop original uses
// mouse clicks for table interaction; the Wii U port routes the GamePad pointer
// through the same paths — see ManagerInputRouter in main.cpp).
struct InputEventMouseButton : InputEvent {
    InputEventMouseButton() { kind = KIND_MOUSE_BUTTON; }
    bool double_click = false;
};
struct InputEventMouseMotion : InputEvent {
    InputEventMouseMotion() { kind = KIND_MOUSE_MOTION; }
};
struct InputEventJoypadButton : InputEvent {
    InputEventJoypadButton() { kind = KIND_JOYPAD_BUTTON; }
};
struct InputEventJoypadMotion : InputEvent {
    InputEventJoypadMotion() { kind = KIND_JOYPAD_MOTION; }
};
// Base mouse event + touchscreen event (`is InputEventMouse` matches the whole
// mouse family via the kind tag; ScreenTouch/Drag are their own kinds).
struct InputEventMouse : InputEvent {
    InputEventMouse() { kind = KIND_MOUSE; }
};
struct InputEventScreenTouch : InputEvent {
    InputEventScreenTouch() { kind = KIND_SCREEN_TOUCH; }
    int index = 0;
};
struct InputEventScreenDrag : InputEvent {
    InputEventScreenDrag() { kind = KIND_SCREEN_DRAG; }
    Vec2 relative{0, 0};
};
enum {
    MOUSE_BUTTON_LEFT = 1, MOUSE_BUTTON_RIGHT = 2, MOUSE_BUTTON_MIDDLE = 3,
    MOUSE_BUTTON_WHEEL_UP = 4, MOUSE_BUTTON_WHEEL_DOWN = 5,
};

// Deferred calls run in emission order, including calls added during a flush.
namespace deferred_calls {

inline std::deque<std::function<void()>> pending;
inline bool flushing = false;

inline void push(std::function<void()> call) { pending.push_back(std::move(call)); }

inline void flush() {
    if (flushing) return;
    flushing = true;
    while (!pending.empty()) {
        auto call = std::move(pending.front());
        pending.pop_front();
        call();
    }
    flushing = false;
}

} // namespace deferred_calls

// Signals retain the receiver's lifetime context. A callback registered while
// emitting is visible on the next emission, including a nested emission.
class GodotSignal {
    using Arguments = std::span<const Variant>;
    struct Connection {
        runtime_owner::Context owner;
        std::function<void(Arguments)> callback;
        bool once = false;
        bool deferred = false;
        bool connected = true;
    };
    using Connections = std::vector<std::shared_ptr<Connection>>;
    std::shared_ptr<Connections> callbacks_;

    template<typename F> bool add(F&& callback, bool once, bool deferred = false) {
        if constexpr (std::is_invocable_v<F&>) {
            if (!callbacks_) callbacks_ = std::make_shared<Connections>();
            callbacks_->push_back(std::make_shared<Connection>(Connection{
                runtime_owner::current,
                [callback = std::forward<F>(callback)](Arguments) mutable { callback(); },
                once, deferred
            }));
        } else if constexpr (std::is_invocable_v<F&, Arguments>) {
            if (!callbacks_) callbacks_ = std::make_shared<Connections>();
            callbacks_->push_back(std::make_shared<Connection>(Connection{
                runtime_owner::current, std::forward<F>(callback), once, deferred
            }));
        } else {
            return false;
        }
        return true;
    }

public:
    std::string name;
    GodotSignal() = default;
    GodotSignal(const GodotSignal&) = delete;
    GodotSignal& operator=(const GodotSignal&) = delete;
    ~GodotSignal() { disconnect(); }
    GodotSignal* operator->() { return this; }
    const GodotSignal* operator->() const { return this; }

    template<typename F> bool connect(F&& callback) {
        return add(std::forward<F>(callback), false);
    }
    template<typename F> bool connectOnce(F&& callback) {
        return add(std::forward<F>(callback), true);
    }
    template<typename F> bool connectDeferred(F&& callback, bool once = false) {
        return add(std::forward<F>(callback), once, true);
    }
    void disconnect() {
        if (!callbacks_) return;
        for (const auto& connection : *callbacks_) connection->connected = false;
        callbacks_.reset();
    }

    void emitValues(Arguments values) {
        const auto registered = callbacks_;
        if (!registered) return;
        const auto active = *registered;
        for (const auto& connection : active) {
            if (!connection->connected || !connection->owner.alive()) continue;
            if (connection->once) connection->connected = false;
            if (connection->deferred) {
                deferred_calls::push(
                    [connection, args = std::vector<Variant>(values.begin(), values.end())] {
                        if (!connection->owner.alive()) return;
                        runtime_owner::Guard guard(connection->owner);
                        connection->callback(args);
                    });
            } else {
                runtime_owner::Guard guard(connection->owner);
                connection->callback(values);
            }
        }
        std::erase_if(*registered, [](const auto& c) { return !c->connected || !c->owner.alive(); });
    }
    template<typename... A> void emit(A&&... args) {
        if constexpr (sizeof...(A) && (std::is_constructible_v<Variant, A&&> && ...)) {
            const Variant values[] = {Variant(std::forward<A>(args))...};
            emitValues(values);
        } else {
            emitValues({});
        }
    }

};

namespace frame_events {
inline GodotSignal process;
}

// Godot SceneTree handle (await/timer paths use g_timers; root returns current scene).
struct SceneTree {
    bool paused = false;
    struct RootProxy {
        GdArray<Node*> getChildrenArray() const;
    };
    RootProxy rootStorage;
    RootProxy* root = &rootStorage;
};

// Godot Packed*Array are defined in math/math.h as GdArray (so the GDScript
// Array methods work); math.h is included by every generated header via node.h.

// ─── TimerQueue ───────────────────────────────────────────────────────────────
// Lightweight one-shot & repeating timer dispatcher driven by update().
// Mirrors get_tree().create_timer(t) → TimerHandle pattern used in generated
// code.  Awaited timers (marked TRANSPILER:await) are converted to callbacks
// at integration time.

class TimerQueue {
    struct Timer {
        int handle = 0;
        float delay = 0.0f;
        float elapsed = 0.0f;
        bool repeat = false;
        bool done = false;
        bool processAlways = true;
        bool ignoreTimeScale = false;
        runtime_owner::Context owner;
        std::function<void()> callback;
    };
    std::vector<std::shared_ptr<Timer>> entries_;
    int nextHandle_ = 0;
    bool updating_ = false;
    bool clearedDuringUpdate_ = false;

    TimerHandle schedule(float delay, bool repeat, std::function<void()> callback,
                         bool processAlways = true, bool ignoreTimeScale = false) {
        auto timer = std::make_shared<Timer>();
        timer->handle = ++nextHandle_;
        timer->delay = delay;
        timer->repeat = repeat;
        timer->processAlways = processAlways;
        timer->ignoreTimeScale = ignoreTimeScale;
        timer->owner = runtime_owner::current;
        timer->callback = std::move(callback);
        entries_.push_back(timer);
        return timer->handle;
    }

public:
    TimerHandle createOneShot(float delay, std::function<void()> callback = {}) {
        return schedule(delay, false, std::move(callback));
    }

    TimerHandle createSceneTimer(float delay, bool processAlways, bool ignoreTimeScale,
                                 std::function<void()> callback) {
        return schedule(delay, false, std::move(callback), processAlways, ignoreTimeScale);
    }

    TimerHandle createRepeating(float interval, std::function<void()> callback) {
        return schedule(interval, true, std::move(callback));
    }

    void cancel(TimerHandle handle) {
        for (const auto& timer : entries_) {
            if (timer->handle == handle) {
                timer->done = true;
                return;
            }
        }
    }

    void update(float dt) { update(dt, dt, false); }

    void update(float scaledDelta, float realDelta, bool paused) {
        update(scaledDelta, realDelta, [paused] { return paused; });
    }

    template<class IsPaused>
    void update(float scaledDelta, float realDelta, IsPaused isPaused) {
        if (updating_) return;
        updating_ = true;
        clearedDuringUpdate_ = false;
        // Callbacks can pause the tree, cancel timers, or schedule work for next frame.
        const std::size_t count = entries_.size();
        for (std::size_t i = 0; i < count && !clearedDuringUpdate_; ++i) {
            const auto timer = entries_[i];
            if (timer->done || !timer->owner.alive() || (!timer->processAlways && isPaused())) continue;
            timer->elapsed += timer->ignoreTimeScale ? realDelta : scaledDelta;
            if (!(timer->elapsed >= timer->delay)) continue;
            if (timer->repeat) timer->elapsed -= timer->delay;
            else timer->done = true;
            runtime_owner::Guard guard(timer->owner);
            if (timer->callback) timer->callback();
        }
        std::erase_if(entries_, [](const auto& timer) { return timer->done || !timer->owner.alive(); });
        updating_ = false;
    }

    void clear() {
        if (updating_) clearedDuringUpdate_ = true;
        for (const auto& timer : entries_) timer->done = true;
        entries_.clear();
    }
};
