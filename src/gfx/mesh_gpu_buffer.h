#pragma once
// ─── MeshGPUBuffer ────────────────────────────────────────────────────────────
// Persistent GPU vertex + index buffers for a single Mesh.
//
// Strategy
// ─────────
//  • Allocated in MEM2 (DDR3) with GX2-required alignment.
//  • CPU data is copied once at mesh load time; `GX2Invalidate` flushes the
//    CPU cache and invalidates the attribute-buffer domain so GPU7 sees the
//    updated data without a DMA copy.
//  • Every frame: set the attribute buffer pointer + call GX2DrawIndexedEx.
//    No per-frame allocation, no per-frame memcpy.
//
// Cache coherency
// ───────────────
//  Wii U CPU/GPU share MEM2 but are NOT cache-coherent.  All data written by
//  the CPU and consumed by the GPU as vertex/index data must be flushed with
//  GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER before the draw call.  GX2RBuffer
//  (the newer GX2R API) does this automatically on GX2RUnlockBufferEx; this
//  file uses the lower-level approach for explicit control.
//
// Memory layout (for GPU7 fetch shader):
//   stride  = sizeof(Vertex) = 36 bytes
//   offset 0  : position  xyz  float32×3
//   offset 12 : uv        xy   float32×2
//   offset 20 : normal    xyz  float32×3
//   offset 32 : color     rgba uint8×4   (normalised to [0,1] by fetch shader)

#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <malloc.h>    // memalign
#include <gx2/mem.h>   // GX2Invalidate
#include <coreinit/cache.h>

// Alignment requirements dictated by GPU7 / GX2 driver:
//   Vertex buffers : 256-byte aligned
//   Index buffers  : 4-byte aligned (uint16 indices)
static constexpr uint32_t kVBOAlignment = 256u;
static constexpr uint32_t kIBOAlignment = 32u; // GX2_INDEX_BUFFER_ALIGNMENT (wut/include/gx2/enum.h)

struct MeshGPUBuffer {
    void*    vboData    = nullptr;  // memalign'd vertex data in MEM2
    uint32_t vboBytes   = 0;        // total byte size of vboData
    uint32_t vboStride  = 0;        // bytes per vertex

    void*    iboData    = nullptr;  // memalign'd index data in MEM2
    uint32_t iboBytes   = 0;        // total byte size of iboData
    uint32_t indexCount = 0;        // number of indices

    bool     valid      = false;

    // ── Upload vertex data ────────────────────────────────────────────────────
    // vertexBytes  = total size in bytes
    // strideBytes  = sizeof(Vertex)
    // indexCount_  = number of uint16 indices
    // indexBytes   = indexCount_ * sizeof(uint16_t)
    void upload(const void* vertices,
                uint32_t    vertexBytes,
                uint32_t    strideBytes,
                const void* indices,
                uint32_t    indexBytes,
                uint32_t    indexCount_)
    {
        destroy();

        vboBytes  = vertexBytes;
        vboStride = strideBytes;
        vboData   = memalign(kVBOAlignment, vertexBytes);
        if (vboData) {
            std::memcpy(vboData, vertices, vertexBytes);
            // Flush CPU dcache once, then invalidate GPU attribute cache only
            // (GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER would call DCFlushRange a second time).
            DCFlushRange(vboData, vboBytes);
            GX2Invalidate(GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER, vboData, vboBytes);
        }

        iboBytes   = indexBytes;
        indexCount = indexCount_;
        iboData    = memalign(kIBOAlignment, indexBytes);
        if (iboData) {
            std::memcpy(iboData, indices, indexBytes);
            DCFlushRange(iboData, iboBytes);
            GX2Invalidate(GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER, iboData, iboBytes);
        }

        valid = (vboData != nullptr) && (iboData != nullptr);
    }

    // ── Re-invalidate after CPU modifications ─────────────────────────────────
    // Call if you update vertex/index data in place after the initial upload.
    void invalidateVBO() {
        if (vboData && vboBytes > 0) {
            DCFlushRange(vboData, vboBytes);
            GX2Invalidate(GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER, vboData, vboBytes);
        }
    }

    void invalidateIBO() {
        if (iboData && iboBytes > 0) {
            DCFlushRange(iboData, iboBytes);
            GX2Invalidate(GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER, iboData, iboBytes);
        }
    }

    // ── Free GPU-accessible memory ────────────────────────────────────────────
    void destroy() {
        if (vboData) { free(vboData); vboData = nullptr; }
        if (iboData) { free(iboData); iboData = nullptr; }
        vboBytes   = 0;
        vboStride  = 0;
        iboBytes   = 0;
        indexCount = 0;
        valid      = false;
    }

    ~MeshGPUBuffer() { destroy(); }

    // Non-copyable; ownership is explicit.
    MeshGPUBuffer()                              = default;
    MeshGPUBuffer(const MeshGPUBuffer&)            = delete;
    MeshGPUBuffer& operator=(const MeshGPUBuffer&) = delete;
    MeshGPUBuffer(MeshGPUBuffer&& o) noexcept
        : vboData(o.vboData), vboBytes(o.vboBytes), vboStride(o.vboStride)
        , iboData(o.iboData), iboBytes(o.iboBytes), indexCount(o.indexCount)
        , valid(o.valid)
    {
        o.vboData = nullptr; o.iboData = nullptr; o.valid = false;
    }
};
