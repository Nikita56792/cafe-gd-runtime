#pragma once
// ─── GX2TextureCache ──────────────────────────────────────────────────────────
// Loads TGA/BMP images from disk, converts them to GX2Texture (RGBA8,
// GX2_TILE_MODE_LINEAR_ALIGNED), and caches them by name.
//
// Memory model
// ────────────
//  Texture image data lives in MEM2 (DDR3), allocated with memalign().
//  After CPU writes, GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, ...) is
//  called so the GPU texture cache sees the correct pixels.
//
// Samplers
// ────────
//  Two global GX2Sampler objects are pre-initialised:
//    defaultSampler  — bilinear min+mag, anisotropic ×4, wrap UV
//    uiSampler       — nearest-neighbour, clamp UV  (pixel-perfect UI glyphs)
//
// Tile mode
// ─────────
//  Compressed BC textures are always tiled, including late-loaded materials.
//  Linear BC surfaces are used only as GX2CopySurface staging. Uploads complete
//  outside render passes before their destination becomes shader-readable.

#include <gx2/texture.h>
#include <gx2/sampler.h>
#include <gx2/surface.h>
#include <gx2/event.h>
#include <gx2/utils.h>
#include <gx2/mem.h>
#include <whb/log.h>
#include <coreinit/thread.h>
#include <coreinit/mutex.h>
#include <coreinit/cache.h>
#include <coreinit/time.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <malloc.h>
#include <sys/stat.h>
#include <fstream>
#include <algorithm>
#include <array>
#include <cctype>
#include <deque>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../content/asset_pack.h"
#include "gx2_completion.h"
#include "texture_upload_policy.h"

#ifndef OPENBR_WIIU_ENABLE_ASYNC_TEXTURE_STREAMING
#define OPENBR_WIIU_ENABLE_ASYNC_TEXTURE_STREAMING 0
#endif

// GX2 exports present in WUT's import library; pitch is in compression blocks
// for BC formats, pixels otherwise (matching GX2CalcSurfaceSizeAndAlignment).
extern "C" uint32_t GX2GetSurfaceMipPitch(const GX2Surface*, uint32_t);

// ─── GX2TextureEntry ─────────────────────────────────────────────────────────
struct GX2TextureEntry {
    GX2Texture  texture;
    std::string debugName;
    void*       imageData  = nullptr; // freed by GX2TextureCache::releaseAll()
    void*       mipmapData = nullptr; // optional mipmap allocation, freed by releaseAll()
    bool        hasAlpha   = false;   // true when source image had alpha channel
    bool        valid      = false;
};

// ─── GX2TextureCache ─────────────────────────────────────────────────────────
class GX2TextureCache {
public:
    GX2Sampler defaultSampler;   // bilinear, aniso ×4, wrap
    GX2Sampler materialSamplers[6];
    GX2Sampler uiSampler;        // nearest, clamp (UI / font atlas)

    // Must be called once after GX2 (WHBGfx) is initialised.
    //
    // The first GX2 port attempted to stream image files from a Core-2 thread.
    // That path remains available behind OPENBR_WIIU_ENABLE_ASYNC_TEXTURE_STREAMING,
    // but the default is deterministic main-thread promotion: decode pixels,
    // build the pitch-aligned GX2Texture and cache it before returning from the
    // draw that requested the material.  Cemu 2.6/WUT stdio can fail secondary
    // thread file I/O without a useful foreground log; caching those failures
    // leaves scene meshes permanently bound to the white fallback texture.
    void init();

    // Look up or load a texture by basename (e.g. "wall01.tga").
    // In the default synchronous mode this returns a valid GX2 texture or a
    // cached nullptr for a real load failure.  In optional async mode, first use
    // can return nullptr until updateStreaming() promotes the ready texture.
    GX2TextureEntry* getOrLoad(const std::string& textureName);
    bool isTextureInFlight(const std::string& textureName) const {
        auto it = cache_.find(textureName);
        return inFlight_.count(textureName) != 0 || isBackgroundQueued(textureName) ||
            drawRequests_.contains(textureName) ||
            (it != cache_.end() && it->second && !it->second->valid);
    }
    void setDrawing(bool value) { drawRequests_.setDrawing(value); }
    bool prepareDrawRequests() {
        auto requests = drawRequests_.take();
        for (const auto& key : requests) getOrLoad(key);
        const bool uploaded = !pendingTiledEntries_.empty();
        flushHardwareTiling();
        return uploaded && !tiledTransferFailed_;
    }

    // Call once per frame on the main thread to promote pixel buffers that the
    // stream thread finished loading into full GX2Texture entries.
    // Returns true if at least one new texture was promoted (caller should
    // trigger a static-batch rebuild to swap in real textures for placeholders).
    bool updateStreaming();

    // Register additional filesystem roots to search for textures.
    // Only keeps directories that actually exist so resolveTexturePath never wastes
    // Wii U FSA syscalls probing non-existent development paths.
    void addSearchRoot(const std::string& path) {
        struct stat st{};
        if (::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
            if (std::find(searchRoots_.begin(), searchRoots_.end(), path) == searchRoots_.end()) {
                searchRoots_.push_back(path);
            }
        }
    }

    // Enable hardware tiling + mipmap upload via GX2CopySurface ONLY outside active
    // render passes (e.g. during scene/prefab preload). Call flushHardwareTiling()
    // after preload to retire the linear staging buffers with batched GX2CopySurface.
    void setHardwareTilingAllowed(bool allow) {
        if (allow == hardwareTilingAllowed_) return;
        if (allow) {
            hardwareTilingAllowed_ = true;
            if (!tileArena_) {
                for (size_t cap : {size_t(48u * 1024u * 1024u), size_t(32u * 1024u * 1024u), size_t(16u * 1024u * 1024u)}) {
                    tileArena_ = static_cast<uint8_t*>(memalign(4096u, cap));
                    if (tileArena_) {
                        tileArenaCap_ = cap;
                        tileArenaUsed_ = 0u;
                        break;
                    }
                }
            }
        } else {
            flushHardwareTiling();
            hardwareTilingAllowed_ = false;
            if (tileArena_ && !tiledTransferFailed_) {
                free(tileArena_);
                tileArena_ = nullptr;
                tileArenaCap_ = 0u;
                tileArenaUsed_ = 0u;
            }
            if (preloadNativeCount_ > 0 || preloadFontCount_ > 0) {
                WHBLogPrintf("[Texture preload summary] native=%u (%.2f MB) fonts=%u (%.2f MB)",
                             preloadNativeCount_, preloadNativeBytes_ / 1048576.0,
                             preloadFontCount_, preloadFontBytes_ / 1048576.0);
                preloadNativeCount_ = 0;
                preloadNativeBytes_ = 0;
                preloadFontCount_ = 0;
                preloadFontBytes_ = 0;
            }
            packScratch_.release();
        }
    }
    void flushHardwareTiling() {
        if (tiledTransferFailed_) return;
        if (pendingTileCopies_.empty() && pendingTileStaging_.empty() && pendingTiledEntries_.empty()) return;
        if (tileArena_ && tileArenaUsed_ > 0u) {
            DCFlushRange(tileArena_, tileArenaUsed_);
            GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE, tileArena_, tileArenaUsed_);
        }
        for (const auto& s : pendingTileStaging_) {
            if (s.ptr && s.size > 0u) {
                DCFlushRange(s.ptr, s.size);
                GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE, s.ptr, s.size);
            }
        }
        for (const auto& c : pendingTileCopies_) {
            GX2CopySurface(const_cast<GX2Surface*>(&c.linear), 0, 0, c.dst, c.mip, 0);
        }
        const bool copied = gx2DrainCompleted();
        if (!copied) {
            // A timeout is not retirement: retain source/destination allocations
            // and keep incomplete textures unavailable to subsequent draws.
            WHBLogPrintf("[GPU upload fault] tiled copy timed out copies=%zu entries=%zu; staging retained",
                         pendingTileCopies_.size(), pendingTiledEntries_.size());
            tiledTransferFailed_ = true;
            return;
        }
        tileArenaUsed_ = 0u;
        for (const auto& s : pendingTileStaging_) {
            if (s.ptr) free(s.ptr);
        }
        pendingTileStaging_.clear();
        pendingTileCopies_.clear();
        pendingTileStagingBytes_ = 0u;
        for (GX2TextureEntry* entry : pendingTiledEntries_) {
            if (!entry) continue;
            entry->valid = true;
            if (entry->texture.surface.image && entry->texture.surface.imageSize) {
                GX2Invalidate(static_cast<GX2InvalidateMode>(GX2_INVALIDATE_MODE_COLOR_BUFFER |
                                                             GX2_INVALIDATE_MODE_TEXTURE),
                              entry->texture.surface.image,
                              entry->texture.surface.imageSize);
            }
            if (entry->texture.surface.mipmaps && entry->texture.surface.mipmapSize) {
                GX2Invalidate(static_cast<GX2InvalidateMode>(GX2_INVALIDATE_MODE_COLOR_BUFFER |
                                                             GX2_INVALIDATE_MODE_TEXTURE),
                              entry->texture.surface.mipmaps,
                              entry->texture.surface.mipmapSize);
            }
        }
        pendingTiledEntries_.clear();
    }

    bool hasTransferFailure() const { return tiledTransferFailed_; }
    // Only after GX2ResetGPU: abandoned commands cannot read these allocations.
    void discardPendingUploadsAfterGpuReset() {
        for (const auto& staging:pendingTileStaging_) if(staging.ptr) free(staging.ptr);
        pendingTileStaging_.clear(); pendingTileCopies_.clear(); pendingTiledEntries_.clear();
        pendingTileStagingBytes_=0; tileArenaUsed_=0; tiledTransferFailed_=false;
    }

    // ── Core-2 AssetPack staged background preloader ──────────────────────────
    // Reads + LZ4-decompresses deferred scene phases on Core 2 using independent
    // read-only AssetPack FILE* handles; main thread promotes 1..2 items per frame
    // right after beginFrame() (outside render pass) via async GX2CopySurface.
    void startBackgroundPreload(const std::vector<std::pair<uint8_t, std::string>>& items);
    bool promoteBackgroundTextures(uint32_t frameSlot, int maxItems = 2, size_t maxBytes = 2u * 1024u * 1024u);
    void cancelBackgroundPreload(bool waitGpu = true);
    GX2TextureEntry* getCached(const std::string& textureName) const {
        auto it = cache_.find(textureName);
        return it != cache_.end() ? it->second : nullptr;
    }
    bool isBackgroundQueued(const std::string& textureName) const {
        return bgQueuedKeys_.count(textureName) != 0u;
    }
    bool hasPendingBackgroundWork() const {
        return !bgQueuedKeys_.empty();
    }

    void pinKey(const std::string& key) {
        if (!key.empty()) pinnedKeys_.insert(key);
    }

    // Free all non-pinned scene textures while preserving persistent startup textures
    // and any keys listed in keepKeys (e.g. shared textures across mp_lobby -> mp_main).
    // Must only be called after GX2DrawDone().
    void releaseSceneTexturesExcept(const std::unordered_set<std::string>& keepKeys);
    void releaseSceneTextures() {
        static const std::unordered_set<std::string> kEmpty;
        releaseSceneTexturesExcept(kEmpty);
    }

    // Free all loaded textures and stop the stream thread (call before GX2 shutdown).
    // When gpuActive is false (e.g. during ProcUI EXITING after foreground release),
    // skips GX2DrawDone / GX2CopySurface so shutdown never deadlocks on a released GPU.
    void releaseAll(bool gpuActive = false);

    // Create a GX2TextureEntry from an in-memory RGBA8 pixel buffer.
    // Takes ownership of 'pixels' (must be memalign(64)-allocated).
    // The entry is NOT inserted into the path cache — use when you have
    // raw pixel data (e.g. embedded font atlas from memory).
    GX2TextureEntry* createFromRGBA8(uint8_t* pixels,
                                     uint32_t w, uint32_t h,
                                     bool hasAlpha);

    ~GX2TextureCache() { releaseAll(); }

private:
    // ── Synchronous cache (main thread only) ──────────────────────────────────
    std::unordered_map<std::string, GX2TextureEntry*> cache_;
    bool tiledTransferFailed_ = false;
    std::unordered_set<std::string>                   pinnedKeys_;
    std::vector<std::string>                          searchRoots_;
    struct StandaloneTileStaging {
        void* ptr = nullptr;
        size_t size = 0;
    };
    struct PendingTileCopy {
        GX2Surface linear{};
        GX2Surface* dst = nullptr;
        uint32_t mip = 0;
    };
    bool                                              hardwareTilingAllowed_ = false;
    TextureDrawRequests                               drawRequests_;
    uint8_t*                                          tileArena_ = nullptr;
    size_t                                            tileArenaCap_ = 0;
    size_t                                            tileArenaUsed_ = 0;
    std::vector<StandaloneTileStaging>                pendingTileStaging_;
    std::vector<PendingTileCopy>                      pendingTileCopies_;
    std::vector<GX2TextureEntry*>                     pendingTiledEntries_;
    content::AssetPack::RawBuffer                     packScratch_;
    uint32_t                                          preloadNativeCount_ = 0;
    uint64_t                                          preloadNativeBytes_ = 0;
    uint32_t                                          preloadFontCount_ = 0;
    uint64_t                                          preloadFontBytes_ = 0;
    size_t                                            pendingTileStagingBytes_ = 0;
    static constexpr size_t                           kMaxPendingTileStagingBytes = 32u * 1024u * 1024u;

    uint8_t* allocTileStaging(size_t alignment, size_t bytes) {
        const size_t alignReq = std::max<size_t>(64u, alignment);
        if (tileArena_ && alignReq <= 4096u && bytes <= tileArenaCap_) {
            size_t alignedOff = (tileArenaUsed_ + alignReq - 1u) & ~(alignReq - 1u);
            if (alignedOff + bytes > tileArenaCap_) {
                flushHardwareTiling();
                if (tiledTransferFailed_) return nullptr;
                alignedOff = 0u;
            }
            uint8_t* ptr = tileArena_ + alignedOff;
            tileArenaUsed_ = alignedOff + bytes;
            return ptr;
        }
        if (pendingTileStagingBytes_ + bytes > kMaxPendingTileStagingBytes && !pendingTileStaging_.empty()) {
            flushHardwareTiling();
            if (tiledTransferFailed_) return nullptr;
        }
        uint8_t* ptr = static_cast<uint8_t*>(memalign(alignReq, bytes));
        if (ptr) {
            pendingTileStaging_.push_back({ptr, bytes});
            pendingTileStagingBytes_ += bytes;
        }
        return ptr;
    }

    // ── Async streaming (Core 2 OSThread) ────────────────────────────────────
    // Slot lifecycle:
    //   main: new AsyncSlot → pendingQueue_ + inFlight_ → getOrLoad returns nullptr
    //   Core2: pendingQueue_ → load pixels → readyQueue_
    //   main: readyQueue_ → buildGX2Texture → cache_ → delete slot
    struct AsyncSlot {
        std::string cacheKey;
        std::string resolvedPath;
        uint8_t*    pixels   = nullptr; // memalign(64)-allocated; owned
        uint32_t    w        = 0;
        uint32_t    h        = 0;
        bool        hasAlpha = false;
        bool        failed   = false;
    };

    // Both queues guarded by queueMutex_.
    std::deque<AsyncSlot*>  pendingQueue_;
    std::deque<AsyncSlot*>  readyQueue_;
    OSMutex                 queueMutex_;
    bool                    queueMutexReady_ = false;

    // Keys currently in pendingQueue_ or readyQueue_ (main thread only, no lock).
    std::unordered_set<std::string> inFlight_;

    static constexpr uint32_t kStreamStackSize = 128u * 1024u;
    OSThread  streamThread_;
    void*     streamStack_    = nullptr;
    volatile bool streamRunning_ = false;

    static int32_t streamThreadEntry(int32_t argc, const char** argv);
    void           streamLoop();

    // ── Core-2 AssetPack background staging state ─────────────────────────────
    struct BgPendingItem {
        uint8_t phase = 1;
        std::string cacheKey;
        std::string packKey;
        bool isFont = false;
        uint32_t generation = 0;
    };
    struct BgReadyItem {
        uint8_t phase = 1;
        std::string cacheKey;
        std::string packKey;
        bool isFont = false;
        uint32_t generation = 0;
        uint8_t* bytes = nullptr;
        size_t size = 0;
        bool failed = false;
    };
    OSMutex                         bgMutex_{};
    bool                            bgMutexReady_ = false;
    OSThread                        bgThread_{};
    void*                           bgStack_ = nullptr;
    volatile bool                   bgThreadStarted_ = false;
    volatile bool                   bgStopRequested_ = false;
    volatile bool                   bgWorkerBusy_ = false;
    uint32_t                        bgGeneration_ = 1u;
    std::deque<BgPendingItem>       bgPending_;
    std::deque<BgReadyItem>         bgReady_;
    std::unordered_set<std::string> bgQueuedKeys_;
    std::array<uint32_t, 4>         bgPhaseRemaining_{};
    std::array<bool, 4>             bgPhasePromotedAny_{};
    std::vector<void*>              retiredBgTileStaging_[3];
    content::AssetPack              bgTexPack_;
    content::AssetPack              bgFontPack_;
    std::string                     bgTexPackPath_;
    std::string                     bgFontPackPath_;

    static int32_t bgThreadEntry(int32_t argc, const char** argv);
    void           bgWorkerLoop();
    void           ensureBgThreadStarted();
    GX2TextureEntry* buildTiledNativeTextureAsync(const uint8_t* data, size_t len, uint32_t frameSlot, const char* label);
    void           freeRetiredBgStaging(uint32_t frameSlot);
    static bool    resolvePackKeyForTexture(const std::string& textureName, std::string& outPackKey, bool& outIsFont);

    // ── File helpers ──────────────────────────────────────────────────────────
    static bool fileExists(const std::string& p);
    std::string resolveTexturePath(const std::string& name) const;

    // ── Image loaders ─────────────────────────────────────────────────────────
    // Returns a heap-allocated RGBA8 buffer + dimensions, or nullptr on failure.
    static uint8_t* loadTGAFromMemory(const uint8_t* data, size_t len,
                                      uint32_t& outW, uint32_t& outH,
                                      bool& outHasAlpha);
    static uint8_t* loadBMPFromMemory(const uint8_t* data, size_t len,
                                      uint32_t& outW, uint32_t& outH,
                                      bool& outHasAlpha);
    static uint8_t* loadTGA(const std::string& path,
                             uint32_t& outW, uint32_t& outH,
                             bool& outHasAlpha);
    static uint8_t* loadBMP(const std::string& path,
                             uint32_t& outW, uint32_t& outH,
                             bool& outHasAlpha);

    // ── GX2 texture construction (main thread only) ───────────────────────────
    GX2TextureEntry* tryLoadFromAssetPacks(const std::string& textureName);
    GX2TextureEntry* buildGX2Texture(const std::string& path,
                                     const std::string& cacheKey);
    GX2TextureEntry* buildNativeTextureFromMemory(const uint8_t* data, size_t len,
                                                  const char* label);
    GX2TextureEntry* buildNativeTexture(const std::string& path);
    GX2TextureEntry* buildAlphaTextureFromMemory(const uint8_t* data, size_t len,
                                                 const char* label);
    GX2TextureEntry* buildAlphaTexture(const std::string& path);
};

// ─── Inline implementation ────────────────────────────────────────────────────

inline void GX2TextureCache::init() {
    for(int mode=0;mode<6;++mode) {
        const auto xy=(mode%2)==0 ? GX2_TEX_XY_FILTER_MODE_POINT : GX2_TEX_XY_FILTER_MODE_LINEAR;
        GX2InitSampler(&materialSamplers[mode],GX2_TEX_CLAMP_MODE_WRAP,xy);
        GX2InitSamplerXYFilter(&materialSamplers[mode],xy,xy,mode>=4 ? GX2_TEX_ANISO_RATIO_4_TO_1 : GX2_TEX_ANISO_RATIO_NONE);
        GX2InitSamplerZMFilter(&materialSamplers[mode],GX2_TEX_Z_FILTER_MODE_LINEAR, mode>=2 ? GX2_TEX_MIP_FILTER_MODE_LINEAR : GX2_TEX_MIP_FILTER_MODE_NONE);
        GX2InitSamplerLOD(&materialSamplers[mode],0,mode>=2 ? 14.f : 0.f,0);
    }
    // ── Default sampler (bilinear, mipmapped, aniso ×2, wrap UV) ─────────────
    GX2InitSampler(&defaultSampler,
                   GX2_TEX_CLAMP_MODE_WRAP,
                   GX2_TEX_XY_FILTER_MODE_LINEAR);
    GX2InitSamplerLOD(&defaultSampler, 0.0f, 14.0f, 0.0f);
    GX2InitSamplerXYFilter(&defaultSampler,
                           GX2_TEX_XY_FILTER_MODE_LINEAR,
                           GX2_TEX_XY_FILTER_MODE_LINEAR,
                           GX2_TEX_ANISO_RATIO_2_TO_1);
    GX2InitSamplerZMFilter(&defaultSampler,
                           GX2_TEX_Z_FILTER_MODE_LINEAR,
                           GX2_TEX_MIP_FILTER_MODE_LINEAR);

    // ── UI sampler (nearest, clamp) ───────────────────────────────────────────
    GX2InitSampler(&uiSampler,
                   GX2_TEX_CLAMP_MODE_CLAMP,
                   GX2_TEX_XY_FILTER_MODE_POINT);
    GX2InitSamplerLOD(&uiSampler, 0.0f, 0.0f, 0.0f);
    GX2InitSamplerXYFilter(&uiSampler,
                           GX2_TEX_XY_FILTER_MODE_POINT,
                           GX2_TEX_XY_FILTER_MODE_POINT,
                           GX2_TEX_ANISO_RATIO_NONE);
    GX2InitSamplerZMFilter(&uiSampler,
                           GX2_TEX_Z_FILTER_MODE_POINT,
                           GX2_TEX_MIP_FILTER_MODE_NONE);

    OSInitMutex(&bgMutex_);
    bgMutexReady_ = true;

    // ── Optional async stream thread on Core 2 ────────────────────────────────
#if OPENBR_WIIU_ENABLE_ASYNC_TEXTURE_STREAMING
    OSInitMutex(&queueMutex_);
    queueMutexReady_ = true;
    streamStack_ = memalign(8u, kStreamStackSize);
    if (streamStack_) {
        // PowerPC stack grows downward — pass the high end as the stack pointer.
        void* stackTop = static_cast<uint8_t*>(streamStack_) + kStreamStackSize;
        const BOOL created = OSCreateThread(&streamThread_,
                                            &GX2TextureCache::streamThreadEntry,
                                            0,
                                            reinterpret_cast<char*>(this), // passed as argv in entry
                                            stackTop, kStreamStackSize,
                                            16,                              // normal priority
                                            OS_THREAD_ATTRIB_AFFINITY_CPU2); // dedicated I/O core
        if (created) {
            streamRunning_ = true;
            OSSetThreadName(&streamThread_, "GX2TexStream");
            OSResumeThread(&streamThread_);
            WHBLogPrintf("GX2TextureCache: stream thread started (Core 2, stack=%u)",
                         kStreamStackSize);
        } else {
            free(streamStack_);
            streamStack_ = nullptr;
            streamRunning_ = false;
            WHBLogPrintf("GX2TextureCache: stream thread creation failed, using synchronous load");
        }
    } else {
        WHBLogPrintf("GX2TextureCache: stack alloc failed, using synchronous load");
    }
#else
    streamRunning_ = false;
    WHBLogPrintf("GX2TextureCache: synchronous texture loading enabled");
#endif
}

inline bool GX2TextureCache::fileExists(const std::string& p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 && !S_ISDIR(st.st_mode);
}

inline std::string GX2TextureCache::resolveTexturePath(const std::string& name) const {
    auto normalizeSlashes = [](std::string value) {
        std::replace(value.begin(), value.end(), '\\', '/');
        while (true) {
            const std::size_t pos = value.find("//");
            if (pos == std::string::npos) break;
            value.erase(pos, 1);
        }
        return value;
    };

    auto basename = [](const std::string& value) {
        const std::size_t slash = value.find_last_of('/');
        return slash == std::string::npos ? value : value.substr(slash + 1);
    };

    auto appendUnique = [](std::vector<std::string>& out, const std::string& value) {
        if (value.empty()) return;
        if (std::find(out.begin(), out.end(), value) == out.end()) {
            out.push_back(value);
        }
    };

    auto appendLoadableVariants = [&](std::vector<std::string>& out, const std::string& value) {
        if (value.empty()) return;
        const std::size_t dot = value.find_last_of('.');
        const std::string stem = (dot == std::string::npos) ? value : value.substr(0, dot);
        const std::string ext = (dot == std::string::npos) ? "" : value.substr(dot);

        if (ext != ".r8") appendUnique(out, stem + ".gxt");
        if (ext == ".r8") {
            appendUnique(out, value);
            appendUnique(out, stem + ".tga");
        } else if (ext == ".bmp" || ext == ".BMP") {
            appendUnique(out, value);
            appendUnique(out, stem + ".tga");
        } else if (ext == ".tga" || ext == ".TGA") {
            appendUnique(out, value);
            appendUnique(out, stem + ".bmp");
        } else {
            // Almost all converted 3D textures are .bmp; check .bmp before .tga to
            // cut failed FSA stat() calls in half during scene preload.
            appendUnique(out, stem + ".bmp");
            appendUnique(out, stem + ".tga");
        }
    };

    const std::string normalized = normalizeSlashes(name);
    if (!normalized.empty() && normalized[0] == '/' && fileExists(normalized)) {
        return normalized;
    }

    std::vector<std::string> relativeCandidates;
    const std::string resPrefix = "res://";
    if (normalized.rfind(resPrefix, 0) == 0) {
        appendUnique(relativeCandidates, normalized.substr(resPrefix.size()));
    }
    const std::string assetPrefix = "assets/textures/";
    const std::size_t assetPos = normalized.find(assetPrefix);
    if (assetPos != std::string::npos) {
        appendUnique(relativeCandidates, normalized.substr(assetPos + assetPrefix.size()));
    }
    const std::string texturesPrefix = "textures/";
    if (normalized.rfind(texturesPrefix, 0) == 0) {
        appendUnique(relativeCandidates, normalized.substr(texturesPrefix.size()));
    }
    appendUnique(relativeCandidates, basename(normalized));
    appendUnique(relativeCandidates, normalized);

    std::vector<std::string> loadableCandidates;
    for (const std::string& rel : relativeCandidates) {
        appendLoadableVariants(loadableCandidates, rel);
    }

    // Prefer searchRoots_ first (almost every game texture lives in /vol/content/assets/*).
    const bool preferFontRoot = normalized.ends_with(".r8");
    for (const auto& root : searchRoots_) {
        const bool isFontRoot = root.find("/fonts") != std::string::npos;
        if (preferFontRoot != isFontRoot) continue;
        for (const std::string& rel : loadableCandidates) {
            if (!rel.empty() && rel[0] == '/') continue;
            const std::string candidate = root + "/" + rel;
            if (fileExists(candidate)) return candidate;
        }
    }
    for (const auto& root : searchRoots_) {
        const bool isFontRoot = root.find("/fonts") != std::string::npos;
        if (preferFontRoot == isFontRoot) continue;
        for (const std::string& rel : loadableCandidates) {
            if (!rel.empty() && rel[0] == '/') continue;
            const std::string candidate = root + "/" + rel;
            if (fileExists(candidate)) return candidate;
        }
    }
    for (const std::string& candidate : loadableCandidates) {
        if (fileExists(candidate)) return candidate;
    }
    return {};
}

inline GX2TextureEntry* GX2TextureCache::tryLoadFromAssetPacks(const std::string& textureName) {
    if (textureName.empty()) return nullptr;
    auto& packs = content::AssetPackRegistry::instance();
    if (!packs.textures.isOpen() && !packs.fonts.isOpen()) return nullptr;

    std::string normalized = textureName;
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    const size_t slash = normalized.find_last_of('/');
    const std::string base = (slash == std::string::npos) ? normalized : normalized.substr(slash + 1);
    if (base.empty()) return nullptr;

    const size_t dot = base.find_last_of('.');
    const std::string stem = (dot == std::string::npos) ? base : base.substr(0, dot);
    std::string ext = (dot == std::string::npos) ? std::string{} : base.substr(dot);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    if (ext == ".r8") {
        if (!packs.fonts.isOpen()) return nullptr;
        size_t packSize = 0;
        if (!packs.fonts.readBytesFast(base, packScratch_, packSize)) return nullptr;
        return buildAlphaTextureFromMemory(packScratch_.ptr, packSize, base.c_str());
    }

    // Do not intercept absolute paths outside assets/textures (e.g. /vol/content/ui/font.bmp).
    if (normalized[0] == '/' && normalized.find("/assets/textures/") == std::string::npos) {
        return nullptr;
    }
    if (!packs.textures.isOpen()) return nullptr;

    std::array<std::string, 4> candidates = {
        stem + ".gxt",
        base,
        stem + ".bmp",
        stem + ".tga",
    };
    for (size_t i = 0; i < candidates.size(); ++i) {
        const std::string& key = candidates[i];
        if (key.empty()) continue;
        bool dup = false;
        for (size_t j = 0; j < i; ++j) {
            if (candidates[j] == key) { dup = true; break; }
        }
        if (dup) continue;
        const auto* ent = packs.textures.find(key);
        if (!ent) continue;
        size_t packSize = 0;
        if (!packs.textures.readBytesFast(*ent, packScratch_, packSize)) return nullptr;
        if (key.size() >= 4) {
            std::string kext = key.substr(key.size() - 4);
            for (char& c : kext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (kext == ".gxt") {
                return buildNativeTextureFromMemory(packScratch_.ptr, packSize, key.c_str());
            }
            uint32_t w = 0, h = 0;
            bool hasAlpha = false;
            uint8_t* pixels = (kext == ".tga")
                ? loadTGAFromMemory(packScratch_.ptr, packSize, w, h, hasAlpha)
                : loadBMPFromMemory(packScratch_.ptr, packSize, w, h, hasAlpha);
            if (!pixels) return nullptr;
            return createFromRGBA8(pixels, w, h, hasAlpha);
        }
    }
    return nullptr;
}

inline GX2TextureEntry* GX2TextureCache::getOrLoad(const std::string& textureName) {
    // Fast path: synchronous cache hit (includes nullptr for failed entries).
    auto it = cache_.find(textureName);
    if (it != cache_.end()) return it->second;

    // Background assets are published by promoteBackgroundTextures outside the
    // pass. Do not steal jobs into a synchronous linear upload while collecting
    // meshes (including skinned meshes outside the current camera frustum).
    if (bgQueuedKeys_.count(textureName) != 0u) return nullptr;
    if (drawRequests_.defer(textureName)) return nullptr;

    // In-flight: stream thread is still loading pixels.
    if (inFlight_.count(textureName)) return nullptr;

    // Fast path: load directly from indexed OBPK packs without FSA stat()/open() storms.
    if (GX2TextureEntry* packed = tryLoadFromAssetPacks(textureName)) {
        cache_[textureName] = packed;
        return packed;
    }

    // Resolve the filesystem path once.
    std::string resolved = resolveTexturePath(textureName);

    if (streamRunning_ && !resolved.ends_with(".r8")) {
        // Queue asynchronous disk I/O on Core 2.
        auto* slot = new AsyncSlot();
        slot->cacheKey     = textureName;
        slot->resolvedPath = resolved;
        inFlight_.insert(textureName);

        OSLockMutex(&queueMutex_);
        pendingQueue_.push_back(slot);
        OSUnlockMutex(&queueMutex_);

        return nullptr; // available after updateStreaming() promotes the entry
    }

    // Deterministic default path. Texture creation happens immediately on the
    // GX2 owner thread, so static batches are built with their real material
    // texture instead of a placeholder white texture.
    auto* entry = buildGX2Texture(resolved, textureName);
    cache_[textureName] = entry;
    return entry;
}

inline bool GX2TextureCache::updateStreaming() {
    // Drain the ready queue on the main thread and build GX2Textures.
    // This must run on the main thread because GX2 API calls are not thread-safe.
    bool anyPromoted = false;
    for (;;) {
        AsyncSlot* slot = nullptr;
        OSLockMutex(&queueMutex_);
        if (!readyQueue_.empty()) {
            slot = readyQueue_.front();
            readyQueue_.pop_front();
        }
        OSUnlockMutex(&queueMutex_);
        if (!slot) break;

        if (slot->failed || !slot->pixels) {
            cache_[slot->cacheKey] = nullptr; // permanently failed — don't retry
        } else {
            // createFromRGBA8 takes ownership of slot->pixels.
            GX2TextureEntry* entry = createFromRGBA8(
                slot->pixels, slot->w, slot->h, slot->hasAlpha);
            slot->pixels = nullptr;
            cache_[slot->cacheKey] = entry;
            if (entry) anyPromoted = true;
        }
        inFlight_.erase(slot->cacheKey);
        delete slot;
    }
    return anyPromoted;
}

inline bool GX2TextureCache::resolvePackKeyForTexture(const std::string& textureName,
                                                      std::string& outPackKey,
                                                      bool& outIsFont) {
    outPackKey.clear();
    outIsFont = false;
    if (textureName.empty()) return false;
    auto& packs = content::AssetPackRegistry::instance();
    std::string normalized = textureName;
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    const size_t slash = normalized.find_last_of('/');
    const std::string base = (slash == std::string::npos) ? normalized : normalized.substr(slash + 1);
    if (base.empty()) return false;
    const size_t dot = base.find_last_of('.');
    const std::string stem = (dot == std::string::npos) ? base : base.substr(0, dot);
    std::string ext = (dot == std::string::npos) ? std::string{} : base.substr(dot);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (ext == ".r8") {
        if (!packs.fonts.isOpen() || !packs.fonts.find(base)) return false;
        outPackKey = base;
        outIsFont = true;
        return true;
    }
    if (normalized[0] == '/' && normalized.find("/assets/textures/") == std::string::npos) return false;
    if (!packs.textures.isOpen()) return false;
    const std::string gxt = stem + ".gxt";
    if (packs.textures.find(gxt)) {
        outPackKey = gxt;
        outIsFont = false;
        return true;
    }
    return false;
}

inline void GX2TextureCache::freeRetiredBgStaging(uint32_t frameSlot) {
    const uint32_t s = frameSlot % 3u;
    for (void* ptr : retiredBgTileStaging_[s]) {
        if (ptr) free(ptr);
    }
    retiredBgTileStaging_[s].clear();
}

inline void GX2TextureCache::ensureBgThreadStarted() {
    if (bgThreadStarted_ || !bgMutexReady_) return;
    auto& packs = content::AssetPackRegistry::instance();
    if (!packs.textures.isOpen() && !packs.fonts.isOpen()) return;
    bgTexPackPath_ = packs.textures.path();
    bgFontPackPath_ = packs.fonts.path();
    bgStack_ = memalign(8u, kStreamStackSize);
    if (!bgStack_) return;
    void* stackTop = static_cast<uint8_t*>(bgStack_) + kStreamStackSize;
    bgStopRequested_ = false;
    const BOOL created = OSCreateThread(&bgThread_,
                                        &GX2TextureCache::bgThreadEntry,
                                        0,
                                        reinterpret_cast<char*>(this),
                                        stackTop, kStreamStackSize,
                                        18, // slightly lower priority than main game thread
                                        OS_THREAD_ATTRIB_AFFINITY_CPU2);
    if (created) {
        bgThreadStarted_ = true;
        OSSetThreadName(&bgThread_, "OpenBRBgPreload");
        OSResumeThread(&bgThread_);
        WHBLogPrintf("[BgPreload] Core 2 asset pack streamer started");
    } else {
        free(bgStack_);
        bgStack_ = nullptr;
    }
}

inline int32_t GX2TextureCache::bgThreadEntry(int32_t /*argc*/, const char** argv) {
    auto* self = reinterpret_cast<GX2TextureCache*>(const_cast<char**>(argv));
    if (self) self->bgWorkerLoop();
    return 0;
}

inline void GX2TextureCache::bgWorkerLoop() {
    if (!bgTexPackPath_.empty()) bgTexPack_.open(bgTexPackPath_);
    if (!bgFontPackPath_.empty()) bgFontPack_.open(bgFontPackPath_);
    content::AssetPack::RawBuffer scratch;
    while (!bgStopRequested_) {
        BgPendingItem job{};
        bool haveJob = false;
        bool backpressure = false;
        OSLockMutex(&bgMutex_);
        if (bgReady_.size() >= 6u) {
            backpressure = true;
        } else if (!bgPending_.empty()) {
            job = std::move(bgPending_.front());
            bgPending_.pop_front();
            haveJob = true;
            bgWorkerBusy_ = true;
        }
        OSUnlockMutex(&bgMutex_);

        if (!haveJob) {
            OSSleepTicks(OSMillisecondsToTicks(backpressure ? 2 : 5));
            continue;
        }

        BgReadyItem out{};
        out.phase = job.phase;
        out.cacheKey = std::move(job.cacheKey);
        out.packKey = std::move(job.packKey);
        out.isFont = job.isFont;
        out.generation = job.generation;
        out.failed = true;

        const content::AssetPack& pack = out.isFont ? bgFontPack_ : bgTexPack_;
        if (pack.isOpen()) {
            size_t decodedSize = 0;
            if (pack.readBytesFast(out.packKey, scratch, decodedSize) && decodedSize > 0u) {
                uint8_t* copy = static_cast<uint8_t*>(memalign(64u, decodedSize));
                if (copy) {
                    std::memcpy(copy, scratch.ptr, decodedSize);
                    out.bytes = copy;
                    out.size = decodedSize;
                    out.failed = false;
                }
            }
        }

        OSLockMutex(&bgMutex_);
        if (out.generation == bgGeneration_ && !bgStopRequested_) {
            bgReady_.push_back(std::move(out));
        } else if (out.bytes) {
            free(out.bytes);
        }
        bgWorkerBusy_ = false;
        OSUnlockMutex(&bgMutex_);
    }
    scratch.release();
    bgTexPack_.close();
    bgFontPack_.close();
}

inline void GX2TextureCache::startBackgroundPreload(const std::vector<std::pair<uint8_t, std::string>>& items) {
    cancelBackgroundPreload();
    if (items.empty() || !bgMutexReady_) return;
    ensureBgThreadStarted();
    if (!bgThreadStarted_) return;

    std::vector<BgPendingItem> jobs;
    jobs.reserve(items.size());
    std::unordered_set<std::string> seen;
    bgPhaseRemaining_.fill(0u);
    bgPhasePromotedAny_.fill(false);

    for (const auto& item : items) {
        const uint8_t phase = std::min<uint8_t>(item.first, 3u);
        const std::string& key = item.second;
        if (key.empty() || cache_.count(key) != 0u || !seen.insert(key).second) continue;
        std::string packKey;
        bool isFont = false;
        if (!resolvePackKeyForTexture(key, packKey, isFont)) continue;
        BgPendingItem j;
        j.phase = phase;
        j.cacheKey = key;
        j.packKey = std::move(packKey);
        j.isFont = isFont;
        j.generation = bgGeneration_;
        jobs.push_back(std::move(j));
        bgQueuedKeys_.insert(key);
        ++bgPhaseRemaining_[phase];
    }
    if (jobs.empty()) return;

    OSLockMutex(&bgMutex_);
    for (auto& j : jobs) bgPending_.push_back(std::move(j));
    OSUnlockMutex(&bgMutex_);
    WHBLogPrintf("[BgPreload] queued %zu assets (p1=%u p2=%u p3=%u)",
                 jobs.size(), bgPhaseRemaining_[1], bgPhaseRemaining_[2], bgPhaseRemaining_[3]);
}

inline void GX2TextureCache::cancelBackgroundPreload(bool waitGpu) {
    if (bgMutexReady_) {
        OSLockMutex(&bgMutex_);
        ++bgGeneration_;
        bgPending_.clear();
        for (auto& r : bgReady_) {
            if (r.bytes) free(r.bytes);
        }
        bgReady_.clear();
        OSUnlockMutex(&bgMutex_);
        while (bgWorkerBusy_) {
            OSSleepTicks(OSMillisecondsToTicks(1));
        }
        OSLockMutex(&bgMutex_);
        for (auto& r : bgReady_) {
            if (r.bytes) free(r.bytes);
        }
        bgReady_.clear();
        OSUnlockMutex(&bgMutex_);
    }
    bgQueuedKeys_.clear();
    bgPhaseRemaining_.fill(0u);
    bgPhasePromotedAny_.fill(false);
    if (waitGpu) {
        GX2DrawDone();
    }
    for (uint32_t s = 0; s < 3u; ++s) freeRetiredBgStaging(s);
}

inline GX2TextureEntry* GX2TextureCache::buildTiledNativeTextureAsync(const uint8_t* data, size_t len,
                                                                      uint32_t /*frameSlot*/, const char* label) {
    // Core 2 only reads/decompresses. Main-thread promotion uses the same tiled
    // upload transaction as scene preload, including every authored mip level.
    // promoteBackgroundTextures commits the whole batch before any draw can use it.
    const bool previous=hardwareTilingAllowed_;
    hardwareTilingAllowed_=true;
    GX2TextureEntry* entry=buildNativeTextureFromMemory(data,len,label);
    hardwareTilingAllowed_=previous;
    return entry;
}

inline bool GX2TextureCache::promoteBackgroundTextures(uint32_t frameSlot, int maxItems, size_t maxBytes) {
    // Free linear staging buffers from 3 frames ago (already retired by GX2DrawDone in beginFrame).
    freeRetiredBgStaging(frameSlot);
    if (tiledTransferFailed_ || !bgMutexReady_ || bgQueuedKeys_.empty()) return false;

    int promoted = 0;
    size_t promotedBytes = 0;
    bool phaseCompleted = false;
    while (promoted < maxItems && (promoted == 0 || promotedBytes < maxBytes)) {
        BgReadyItem item{};
        bool haveItem = false;
        OSLockMutex(&bgMutex_);
        if (!bgReady_.empty()) {
            item = std::move(bgReady_.front());
            bgReady_.pop_front();
            haveItem = true;
        }
        OSUnlockMutex(&bgMutex_);
        if (!haveItem) break;
        if (item.generation != bgGeneration_) {
            if (item.bytes) free(item.bytes);
            continue;
        }
        bgQueuedKeys_.erase(item.cacheKey);
        if (cache_.count(item.cacheKey) == 0u && !item.failed && item.bytes) {
            GX2TextureEntry* entry = item.isFont
                ? buildAlphaTextureFromMemory(item.bytes, item.size, item.packKey.c_str())
                : buildTiledNativeTextureAsync(item.bytes, item.size, frameSlot, item.packKey.c_str());
            if (entry) {
                cache_[item.cacheKey] = entry;
                bgPhasePromotedAny_[item.phase] = true;
                promotedBytes += item.size;
                ++promoted;
            }
        }
        if (item.bytes) free(item.bytes);
        if (bgPhaseRemaining_[item.phase] > 0u && --bgPhaseRemaining_[item.phase] == 0u) {
            if (bgPhasePromotedAny_[item.phase]) {
                bgPhasePromotedAny_[item.phase] = false;
                WHBLogPrintf("[BgPreload] phase %u complete (remaining queued=%zu)",
                             unsigned(item.phase), bgQueuedKeys_.size());
                if (bgQueuedKeys_.empty()) {
                    phaseCompleted = true;
                }
            }
        }
    }
    // GX2CopySurface is queued on GPU7. Complete the batch before publishing
    // valid tiled entries or recycling upload staging; frame count is not a fence.
    if (!pendingTileCopies_.empty()) flushHardwareTiling();
    return phaseCompleted && !tiledTransferFailed_;
}

inline void GX2TextureCache::releaseSceneTexturesExcept(const std::unordered_set<std::string>& keepKeys) {
    drawRequests_.clear();
    cancelBackgroundPreload();
    flushHardwareTiling();
    if (tileArena_) {
        free(tileArena_);
        tileArena_ = nullptr;
        tileArenaCap_ = 0u;
        tileArenaUsed_ = 0u;
    }
    packScratch_.release();
    size_t freedCount = 0;
    size_t freedBytes = 0;
    for (auto it = cache_.begin(); it != cache_.end();) {
        if (pinnedKeys_.count(it->first) != 0 || keepKeys.count(it->first) != 0) {
            ++it;
            continue;
        }
        if (it->second) {
            freedBytes += it->second->texture.surface.imageSize + it->second->texture.surface.mipmapSize;
            if (it->second->imageData) {
                free(it->second->imageData);
                it->second->imageData = nullptr;
            }
            if (it->second->mipmapData) {
                free(it->second->mipmapData);
                it->second->mipmapData = nullptr;
            }
            delete it->second;
            ++freedCount;
        }
        it = cache_.erase(it);
    }
    WHBLogPrintf("[GX2TextureCache] releaseSceneTextures freed=%zu kept=%zu mb=%.2f",
                 freedCount, cache_.size(), freedBytes / 1048576.0);
}

inline void GX2TextureCache::releaseAll(bool gpuActive) {
    drawRequests_.clear();
    if (bgThreadStarted_) {
        bgStopRequested_ = true;
        cancelBackgroundPreload(gpuActive);
        OSJoinThread(&bgThread_, nullptr);
        bgThreadStarted_ = false;
        if (bgStack_) { free(bgStack_); bgStack_ = nullptr; }
    }
    // Stop the stream thread first so it no longer touches shared state.
    if (streamRunning_) {
        streamRunning_ = false;
        OSJoinThread(&streamThread_, nullptr);
        if (streamStack_) { free(streamStack_); streamStack_ = nullptr; }
    }

    // Free any in-flight slots that the thread never processed.
    if (queueMutexReady_) {
        OSLockMutex(&queueMutex_);
        for (auto* s : pendingQueue_) { if (s->pixels) free(s->pixels); delete s; }
        for (auto* s : readyQueue_)   { if (s->pixels) free(s->pixels); delete s; }
        pendingQueue_.clear();
        readyQueue_.clear();
        OSUnlockMutex(&queueMutex_);
    } else {
        for (auto* s : pendingQueue_) { if (s->pixels) free(s->pixels); delete s; }
        for (auto* s : readyQueue_)   { if (s->pixels) free(s->pixels); delete s; }
        pendingQueue_.clear();
        readyQueue_.clear();
    }
    inFlight_.clear();

    if (gpuActive) {
        flushHardwareTiling();
    } else {
        discardPendingUploadsAfterGpuReset();
    }
    if (tileArena_) {
        free(tileArena_);
        tileArena_ = nullptr;
        tileArenaCap_ = 0u;
        tileArenaUsed_ = 0u;
    }
    packScratch_.release();
    // Free completed GX2 texture entries.
    for (auto& kv : cache_) {
        if (kv.second) {
            if (kv.second->imageData) {
                free(kv.second->imageData);
                kv.second->imageData = nullptr;
            }
            if (kv.second->mipmapData) {
                free(kv.second->mipmapData);
                kv.second->mipmapData = nullptr;
            }
            delete kv.second;
        }
    }
    cache_.clear();
}

// ─── TGA Loader (uncompressed true-colour, 24/32 bit) ────────────────────────
inline uint8_t* GX2TextureCache::loadTGAFromMemory(const uint8_t* data, size_t len,
                                                    uint32_t& outW, uint32_t& outH,
                                                    bool& outHasAlpha) {
    if (!data || len < 18u) return nullptr;

    const uint8_t  idLen   = data[0];
    const uint8_t  cmType  = data[1];
    const uint8_t  imgType = data[2];
    const uint16_t w       = static_cast<uint16_t>(data[12] | (data[13] << 8));
    const uint16_t h       = static_cast<uint16_t>(data[14] | (data[15] << 8));
    const uint8_t  bpp     = data[16];
    const uint8_t  desc    = data[17];

    if (cmType != 0 || imgType != 2 || (bpp != 24 && bpp != 32) || w == 0 || h == 0) {
        return nullptr;
    }

    const uint32_t srcBpp = bpp / 8u;
    const size_t dataOffset = 18u + idLen;
    const size_t srcSize = static_cast<size_t>(w) * h * srcBpp;
    if (dataOffset + srcSize > len) return nullptr;

    outW        = w;
    outH        = h;
    outHasAlpha = (bpp == 32);

    const bool topOrigin = (desc & 0x20u) != 0u;
    const uint32_t dstSize = static_cast<uint32_t>(w) * h * 4u;
    uint8_t* dst = static_cast<uint8_t*>(memalign(64u, dstSize));
    if (!dst) return nullptr;

    const uint8_t* sdata = data + dataOffset;
    for (uint16_t y = 0; y < h; ++y) {
        const uint16_t srcY = topOrigin ? y : static_cast<uint16_t>(h - 1 - y);
        const uint8_t* sp = sdata + static_cast<size_t>(srcY) * w * srcBpp;
        uint8_t* dp = dst + static_cast<size_t>(y) * w * 4u;
        if (srcBpp == 4u) {
            for (uint16_t x = 0; x < w; ++x, sp += 4, dp += 4) {
                dp[0] = sp[2]; dp[1] = sp[1]; dp[2] = sp[0]; dp[3] = sp[3];
            }
        } else {
            for (uint16_t x = 0; x < w; ++x, sp += 3, dp += 4) {
                dp[0] = sp[2]; dp[1] = sp[1]; dp[2] = sp[0]; dp[3] = 0xFFu;
            }
        }
    }
    return dst;
}

inline uint8_t* GX2TextureCache::loadTGA(const std::string& path,
                                          uint32_t& outW, uint32_t& outH,
                                          bool& outHasAlpha) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return nullptr;
    std::fseek(f, 0, SEEK_END);
    const long fsz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (fsz < 18) { std::fclose(f); return nullptr; }
    std::vector<uint8_t> buf(static_cast<size_t>(fsz));
    const bool ok = (std::fread(buf.data(), 1, buf.size(), f) == buf.size());
    std::fclose(f);
    return ok ? loadTGAFromMemory(buf.data(), buf.size(), outW, outH, outHasAlpha) : nullptr;
}

// ─── BMP Loader (24/32-bit uncompressed BITMAPINFOHEADER) ────────────────────
static inline uint16_t readLE16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
static inline uint32_t readLE32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
static inline int32_t readLE32s(const uint8_t* p) {
    return static_cast<int32_t>(readLE32(p));
}

inline uint8_t* GX2TextureCache::loadBMPFromMemory(const uint8_t* data, size_t len,
                                                    uint32_t& outW, uint32_t& outH,
                                                    bool& outHasAlpha) {
    if (!data || len < 54u || data[0] != 'B' || data[1] != 'M') return nullptr;

    const uint32_t dataOffset  = readLE32(data + 10);
    const int32_t  w32         = readLE32s(data + 18);
    const int32_t  h32         = readLE32s(data + 22);
    const uint16_t bpp         = readLE16(data + 28);
    const uint32_t compression = readLE32(data + 30);

    if (compression != 0 || (bpp != 24 && bpp != 32)) return nullptr;

    const bool bottomUp = (h32 > 0);
    const uint32_t w = static_cast<uint32_t>(w32 < 0 ? -w32 : w32);
    const uint32_t h = static_cast<uint32_t>(h32 < 0 ? -h32 : h32);
    if (w == 0 || h == 0) return nullptr;

    const uint32_t srcBpp    = bpp / 8u;
    const uint32_t rowStride = ((w * srcBpp + 3u) & ~3u);
    const size_t   srcSize   = static_cast<size_t>(rowStride) * h;
    if (static_cast<size_t>(dataOffset) + srcSize > len) return nullptr;

    outW = w;
    outH = h;

    const uint32_t dstSize = w * h * 4u;
    uint8_t* dst = static_cast<uint8_t*>(memalign(64u, dstSize));
    if (!dst) return nullptr;

    uint8_t minAlpha = 255u;
    const uint8_t* sdata = data + dataOffset;
    for (uint32_t y = 0; y < h; ++y) {
        const uint32_t srcY = bottomUp ? (h - 1 - y) : y;
        const uint8_t* sp = sdata + static_cast<size_t>(srcY) * rowStride;
        uint8_t* dp = dst + static_cast<size_t>(y) * w * 4u;
        if (srcBpp == 4u) {
            for (uint32_t x = 0; x < w; ++x, sp += 4, dp += 4) {
                dp[0] = sp[2]; dp[1] = sp[1]; dp[2] = sp[0];
                const uint8_t a = sp[3];
                dp[3] = a;
                minAlpha &= a;
            }
        } else {
            for (uint32_t x = 0; x < w; ++x, sp += 3, dp += 4) {
                dp[0] = sp[2]; dp[1] = sp[1]; dp[2] = sp[0]; dp[3] = 0xFFu;
            }
        }
    }
    outHasAlpha = (srcBpp == 4u) && (minAlpha < 255u);
    return dst;
}

inline uint8_t* GX2TextureCache::loadBMP(const std::string& path,
                                          uint32_t& outW, uint32_t& outH,
                                          bool& outHasAlpha) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return nullptr;
    std::fseek(f, 0, SEEK_END);
    const long fsz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (fsz < 54) { std::fclose(f); return nullptr; }
    std::vector<uint8_t> buf(static_cast<size_t>(fsz));
    const bool ok = (std::fread(buf.data(), 1, buf.size(), f) == buf.size());
    std::fclose(f);
    return ok ? loadBMPFromMemory(buf.data(), buf.size(), outW, outH, outHasAlpha) : nullptr;
}

// ─── GX2Texture construction ──────────────────────────────────────────────────
inline GX2TextureEntry* GX2TextureCache::buildAlphaTextureFromMemory(const uint8_t* data, size_t len,
                                                                      const char* label) {
    if (!data || len < 12u || std::memcmp(data, "OBR8", 4) != 0) return nullptr;
    auto be = [](const uint8_t* p){ return (uint32_t(p[0])<<24)|(uint32_t(p[1])<<16)|(uint32_t(p[2])<<8)|p[3]; };
    const uint32_t w = be(data + 4), h = be(data + 8);
    if (!w || !h || w > 8192 || h > 8192) return nullptr;
    const size_t payloadBytes = size_t(w) * h;
    if (12u + payloadBytes > len) return nullptr;

    auto* entry = new GX2TextureEntry();
    auto& tex = entry->texture; std::memset(&tex, 0, sizeof(tex));
    tex.surface.use = GX2_SURFACE_USE_TEXTURE; tex.surface.dim = GX2_SURFACE_DIM_TEXTURE_2D;
    tex.surface.width = w; tex.surface.height = h; tex.surface.depth = 1; tex.surface.mipLevels = 1;
    tex.surface.format = GX2_SURFACE_FORMAT_UNORM_R8; tex.surface.aa = GX2_AA_MODE1X;
    tex.surface.tileMode = GX2_TILE_MODE_LINEAR_ALIGNED;
    tex.viewNumMips = tex.viewNumSlices = 1;
    tex.compMap = GX2_COMP_MAP(GX2_SQ_SEL_1, GX2_SQ_SEL_1, GX2_SQ_SEL_1, GX2_SQ_SEL_R);
    GX2CalcSurfaceSizeAndAlignment(&tex.surface);
    auto* pixels = static_cast<uint8_t*>(memalign(std::max(64u, tex.surface.alignment), tex.surface.imageSize));
    if (!pixels) { delete entry; return nullptr; }
    const uint8_t* src = data + 12u;
    if (tex.surface.pitch == w) {
        std::memcpy(pixels, src, payloadBytes);
        if (tex.surface.imageSize > payloadBytes) {
            std::memset(pixels + payloadBytes, 0, tex.surface.imageSize - payloadBytes);
        }
    } else {
        const size_t dstRow = tex.surface.pitch;
        for (uint32_t y = 0; y < h; ++y) {
            uint8_t* dp = pixels + size_t(y) * dstRow;
            std::memcpy(dp, src + size_t(y) * w, w);
            if (dstRow > w) std::memset(dp + w, 0, dstRow - w);
        }
        const size_t used = size_t(h) * dstRow;
        if (tex.surface.imageSize > used) {
            std::memset(pixels + used, 0, tex.surface.imageSize - used);
        }
    }
    tex.surface.image = pixels; GX2InitTextureRegs(&tex);
    DCFlushRange(pixels, tex.surface.imageSize);
    GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE, pixels, tex.surface.imageSize);
    entry->imageData = pixels; entry->hasAlpha = entry->valid = true;
    if (hardwareTilingAllowed_) {
        ++preloadFontCount_;
        preloadFontBytes_ += tex.surface.imageSize;
    } else {
        WHBLogPrintf("[Font] R8 %ux%u bytes=%u %s", w, h, tex.surface.imageSize, label ? label : "");
    }
    return entry;
}

inline GX2TextureEntry* GX2TextureCache::buildAlphaTexture(const std::string& path) {
    FILE* in = std::fopen(path.c_str(), "rb");
    if (!in) return nullptr;
    std::fseek(in, 0, SEEK_END);
    const long fsz = std::ftell(in);
    std::fseek(in, 0, SEEK_SET);
    if (fsz < 12) { std::fclose(in); return nullptr; }
    std::vector<uint8_t> buf(static_cast<size_t>(fsz));
    const bool ok = (std::fread(buf.data(), 1, buf.size(), in) == buf.size());
    std::fclose(in);
    return ok ? buildAlphaTextureFromMemory(buf.data(), buf.size(), path.c_str()) : nullptr;
}

inline GX2TextureEntry* GX2TextureCache::buildGX2Texture(const std::string& resolvedPath,
                                                          const std::string& cacheKey) {
    if (resolvedPath.empty()) {
        WHBLogPrintf("GX2TextureCache: unresolved '%s'", cacheKey.c_str());
        return nullptr;
    }

    if (resolvedPath.ends_with(".gxt")) return buildNativeTexture(resolvedPath);
    if (resolvedPath.ends_with(".r8")) return buildAlphaTexture(resolvedPath);
    uint32_t w = 0, h = 0;
    bool     hasAlpha = false;
    uint8_t* pixels   = nullptr;

    // Detect format by extension
    const bool isTGA = resolvedPath.size() > 4 &&
                       resolvedPath.substr(resolvedPath.size()-4) == ".tga";
    if (isTGA) {
        pixels = loadTGA(resolvedPath, w, h, hasAlpha);
    } else {
        pixels = loadBMP(resolvedPath, w, h, hasAlpha);
    }

    if (!pixels) {
        WHBLogPrintf("GX2TextureCache: load failed '%s'", resolvedPath.c_str());
        return nullptr;
    }

    auto* entry = createFromRGBA8(pixels, w, h, hasAlpha);
    if (!entry) {
        WHBLogPrintf("GX2TextureCache: texture create failed '%s'", cacheKey.c_str());
        return nullptr;
    }
    WHBLogPrintf("GX2TextureCache: loaded %ux%u '%s'", w, h, cacheKey.c_str());
    return entry;
}

// Imported Godot block payloads are already compressed and mipmapped. Copy
// blocks unchanged; never decode/resample/re-encode them on the console.
inline GX2TextureEntry* GX2TextureCache::buildNativeTextureFromMemory(const uint8_t* data, size_t len,
                                                                       const char* label) {
    if (tiledTransferFailed_ || !data || len < 32u || std::memcmp(data, "GXT1", 4) != 0) return nullptr;
    auto be = [&](int off) {
        return (uint32_t(data[off]) << 24) | (uint32_t(data[off + 1]) << 16) |
               (uint32_t(data[off + 2]) << 8) | data[off + 3];
    };
    const uint32_t fmt = be(8), w = be(12), h = be(16), mips = be(20), bytes = be(24);
    if (be(4) != 1 || fmt > 3 || !w || !h || w > 8192 || h > 8192 || !mips || mips > 14 || bytes > 128u * 1024u * 1024u) {
        return nullptr;
    }
    const uint32_t blockBytes = fmt == 1 ? 8u : fmt ? 16u : 4u;
    uint64_t expected = 0;
    for (uint32_t l = 0; l < mips; ++l) {
        const uint32_t mw = std::max(1u, w >> l), mh = std::max(1u, h >> l);
        expected += uint64_t(fmt ? (mw + 3) / 4 : mw) * (fmt ? (mh + 3) / 4 : mh) * blockBytes;
    }
    if (expected != bytes || 32u + expected > len) return nullptr;

    // Linear BC is legal staging for surface copies, not a sampled resource on
    // R600/Latte. A single mip does not make linear BC safe. Preserve the full
    // source mip chain for both preload and deferred compressed materials.
    const bool tiled = nativeTextureNeedsTiling(fmt != 0u, hardwareTilingAllowed_);
    const uint32_t levels = tiled ? mips : 1u;
    auto* entry = new GX2TextureEntry();
    entry->debugName=label ? label : "native";
    auto& tex = entry->texture;
    std::memset(&tex, 0, sizeof(tex));
    auto& surface = tex.surface;
    surface.dim = GX2_SURFACE_DIM_TEXTURE_2D;
    surface.width = w;
    surface.height = h;
    surface.depth = 1;
    surface.mipLevels = levels;
    surface.use = GX2_SURFACE_USE_TEXTURE;
    surface.aa = GX2_AA_MODE1X;
    surface.format = fmt == 1 ? GX2_SURFACE_FORMAT_UNORM_BC1
                   : fmt == 2 ? GX2_SURFACE_FORMAT_UNORM_BC2
                   : fmt == 3 ? GX2_SURFACE_FORMAT_UNORM_BC3
                              : GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
    surface.tileMode = tiled ? GX2_TILE_MODE_DEFAULT : GX2_TILE_MODE_LINEAR_ALIGNED;
    GX2CalcSurfaceSizeAndAlignment(&surface);
    const size_t imgAlloc = (static_cast<size_t>(surface.imageSize) + 31u) & ~size_t(31u);
    const size_t mipAlloc = (static_cast<size_t>(surface.mipmapSize) + 31u) & ~size_t(31u);
    surface.image = memalign(std::max(64u, surface.alignment), imgAlloc);
    surface.mipmaps = surface.mipmapSize ? memalign(std::max(64u, surface.alignment), mipAlloc) : nullptr;
    if (!surface.image || (surface.mipmapSize && !surface.mipmaps)) {
        free(surface.image);
        free(surface.mipmaps);
        delete entry;
        return nullptr;
    }
    if (tiled) {
        // Discard stale CPU cache lines on freshly allocated GPU destination memory
        // without writing heap garbage back to DDR3.
        DCInvalidateRange(surface.image, imgAlloc);
        if (surface.mipmaps && mipAlloc) {
            DCInvalidateRange(surface.mipmaps, mipAlloc);
        }
    }

    size_t cursor = 32u;
    bool okay = true;
    for (uint32_t l = 0; l < levels; ++l) {
        // Zero-initialize linear descriptor so tiled swizzle / mipmapSize / mipLevelOffset
        // from `surface` are NEVER leaked into GX2CopySurface on real Wii U hardware.
        GX2Surface linear{};
        linear.dim = surface.dim;
        linear.width = std::max(1u, w >> l);
        linear.height = std::max(1u, h >> l);
        linear.depth = 1;
        linear.mipLevels = 1;
        linear.format = surface.format;
        linear.aa = surface.aa;
        linear.use = surface.use;
        linear.tileMode = GX2_TILE_MODE_LINEAR_ALIGNED;
        GX2CalcSurfaceSizeAndAlignment(&linear);
        const uint32_t offset = (l == 0 || l == 1) ? 0u : surface.mipLevelOffset[l - 1];
        const uint32_t available = (l == 0) ? surface.imageSize : (surface.mipmapSize - offset);
        auto* staging = tiled
            ? allocTileStaging(linear.alignment, linear.imageSize)
            : (l == 0 ? static_cast<uint8_t*>(surface.image) : static_cast<uint8_t*>(surface.mipmaps) + offset);
        if (!staging) { okay = false; break; }
        const uint32_t rows = fmt ? (linear.height + 3) / 4 : linear.height;
        const uint32_t srcRow = (fmt ? (linear.width + 3) / 4 : linear.width) * blockBytes;
        const uint32_t dstRow = (tiled ? linear.pitch : GX2GetSurfaceMipPitch(&surface, l)) * blockBytes;
        const uint32_t flushBytes = tiled ? linear.imageSize : available;
        if (dstRow < srcRow || uint64_t(rows) * dstRow > flushBytes) {
            WHBLogPrintf("[Texture native] invalid pitch width=%u pitch=%u row=%u size=%u",
                         linear.width, linear.pitch, dstRow, linear.imageSize);
            okay = false;
            break;
        }
        const size_t mipBytes = size_t(rows) * srcRow;
        if (dstRow == srcRow) {
            std::memcpy(staging, data + cursor, mipBytes);
            if (!tiled && flushBytes > mipBytes) std::memset(staging + mipBytes, 0, flushBytes - mipBytes);
        } else {
            for (uint32_t y = 0; y < rows; ++y) {
                uint8_t* dp = staging + size_t(y) * dstRow;
                std::memcpy(dp, data + cursor + size_t(y) * srcRow, srcRow);
                if (!tiled) std::memset(dp + srcRow, 0, dstRow - srcRow);
            }
            if (!tiled) {
                const size_t used = size_t(rows) * dstRow;
                if (flushBytes > used) std::memset(staging + used, 0, flushBytes - used);
            }
        }
        cursor += mipBytes;
        if (tiled) {
            linear.image = staging;
            pendingTileCopies_.push_back({linear, &surface, l});
        } else {
            DCFlushRange(staging, flushBytes);
            GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE, staging, flushBytes);
        }
    }
    if (!okay) {
        if (tiled) {
            pendingTileCopies_.erase(
                std::remove_if(pendingTileCopies_.begin(), pendingTileCopies_.end(),
                               [&](const PendingTileCopy& c) { return c.dst == &surface; }),
                pendingTileCopies_.end());
            flushHardwareTiling();
        }
        free(surface.image);
        free(surface.mipmaps);
        delete entry;
        return nullptr;
    }
    tex.viewFirstMip = 0;
    tex.viewNumMips = levels;
    tex.viewFirstSlice = 0;
    tex.viewNumSlices = 1;
    tex.compMap = GX2_COMP_MAP(GX2_SQ_SEL_R, GX2_SQ_SEL_G, GX2_SQ_SEL_B, GX2_SQ_SEL_A);
    GX2InitTextureRegs(&tex);
    entry->imageData = surface.image;
    entry->mipmapData = surface.mipmaps;
    entry->hasAlpha = be(28) != 0;
    entry->valid = !tiled;
    if (tiled) {
        pendingTiledEntries_.push_back(entry);
        ++preloadNativeCount_;
        preloadNativeBytes_ += uint64_t(surface.imageSize) + surface.mipmapSize;
    } else {
        WHBLogPrintf("[Texture native] %ux%u BC=%u mips=%u bytes=%u %s",
                     w, h, fmt, levels, surface.imageSize + surface.mipmapSize, label ? label : "");
    }
    return entry;
}

inline GX2TextureEntry* GX2TextureCache::buildNativeTexture(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return nullptr;
    std::fseek(f, 0, SEEK_END);
    const long fsz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (fsz < 32) { std::fclose(f); return nullptr; }
    std::vector<uint8_t> buf(static_cast<size_t>(fsz));
    const bool ok = (std::fread(buf.data(), 1, buf.size(), f) == buf.size());
    std::fclose(f);
    return ok ? buildNativeTextureFromMemory(buf.data(), buf.size(), path.c_str()) : nullptr;
}

// ─── createFromRGBA8 ──────────────────────────────────────────────────────────
inline GX2TextureEntry* GX2TextureCache::createFromRGBA8(uint8_t* pixels,
                                                          uint32_t w, uint32_t h,
                                                          bool hasAlpha) {
    if (!pixels || w == 0 || h == 0) return nullptr;

    auto* entry = new GX2TextureEntry();
    entry->hasAlpha  = hasAlpha;

    GX2Texture& tex = entry->texture;
    std::memset(&tex, 0, sizeof(tex));

    // When outside active render passes (preload), hardware-tile textures into
    // GX2_TILE_MODE_DEFAULT + generate full mipmaps for power-of-two textures so
    // the Latte GPU texture cache gets 2D spatial locality and zero mip-thrashing.
    const bool isPot = (w & (w - 1u)) == 0u && (h & (h - 1u)) == 0u;
    const bool useHwTiling = hardwareTilingAllowed_ && w >= 16u && h >= 16u;
    uint32_t mipLevels = 1u;
    if (useHwTiling && isPot) {
        uint32_t mw = w, mh = h;
        while ((mw > 1u || mh > 1u) && mipLevels < 12u) {
            mw = std::max(1u, mw >> 1u);
            mh = std::max(1u, mh >> 1u);
            ++mipLevels;
        }
    }

    tex.surface.use        = GX2_SURFACE_USE_TEXTURE;
    tex.surface.dim        = GX2_SURFACE_DIM_TEXTURE_2D;
    tex.surface.width      = w;
    tex.surface.height     = h;
    tex.surface.depth      = 1;
    tex.surface.mipLevels  = mipLevels;
    tex.surface.format     = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
    tex.surface.aa         = GX2_AA_MODE1X;
    tex.surface.tileMode   = useHwTiling ? GX2_TILE_MODE_DEFAULT : GX2_TILE_MODE_LINEAR_ALIGNED;
    tex.viewFirstMip       = 0;
    tex.viewNumMips        = mipLevels;
    tex.viewFirstSlice     = 0;
    tex.viewNumSlices      = 1;
    tex.compMap = GX2_COMP_MAP(GX2_SQ_SEL_R, GX2_SQ_SEL_G,
                               GX2_SQ_SEL_B, GX2_SQ_SEL_A);

    GX2CalcSurfaceSizeAndAlignment(&tex.surface);

    const size_t imgAlloc = (static_cast<size_t>(tex.surface.imageSize) + 31u) & ~size_t(31u);
    const size_t mipAlloc = (static_cast<size_t>(tex.surface.mipmapSize) + 31u) & ~size_t(31u);
    const uint32_t alignment = std::max<uint32_t>(tex.surface.alignment, 64u);
    uint8_t* surfacePixels = static_cast<uint8_t*>(
        memalign(alignment, imgAlloc));
    if (!surfacePixels) {
        free(pixels);
        delete entry;
        return nullptr;
    }
    uint8_t* mipPixels = nullptr;
    if (tex.surface.mipmapSize > 0u) {
        mipPixels = static_cast<uint8_t*>(memalign(alignment, mipAlloc));
        if (!mipPixels) {
            free(surfacePixels);
            free(pixels);
            delete entry;
            return nullptr;
        }
        if (!useHwTiling) {
            std::memset(mipPixels, 0, tex.surface.mipmapSize);
        }
    }
    if (useHwTiling) {
        DCInvalidateRange(surfacePixels, imgAlloc);
        if (mipPixels && mipAlloc) {
            DCInvalidateRange(mipPixels, mipAlloc);
        }
    }

    tex.surface.image = surfacePixels;
    tex.surface.mipmaps = mipPixels;

    if (!useHwTiling) {
        const uint32_t srcRowBytes = w * 4u;
        const uint32_t dstRowBytes = tex.surface.pitch * 4u;
        if (dstRowBytes == srcRowBytes) {
            std::memcpy(surfacePixels, pixels, static_cast<size_t>(srcRowBytes) * h);
        } else {
            for (uint32_t y = 0; y < h; ++y) {
                std::memcpy(surfacePixels + y * dstRowBytes,
                            pixels + y * srcRowBytes,
                            srcRowBytes);
            }
        }
        free(pixels);
        GX2InitTextureRegs(&tex);
        DCFlushRange(surfacePixels, tex.surface.imageSize);
        GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE, surfacePixels, tex.surface.imageSize);
    } else {
        // Upload each mip level via a linear staging surface + GPU GX2CopySurface.
        std::vector<uint8_t> curBuf;
        const uint8_t* curPtr = pixels;
        uint32_t curW = w, curH = h;
        for (uint32_t lvl = 0; lvl < mipLevels; ++lvl) {
            GX2Surface linear{};
            linear.use       = GX2_SURFACE_USE_TEXTURE;
            linear.dim       = GX2_SURFACE_DIM_TEXTURE_2D;
            linear.width     = curW;
            linear.height    = curH;
            linear.depth     = 1;
            linear.mipLevels = 1;
            linear.format    = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
            linear.aa        = GX2_AA_MODE1X;
            linear.tileMode  = GX2_TILE_MODE_LINEAR_ALIGNED;
            GX2CalcSurfaceSizeAndAlignment(&linear);
            uint8_t* staging = allocTileStaging(linear.alignment, linear.imageSize);
            if (staging) {
                const uint32_t srcRow = curW * 4u;
                const uint32_t dstRow = linear.pitch * 4u;
                if (srcRow == dstRow) {
                    std::memcpy(staging, curPtr, static_cast<size_t>(srcRow) * curH);
                } else {
                    for (uint32_t y = 0; y < curH; ++y) {
                        std::memcpy(staging + y * dstRow, curPtr + y * srcRow, srcRow);
                    }
                }
                linear.image = staging;
                pendingTileCopies_.push_back({linear, &tex.surface, lvl});
            }
            if (lvl + 1u < mipLevels) {
                const uint32_t nextW = std::max(1u, curW >> 1u);
                const uint32_t nextH = std::max(1u, curH >> 1u);
                std::vector<uint8_t> nextBuf(static_cast<size_t>(nextW) * nextH * 4u);
                for (uint32_t ny = 0; ny < nextH; ++ny) {
                    const uint32_t sy0 = std::min(curH - 1u, ny * 2u);
                    const uint32_t sy1 = std::min(curH - 1u, sy0 + 1u);
                    const uint8_t* r0 = curPtr + static_cast<size_t>(sy0) * curW * 4u;
                    const uint8_t* r1 = curPtr + static_cast<size_t>(sy1) * curW * 4u;
                    uint8_t* dp = nextBuf.data() + static_cast<size_t>(ny) * nextW * 4u;
                    for (uint32_t nx = 0; nx < nextW; ++nx) {
                        const uint32_t sx0 = std::min(curW - 1u, nx * 2u) * 4u;
                        const uint32_t sx1 = std::min(curW - 1u, nx * 2u + 1u) * 4u;
                        for (uint32_t c = 0; c < 4u; ++c) {
                            const uint32_t sum = uint32_t(r0[sx0 + c]) + uint32_t(r0[sx1 + c])
                                               + uint32_t(r1[sx0 + c]) + uint32_t(r1[sx1 + c]) + 2u;
                            dp[nx * 4u + c] = static_cast<uint8_t>(sum >> 2u);
                        }
                    }
                }
                curBuf = std::move(nextBuf);
                curPtr = curBuf.data();
                curW = nextW;
                curH = nextH;
            }
        }
        free(pixels);
        GX2InitTextureRegs(&tex);
        pendingTiledEntries_.push_back(entry);
    }

    entry->imageData  = surfacePixels;
    entry->mipmapData = mipPixels;
    entry->valid = true;
    return entry;
}

// ─── Stream thread ────────────────────────────────────────────────────────────
// Runs on Core 2.  Only does disk I/O + DCFlushRange.
// GX2 API calls (GX2CalcSurfaceSizeAndAlignment, GX2Invalidate) happen on the
// main thread inside updateStreaming() to respect single-threaded GX2 rules.

inline int32_t GX2TextureCache::streamThreadEntry(int32_t /*argc*/, const char** argv) {
    // OSCreateThread passes our GX2TextureCache* as the argv value (not as argv[0]).
    // We cast back to recover the original this pointer.
    GX2TextureCache* self = reinterpret_cast<GX2TextureCache*>(argv);
    self->streamLoop();
    return 0;
}

inline void GX2TextureCache::streamLoop() {
    while (streamRunning_) {
        // Dequeue one pending slot under the lock.
        AsyncSlot* slot = nullptr;
        OSLockMutex(&queueMutex_);
        if (!pendingQueue_.empty()) {
            slot = pendingQueue_.front();
            pendingQueue_.pop_front();
        }
        OSUnlockMutex(&queueMutex_);

        if (!slot) {
            // Nothing to do — yield for 1 ms to avoid spinning Core 2.
            OSSleepTicks(OSMillisecondsToTicks(1));
            continue;
        }

        // ── Disk I/O (no lock needed — we own the slot exclusively) ─────────
        if (!slot->resolvedPath.empty()) {
            const bool isTGA = slot->resolvedPath.size() > 4 &&
                               slot->resolvedPath.substr(slot->resolvedPath.size()-4) == ".tga";
            if (isTGA) {
                slot->pixels = loadTGA(slot->resolvedPath,
                                       slot->w, slot->h, slot->hasAlpha);
            } else {
                slot->pixels = loadBMP(slot->resolvedPath,
                                       slot->w, slot->h, slot->hasAlpha);
            }
        }

        if (!slot->pixels) {
            slot->failed = true;
        } else {
            // Flush Core-2 dcache so the main thread and GPU see the pixels.
            DCFlushRange(slot->pixels, slot->w * slot->h * 4u);
        }

        // ── Hand off to main thread ──────────────────────────────────────────
        OSLockMutex(&queueMutex_);
        readyQueue_.push_back(slot);
        OSUnlockMutex(&queueMutex_);
    }
}
