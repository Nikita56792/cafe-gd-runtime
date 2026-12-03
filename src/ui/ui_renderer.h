#pragma once
// ─── UIRenderer (GX2 backend) ─────────────────────────────────────────────────
// Replaces the old SDL_Renderer-based UIRenderer with an implementation that
// drives GX2Renderer::drawUIFilledRect / drawUITexturedRect.
//
// Public API surface is intentionally unchanged so that callers (game_hud.h,
// result_screen.h, menu_manager.h) require minimal edits.
//
// Key changes vs SDL version
// ──────────────────────────
//  • SDL_Renderer* → GX2Renderer*  (passed at init)
//  • SDL_Texture*  → GX2TextureEntry* (managed by GX2TextureCache)
//  • SDL_RenderCopy → drawUITexturedRect with computed UV [0..1] crop
//  • SDL_RenderFillRect → drawUIFilledRect
//  • SDL_Color {r,g,b,a} is KEPT as a plain struct so existing callers compile
//    unchanged.  It no longer depends on SDL headers.
//  • Font atlas TGA files: loaded through GX2TextureCache::getOrLoad()
//  • Embedded fallback BMP: parsed inline → memalign buffer → createFromRGBA8()
//
// Thread safety: all calls must occur on the GX2 thread (Core 0 game loop).

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <malloc.h>
#include <sys/stat.h>

#include "../content/asset_pack.h"
#include "../gfx/gx2_renderer.h"
#include "../math/math.h"
#include "font_embedded.h"

// ─── Colour helpers ───────────────────────────────────────────────────────────
// SDL.h is included for the SDL_Color type only (no SDL video subsystem is
// ever initialised at runtime — only SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER).
// This preserves the {r, g, b, a} API used by all existing callers.
#include <SDL2/SDL.h>

static inline Vec4 sdlColorToVec4(SDL_Color c) {
    return Vec4{
        c.r / 255.0f,
        c.g / 255.0f,
        c.b / 255.0f,
        c.a / 255.0f,
    };
}

// ─── GlyphMetrics (kept for any legacy references) ───────────────────────────
struct GlyphMetrics {
    int cx = 8;
    int cy = 8;
};

// ─── UIRenderer ──────────────────────────────────────────────────────────────
class UIRenderer {
public:
    // ── Public state used by some callers (game_hud reads renderer) ───────────
    // 'renderer' is kept as a void* for source-compat; it is not used for
    // rendering — all drawing is through gfx_.
    void* renderer = nullptr;

    int glyphW = 8;
    int glyphH = 8;
    int atlasW = 128;
    int atlasH = 128;

    struct GlyphInfo {
        int x = 0;
        int y = 0;
        int w = 0;
        int h = 0;
        float advance = 8.0f;
        int bearingX = 0;
        int bearingY = 0;
    };

    struct FontAtlas {
        GX2TextureEntry* texEntry  = nullptr; // GPU texture (owned by cache / this)
        bool             ownedTex  = false;   // true → freed by UIRenderer::shutdown
        int atlasWidth             = 1;
        int atlasHeight            = 1;
        int lineHeight             = 8;
        int baseline               = 8;
        int fallbackGlyphW         = 8;
        int fallbackGlyphH         = 8;
        std::unordered_map<uint32_t, GlyphInfo> glyphs;
    };

    // ── Lifecycle ─────────────────────────────────────────────────────────────
    void init(GX2Renderer* r, GX2TextureCache* tc) {
        gfx_  = r;
        texCache_ = tc;

        // Try loading the external fallback font atlas BMP
        static const std::array<const char*, 5> kFontPaths = {
            "/vol/content/ui/font.bmp",
            "/vol/content/content/ui/font.bmp",
            "content/ui/font.bmp",
            "ports/wiiu/content/ui/font.bmp",
            "ports/wiiu/build/title/OpenBuckshotRoulette_WiiU/content/ui/font.bmp",
        };

        for (const char* path : kFontPaths) {
            GX2TextureEntry* tex = loadFontTextureFile(path);
            if (tex) {
                fallbackAtlas_.texEntry  = tex;
                fallbackAtlas_.ownedTex  = false; // owned by texCache_
                fallbackAtlas_.atlasWidth  = static_cast<int>(tex->texture.surface.width);
                fallbackAtlas_.atlasHeight = static_cast<int>(tex->texture.surface.height);
                if (texCache_) texCache_->pinKey(path);
                break;
            }
        }

        if (!fallbackAtlas_.texEntry) {
            GX2TextureEntry* tex = loadFontTextureFromMemory(
                kEmbeddedFontBmp, static_cast<int>(kEmbeddedFontBmp_len));
            if (tex) {
                fallbackAtlas_.texEntry  = tex;
                fallbackAtlas_.ownedTex  = true;
                fallbackAtlas_.atlasWidth  = static_cast<int>(tex->texture.surface.width);
                fallbackAtlas_.atlasHeight = static_cast<int>(tex->texture.surface.height);
            }
        }
    }
    static std::string fontPackKey(const std::string& path, int fontSize) {
        return sanitizeFontKey(path, fontSize) + ".fontatlas";
    }
    static std::string fontAtlasCacheKey(const std::string& path, int fontSize) {
        return sanitizeFontKey(path, fontSize);
    }
    void preloadFont(const std::string& path,int size) { if (!path.empty()) (void)getAtlas(path,size); }

    void releaseSceneAtlasesExcept(const std::unordered_set<std::string>& keepKeys) {
        text3DBuffers_.clear();
        for (auto it = loadedAtlases_.begin(); it != loadedAtlases_.end();) {
            if (keepKeys.count(it->first) != 0u) {
                ++it;
                continue;
            }
            if (it->second.ownedTex && it->second.texEntry) {
                if (it->second.texEntry->imageData) free(it->second.texEntry->imageData);
                if (it->second.texEntry->mipmapData) free(it->second.texEntry->mipmapData);
                delete it->second.texEntry;
            }
            it = loadedAtlases_.erase(it);
        }
        missingAtlasKeys_.clear();
    }
    void releaseSceneAtlases() {
        static const std::unordered_set<std::string> kEmpty;
        releaseSceneAtlasesExcept(kEmpty);
    }

    void shutdown() {
        // Free font textures we own (not managed by GX2TextureCache)
        if (fallbackAtlas_.ownedTex && fallbackAtlas_.texEntry) {
            if (fallbackAtlas_.texEntry->imageData)
                free(fallbackAtlas_.texEntry->imageData);
            if (fallbackAtlas_.texEntry->mipmapData)
                free(fallbackAtlas_.texEntry->mipmapData);
            delete fallbackAtlas_.texEntry;
            fallbackAtlas_.texEntry = nullptr;
        }
        releaseSceneAtlases();
    }

    // Label3D glyphs remain in local pixel coordinates. The scene's full basis,
    // pixel_size and alignment are applied before projecting them onto either display.
    void drawText3D(const std::string& text, const Mat4& model, const Mat4& viewProj,
                    Vec4 tint, const std::string& fontPath, int fontSize, float pixelSize,
                    int hAlign, int vAlign, float lineSpacing, bool shaded, bool noDepthTest) {
        if (!gfx_ || text.empty() || tint.w <= 0.0f) return;
        const FontAtlas* atlas = getAtlas(fontPath, fontSize);
        if (!atlas || !atlas->texEntry) return;
        const std::string key = fontPath + "#" + std::to_string(fontSize) + ":" +
            std::to_string(hAlign) + ":" + std::to_string(vAlign) + ":" + std::to_string(lineSpacing) + ":" + text;
        auto& buffer = text3DBuffers_[key];
        if (!buffer.valid) {
            auto cps = decodeUtf8(text);
            std::vector<float> widths(1, 0);
            for (uint32_t cp : cps) {
                if (cp == '\n') widths.push_back(0);
                else if (auto* g = findGlyph(*atlas, cp)) widths.back() += g->advance;
            }
            const float lineHeight = atlas->lineHeight + lineSpacing;
            const float height = atlas->lineHeight + (widths.size()-1)*lineHeight;
            const float top = vAlign == 0 ? 0 : (vAlign == 2 ? height : height*0.5f);
            auto left = [&](size_t row) { return hAlign == 0 ? 0.0f : (hAlign == 2 ? -widths[row] : -widths[row]*0.5f); };
            size_t row = 0;
            float pen = left(0);
            std::vector<Vertex> vertices;
            std::vector<uint16_t> indices;
            for (uint32_t cp : cps) {
                if (cp == '\n') { ++row; pen=left(row); continue; }
                auto* g = findGlyph(*atlas, cp);
                if (!g) continue;
                if (g->w && g->h && vertices.size() < 65532) {
                    float x = pen + g->bearingX;
                    float y = top - row*lineHeight - atlas->baseline - g->bearingY;
                    float u = float(g->x)/atlas->atlasWidth, v = float(g->y)/atlas->atlasHeight;
                    float uw = float(g->w)/atlas->atlasWidth, vh = float(g->h)/atlas->atlasHeight;
                    uint16_t base = static_cast<uint16_t>(vertices.size());
                    vertices.insert(vertices.end(), {
                        {{x,y,0},{u,v},{0,0,1},{255,255,255,255}},
                        {{x+g->w,y,0},{u+uw,v},{0,0,1},{255,255,255,255}},
                        {{x+g->w,y-g->h,0},{u+uw,v+vh},{0,0,1},{255,255,255,255}},
                        {{x,y-g->h,0},{u,v+vh},{0,0,1},{255,255,255,255}}});
                    for (uint16_t i : {0,2,1,0,3,2}) indices.push_back(base+i);
                }
                pen += g->advance;
            }
            if (indices.empty()) return;
            buffer.upload(vertices.data(), vertices.size()*sizeof(Vertex), sizeof(Vertex),
                          indices.data(), indices.size()*sizeof(uint16_t), indices.size());
        }
        Mat4 scaled = model;
        for (int col=0; col<3; ++col) for (int row=0; row<3; ++row) scaled.m[col*4+row] *= pixelSize;
        gfx_->drawMesh(&buffer, mat4_multiply(viewProj, scaled), scaled, tint,
                       atlas->texEntry, true, false, !shaded, noDepthTest);
    }

    // ── drawText ──────────────────────────────────────────────────────────────
    void drawText(
        const std::string& text,
        float x,
        float y,
        float scale = 1.0f,
        SDL_Color col = {220, 210, 200, 255},
        const std::string& fontResourcePath = "",
        int fontSize = 16
    ) {
        drawText(text, x, y, Vec2{scale, scale}, col, fontResourcePath, fontSize);
    }

    void drawText(
        const std::string& text,
        float x,
        float y,
        Vec2 scale,
        SDL_Color col = {220, 210, 200, 255},
        const std::string& fontResourcePath = "",
        int fontSize = 16
    ) {
        if (!gfx_) return;
        const FontAtlas* atlas = getAtlas(fontResourcePath, fontSize);
        if (!atlas || !atlas->texEntry) {
            drawFallbackText(text, x, y, scale, col);
            return;
        }

        const Vec4 tint = sdlColorToVec4(col);
        const float invW = 1.0f / static_cast<float>(atlas->atlasWidth);
        const float invH = 1.0f / static_cast<float>(atlas->atlasHeight);

        float cursorX = x;
        float cursorY = y;
        const float baselineY = static_cast<float>(y)
                              + static_cast<float>(atlas->baseline) * scale.y;
        float currentBaseline = baselineY;

        for (std::size_t idx = 0; idx < text.size();) {
            const uint32_t cp = nextUtf8(text, idx);
            if (cp == static_cast<uint32_t>('\n')) {
                cursorX = x;
                cursorY += static_cast<int>(
                    std::lround(static_cast<float>(atlas->lineHeight) * scale.y)) + 2;
                currentBaseline = static_cast<float>(cursorY)
                                + static_cast<float>(atlas->baseline) * scale.y;
                continue;
            }

            const GlyphInfo* g = findGlyph(*atlas, cp);
            if (!g) {
                cursorX += static_cast<int>(
                    std::lround(static_cast<float>(atlas->fallbackGlyphW) * scale.x));
                continue;
            }

            if (g->w > 0 && g->h > 0) {
                const float u0 = g->x * invW;
                const float v0 = g->y * invH;
                const float u1 = (g->x + g->w) * invW;
                const float v1 = (g->y + g->h) * invH;

                const float dx = static_cast<float>(
                    cursorX + static_cast<int>(
                        std::lround(static_cast<float>(g->bearingX) * scale.x)));
                const float dy = y + std::lround(
                    currentBaseline - y
                    + static_cast<float>(g->bearingY) * scale.y);
                const float dw = std::max(
                    1.0f,
                    static_cast<float>(std::lround(static_cast<float>(g->w) * scale.x)));
                const float dh = std::max(
                    1.0f,
                    static_cast<float>(std::lround(static_cast<float>(g->h) * scale.y)));

                gfx_->drawUITexturedRect(dx, dy, dw, dh,
                                         u0, v0, u1, v1,
                                         atlas->texEntry, tint);
            }

            cursorX += static_cast<int>(
                std::lround(g->advance * scale.x));
        }
    }

    void drawTextTyping(
        const std::string& text,
        int x,
        int y,
        int visibleChars,
        float scale = 1.0f,
        SDL_Color col = {220, 210, 200, 255},
        const std::string& fontResourcePath = "",
        int fontSize = 16
    ) {
        drawTextTyping(text, x, y, visibleChars, Vec2{scale, scale}, col, fontResourcePath, fontSize);
    }

    void drawTextTyping(
        const std::string& text,
        int x,
        int y,
        int visibleChars,
        Vec2 scale,
        SDL_Color col = {220, 210, 200, 255},
        const std::string& fontResourcePath = "",
        int fontSize = 16
    ) {
        std::string sub = (visibleChars < 0
                           || visibleChars >= static_cast<int>(text.size()))
            ? text
            : text.substr(0, static_cast<std::size_t>(visibleChars));
        drawText(sub, x, y, scale, col, fontResourcePath, fontSize);
    }

    // ── drawPanel ─────────────────────────────────────────────────────────────
    void drawPanel(int x, int y, int w, int h,
                   SDL_Color fill, SDL_Color border) {
        if (!gfx_) return;
        gfx_->drawUIFilledRect(static_cast<float>(x), static_cast<float>(y),
                                static_cast<float>(w), static_cast<float>(h),
                                sdlColorToVec4(fill));
        // Draw border as 4 1-pixel-thick edge rects
        const Vec4 bv = sdlColorToVec4(border);
        const float fx = static_cast<float>(x);
        const float fy = static_cast<float>(y);
        const float fw = static_cast<float>(w);
        const float fh = static_cast<float>(h);
        gfx_->drawUIFilledRect(fx,           fy,          fw,    1.0f, bv); // top
        gfx_->drawUIFilledRect(fx,           fy + fh - 1, fw,    1.0f, bv); // bottom
        gfx_->drawUIFilledRect(fx,           fy,          1.0f,  fh,   bv); // left
        gfx_->drawUIFilledRect(fx + fw - 1,  fy,          1.0f,  fh,   bv); // right
    }

    // ── drawButton ────────────────────────────────────────────────────────────
    void drawButton(const std::string& label, int x, int y, int w, int h,
                    bool selected, float scale = 2.0f) {
        SDL_Color fill   = selected
            ? SDL_Color{60, 50, 40, 220}
            : SDL_Color{20, 18, 15, 180};
        SDL_Color border = selected
            ? SDL_Color{220, 200, 60, 255}
            : SDL_Color{80, 70, 60, 200};
        SDL_Color text   = selected
            ? SDL_Color{255, 230, 90, 255}
            : SDL_Color{220, 210, 200, 255};

        drawPanel(x, y, w, h, fill, border);

        int tw = textWidth(label, scale);
        int tx = x + (w - tw) / 2;
        int ty = y + (h - lineHeight("", 16, scale)) / 2;
        drawText(label, tx, ty, scale, text);
    }

    // ── drawCursor ────────────────────────────────────────────────────────────
    // Draws a crosshair cursor via 2 thin filled rects.
    void drawCursor(int x, int y, SDL_Color col = {255, 220, 80, 255}) {
        if (!gfx_) return;
        const Vec4 cv = sdlColorToVec4(col);
        const float fx = static_cast<float>(x);
        const float fy = static_cast<float>(y);
        gfx_->drawUIFilledRect(fx - 8.0f, fy - 0.5f, 17.0f, 1.0f, cv); // horizontal
        gfx_->drawUIFilledRect(fx - 0.5f, fy - 8.0f, 1.0f, 17.0f, cv); // vertical
        // Center dot
        gfx_->drawUIFilledRect(fx - 1.0f, fy - 1.0f, 3.0f, 3.0f, cv);
    }

    // ── drawHP ────────────────────────────────────────────────────────────────
    void drawHP(int x, int y, int current, int maxHP,
                SDL_Color alive, SDL_Color dead) {
        if (!gfx_) return;
        const Vec4 av = sdlColorToVec4(alive);
        const Vec4 dv = sdlColorToVec4(dead);
        for (int i = 0; i < maxHP; ++i) {
            const Vec4& c = (i < current) ? av : dv;
            gfx_->drawUIFilledRect(
                static_cast<float>(x + i * 22), static_cast<float>(y),
                18.0f, 18.0f, c);
            // Border
            gfx_->drawUIFilledRect(
                static_cast<float>(x + i * 22), static_cast<float>(y),
                18.0f, 1.0f, Vec4{0,0,0,1});
            gfx_->drawUIFilledRect(
                static_cast<float>(x + i * 22), static_cast<float>(y + 17),
                18.0f, 1.0f, Vec4{0,0,0,1});
            gfx_->drawUIFilledRect(
                static_cast<float>(x + i * 22), static_cast<float>(y),
                1.0f, 18.0f, Vec4{0,0,0,1});
            gfx_->drawUIFilledRect(
                static_cast<float>(x + i * 22 + 17), static_cast<float>(y),
                1.0f, 18.0f, Vec4{0,0,0,1});
        }
    }

    // ── drawShellIndicator ────────────────────────────────────────────────────
    void drawShellIndicator(int x, int y, int count, SDL_Color col) {
        if (!gfx_) return;
        const Vec4 cv = sdlColorToVec4(col);
        for (int i = 0; i < count && i < 8; ++i) {
            const float fx = static_cast<float>(x + i * 16);
            const float fy = static_cast<float>(y);
            gfx_->drawUIFilledRect(fx, fy, 12.0f, 24.0f, cv);
            // Border
            const Vec4 bk = {0,0,0,1};
            gfx_->drawUIFilledRect(fx,       fy,      12.0f, 1.0f, bk);
            gfx_->drawUIFilledRect(fx,       fy+23.f, 12.0f, 1.0f, bk);
            gfx_->drawUIFilledRect(fx,       fy,      1.0f, 24.0f, bk);
            gfx_->drawUIFilledRect(fx+11.f,  fy,      1.0f, 24.0f, bk);
        }
    }

    // ── textWidth ─────────────────────────────────────────────────────────────
    int textWidth(
        const std::string& s,
        float scale = 1.0f,
        const std::string& fontResourcePath = "",
        int fontSize = 16
    ) {
        return textWidth(s, Vec2{scale, scale}, fontResourcePath, fontSize);
    }

    int textWidth(
        const std::string& s,
        Vec2 scale,
        const std::string& fontResourcePath = "",
        int fontSize = 16
    ) {
        const FontAtlas* atlas = getAtlas(fontResourcePath, fontSize);
        if (!atlas) {
            return static_cast<int>(
                static_cast<float>(s.size())
                * (static_cast<float>(glyphW) * scale.x + 1.0f));
        }

        float cur = 0.0f, maxW = 0.0f;
        for (std::size_t idx = 0; idx < s.size();) {
            const uint32_t cp = nextUtf8(s, idx);
            if (cp == static_cast<uint32_t>('\n')) {
                maxW = std::max(maxW, cur); cur = 0.0f; continue;
            }
            const GlyphInfo* g = findGlyph(*atlas, cp);
            cur += (g ? g->advance
                      : static_cast<float>(atlas->fallbackGlyphW)) * scale.x;
        }
        maxW = std::max(maxW, cur);
        return static_cast<int>(std::lround(maxW));
    }

    // ── lineHeight ────────────────────────────────────────────────────────────
    int lineHeight(const std::string& fontResourcePath = "",
                   int fontSize = 16, float scale = 1.0f) {
        return lineHeight(fontResourcePath, fontSize, Vec2{scale, scale});
    }

    int lineHeight(const std::string& fontResourcePath,
                   int fontSize, Vec2 scale) {
        const FontAtlas* atlas = getAtlas(fontResourcePath, fontSize);
        if (!atlas) {
            return static_cast<int>(
                std::lround(static_cast<float>(glyphH) * scale.y));
        }
        return static_cast<int>(
            std::lround(static_cast<float>(atlas->lineHeight) * scale.y));
    }

private:
    GX2Renderer*     gfx_      = nullptr;
    GX2TextureCache* texCache_ = nullptr;

    std::unordered_map<std::string, MeshGPUBuffer> text3DBuffers_;
    FontAtlas fallbackAtlas_;
    std::unordered_map<std::string, FontAtlas> loadedAtlases_;
    std::unordered_set<std::string> missingAtlasKeys_;

    // ── UTF-8 decode ──────────────────────────────────────────────────────────
    static uint32_t nextUtf8(const std::string& text, std::size_t& i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) {
            ++i;
            return c;
        } else if ((c & 0xE0u) == 0xC0u && i + 1 < text.size()) {
            const uint32_t cp =
                (static_cast<uint32_t>(c & 0x1Fu) << 6)
                | static_cast<uint32_t>(static_cast<unsigned char>(text[i + 1]) & 0x3Fu);
            i += 2;
            return cp;
        } else if ((c & 0xF0u) == 0xE0u && i + 2 < text.size()) {
            const uint32_t cp =
                (static_cast<uint32_t>(c & 0x0Fu) << 12)
                | (static_cast<uint32_t>(static_cast<unsigned char>(text[i + 1]) & 0x3Fu) << 6)
                | static_cast<uint32_t>(static_cast<unsigned char>(text[i + 2]) & 0x3Fu);
            i += 3;
            return cp;
        } else if ((c & 0xF8u) == 0xF0u && i + 3 < text.size()) {
            const uint32_t cp =
                (static_cast<uint32_t>(c & 0x07u) << 18)
                | (static_cast<uint32_t>(static_cast<unsigned char>(text[i + 1]) & 0x3Fu) << 12)
                | (static_cast<uint32_t>(static_cast<unsigned char>(text[i + 2]) & 0x3Fu) << 6)
                | static_cast<uint32_t>(static_cast<unsigned char>(text[i + 3]) & 0x3Fu);
            i += 4;
            return cp;
        }
        ++i;
        return '?';
    }
    static std::vector<uint32_t> decodeUtf8(const std::string& text) {
        std::vector<uint32_t> out;
        out.reserve(text.size());
        for (std::size_t i = 0; i < text.size();) {
            out.push_back(nextUtf8(text, i));
        }
        return out;
    }

    // ── Font key ──────────────────────────────────────────────────────────────
    static std::string sanitizeFontKey(const std::string& path, int fontSize) {
        std::string stem = path;
        const std::size_t dot = stem.find_last_of('.');
        if (dot != std::string::npos) stem = stem.substr(0, dot);

        std::string out;
        bool lastUnder = false;
        for (char ch : stem) {
            const unsigned char uc = static_cast<unsigned char>(ch);
            if (std::isalnum(uc)) {
                out.push_back(static_cast<char>(std::tolower(uc)));
                lastUnder = false;
            } else if (!lastUnder) {
                out.push_back('_'); lastUnder = true;
            }
        }
        while (!out.empty() && out.front() == '_') out.erase(out.begin());
        while (!out.empty() && out.back()  == '_') out.pop_back();
        out += "__" + std::to_string(fontSize);
        return out;
    }

    // ── Atlas lookup / lazy load ──────────────────────────────────────────────
    const FontAtlas* getAtlas(const std::string& fontResourcePath, int fontSize) {
        if (fontResourcePath.empty()) {
            return fallbackAtlas_.texEntry ? &fallbackAtlas_ : nullptr;
        }

        const std::string key = sanitizeFontKey(fontResourcePath, fontSize);
        auto found = loadedAtlases_.find(key);
        if (found != loadedAtlases_.end()) {
            return found->second.texEntry ? &found->second : nullptr;
        }
        if (missingAtlasKeys_.count(key)) {
            return nullptr;
        }

        FontAtlas atlas;
        if (!loadGeneratedAtlas(key, atlas)) {
            const std::string texName = key + ".r8";
            if (!texCache_ || (!texCache_->isTextureInFlight(texName) && !texCache_->isBackgroundQueued(texName))) {
                missingAtlasKeys_.insert(key);
            }
            return nullptr;
        }
        auto [it, ok] = loadedAtlases_.emplace(key, std::move(atlas));
        return &it->second;
    }

    const GlyphInfo* findGlyph(const FontAtlas& atlas, uint32_t cp) const {
        auto it = atlas.glyphs.find(cp);
        if (it != atlas.glyphs.end()) return &it->second;
        auto itQ = atlas.glyphs.find(static_cast<uint32_t>('?'));
        if (itQ != atlas.glyphs.end()) return &itQ->second;
        return nullptr;
    }

    // ── Generated font atlas loader ───────────────────────────────────────────
    bool loadGeneratedAtlas(const std::string& key, FontAtlas& out) {
        if (!texCache_) return false;

        const std::string texName     = key + ".r8";
        const std::string metricsName = key + ".fontatlas";

        std::string buf;
        std::vector<uint8_t> packBytes;
        auto& fontsPack = content::AssetPackRegistry::instance().fonts;
        if (fontsPack.isOpen() && fontsPack.readBytes(metricsName, packBytes)) {
            buf.assign(reinterpret_cast<const char*>(packBytes.data()), packBytes.size());
        } else {
            const std::string metricsPath = resolveGeneratedFontPath(metricsName);
            if (metricsPath.empty()) return false;
            FILE* f = std::fopen(metricsPath.c_str(), "rb");
            if (!f) return false;
            std::fseek(f, 0, SEEK_END);
            const long fsz = std::ftell(f);
            std::fseek(f, 0, SEEK_SET);
            if (fsz <= 0) { std::fclose(f); return false; }
            buf.assign(static_cast<size_t>(fsz), '\0');
            const size_t got = std::fread(buf.data(), 1, static_cast<size_t>(fsz), f);
            std::fclose(f);
            buf.resize(got);
        }

        // Load texture via GX2TextureCache (which checks fonts.pack first)
        GX2TextureEntry* texEntry = texCache_->getOrLoad(texName);
        if (!texEntry || !texEntry->valid) return false;

        out.texEntry    = texEntry;
        out.ownedTex    = false; // cache owns it
        out.atlasWidth  = static_cast<int>(texEntry->texture.surface.width);
        out.atlasHeight = static_cast<int>(texEntry->texture.surface.height);

        out.glyphs.reserve(256);
        const char* p = buf.data();
        const char* end = p + buf.size();
        while (p < end) {
            while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) ++p;
            if (p >= end) break;
            const char* lineEnd = static_cast<const char*>(std::memchr(p, '\n', static_cast<size_t>(end - p)));
            if (!lineEnd) lineEnd = end;
            if (*p != '#') {
                if (lineEnd - p > 12 && std::memcmp(p, "line_height ", 12) == 0) {
                    out.lineHeight = static_cast<int>(std::strtol(p + 12, nullptr, 10));
                } else if (lineEnd - p > 9 && std::memcmp(p, "baseline ", 9) == 0) {
                    out.baseline = static_cast<int>(std::strtol(p + 9, nullptr, 10));
                } else if (lineEnd - p > 6 && std::memcmp(p, "glyph ", 6) == 0) {
                    char* q = const_cast<char*>(p + 6);
                    char* next = nullptr;
                    const uint32_t cp = static_cast<uint32_t>(std::strtoul(q, &next, 10));
                    if (next != q) {
                        GlyphInfo g;
                        g.x = static_cast<int>(std::strtol(next, &next, 10));
                        g.y = static_cast<int>(std::strtol(next, &next, 10));
                        g.w = static_cast<int>(std::strtol(next, &next, 10));
                        g.h = static_cast<int>(std::strtol(next, &next, 10));
                        g.advance = std::strtof(next, &next);
                        g.bearingX = static_cast<int>(std::strtol(next, &next, 10));
                        g.bearingY = static_cast<int>(std::strtol(next, &next, 10));
                        out.fallbackGlyphW = std::max(out.fallbackGlyphW, g.w);
                        out.fallbackGlyphH = std::max(out.fallbackGlyphH, g.h);
                        out.glyphs.emplace(cp, g);
                    }
                }
            }
            p = (lineEnd < end) ? (lineEnd + 1) : end;
        }
        return true;
    }

    static std::string resolveGeneratedFontPath(const std::string& fileName) {
        static const std::string cachedRoot = []() -> std::string {
            static const std::array<const char*, 5> kRoots = {
                "/vol/content/assets/fonts",
                "/vol/content/content/assets/fonts",
                "content/assets/fonts",
                "ports/wiiu/content/assets/fonts",
                "ports/wiiu/build/title/OpenBuckshotRoulette_WiiU/content/assets/fonts",
            };
            for (const char* root : kRoots) {
                struct stat st{};
                if (::stat(root, &st) == 0 && S_ISDIR(st.st_mode)) return root;
            }
            return "/vol/content/assets/fonts";
        }();
        std::string c = cachedRoot + "/" + fileName;
        struct stat st{};
        if (::stat(c.c_str(), &st) == 0 && !S_ISDIR(st.st_mode)) return c;
        return {};
    }

    // ── BMP from file → GX2TextureEntry ──────────────────────────────────────
    GX2TextureEntry* loadFontTextureFile(const char* path) {
        if (!texCache_) return nullptr;
        // Try directly through cache (handles TGA/BMP automatically)
        GX2TextureEntry* e = texCache_->getOrLoad(path);
        if (e && e->valid) return e;
        return nullptr;
    }

    // ── BMP from memory → GX2TextureEntry (for embedded fallback) ────────────
    GX2TextureEntry* loadFontTextureFromMemory(const unsigned char* data, int len) {
        if (!texCache_ || !data || len < 14) return nullptr;

        // Parse BMP file header
        if (data[0] != 'B' || data[1] != 'M') return nullptr;

        uint32_t dataOffset = 0;
        std::memcpy(&dataOffset, data + 10, 4);

        // DIB header (BITMAPINFOHEADER: 40 bytes starting at offset 14)
        if (len < 14 + 40) return nullptr;
        const uint8_t* dib = data + 14;
        int32_t  w32, h32;
        uint16_t bpp;
        uint32_t compression;
        std::memcpy(&w32,         dib +  4, 4);
        std::memcpy(&h32,         dib +  8, 4);
        std::memcpy(&bpp,         dib + 14, 2);
        std::memcpy(&compression, dib + 16, 4);

        if (compression != 0) return nullptr;
        if (bpp != 24 && bpp != 32) return nullptr;

        const bool bottomUp = (h32 > 0);
        const uint32_t w = static_cast<uint32_t>(w32 < 0 ? -w32 : w32);
        const uint32_t h = static_cast<uint32_t>(h32 < 0 ? -h32 : h32);
        if (w == 0 || h == 0) return nullptr;

        const uint32_t srcBpp    = bpp / 8u;
        const uint32_t rowStride = ((w * srcBpp + 3u) & ~3u);

        if (dataOffset + rowStride * h > static_cast<uint32_t>(len)) return nullptr;
        const uint8_t* src = data + dataOffset;

        uint8_t* pixels = static_cast<uint8_t*>(memalign(64u, w * h * 4u));
        if (!pixels) return nullptr;

        for (uint32_t y = 0; y < h; ++y) {
            const uint32_t srcY = bottomUp ? (h - 1 - y) : y;
            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t si = srcY * rowStride + x * srcBpp;
                uint8_t* dp = pixels + (y * w + x) * 4u;
                dp[0] = src[si + 2]; // R
                dp[1] = src[si + 1]; // G
                dp[2] = src[si + 0]; // B
                // Apply magenta colorkey (255,0,255) → alpha=0; else alpha=255
                if (src[si+2] == 255 && src[si+1] == 0 && src[si+0] == 255)
                    dp[3] = 0u;
                else
                    dp[3] = (srcBpp == 4u) ? src[si + 3] : 0xFFu;
            }
        }

        return texCache_->createFromRGBA8(pixels, w, h, /*hasAlpha=*/true);
    }

    // ── Fallback text (solid rects when no atlas is loaded) ──────────────────
    void drawFallbackText(const std::string& text, int x, int y,
                          float scale, SDL_Color col) {
        drawFallbackText(text, x, y, Vec2{scale, scale}, col);
    }

    void drawFallbackText(const std::string& text, int x, int y,
                          Vec2 scale, SDL_Color col) {
        if (!gfx_) return;
        const Vec4 cv = sdlColorToVec4(col);
        int cx = x;
        int sw = std::max(1, static_cast<int>(glyphW * scale.x));
        int sh = std::max(1, static_cast<int>(glyphH * scale.y));
        for (char c : text) {
            if (c == ' ')  { cx += sw + 1; continue; }
            if (c == '\n') { cx = x; y += sh + 2; continue; }
            gfx_->drawUIFilledRect(
                static_cast<float>(cx), static_cast<float>(y),
                static_cast<float>(sw - 1), static_cast<float>(sh), cv);
            cx += sw + 1;
        }
    }
};
