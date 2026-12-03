#include "audio_engine.h"
#include <whb/log.h>
#include <array>
#include <algorithm>
#include <cctype>
#include <map>
#include <vector>

namespace {

std::string toLower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

std::string normalizePath(std::string value) {
    std::replace(value.begin(), value.end(), '\\', '/');
    while (true) {
        std::size_t pos = value.find("//");
        if (pos == std::string::npos) break;
        value.erase(pos, 1);
    }
    return toLower(value);
}

std::string baseName(const std::string& path) {
    std::size_t slash = path.find_last_of('/');
    if (slash == std::string::npos) return path;
    return path.substr(slash + 1);
}

bool fileExists(const std::string& path) {
    SDL_RWops* rw = SDL_RWFromFile(path.c_str(), "rb");
    if (!rw) return false;
    SDL_RWclose(rw);
    return true;
}

const std::array<const char*, 10> kAudioRoots = {
    "/vol/content/audio",
    "/vol/content/content/audio",
    "content/audio",
    "ports/wiiu/content/audio",
    "ports/wiiu/build/title/OpenBuckshotRoulette_WiiU/content/audio",
    "/vol/content/assets/audio",
    "/vol/content/content/assets/audio",
    "content/assets/audio",
    "ports/wiiu/content/assets/audio",
    "ports/wiiu/build/title/OpenBuckshotRoulette_WiiU/content/assets/audio",
};

const std::map<std::string, std::vector<std::string>> kAudioAliases = {
    {"menu_select.wav", {"playtest menu.wav"}},
    {"menu_click.wav", {"dialogue click2.wav"}},
    {"game_start.wav", {"double or nothing bootup.wav"}},
    {"click_normal.wav", {"dialogue click1.wav"}},
    {"click_low.wav", {"dialogue click_ending.wav"}},

    {"shoot_live.wav", {"temp gunshot_live.wav"}},
    {"shoot_blank.wav", {"temp gunshot_blank.wav"}},
    {"eject_shell.wav", {"load single shell.wav"}},
    {"blood_splatter.wav", {"crack3.wav"}},

    {"load_shell.wav", {"load single shell.wav"}},
    {"latch_open.wav", {"shell latch1.wav"}},
    {"latch_close.wav", {"shell latch2.wav"}},
    {"indicator_live.wav", {"shell indicator_live.wav"}},
    {"indicator_blank.wav", {"shell indicator_blank.wav"}},

    {"item_grab.wav", {"grab item1.wav"}},
    {"item_place.wav", {"check item_place down.wav"}},
    {"beer_rack.wav", {"pick up beer.wav"}},
    {"cigarettes_light.wav", {"player use cigarettes1.wav"}},
    {"handsaw.wav", {"player use handsaw.wav"}},
    {"magnifying_glass.wav", {"player use magnifier.wav"}},
    {"handcuffs.wav", {"player use handcuffs.wav"}},
    {"burner_phone.wav", {"player use burner phone.wav"}},
    {"adrenaline.wav", {"player use adrenaline.wav"}},
    {"inverter.wav", {"player use inverter.wav"}},

    {"hp_beep.wav", {"health counter confirmation.wav"}},
    {"hp_noise.wav", {"health counter reduce health.wav"}},
    {"hp_bootup.wav", {"health counter bootup.wav"}},
    {"truedeath.wav", {"button death new.wav"}},
};

void appendCandidate(std::vector<std::string>& out, const std::string& value) {
    if (value.empty()) return;
    if (std::find(out.begin(), out.end(), value) == out.end()) {
        out.push_back(value);
    }
}

} // namespace

bool AudioEngine::init() {
    if (Mix_OpenAudio(44100, MIX_DEFAULT_FORMAT, 2, 2048) < 0) {
        WHBLogPrintf("AudioEngine Init Failed: %s", Mix_GetError());
        return false;
    }
    Mix_AllocateChannels(32);
    musicChannel = 31;
    return true;
}

void AudioEngine::shutdown() {
    Mix_HaltChannel(-1);
    
    for (auto& pair : chunks) {
        Mix_FreeChunk(pair.second);
    }
    chunks.clear();
    pathMap.clear();
    
    Mix_CloseAudio();
}

int AudioEngine::loadSFX(const std::string& path) {
    auto it = pathMap.find(path);
    if (it != pathMap.end()) return it->second;

    std::string resolved = resolveAudioPath(path);
    if (resolved.empty()) {
        WHBLogPrintf("Failed to resolve SFX path: %s", path.c_str());
        return -1;
    }

    auto itResolved = pathMap.find(resolved);
    if (itResolved != pathMap.end()) {
        pathMap[path] = itResolved->second;
        return itResolved->second;
    }

    Mix_Chunk* chunk = Mix_LoadWAV(resolved.c_str());
    if (!chunk) {
        WHBLogPrintf("Failed to load SFX: req=%s resolved=%s err=%s",
                     path.c_str(), resolved.c_str(), Mix_GetError());
        return -1;
    }

    int h = nextHandle++;
    chunks[h] = chunk;
    pathMap[path] = h;
    pathMap[resolved] = h;
    if (path != resolved) {
        WHBLogPrintf("SFX resolved: %s -> %s", path.c_str(), resolved.c_str());
    }
    return h;
}

void AudioEngine::playSFX(int handle, float vol, float pan) {
    if (chunks.find(handle) == chunks.end()) return;
    
    uint32_t now = SDL_GetTicks();
    if (lastPlayTime.find(handle) != lastPlayTime.end()) {
        if (now - lastPlayTime[handle] < MIN_INTERVAL) {
            return; // Spammed too fast
        }
    }
    
    int channel = Mix_PlayChannel(-1, chunks[handle], 0);
    if (channel != -1) {
        Mix_Volume(channel, MIX_MAX_VOLUME * vol * masterVolume);
        
        // Very basic panning via Left/Right volume modulation (SDL2_Mixer uses SetPanning)
        Uint8 left = 255, right = 255;
        if (pan < 0) right = (Uint8)(255 * (1.0f + pan));
        else if (pan > 0) left = (Uint8)(255 * (1.0f - pan));
        
        Mix_SetPanning(channel, left, right);
    }
    
    lastPlayTime[handle] = now;
}

int AudioEngine::playLoopingSFX(int handle, float vol, float pan, int channel) {
    if (chunks.find(handle) == chunks.end()) return -1;

    const int resolvedChannel = (channel >= 0) ? channel : Mix_PlayChannel(-1, chunks[handle], -1);
    if (channel >= 0) {
        Mix_HaltChannel(channel);
        if (Mix_PlayChannel(channel, chunks[handle], -1) == -1) {
            return -1;
        }
    }
    if (resolvedChannel == -1) {
        return -1;
    }

    Mix_Volume(resolvedChannel, MIX_MAX_VOLUME * vol * masterVolume);

    Uint8 left = 255;
    Uint8 right = 255;
    if (pan < 0.0f) right = static_cast<Uint8>(255 * (1.0f + pan));
    else if (pan > 0.0f) left = static_cast<Uint8>(255 * (1.0f - pan));
    Mix_SetPanning(resolvedChannel, left, right);
    return resolvedChannel;
}

void AudioEngine::stopChannel(int channel, int fadeMs) {
    if (channel < 0) return;
    if (fadeMs > 0) {
        Mix_FadeOutChannel(channel, fadeMs);
    } else {
        Mix_HaltChannel(channel);
    }
}

int AudioEngine::loadMusic(const std::string& path) {
    // В документации ARCHITECTURE.md указано грузить музыку как WAV Chunk
    // во избежание signal 11 крашей OGG.
    return loadSFX(path);
}

void AudioEngine::playMusic(int handle, bool loop, int fadeMs) {
    if (chunks.find(handle) == chunks.end()) return;
    
    Mix_HaltChannel(musicChannel); // Stop previous
    
    if (fadeMs > 0) {
        Mix_FadeInChannel(musicChannel, chunks[handle], loop ? -1 : 0, fadeMs);
    } else {
        Mix_PlayChannel(musicChannel, chunks[handle], loop ? -1 : 0);
    }
    Mix_Volume(musicChannel, MIX_MAX_VOLUME * masterVolume);
}

void AudioEngine::stopMusic(int fadeMs) {
    if (fadeMs > 0) {
        Mix_FadeOutChannel(musicChannel, fadeMs);
    } else {
        Mix_HaltChannel(musicChannel);
    }
}

void AudioEngine::setMasterVolume(float vol) {
    masterVolume = vol;
    Mix_Volume(musicChannel, MIX_MAX_VOLUME * masterVolume);
}

void AudioEngine::update() {
    // Maintenance operations
}

std::string AudioEngine::resolveAudioPath(const std::string& path) const {
    if (fileExists(path)) return path;

    std::string normPath = normalizePath(path);
    std::string file = baseName(normPath);

    std::vector<std::string> relCandidates;
    appendCandidate(relCandidates, file);

    std::size_t posAudio = normPath.find("/audio/");
    if (posAudio != std::string::npos) {
        appendCandidate(relCandidates, normPath.substr(posAudio + 7));
    }
    if (normPath.rfind("audio/", 0) == 0) {
        appendCandidate(relCandidates, normPath.substr(6));
    }

    if (!file.empty()) {
        std::string withSpaces = file;
        std::replace(withSpaces.begin(), withSpaces.end(), '_', ' ');
        appendCandidate(relCandidates, withSpaces);

        auto itAlias = kAudioAliases.find(file);
        if (itAlias != kAudioAliases.end()) {
            for (const std::string& alias : itAlias->second) {
                appendCandidate(relCandidates, toLower(alias));
            }
        }
    }

    for (const std::string& rel : relCandidates) {
        if (rel.empty()) continue;
        if (!rel.empty() && rel[0] == '/' && fileExists(rel)) {
            return rel;
        }

        for (const char* root : kAudioRoots) {
            std::string candidate = std::string(root) + "/" + rel;
            if (fileExists(candidate)) return candidate;
        }
    }

    return {};
}
