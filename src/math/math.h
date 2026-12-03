#pragma once

#include <cmath>
#include <vector>
#include <string>
#include <algorithm>
#include <cstdlib>
#include <type_traits>

// GdArray<T> — std::vector with GDScript Array semantics so translated code can
// use append / erase(value) / has / find / pop / shuffle / pick_random etc. 1:1.
template<typename T>
struct GdArray : std::vector<T> {
    using std::vector<T>::vector;
    using std::vector<T>::push_back;
    GdArray() = default;
    GdArray(const GdArray&) = default;
    GdArray& operator=(const GdArray&) = default;
    // Push a related pointer (e.g. a Node* into a GdArray<PickupIndicator*>): the
    // translated code holds the base type but the array is the concrete subclass.
    // static_cast is valid for related classes (scene structure guarantees it) and
    // fails to compile for unrelated ones — so genuine mistakes still surface.
    template<typename U,
             typename = std::enable_if_t<std::is_pointer_v<T> && std::is_pointer_v<U*>>>
    void push_back(U* p) { std::vector<T>::push_back(static_cast<T>(p)); }
    // Convert between element types when a loosely-typed GDScript Array (here
    // GdArray<Variant>) is assigned to/from a concretely-typed one (e.g.
    // GdArray<std::string>). Each element is converted via T's constructor /
    // conversion operator (Variant<->string both work).
    template<typename U>
    GdArray(const GdArray<U>& o) { this->reserve(o.size()); for (const auto& e : o) this->push_back(T(e)); }
    template<typename U>
    GdArray& operator=(const GdArray<U>& o) {
        this->clear(); this->reserve(o.size());
        for (const auto& e : o) this->push_back(T(e));
        return *this;
    }
    // Bounds-safe element access: GDScript returns a null/default value on out-of-range
    // index, it does NOT invoke UB like std::vector::operator[]. Translated code that
    // indexes an under-populated array (e.g. a raw-Resource @export we cannot yet fully
    // load) must not crash. Convert to size_t (Variant's exact operator std::size_t() —
    // unambiguous) so int / size_t / Variant indices all work; a negative int wraps to a
    // huge value and is caught as out-of-range (returns default).
    // decltype(auto) so vector<bool>'s proxy return type is preserved. Non-const grows
    // the array to fit (returns a real, default-valued element — proxy-safe), capped so a
    // wild/negative-wrapped index can't trigger a huge allocation. Const returns a default.
    template<typename I, std::enable_if_t<std::is_convertible_v<I, std::size_t>, int> = 0>
    decltype(auto) operator[](I idx) {
        std::size_t i = static_cast<std::size_t>(idx);
        if (i >= this->size()) {
            std::size_t want = (i > this->size() + 1024) ? this->size() : i;
            this->resize(want + 1);
            return std::vector<T>::operator[](want);
        }
        return std::vector<T>::operator[](i);
    }
    template<typename I, std::enable_if_t<std::is_convertible_v<I, std::size_t>, int> = 0>
    decltype(auto) operator[](I idx) const {
        std::size_t i = static_cast<std::size_t>(idx);
        if (i < this->size()) return std::vector<T>::operator[](i);
        if constexpr (std::is_same_v<T, bool>) return false;
        else { static const T d{}; return (const T&)d; }
    }
    void append(const T& v) { this->push_back(v); }
    void append_array(const GdArray<T>& o) { this->insert(this->end(), o.begin(), o.end()); }
    GdArray<T> compress(int = 0) const { return *this; }
    GdArray<T> decompress_dynamic(int, int) const { return *this; }
    void push_front(const T& v) { this->insert(this->begin(), v); }
    bool has(const T& v) const { return std::find(this->begin(), this->end(), v) != this->end(); }
    int  find(const T& v) const {
        auto it = std::find(this->begin(), this->end(), v);
        return it == this->end() ? -1 : static_cast<int>(it - this->begin());
    }
    void erase(const T& v) {                 // GDScript: remove first match by value
        auto it = std::find(this->begin(), this->end(), v);
        if (it != this->end()) std::vector<T>::erase(it);
    }
    int  count(const T& v) const { return static_cast<int>(std::count(this->begin(), this->end(), v)); }
    void remove_at(int i) { if (i >= 0 && i < static_cast<int>(this->size())) std::vector<T>::erase(this->begin() + i); }
    bool is_empty() const { return this->empty(); }
    T pop_back() { T v = this->back(); std::vector<T>::pop_back(); return v; }
    T pop_front() { T v = this->front(); std::vector<T>::erase(this->begin()); return v; }
    const T& pick_random() const { return (*this)[ this->empty() ? 0 : (std::rand() % this->size()) ]; }
    void shuffle() {
        for (std::size_t i = this->size(); i > 1; --i)
            std::swap((*this)[i - 1], (*this)[std::rand() % i]);
    }
    GdArray<T>* operator->() { return this; }
    const GdArray<T>* operator->() const { return this; }
    GdArray<T> duplicate(bool /*deep*/ = false) const { return *this; }
    void sort() {
        if constexpr (requires(const T& a, const T& b) { a < b; }) {
            std::sort(this->begin(), this->end());
        }
    }
    void assign_back(const T& v) { this->push_back(v); }
};

// Godot Packed*Array → GdArray (so .append/.has/.count/.erase work 1:1).
using PackedByteArray    = GdArray<unsigned char>;
using PackedInt32Array   = GdArray<int>;
using PackedFloat32Array = GdArray<float>;
using PackedStringArray  = GdArray<std::string>;

struct Vec2 {
    float x, y;
    Vec2 operator+(const Vec2& o) const { return {x + o.x, y + o.y}; }
    Vec2 operator-(const Vec2& o) const { return {x - o.x, y - o.y}; }
    Vec2 operator*(float s) const { return {x * s, y * s}; }
    Vec2& operator*=(float s) { x *= s; y *= s; return *this; }
    bool operator==(const Vec2& o) const { return x == o.x && y == o.y; }
    bool operator!=(const Vec2& o) const { return !(*this == o); }
};

struct Vec3 {
    float x, y, z;
    
    Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    Vec3& operator+=(const Vec3& o) { x += o.x; y += o.y; z += o.z; return *this; }
    Vec3& operator-=(const Vec3& o) { x -= o.x; y -= o.y; z -= o.z; return *this; }
    // Needed so a Variant (std::variant including Vec3) is EqualityComparable.
    bool operator==(const Vec3& o) const { return x == o.x && y == o.y && z == o.z; }
    bool operator!=(const Vec3& o) const { return !(*this == o); }
    
    float length() const { return std::sqrt(x*x + y*y + z*z); }
    Vec3 normalize() const {
        float l = length();
        if (l == 0) return {0,0,0};
        return {x/l, y/l, z/l};
    }
};

struct Vec4 {
    // x/y/z/w and r/g/b/a name the same components (Godot Color uses rgba).
    union {
        struct { float x, y, z, w; };
        struct { float r, g, b, a; };
    };
    bool operator==(const Vec4& o) const { return x == o.x && y == o.y && z == o.z && w == o.w; }
    bool operator!=(const Vec4& o) const { return !(*this == o); }
};

// Godot Color(r,g,b,a=1). Defined here (not godot_compat.h) so generated *headers*
// that declare Color members (e.g. GlobalVariables UI colours) see the type.
struct Color {
    float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;
    Color() = default;
    Color(float r, float g, float b, float a = 1.0f) : r(r), g(g), b(b), a(a) {}
    operator Vec4() const { return {r, g, b, a}; }   // albedo_color = color
};

struct Quat {
    float x, y, z, w;
};

// Godot vector type names used by translated GDScript (C++20 allows
// parenthesised aggregate init, so Vector2(x, y) constructs a Vec2{x, y}).
using Vector2 = Vec2;
using Vector3 = Vec3;
using Vector4 = Vec4;

// Column-major 4x4 matrix
struct Mat4 {
    float m[16];
    
    static Mat4 identity() {
        return {
            1, 0, 0, 0,
            0, 1, 0, 0,
            0, 0, 1, 0,
            0, 0, 0, 1
        };
    }
};

Mat4 mat4_perspective(float fovy, float aspect, float near_z, float far_z);
Mat4 mat4_lookAt(Vec3 eye, Vec3 target, Vec3 up);
Mat4 mat4_translate(Vec3 t);
Mat4 mat4_rotate(float angle_rad, Vec3 axis);
Mat4 mat4_scale(Vec3 s);
Mat4 mat4_multiply(const Mat4& a, const Mat4& b);
Vec4 mat4_transformVec4(const Mat4& m, const Vec4& v);

Vec3 vec3_cross(Vec3 a, Vec3 b);
float vec3_dot(Vec3 a, Vec3 b);

Vec3 vec3_lerp(Vec3 a, Vec3 b, float t);
Quat quat_slerp(Quat a, Quat b, float t);

// Godot easing used by generated expressions and animation key transitions.
double godot_ease(double x, double curve);

Mat4 mat4_affineInverse(const Mat4& matrix);
