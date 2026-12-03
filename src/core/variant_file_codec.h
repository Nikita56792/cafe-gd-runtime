#pragma once

#include "timer_queue.h"
#include <bit>
#include <climits>
#include <span>

namespace variant_file {

// Godot 4 Variant payload. FileAccess precedes it with a little-endian byte count.
inline constexpr uint32_t wide = 1 << 16;
enum Type : uint32_t { Nil, Bool, Integer, Float, Text, Vector2, Vector3 = 9, Dictionary = 27, Array };
inline constexpr std::size_t maxBytes = 32 * 1024 * 1024;
inline constexpr unsigned maxDepth = 64;

template<class T>
void append(std::vector<uint8_t>& bytes, T number) {
    for (unsigned i = 0; i < sizeof(T); ++i) {
        bytes.push_back(static_cast<uint8_t>(number));
        number >>= 8;
    }
}

inline bool encodeValue(const Variant& item, std::vector<uint8_t>& output, unsigned depth) {
    if (depth >= maxDepth || output.size() >= maxBytes) return false;
    return std::visit([&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, std::monostate>) {
            append(output, uint32_t(Nil));
        } else if constexpr (std::is_same_v<T, bool>) {
            append(output, uint32_t(Bool));
            append(output, uint32_t(value));
        } else if constexpr (std::is_same_v<T, int> || std::is_same_v<T, int64_t>) {
            const bool needsWide = value < INT_MIN || value > INT_MAX;
            append(output, uint32_t(Integer) | (needsWide ? wide : 0));
            if (needsWide) append(output, static_cast<uint64_t>(value));
            else append(output, static_cast<uint32_t>(value));
        } else if constexpr (std::is_floating_point_v<T>) {
            const bool needsWide = static_cast<double>(static_cast<float>(value)) != value;
            append(output, uint32_t(Float) | (needsWide ? wide : 0));
            if (needsWide) append(output, std::bit_cast<uint64_t>(static_cast<double>(value)));
            else append(output, std::bit_cast<uint32_t>(static_cast<float>(value)));
        } else if constexpr (std::is_same_v<T, std::string>) {
            if (value.size() > maxBytes - output.size()) return false;
            append(output, uint32_t(Text));
            append(output, static_cast<uint32_t>(value.size()));
            output.insert(output.end(), value.begin(), value.end());
            output.resize((output.size() + 3) & ~std::size_t(3));
        } else if constexpr (std::is_same_v<T, Vec2> || std::is_same_v<T, Vec3>) {
            append(output, uint32_t(std::is_same_v<T, Vec2> ? Vector2 : Vector3));
            append(output, std::bit_cast<uint32_t>(value.x));
            append(output, std::bit_cast<uint32_t>(value.y));
            if constexpr (std::is_same_v<T, Vec3>) append(output, std::bit_cast<uint32_t>(value.z));
        } else if constexpr (std::is_same_v<T, Variant::ArrayRef>) {
            if (!value || value->size() > maxBytes / 4) return false;
            append(output, uint32_t(Array));
            append(output, static_cast<uint32_t>(value->size()));
            for (const auto& child : *value)
                if (!encodeValue(child, output, depth + 1)) return false;
        } else if constexpr (std::is_same_v<T, Variant::DictionaryRef>) {
            if (!value || value->size() > maxBytes / 8) return false;
            append(output, uint32_t(Dictionary));
            append(output, static_cast<uint32_t>(value->size()));
            for (const auto& [key, child] : *value) {
                if (!encodeValue(Variant(key), output, depth + 1) ||
                        !encodeValue(child, output, depth + 1)) return false;
            }
        }
        return output.size() <= maxBytes;
    }, item.value);
}

class Reader {
    std::span<const uint8_t> bytes_;
public:
    explicit Reader(std::span<const uint8_t> bytes) : bytes_(bytes) {}
    bool empty() const { return bytes_.empty(); }

    template<class T>
    bool read(T& output) {
        if (bytes_.size() < sizeof(T)) return false;
        output = 0;
        for (unsigned i = 0; i < sizeof(T); ++i)
            output |= static_cast<T>(bytes_[i]) << (8 * i);
        bytes_ = bytes_.subspan(sizeof(T));
        return true;
    }

    bool readFloat(float& output) {
        uint32_t bits = 0;
        if (!read(bits)) return false;
        output = std::bit_cast<float>(bits);
        return true;
    }

    bool decode(Variant& output, unsigned depth = 0) {
        if (depth >= maxDepth) return false;
        uint32_t type = 0;
        if (!read(type)) return false;
        uint32_t word = 0;
        uint64_t longWord = 0;
        switch (type) {
        case Nil: output = nullptr; return true;
        case Bool:
            if (!read(word) || word > 1) return false;
            output = word == 1;
            return true;
        case Integer:
            if (!read(word)) return false;
            output = static_cast<int>(std::bit_cast<int32_t>(word));
            return true;
        case Integer | wide:
            if (!read(longWord)) return false;
            output = std::bit_cast<int64_t>(longWord);
            return true;
        case Float:
            if (!read(word)) return false;
            output = std::bit_cast<float>(word);
            return true;
        case Float | wide:
            if (!read(longWord)) return false;
            output = std::bit_cast<double>(longWord);
            return true;
        case Text: {
            if (!read(word) || word > bytes_.size()) return false;
            const std::size_t aligned = (std::size_t(word) + 3) & ~std::size_t(3);
            if (aligned > bytes_.size()) return false;
            output = std::string(reinterpret_cast<const char*>(bytes_.data()), word);
            bytes_ = bytes_.subspan(aligned);
            return true;
        }
        case Vector2: {
            Vec2 item;
            if (!readFloat(item.x) || !readFloat(item.y)) return false;
            output = item;
            return true;
        }
        case Vector3: {
            Vec3 item;
            if (!readFloat(item.x) || !readFloat(item.y) || !readFloat(item.z)) return false;
            output = item;
            return true;
        }
        case Array: {
            if (!read(word) || (word & 0x7fff'ffffu) > bytes_.size() / 4) return false;
            Variant::Array items;
            for (uint32_t count = word & 0x7fff'ffffu; count > 0; --count) {
                Variant item;
                if (!decode(item, depth + 1)) return false;
                items.push_back(std::move(item));
            }
            output = items;
            return true;
        }
        case Dictionary: {
            if (!read(word) || (word & 0x7fff'ffffu) > bytes_.size() / 8) return false;
            Variant::Dictionary items;
            for (uint32_t count = word & 0x7fff'ffffu; count > 0; --count) {
                Variant key, item;
                if (!decode(key, depth + 1) || !std::holds_alternative<std::string>(key.value) ||
                        !decode(item, depth + 1)) return false;
                items.insert_or_assign(key.asString(), std::move(item));
            }
            output = std::move(items);
            return true;
        }
        default:
            return false;
        }
    }
};

} // namespace variant_file
