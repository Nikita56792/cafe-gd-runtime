#pragma once
#include "../math/math.h"
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace content {
struct SkinVertex {
    Vec3 position{}, normal{};
    Vec2 uv{};
    std::array<uint16_t,8> bones{};
    std::array<float,8> weights{};
    uint8_t activeInfluences = 0; // 0 = inspect up to SkinData::influences; >0 = compacted leading influences
};
struct SkinBoneBounds { Vec3 lower{},upper{}; bool used=false; };
struct CompactSkinVertex {
    Vec3 position{}, normal{};
    uint16_t bones[4]{};
    float weights[4]{};
    uint8_t activeInfluences = 0;
};
struct SkinData {
    uint32_t influences = 0;
    std::vector<SkinVertex> vertices;
    std::vector<CompactSkinVertex> compactVertices;
    bool useCompact4 = false;
    std::vector<SkinBoneBounds> boneBounds;
    std::vector<uint16_t> usedBones;
    float minimumWeightSum=1,maximumWeightSum=1;
};
bool loadSkinFromFile(const std::string& path, SkinData& output, std::string& error);
bool skinPoseBounds(const SkinData& data,const std::vector<Mat4>& palette,Vec3& lower,Vec3& upper);
bool deformSkinVertex(const SkinVertex& source, uint32_t influences,
                      const std::vector<Mat4>& palette, Vec3& position, Vec3& normal);
bool deformSkinVertices(const SkinData& data, const std::vector<Mat4>& palette,
                        void* outVerts, size_t stride, size_t posOff, size_t normOff, size_t uvOff,
                        Vec3& outMin, Vec3& outMax,
                        bool writeUv = true, bool computeBounds = true);
}
