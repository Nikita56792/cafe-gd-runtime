#pragma once
// ─── Big-endian binary serialization helpers for .blayout ("OBL1") and .bautoplay ("OBA1") ──
// Big-endian matches Wii U Espresso PowerPC natively so float arrays load with
// a single memcpy() on console and safe byte-swap on little-endian hosts.

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "scene_value.h"

namespace content {

class BinaryWriter {
public:
    std::vector<uint8_t> buf;

    void writeRaw(const void* data, size_t len) {
        if (!len) return;
        const size_t off = buf.size();
        buf.resize(off + len);
        std::memcpy(buf.data() + off, data, len);
    }
    void writeU8(uint8_t v) { buf.push_back(v); }
    void writeBool(bool v) { writeU8(v ? 1u : 0u); }
    void writeU32(uint32_t v) {
        uint8_t b[4] = {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)};
        writeRaw(b, 4);
    }
    void writeI32(int32_t v) { writeU32(static_cast<uint32_t>(v)); }
    void writeU64(uint64_t v) {
        writeU32(static_cast<uint32_t>(v >> 32));
        writeU32(static_cast<uint32_t>(v & 0xFFFFFFFFu));
    }
    void writeI64(int64_t v) { writeU64(static_cast<uint64_t>(v)); }
    void writeF32(float v) {
        uint32_t bits = 0;
        std::memcpy(&bits, &v, 4);
        writeU32(bits);
    }
    void writeF64(double v) {
        uint64_t bits = 0;
        std::memcpy(&bits, &v, 8);
        writeU64(bits);
    }
    void writeVec2(const Vec2& v) { writeF32(v.x); writeF32(v.y); }
    void writeVec3(const Vec3& v) { writeF32(v.x); writeF32(v.y); writeF32(v.z); }
    void writeVec4(const Vec4& v) { writeF32(v.x); writeF32(v.y); writeF32(v.z); writeF32(v.w); }
    void writeString(const std::string& s) {
        writeU32(static_cast<uint32_t>(s.size()));
        writeRaw(s.data(), s.size());
    }
    template<size_t N>
    void writeF32Array(const std::array<float, N>& a) {
        for (float v : a) writeF32(v);
    }
    void writeF32Vector(const std::vector<float>& v) {
        writeU32(static_cast<uint32_t>(v.size()));
        if constexpr (std::endian::native == std::endian::big) {
            writeRaw(v.data(), v.size() * sizeof(float));
        } else {
            for (float f : v) writeF32(f);
        }
    }
    void writeStringVector(const std::vector<std::string>& v) {
        writeU32(static_cast<uint32_t>(v.size()));
        for (const auto& s : v) writeString(s);
    }
    void writeI32Vector(const std::vector<int>& v) {
        writeU32(static_cast<uint32_t>(v.size()));
        for (int x : v) writeI32(x);
    }
    void writeSceneValue(const SceneValue& val) {
        const uint8_t idx = static_cast<uint8_t>(val.index());
        writeU8(idx);
        switch (idx) {
            case 0: writeBool(std::get<bool>(val)); break;
            case 1: writeI32(std::get<int>(val)); break;
            case 2: writeF32(std::get<float>(val)); break;
            case 3: writeString(std::get<std::string>(val)); break;
            case 4: writeVec2(std::get<Vec2>(val)); break;
            case 5: writeVec3(std::get<Vec3>(val)); break;
            case 6: writeI64(std::get<int64_t>(val)); break;
            case 7: writeF64(std::get<double>(val)); break;
            default: break;
        }
    }
};

class BinaryReader {
public:
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;

    BinaryReader(const uint8_t* d, size_t s) : data(d), size(s), pos(0) {}

    bool readRaw(void* out, size_t len) {
        if (len > size - pos) return false;
        if (len) std::memcpy(out, data + pos, len);
        pos += len;
        return true;
    }
    bool readU8(uint8_t& out) {
        if (pos >= size) return false;
        out = data[pos++];
        return true;
    }
    bool readBool(bool& out) {
        uint8_t v = 0;
        if (!readU8(v) || v > 1u) return false;
        out = (v != 0);
        return true;
    }
    bool readU32(uint32_t& out) {
        if (4u > size - pos) return false;
        const uint8_t* p = data + pos;
        out = (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
        pos += 4u;
        return true;
    }
    bool readI32(int32_t& out) {
        uint32_t u = 0;
        if (!readU32(u)) return false;
        out = static_cast<int32_t>(u);
        return true;
    }
    bool readU64(uint64_t& out) {
        uint32_t hi = 0, lo = 0;
        if (!readU32(hi) || !readU32(lo)) return false;
        out = (uint64_t(hi) << 32) | uint64_t(lo);
        return true;
    }
    bool readI64(int64_t& out) {
        uint64_t u = 0;
        if (!readU64(u)) return false;
        out = static_cast<int64_t>(u);
        return true;
    }
    bool readF32(float& out) {
        uint32_t bits = 0;
        if (!readU32(bits)) return false;
        std::memcpy(&out, &bits, 4);
        return true;
    }
    bool readF64(double& out) {
        uint64_t bits = 0;
        if (!readU64(bits)) return false;
        std::memcpy(&out, &bits, 8);
        return true;
    }
    bool readVec2(Vec2& out) { return readF32(out.x) && readF32(out.y); }
    bool readVec3(Vec3& out) { return readF32(out.x) && readF32(out.y) && readF32(out.z); }
    bool readVec4(Vec4& out) { return readF32(out.x) && readF32(out.y) && readF32(out.z) && readF32(out.w); }
    bool readString(std::string& out) {
        uint32_t len = 0;
        if (!readU32(len) || len > size - pos) return false;
        out.assign(reinterpret_cast<const char*>(data + pos), len);
        pos += len;
        return true;
    }
    template<size_t N>
    bool readF32Array(std::array<float, N>& out) {
        if constexpr (std::endian::native == std::endian::big) {
            return readRaw(out.data(), N * sizeof(float));
        } else {
            for (float& f : out) if (!readF32(f)) return false;
            return true;
        }
    }
    bool readF32Vector(std::vector<float>& out) {
        uint32_t n = 0;
        if (!readU32(n) || uint64_t(n) * 4u > size - pos) return false;
        out.resize(n);
        if constexpr (std::endian::native == std::endian::big) {
            if (n) std::memcpy(out.data(), data + pos, size_t(n) * sizeof(float));
            pos += size_t(n) * sizeof(float);
            return true;
        } else {
            for (uint32_t i = 0; i < n; ++i) if (!readF32(out[i])) return false;
            return true;
        }
    }
    bool readStringVector(std::vector<std::string>& out) {
        uint32_t n = 0;
        if (!readU32(n) || n > 1000000u) return false;
        out.resize(n);
        for (uint32_t i = 0; i < n; ++i) if (!readString(out[i])) return false;
        return true;
    }
    bool readI32Vector(std::vector<int>& out) {
        uint32_t n = 0;
        if (!readU32(n) || uint64_t(n) * 4u > size - pos) return false;
        out.resize(n);
        for (uint32_t i = 0; i < n; ++i) {
            int32_t v = 0;
            if (!readI32(v)) return false;
            out[i] = static_cast<int>(v);
        }
        return true;
    }
    bool readSceneValue(SceneValue& out) {
        uint8_t idx = 0;
        if (!readU8(idx)) return false;
        switch (idx) {
            case 0: { bool v = false; if (!readBool(v)) return false; out = v; return true; }
            case 1: { int32_t v = 0; if (!readI32(v)) return false; out = static_cast<int>(v); return true; }
            case 2: { float v = 0; if (!readF32(v)) return false; out = v; return true; }
            case 3: { std::string v; if (!readString(v)) return false; out = std::move(v); return true; }
            case 4: { Vec2 v{}; if (!readVec2(v)) return false; out = v; return true; }
            case 5: { Vec3 v{}; if (!readVec3(v)) return false; out = v; return true; }
            case 6: { int64_t v = 0; if (!readI64(v)) return false; out = v; return true; }
            case 7: { double v = 0; if (!readF64(v)) return false; out = v; return true; }
            default: return false;
        }
    }
};

} // namespace content
