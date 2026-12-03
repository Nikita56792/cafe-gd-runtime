#pragma once
// ─── AssetPack ("OBPK" v1 / v2) ───────────────────────────────────────────────
// Single-file indexed archive that eliminates thousands of Wii U FSA open/stat/
// close syscalls during scene and prefab loading while keeping loose-file
// fallback 100% intact for host unit tests and development workflows.
//
// Binary layout (all integers big-endian, native to Wii U Espresso):
//   Header (16 bytes):
//     0..3   magic = "OBPK"
//     4..7   version = 1 or 2 (uint32)
//     8..11  entryCount (uint32)
//     12..15 nameTableBytes (uint32)
//   Directory (entryCount * 24 bytes):
//     0..3   nameOffset (uint32, into nameTable)
//     4..7   nameLength (uint32)
//     8..15  dataOffset (uint64)
//     16..19 dataSize (uint32)
//     20..23 flags (uint32; bit 0 = LZ4 raw block payload prefixed by 4-byte BE rawSize)
//   Name table (nameTableBytes bytes, NUL-terminated UTF-8 keys)
//   Payloads (aligned to 64 bytes in v1, 4 bytes in v2; ordered by scene in v2)

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

namespace content {

inline bool lz4DecompressBlock(const uint8_t* __restrict src, size_t srcLen,
                               uint8_t* __restrict dst, size_t dstCap, size_t& outSize) {
    outSize = 0;
    if (dstCap == 0) return srcLen == 0;
    if (!src || !dst) return false;
    const uint8_t* ip = src;
    const uint8_t* const iend = src + srcLen;
    uint8_t* op = dst;
    uint8_t* const oend = dst + dstCap;
    auto copy8 = [](uint8_t* d, const uint8_t* s) {
        uint64_t v;
        std::memcpy(&v, s, 8u);
        std::memcpy(d, &v, 8u);
    };
    auto copy4 = [](uint8_t* d, const uint8_t* s) {
        uint32_t v;
        std::memcpy(&v, s, 4u);
        std::memcpy(d, &v, 4u);
    };
    while (ip < iend) {
        const uint8_t token = *ip++;
        size_t litLen = token >> 4;
        if (litLen == 15u) {
            uint8_t add = 0;
            do {
                if (ip >= iend) return false;
                add = *ip++;
                if (add > std::numeric_limits<size_t>::max() - litLen) return false;
                litLen += add;
            } while (add == 255u);
        }
        if (litLen > static_cast<size_t>(iend - ip) || litLen > static_cast<size_t>(oend - op)) return false;
        if (litLen > 0) {
            if (litLen <= 16u && static_cast<size_t>(iend - ip) >= 16u && static_cast<size_t>(oend - op) >= 16u) {
                copy8(op, ip);
                if (litLen > 8u) copy8(op + 8u, ip + 8u);
            } else {
                std::memcpy(op, ip, litLen);
            }
            ip += litLen;
            op += litLen;
        }
        if (ip == iend) break;
        if (static_cast<size_t>(iend - ip) < 2u) return false;
        const size_t offset = static_cast<size_t>(ip[0]) | (static_cast<size_t>(ip[1]) << 8);
        ip += 2u;
        const size_t written = static_cast<size_t>(op - dst);
        if (offset == 0 || offset > written) return false;
        size_t matchLen = (token & 0x0Fu) + 4u;
        if ((token & 0x0Fu) == 15u) {
            uint8_t add = 0;
            do {
                if (ip >= iend) return false;
                add = *ip++;
                if (add > std::numeric_limits<size_t>::max() - matchLen) return false;
                matchLen += add;
            } while (add == 255u);
        }
        if (matchLen > static_cast<size_t>(oend - op)) return false;
        uint8_t* d = op;
        const uint8_t* s = d - offset;
        if (offset >= 8u) {
            if (offset >= matchLen && matchLen > 32u) {
                std::memcpy(d, s, matchLen);
            } else {
                size_t rem = matchLen;
                while (rem >= 8u) {
                    copy8(d, s);
                    d += 8u;
                    s += 8u;
                    rem -= 8u;
                }
                if (rem >= 4u) {
                    copy4(d, s);
                    d += 4u;
                    s += 4u;
                    rem -= 4u;
                }
                while (rem--) *d++ = *s++;
            }
        } else if (offset == 1u) {
            std::memset(d, s[0], matchLen);
        } else if (offset == 4u) {
            uint32_t pat;
            std::memcpy(&pat, s, 4u);
            const uint64_t pat8 = (static_cast<uint64_t>(pat) << 32) | pat;
            size_t rem = matchLen;
            while (rem >= 8u) {
                std::memcpy(d, &pat8, 8u);
                d += 8u;
                rem -= 8u;
            }
            if (rem >= 4u) {
                std::memcpy(d, &pat, 4u);
                d += 4u;
                rem -= 4u;
            }
            for (size_t i = 0; i < rem; ++i) d[i] = s[i];
        } else if (offset == 2u) {
            const uint16_t p2 = static_cast<uint16_t>(s[0] | (static_cast<uint16_t>(s[1]) << 8));
            uint8_t pat[8] = {s[0], s[1], s[0], s[1], s[0], s[1], s[0], s[1]};
            (void)p2;
            uint64_t pat8;
            std::memcpy(&pat8, pat, 8u);
            size_t rem = matchLen;
            while (rem >= 8u) {
                std::memcpy(d, &pat8, 8u);
                d += 8u;
                rem -= 8u;
            }
            for (size_t i = 0; i < rem; ++i) d[i] = pat[i];
        } else {
            size_t done = 0;
            const size_t seed = std::min<size_t>(matchLen, 16u);
            while (done < seed) {
                d[done] = s[done];
                ++done;
            }
            if (done < matchLen) {
                size_t step = offset;
                while (step < 8u && step + offset <= done) step += offset;
                while (done + step <= matchLen) {
                    std::memcpy(d + done, d + done - step, step);
                    done += step;
                }
                while (done < matchLen) {
                    d[done] = s[done];
                    ++done;
                }
            }
        }
        op += matchLen;
    }
    outSize = static_cast<size_t>(op - dst);
    return true;
}

class AssetPack {
public:
    struct Entry {
        uint64_t offset = 0;
        uint32_t size = 0;
        uint32_t flags = 0;
    };
    struct RawBuffer {
        uint8_t* ptr = nullptr;
        size_t cap = 0;
        RawBuffer() = default;
        ~RawBuffer() { release(); }
        RawBuffer(const RawBuffer&) = delete;
        RawBuffer& operator=(const RawBuffer&) = delete;
        bool ensure(size_t need) {
            if (need <= cap) return true;
            const size_t next = std::max(need, cap + (cap >> 1));
            uint8_t* fresh = static_cast<uint8_t*>(std::malloc(next));
            if (!fresh) {
                fresh = static_cast<uint8_t*>(std::malloc(need));
                if (!fresh) return false;
                std::free(ptr);
                ptr = fresh;
                cap = need;
                return true;
            }
            std::free(ptr);
            ptr = fresh;
            cap = next;
            return true;
        }
        void release() {
            if (ptr) { std::free(ptr); ptr = nullptr; }
            cap = 0;
        }
    };
    static constexpr uint32_t kFlagLz4 = 1u;

    AssetPack() = default;
    ~AssetPack() { close(); }
    AssetPack(const AssetPack&) = delete;
    AssetPack& operator=(const AssetPack&) = delete;

    bool open(const std::string& path) {
        close();
        FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) return false;

        // 512 KB stdio buffer keeps scene-grouped sequential reads fast on Wii U MLC/FSA.
        readBuf_.resize(524288);
        std::setvbuf(f, reinterpret_cast<char*>(readBuf_.data()), _IOFBF, readBuf_.size());

        uint8_t hdr[16];
        if (std::fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) || std::memcmp(hdr, "OBPK", 4) != 0) {
            std::fclose(f);
            readBuf_.clear();
            return false;
        }
        const uint32_t version = be32(hdr + 4);
        const uint32_t count = be32(hdr + 8);
        const uint32_t nameBytes = be32(hdr + 12);
        if ((version != 1u && version != 2u) || count > 200000u || nameBytes > 64u * 1024u * 1024u) {
            std::fclose(f);
            readBuf_.clear();
            return false;
        }

        std::vector<uint8_t> dir(static_cast<size_t>(count) * 24u);
        if (!dir.empty() && std::fread(dir.data(), 1, dir.size(), f) != dir.size()) {
            std::fclose(f);
            readBuf_.clear();
            return false;
        }
        std::vector<char> names(nameBytes);
        if (!names.empty() && std::fread(names.data(), 1, names.size(), f) != names.size()) {
            std::fclose(f);
            readBuf_.clear();
            return false;
        }

        entries_.reserve(count);
        lowerEntries_.reserve(count);
        for (uint32_t i = 0; i < count; ++i) {
            const uint8_t* p = dir.data() + static_cast<size_t>(i) * 24u;
            const uint32_t nameOff = be32(p + 0);
            const uint32_t nameLen = be32(p + 4);
            const uint64_t dataOff = be64(p + 8);
            const uint32_t dataSz  = be32(p + 16);
            const uint32_t flags   = be32(p + 20);
            if (static_cast<uint64_t>(nameOff) + nameLen > nameBytes) {
                std::fclose(f);
                entries_.clear();
                lowerEntries_.clear();
                readBuf_.clear();
                return false;
            }
            std::string key(names.data() + nameOff, nameLen);
            Entry e{dataOff, dataSz, flags};
            std::string low = toLower(key);
            entries_.emplace(std::move(key), e);
            lowerEntries_.emplace(std::move(low), e);
        }

        file_ = f;
        filePos_ = 16ull + static_cast<uint64_t>(dir.size()) + static_cast<uint64_t>(names.size());
        packPath_ = path;
        return true;
    }

    void close() {
        if (file_) {
            std::fclose(file_);
            file_ = nullptr;
        }
        filePos_ = 0;
        entries_.clear();
        lowerEntries_.clear();
        readBuf_.clear();
        compScratch_.release();
        packPath_.clear();
    }

    bool isOpen() const { return file_ != nullptr; }
    size_t entryCount() const { return entries_.size(); }
    const std::string& path() const { return packPath_; }

    const Entry* find(const std::string& key) const {
        if (!file_ || key.empty()) return nullptr;
        auto it = entries_.find(key);
        if (it != entries_.end()) return &it->second;
        auto itLow = lowerEntries_.find(toLower(key));
        if (itLow != lowerEntries_.end()) return &itLow->second;
        return nullptr;
    }

    uint64_t offsetOf(const std::string& key) const {
        const Entry* e = find(key);
        return e ? e->offset : std::numeric_limits<uint64_t>::max();
    }

    bool readBytesFast(const Entry& e, RawBuffer& out, size_t& outSize) const {
        outSize = 0;
        if (!file_) return false;
        if ((e.flags & kFlagLz4) == 0u) {
            if (e.size == 0) return true;
            if (!out.ensure(e.size)) return false;
            if (!readRawRange(e.offset, out.ptr, e.size)) return false;
            outSize = e.size;
            return true;
        }
        if (e.size < 4u) return false;
        if (!compScratch_.ensure(e.size)) return false;
        if (!readRawRange(e.offset, compScratch_.ptr, e.size)) return false;
        const uint32_t rawSize = be32(compScratch_.ptr);
        if (rawSize > 128u * 1024u * 1024u) return false;
        if (rawSize == 0) return e.size == 4u;
        if (!out.ensure(rawSize)) return false;
        size_t decoded = 0;
        if (!lz4DecompressBlock(compScratch_.ptr + 4u, e.size - 4u,
                                out.ptr, rawSize, decoded) || decoded != rawSize) {
            return false;
        }
        outSize = rawSize;
        return true;
    }

    bool readBytesFast(const std::string& key, RawBuffer& out, size_t& outSize) const {
        const Entry* e = find(key);
        return e ? readBytesFast(*e, out, outSize) : false;
    }

    bool readBytes(const Entry& e, std::vector<uint8_t>& out) const {
        if (!file_) return false;
        if ((e.flags & kFlagLz4) == 0u) {
            out.resize(e.size);
            if (e.size == 0) return true;
            return readRawRange(e.offset, out.data(), e.size);
        }
        if (e.size < 4u) return false;
        if (!compScratch_.ensure(e.size)) return false;
        if (!readRawRange(e.offset, compScratch_.ptr, e.size)) return false;
        const uint32_t rawSize = be32(compScratch_.ptr);
        if (rawSize > 128u * 1024u * 1024u) return false;
        out.resize(rawSize);
        if (rawSize == 0) return e.size == 4u;
        size_t decoded = 0;
        if (!lz4DecompressBlock(compScratch_.ptr + 4u, e.size - 4u,
                                out.data(), rawSize, decoded) || decoded != rawSize) {
            out.clear();
            return false;
        }
        return true;
    }

    bool readBytes(const std::string& key, std::vector<uint8_t>& out) const {
        const Entry* e = find(key);
        return e ? readBytes(*e, out) : false;
    }

    bool readSlice(const Entry& e, uint64_t relOffset, void* dst, size_t bytes) const {
        if (!file_ || (e.flags & kFlagLz4) != 0u || relOffset + bytes > e.size) return false;
        if (bytes == 0) return true;
        return readRawRange(e.offset + relOffset, dst, bytes);
    }

    static std::string basenameOf(const std::string& path) {
        const size_t slash = path.find_last_of("/\\");
        return slash == std::string::npos ? path : path.substr(slash + 1);
    }

private:
    bool readRawRange(uint64_t offset, void* dst, size_t bytes) const {
        if (offset != filePos_) {
            if (offset > filePos_ && (offset - filePos_) <= 65536ull) {
                uint8_t skipBuf[4096];
                uint64_t gap = offset - filePos_;
                while (gap > 0) {
                    const size_t step = static_cast<size_t>(gap > sizeof(skipBuf) ? sizeof(skipBuf) : gap);
                    if (std::fread(skipBuf, 1, step, file_) != step) {
                        filePos_ = std::numeric_limits<uint64_t>::max();
                        return false;
                    }
                    gap -= step;
                }
                filePos_ = offset;
            } else {
                if (std::fseek(file_, static_cast<long>(offset), SEEK_SET) != 0) {
                    filePos_ = std::numeric_limits<uint64_t>::max();
                    return false;
                }
                filePos_ = offset;
            }
        }
        const size_t got = std::fread(dst, 1, bytes, file_);
        if (got != bytes) {
            filePos_ = std::numeric_limits<uint64_t>::max();
            return false;
        }
        filePos_ += bytes;
        return true;
    }

    static uint32_t be32(const uint8_t* p) {
        return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
    }
    static uint64_t be64(const uint8_t* p) {
        return (uint64_t(be32(p)) << 32) | uint64_t(be32(p + 4));
    }
    static std::string toLower(const std::string& s) {
        std::string out = s;
        for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return out;
    }

    FILE* file_ = nullptr;
    mutable uint64_t filePos_ = 0;
    std::string packPath_;
    std::vector<uint8_t> readBuf_;
    mutable RawBuffer compScratch_;
    std::unordered_map<std::string, Entry> entries_;
    std::unordered_map<std::string, Entry> lowerEntries_;
};

struct AssetPackRegistry {
    AssetPack meshes;
    AssetPack skins;
    AssetPack fonts;
    AssetPack textures;

    void openFromAssetsDir(const std::string& assetsDir) {
        if (assetsDir.empty()) return;
        meshes.open(assetsDir + "/meshes.pack");
        skins.open(assetsDir + "/skins.pack");
        fonts.open(assetsDir + "/fonts.pack");
        textures.open(assetsDir + "/textures.pack");
    }

    void closeAll() {
        meshes.close();
        skins.close();
        fonts.close();
        textures.close();
    }

    static AssetPackRegistry& instance() {
        static AssetPackRegistry reg;
        return reg;
    }
};

} // namespace content
