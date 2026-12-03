#pragma once
// ─── AXAudioEngine ────────────────────────────────────────────────────────────
// Hardware DSP audio backend using sndcore2 (Cafe SDK AX layer, devkitPro WUT).
//
// Why not SDL_mixer?
// ──────────────────
//  SDL_mixer on Wii U runs its software mixer on CPU, which adds ~3-5% CPU load
//  per active channel.  At 32 channels that is significant on the 1.24 GHz
//  Espresso core.  sndcore2 routes all mixing to the embedded DSP inside the
//  Latte chip, leaving CPU entirely free.
//
// Architecture
// ────────────
//  • Sounds are decoded from WAV (PCM16 stereo/mono 44.1 kHz) into heap buffers.
//  • Each buffer is registered as an AX voice.
//  • SFX:   one-shot or short-loop voices, acquired from a priority pool.
//  • Music: two-voice streaming (double-buffered); a background OSThread on
//           Core 2 feeds the stream while Core 0 runs the game.
//
// AX native rate
// ──────────────
//  AX processes audio internally at 32 kHz.  The SRC (sample-rate converter)
//  built into each voice upsamples / downsamples transparently.  For 44.1 kHz
//  source material the SRC ratio is 44100.0 / 32000.0 = 1.378125.
//
// DCFlushRange / cache coherency
// ────────────────────────────────
//  The DSP accesses sample data via the Latte bus, bypassing the CPU L1/L2
//  cache.  All sample buffers must be DCFlushRange'd before being handed to AX.
//
// Public API surface matches the existing AudioEngine interface so callers
// (main.cpp, generated managers) require no changes.

#include <sndcore2/core.h>
#include <sndcore2/voice.h>
#include <sndcore2/device.h>
#include <coreinit/cache.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <coreinit/mutex.h>
#include "audio_bus_mixer.h"
#include "ax_low_pass.h"
#include "stream_slot_sync.h"
#include "wav_decoder.h"
#include <whb/log.h>

#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <malloc.h>
#include <atomic>
#include <deque>
#include <functional>
#include <vector>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <cmath>
#include <cctype>
#include <utility>
#include <optional>
#include <sys/stat.h>
#include <dirent.h>

// ─── Constants ────────────────────────────────────────────────────────────────
static constexpr uint32_t kAXNativeSampleRate   = 48000u;         // AX native rate (Hz)
static constexpr uint32_t kMaxSFXVoices         = 14u;            // simultaneous SFX (two AX voices per slot)
static constexpr uint32_t kMusicVoices          = 2u;             // L + R for streaming
static constexpr uint32_t kStreamThresholdBytes = 512u * 1024u;   // WAV data >= 512 KB streams from disk on Core 2
static constexpr uint32_t kMaxSFXStreamSlots    = 10u;            // simultaneous streaming SFX/music/ambience slots
static constexpr uint32_t kStreamHalfFrames     = 16384u;         // ~371 ms @ 44.1 kHz per half
static constexpr uint32_t kStreamRingFrames     = kStreamHalfFrames * 2u;
static constexpr uint32_t kMusicStreamBufSamples = kStreamHalfFrames;
static constexpr uint32_t kMusicStreamBufCount   = 2u;

static constexpr uint32_t kSFXPriority         = 30u;
static constexpr uint32_t kMusicPriority       = 10u;      // higher = higher prio

// AX full-scale volume in Q1.15 fixed-point: 0x8000 = 1.0
static constexpr uint16_t kAXFullVolume        = 0x8000u;

// ─── WAV sample buffer (in-RAM for short SFX, or stream descriptor for >=512KB) ──
struct WavBuffer {
    int16_t* data      = nullptr;  // deinterleaved L then R PCM16 (null when streamed)
    uint32_t channels  = 0;
    uint32_t sampleRate= 0;
    uint32_t numSamples= 0;        // per channel
    bool     valid     = false;
    bool     streamed  = false;    // true => stream from filePath on Core 2
    openbr_wav::WavInfo info{};
    std::string filePath;

    WavBuffer() = default;
    WavBuffer(const WavBuffer&) = delete;
    WavBuffer& operator=(const WavBuffer&) = delete;

    WavBuffer(WavBuffer&& other) noexcept {
        moveFrom(other);
    }

    WavBuffer& operator=(WavBuffer&& other) noexcept {
        if (this != &other) {
            free();
            moveFrom(other);
        }
        return *this;
    }

    ~WavBuffer() {
        free();
    }

    void free() {
        if (data) { std::free(data); data = nullptr; }
        channels = 0;
        sampleRate = 0;
        numSamples = 0;
        valid = false;
        streamed = false;
        info = {};
        filePath.clear();
    }

private:
    void moveFrom(WavBuffer& other) noexcept {
        data = other.data;
        channels = other.channels;
        sampleRate = other.sampleRate;
        numSamples = other.numSamples;
        valid = other.valid;
        streamed = other.streamed;
        info = other.info;
        filePath = std::move(other.filePath);

        other.data = nullptr;
        other.channels = 0;
        other.sampleRate = 0;
        other.numSamples = 0;
        other.valid = false;
        other.streamed = false;
        other.info = {};
    }
};

// Output routing for Wii U dual-screen local multiplayer:
//   Both    = TV + GamePad speakers (music, room ambience, gunshots, third-person world sounds)
//   TVOnly  = TV speakers only (Player 1 personal first-person / Burner Phone / defib / UI)
//   DRCOnly = GamePad speakers only (Player 2 personal first-person / Burner Phone / defib / UI)
enum class AudioRoute : uint8_t { Both = 0, TVOnly = 1, DRCOnly = 2 };

// ─── AX voice wrapper for a one-shot or looping SFX ─────────────────────────
struct SFXVoice {
    AXVoice* voiceL    = nullptr;
    AXVoice* voiceR    = nullptr;
    int ownerSpeaker = 0;
    int      handle    = -1;        // matches AudioEngine handle system
    int      streamSlot = -1;       // index in sfxStreams_, or -1 for in-RAM SFX
    int      bus       = 0;
    AudioRoute route   = AudioRoute::Both;
    bool     looping   = false;
    bool     isMusic   = false;
    bool     inUse     = false;
    bool     fadingOut = false;
    uint8_t  graceFrames = 0;       // prevent update() releasing voice before AX 3ms DSP latches PLAYING
    uint32_t fadeStartedMs = 0;
    uint32_t fadeDurationMs = 0;
    uint16_t baseVolL = 0;
    uint16_t baseVolR = 0;
    LowPassCoefficients filter;
};

// Translated GDScript represents each AudioStreamPlayer node as an
// AudioChannelHandle "speaker": a slot holding a current stream (SFX), pitch and
// volume. The transpiler maps `spk.play()`→g_audio->playChannel(spk),
// `spk.stream=…`→setStream, `spk.pitch_scale=…`→setPitch, `spk.volume_db=…`→
// setVolume. Handle 0 is the null speaker (no-op), matching the field default.
using AudioChannelHandle = int;

// A preloaded sound resource (Godot AudioStream / AudioStreamWAV). Carries the
// resolved sample path; setStream loads it on demand into the speaker's SFX.
struct AudioStream {
    std::string path;
    int sfx = -1;
    // Unset preserves the exported player setting. A script can explicitly
    // override AudioStreamOggVorbis.loop before assigning a new stream.
    std::optional<bool> loop;
};

// ─── AXAudioEngine ───────────────────────────────────────────────────────────
class AXAudioEngine {
    friend struct AudioRuntimeProbe;
public:
    bool init();
    void shutdown();

    // ── SFX API (matches AudioEngine) ────────────────────────────────────────
    int  loadSFX(const std::string& path);
    void playSFX(int handle, float vol = 1.0f, float pan = 0.0f,
                 float pitch = 1.0f, int bus = 0, float startOffset = 0, float endOffset = 0, AudioChannelHandle owner = 0, bool loop = false);
    int  playLoopingSFX(int handle, float vol = 1.0f, float pan = 0.0f,
                        float pitch = 1.0f,
                        int requestedChannel = -1, int bus = 0);
    void stopChannel(int channel, int fadeMs = 0);

    // ── Speaker API (translated AudioStreamPlayer nodes) ─────────────────────
    // Allocate a speaker slot (returns its handle, ≥1). Bound from the scene.
    AudioChannelHandle createSpeaker() {
        if (speakers_.empty()) speakers_.emplace_back();   // index 0 = null
        speakers_.emplace_back();
        return static_cast<AudioChannelHandle>(speakers_.size() - 1);
    }
    void setStream(AudioChannelHandle h, const std::string& path) {
        stopSpeaker(h);
        if (Speaker* s = speaker(h)) {
            s->streamPath = path;
            if (path.empty()) {
                s->sfx = -1;
            } else {
                auto it = pathMap_.find(path);
                s->sfx = (it != pathMap_.end()) ? it->second : -1;
            }
        }
    }
    void setStream(AudioChannelHandle h, const AudioStream* stream) {
        stopSpeaker(h);
        if (Speaker* s = speaker(h)) {
            s->streamPath = stream ? stream->path : "";
            if (stream && stream->loop.has_value()) s->looping = *stream->loop;
            if (!stream || stream->path.empty()) {
                s->sfx = -1;
            } else if (stream->sfx >= 0) {
                s->sfx = stream->sfx;
            } else {
                auto it = pathMap_.find(stream->path);
                s->sfx = (it != pathMap_.end()) ? it->second : -1;
            }
        }
    }
    void setPitch(AudioChannelHandle h, float pitch) {
        if (Speaker* s = speaker(h); s && s->pitch != pitch) { s->pitch = pitch; refreshSpeaker(h); }
    }
    // Property reads (e.g. SpeakerController caches originalVolumeDB/Pitch). Volume
    // is stored 0..1 linear; report it back as decibels to mirror Godot's volume_db.
    std::string getStreamPath(AudioChannelHandle h) {
        Speaker* source=speaker(h); return source ? source->streamPath : std::string{};
    }
    float getVolume(AudioChannelHandle h) {
        Speaker* s = speaker(h);
        if (!s || s->vol <= 0.0f) return -80.0f;
        return 20.0f * log10f(s->vol);
    }
    float getPitch(AudioChannelHandle h) {
        Speaker* s = speaker(h);
        return s ? s->pitch : 1.0f;
    }
    void setVolume(AudioChannelHandle h, float volDb) {
        // GDScript volume_db (decibels, 0 = unity); convert to a 0..1 linear gain.
        if (Speaker* s = speaker(h)) {
            const float nextVol = (volDb <= -60.0f) ? 0.0f : powf(10.0f, volDb / 20.0f);
            if (std::fabs(s->vol - nextVol) < 1e-6f) return;
            s->vol = nextVol;
            refreshSpeaker(h);
        }
    }
    void configureSpeakerPlayback(AudioChannelHandle h, bool looping, int polyphony) {
        if (Speaker* source=speaker(h)) { source->looping=looping; source->maxPolyphony=std::max(1,polyphony); }
    }
    int activeVoicesOnBus(int bus) const {
        int count=0; for(const auto& voice:sfxPool_) if(voice.inUse && voice.bus==bus) ++count; return count;
    }
    int getSpeakerBus(AudioChannelHandle h) { Speaker* source=speaker(h); return source ? source->bus : -1; }
    bool isSpeakerPlaying(AudioChannelHandle h) const {
        for (const auto& voice : sfxPool_)
            if (voice.inUse && voice.ownerSpeaker == h) return true;
        return false;
    }
    void setSpeakerBus(AudioChannelHandle h, const std::string& name) {
        if (Speaker* item = speaker(h)) item->bus = busMixer_.index(name);
    }
    void setSpeakerRoute(AudioChannelHandle h, AudioRoute route) {
        if (Speaker* item = speaker(h); item && item->route != route) {
            item->route = route;
            refreshSpeaker(h);
        }
    }
    // Per-device gain (0 = TV, 1 = DRC/GamePad) for independent death mute/revive fade in 2P dual-screen.
    void setDeviceGain(int deviceIdx, float gain) {
        const float clamped = std::clamp(gain, 0.0f, 1.0f);
        float& dst = (deviceIdx == 1) ? drcDeviceGain_ : tvDeviceGain_;
        if (std::fabs(dst - clamped) > 0.001f) {
            dst = clamped;
            busMixDirty_ = true;
        }
    }
    void resetDeviceGains() {
        if (tvDeviceGain_ != 1.0f || drcDeviceGain_ != 1.0f) {
            tvDeviceGain_ = 1.0f;
            drcDeviceGain_ = 1.0f;
            busMixDirty_ = true;
        }
    }
    void playChannel(AudioChannelHandle h) {
        if (Speaker* s = speaker(h)) {
            if (s->sfx < 0 && !s->streamPath.empty()) {
                s->sfx = loadSFX(s->streamPath);
            }
            if (s->sfx < 0) return;
            int count=0; int first=-1;
            for(int i=0;i<static_cast<int>(kMaxSFXVoices);++i) if(sfxPool_[i].inUse && sfxPool_[i].ownerSpeaker==h) { ++count; if(first<0) first=i; }
            if(count>=s->maxPolyphony && first>=0) stopChannel(first);
            playSFX(s->sfx,s->vol,0.0f,s->pitch,s->bus,0,0,h,s->looping);
        }
    }
    // Godot AudioStreamPlayer.stop(): silence whatever this speaker is playing.
    // The speaker doesn't own a fixed voice, so stop every active SFX voice that
    // is currently playing this speaker's sfx buffer.
    void stopSpeaker(AudioChannelHandle h) {
        Speaker* s = speaker(h);
        if (!s || s->sfx < 0) return;
        for (uint32_t i = 0; i < kMaxSFXVoices; ++i) {
            if (sfxPool_[i].inUse && sfxPool_[i].ownerSpeaker == h) stopChannel((int)i);
        }
    }

    // ── Music streaming API ───────────────────────────────────────────────────
    int  loadMusic(const std::string& path);
    void playMusic(int handle, bool loop = true, int fadeMs = 0);
    void stopMusic(int fadeMs = 0);

    // ── Global volume ─────────────────────────────────────────────────────────
    void setMasterVolume(float vol);

    bool configureBuses(const std::vector<AudioBusDefinition>& definitions) {
        if (!busMixer_.configure(definitions)) return false;
        musicBusMask_ = 0u;
        const int musicIdx = busMixer_.index("music");
        if (musicIdx >= 0 && musicIdx < 32) musicBusMask_ |= (1u << musicIdx);
        const int musicSecIdx = busMixer_.index("music_secondary");
        if (musicSecIdx >= 0 && musicSecIdx < 32) musicBusMask_ |= (1u << musicSecIdx);
        busMixDirty_ = true;
        return true;
    }
    void configureLowPass(const std::vector<AudioLowPassDefinition>& filters) {
        lowPass_.configure(filters);
    }
    AudioLowPassEffect* getBusEffect(int bus, int slot) { return lowPass_.get(bus, slot); }
    int getBusCount() const { return busMixer_.count(); }
    int getBusIndex(const std::string& name) const { return busMixer_.index(name); }
    float getBusVolumeDb(int bus) const { return busMixer_.volumeDb(bus); }
    bool isBusMuted(int bus) const { return busMixer_.muted(bus); }
    void setBusVolumeDb(int bus, float db) { busMixDirty_ |= busMixer_.setVolumeDb(bus, db); }
    void setBusMute(int bus, bool muted) { busMixDirty_ |= busMixer_.setMute(bus, muted); }

    // ── Per-frame update (call once per game loop) ────────────────────────────
    // Handles fade-out and releases finished voices back to the pool.
    void update();

    // Mark all currently loaded sample buffers as persistent across scene switches.
    void pinCurrentBuffers() {
        for (const auto& kv : buffers_) {
            persistentHandles_.insert(kv.first);
        }
    }

    // Stop scene voices and free all non-persistent PCM buffers on scene switch.
    void releaseSceneBuffers();

    // Queue scene WAV paths for non-blocking background preload on Core 2
    // (short SFX < 512 KB decoded into RAM; long WAVs >= 512 KB indexed as streams).
    void queueBackgroundPreload(const std::vector<std::string>& paths);

private:
    bool initialized_ = false;
    AudioBusMixer busMixer_;
    uint32_t musicBusMask_ = 0u;
    bool isMusicBus(int bus) const {
        return bus >= 0 && bus < 32 && ((musicBusMask_ & (1u << bus)) != 0u);
    }
    AudioLowPassBank lowPass_;
    bool busMixDirty_ = false;

    // ── Speaker slots (translated AudioStreamPlayer nodes) ────────────────────
    struct Speaker { std::string streamPath; bool looping=false; int maxPolyphony=1; int sfx = -1; float pitch = 1.0f; float vol = 1.0f; int bus = 0; AudioRoute route = AudioRoute::Both; };
    float tvDeviceGain_ = 1.0f;
    float drcDeviceGain_ = 1.0f;
    std::vector<Speaker> speakers_{1};   // index 0 = null speaker (no-op)
    void refreshSpeaker(AudioChannelHandle handle);
    Speaker* speaker(AudioChannelHandle h) {
        return (h > 0 && h < static_cast<int>(speakers_.size())) ? &speakers_[h] : nullptr;
    }

    // ── Sample library ────────────────────────────────────────────────────────
    std::unordered_map<int, WavBuffer>         buffers_;     // handle → WavBuffer
    std::unordered_map<std::string, int>       pathMap_;     // path   → handle
    std::unordered_set<int>                    persistentHandles_;
    std::vector<void*>                         bankGuardAllocs_; // blocks straddling 512 MiB AX bank boundaries
    int                                         nextHandle_ = 1;

    // ── SFX voice pool ────────────────────────────────────────────────────────
    SFXVoice        sfxPool_[kMaxSFXVoices];
    uint32_t        nextVoiceHint_  = 0;
    float           masterVolume_   = 1.0f;

    // Anti-spam: minimum milliseconds between identical SFX plays
    std::unordered_map<int, uint32_t> lastPlayMs_;
    static constexpr uint32_t kMinIntervalMs = 50u;

    // ── Music streaming state ─────────────────────────────────────────────────
    int       musicHandle_       = -1;
    bool      musicLoop_         = true;
    float     musicVolume_       = 1.0f;
    AXVoice*  musicVoiceL_       = nullptr;
    AXVoice*  musicVoiceR_       = nullptr;
    LowPassCoefficients musicFilter_;

    // Fade state in wall-clock milliseconds, independent of the render FPS
    bool      musicFading_       = false;
    uint32_t  musicFadeStartedMs_   = 0;
    uint32_t  musicFadeDurationMs_    = 0;
    bool      musicFadeOut_      = false; // true=fade out, false=fade in

    // ── Helpers ───────────────────────────────────────────────────────────────
    std::string resolveAudioPath(const std::string& path) const;

    // Returns true and fills *buf on success.
    bool loadWAV(const std::string& path, WavBuffer& buf);

    static bool crossesAXBankBoundary(const void* ptr, uint32_t sizeBytes) {
        if (!ptr || sizeBytes == 0) return false;
        const uintptr_t start = reinterpret_cast<uintptr_t>(ptr);
        const uintptr_t end   = start + static_cast<uintptr_t>(sizeBytes) - 1u;
        return (start >> 29) != (end >> 29);
    }

    int16_t* allocAXSampleBuffer(uint32_t allocSize) {
        for (int attempt = 0; attempt < 8; ++attempt) {
            void* p = memalign(32, allocSize);
            if (!p) return nullptr;
            if (!crossesAXBankBoundary(p, allocSize)) {
                return static_cast<int16_t*>(p);
            }
            // Hold straddling block so the next allocation lands past the 512 MiB boundary.
            WHBLogPrintf("AXAudioEngine: skipping 512MiB-straddling alloc %p (%u bytes)", p, allocSize);
            bankGuardAllocs_.push_back(p);
        }
        return nullptr;
    }

    // Convert volume [0,1] to AX Q1.15 fixed-point (0x0000–0x8000)
    static uint16_t floatToAXVolume(float v) {
        const float limited = std::isnan(v) ? 0.f : std::clamp(v, 0.f, 1.f);
        return static_cast<uint16_t>(limited * static_cast<float>(kAXFullVolume));
    }

    static uint16_t scaleMix(uint16_t volume, float gain) {
        return floatToAXVolume(static_cast<float>(volume) / kAXFullVolume * gain);
    }

    // Pan: -1.0 (full left) … +1.0 (full right)
    static void computePanVolumes(float pan, float masterVol,
                                   float sfxVol,
                                   uint16_t& outL, uint16_t& outR) {
        float l = masterVol * sfxVol;
        float r = masterVol * sfxVol;
        if (pan < 0.0f)      r *= (1.0f + pan);
        else if (pan > 0.0f) l *= (1.0f - pan);
        outL = floatToAXVolume(l);
        outR = floatToAXVolume(r);
    }

    LowPassCoefficients filterForBus(int bus) {
        if (bus < 0 || bus >= busMixer_.count()) bus = 0;
        for (; bus >= 0; bus = busMixer_.parent(bus)) {
            const auto filter = lowPass_.coefficients(bus, kAXNativeSampleRate);
            if (filter.enabled) return filter;
        }
        return {};
    }

    void updateVoiceFilters(AXVoice* left, AXVoice* right, LowPassCoefficients& previous, int bus) {
        if (!left && !right) return;
        const auto updated = filterForBus(bus);
        if (previous == updated) return;
        for (AXVoice* voice : {left, right}) {
            if (!voice) continue;
            AXVoiceBegin(voice);
            applyVoiceLowPass(voice, updated, previous.enabled != updated.enabled);
            AXVoiceEnd(voice);
        }
        previous = updated;
    }

    // Set up an AX voice for PCM16 data in the WavBuffer.
    // voiceIdx is a SFX slot index (voice pool index).
    void configureVoice(AXVoice* v, const WavBuffer& buf,
                        uint32_t channelSel,  // 0 = left/mono, 1 = right
                        uint16_t volL, uint16_t volR,
                        bool loop, float pitch, const LowPassCoefficients& filter, float startOffset = 0, float endOffset = 0,
                        AudioRoute route = AudioRoute::Both);

    // Acquire a free SFX voice from the pool (evicts lowest-priority if full).
    SFXVoice* acquireSFXVoice(int handle);

    // Release a finished SFX voice back to the pool.
    static void releaseSFXVoice(SFXVoice* v);
    void applyVoiceMix(AXVoice* voice, uint16_t volL, uint16_t volR, AudioRoute route = AudioRoute::Both) const;

    // ── Core 2 audio streaming & background SFX preload ───────────────────────
    struct StreamSlot {
        int16_t* ringBuf       = nullptr; // 2 * kStreamRingFrames PCM16 (L then R)
        FILE*    fp            = nullptr;
        openbr_wav::WavInfo wavInfo{};
        openbr_wav::WavDecodeCache decodeCache;
        uint32_t totalFrames   = 0;
        uint32_t readFrame     = 0;
        uint32_t startFrame    = 0;
        uint32_t endFrame      = 0;
        uint16_t channels      = 2;
        bool     looping       = false;
        bool     isMusic       = false;
        int      sfxVoiceIdx   = -1;      // linked sfxPool_ index, or -1 for music
        int      lastDispatchedHalf = 1;
        bool     eofEntered    = false;
        openbr_audio::StreamSlotSync sync;
        std::atomic<bool> eofReached{false};
        std::atomic<int>  eofHalf{-1};
    };
    struct PreloadItem {
        std::string reqPath;
        std::string resolvedPath;
        uint32_t    gen = 0;
        WavBuffer   wav;
    };

    StreamSlot   sfxStreams_[kMaxSFXStreamSlots];
    StreamSlot   musicStream_;
    uint32_t     nextStreamHint_ = 0;

    static constexpr uint32_t kWorkerStackSize = 32u * 1024u;
    OSThread     workerThread_{};
    uint8_t*     workerStack_ = nullptr;
    bool         workerRunning_ = false;
    std::atomic<bool> workerStop_{false};
    OSMutex      preloadMutex_{};
    uint32_t     preloadGen_ = 1;
    std::deque<std::pair<std::string, std::string>> preloadPending_; // (reqPath, resolvedPath)
    std::deque<PreloadItem> preloadReady_;
    std::unordered_set<std::string> preloadQueuedPaths_;

    // Path search roots & O(1) lowercase file index (populated once in init())
    std::vector<std::string> audioRoots_;
    std::unordered_map<std::string, std::string> audioFileIndex_;

    void buildAudioFileIndex();
    static int32_t audioWorkerEntry(int32_t argc, const char** argv);
    void runAudioWorker();
    static void fillStreamHalf(StreamSlot& st, int halfIdx, uint8_t* scratch, size_t scratchBytes);
    bool startStreamSlot(StreamSlot& st, const WavBuffer& buf, bool loop, float startOffset, float endOffset);
    void stopStreamSlot(StreamSlot& st);
    int  acquireStreamSlot(int sfxVoiceIdx);
    void configureStreamVoice(AXVoice* v, int16_t* ringBuf, uint32_t channelSel,
                              uint32_t sampleRate, uint16_t volL, uint16_t volR,
                              float pitch, const LowPassCoefficients& filter, AudioRoute route);
    bool loadWAVStandalone(const std::string& path, WavBuffer& buf, bool allowStreamMeta);
    void pumpStreamsAndPreload();

    // OS timer helper (milliseconds since boot)
    static uint32_t ticksToMs(uint64_t ticks);
    static uint32_t nowMs();
};

// ─── Implementation ───────────────────────────────────────────────────────────

inline bool AXAudioEngine::init() {
    if (initialized_) return true;

    // Use 48 kHz so the original music filter sweeps up to 20 kHz fit below Nyquist.
    AXInitParams axParams = {};
    axParams.renderer   = AX_INIT_RENDERER_48KHZ;
    axParams.pipeline   = AX_INIT_PIPELINE_SINGLE;
    AXInitWithParams(&axParams);

    // Pre-acquire all AX voices once during init while DSP is idle and point every
    // voice's initial offsets at a valid zeroed PCM buffer so offsets.data is NEVER null.
    alignas(32) static int16_t kSilentPCM[64] = {};
    DCFlushRange(kSilentPCM, sizeof(kSilentPCM));
    auto initSilentVoice = [&](AXVoice* v) {
        if (!v) return;
        AXVoiceBegin(v);
        AXSetVoiceState(v, AX_VOICE_STATE_STOPPED);
        AXSetVoiceType(v, AX_VOICE_TYPE_UNKNOWN);
        AXVoiceOffsets z = {};
        z.dataType = AX_VOICE_FORMAT_LPCM16;
        z.loopingEnabled = AX_VOICE_LOOP_DISABLED;
        z.loopOffset = 0;
        z.endOffset = 31;
        z.currentOffset = 0;
        z.data = kSilentPCM;
        AXSetVoiceOffsets(v, &z);
        AXVoiceEnd(v);
    };
    for (uint32_t i = 0; i < kMaxSFXVoices; ++i) {
        sfxPool_[i] = {};
        sfxPool_[i].voiceL = AXAcquireVoice(kSFXPriority, nullptr, nullptr);
        sfxPool_[i].voiceR = AXAcquireVoice(kSFXPriority, nullptr, nullptr);
        initSilentVoice(sfxPool_[i].voiceL);
        initSilentVoice(sfxPool_[i].voiceR);
    }
    musicVoiceL_ = AXAcquireVoice(kMusicPriority, nullptr, nullptr);
    musicVoiceR_ = AXAcquireVoice(kMusicPriority, nullptr, nullptr);
    initSilentVoice(musicVoiceL_);
    initSilentVoice(musicVoiceR_);

    // Standard audio content paths — probe once at init and keep only existing directories
    // so resolveAudioPath never wastes FSA syscalls probing non-existent dev roots.
    static const char* kCandidateRoots[] = {
        "/vol/content/assets/audio",
        "/vol/content/audio",
        "/vol/content/content/assets/audio",
        "/vol/content/content/audio",
        "content/assets/audio",
        "content/audio",
        "ports/wiiu/content/assets/audio",
        "ports/wiiu/content/audio",
        "ports/wiiu/build/title/OpenBuckshotRoulette_WiiU/content/assets/audio",
        "ports/wiiu/build/title/OpenBuckshotRoulette_WiiU/content/audio",
    };
    audioRoots_.clear();
    for (const char* root : kCandidateRoots) {
        struct stat st{};
        if (::stat(root, &st) == 0 && S_ISDIR(st.st_mode)) {
            audioRoots_.emplace_back(root);
        }
    }
    if (audioRoots_.empty()) {
        audioRoots_.emplace_back("/vol/content/assets/audio");
    }

    buildAudioFileIndex();

    OSInitMutex(&preloadMutex_);
    const uint32_t ringBytes = (2u * kStreamRingFrames * sizeof(int16_t) + 64u + 31u) & ~31u;
    auto initRing = [&](StreamSlot& st) {
        st.ringBuf = allocAXSampleBuffer(ringBytes);
        if (st.ringBuf) {
            std::memset(st.ringBuf, 0, ringBytes);
            DCFlushRange(st.ringBuf, ringBytes);
        }
    };
    initRing(musicStream_);
    for (uint32_t i = 0; i < kMaxSFXStreamSlots; ++i) {
        initRing(sfxStreams_[i]);
    }

    workerStop_.store(false, std::memory_order_release);
    workerStack_ = static_cast<uint8_t*>(memalign(16, kWorkerStackSize));
    if (workerStack_) {
        if (OSCreateThread(&workerThread_, audioWorkerEntry, 0, reinterpret_cast<char*>(this),
                           workerStack_ + kWorkerStackSize, kWorkerStackSize, 18,
                           OS_THREAD_ATTRIB_AFFINITY_CPU2)) {
            OSSetThreadName(&workerThread_, "OpenBR-AudioC2");
            OSResumeThread(&workerThread_);
            workerRunning_ = true;
        } else {
            std::free(workerStack_);
            workerStack_ = nullptr;
        }
    }

    initialized_ = true;
    WHBLogPrintf("AXAudioEngine: initialised (48 kHz DSP, %u SFX voices, %u+1 C2 streams, %zu indexed files)",
                 kMaxSFXVoices, kMaxSFXStreamSlots, audioFileIndex_.size());
    return true;
}

inline void AXAudioEngine::shutdown() {
    if (!initialized_) return;

    // Signal the Core 2 audio worker to stop FIRST and drop queued preloads so
    // it finishes immediately instead of starting new WAV loads during exit.
    workerStop_.store(true, std::memory_order_release);
    OSLockMutex(&preloadMutex_);
    ++preloadGen_;
    preloadPending_.clear();
    preloadReady_.clear();
    preloadQueuedPaths_.clear();
    OSUnlockMutex(&preloadMutex_);

    // Stop and release all voices & streams before joining worker
    stopMusic(0);
    for (uint32_t i = 0; i < kMaxSFXVoices; ++i) {
        if (sfxPool_[i].inUse) stopChannel(static_cast<int>(i), 0);
    }
    stopStreamSlot(musicStream_);
    for (uint32_t i = 0; i < kMaxSFXStreamSlots; ++i) {
        stopStreamSlot(sfxStreams_[i]);
    }

    if (workerRunning_) {
        OSJoinThread(&workerThread_, nullptr);
        workerRunning_ = false;
    }
    if (workerStack_) {
        std::free(workerStack_);
        workerStack_ = nullptr;
    }

    OSLockMutex(&preloadMutex_);
    preloadPending_.clear();
    preloadReady_.clear();
    preloadQueuedPaths_.clear();
    OSUnlockMutex(&preloadMutex_);

    if (musicVoiceL_) { AXFreeVoice(musicVoiceL_); musicVoiceL_ = nullptr; }
    if (musicVoiceR_) { AXFreeVoice(musicVoiceR_); musicVoiceR_ = nullptr; }
    for (uint32_t i = 0; i < kMaxSFXVoices; ++i) {
        if (sfxPool_[i].voiceL) {
            AXFreeVoice(sfxPool_[i].voiceL);
        }
        if (sfxPool_[i].voiceR) {
            AXFreeVoice(sfxPool_[i].voiceR);
        }
        sfxPool_[i] = {};
    }

    // Free streaming ring buffers
    if (musicStream_.ringBuf) { std::free(musicStream_.ringBuf); musicStream_.ringBuf = nullptr; }
    for (uint32_t i = 0; i < kMaxSFXStreamSlots; ++i) {
        if (sfxStreams_[i].ringBuf) { std::free(sfxStreams_[i].ringBuf); sfxStreams_[i].ringBuf = nullptr; }
    }

    // Free sample buffers
    for (auto& kv : buffers_) kv.second.free();
    buffers_.clear();
    pathMap_.clear();
    audioFileIndex_.clear();
    for (void* p : bankGuardAllocs_) std::free(p);
    bankGuardAllocs_.clear();

    AXQuit();
    initialized_ = false;
}

inline void AXAudioEngine::releaseSceneBuffers() {
    if (!initialized_) return;
    OSLockMutex(&preloadMutex_);
    ++preloadGen_;
    preloadPending_.clear();
    preloadReady_.clear();
    preloadQueuedPaths_.clear();
    OSUnlockMutex(&preloadMutex_);

    bool stoppedAny = false;
    if (musicHandle_ >= 0 && persistentHandles_.count(musicHandle_) == 0) {
        stopMusic(0);
        stoppedAny = true;
    }
    for (uint32_t i = 0; i < kMaxSFXVoices; ++i) {
        SFXVoice& s = sfxPool_[i];
        if (!s.inUse) continue;
        const bool keepVoice = (s.ownerSpeaker == 0 && persistentHandles_.count(s.handle) != 0);
        if (!keepVoice) {
            stopChannel(static_cast<int>(i), 0);
            stoppedAny = true;
        }
    }
    if (stoppedAny) {
        // AX DSP runs on a 3 ms hardware frame; wait 6 ms so every stopped voice
        // has finished DMA before freeing its PCM sample buffer.
        OSSleepTicks(OSMillisecondsToTicks(6));
    }
    speakers_.resize(1); // preserve index 0 null speaker

    size_t freedCount = 0;
    size_t freedBytes = 0;
    for (auto it = buffers_.begin(); it != buffers_.end();) {
        if (persistentHandles_.count(it->first) != 0) {
            ++it;
            continue;
        }
        if (!it->second.streamed) {
            freedBytes += static_cast<size_t>(it->second.channels) * it->second.numSamples * sizeof(int16_t);
        }
        it->second.free();
        it = buffers_.erase(it);
        ++freedCount;
    }
    for (auto it = pathMap_.begin(); it != pathMap_.end();) {
        if (it->second >= 0 && persistentHandles_.count(it->second) != 0) {
            ++it;
        } else {
            it = pathMap_.erase(it);
        }
    }
    for (auto it = lastPlayMs_.begin(); it != lastPlayMs_.end();) {
        if (persistentHandles_.count(it->first) != 0) {
            ++it;
        } else {
            it = lastPlayMs_.erase(it);
        }
    }
    for (void* p : bankGuardAllocs_) std::free(p);
    bankGuardAllocs_.clear();
    WHBLogPrintf("[AXAudioEngine] releaseSceneBuffers freed=%zu kept=%zu mb=%.2f",
                 freedCount, buffers_.size(), freedBytes / 1048576.0);
}

// ── O(1) audio directory index & Core 2 streaming worker ──────────────────────
inline void AXAudioEngine::buildAudioFileIndex() {
    audioFileIndex_.clear();
    auto toLowerCopy = [](std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return s;
    };
    std::function<void(const std::string&, const std::string&)> scanDir =
        [&](const std::string& dir, const std::string& relPrefix) {
            DIR* dp = ::opendir(dir.c_str());
            if (!dp) return;
            while (struct dirent* ent = ::readdir(dp)) {
                const char* name = ent->d_name;
                if (!name || name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'))) continue;
                const std::string full = dir + "/" + name;
                const std::string rel = relPrefix.empty() ? std::string(name) : (relPrefix + "/" + name);
                struct stat st{};
                if (::stat(full.c_str(), &st) != 0) continue;
                if (S_ISDIR(st.st_mode)) {
                    scanDir(full, rel);
                } else {
                    const std::string lowRel = toLowerCopy(rel);
                    const std::string lowBase = toLowerCopy(name);
                    audioFileIndex_.try_emplace(lowRel, full);
                    audioFileIndex_.try_emplace(lowBase, full);
                }
            }
            ::closedir(dp);
        };
    for (const std::string& root : audioRoots_) {
        scanDir(root, "");
    }
}

inline void AXAudioEngine::fillStreamHalf(StreamSlot& st, int halfIdx, uint8_t* scratch, size_t scratchBytes) {
    if (!st.ringBuf || !st.fp || halfIdx < 0 || halfIdx > 1) return;
    int16_t* dstL = st.ringBuf + static_cast<uint32_t>(halfIdx) * kStreamHalfFrames;
    int16_t* dstR = (st.channels == 2)
        ? (st.ringBuf + kStreamRingFrames + static_cast<uint32_t>(halfIdx) * kStreamHalfFrames)
        : dstL;

    uint32_t written = 0;
    while (written < kStreamHalfFrames) {
        if (st.readFrame >= st.endFrame) {
            if (st.looping && st.endFrame > st.startFrame) {
                st.readFrame = st.startFrame;
            } else {
                const uint32_t rem = kStreamHalfFrames - written;
                std::memset(dstL + written, 0, rem * sizeof(int16_t));
                if (st.channels == 2) std::memset(dstR + written, 0, rem * sizeof(int16_t));
                st.eofHalf.store(halfIdx, std::memory_order_relaxed);
                st.eofReached.store(true, std::memory_order_release);
                break;
            }
        }
        const uint32_t avail = st.endFrame - st.readFrame;
        const uint32_t todo = std::min(kStreamHalfFrames - written, avail);
        openbr_wav::decodeWavFramesAt(st.fp, st.wavInfo, st.readFrame, todo,
                                      dstL + written, dstR + written,
                                      scratch, scratchBytes, &st.decodeCache);
        st.readFrame += todo;
        written += todo;
    }

    DCFlushRange(dstL, kStreamHalfFrames * sizeof(int16_t));
    if (st.channels == 2) {
        DCFlushRange(dstR, kStreamHalfFrames * sizeof(int16_t));
    }
}

inline int32_t AXAudioEngine::audioWorkerEntry(int32_t /*argc*/, const char** argv) {
    auto* engine = reinterpret_cast<AXAudioEngine*>(argv);
    if (engine) engine->runAudioWorker();
    return 0;
}

inline void AXAudioEngine::runAudioWorker() {
    std::vector<uint8_t> scratch(65536u);
    auto serviceSlot = [&](StreamSlot& st) -> bool {
        openbr_audio::StreamSlotSync::ClaimedWork work;
        if (!st.sync.tryClaimWork(work)) return false;
        fillStreamHalf(st, work.half, scratch.data(), scratch.size());
        st.sync.finishWork(work.generation);
        return true;
    };

    while (!workerStop_.load(std::memory_order_acquire)) {
        bool didWork = false;
        didWork |= serviceSlot(musicStream_);
        for (uint32_t i = 0; i < kMaxSFXStreamSlots; ++i) {
            didWork |= serviceSlot(sfxStreams_[i]);
        }
        if (!didWork) {
            std::pair<std::string, std::string> job;
            uint32_t gen = 0;
            bool hasJob = false;
            OSLockMutex(&preloadMutex_);
            if (!preloadPending_.empty()) {
                job = std::move(preloadPending_.front());
                preloadPending_.pop_front();
                gen = preloadGen_;
                hasJob = true;
            }
            OSUnlockMutex(&preloadMutex_);
            if (hasJob) {
                WavBuffer wav;
                if (loadWAVStandalone(job.second, wav, true)) {
                    OSLockMutex(&preloadMutex_);
                    if (gen == preloadGen_) {
                        preloadReady_.push_back({std::move(job.first), std::move(job.second), gen, std::move(wav)});
                    }
                    OSUnlockMutex(&preloadMutex_);
                }
                didWork = true;
            }
        }
        if (!didWork) {
            OSSleepTicks(OSMillisecondsToTicks(12));
        }
    }
}

inline bool AXAudioEngine::loadWAVStandalone(const std::string& path, WavBuffer& buf, bool allowStreamMeta) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return false;

    openbr_wav::WavInfo info;
    if (!openbr_wav::parseWavHeader(fp, info)) {
        std::fclose(fp);
        return false;
    }

    const uint32_t totalSamples = info.totalSamples;
    const uint64_t decodedPcmBytes = static_cast<uint64_t>(totalSamples) * info.channels * sizeof(int16_t);
    if (allowStreamMeta && decodedPcmBytes >= kStreamThresholdBytes && workerRunning_) {
        std::fclose(fp);
        buf.data          = nullptr;
        buf.channels      = info.channels;
        buf.sampleRate    = info.sampleRate;
        buf.numSamples    = totalSamples;
        buf.valid         = true;
        buf.streamed      = true;
        buf.info          = info;
        buf.filePath      = path;
        return true;
    }

    const uint32_t bufSize = static_cast<uint32_t>(decodedPcmBytes);
    const uint32_t allocSize = (bufSize + 64u + 31u) & ~31u;
    int16_t* pcm = static_cast<int16_t*>(memalign(32, allocSize));
    if (!pcm || crossesAXBankBoundary(pcm, allocSize)) {
        if (pcm) std::free(pcm);
        std::fclose(fp);
        return false;
    }
    std::memset(reinterpret_cast<uint8_t*>(pcm) + bufSize, 0, allocSize - bufSize);

    std::vector<uint8_t> chunk(65536u);
    int16_t* dstL = pcm;
    int16_t* dstR = (info.channels == 2) ? (pcm + totalSamples) : pcm;
    openbr_wav::decodeWavFramesAt(fp, info, 0u, totalSamples, dstL, dstR, chunk.data(), chunk.size(), nullptr);
    std::fclose(fp);

    DCFlushRange(pcm, allocSize);

    buf.data          = pcm;
    buf.channels      = info.channels;
    buf.sampleRate    = info.sampleRate;
    buf.numSamples    = totalSamples;
    buf.valid         = true;
    buf.streamed      = false;
    buf.info          = info;
    buf.filePath      = path;
    return true;
}

// ── WAV loader (PCM8/PCM16 + 4-bit IMA-ADPCM, mono/stereo) ────────────────────
inline bool AXAudioEngine::loadWAV(const std::string& path, WavBuffer& buf) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return false;

    openbr_wav::WavInfo info;
    if (!openbr_wav::parseWavHeader(fp, info)) {
        std::fclose(fp);
        return false;
    }

    const uint32_t totalSamples = info.totalSamples;
    const uint64_t decodedPcmBytes = static_cast<uint64_t>(totalSamples) * info.channels * sizeof(int16_t);

    // Large WAVs (>= 512 KB decoded PCM: music, ambience, long effects) stream from disk on Core 2
    // via pre-allocated 2x16384-frame ring buffers — eliminating 1-5.9s main-thread freezes.
    if (decodedPcmBytes >= kStreamThresholdBytes && workerRunning_ && musicStream_.ringBuf) {
        std::fclose(fp);
        buf.data          = nullptr;
        buf.channels      = info.channels;
        buf.sampleRate    = info.sampleRate;
        buf.numSamples    = totalSamples;
        buf.valid         = true;
        buf.streamed      = true;
        buf.info          = info;
        buf.filePath      = path;
        return true;
    }

    const uint32_t bufSize = static_cast<uint32_t>(decodedPcmBytes);
    const uint32_t allocSize = (bufSize + 64u + 31u) & ~31u;
    int16_t* pcm = allocAXSampleBuffer(allocSize);
    if (!pcm) { std::fclose(fp); return false; }
    std::memset(reinterpret_cast<uint8_t*>(pcm) + bufSize, 0, allocSize - bufSize);

    std::vector<uint8_t> chunk(65536u);
    int16_t* dstL = pcm;
    int16_t* dstR = (info.channels == 2) ? (pcm + totalSamples) : pcm;
    openbr_wav::decodeWavFramesAt(fp, info, 0u, totalSamples, dstL, dstR, chunk.data(), chunk.size(), nullptr);
    std::fclose(fp);

    DCFlushRange(pcm, allocSize);

    buf.data          = pcm;
    buf.channels      = info.channels;
    buf.sampleRate    = info.sampleRate;
    buf.numSamples    = totalSamples;
    buf.valid         = true;
    buf.streamed      = false;
    buf.info          = info;
    buf.filePath      = path;
    return true;
}

inline void AXAudioEngine::queueBackgroundPreload(const std::vector<std::string>& paths) {
    if (!initialized_ || !workerRunning_) return;
    std::vector<std::pair<std::string, std::string>> toQueue;
    toQueue.reserve(paths.size());
    for (const std::string& p : paths) {
        if (p.empty() || pathMap_.find(p) != pathMap_.end()) continue;
        std::string resolved = resolveAudioPath(p);
        if (resolved.empty() || pathMap_.find(resolved) != pathMap_.end()) continue;
        toQueue.emplace_back(p, std::move(resolved));
    }
    if (toQueue.empty()) return;
    OSLockMutex(&preloadMutex_);
    for (auto& item : toQueue) {
        if (preloadQueuedPaths_.insert(item.second).second) {
            preloadPending_.push_back(std::move(item));
        }
    }
    OSUnlockMutex(&preloadMutex_);
}

inline std::string AXAudioEngine::resolveAudioPath(const std::string& path) const {
    auto fileExistsLocal = [](const std::string& candidate) {
        struct stat st{};
        return ::stat(candidate.c_str(), &st) == 0 && !S_ISDIR(st.st_mode);
    };

    auto normalize = [](std::string value) {
        std::replace(value.begin(), value.end(), '\\', '/');
        while (true) {
            const std::size_t pos = value.find("//");
            if (pos == std::string::npos) break;
            value.erase(pos, 1);
        }
        std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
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

    auto appendWavVariant = [&](std::vector<std::string>& out, const std::string& value) {
        appendUnique(out, value);
        const std::size_t dot = value.find_last_of('.');
        if (dot != std::string::npos) {
            appendUnique(out, value.substr(0, dot) + ".wav");
        }
    };

    if (fileExistsLocal(path)) return path;

    const std::string normPath = normalize(path);
    const std::string file = basename(normPath);

    std::vector<std::string> relCandidates;
    appendWavVariant(relCandidates, file);

    const std::string resPrefix = "res://";
    if (normPath.rfind(resPrefix, 0) == 0) {
        appendWavVariant(relCandidates, normPath.substr(resPrefix.size()));
    } else if (!normPath.empty() && normPath != file) {
        appendWavVariant(relCandidates, normPath);
    }

    const std::string assetsAudioPrefix = "assets/audio/";
    const std::size_t assetsAudioPos = normPath.find(assetsAudioPrefix);
    if (assetsAudioPos != std::string::npos) {
        appendWavVariant(relCandidates, normPath.substr(assetsAudioPos + assetsAudioPrefix.size()));
    }

    const std::size_t slashAudioPos = normPath.find("/audio/");
    if (slashAudioPos != std::string::npos) {
        appendWavVariant(relCandidates, normPath.substr(slashAudioPos + 7));
    }
    if (normPath.rfind("audio/", 0) == 0) {
        appendWavVariant(relCandidates, normPath.substr(6));
    }

    if (!file.empty()) {
        std::string withSpaces = file;
        std::replace(withSpaces.begin(), withSpaces.end(), '_', ' ');
        appendWavVariant(relCandidates, withSpaces);

        static const std::pair<const char*, const char*> kAliases[] = {
            {"menu_select.wav", "playtest menu.wav"},
            {"menu_click.wav", "dialogue click2.wav"},
            {"game_start.wav", "double or nothing bootup.wav"},
            {"click_normal.wav", "dialogue click1.wav"},
            {"click_low.wav", "dialogue click_ending.wav"},
            {"shoot_live.wav", "temp gunshot_live.wav"},
            {"shoot_blank.wav", "temp gunshot_blank.wav"},
            {"eject_shell.wav", "load single shell.wav"},
            {"blood_splatter.wav", "crack3.wav"},
            {"load_shell.wav", "load single shell.wav"},
            {"latch_open.wav", "shell latch1.wav"},
            {"latch_close.wav", "shell latch2.wav"},
            {"indicator_live.wav", "shell indicator_live.wav"},
            {"indicator_blank.wav", "shell indicator_blank.wav"},
            {"item_grab.wav", "grab item1.wav"},
            {"item_place.wav", "check item_place down.wav"},
            {"beer_rack.wav", "pick up beer.wav"},
            {"cigarettes_light.wav", "player use cigarettes1.wav"},
            {"handsaw.wav", "player use handsaw.wav"},
            {"magnifying_glass.wav", "player use magnifier.wav"},
            {"handcuffs.wav", "player use handcuffs.wav"},
            {"burner_phone.wav", "player use burner phone.wav"},
            {"adrenaline.wav", "player use adrenaline.wav"},
            {"inverter.wav", "player use inverter.wav"},
            {"hp_beep.wav", "health counter confirmation.wav"},
            {"hp_noise.wav", "health counter reduce health.wav"},
            {"hp_bootup.wav", "health counter bootup.wav"},
            {"truedeath.wav", "button death new.wav"},
        };
        for (const auto& alias : kAliases) {
            if (file == alias.first) {
                appendWavVariant(relCandidates, alias.second);
            }
        }
    }

    if (!audioFileIndex_.empty()) {
        for (const std::string& rel : relCandidates) {
            auto it = audioFileIndex_.find(rel);
            if (it != audioFileIndex_.end()) return it->second;
        }
    }

    for (const std::string& rel : relCandidates) {
        if (!rel.empty() && rel[0] == '/' && fileExistsLocal(rel)) {
            return rel;
        }
        for (const auto& root : audioRoots_) {
            const std::string candidate = root + "/" + rel;
            if (fileExistsLocal(candidate)) {
                return candidate;
            }
        }
    }
    return {};
}

inline int AXAudioEngine::loadSFX(const std::string& path) {
    auto it = pathMap_.find(path);
    if (it != pathMap_.end()) return it->second;

    std::string resolved = resolveAudioPath(path);
    if (resolved.empty()) {
        WHBLogPrintf("AXAudioEngine: SFX not found: %s", path.c_str());
        pathMap_[path] = -1;
        return -1;
    }

    // Check if the resolved path is already loaded
    auto it2 = pathMap_.find(resolved);
    if (it2 != pathMap_.end()) {
        pathMap_[path] = it2->second;
        return it2->second;
    }

    WavBuffer wav;
    if (!loadWAV(resolved, wav)) {
        WHBLogPrintf("AXAudioEngine: WAV load failed: %s", resolved.c_str());
        return -1;
    }

    int h = nextHandle_++;
    buffers_[h]        = std::move(wav);
    pathMap_[path]     = h;
    pathMap_[resolved] = h;
    return h;
}

inline int AXAudioEngine::loadMusic(const std::string& path) {
    return loadSFX(path); // music is loaded the same way; streamed via AX voice
}

// ── Voice configuration helper ────────────────────────────────────────────────
inline void AXAudioEngine::configureVoice(AXVoice* v,
                                           const WavBuffer& buf,
                                           uint32_t channelSel,
                                           uint16_t volL, uint16_t volR,
                                           bool loop,
                                           float pitch, const LowPassCoefficients& filter, float startOffset, float endOffset,
                                           AudioRoute route) {
    if (!v || !buf.valid || !buf.data || buf.numSamples == 0) return;
    AXVoiceBegin(v);
    AXSetVoiceType(v, AX_VOICE_TYPE_UNKNOWN);

    // Offset setup: for stereo interleaved, left = even samples, right = odd.
    AXVoiceOffsets offsets = {};
    offsets.dataType       = AX_VOICE_FORMAT_LPCM16;
    offsets.loopingEnabled = loop ? AX_VOICE_LOOP_ENABLED : AX_VOICE_LOOP_DISABLED;
    offsets.loopOffset     = channelSel * buf.numSamples;
    const uint32_t firstFrame = std::min(buf.numSamples - 1, static_cast<uint32_t>(std::max(0.0f, startOffset) * buf.sampleRate));
    const uint32_t trimmedFrames = std::min(buf.numSamples - 1, static_cast<uint32_t>(std::max(0.0f, endOffset) * buf.sampleRate));
    const uint32_t finalFrame = std::max(firstFrame, buf.numSamples - trimmedFrames - 1);
    offsets.endOffset      = finalFrame + channelSel * buf.numSamples;
    offsets.currentOffset  = firstFrame + channelSel * buf.numSamples;
    offsets.data           = buf.data;
    AXSetVoiceOffsets(v, &offsets);

    // Volume in Q1.15
    AXVoiceVeData ve = {};
    ve.volume = floatToAXVolume(masterVolume_);
    ve.delta  = 0;
    AXSetVoiceVe(v, &ve);

    applyVoiceMix(v, volL, volR, route);

    // SRC: ratio = source_rate / 32000
    // AXVoiceSrc.ratio is uint32_t in 16.16 fixed-point (0x10000 = 1.0).
    // For interleaved stereo the voice steps by 2 samples per output frame.
    const float clampedPitch = std::max(0.01f, pitch);
    float ratio = (static_cast<float>(buf.sampleRate) * clampedPitch)
                / static_cast<float>(kAXNativeSampleRate);
    if (!std::isfinite(ratio) || ratio > 8.0f) {
        WHBLogPrintf("[Audio invalid SRC] rate=%u pitch=%.6f ratio=%.6f",buf.sampleRate,pitch,ratio);
        ratio=std::isfinite(ratio) ? std::clamp(ratio,0.0001f,8.0f) : 1.0f;
    }

    AXVoiceSrc src = {};
    src.ratio = static_cast<uint32_t>(ratio * 65536.0f + 0.5f); // 16.16 fixed-point
    AXSetVoiceSrc(v, &src);
    // WUT calls value 4 UNK2; sndcore2's corresponding SRC mode is the
    // four-tap 16 kHz low-pass resampler (AX_SRC_TYPE_LOWPASS3 in Cemu).
    AXSetVoiceSrcType(v, AX_VOICE_SRC_TYPE_UNK2);
    applyVoiceLowPass(v, filter, true);
    AXVoiceEnd(v);

    AXVoiceBegin(v);
    AXSetVoiceState(v, AX_VOICE_STATE_PLAYING);
    AXVoiceEnd(v);
}

inline void AXAudioEngine::applyVoiceMix(AXVoice* voice, uint16_t volL, uint16_t volR, AudioRoute route) const {
    if (!voice) {
        return;
    }

    const float tvScale  = (route == AudioRoute::DRCOnly) ? 0.0f : tvDeviceGain_;
    const float drcScale = (route == AudioRoute::TVOnly)  ? 0.0f : drcDeviceGain_;

    AXVoiceDeviceMixData tvMix[6] = {};
    tvMix[0].bus[0].volume = scaleMix(volL, tvScale);
    tvMix[0].bus[0].delta  = 0;
    tvMix[1].bus[0].volume = scaleMix(volR, tvScale);
    tvMix[1].bus[0].delta  = 0;
    AXSetVoiceDeviceMix(voice, AX_DEVICE_TYPE_TV, 0, tvMix);

    AXVoiceDeviceMixData drcMix[6] = {};
    drcMix[0].bus[0].volume = scaleMix(volL, drcScale);
    drcMix[0].bus[0].delta  = 0;
    drcMix[1].bus[0].volume = scaleMix(volR, drcScale);
    drcMix[1].bus[0].delta  = 0;
    AXSetVoiceDeviceMix(voice, AX_DEVICE_TYPE_DRC, 0, drcMix);
}

inline void AXAudioEngine::stopStreamSlot(StreamSlot& st) {
    st.sync.stopAndWait([] {
        OSSleepTicks(OSMillisecondsToTicks(1));
    });
    if (st.fp) {
        std::fclose(st.fp);
        st.fp = nullptr;
    }
    st.decodeCache.reset();
    st.sfxVoiceIdx = -1;
    st.isMusic = false;
    st.eofReached.store(false, std::memory_order_relaxed);
    st.eofHalf.store(-1, std::memory_order_relaxed);
    st.eofEntered = false;
    st.lastDispatchedHalf = 1;
}

inline int AXAudioEngine::acquireStreamSlot(int sfxVoiceIdx) {
    for (uint32_t k = 0; k < kMaxSFXStreamSlots; ++k) {
        const uint32_t idx = (nextStreamHint_ + k) % kMaxSFXStreamSlots;
        if (!sfxStreams_[idx].sync.isActive() && sfxStreams_[idx].ringBuf) {
            nextStreamHint_ = (idx + 1u) % kMaxSFXStreamSlots;
            return static_cast<int>(idx);
        }
    }
    // Evict a non-looping, non-music stream slot first so non-looping music tracks
    // (e.g. SP Round 3 speaker_truedeath) are never killed by short streamed SFX bursts.
    uint32_t victim = nextStreamHint_ % kMaxSFXStreamSlots;
    bool foundVictim = false;
    for (uint32_t k = 0; k < kMaxSFXStreamSlots; ++k) {
        const uint32_t idx = (nextStreamHint_ + k) % kMaxSFXStreamSlots;
        if (!sfxStreams_[idx].looping && !sfxStreams_[idx].isMusic) {
            victim = idx;
            foundVictim = true;
            break;
        }
    }
    if (!foundVictim) {
        for (uint32_t k = 0; k < kMaxSFXStreamSlots; ++k) {
            const uint32_t idx = (nextStreamHint_ + k) % kMaxSFXStreamSlots;
            if (!sfxStreams_[idx].isMusic) {
                victim = idx;
                foundVictim = true;
                break;
            }
        }
    }
    if (!foundVictim) {
        for (uint32_t k = 0; k < kMaxSFXStreamSlots; ++k) {
            const uint32_t idx = (nextStreamHint_ + k) % kMaxSFXStreamSlots;
            if (!sfxStreams_[idx].looping) { victim = idx; break; }
        }
    }
    if (sfxStreams_[victim].sfxVoiceIdx >= 0 && sfxStreams_[victim].sfxVoiceIdx != sfxVoiceIdx) {
        stopChannel(sfxStreams_[victim].sfxVoiceIdx, 0);
    } else {
        stopStreamSlot(sfxStreams_[victim]);
    }
    nextStreamHint_ = (victim + 1u) % kMaxSFXStreamSlots;
    return static_cast<int>(victim);
}

inline bool AXAudioEngine::startStreamSlot(StreamSlot& st, const WavBuffer& buf, bool loop,
                                           float startOffset, float endOffset) {
    stopStreamSlot(st);
    if (!st.ringBuf || !buf.valid || !buf.streamed || buf.filePath.empty() || buf.numSamples == 0) return false;
    FILE* fp = std::fopen(buf.filePath.c_str(), "rb");
    if (!fp) return false;

    const uint32_t firstFrame = std::min(buf.numSamples - 1u,
        static_cast<uint32_t>(std::max(0.0f, startOffset) * buf.sampleRate));
    const uint32_t trimmedFrames = std::min(buf.numSamples - 1u,
        static_cast<uint32_t>(std::max(0.0f, endOffset) * buf.sampleRate));
    const uint32_t endFrame = std::max(firstFrame + 1u, buf.numSamples - trimmedFrames);

    st.fp            = fp;
    st.wavInfo       = buf.info;
    st.decodeCache.reset();
    st.totalFrames   = buf.numSamples;
    st.startFrame    = firstFrame;
    st.readFrame     = firstFrame;
    st.endFrame      = endFrame;
    st.channels      = static_cast<uint16_t>(buf.channels);
    st.looping       = loop;
    st.eofEntered    = false;
    st.eofReached.store(false, std::memory_order_relaxed);
    st.eofHalf.store(-1, std::memory_order_relaxed);

    // Decode only half 0 synchronously (~16 KB ADPCM / ~64 KB PCM) and zero half 1; Core 2 immediately
    // fills half 1 while the DSP plays the first ~371 ms from half 0.
    uint8_t initScratch[8192];
    fillStreamHalf(st, 0, initScratch, sizeof(initScratch));
    int16_t* h1L = st.ringBuf + kStreamHalfFrames;
    std::memset(h1L, 0, kStreamHalfFrames * sizeof(int16_t));
    DCFlushRange(h1L, kStreamHalfFrames * sizeof(int16_t));
    if (st.channels == 2) {
        int16_t* h1R = st.ringBuf + kStreamRingFrames + kStreamHalfFrames;
        std::memset(h1R, 0, kStreamHalfFrames * sizeof(int16_t));
        DCFlushRange(h1R, kStreamHalfFrames * sizeof(int16_t));
    }
    st.lastDispatchedHalf = 1;
    if (!st.eofReached.load(std::memory_order_acquire)) {
        st.sync.publishStart(1);
    } else {
        st.eofEntered = true;
        st.sync.publishStart(-1);
    }
    return true;
}

inline void AXAudioEngine::configureStreamVoice(AXVoice* v, int16_t* ringBuf, uint32_t channelSel,
                                                uint32_t sampleRate, uint16_t volL, uint16_t volR,
                                                float pitch, const LowPassCoefficients& filter,
                                                AudioRoute route) {
    if (!v || !ringBuf) return;
    AXVoiceBegin(v);
    AXSetVoiceType(v, AX_VOICE_TYPE_UNKNOWN);

    AXVoiceOffsets offsets = {};
    offsets.dataType       = AX_VOICE_FORMAT_LPCM16;
    offsets.loopingEnabled = AX_VOICE_LOOP_ENABLED;
    offsets.loopOffset     = channelSel * kStreamRingFrames;
    offsets.endOffset      = channelSel * kStreamRingFrames + (kStreamRingFrames - 1u);
    offsets.currentOffset  = channelSel * kStreamRingFrames;
    offsets.data           = ringBuf;
    AXSetVoiceOffsets(v, &offsets);

    AXVoiceVeData ve = {};
    ve.volume = floatToAXVolume(masterVolume_);
    ve.delta  = 0;
    AXSetVoiceVe(v, &ve);

    applyVoiceMix(v, volL, volR, route);

    const float clampedPitch = std::max(0.01f, pitch);
    float ratio = (static_cast<float>(sampleRate) * clampedPitch)
                / static_cast<float>(kAXNativeSampleRate);
    if (!std::isfinite(ratio) || ratio > 8.0f) {
        ratio = std::isfinite(ratio) ? std::clamp(ratio, 0.0001f, 8.0f) : 1.0f;
    }
    AXVoiceSrc src = {};
    src.ratio = static_cast<uint32_t>(ratio * 65536.0f + 0.5f);
    AXSetVoiceSrc(v, &src);
    AXSetVoiceSrcType(v, AX_VOICE_SRC_TYPE_UNK2);
    applyVoiceLowPass(v, filter, true);
    AXVoiceEnd(v);

    AXVoiceBegin(v);
    AXSetVoiceState(v, AX_VOICE_STATE_PLAYING);
    AXVoiceEnd(v);
}

inline void AXAudioEngine::pumpStreamsAndPreload() {
    auto pumpOne = [&](StreamSlot& st, AXVoice* voiceL, bool isMusic) {
        if (!st.sync.isActive() || !voiceL) return;
        AXVoiceOffsets off{};
        AXGetVoiceOffsets(voiceL, &off);
        const uint32_t pos = (off.currentOffset < kStreamRingFrames) ? off.currentOffset : 0u;
        const int curHalf = (pos >= kStreamHalfFrames) ? 1 : 0;

        if (st.eofReached.load(std::memory_order_acquire)) {
            const int eh = st.eofHalf.load(std::memory_order_relaxed);
            if (curHalf == eh) {
                st.eofEntered = true;
            } else if (st.eofEntered) {
                if (isMusic) {
                    stopMusic(0);
                } else if (st.sfxVoiceIdx >= 0) {
                    stopChannel(st.sfxVoiceIdx, 0);
                } else {
                    stopStreamSlot(st);
                }
            }
            return;
        }

        if (curHalf == st.lastDispatchedHalf && st.sync.isIdle()) {
            const int nextHalf = 1 - curHalf;
            if (st.sync.requestHalf(nextHalf)) {
                st.lastDispatchedHalf = nextHalf;
            }
        }
    };

    pumpOne(musicStream_, musicVoiceL_, true);
    for (uint32_t i = 0; i < kMaxSFXStreamSlots; ++i) {
        StreamSlot& st = sfxStreams_[i];
        if (st.sync.isActive() && st.sfxVoiceIdx >= 0 &&
                st.sfxVoiceIdx < static_cast<int>(kMaxSFXVoices)) {
            pumpOne(st, sfxPool_[st.sfxVoiceIdx].voiceL, false);
        }
    }

    // Promote up to 4 background-preloaded short SFX / stream descriptors per frame.
    for (int n = 0; n < 4; ++n) {
        PreloadItem item;
        bool got = false;
        OSLockMutex(&preloadMutex_);
        if (!preloadReady_.empty()) {
            item = std::move(preloadReady_.front());
            preloadReady_.pop_front();
            got = (item.gen == preloadGen_);
        }
        OSUnlockMutex(&preloadMutex_);
        if (!got) break;
        if (pathMap_.find(item.resolvedPath) == pathMap_.end()) {
            const int h = nextHandle_++;
            buffers_[h] = std::move(item.wav);
            pathMap_[item.reqPath] = h;
            pathMap_[item.resolvedPath] = h;
            for (Speaker& sp : speakers_) {
                if (sp.sfx < 0 && (sp.streamPath == item.reqPath || sp.streamPath == item.resolvedPath)) {
                    sp.sfx = h;
                }
            }
        } else {
            const int existing = pathMap_[item.resolvedPath];
            pathMap_[item.reqPath] = existing;
            item.wav.free();
        }
    }
}

// ── SFX pool management ───────────────────────────────────────────────────────
inline SFXVoice* AXAudioEngine::acquireSFXVoice(int handle) {
    // Round-robin free slot search, skipping voices whose DSP stop hasn't settled yet.
    for (uint32_t pass = 0; pass < 2; ++pass) {
        for (uint32_t k = 0; k < kMaxSFXVoices; ++k) {
            const uint32_t i = (nextVoiceHint_ + k) % kMaxSFXVoices;
            SFXVoice& s = sfxPool_[i];
            if (s.inUse) continue;
            if (pass == 0 && ((s.voiceL && AXIsVoiceRunning(s.voiceL)) || (s.voiceR && AXIsVoiceRunning(s.voiceR)))) {
                continue;
            }
            if (!s.voiceL) {
                s.voiceL = AXAcquireVoice(kSFXPriority, nullptr, nullptr);
            }
            if (!s.voiceR) {
                s.voiceR = AXAcquireVoice(kSFXPriority, nullptr, nullptr);
            }
            if (s.voiceL || s.voiceR) {
                nextVoiceHint_ = (i + 1) % kMaxSFXVoices;
                s.handle = handle;
                s.inUse  = true;
                s.graceFrames = 4;
                return &s;
            }
        }
    }
    // Preserve music bus and looping ambience when short effects exhaust the pool.
    uint32_t victim = 0;
    bool foundVictim = false;
    for (uint32_t i = 0; i < kMaxSFXVoices; ++i) {
        if (!sfxPool_[i].looping && !sfxPool_[i].isMusic) {
            victim = i;
            foundVictim = true;
            break;
        }
    }
    if (!foundVictim) {
        for (uint32_t i = 0; i < kMaxSFXVoices; ++i) {
            if (!sfxPool_[i].isMusic) {
                victim = i;
                foundVictim = true;
                break;
            }
        }
    }
    if (!foundVictim) {
        for (uint32_t i = 0; i < kMaxSFXVoices; ++i) {
            if (!sfxPool_[i].looping) { victim = i; break; }
        }
    }
    SFXVoice& s = sfxPool_[victim];
    if (s.streamSlot >= 0 && s.streamSlot < static_cast<int>(kMaxSFXStreamSlots)) {
        stopStreamSlot(sfxStreams_[s.streamSlot]);
        s.streamSlot = -1;
    }
    if (s.voiceL) {
        AXVoiceBegin(s.voiceL);
        AXSetVoiceState(s.voiceL, AX_VOICE_STATE_STOPPED);
        AXVoiceEnd(s.voiceL);
    } else {
        s.voiceL = AXAcquireVoice(kSFXPriority, nullptr, nullptr);
    }
    if (s.voiceR) {
        AXVoiceBegin(s.voiceR);
        AXSetVoiceState(s.voiceR, AX_VOICE_STATE_STOPPED);
        AXVoiceEnd(s.voiceR);
    } else {
        s.voiceR = AXAcquireVoice(kSFXPriority, nullptr, nullptr);
    }
    nextVoiceHint_ = (victim + 1) % kMaxSFXVoices;
    s.handle = handle;
    s.inUse  = true;
    s.graceFrames = 4;
    return &s;
}

inline uint32_t AXAudioEngine::nowMs() {
    // AX runs its own frame clock; use the OS ticks instead.
    const OSTime ticks = OSGetTime();
    // Espresso runs at 248.625 MHz; OS timer base is half the bus frequency.
    // OSTicksToMilliseconds converts for us.
    return static_cast<uint32_t>(OSTicksToMilliseconds(ticks));
}

inline void AXAudioEngine::refreshSpeaker(AudioChannelHandle handle) {
    Speaker* source = speaker(handle);
    if (!source) return;
    for (auto& voice : sfxPool_) {
        if (!voice.inUse || voice.ownerSpeaker != handle) continue;
        const auto buffer = buffers_.find(voice.handle);
        if (buffer == buffers_.end()) continue;
        computePanVolumes(0,masterVolume_,source->vol,voice.baseVolL,voice.baseVolR);
        voice.bus=source->bus;
        voice.route=source->route;
        const float gain=busMixer_.gain(voice.bus);
        const float ratio=buffer->second.sampleRate * std::max(.01f,source->pitch) / kAXNativeSampleRate;
        if (voice.voiceL) { AXVoiceBegin(voice.voiceL); applyVoiceMix(voice.voiceL,scaleMix(voice.baseVolL,gain),0,voice.route); AXSetVoiceSrcRatio(voice.voiceL,ratio); AXVoiceEnd(voice.voiceL); }
        if (voice.voiceR) { AXVoiceBegin(voice.voiceR); applyVoiceMix(voice.voiceR,0,scaleMix(voice.baseVolR,gain),voice.route); AXSetVoiceSrcRatio(voice.voiceR,ratio); AXVoiceEnd(voice.voiceR); }
    }
}

// ── Public API ────────────────────────────────────────────────────────────────

inline void AXAudioEngine::playSFX(int handle, float vol, float pan,
                                   float pitch, int bus, float startOffset, float endOffset, AudioChannelHandle owner, bool loop) {
    if (buffers_.find(handle) == buffers_.end()) return;
    const WavBuffer& buf = buffers_[handle];
    if (!buf.valid) return;

    // The source AudioStreamPlayer.play() must restart even on consecutive
    // frames (e.g. dialogue clicks). Throttle only legacy one-shot calls.
    if (owner == 0) {
        uint32_t now = nowMs();
        auto itLast = lastPlayMs_.find(handle);
        if (itLast != lastPlayMs_.end() && (now - itLast->second) < kMinIntervalMs) return;
        lastPlayMs_[handle] = now;
    }

    uint16_t volL, volR;
    computePanVolumes(pan, masterVolume_, vol, volL, volR);

    SFXVoice* s = acquireSFXVoice(handle);
    if (!s) return;
    s->looping = loop;
    s->isMusic = isMusicBus(bus);
    s->ownerSpeaker = owner;
    s->bus = bus;
    s->route = speaker(owner) ? speaker(owner)->route : AudioRoute::Both;
    s->filter = filterForBus(bus);
    s->fadingOut = false;
    s->fadeStartedMs = 0;
    s->fadeDurationMs = 0;
    s->baseVolL = volL;
    s->baseVolR = volR;
    const float busGain = busMixer_.gain(bus);
    volL = scaleMix(volL, busGain);
    volR = scaleMix(volR, busGain);
    const int poolIdx = static_cast<int>(s - sfxPool_);
    if (buf.streamed) {
        const int slotIdx = acquireStreamSlot(poolIdx);
        StreamSlot& st = sfxStreams_[slotIdx];
        if (!startStreamSlot(st, buf, loop, startOffset, endOffset)) {
            s->inUse = false;
            return;
        }
        st.isMusic = s->isMusic;
        st.sfxVoiceIdx = poolIdx;
        s->streamSlot = slotIdx;
        if (s->voiceL) {
            configureStreamVoice(s->voiceL, st.ringBuf, 0, buf.sampleRate, volL, 0, pitch, s->filter, s->route);
        }
        if (s->voiceR) {
            const uint32_t rChan = (buf.channels == 2) ? 1u : 0u;
            configureStreamVoice(s->voiceR, st.ringBuf, rChan, buf.sampleRate, 0, volR, pitch, s->filter, s->route);
        }
        return;
    }
    s->streamSlot = -1;
    if (s->voiceL) {
        configureVoice(s->voiceL, buf, 0, volL, 0, loop, pitch, s->filter, startOffset, endOffset, s->route);
    }
    if (s->voiceR) {
        const uint32_t rChan = (buf.channels == 2) ? 1u : 0u;
        configureVoice(s->voiceR, buf, rChan, 0, volR, loop, pitch, s->filter, startOffset, endOffset, s->route);
    }
}

inline int AXAudioEngine::playLoopingSFX(int handle, float vol, float pan,
                                           float pitch,
                                           int /*requestedChannel*/, int bus) {
    if (buffers_.find(handle) == buffers_.end()) return -1;
    const WavBuffer& buf = buffers_[handle];
    if (!buf.valid) return -1;

    uint16_t volL, volR;
    computePanVolumes(pan, masterVolume_, vol, volL, volR);

    SFXVoice* s = acquireSFXVoice(handle);
    if (!s) return -1;
    s->looping = true;
    s->isMusic = isMusicBus(bus);
    s->ownerSpeaker = 0;
    s->bus = bus;
    s->filter = filterForBus(bus);
    s->fadingOut = false;
    s->fadeStartedMs = 0;
    s->fadeDurationMs = 0;
    s->baseVolL = volL;
    s->baseVolR = volR;
    const float busGain = busMixer_.gain(bus);
    volL = scaleMix(volL, busGain);
    volR = scaleMix(volR, busGain);

    // Return the pool index as the "channel" for stopChannel() calls.
    const int poolIdx = static_cast<int>(s - sfxPool_);
    if (buf.streamed) {
        const int slotIdx = acquireStreamSlot(poolIdx);
        StreamSlot& st = sfxStreams_[slotIdx];
        if (!startStreamSlot(st, buf, true, 0.0f, 0.0f)) {
            s->inUse = false;
            return -1;
        }
        st.isMusic = s->isMusic;
        st.sfxVoiceIdx = poolIdx;
        s->streamSlot = slotIdx;
        if (s->voiceL) {
            configureStreamVoice(s->voiceL, st.ringBuf, 0, buf.sampleRate, volL, 0, pitch, s->filter, AudioRoute::Both);
        }
        if (s->voiceR) {
            const uint32_t rChan = (buf.channels == 2) ? 1u : 0u;
            configureStreamVoice(s->voiceR, st.ringBuf, rChan, buf.sampleRate, 0, volR, pitch, s->filter, AudioRoute::Both);
        }
        return poolIdx;
    }
    s->streamSlot = -1;
    if (s->voiceL) {
        configureVoice(s->voiceL, buf, 0, volL, 0, true, pitch, s->filter);
    }
    if (s->voiceR) {
        const uint32_t rChan = (buf.channels == 2) ? 1u : 0u;
        configureVoice(s->voiceR, buf, rChan, 0, volR, true, pitch, s->filter);
    }
    return poolIdx;
}

inline void AXAudioEngine::stopChannel(int channel, int fadeMs) {
    if (channel < 0 || channel >= static_cast<int>(kMaxSFXVoices)) return;
    SFXVoice& s = sfxPool_[channel];
    if ((!s.voiceL && !s.voiceR) || !s.inUse) return;

    if (fadeMs > 0) {
        s.fadingOut = true;
        s.fadeStartedMs = nowMs();
        s.fadeDurationMs = static_cast<uint32_t>(fadeMs);
    } else {
        if (s.voiceL) {
            AXVoiceBegin(s.voiceL);
            AXSetVoiceState(s.voiceL, AX_VOICE_STATE_STOPPED);
            AXVoiceEnd(s.voiceL);
        }
        if (s.voiceR) {
            AXVoiceBegin(s.voiceR);
            AXSetVoiceState(s.voiceR, AX_VOICE_STATE_STOPPED);
            AXVoiceEnd(s.voiceR);
        }
        if (s.streamSlot >= 0 && s.streamSlot < static_cast<int>(kMaxSFXStreamSlots)) {
            stopStreamSlot(sfxStreams_[s.streamSlot]);
            s.streamSlot = -1;
        }
        s.fadingOut = false;
        s.fadeStartedMs = 0;
        s.fadeDurationMs = 0;
        s.baseVolL = 0;
        s.baseVolR = 0;
        s.inUse = false;
    }
}

inline void AXAudioEngine::playMusic(int handle, bool loop, int fadeMs) {
    stopMusic(0); // stop previous

    if (buffers_.find(handle) == buffers_.end()) return;
    const WavBuffer& buf = buffers_[handle];
    if (!buf.valid) return;

    musicHandle_  = handle;
    musicLoop_    = loop;
    musicVolume_  = 1.0f;

    uint16_t volL = floatToAXVolume(masterVolume_);
    uint16_t volR = floatToAXVolume(masterVolume_);

    // Stereo: acquire two voices (L + R)
    if (!musicVoiceL_) musicVoiceL_ = AXAcquireVoice(kMusicPriority, nullptr, nullptr);
    if (!musicVoiceR_) musicVoiceR_ = AXAcquireVoice(kMusicPriority, nullptr, nullptr);

    musicFilter_ = filterForBus(0);
    if (buf.streamed) {
        if (!startStreamSlot(musicStream_, buf, loop, 0.0f, 0.0f)) {
            musicHandle_ = -1;
            return;
        }
        if (musicVoiceL_) configureStreamVoice(musicVoiceL_, musicStream_.ringBuf, 0, buf.sampleRate, volL, 0, 1.f, musicFilter_, AudioRoute::Both);
        if (musicVoiceR_) {
            const uint32_t rChan = (buf.channels == 2) ? 1u : 0u;
            configureStreamVoice(musicVoiceR_, musicStream_.ringBuf, rChan, buf.sampleRate, 0, volR, 1.f, musicFilter_, AudioRoute::Both);
        }
    } else {
        if (musicVoiceL_) configureVoice(musicVoiceL_, buf, 0, volL, 0, loop, 1.f, musicFilter_);
        if (musicVoiceR_) {
            const uint32_t rChan = (buf.channels == 2) ? 1u : 0u;
            configureVoice(musicVoiceR_, buf, rChan, 0, volR, loop, 1.f, musicFilter_);
        }
    }
    setMasterVolume(masterVolume_);

    if (fadeMs > 0) {
        // Start silent and fade in over fadeMs milliseconds.
        musicFading_    = true;
        musicFadeOut_   = false;
        musicFadeStartedMs_= nowMs();
        musicFadeDurationMs_ = static_cast<uint32_t>(fadeMs);
        // Set initial volume to 0
        AXVoiceVeData ve0 = {}; ve0.volume = 0;
        if (musicVoiceL_) { AXVoiceBegin(musicVoiceL_); AXSetVoiceVe(musicVoiceL_, &ve0); AXVoiceEnd(musicVoiceL_); }
        if (musicVoiceR_) { AXVoiceBegin(musicVoiceR_); AXSetVoiceVe(musicVoiceR_, &ve0); AXVoiceEnd(musicVoiceR_); }
    }
}

inline void AXAudioEngine::stopMusic(int fadeMs) {
    if (fadeMs > 0 && (musicVoiceL_ || musicVoiceR_)) {
        musicFading_    = true;
        musicFadeOut_   = true;
        musicFadeStartedMs_= nowMs();
        musicFadeDurationMs_ = static_cast<uint32_t>(fadeMs);
        return; // update() will handle the actual stop
    }

    if (musicVoiceL_) {
        AXVoiceBegin(musicVoiceL_);
        AXSetVoiceState(musicVoiceL_, AX_VOICE_STATE_STOPPED);
        AXVoiceEnd(musicVoiceL_);
    }
    if (musicVoiceR_) {
        AXVoiceBegin(musicVoiceR_);
        AXSetVoiceState(musicVoiceR_, AX_VOICE_STATE_STOPPED);
        AXVoiceEnd(musicVoiceR_);
    }
    stopStreamSlot(musicStream_);
    musicHandle_  = -1;
    musicFading_  = false;
}

inline void AXAudioEngine::setMasterVolume(float vol) {
    masterVolume_ = std::max(0.0f, std::min(1.0f, vol));
    // Update music voices immediately
    uint16_t axVol = floatToAXVolume(masterVolume_ * busMixer_.gain(0));
    AXVoiceVeData ve; ve.volume = axVol; ve.delta = 0;
    const uint16_t mVol = floatToAXVolume(masterVolume_);
    if (musicVoiceL_) { AXVoiceBegin(musicVoiceL_); AXSetVoiceVe(musicVoiceL_, &ve); applyVoiceMix(musicVoiceL_, mVol, 0, AudioRoute::Both); AXVoiceEnd(musicVoiceL_); }
    if (musicVoiceR_) { AXVoiceBegin(musicVoiceR_); AXSetVoiceVe(musicVoiceR_, &ve); applyVoiceMix(musicVoiceR_, 0, mVol, AudioRoute::Both); AXVoiceEnd(musicVoiceR_); }
}

inline void AXAudioEngine::update() {
    pumpStreamsAndPreload();

    // ── Release finished one-shot SFX voices ─────────────────────────────────
    for (uint32_t i = 0; i < kMaxSFXVoices; ++i) {
        SFXVoice& s = sfxPool_[i];
        if (!s.inUse || (!s.voiceL && !s.voiceR)) continue;
        updateVoiceFilters(s.voiceL, s.voiceR, s.filter, s.bus);

        if (s.fadingOut && s.fadeDurationMs > 0) {
            const uint32_t elapsedMs = nowMs() - s.fadeStartedMs;
            float t = static_cast<float>(elapsedMs) / static_cast<float>(s.fadeDurationMs);
            if (t > 1.0f) t = 1.0f;

            const float gain = (1.f - t) * busMixer_.gain(s.bus);
            const uint16_t volL = scaleMix(s.baseVolL, gain);
            const uint16_t volR = scaleMix(s.baseVolR, gain);

            const bool finishFade = (elapsedMs >= s.fadeDurationMs);
            if (s.voiceL) {
                AXVoiceBegin(s.voiceL);
                applyVoiceMix(s.voiceL, volL, 0, s.route);
                if (finishFade) AXSetVoiceState(s.voiceL, AX_VOICE_STATE_STOPPED);
                AXVoiceEnd(s.voiceL);
            }
            if (s.voiceR) {
                AXVoiceBegin(s.voiceR);
                applyVoiceMix(s.voiceR, 0, volR, s.route);
                if (finishFade) AXSetVoiceState(s.voiceR, AX_VOICE_STATE_STOPPED);
                AXVoiceEnd(s.voiceR);
            }
            if (finishFade) {
                if (s.streamSlot >= 0 && s.streamSlot < static_cast<int>(kMaxSFXStreamSlots)) {
                    stopStreamSlot(sfxStreams_[s.streamSlot]);
                    s.streamSlot = -1;
                }
                s.inUse = false;
                s.fadingOut = false;
                s.fadeStartedMs = 0;
                s.fadeDurationMs = 0;
                s.baseVolL = 0;
                s.baseVolR = 0;
            }
            continue;
        }

        if (busMixDirty_) {
            const float gain = busMixer_.gain(s.bus);
            if (s.voiceL) {
                AXVoiceBegin(s.voiceL);
                applyVoiceMix(s.voiceL, scaleMix(s.baseVolL, gain), 0, s.route);
                AXVoiceEnd(s.voiceL);
            }
            if (s.voiceR) {
                AXVoiceBegin(s.voiceR);
                applyVoiceMix(s.voiceR, 0, scaleMix(s.baseVolR, gain), s.route);
                AXVoiceEnd(s.voiceR);
            }
        }

        if (s.looping || s.streamSlot >= 0) {
            continue;
        }
        if (s.graceFrames > 0) {
            --s.graceFrames;
            continue;
        }

        const bool leftRunning = s.voiceL && AXIsVoiceRunning(s.voiceL);
        const bool rightRunning = s.voiceR && AXIsVoiceRunning(s.voiceR);
        if (!leftRunning && !rightRunning) {
            s.inUse = false;
            s.fadingOut = false;
            s.fadeStartedMs = 0;
            s.fadeDurationMs = 0;
            s.baseVolL = 0;
            s.baseVolR = 0;
        }
    }

    updateVoiceFilters(musicVoiceL_, musicVoiceR_, musicFilter_, 0);

    // ── Music fade ────────────────────────────────────────────────────────────
    if (!musicFading_) {
        if (std::exchange(busMixDirty_, false)) setMasterVolume(masterVolume_);
        return;
    }
    busMixDirty_ = false;
    const uint32_t elapsedMs = nowMs() - musicFadeStartedMs_;
    float t = static_cast<float>(elapsedMs) / static_cast<float>(musicFadeDurationMs_);
    if (t > 1.0f) t = 1.0f;

    float curVol = musicFadeOut_ ? (1.0f - t) : t;
    uint16_t axVol = floatToAXVolume(curVol * masterVolume_ * busMixer_.gain(0));
    AXVoiceVeData ve; ve.volume = axVol; ve.delta = 0;
    if (musicVoiceL_) { AXVoiceBegin(musicVoiceL_); AXSetVoiceVe(musicVoiceL_, &ve); AXVoiceEnd(musicVoiceL_); }
    if (musicVoiceR_) { AXVoiceBegin(musicVoiceR_); AXSetVoiceVe(musicVoiceR_, &ve); AXVoiceEnd(musicVoiceR_); }

    if (elapsedMs >= musicFadeDurationMs_) {
        musicFading_ = false;
        if (musicFadeOut_) stopMusic(0);
    }
}
