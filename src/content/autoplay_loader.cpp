#include "autoplay_loader.h"
#include "binary_io.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace content {

TrackProp classifyTrackProperty(const std::string& prop) {
    if (prop == "position") return TrackProp::Position;
    if (prop == "rotation_quat") return TrackProp::RotationQuat;
    if (prop == "scale") return TrackProp::Scale;
    if (prop == "visible") return TrackProp::Visible;
    if (prop == "rotation_euler") return TrackProp::RotationEuler;
    if (prop == "rotation_x") return TrackProp::RotationX;
    if (prop == "rotation_y") return TrackProp::RotationY;
    if (prop == "rotation_z") return TrackProp::RotationZ;
    if (prop == "modulate_color") return TrackProp::ModulateColor;
    if (prop == "ui_font_color") return TrackProp::UiFontColor;
    if (prop == "ui_color") return TrackProp::UiColor;
    if (prop == "ui_position") return TrackProp::UiPosition;
    if (prop == "self_modulate") return TrackProp::SelfModulate;
    if (prop == "visible_characters") return TrackProp::VisibleCharacters;
    if (prop == "max_lines_visible") return TrackProp::MaxLinesVisible;
    if (prop == "visible_ratio") return TrackProp::VisibleRatio;
    if (prop == "vhs_resolution") return TrackProp::VhsResolution;
    if (prop == "vhs_intensity") return TrackProp::VhsIntensity;
    if (prop == "vhs_transparency") return TrackProp::VhsTransparency;
    if (prop == "focused") return TrackProp::Focused;
    if (prop == "cast_shadow") return TrackProp::CastShadow;
    if (prop == "fov") return TrackProp::Fov;
    if (prop == "light_energy") return TrackProp::LightEnergy;
    if (prop == "omni_range") return TrackProp::OmniRange;
    if (prop == "transparency") return TrackProp::Transparency;
    if (prop == "layers") return TrackProp::Layers;
    if (prop == "emitting") return TrackProp::Emitting;
    if (prop == "env_brightness") return TrackProp::EnvBrightness;
    if (prop == "env_contrast") return TrackProp::EnvContrast;
    if (prop == "vignette_brightness") return TrackProp::VignetteBrightness;
    if (prop == "material_albedo") return TrackProp::MaterialAlbedo;
    if (prop == "surface_0_albedo") return TrackProp::Surface0Albedo;
    if (prop == "material_emission_energy") return TrackProp::MaterialEmissionEnergy;
    if (prop == "material_uv_offset") return TrackProp::MaterialUvOffset;
    if (prop == "material_uv_scale") return TrackProp::MaterialUvScale;
    return TrackProp::Unknown;
}

void finalizeTrackMeta(AutoplayTrack& track) {
    track.propKind = classifyTrackProperty(track.property);
    track.isBezier = (track.type == "bezier");
    track.isStep = (track.propKind == TrackProp::Visible || track.interpMode == 0 || track.updateMode == 1);
}

namespace {

bool readWholeFile(const std::string& path, std::vector<uint8_t>& out) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return false;
    std::fseek(fp, 0, SEEK_END);
    const long sz = std::ftell(fp);
    std::fseek(fp, 0, SEEK_SET);
    if (sz < 0) { std::fclose(fp); return false; }
    out.resize(static_cast<size_t>(sz));
    const size_t rd = sz > 0 ? std::fread(out.data(), 1, out.size(), fp) : 0u;
    std::fclose(fp);
    if (rd != out.size()) return false;
    return true;
}

bool parseCsvFloats(const std::string& csv, std::vector<float>& out) {
    out.clear();
    if (csv.empty()) {
        return true;
    }

    // Fast single-pass ASCII parser (no per-value std::stringstream allocations).
    // Pre-reserve based on comma count to avoid repeated vector reallocations.
    std::size_t approxCount = 1;
    for (char ch : csv) {
        if (ch == ',') ++approxCount;
    }
    out.reserve(approxCount);

    const char* p = csv.c_str();
    const char* const end = p + csv.size();
    while (p < end) {
        while (p < end && (*p == ',' || *p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
            ++p;
        }
        if (p >= end) break;
        char* next = nullptr;
        const float v = std::strtof(p, &next);
        if (next == p || !std::isfinite(v)) {
            return false;
        }
        p = next;
        while (p < end && (*p == ' ' || *p == '\t')) ++p;
        if (p < end && *p != ',') {
            return false;
        }
        if (p < end && *p == ',') ++p;
        out.push_back(v);
    }
    return true;
}

} // namespace

bool saveAutoplaySetToBinaryFile(const std::string& path, const AutoplaySet& set, std::string& error) {
    BinaryWriter w;
    w.writeRaw("OBA1", 4);
    w.writeU32(1u);
    w.writeU32(static_cast<uint32_t>(set.animations.size()));
    for (const auto& a : set.animations) {
        w.writeString(a.playerPath);
        w.writeString(a.animationName);
        w.writeF32(a.speedScale);
        w.writeBool(a.loop);
        w.writeF32(a.length);
        w.writeBool(a.autoplay);
        w.writeU32(static_cast<uint32_t>(a.tracks.size()));
        for (const auto& t : a.tracks) {
            w.writeString(t.type);
            w.writeString(t.targetPath);
            w.writeString(t.property);
            w.writeI32(t.valueWidth);
            w.writeI32(t.interpMode);
            w.writeF32Vector(t.times);
            w.writeF32Vector(t.values);
            w.writeI32(t.updateMode);
            w.writeF32Vector(t.transitions);
            w.writeBool(t.loopWrap);
            w.writeF32(t.clipLength);
        }
        w.writeU32(static_cast<uint32_t>(a.methodCalls.size()));
        for (const auto& c : a.methodCalls) {
            w.writeString(c.targetPath);
            w.writeF32(c.time);
            w.writeString(c.method);
            w.writeString(c.argsRaw);
            w.writeBool(c.deferred);
            w.writeBool(c.arguments.has_value());
            if (c.arguments.has_value()) {
                w.writeU32(static_cast<uint32_t>(c.arguments->size()));
                for (const auto& v : *c.arguments) w.writeSceneValue(v);
            }
        }
        w.writeU32(static_cast<uint32_t>(a.audioCalls.size()));
        for (const auto& c : a.audioCalls) {
            w.writeString(c.targetPath);
            w.writeF32(c.time);
            w.writeString(c.streamPath);
            w.writeF32(c.startOffset);
            w.writeF32(c.endOffset);
        }
    }
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) { error = "failed to write binary autoplay: " + path; return false; }
    const size_t wr = std::fwrite(w.buf.data(), 1, w.buf.size(), fp);
    std::fclose(fp);
    if (wr != w.buf.size()) { error = "short write binary autoplay: " + path; return false; }
    return true;
}

bool loadAutoplaySetFromBinary(const uint8_t* data, size_t size, AutoplaySet& out, std::string& error) {
    if (!data || size < 12 || std::memcmp(data, "OBA1", 4) != 0) {
        error = "invalid binary autoplay magic";
        return false;
    }
    BinaryReader r(data + 4, size - 4);
    uint32_t version = 0, animCount = 0;
    if (!r.readU32(version) || version != 1u || !r.readU32(animCount) || animCount > 100000u) {
        error = "invalid binary autoplay header";
        return false;
    }
    AutoplaySet parsed;
    parsed.animations.resize(animCount);
    for (uint32_t ai = 0; ai < animCount; ++ai) {
        auto& a = parsed.animations[ai];
        uint32_t trackCount = 0, methodCount = 0, audioCount = 0;
        if (!r.readString(a.playerPath) || !r.readString(a.animationName) ||
            !r.readF32(a.speedScale) || !r.readBool(a.loop) ||
            !r.readF32(a.length) || !r.readBool(a.autoplay) ||
            !r.readU32(trackCount) || trackCount > 100000u) {
            error = "invalid binary animation header";
            return false;
        }
        a.tracks.resize(trackCount);
        for (uint32_t ti = 0; ti < trackCount; ++ti) {
            auto& t = a.tracks[ti];
            int32_t vw = 0, im = 0, um = 0;
            if (!r.readString(t.type) || !r.readString(t.targetPath) || !r.readString(t.property) ||
                !r.readI32(vw) || !r.readI32(im) ||
                !r.readF32Vector(t.times) || !r.readF32Vector(t.values) ||
                !r.readI32(um) || !r.readF32Vector(t.transitions) ||
                !r.readBool(t.loopWrap) || !r.readF32(t.clipLength)) {
                error = "invalid binary track";
                return false;
            }
            t.valueWidth = vw;
            t.interpMode = im;
            t.updateMode = um;
            finalizeTrackMeta(t);
        }
        if (!r.readU32(methodCount) || methodCount > 100000u) { error = "invalid binary method count"; return false; }
        a.methodCalls.resize(methodCount);
        for (uint32_t mi = 0; mi < methodCount; ++mi) {
            auto& c = a.methodCalls[mi];
            bool hasArgs = false;
            if (!r.readString(c.targetPath) || !r.readF32(c.time) || !r.readString(c.method) ||
                !r.readString(c.argsRaw) || !r.readBool(c.deferred) || !r.readBool(hasArgs)) {
                error = "invalid binary method call";
                return false;
            }
            if (hasArgs) {
                uint32_t argc = 0;
                if (!r.readU32(argc) || argc > 64u) { error = "invalid binary method argc"; return false; }
                auto& args = c.arguments.emplace();
                args.resize(argc);
                for (uint32_t k = 0; k < argc; ++k) {
                    if (!r.readSceneValue(args[k])) { error = "invalid binary method arg"; return false; }
                }
            }
        }
        if (!r.readU32(audioCount) || audioCount > 100000u) { error = "invalid binary audio count"; return false; }
        a.audioCalls.resize(audioCount);
        for (uint32_t ci = 0; ci < audioCount; ++ci) {
            auto& c = a.audioCalls[ci];
            if (!r.readString(c.targetPath) || !r.readF32(c.time) || !r.readString(c.streamPath) ||
                !r.readF32(c.startOffset) || !r.readF32(c.endOffset)) {
                error = "invalid binary audio call";
                return false;
            }
        }
    }
    if (r.pos != r.size) { error = "trailing bytes in binary autoplay"; return false; }
    out = std::move(parsed);
    return true;
}

bool loadAutoplaySetFromFile(const std::string& path, AutoplaySet& out, std::string& error) {
    // Prefer precompiled sibling .bautoplay when present (single fread, zero ASCII float parsing).
    if (path.size() > 9 && path.compare(path.size() - 9, 9, ".autoplay") == 0) {
        const std::string binPath = path.substr(0, path.size() - 9) + ".bautoplay";
        std::vector<uint8_t> binData;
        if (readWholeFile(binPath, binData) && binData.size() >= 4 && std::memcmp(binData.data(), "OBA1", 4) == 0) {
            if (loadAutoplaySetFromBinary(binData.data(), binData.size(), out, error)) return true;
        }
    }
    std::vector<uint8_t> raw;
    if (!readWholeFile(path, raw)) {
        error = "autoplay file not found: " + path;
        return false;
    }
    if (raw.size() >= 4 && std::memcmp(raw.data(), "OBA1", 4) == 0) {
        if (loadAutoplaySetFromBinary(raw.data(), raw.size(), out, error)) return true;
        error = path + ": " + error;
        return false;
    }
    std::string buf(reinterpret_cast<const char*>(raw.data()), raw.size());
    std::istringstream in(std::move(buf));
    if (loadAutoplaySet(in, out, error)) return true;
    error = path + ": " + error;
    return false;
}

bool loadAutoplaySet(std::istream& in, AutoplaySet& out, std::string& error) {
    AutoplaySet parsed;
    std::string line;
    int lineNo = 0;

    AutoplayAnimation current;
    bool inAnimation = false;

    while (std::getline(in, line)) {
        ++lineNo;
        if (line.empty() || line[0] == '#') {
            continue;
        }

        std::istringstream ss(line);
        std::string kind;
        ss >> kind;
        if (kind.empty()) {
            continue;
        }

        if (kind == "animation") {
            if (inAnimation) {
                parsed.animations.push_back(std::move(current));
                current = AutoplayAnimation();
            }
            inAnimation = true;

            int loopMode = 0;
            int autoplayMode = 1;
            if (!(ss >> std::quoted(current.playerPath)
                    >> std::quoted(current.animationName)
                    >> current.speedScale
                    >> loopMode
                    >> current.length)) {
                error = "invalid animation directive at line " + std::to_string(lineNo);
                return false;
            }
            if (!(ss >> autoplayMode)) {
                autoplayMode = 1;
            }
            current.loop = (loopMode != 0);
            current.autoplay = (autoplayMode != 0);
            continue;
        }

        if (kind == "track") {
            if (!inAnimation) {
                error = "track without animation block at line " + std::to_string(lineNo);
                return false;
            }

            AutoplayTrack track;
            std::string timesCsv;
            std::string valuesCsv;
            if (!(ss >> std::quoted(track.type)
                    >> std::quoted(track.targetPath)
                    >> std::quoted(track.property)
                    >> track.valueWidth
                    >> track.interpMode
                    >> std::quoted(timesCsv)
                    >> std::quoted(valuesCsv))) {
                error = "invalid track directive at line " + std::to_string(lineNo);
                return false;
            }

            if (!parseCsvFloats(timesCsv, track.times)) {
                error = "invalid track times csv at line " + std::to_string(lineNo);
                return false;
            }
            if (!parseCsvFloats(valuesCsv, track.values)) {
                error = "invalid track values csv at line " + std::to_string(lineNo);
                return false;
            }

            // Older files omit this metadata and retain their original defaults.
            ss >> std::ws;
            if (!ss.eof()) {
                std::string transitionsCsv;
                if (!(ss >> track.updateMode >> std::quoted(transitionsCsv)) ||
                    track.updateMode < 0 || track.updateMode > 2 ||
                    !parseCsvFloats(transitionsCsv, track.transitions) ||
                    (!track.transitions.empty() && track.transitions.size() != track.times.size())) {
                    error = "invalid track metadata at line " + std::to_string(lineNo);
                    return false;
                }
                ss >> std::ws;
                if (!ss.eof()) {
                    int wrap = 0;
                    if (!(ss >> wrap) || (wrap != 0 && wrap != 1)) {
                        error = "invalid track loop flag at line " + std::to_string(lineNo);
                        return false;
                    }
                    track.loopWrap = wrap != 0;
                }
            }
            if (!std::is_sorted(track.times.begin(), track.times.end())) {
                error = "unordered track times at line " + std::to_string(lineNo);
                return false;
            }

            if (track.valueWidth <= 0) {
                error = "invalid track width at line " + std::to_string(lineNo);
                return false;
            }
            if (track.interpMode < 0) {
                error = "invalid track interp at line " + std::to_string(lineNo);
                return false;
            }
            if (!track.times.empty() && static_cast<int>(track.values.size()) != static_cast<int>(track.times.size()) * track.valueWidth) {
                error = "track values/times mismatch at line " + std::to_string(lineNo);
                return false;
            }

            track.clipLength = current.length;
            finalizeTrackMeta(track);
            current.tracks.push_back(std::move(track));
            continue;
        }

        if (kind == "method_call" || kind == "method_call_values") {
            if (!inAnimation) {
                error = "method_call without animation block at line " + std::to_string(lineNo);
                return false;
            }

            AutoplayMethodCall call;
            if (!(ss >> std::quoted(call.targetPath)) || !readSceneFloat(ss, call.time) ||
                    !(ss >> std::quoted(call.method)) || call.method.empty()) {
                error = "invalid method_call directive at line " + std::to_string(lineNo);
                return false;
            }
            if (kind == "method_call_values") {
                unsigned deferred = 0;
                unsigned count = 0;
                if (!(ss >> deferred >> count) || deferred > 1 || count > 64) {
                    error = "invalid method call options at line " + std::to_string(lineNo);
                    return false;
                }
                call.deferred = deferred == 1;
                auto& args = call.arguments.emplace();
                for (unsigned i = 0; i < count; ++i) {
                    SceneValue argument;
                    if (!readSceneValue(ss, argument)) {
                        error = "invalid method argument at line " + std::to_string(lineNo);
                        return false;
                    }
                    args.push_back(std::move(argument));
                }
                if (!(ss >> std::ws).eof()) {
                    error = "extra method arguments at line " + std::to_string(lineNo);
                    return false;
                }
            } else if (!(ss >> std::quoted(call.argsRaw))) {
                error = "invalid legacy method arguments at line " + std::to_string(lineNo);
                return false;
            }
            current.methodCalls.push_back(std::move(call));
            continue;
        }

        if (kind == "audio_call") {
            if (!inAnimation) {
                error = "audio_call without animation block at line " + std::to_string(lineNo);
                return false;
            }

            AutoplayAudioCall call;
            if (!(ss >> std::quoted(call.targetPath)
                    >> call.time
                    >> std::quoted(call.streamPath)
                    >> call.startOffset
                    >> call.endOffset)) {
                error = "invalid audio_call directive at line " + std::to_string(lineNo);
                return false;
            }
            if (call.streamPath.empty()) {
                error = "empty stream in audio_call at line " + std::to_string(lineNo);
                return false;
            }
            current.audioCalls.push_back(std::move(call));
            continue;
        }

        if (kind == "end_animation") {
            if (inAnimation) {
                std::stable_sort(current.methodCalls.begin(), current.methodCalls.end(),
                    [](const AutoplayMethodCall& a, const AutoplayMethodCall& b) {
                        return a.time < b.time;
                    });
                std::stable_sort(current.audioCalls.begin(), current.audioCalls.end(),
                    [](const AutoplayAudioCall& a, const AutoplayAudioCall& b) {
                        return a.time < b.time;
                    });
                parsed.animations.push_back(std::move(current));
                current = AutoplayAnimation();
                inAnimation = false;
            }
            continue;
        }

        error = "unknown autoplay directive '" + kind + "' at line " + std::to_string(lineNo);
        return false;
    }

    if (inAnimation) {
        std::stable_sort(current.methodCalls.begin(), current.methodCalls.end(),
            [](const AutoplayMethodCall& a, const AutoplayMethodCall& b) {
                return a.time < b.time;
            });
        std::stable_sort(current.audioCalls.begin(), current.audioCalls.end(),
            [](const AutoplayAudioCall& a, const AutoplayAudioCall& b) {
                return a.time < b.time;
            });
        parsed.animations.push_back(std::move(current));
    }

    out = std::move(parsed);
    return true;
}

} // namespace content
