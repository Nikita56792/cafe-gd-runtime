#pragma once
#include <string>
#include <unordered_set>

// The texture unit requires compressed resources to be tiled. Linear BC
// surfaces are transfer staging only, never shader-readable textures.
inline bool nativeTextureNeedsTiling(bool compressed, bool preload) {
    return compressed || preload;
}

// Disk reads and GPU surface copies must precede render-pass setup. A draw
// may request an uncached asset, but cannot start an upload in that pass.
class TextureDrawRequests {
public:
    void setDrawing(bool value) { drawing_ = value; }
    bool defer(const std::string& key) {
        if (!drawing_) return false;
        if (!key.empty()) keys_.insert(key);
        return true;
    }
    bool contains(const std::string& key) const { return keys_.count(key) != 0; }
    std::unordered_set<std::string> take() {
        if (drawing_) return {};
        std::unordered_set<std::string> result;
        result.swap(keys_);
        return result;
    }
    void clear() { keys_.clear(); }
private:
    bool drawing_ = false;
    std::unordered_set<std::string> keys_;
};
