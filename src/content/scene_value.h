#pragma once

#include <cmath>
#include <cstdint>
#include <iomanip>
#include <istream>
#include <limits>
#include <string>
#include <sstream>
#include <algorithm>
#include <utility>
#include <variant>
#include "../math/math.h"

namespace content {

using SceneValue = std::variant<bool, int, float, std::string, Vec2, Vec3, int64_t, double>;

inline bool readSceneFloat(std::istream& stream, float& value) {
    // Extract at double precision to handle float subnormals in libstdc++.
    double number = 0.0;
    if (!(stream >> number) || !std::isfinite(number) ||
            std::abs(number) > std::numeric_limits<float>::max()) return false;
    value = static_cast<float>(number);
    return true;
}

// Serialized Godot Color exports were historically emitted as raw literals.
// Keep backwards compatibility while preserving all four authored components.
inline bool parseSceneColor(const std::string& literal, Color& output) {
    if (!literal.starts_with("Color(") || literal.back() != ')') return false;
    std::string values = literal.substr(6, literal.size()-7);
    std::replace(values.begin(), values.end(), ',', ' ');
    std::istringstream stream(values);
    Color parsed;
    if (!readSceneFloat(stream, parsed.r) || !readSceneFloat(stream, parsed.g) ||
        !readSceneFloat(stream, parsed.b) || !readSceneFloat(stream, parsed.a) || !(stream >> std::ws).eof()) return false;
    output = parsed; return true;
}

inline bool readSceneValue(std::istream& stream, SceneValue& value) {
    std::string kind;
    if (!(stream >> kind)) return false;
    if (kind == "bool") {
        int item;
        if (!(stream >> item) || (item != 0 && item != 1)) return false;
        value = item != 0;
    } else if (kind == "int") {
        int item;
        if (!(stream >> item)) return false;
        value = item;
    } else if (kind == "int64") {
        int64_t item;
        if (!(stream >> item)) return false;
        value = item;
    } else if (kind == "double") {
        double item;
        if (!(stream >> item) || !std::isfinite(item)) return false;
        value = item;
    } else if (kind == "float") {
        float item;
        if (!readSceneFloat(stream, item)) return false;
        value = item;
    } else if (kind == "string") {
        std::string item;
        if (!(stream >> std::quoted(item))) return false;
        value = std::move(item);
    } else if (kind == "vec2") {
        Vec2 item;
        if (!readSceneFloat(stream, item.x) || !readSceneFloat(stream, item.y)) return false;
        value = item;
    } else if (kind == "vec3") {
        Vec3 item;
        if (!readSceneFloat(stream, item.x) || !readSceneFloat(stream, item.y) ||
                !readSceneFloat(stream, item.z)) return false;
        value = item;
    } else {
        return false;
    }
    return true;
}

} // namespace content
