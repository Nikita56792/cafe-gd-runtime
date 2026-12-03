#pragma once
// ─── Portable RIFF WAV + Microsoft 4-bit IMA-ADPCM (0x0011) Decoder ──────────
// Endian-safe (PowerPC Wii U big-endian & x86/ARM little-endian host).
// Supports:
//   - PCM (wFormatTag = 0x0001): 8-bit unsigned / 16-bit signed LE, mono/stereo
//   - IMA-ADPCM (wFormatTag = 0x0011): 4-bit, mono/stereo, exact `fact` length
//     and sample-accurate O(1) block seeking for double-buffered streaming.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace openbr_wav {

static constexpr uint16_t kWavFormatPCM      = 0x0001u;
static constexpr uint16_t kWavFormatImaAdpcm = 0x0011u;

struct WavInfo {
    uint16_t audioFormat     = 0;
    uint16_t channels        = 0;
    uint32_t sampleRate      = 0;
    uint16_t bitsPerSample   = 0;
    uint16_t blockAlign      = 0;
    uint16_t samplesPerBlock = 0; // PCM: 1; IMA-ADPCM: samples per channel per block
    uint32_t dataOffset      = 0;
    uint32_t dataSize        = 0;
    uint32_t totalSamples    = 0; // per channel
};

inline uint16_t readLE16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0])
         | static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t readLE32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0])
         | (static_cast<uint32_t>(p[1]) << 8)
         | (static_cast<uint32_t>(p[2]) << 16)
         | (static_cast<uint32_t>(p[3]) << 24);
}

inline bool parseWavHeader(FILE* fp, WavInfo& out) {
    out = {};
    if (!fp) return false;
    std::fseek(fp, 0, SEEK_SET);

    uint8_t riff[12];
    if (std::fread(riff, 1, 12, fp) != 12) return false;
    if (std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(riff + 8, "WAVE", 4) != 0) return false;

    bool haveFmt = false;
    bool haveData = false;
    uint32_t factSamples = 0;

    while (true) {
        uint8_t chunkHdr[8];
        if (std::fread(chunkHdr, 1, 8, fp) != 8) break;
        const uint32_t chunkSize = readLE32(chunkHdr + 4);
        const long chunkDataStart = std::ftell(fp);
        if (chunkDataStart < 0) break;
        const long nextChunk = chunkDataStart + static_cast<long>(chunkSize) + static_cast<long>(chunkSize & 1u);

        if (std::memcmp(chunkHdr, "fmt ", 4) == 0) {
            if (chunkSize < 16) return false;
            uint8_t fmt[20] = {};
            const size_t toRead = std::min<size_t>(sizeof(fmt), chunkSize);
            if (std::fread(fmt, 1, toRead, fp) != toRead) return false;
            out.audioFormat   = readLE16(fmt);
            out.channels      = readLE16(fmt + 2);
            out.sampleRate    = readLE32(fmt + 4);
            out.blockAlign    = readLE16(fmt + 12);
            out.bitsPerSample = readLE16(fmt + 14);
            if (toRead >= 20) {
                const uint16_t cbSize = readLE16(fmt + 16);
                if (cbSize >= 2) {
                    out.samplesPerBlock = readLE16(fmt + 18);
                }
            }
            haveFmt = true;
        } else if (std::memcmp(chunkHdr, "fact", 4) == 0) {
            if (chunkSize >= 4) {
                uint8_t factBuf[4];
                if (std::fread(factBuf, 1, 4, fp) == 4) {
                    factSamples = readLE32(factBuf);
                }
            }
        } else if (std::memcmp(chunkHdr, "data", 4) == 0) {
            out.dataOffset = static_cast<uint32_t>(chunkDataStart);
            out.dataSize   = chunkSize;
            haveData       = true;
        }

        if (std::fseek(fp, nextChunk, SEEK_SET) != 0) break;
    }

    if (!haveFmt || !haveData || out.dataOffset == 0 || out.dataSize == 0) return false;
    if (out.channels == 0 || out.channels > 2 || out.sampleRate == 0) return false;

    if (out.audioFormat == kWavFormatPCM) {
        if (out.bitsPerSample != 8 && out.bitsPerSample != 16) return false;
        const uint16_t expectedBlockAlign = static_cast<uint16_t>(out.channels * (out.bitsPerSample / 8u));
        if (out.blockAlign != expectedBlockAlign) return false;
        out.samplesPerBlock = 1;
        out.totalSamples = out.dataSize / out.blockAlign;
        return out.totalSamples > 0;
    }

    if (out.audioFormat == kWavFormatImaAdpcm) {
        if (out.bitsPerSample != 4) return false;
        const uint32_t hdrBytes = 4u * out.channels;
        if (out.blockAlign < hdrBytes) return false;
        const uint32_t payloadBytes = out.blockAlign - hdrBytes;
        // Microsoft IMA-ADPCM packs 4-byte (8-nibble) groups per channel.
        if (payloadBytes % hdrBytes != 0) return false;
        const uint32_t derivedSamplesPerBlock = 1u + (payloadBytes * 2u) / out.channels;
        if (out.samplesPerBlock == 0 || out.samplesPerBlock > derivedSamplesPerBlock) {
            out.samplesPerBlock = static_cast<uint16_t>(derivedSamplesPerBlock);
        }
        const uint32_t fullBlocks = out.dataSize / out.blockAlign;
        const uint32_t remBytes   = out.dataSize % out.blockAlign;
        uint32_t maxSamples = fullBlocks * out.samplesPerBlock;
        if (remBytes >= hdrBytes) {
            const uint32_t remPayload = remBytes - hdrBytes;
            const uint32_t remGroups  = remPayload / hdrBytes;
            const uint32_t remExtra   = (out.channels == 1) ? (remPayload * 2u) : (remGroups * 8u);
            maxSamples += std::min<uint32_t>(out.samplesPerBlock, 1u + remExtra);
        }
        out.totalSamples = (factSamples > 0) ? std::min(factSamples, maxSamples) : maxSamples;
        return out.totalSamples > 0;
    }

    return false;
}

inline int16_t decodeImaNibble(uint8_t nibble, int32_t& predictor, int& stepIndex) {
    static constexpr int8_t kIndexTable[16] = {
        -1, -1, -1, -1, 2, 4, 6, 8,
        -1, -1, -1, -1, 2, 4, 6, 8
    };
    static constexpr int16_t kStepTable[89] = {
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17,
        19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
        50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
        130, 143, 157, 173, 190, 209, 230, 253, 279, 307,
        337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
        876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
        2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358,
        5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
        15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
    };

    const int step = kStepTable[stepIndex];
    int diff = step >> 3;
    if (nibble & 1u) diff += step >> 2;
    if (nibble & 2u) diff += step >> 1;
    if (nibble & 4u) diff += step;
    if (nibble & 8u) predictor -= diff;
    else             predictor += diff;
    if (predictor > 32767)       predictor = 32767;
    else if (predictor < -32768) predictor = -32768;

    stepIndex += kIndexTable[nibble & 0x0Fu];
    if (stepIndex < 0)       stepIndex = 0;
    else if (stepIndex > 88) stepIndex = 88;
    return static_cast<int16_t>(predictor);
}

// Decodes one Microsoft IMA-ADPCM block (mono or stereo) into deinterleaved L/R arrays.
// Returns the number of decoded frames (<= maxSamples).
inline uint32_t decodeImaBlock(const uint8_t* blk, uint32_t blkBytes,
                               uint16_t channels, uint32_t maxSamples,
                               int16_t* outL, int16_t* outR) {
    const uint32_t hdrBytes = 4u * channels;
    if (blkBytes < hdrBytes || maxSamples == 0) return 0;

    if (channels == 1) {
        int32_t pred = static_cast<int16_t>(readLE16(blk));
        int idx = std::clamp<int>(static_cast<int>(blk[2]), 0, 88);
        uint32_t outPos = 0;
        outL[outPos++] = static_cast<int16_t>(pred);
        for (uint32_t p = 4u; p < blkBytes && outPos < maxSamples; ++p) {
            const uint8_t b = blk[p];
            outL[outPos++] = decodeImaNibble(b & 0x0Fu, pred, idx);
            if (outPos < maxSamples) {
                outL[outPos++] = decodeImaNibble((b >> 4) & 0x0Fu, pred, idx);
            }
        }
        return outPos;
    }

    // Stereo: 4-byte L header, 4-byte R header, then alternating 4-byte (8-nibble) L & R chunks.
    int32_t predL = static_cast<int16_t>(readLE16(blk));
    int idxL      = std::clamp<int>(static_cast<int>(blk[2]), 0, 88);
    int32_t predR = static_cast<int16_t>(readLE16(blk + 4));
    int idxR      = std::clamp<int>(static_cast<int>(blk[6]), 0, 88);

    uint32_t outPos = 0;
    outL[outPos] = static_cast<int16_t>(predL);
    outR[outPos] = static_cast<int16_t>(predR);
    ++outPos;

    for (uint32_t p = 8u; p + 8u <= blkBytes && outPos < maxSamples; p += 8u) {
        uint32_t lPos = outPos;
        for (uint32_t k = 0; k < 4u && lPos < maxSamples; ++k) {
            const uint8_t b = blk[p + k];
            outL[lPos++] = decodeImaNibble(b & 0x0Fu, predL, idxL);
            if (lPos < maxSamples) {
                outL[lPos++] = decodeImaNibble((b >> 4) & 0x0Fu, predL, idxL);
            }
        }
        uint32_t rPos = outPos;
        for (uint32_t k = 0; k < 4u && rPos < maxSamples; ++k) {
            const uint8_t b = blk[p + 4u + k];
            outR[rPos++] = decodeImaNibble(b & 0x0Fu, predR, idxR);
            if (rPos < maxSamples) {
                outR[rPos++] = decodeImaNibble((b >> 4) & 0x0Fu, predR, idxR);
            }
        }
        outPos = std::min(lPos, rPos);
    }
    return outPos;
}

// Small cached block state for zero-redundant-decode IMA-ADPCM streaming.
struct WavDecodeCache {
    uint32_t cachedBlockIdx = 0xFFFFFFFFu;
    uint32_t cachedFrames   = 0;
    uint64_t filePos        = 0xFFFFFFFFFFFFFFFFull;
    std::vector<int16_t> blockL;
    std::vector<int16_t> blockR;

    void reset() {
        cachedBlockIdx = 0xFFFFFFFFu;
        cachedFrames   = 0;
        filePos        = 0xFFFFFFFFFFFFFFFFull;
    }
};

// Reads & decodes `frames` samples starting at `startFrame` into deinterleaved `dstL`/`dstR`.
// Works identically for PCM8, PCM16, and 4-bit IMA-ADPCM (mono & stereo).
// `cache` may be nullptr for one-shot full loads, or persistent across streaming refills.
inline void decodeWavFramesAt(FILE* fp, const WavInfo& info, uint32_t startFrame, uint32_t frames,
                              int16_t* dstL, int16_t* dstR,
                              uint8_t* scratch, size_t scratchBytes,
                              WavDecodeCache* cache = nullptr) {
    if (!fp || frames == 0 || !dstL) return;
    if (info.channels == 1) dstR = dstL;

    auto zeroTail = [&](uint32_t written) {
        if (written < frames) {
            const uint32_t rem = frames - written;
            std::memset(dstL + written, 0, rem * sizeof(int16_t));
            if (info.channels == 2 && dstR != dstL) {
                std::memset(dstR + written, 0, rem * sizeof(int16_t));
            }
        }
    };

    if (info.audioFormat == kWavFormatPCM) {
        const uint64_t targetOff = static_cast<uint64_t>(info.dataOffset)
                                 + static_cast<uint64_t>(startFrame) * info.blockAlign;
        if (!cache || cache->filePos != targetOff) {
            std::fseek(fp, static_cast<long>(targetOff), SEEK_SET);
            if (cache) cache->filePos = targetOff;
        }
        const uint32_t maxChunkFrames = std::max<uint32_t>(1u, static_cast<uint32_t>(scratchBytes / info.blockAlign));
        uint32_t decoded = 0;
        while (decoded < frames) {
            const uint32_t batch = std::min(maxChunkFrames, frames - decoded);
            const uint32_t bytes = batch * info.blockAlign;
            const size_t got = std::fread(scratch, 1, bytes, fp);
            if (cache) cache->filePos += got;
            const uint32_t gotFrames = static_cast<uint32_t>(got / info.blockAlign);
            const uint8_t* raw = scratch;
            if (info.bitsPerSample == 16) {
                if (info.channels == 1) {
                    for (uint32_t i = 0; i < gotFrames; ++i) {
                        dstL[decoded + i] = static_cast<int16_t>(readLE16(raw + i * 2u));
                    }
                } else {
                    for (uint32_t i = 0; i < gotFrames; ++i) {
                        const uint32_t off = i * 4u;
                        dstL[decoded + i] = static_cast<int16_t>(readLE16(raw + off));
                        dstR[decoded + i] = static_cast<int16_t>(readLE16(raw + off + 2u));
                    }
                }
            } else {
                if (info.channels == 1) {
                    for (uint32_t i = 0; i < gotFrames; ++i) {
                        dstL[decoded + i] = static_cast<int16_t>((static_cast<int>(raw[i]) - 128) * 256);
                    }
                } else {
                    for (uint32_t i = 0; i < gotFrames; ++i) {
                        dstL[decoded + i] = static_cast<int16_t>((static_cast<int>(raw[i * 2u]) - 128) * 256);
                        dstR[decoded + i] = static_cast<int16_t>((static_cast<int>(raw[i * 2u + 1u]) - 128) * 256);
                    }
                }
            }
            decoded += gotFrames;
            if (gotFrames < batch) {
                zeroTail(decoded);
                break;
            }
        }
        return;
    }

    if (info.audioFormat == kWavFormatImaAdpcm) {
        WavDecodeCache localCache;
        WavDecodeCache& c = cache ? *cache : localCache;
        const uint32_t spb = info.samplesPerBlock;
        if (spb == 0 || info.blockAlign == 0) {
            zeroTail(0);
            return;
        }
        if (c.blockL.size() < spb) c.blockL.resize(spb);
        if (info.channels == 2 && c.blockR.size() < spb) c.blockR.resize(spb);

        std::vector<uint8_t> fallbackBlk;
        uint8_t* blkBuf = scratch;
        if (scratchBytes < info.blockAlign) {
            fallbackBlk.resize(info.blockAlign);
            blkBuf = fallbackBlk.data();
        }

        uint32_t written = 0;
        while (written < frames) {
            const uint32_t curFrame = startFrame + written;
            if (curFrame >= info.totalSamples) {
                zeroTail(written);
                return;
            }
            const uint32_t blkIdx = curFrame / spb;
            const uint32_t blkOff = curFrame % spb;

            if (c.cachedBlockIdx != blkIdx) {
                const uint64_t relByte = static_cast<uint64_t>(blkIdx) * info.blockAlign;
                if (relByte >= info.dataSize) {
                    zeroTail(written);
                    return;
                }
                const uint32_t toRead = static_cast<uint32_t>(
                    std::min<uint64_t>(info.blockAlign, info.dataSize - relByte));
                const uint64_t targetOff = static_cast<uint64_t>(info.dataOffset) + relByte;
                if (c.filePos != targetOff) {
                    std::fseek(fp, static_cast<long>(targetOff), SEEK_SET);
                    c.filePos = targetOff;
                }
                const size_t got = std::fread(blkBuf, 1, toRead, fp);
                c.filePos += got;
                c.cachedFrames = decodeImaBlock(
                    blkBuf, static_cast<uint32_t>(got), info.channels, spb,
                    c.blockL.data(), (info.channels == 2) ? c.blockR.data() : c.blockL.data());
                c.cachedBlockIdx = blkIdx;
            }

            if (blkOff >= c.cachedFrames) {
                zeroTail(written);
                return;
            }

            const uint32_t availInBlk = c.cachedFrames - blkOff;
            const uint32_t availInFile = info.totalSamples - curFrame;
            const uint32_t take = std::min({frames - written, availInBlk, availInFile});
            std::memcpy(dstL + written, c.blockL.data() + blkOff, take * sizeof(int16_t));
            if (info.channels == 2) {
                std::memcpy(dstR + written, c.blockR.data() + blkOff, take * sizeof(int16_t));
            }
            written += take;
        }
        return;
    }

    zeroTail(0);
}

} // namespace openbr_wav
