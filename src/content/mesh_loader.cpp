#include "mesh_loader.h"
#include "asset_pack.h"

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace content {
namespace {
uint32_t be32(const uint8_t* p) {
    return (uint32_t(p[0])<<24)|(uint32_t(p[1])<<16)|(uint32_t(p[2])<<8)|p[3];
}
float floatBE(const uint8_t* p) {
    uint32_t bits=be32(p); float result; std::memcpy(&result,&bits,4); return result;
}

bool parseMeshBytes(const uint8_t* bytes, size_t byteSize, std::unique_ptr<Mesh>& outMesh, std::string& errorMessage) {
    if (!bytes || byteSize < 32 || byteSize > 128u * 1024u * 1024u) {
        errorMessage = "invalid mesh file size";
        return false;
    }
    const uint32_t vertices = be32(bytes), indices = be32(bytes + 4);
    const uint64_t end = 32ull + uint64_t(vertices) * 36 + uint64_t(indices) * 2;
    if (vertices > 65536 || end > byteSize) { errorMessage = "invalid mesh counts/payload"; return false; }
    auto mesh = std::make_unique<Mesh>();
    mesh->aabbMin = {floatBE(bytes + 8), floatBE(bytes + 12), floatBE(bytes + 16)};
    mesh->aabbMax = {floatBE(bytes + 20), floatBE(bytes + 24), floatBE(bytes + 28)};
    mesh->localCenter = {
        (mesh->aabbMin.x + mesh->aabbMax.x) * 0.5f,
        (mesh->aabbMin.y + mesh->aabbMax.y) * 0.5f,
        (mesh->aabbMin.z + mesh->aabbMax.z) * 0.5f,
    };
    const float hx = (mesh->aabbMax.x - mesh->aabbMin.x) * 0.5f;
    const float hy = (mesh->aabbMax.y - mesh->aabbMin.y) * 0.5f;
    const float hz = (mesh->aabbMax.z - mesh->aabbMin.z) * 0.5f;
    mesh->localRadius = std::sqrt(hx * hx + hy * hy + hz * hz);
    mesh->hasBounds = true;
    mesh->vertices.resize(vertices);
    mesh->indices.resize(indices);
    static_assert(sizeof(Vertex) == 36);
    if constexpr (std::endian::native == std::endian::big) {
        std::memcpy(mesh->vertices.data(), bytes + 32, size_t(vertices) * 36);
        std::memcpy(mesh->indices.data(), bytes + 32 + size_t(vertices) * 36, size_t(indices) * 2);
    } else {
        for (size_t i = 0; i < vertices; ++i) {
            const auto* v = bytes + 32 + i * 36; auto& dst = mesh->vertices[i];
            dst.pos = {floatBE(v), floatBE(v + 4), floatBE(v + 8)};
            dst.uv = {floatBE(v + 12), floatBE(v + 16)};
            dst.normal = {floatBE(v + 20), floatBE(v + 24), floatBE(v + 28)};
            std::memcpy(dst.color, v + 32, 4);
        }
        for (size_t i = 0; i < indices; ++i) {
            const auto* v = bytes + 32 + size_t(vertices) * 36 + i * 2;
            mesh->indices[i] = (uint16_t(v[0]) << 8) | v[1];
        }
    }
    bool allWhite = true;
    for (size_t i = 0; i < vertices; ++i) {
        const uint8_t* c = mesh->vertices[i].color;
        if ((c[0] & c[1] & c[2] & c[3]) != 255u) {
            allWhite = false;
            break;
        }
    }
    mesh->allWhiteVertices = allWhite;
    for (uint16_t index : mesh->indices) if (index >= vertices) {
        errorMessage = "mesh index out of bounds"; return false;
    }
    const char* texture = reinterpret_cast<const char*>(bytes + end);
    size_t textureSize = byteSize - size_t(end);
    if (const void* zero = std::memchr(texture, 0, textureSize)) textureSize = static_cast<const char*>(zero) - texture;
    mesh->textureName.assign(texture, textureSize);
    outMesh = std::move(mesh); errorMessage.clear(); return true;
}
}

bool loadMeshFromFile(const std::string& path, std::unique_ptr<Mesh>& outMesh, std::string& errorMessage) {
    // Prefer indexed meshes.pack when mounted (zero FSA open/stat/close overhead).
    const auto& pack = AssetPackRegistry::instance().meshes;
    if (pack.isOpen()) {
        static AssetPack::RawBuffer scratch;
        size_t packedSize = 0;
        if (pack.readBytesFast(AssetPack::basenameOf(path), scratch, packedSize)) {
            return parseMeshBytes(scratch.ptr, packedSize, outMesh, errorMessage);
        }
    }

    // Single FILE* read (faster than std::ifstream on WUT FSA).
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) { errorMessage="failed to open file"; return false; }
    std::fseek(f, 0, SEEK_END);
    const long length = std::ftell(f);
    if (length < 32 || length > 128*1024*1024) { std::fclose(f); errorMessage="invalid mesh file size"; return false; }
    std::fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> bytes(static_cast<size_t>(length));
    const size_t got = std::fread(bytes.data(), 1, bytes.size(), f);
    std::fclose(f);
    if (got != bytes.size()) { errorMessage="failed to read mesh"; return false; }
    return parseMeshBytes(bytes.data(), bytes.size(), outMesh, errorMessage);
}
} // namespace content
