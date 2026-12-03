#include "skin_loader.h"
#include "asset_pack.h"
#include <bit>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <algorithm>
namespace content {
namespace {
bool read32(const uint8_t* buf, size_t size, size_t& pos, uint32_t& value) {
    if (pos + 4 > size) return false;
    if constexpr (std::endian::native == std::endian::big) {
        std::memcpy(&value, buf + pos, 4);
    } else {
        value = (uint32_t(buf[pos]) << 24) | (uint32_t(buf[pos + 1]) << 16)
              | (uint32_t(buf[pos + 2]) << 8) | uint32_t(buf[pos + 3]);
    }
    pos += 4;
    return true;
}
bool readFloat(const uint8_t* buf, size_t size, size_t& pos, float& value) {
    if constexpr (std::endian::native == std::endian::big) {
        if (pos + 4 > size) return false;
        std::memcpy(&value, buf + pos, 4);
        pos += 4;
        return std::isfinite(value);
    } else {
        uint32_t bits;
        if (!read32(buf, size, pos, bits)) return false;
        std::memcpy(&value, &bits, 4);
        return std::isfinite(value);
    }
}

bool parseSkinBytes(const uint8_t* raw, size_t rawSize, const std::string& path, SkinData& output, std::string& error) {
    if (!raw || rawSize < 12) { error = "invalid skin header: " + path; return false; }
    size_t pos = 0;
    uint32_t count = 0, influences = 0;
    if (std::memcmp(raw, "SKN1", 4) != 0) { error = "invalid skin header: " + path; return false; }
    pos = 4;
    if (!read32(raw, rawSize, pos, count) ||
        !read32(raw, rawSize, pos, influences) ||
        !count || count > 65535 || (influences != 4 && influences != 8)) {
        error = "invalid skin header: " + path; return false;
    }
    SkinData parsed; parsed.influences = influences; parsed.vertices.resize(count);
    for (auto& vertex : parsed.vertices) {
        float* fields[] = {&vertex.position.x, &vertex.position.y, &vertex.position.z,
            &vertex.normal.x, &vertex.normal.y, &vertex.normal.z, &vertex.uv.x, &vertex.uv.y};
        for (float* field : fields) {
            if (!readFloat(raw, rawSize, pos, *field)) { error = "invalid skin vertex"; return false; }
        }
        float sum = 0;
        uint32_t activeCount = 0;
        for (uint32_t i = 0; i < influences; ++i) {
            if (pos + 2 > rawSize) { error = "invalid skin weight"; return false; }
            const uint16_t bone = (uint16_t(raw[pos]) << 8) | uint16_t(raw[pos + 1]);
            pos += 2;
            float w = 0.0f;
            if (!readFloat(raw, rawSize, pos, w) || w < 0 || w > 1.001f) {
                error = "invalid skin weight";
                return false;
            }
            sum += w;
            if (w > 0.0f) {
                vertex.bones[activeCount] = bone;
                vertex.weights[activeCount] = w;
                ++activeCount;
            }
        }
        for (uint32_t i = activeCount; i < 8u; ++i) {
            vertex.bones[i] = 0;
            vertex.weights[i] = 0.0f;
        }
        vertex.activeInfluences = static_cast<uint8_t>(activeCount);
        if (sum <= 0 || std::abs(sum - 1) > 0.01f) { error = "skin weights are not normalized"; return false; }
        parsed.minimumWeightSum = std::min(parsed.minimumWeightSum, sum);
        parsed.maximumWeightSum = std::max(parsed.maximumWeightSum, sum);
        for (uint32_t i = 0; i < activeCount; ++i) {
            const size_t joint = vertex.bones[i];
            if (parsed.boneBounds.size() <= joint) parsed.boneBounds.resize(joint + 1);
            auto& bounds = parsed.boneBounds[joint];
            const Vec3 p = vertex.position;
            if (!bounds.used) { bounds.lower = bounds.upper = p; bounds.used = true; }
            else {
                bounds.lower = {std::min(bounds.lower.x, p.x), std::min(bounds.lower.y, p.y), std::min(bounds.lower.z, p.z)};
                bounds.upper = {std::max(bounds.upper.x, p.x), std::max(bounds.upper.y, p.y), std::max(bounds.upper.z, p.z)};
            }
        }
    }
    if (pos != rawSize) { error = "trailing skin data"; return false; }
    parsed.usedBones.reserve(parsed.boneBounds.size());
    for (size_t joint = 0; joint < parsed.boneBounds.size(); ++joint) {
        if (parsed.boneBounds[joint].used) parsed.usedBones.push_back(static_cast<uint16_t>(joint));
    }
    bool allLe4 = true;
    for (const auto& v : parsed.vertices) {
        if (v.activeInfluences > 4u) { allLe4 = false; break; }
    }
    parsed.useCompact4 = allLe4;
    if (allLe4) {
        parsed.compactVertices.resize(parsed.vertices.size());
        for (size_t i = 0; i < parsed.vertices.size(); ++i) {
            const auto& s = parsed.vertices[i];
            auto& d = parsed.compactVertices[i];
            d.position = s.position;
            d.normal = s.normal;
            d.activeInfluences = s.activeInfluences;
            for (int k = 0; k < 4; ++k) {
                d.bones[k] = s.bones[k];
                d.weights[k] = s.weights[k];
            }
        }
    }
    output = std::move(parsed); return true;
}
}
bool loadSkinFromFile(const std::string& path,SkinData& output,std::string& error) {
    const auto& pack = AssetPackRegistry::instance().skins;
    if (pack.isOpen()) {
        static AssetPack::RawBuffer scratch;
        size_t packedSize = 0;
        if (pack.readBytesFast(AssetPack::basenameOf(path), scratch, packedSize)) {
            return parseSkinBytes(scratch.ptr, packedSize, path, output, error);
        }
    }

    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) { error = "failed to open skin: " + path; return false; }
    std::fseek(fp, 0, SEEK_END);
    const long fsize = std::ftell(fp);
    if (fsize < 12) { std::fclose(fp); error = "invalid skin header: " + path; return false; }
    std::fseek(fp, 0, SEEK_SET);
    std::vector<uint8_t> raw(static_cast<size_t>(fsize));
    const size_t got = std::fread(raw.data(), 1, raw.size(), fp);
    std::fclose(fp);
    if (got != raw.size()) { error = "short read skin: " + path; return false; }
    return parseSkinBytes(raw.data(), raw.size(), path, output, error);
}
bool skinPoseBounds(const SkinData& data,const std::vector<Mat4>& palette,Vec3& lower,Vec3& upper) {
    bool first = true;
    const size_t palSize = palette.size();
    const Mat4* const pal = palette.data();
    auto accum = [](float a, float bVal, float& lo, float& hi) {
        if (a < bVal) { lo += a; hi += bVal; } else { lo += bVal; hi += a; }
    };
    auto visitJoint = [&](size_t joint) -> bool {
        const auto& b = data.boneBounds[joint];
        if (!b.used) return true;
        if (joint >= palSize) return false;
        const float* const m = pal[joint].m;
        float bx0 = m[12], bx1 = m[12];
        float by0 = m[13], by1 = m[13];
        float bz0 = m[14], bz1 = m[14];
        accum(m[0] * b.lower.x, m[0] * b.upper.x, bx0, bx1);
        accum(m[4] * b.lower.y, m[4] * b.upper.y, bx0, bx1);
        accum(m[8] * b.lower.z, m[8] * b.upper.z, bx0, bx1);
        accum(m[1] * b.lower.x, m[1] * b.upper.x, by0, by1);
        accum(m[5] * b.lower.y, m[5] * b.upper.y, by0, by1);
        accum(m[9] * b.lower.z, m[9] * b.upper.z, by0, by1);
        accum(m[2] * b.lower.x, m[2] * b.upper.x, bz0, bz1);
        accum(m[6] * b.lower.y, m[6] * b.upper.y, bz0, bz1);
        accum(m[10] * b.lower.z, m[10] * b.upper.z, bz0, bz1);
        if (first) {
            lower = {bx0, by0, bz0};
            upper = {bx1, by1, bz1};
            first = false;
        } else {
            if (bx0 < lower.x) lower.x = bx0; if (bx1 > upper.x) upper.x = bx1;
            if (by0 < lower.y) lower.y = by0; if (by1 > upper.y) upper.y = by1;
            if (bz0 < lower.z) lower.z = bz0; if (bz1 > upper.z) upper.z = bz1;
        }
        return true;
    };
    if (!data.usedBones.empty()) {
        for (uint16_t joint : data.usedBones) {
            if (!visitJoint(joint)) return false;
        }
    } else {
        for (size_t joint = 0; joint < data.boneBounds.size(); ++joint) {
            if (!visitJoint(joint)) return false;
        }
    }
    if (first) return false;
    const Vec3 a=lower*data.minimumWeightSum,b=lower*data.maximumWeightSum;
    const Vec3 c=upper*data.minimumWeightSum,d=upper*data.maximumWeightSum;
    lower={std::min({a.x,b.x,c.x,d.x})-.0002f,std::min({a.y,b.y,c.y,d.y})-.0002f,std::min({a.z,b.z,c.z,d.z})-.0002f};
    upper={std::max({a.x,b.x,c.x,d.x})+.0002f,std::max({a.y,b.y,c.y,d.y})+.0002f,std::max({a.z,b.z,c.z,d.z})+.0002f};
    return true;
}

bool deformSkinVertex(const SkinVertex& source,uint32_t influences,const std::vector<Mat4>& palette,
                      Vec3& position,Vec3& normal) {
    const size_t palSize = palette.size();
    const Mat4* const pal = palette.data();
    const float x=source.position.x,y=source.position.y,z=source.position.z;
    const float nx=source.normal.x,ny=source.normal.y,nz=source.normal.z;

    // Fast path for single-bone rigid vertices (common on hands, props, armor)
    const float w0 = source.weights[0];
    bool rigid = w0 == 1.0f;
    for (uint32_t i = 1; rigid && i < influences; ++i)
        rigid = source.weights[i] == 0.0f;
    if (rigid) {
        const uint16_t b0 = source.bones[0];
        if (b0 >= palSize) return false;
        const float* const m = pal[b0].m;
        position.x = m[0]*x + m[4]*y + m[8]*z + m[12];
        position.y = m[1]*x + m[5]*y + m[9]*z + m[13];
        position.z = m[2]*x + m[6]*y + m[10]*z + m[14];
        const float rx = m[0]*nx + m[4]*ny + m[8]*nz;
        const float ry = m[1]*nx + m[5]*ny + m[9]*nz;
        const float rz = m[2]*nx + m[6]*ny + m[10]*nz;
        const float l2 = rx*rx + ry*ry + rz*rz;
        if (l2 > 1e-12f) {
            const float inv = 1.0f / std::sqrt(l2);
            normal = {rx*inv, ry*inv, rz*inv};
        } else {
            normal = {0.0f, 1.0f, 0.0f};
        }
        return true;
    }

    // Blend the 3x4 affine skin matrix once, then transform position & normal once.
    float m0=0,m1=0,m2=0, m4=0,m5=0,m6=0, m8=0,m9=0,m10=0, m12=0,m13=0,m14=0;
    for (uint32_t i = 0; i < influences; ++i) {
        const float w = source.weights[i];
        if (w <= 0.0f) continue;
        const uint16_t bone = source.bones[i];
        if (bone >= palSize) return false;
        const float* const m = pal[bone].m;
        m0  += m[0]*w;  m1  += m[1]*w;  m2  += m[2]*w;
        m4  += m[4]*w;  m5  += m[5]*w;  m6  += m[6]*w;
        m8  += m[8]*w;  m9  += m[9]*w;  m10 += m[10]*w;
        m12 += m[12]*w; m13 += m[13]*w; m14 += m[14]*w;
    }
    position.x = m0*x + m4*y + m8*z + m12;
    position.y = m1*x + m5*y + m9*z + m13;
    position.z = m2*x + m6*y + m10*z + m14;
    const float rx = m0*nx + m4*ny + m8*nz;
    const float ry = m1*nx + m5*ny + m9*nz;
    const float rz = m2*nx + m6*ny + m10*nz;
    const float l2 = rx*rx + ry*ry + rz*rz;
    if (l2 > 1e-12f) {
        const float inv = 1.0f / std::sqrt(l2);
        normal = {rx*inv, ry*inv, rz*inv};
    } else {
        normal = {0.0f, 1.0f, 0.0f};
    }
    return true;
}

bool deformSkinVertices(const SkinData& data, const std::vector<Mat4>& palette,
                        void* outVerts, size_t stride, size_t posOff, size_t normOff, size_t uvOff,
                        Vec3& outMin, Vec3& outMax,
                        bool writeUv, bool computeBounds) {
    const size_t vCount = data.vertices.size();
    const uint32_t influences = data.influences;
    const size_t palSize = palette.size();
    const Mat4* const pal = palette.data();
    const SkinVertex* const verts = data.vertices.data();
    uint8_t* dst = static_cast<uint8_t*>(outVerts);
    float minX = 0, minY = 0, minZ = 0, maxX = 0, maxY = 0, maxZ = 0;

    auto fastNormalize = [](float rx, float ry, float rz) -> Vec3 {
        const float l2 = rx*rx + ry*ry + rz*rz;
        if (l2 > 0.985f && l2 < 1.015f) return {rx, ry, rz};
        if (l2 <= 1e-12f) return {0.0f, 1.0f, 0.0f};
#if defined(__PPC__) || defined(__powerpc__)
        float y;
        asm("frsqrte %0, %1" : "=f"(y) : "f"(l2));
        y = y * (1.5f - 0.5f * l2 * y * y);
#else
        const float y = 1.0f / std::sqrt(l2);
#endif
        return {rx * y, ry * y, rz * y};
    };

    // Hot path: compact 4-bone array (48 bytes vs 84 bytes, ~2x better L1 cache density on Espresso)
    // with optional UV & AABB skip when direct-deforming a pre-populated VBO with valid pose bounds.
    if (data.useCompact4 && data.compactVertices.size() == vCount && !writeUv && !computeBounds) {
        const CompactSkinVertex* const cverts = data.compactVertices.data();
        for (size_t i = 0; i < vCount; ++i) {
            if (i + 4u < vCount) __builtin_prefetch(&cverts[i + 4u], 0, 1);
            const CompactSkinVertex& src = cverts[i];
            const float x = src.position.x, y = src.position.y, z = src.position.z;
            const float nx = src.normal.x, ny = src.normal.y, nz = src.normal.z;
            const uint32_t act = src.activeInfluences;
            const uint16_t b0 = src.bones[0];
            if (b0 >= palSize) return false;
            const float w0 = src.weights[0];
            const float* const m0p = pal[b0].m;
            Vec3 pos, norm;

            if (act <= 1u) {
                if (w0 == 1.0f) {
                    pos.x = m0p[0]*x + m0p[4]*y + m0p[8]*z  + m0p[12];
                    pos.y = m0p[1]*x + m0p[5]*y + m0p[9]*z  + m0p[13];
                    pos.z = m0p[2]*x + m0p[6]*y + m0p[10]*z + m0p[14];
                    norm = fastNormalize(m0p[0]*nx + m0p[4]*ny + m0p[8]*nz,
                                         m0p[1]*nx + m0p[5]*ny + m0p[9]*nz,
                                         m0p[2]*nx + m0p[6]*ny + m0p[10]*nz);
                } else {
                    pos = {(m0p[0]*x + m0p[4]*y + m0p[8]*z  + m0p[12]) * w0,
                           (m0p[1]*x + m0p[5]*y + m0p[9]*z  + m0p[13]) * w0,
                           (m0p[2]*x + m0p[6]*y + m0p[10]*z + m0p[14]) * w0};
                    norm = fastNormalize((m0p[0]*nx + m0p[4]*ny + m0p[8]*nz) * w0,
                                         (m0p[1]*nx + m0p[5]*ny + m0p[9]*nz) * w0,
                                         (m0p[2]*nx + m0p[6]*ny + m0p[10]*nz) * w0);
                }
            } else if (act == 2u) {
                const uint16_t b1 = src.bones[1];
                if (b1 >= palSize) return false;
                const float w1 = src.weights[1];
                const float* const m1p = pal[b1].m;
                const float m0  = m0p[0]*w0  + m1p[0]*w1;
                const float m1  = m0p[1]*w0  + m1p[1]*w1;
                const float m2  = m0p[2]*w0  + m1p[2]*w1;
                const float m4  = m0p[4]*w0  + m1p[4]*w1;
                const float m5  = m0p[5]*w0  + m1p[5]*w1;
                const float m6  = m0p[6]*w0  + m1p[6]*w1;
                const float m8  = m0p[8]*w0  + m1p[8]*w1;
                const float m9  = m0p[9]*w0  + m1p[9]*w1;
                const float m10 = m0p[10]*w0 + m1p[10]*w1;
                const float m12 = m0p[12]*w0 + m1p[12]*w1;
                const float m13 = m0p[13]*w0 + m1p[13]*w1;
                const float m14 = m0p[14]*w0 + m1p[14]*w1;
                pos.x = m0*x + m4*y + m8*z + m12;
                pos.y = m1*x + m5*y + m9*z + m13;
                pos.z = m2*x + m6*y + m10*z + m14;
                norm = fastNormalize(m0*nx + m4*ny + m8*nz,
                                     m1*nx + m5*ny + m9*nz,
                                     m2*nx + m6*ny + m10*nz);
            } else {
                float m0 = m0p[0]*w0, m1 = m0p[1]*w0, m2 = m0p[2]*w0;
                float m4 = m0p[4]*w0, m5 = m0p[5]*w0, m6 = m0p[6]*w0;
                float m8 = m0p[8]*w0, m9 = m0p[9]*w0, m10 = m0p[10]*w0;
                float m12 = m0p[12]*w0, m13 = m0p[13]*w0, m14 = m0p[14]*w0;
                for (uint32_t j = 1; j < act; ++j) {
                    const uint16_t bone = src.bones[j];
                    if (bone >= palSize) return false;
                    const float w = src.weights[j];
                    const float* const m = pal[bone].m;
                    m0  += m[0]*w;  m1  += m[1]*w;  m2  += m[2]*w;
                    m4  += m[4]*w;  m5  += m[5]*w;  m6  += m[6]*w;
                    m8  += m[8]*w;  m9  += m[9]*w;  m10 += m[10]*w;
                    m12 += m[12]*w; m13 += m[13]*w; m14 += m[14]*w;
                }
                pos.x = m0*x + m4*y + m8*z + m12;
                pos.y = m1*x + m5*y + m9*z + m13;
                pos.z = m2*x + m6*y + m10*z + m14;
                norm = fastNormalize(m0*nx + m4*ny + m8*nz,
                                     m1*nx + m5*ny + m9*nz,
                                     m2*nx + m6*ny + m10*nz);
            }
            *reinterpret_cast<Vec3*>(dst + posOff)  = pos;
            *reinterpret_cast<Vec3*>(dst + normOff) = norm;
            dst += stride;
        }
        return true;
    }

    for (size_t i = 0; i < vCount; ++i) {
        const SkinVertex& src = verts[i];
        const float x = src.position.x, y = src.position.y, z = src.position.z;
        const float nx = src.normal.x, ny = src.normal.y, nz = src.normal.z;
        Vec3 pos, norm;

        const uint32_t act = src.activeInfluences ? static_cast<uint32_t>(src.activeInfluences) : influences;
        const uint16_t b0 = src.bones[0];
        if (b0 >= palSize) return false;
        const float w0 = src.weights[0];
        const float* const m0p = pal[b0].m;

        if (act == 1u || (w0 > 0.999f && (influences <= 1u || src.weights[1] <= 0.0f))) {
            if (w0 == 1.0f) {
                pos.x = m0p[0]*x + m0p[4]*y + m0p[8]*z  + m0p[12];
                pos.y = m0p[1]*x + m0p[5]*y + m0p[9]*z  + m0p[13];
                pos.z = m0p[2]*x + m0p[6]*y + m0p[10]*z + m0p[14];
                norm = fastNormalize(m0p[0]*nx + m0p[4]*ny + m0p[8]*nz,
                                     m0p[1]*nx + m0p[5]*ny + m0p[9]*nz,
                                     m0p[2]*nx + m0p[6]*ny + m0p[10]*nz);
            } else {
                const float rx = (m0p[0]*x + m0p[4]*y + m0p[8]*z  + m0p[12]) * w0;
                const float ry = (m0p[1]*x + m0p[5]*y + m0p[9]*z  + m0p[13]) * w0;
                const float rz = (m0p[2]*x + m0p[6]*y + m0p[10]*z + m0p[14]) * w0;
                pos = {rx, ry, rz};
                norm = fastNormalize((m0p[0]*nx + m0p[4]*ny + m0p[8]*nz) * w0,
                                     (m0p[1]*nx + m0p[5]*ny + m0p[9]*nz) * w0,
                                     (m0p[2]*nx + m0p[6]*ny + m0p[10]*nz) * w0);
            }
        } else if (act == 2u) {
            const uint16_t b1 = src.bones[1];
            if (b1 >= palSize) return false;
            const float w1 = src.weights[1];
            const float* const m1p = pal[b1].m;
            const float m0  = m0p[0]*w0  + m1p[0]*w1;
            const float m1  = m0p[1]*w0  + m1p[1]*w1;
            const float m2  = m0p[2]*w0  + m1p[2]*w1;
            const float m4  = m0p[4]*w0  + m1p[4]*w1;
            const float m5  = m0p[5]*w0  + m1p[5]*w1;
            const float m6  = m0p[6]*w0  + m1p[6]*w1;
            const float m8  = m0p[8]*w0  + m1p[8]*w1;
            const float m9  = m0p[9]*w0  + m1p[9]*w1;
            const float m10 = m0p[10]*w0 + m1p[10]*w1;
            const float m12 = m0p[12]*w0 + m1p[12]*w1;
            const float m13 = m0p[13]*w0 + m1p[13]*w1;
            const float m14 = m0p[14]*w0 + m1p[14]*w1;
            pos.x = m0*x + m4*y + m8*z + m12;
            pos.y = m1*x + m5*y + m9*z + m13;
            pos.z = m2*x + m6*y + m10*z + m14;
            norm = fastNormalize(m0*nx + m4*ny + m8*nz,
                                 m1*nx + m5*ny + m9*nz,
                                 m2*nx + m6*ny + m10*nz);
        } else {
            float m0 = m0p[0]*w0, m1 = m0p[1]*w0, m2 = m0p[2]*w0;
            float m4 = m0p[4]*w0, m5 = m0p[5]*w0, m6 = m0p[6]*w0;
            float m8 = m0p[8]*w0, m9 = m0p[9]*w0, m10 = m0p[10]*w0;
            float m12 = m0p[12]*w0, m13 = m0p[13]*w0, m14 = m0p[14]*w0;
            for (uint32_t j = 1; j < act; ++j) {
                const float w = src.weights[j];
                if (w <= 0.0f) continue;
                const uint16_t bone = src.bones[j];
                if (bone >= palSize) return false;
                const float* const m = pal[bone].m;
                m0  += m[0]*w;  m1  += m[1]*w;  m2  += m[2]*w;
                m4  += m[4]*w;  m5  += m[5]*w;  m6  += m[6]*w;
                m8  += m[8]*w;  m9  += m[9]*w;  m10 += m[10]*w;
                m12 += m[12]*w; m13 += m[13]*w; m14 += m[14]*w;
            }
            pos.x = m0*x + m4*y + m8*z + m12;
            pos.y = m1*x + m5*y + m9*z + m13;
            pos.z = m2*x + m6*y + m10*z + m14;
            norm = fastNormalize(m0*nx + m4*ny + m8*nz,
                                 m1*nx + m5*ny + m9*nz,
                                 m2*nx + m6*ny + m10*nz);
        }

        *reinterpret_cast<Vec3*>(dst + posOff)  = pos;
        *reinterpret_cast<Vec3*>(dst + normOff) = norm;
        if (writeUv) *reinterpret_cast<Vec2*>(dst + uvOff) = src.uv;
        dst += stride;

        if (computeBounds) {
            if (i == 0) {
                minX = maxX = pos.x; minY = maxY = pos.y; minZ = maxZ = pos.z;
            } else {
                if (pos.x < minX) minX = pos.x; else if (pos.x > maxX) maxX = pos.x;
                if (pos.y < minY) minY = pos.y; else if (pos.y > maxY) maxY = pos.y;
                if (pos.z < minZ) minZ = pos.z; else if (pos.z > maxZ) maxZ = pos.z;
            }
        }
    }
    if (computeBounds) {
        outMin = {minX, minY, minZ};
        outMax = {maxX, maxY, maxZ};
    }
    return true;
}
}
