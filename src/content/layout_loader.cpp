#include "layout_loader.h"
#include "binary_io.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <cstdint>
#include <limits>
#include <unordered_map>

namespace content {

namespace {

bool readWholeLayoutFile(const std::string& path, std::vector<uint8_t>& out) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return false;
    std::fseek(fp, 0, SEEK_END);
    const long sz = std::ftell(fp);
    std::fseek(fp, 0, SEEK_SET);
    if (sz < 0) { std::fclose(fp); return false; }
    out.resize(static_cast<size_t>(sz));
    const size_t rd = sz > 0 ? std::fread(out.data(), 1, out.size(), fp) : 0u;
    std::fclose(fp);
    return rd == out.size();
}

void writeBinding(BinaryWriter& w, const LayoutManagerBinding& b) {
    w.writeString(b.field);
    w.writeString(b.kind);
    w.writeStringVector(b.stringValues);
    w.writeF32Vector(b.floatValues);
    w.writeI32Vector(b.intValues);
    w.writeVec3(b.vec3Value);
    w.writeF32(b.floatValue);
    w.writeI32(b.intValue);
    w.writeBool(b.boolValue);
}

bool readBinding(BinaryReader& r, LayoutManagerBinding& b) {
    int32_t iv = 0;
    if (!r.readString(b.field) || !r.readString(b.kind) ||
        !r.readStringVector(b.stringValues) || !r.readF32Vector(b.floatValues) ||
        !r.readI32Vector(b.intValues) || !r.readVec3(b.vec3Value) ||
        !r.readF32(b.floatValue) || !r.readI32(iv) || !r.readBool(b.boolValue)) {
        return false;
    }
    b.intValue = iv;
    return true;
}

template<std::size_t Size>
bool parseFloatArray(std::istringstream& ss, std::array<float, Size>& out) {
    for (float& value : out) {
        if (!readSceneFloat(ss, value)) return false;
    }
    return true;
}

bool parseSignalConnection(std::istringstream& ss, LayoutSignalConnection& connection) {
    unsigned dispatch = 0;
    unsigned boundCount = 0;
    if (!(ss >> std::quoted(connection.sourcePath) >> std::quoted(connection.signal)
             >> std::quoted(connection.targetPath) >> std::quoted(connection.method)
             >> connection.emittedArguments >> connection.unbindArguments >> dispatch >> boundCount) ||
            connection.sourcePath.empty() || connection.targetPath.empty() ||
            connection.signal.empty() || connection.method.empty() ||
            connection.unbindArguments > connection.emittedArguments ||
            connection.emittedArguments > 64 || boundCount > 64 || dispatch > 3) {
        return false;
    }
    // Existing records use 0/1. Bit 1 adds deferred delivery.
    connection.once = (dispatch & 1) != 0;
    connection.deferred = (dispatch & 2) != 0;
    for (unsigned i = 0; i < boundCount; ++i) {
        SceneValue value;
        if (!readSceneValue(ss, value)) return false;
        connection.boundArguments.push_back(std::move(value));
    }
    return (ss >> std::ws).eof();
}

bool parseManagerHeader(std::istringstream& ss, LayoutManager& out) {
    return static_cast<bool>(
        ss >> std::quoted(out.path)
           >> std::quoted(out.type)
           >> std::quoted(out.scriptPath)
    );
}

bool parseManagerBindingHeader(std::istringstream& ss, std::string& managerPath, LayoutManagerBinding& out) {
    return static_cast<bool>(
        ss >> std::quoted(managerPath)
           >> std::quoted(out.kind)
           >> std::quoted(out.field)
    );
}

// The extractor encodes embedded newlines (dialogue line breaks) as the 2-char
// sequence \n (the only escape it emits — quotes/backslashes are stripped).
std::string decodeLayoutString(std::string s) {
    std::size_t pos = 0;
    while ((pos = s.find("\\n", pos)) != std::string::npos) {
        s.replace(pos, 2, "\n");
        ++pos;
    }
    return s;
}

// Shared payload parser for manager_bind and resource_prop records (same
// per-kind encodings, produced by the extractor's binding_payload()).
bool parseBindingPayload(std::istringstream& ss, LayoutManagerBinding& binding,
                         std::string& error, int lineNo) {
    const std::string& kind = binding.kind;
    if (kind == "node" || kind == "string" || kind == "raw" ||
        kind == "audio" || kind == "res" || kind == "packed_scene" || kind == "material" || kind == "texture") {
        std::string value;
        if (!(ss >> std::quoted(value))) {
            error = "invalid binding string payload at line " + std::to_string(lineNo);
            return false;
        }
        binding.stringValues.push_back(decodeLayoutString(std::move(value)));
        return true;
    }
    if (kind == "node_array" || kind == "str_array" ||
        kind == "audio_array" || kind == "res_array" || kind == "texture_array") {
        int count = 0;
        if (!(ss >> count) || count < 0) {
            error = "invalid binding string-array count at line " + std::to_string(lineNo);
            return false;
        }
        binding.stringValues.reserve(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i) {
            std::string value;
            if (!(ss >> std::quoted(value))) {
                error = "invalid binding string-array payload at line " + std::to_string(lineNo);
                return false;
            }
            binding.stringValues.push_back(decodeLayoutString(std::move(value)));
        }
        return true;
    }
    if (kind == "vec3") {
        if (!(ss >> binding.vec3Value.x >> binding.vec3Value.y >> binding.vec3Value.z)) {
            error = "invalid binding vec3 payload at line " + std::to_string(lineNo);
            return false;
        }
        return true;
    }
    if (kind == "vec2") {
        if (!(ss >> binding.vec3Value.x >> binding.vec3Value.y)) {
            error = "invalid binding vec2 payload at line " + std::to_string(lineNo);
            return false;
        }
        return true;
    }
    if (kind == "bool") {
        int value = 0;
        if (!(ss >> value)) {
            error = "invalid binding bool payload at line " + std::to_string(lineNo);
            return false;
        }
        binding.boolValue = (value != 0);
        return true;
    }
    if (kind == "int") {
        if (!(ss >> binding.intValue)) {
            error = "invalid binding int payload at line " + std::to_string(lineNo);
            return false;
        }
        return true;
    }
    if (kind == "float") {
        if (!(ss >> binding.floatValue)) {
            error = "invalid binding float payload at line " + std::to_string(lineNo);
            return false;
        }
        return true;
    }
    if (kind == "bool_array") {
        int count = 0;
        if (!(ss >> count) || count < 0) {
            error = "invalid binding bool_array count at line " + std::to_string(lineNo);
            return false;
        }
        binding.intValues.reserve(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i) {
            int value = 0;
            if (!(ss >> value)) {
                error = "invalid binding bool_array payload at line " + std::to_string(lineNo);
                return false;
            }
            binding.intValues.push_back(value);
        }
        return true;
    }
    if (kind == "float_array" || kind == "vec3_array") {
        int count = 0;
        if (!(ss >> count) || count < 0) {
            error = "invalid binding float_array count at line " + std::to_string(lineNo);
            return false;
        }
        const int components = (kind == "vec3_array") ? count * 3 : count;
        binding.floatValues.reserve(static_cast<std::size_t>(components));
        for (int i = 0; i < components; ++i) {
            float value = 0.0f;
            if (!(ss >> value)) {
                error = "invalid binding float payload at line " + std::to_string(lineNo);
                return false;
            }
            binding.floatValues.push_back(value);
        }
        return true;
    }
    error = "unsupported binding kind '" + kind + "' at line " + std::to_string(lineNo);
    return false;
}

} // namespace

bool saveSceneLayoutToBinaryFile(const std::string& path, const SceneLayout& layout, std::string& error) {
    BinaryWriter w;
    w.writeRaw("OBL1", 4);
    w.writeU32(1u);

    w.writeString(layout.prefabName);

    // Camera
    w.writeBool(layout.camera.hasTransform);
    w.writeF32Array(layout.camera.transform);
    w.writeF32(layout.camera.fovDegrees);
    w.writeF32(layout.camera.nearClip);
    w.writeF32(layout.camera.farClip);
    w.writeU32(layout.camera.cullMask);
    w.writeF32(layout.camera.lerpDuration);
    w.writeBool(layout.camera.panSoundEnabled);

    // Shakers
    w.writeF32(layout.shakers.cameraIntensity);
    w.writeF32(layout.shakers.cameraDuration);
    w.writeF32(layout.shakers.textDelay);
    w.writeF32(layout.shakers.textOffset1);
    w.writeF32(layout.shakers.textOffset2);
    w.writeF32(layout.shakers.shotgunDelay);
    w.writeF32(layout.shakers.shotgunOffset1);
    w.writeF32(layout.shakers.shotgunOffset2);

    // Camera sockets
    w.writeU32(static_cast<uint32_t>(layout.cameraSockets.size()));
    for (const auto& s : layout.cameraSockets) {
        w.writeString(s.socketName);
        w.writeVec3(s.pos);
        w.writeVec3(s.rotDegrees);
        w.writeF32(s.fovDegrees);
    }

    // Particles
    w.writeU32(static_cast<uint32_t>(layout.particles.size()));
    for (const auto& p : layout.particles) { w.writeString(p.path); w.writeString(p.data); }

    // MeshRender
    w.writeU32(static_cast<uint32_t>(layout.meshRender.size()));
    for (const auto& m : layout.meshRender) {
        w.writeString(m.path);
        w.writeI32(m.cullMode);
        w.writeI32(m.shadingMode);
        w.writeI32(m.textureFilter);
        w.writeI32(m.materialTransparency);
        w.writeF32(m.transparency);
    }

    // Environments
    w.writeU32(static_cast<uint32_t>(layout.environments.size()));
    for (const auto& e : layout.environments) {
        w.writeString(e.path);
        w.writeBool(e.enabled);
        w.writeF32(e.brightness);
        w.writeF32(e.contrast);
        w.writeF32(e.saturation);
        w.writeI32(e.backgroundMode);
        w.writeString(e.skyTexture);
        w.writeF32(e.skyEnergy);
        w.writeVec3(e.skyRotation);
        w.writeF32Array(e.background);
        w.writeF32Array(e.ambientColor);
        w.writeF32(e.ambientEnergy);
        w.writeF32(e.exposure);
        w.writeI32(e.tonemapMode);
        w.writeBool(e.fogEnabled);
        w.writeF32(e.fogDensity);
        w.writeF32(e.fogEnergy);
        w.writeF32(e.fogHeight);
        w.writeF32(e.fogHeightDensity);
        w.writeF32Array(e.fogColor);
    }

    // Signal connections
    w.writeU32(static_cast<uint32_t>(layout.signalConnections.size()));
    for (const auto& c : layout.signalConnections) {
        w.writeString(c.sourcePath);
        w.writeString(c.targetPath);
        w.writeString(c.signal);
        w.writeString(c.method);
        w.writeU32(c.emittedArguments);
        w.writeU32(c.unbindArguments);
        w.writeBool(c.once);
        w.writeBool(c.deferred);
        w.writeU32(static_cast<uint32_t>(c.boundArguments.size()));
        for (const auto& v : c.boundArguments) w.writeSceneValue(v);
    }

    // Child orders
    w.writeU32(static_cast<uint32_t>(layout.childOrders.size()));
    for (const auto& o : layout.childOrders) { w.writeString(o.parent); w.writeStringVector(o.names); }

    // Surfaces
    w.writeU32(static_cast<uint32_t>(layout.surfaces.size()));
    for (const auto& s : layout.surfaces) { w.writeString(s.path); w.writeString(s.owner); w.writeI32(s.index); }

    // Materials
    w.writeU32(static_cast<uint32_t>(layout.materials.size()));
    for (const auto& m : layout.materials) {
        w.writeString(m.id);
        w.writeString(m.texture);
        w.writeVec4(m.albedo);
        w.writeVec4(m.emission);
        w.writeBool(m.emissionEnabled);
        w.writeF32(m.energy);
        w.writeF32(m.metallic);
        w.writeF32(m.roughness);
        w.writeI32(m.transparency);
        w.writeI32(m.depthDrawMode);
    }

    // Material links
    w.writeU32(static_cast<uint32_t>(layout.materialLinks.size()));
    for (const auto& l : layout.materialLinks) { w.writeString(l.path); w.writeString(l.material); w.writeBool(l.overrideAll); }

    // Generic nodes
    w.writeU32(static_cast<uint32_t>(layout.genericNodes.size()));
    for (const auto& n : layout.genericNodes) { w.writeString(n.path); w.writeString(n.type); w.writeBool(n.visible); }

    // UI nodes
    w.writeU32(static_cast<uint32_t>(layout.uiNodes.size()));
    for (const auto& u : layout.uiNodes) {
        w.writeBool(u.authoredLayout);
        w.writeVec4(u.anchors);
        w.writeVec4(u.offsets);
        w.writeI32(u.growH);
        w.writeI32(u.growV);
        std::vector<std::string> locKeys;
        locKeys.reserve(u.minimumByLocale.size());
        for (const auto& kv : u.minimumByLocale) locKeys.push_back(kv.first);
        std::sort(locKeys.begin(), locKeys.end());
        w.writeU32(static_cast<uint32_t>(locKeys.size()));
        for (const auto& k : locKeys) { w.writeString(k); w.writeVec2(u.minimumByLocale.at(k)); }
        w.writeString(u.path);
        w.writeString(u.type);
        w.writeBool(u.visible);
        w.writeF32(u.left); w.writeF32(u.top); w.writeF32(u.right); w.writeF32(u.bottom);
        w.writeVec2(u.scale);
        w.writeVec2(u.pivot);
        w.writeF32(u.rotation);
        w.writeVec4(u.modulate);
        w.writeVec4(u.selfModulate);
        w.writeVec4(u.color);
        w.writeVec4(u.fontColor);
        w.writeI32(u.fontSize);
        w.writeI32(u.horizontalAlignment);
        w.writeI32(u.verticalAlignment);
        w.writeI32(u.zIndex);
        w.writeI32(u.mouseFilter);
        w.writeI32(u.focusMode);
        w.writeBool(u.disabled);
        w.writeI32(u.maxLinesVisible);
        w.writeI32(u.visibleCharacters);
        w.writeF32(u.visibleRatio);
        w.writeVec4(u.patchMargins);
        w.writeF32(u.patchScale);
        w.writeBool(u.patchDrawCenter);
        w.writeString(u.fontResourcePath);
        w.writeString(u.texturePath);
        w.writeString(u.text);
    }

    // Managers
    w.writeU32(static_cast<uint32_t>(layout.managers.size()));
    for (const auto& m : layout.managers) {
        w.writeString(m.path);
        w.writeString(m.type);
        w.writeString(m.scriptPath);
        w.writeU32(static_cast<uint32_t>(m.bindings.size()));
        for (const auto& b : m.bindings) writeBinding(w, b);
    }

    // Resources
    w.writeU32(static_cast<uint32_t>(layout.resources.size()));
    for (const auto& res : layout.resources) {
        w.writeString(res.id);
        w.writeString(res.scriptPath);
        w.writeU32(static_cast<uint32_t>(res.props.size()));
        for (const auto& p : res.props) writeBinding(w, p);
    }

    // Speakers
    w.writeU32(static_cast<uint32_t>(layout.speakers.size()));
    for (const auto& s : layout.speakers) {
        w.writeString(s.path);
        w.writeString(s.streamPath);
        w.writeF32(s.volumeDb);
        w.writeF32(s.pitchScale);
        w.writeString(s.bus);
        w.writeBool(s.autoplay);
        w.writeBool(s.looping);
        w.writeI32(s.maxPolyphony);
    }

    // Audio buses
    w.writeU32(static_cast<uint32_t>(layout.audioBuses.size()));
    for (const auto& b : layout.audioBuses) {
        w.writeString(b.name);
        w.writeString(b.send);
        w.writeF32(b.volumeDb);
        w.writeBool(b.mute);
    }

    // Audio low pass
    w.writeU32(static_cast<uint32_t>(layout.audioLowPass.size()));
    for (const auto& lp : layout.audioLowPass) {
        w.writeI32(lp.bus);
        w.writeI32(lp.slot);
        w.writeF32(lp.effect.cutoff_hz);
        w.writeF32(lp.effect.resonance);
        w.writeBool(lp.effect.enabled);
    }

    // Audio server properties
    w.writeU32(static_cast<uint32_t>(layout.audioServerProperties.size()));
    for (const auto& p : layout.audioServerProperties) {
        w.writeString(p.name);
        w.writeString(p.className);
        w.writeString(p.hintString);
        w.writeI32(p.type);
        w.writeI32(p.hint);
        w.writeI32(p.usage);
    }

    // Project settings
    w.writeU32(static_cast<uint32_t>(layout.projectSettings.size()));
    for (const auto& p : layout.projectSettings) {
        w.writeString(p.name);
        w.writeSceneValue(p.value);
    }

    // Colliders
    w.writeU32(static_cast<uint32_t>(layout.colliders.size()));
    for (const auto& c : layout.colliders) {
        w.writeString(c.bodyPath);
        w.writeString(c.shapePath);
        w.writeI32(c.kind);
        w.writeF32Array(c.transform);
        w.writeVec3(c.size);
        w.writeF32(c.radius);
        w.writeF32(c.height);
        w.writeF32Vector(c.triangles);
    }

    // Physics states
    w.writeU32(static_cast<uint32_t>(layout.physicsStates.size()));
    for (const auto& ps : layout.physicsStates) {
        w.writeString(ps.path);
        w.writeU32(ps.layer);
        w.writeU32(ps.mask);
        w.writeBool(ps.disabled);
    }

    // Music tracks
    w.writeU32(static_cast<uint32_t>(layout.musicTracks.size()));
    for (const auto& t : layout.musicTracks) {
        w.writeString(t.trackName);
        w.writeString(t.audioPath);
        w.writeString(t.audioSecondLoopPath);
        w.writeI32(t.batchIndex);
        w.writeF32(t.defaultLowPassHz);
        w.writeF32(t.bpmIncrement);
    }

    // Node3Ds
    w.writeU32(static_cast<uint32_t>(layout.nodes.size()));
    for (const auto& n : layout.nodes) {
        w.writeString(n.path);
        w.writeString(n.type);
        w.writeString(n.text);
        w.writeString(n.fontResourcePath);
        w.writeVec4(n.modulate);
        w.writeVec4(n.fontColor);
        w.writeI32(n.fontSize);
        w.writeF32(n.pixelSize);
        w.writeI32(n.horizontalAlignment);
        w.writeI32(n.verticalAlignment);
        w.writeF32(n.lineSpacing);
        w.writeBool(n.shaded);
        w.writeBool(n.noDepthTest);
        w.writeF32(n.transparency);
        w.writeBool(n.visible);
        w.writeF32Array(n.transform);
    }

    // Instances
    w.writeU32(static_cast<uint32_t>(layout.instances.size()));
    for (const auto& inst : layout.instances) {
        w.writeString(inst.path);
        w.writeString(inst.meshFile);
        w.writeString(inst.overrideTexture);
        w.writeI32(inst.blendMode);
        w.writeU32(inst.layers);
        w.writeBool(inst.visible);
        w.writeF32(inst.visibilityRangeEnd);
        w.writeF32Array(inst.transform);
    }

    // Lights
    w.writeU32(static_cast<uint32_t>(layout.lights.size()));
    for (const auto& l : layout.lights) {
        w.writeString(l.path);
        w.writeF32(l.position[0]); w.writeF32(l.position[1]); w.writeF32(l.position[2]);
        w.writeF32(l.color[0]); w.writeF32(l.color[1]); w.writeF32(l.color[2]);
        w.writeF32(l.energy);
        w.writeF32(l.range);
        w.writeF32(l.attenuation);
        w.writeBool(l.visible);
        w.writeU32(l.cullMask);
        w.writeBool(l.negative);
        w.writeBool(l.shadow);
        w.writeBool(l.directional);
        w.writeF32(l.direction[0]); w.writeF32(l.direction[1]); w.writeF32(l.direction[2]);
    }

    // Skins
    w.writeU32(static_cast<uint32_t>(layout.skins.size()));
    for (const auto& s : layout.skins) {
        w.writeString(s.path);
        w.writeString(s.file);
        w.writeString(s.skeleton);
        w.writeU32(static_cast<uint32_t>(s.binds.size()));
        for (const auto& b : s.binds) { w.writeString(b.bone); w.writeF32Array(b.transform); }
    }

    // Bone attachments
    w.writeU32(static_cast<uint32_t>(layout.boneAttachments.size()));
    for (const auto& a : layout.boneAttachments) {
        w.writeString(a.path); w.writeString(a.skeleton); w.writeString(a.bone);
    }

    // Bone poses
    w.writeU32(static_cast<uint32_t>(layout.bonePoses.size()));
    for (const auto& p : layout.bonePoses) {
        w.writeString(p.skeleton); w.writeString(p.bone); w.writeF32Array(p.transform);
    }

    FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) { error = "failed to write binary layout: " + path; return false; }
    const size_t wr = std::fwrite(w.buf.data(), 1, w.buf.size(), fp);
    std::fclose(fp);
    if (wr != w.buf.size()) { error = "short write binary layout: " + path; return false; }
    return true;
}

bool loadSceneLayoutFromBinary(const uint8_t* data, size_t size, SceneLayout& out, std::string& error) {
    if (!data || size < 8 || std::memcmp(data, "OBL1", 4) != 0) {
        error = "invalid binary layout magic";
        return false;
    }
    BinaryReader r(data + 4, size - 4);
    uint32_t version = 0;
    if (!r.readU32(version) || version != 1u) {
        error = "unsupported binary layout version";
        return false;
    }

    SceneLayout parsed;
    if (!r.readString(parsed.prefabName)) { error = "binary layout prefabName"; return false; }

    // Camera
    if (!r.readBool(parsed.camera.hasTransform) || !r.readF32Array(parsed.camera.transform) ||
        !r.readF32(parsed.camera.fovDegrees) || !r.readF32(parsed.camera.nearClip) ||
        !r.readF32(parsed.camera.farClip) || !r.readU32(parsed.camera.cullMask) ||
        !r.readF32(parsed.camera.lerpDuration) || !r.readBool(parsed.camera.panSoundEnabled)) {
        error = "binary layout camera"; return false;
    }

    // Shakers
    if (!r.readF32(parsed.shakers.cameraIntensity) || !r.readF32(parsed.shakers.cameraDuration) ||
        !r.readF32(parsed.shakers.textDelay) || !r.readF32(parsed.shakers.textOffset1) ||
        !r.readF32(parsed.shakers.textOffset2) || !r.readF32(parsed.shakers.shotgunDelay) ||
        !r.readF32(parsed.shakers.shotgunOffset1) || !r.readF32(parsed.shakers.shotgunOffset2)) {
        error = "binary layout shakers"; return false;
    }

    uint32_t n = 0;
    auto readCount = [&](uint32_t& c) { return r.readU32(c) && c <= 1000000u; };

    // Camera sockets
    if (!readCount(n)) { error = "binary layout sockets"; return false; }
    parsed.cameraSockets.resize(n);
    for (auto& s : parsed.cameraSockets) {
        if (!r.readString(s.socketName) || !r.readVec3(s.pos) || !r.readVec3(s.rotDegrees) || !r.readF32(s.fovDegrees)) {
            error = "binary layout socket"; return false;
        }
    }

    // Particles
    if (!readCount(n)) { error = "binary layout particles"; return false; }
    parsed.particles.resize(n);
    for (auto& p : parsed.particles) if (!r.readString(p.path) || !r.readString(p.data)) { error = "binary layout particle"; return false; }

    // MeshRender
    if (!readCount(n)) { error = "binary layout meshRender"; return false; }
    parsed.meshRender.resize(n);
    for (auto& m : parsed.meshRender) {
        int32_t cm = 0, sm = 0, tf = 0, mt = -1;
        if (!r.readString(m.path) || !r.readI32(cm) || !r.readI32(sm) || !r.readI32(tf) || !r.readI32(mt) || !r.readF32(m.transparency)) {
            error = "binary layout meshRender item"; return false;
        }
        m.cullMode = cm; m.shadingMode = sm; m.textureFilter = tf; m.materialTransparency = mt;
    }

    // Environments
    if (!readCount(n)) { error = "binary layout environments"; return false; }
    parsed.environments.resize(n);
    for (auto& e : parsed.environments) {
        int32_t bgm = 0, tmm = 0;
        if (!r.readString(e.path) || !r.readBool(e.enabled) ||
            !r.readF32(e.brightness) || !r.readF32(e.contrast) || !r.readF32(e.saturation) ||
            !r.readI32(bgm) || !r.readString(e.skyTexture) || !r.readF32(e.skyEnergy) ||
            !r.readVec3(e.skyRotation) || !r.readF32Array(e.background) ||
            !r.readF32Array(e.ambientColor) || !r.readF32(e.ambientEnergy) ||
            !r.readF32(e.exposure) || !r.readI32(tmm) || !r.readBool(e.fogEnabled) ||
            !r.readF32(e.fogDensity) || !r.readF32(e.fogEnergy) || !r.readF32(e.fogHeight) ||
            !r.readF32(e.fogHeightDensity) || !r.readF32Array(e.fogColor)) {
            error = "binary layout env"; return false;
        }
        e.backgroundMode = bgm; e.tonemapMode = tmm;
    }

    // Signal connections
    if (!readCount(n)) { error = "binary layout signals"; return false; }
    parsed.signalConnections.resize(n);
    for (auto& c : parsed.signalConnections) {
        uint32_t bc = 0;
        if (!r.readString(c.sourcePath) || !r.readString(c.targetPath) ||
            !r.readString(c.signal) || !r.readString(c.method) ||
            !r.readU32(c.emittedArguments) || !r.readU32(c.unbindArguments) ||
            !r.readBool(c.once) || !r.readBool(c.deferred) || !readCount(bc)) {
            error = "binary layout signal"; return false;
        }
        c.boundArguments.resize(bc);
        for (uint32_t i = 0; i < bc; ++i) if (!r.readSceneValue(c.boundArguments[i])) { error = "binary layout signal arg"; return false; }
    }

    // Child orders
    if (!readCount(n)) { error = "binary layout childOrders"; return false; }
    parsed.childOrders.resize(n);
    for (auto& o : parsed.childOrders) if (!r.readString(o.parent) || !r.readStringVector(o.names)) { error = "binary layout childOrder"; return false; }

    // Surfaces
    if (!readCount(n)) { error = "binary layout surfaces"; return false; }
    parsed.surfaces.resize(n);
    for (auto& s : parsed.surfaces) {
        int32_t idx = 0;
        if (!r.readString(s.path) || !r.readString(s.owner) || !r.readI32(idx)) { error = "binary layout surface"; return false; }
        s.index = idx;
    }

    // Materials
    if (!readCount(n)) { error = "binary layout materials"; return false; }
    parsed.materials.resize(n);
    for (auto& m : parsed.materials) {
        int32_t tr = 0, dd = 0;
        if (!r.readString(m.id) || !r.readString(m.texture) || !r.readVec4(m.albedo) || !r.readVec4(m.emission) ||
            !r.readBool(m.emissionEnabled) || !r.readF32(m.energy) || !r.readF32(m.metallic) ||
            !r.readF32(m.roughness) || !r.readI32(tr) || !r.readI32(dd)) {
            error = "binary layout material"; return false;
        }
        m.transparency = tr; m.depthDrawMode = dd;
    }

    // Material links
    if (!readCount(n)) { error = "binary layout materialLinks"; return false; }
    parsed.materialLinks.resize(n);
    for (auto& l : parsed.materialLinks) if (!r.readString(l.path) || !r.readString(l.material) || !r.readBool(l.overrideAll)) { error = "binary layout matLink"; return false; }

    // Generic nodes
    if (!readCount(n)) { error = "binary layout genericNodes"; return false; }
    parsed.genericNodes.resize(n);
    for (auto& g : parsed.genericNodes) if (!r.readString(g.path) || !r.readString(g.type) || !r.readBool(g.visible)) { error = "binary layout genericNode"; return false; }

    // UI nodes
    if (!readCount(n)) { error = "binary layout uiNodes"; return false; }
    parsed.uiNodes.resize(n);
    for (auto& u : parsed.uiNodes) {
        int32_t gh = 0, gv = 0, fs = 0, ha = 0, va = 0, zi = 0, mf = 0, fm = 0, mlv = 0, vc = 0;
        uint32_t locN = 0;
        if (!r.readBool(u.authoredLayout) || !r.readVec4(u.anchors) || !r.readVec4(u.offsets) ||
            !r.readI32(gh) || !r.readI32(gv) || !readCount(locN)) {
            error = "binary layout ui header"; return false;
        }
        u.growH = gh; u.growV = gv;
        u.minimumByLocale.reserve(locN);
        for (uint32_t i = 0; i < locN; ++i) {
            std::string k; Vec2 v{};
            if (!r.readString(k) || !r.readVec2(v)) { error = "binary layout ui locale"; return false; }
            u.minimumByLocale.emplace(std::move(k), v);
        }
        if (!r.readString(u.path) || !r.readString(u.type) || !r.readBool(u.visible) ||
            !r.readF32(u.left) || !r.readF32(u.top) || !r.readF32(u.right) || !r.readF32(u.bottom) ||
            !r.readVec2(u.scale) || !r.readVec2(u.pivot) || !r.readF32(u.rotation) ||
            !r.readVec4(u.modulate) || !r.readVec4(u.selfModulate) || !r.readVec4(u.color) || !r.readVec4(u.fontColor) ||
            !r.readI32(fs) || !r.readI32(ha) || !r.readI32(va) || !r.readI32(zi) ||
            !r.readI32(mf) || !r.readI32(fm) || !r.readBool(u.disabled) ||
            !r.readI32(mlv) || !r.readI32(vc) || !r.readF32(u.visibleRatio) ||
            !r.readVec4(u.patchMargins) || !r.readF32(u.patchScale) || !r.readBool(u.patchDrawCenter) ||
            !r.readString(u.fontResourcePath) || !r.readString(u.texturePath) || !r.readString(u.text)) {
            error = "binary layout ui body"; return false;
        }
        u.fontSize = fs; u.horizontalAlignment = ha; u.verticalAlignment = va; u.zIndex = zi;
        u.mouseFilter = mf; u.focusMode = fm; u.maxLinesVisible = mlv; u.visibleCharacters = vc;
    }

    // Managers
    if (!readCount(n)) { error = "binary layout managers"; return false; }
    parsed.managers.resize(n);
    for (auto& m : parsed.managers) {
        uint32_t bc = 0;
        if (!r.readString(m.path) || !r.readString(m.type) || !r.readString(m.scriptPath) || !readCount(bc)) {
            error = "binary layout manager"; return false;
        }
        m.bindings.resize(bc);
        for (auto& b : m.bindings) if (!readBinding(r, b)) { error = "binary layout binding"; return false; }
    }

    // Resources
    if (!readCount(n)) { error = "binary layout resources"; return false; }
    parsed.resources.resize(n);
    for (auto& res : parsed.resources) {
        uint32_t pc = 0;
        if (!r.readString(res.id) || !r.readString(res.scriptPath) || !readCount(pc)) {
            error = "binary layout resource"; return false;
        }
        res.props.resize(pc);
        for (auto& p : res.props) if (!readBinding(r, p)) { error = "binary layout res prop"; return false; }
    }

    // Speakers
    if (!readCount(n)) { error = "binary layout speakers"; return false; }
    parsed.speakers.resize(n);
    for (auto& s : parsed.speakers) {
        int32_t mp = 1;
        if (!r.readString(s.path) || !r.readString(s.streamPath) || !r.readF32(s.volumeDb) ||
            !r.readF32(s.pitchScale) || !r.readString(s.bus) || !r.readBool(s.autoplay) ||
            !r.readBool(s.looping) || !r.readI32(mp)) {
            error = "binary layout speaker"; return false;
        }
        s.maxPolyphony = mp;
    }

    // Audio buses
    if (!readCount(n)) { error = "binary layout audioBuses"; return false; }
    parsed.audioBuses.resize(n);
    for (auto& b : parsed.audioBuses) {
        if (!r.readString(b.name) || !r.readString(b.send) || !r.readF32(b.volumeDb) || !r.readBool(b.mute)) {
            error = "binary layout audioBus"; return false;
        }
    }

    // Audio low pass
    if (!readCount(n)) { error = "binary layout audioLowPass"; return false; }
    parsed.audioLowPass.resize(n);
    for (auto& lp : parsed.audioLowPass) {
        int32_t bus = 0, slot = 0;
        if (!r.readI32(bus) || !r.readI32(slot) || !r.readF32(lp.effect.cutoff_hz) ||
            !r.readF32(lp.effect.resonance) || !r.readBool(lp.effect.enabled)) {
            error = "binary layout lowPass"; return false;
        }
        lp.bus = bus; lp.slot = slot;
    }

    // Audio server properties
    if (!readCount(n)) { error = "binary layout audioServerProps"; return false; }
    parsed.audioServerProperties.resize(n);
    for (auto& p : parsed.audioServerProperties) {
        int32_t t = 0, h = 0, u = 0;
        if (!r.readString(p.name) || !r.readString(p.className) || !r.readString(p.hintString) ||
            !r.readI32(t) || !r.readI32(h) || !r.readI32(u)) {
            error = "binary layout audioServerProp"; return false;
        }
        p.type = t; p.hint = h; p.usage = u;
    }

    // Project settings
    if (!readCount(n)) { error = "binary layout projectSettings"; return false; }
    parsed.projectSettings.resize(n);
    for (auto& p : parsed.projectSettings) {
        if (!r.readString(p.name) || !r.readSceneValue(p.value)) { error = "binary layout projectSetting"; return false; }
    }

    // Colliders
    if (!readCount(n)) { error = "binary layout colliders"; return false; }
    parsed.colliders.resize(n);
    for (auto& c : parsed.colliders) {
        int32_t k = 0;
        if (!r.readString(c.bodyPath) || !r.readString(c.shapePath) || !r.readI32(k) ||
            !r.readF32Array(c.transform) || !r.readVec3(c.size) || !r.readF32(c.radius) ||
            !r.readF32(c.height) || !r.readF32Vector(c.triangles)) {
            error = "binary layout collider"; return false;
        }
        c.kind = k;
    }

    // Physics states
    if (!readCount(n)) { error = "binary layout physicsStates"; return false; }
    parsed.physicsStates.resize(n);
    for (auto& ps : parsed.physicsStates) {
        if (!r.readString(ps.path) || !r.readU32(ps.layer) || !r.readU32(ps.mask) || !r.readBool(ps.disabled)) {
            error = "binary layout physicsState"; return false;
        }
    }

    // Music tracks
    if (!readCount(n)) { error = "binary layout musicTracks"; return false; }
    parsed.musicTracks.resize(n);
    for (auto& t : parsed.musicTracks) {
        int32_t bi = 0;
        if (!r.readString(t.trackName) || !r.readString(t.audioPath) || !r.readString(t.audioSecondLoopPath) ||
            !r.readI32(bi) || !r.readF32(t.defaultLowPassHz) || !r.readF32(t.bpmIncrement)) {
            error = "binary layout musicTrack"; return false;
        }
        t.batchIndex = bi;
    }

    // Node3Ds
    if (!readCount(n)) { error = "binary layout nodes"; return false; }
    parsed.nodes.resize(n);
    for (auto& nd : parsed.nodes) {
        int32_t fs = 16, ha = 1, va = 1;
        if (!r.readString(nd.path) || !r.readString(nd.type) || !r.readString(nd.text) ||
            !r.readString(nd.fontResourcePath) || !r.readVec4(nd.modulate) || !r.readVec4(nd.fontColor) ||
            !r.readI32(fs) || !r.readF32(nd.pixelSize) || !r.readI32(ha) || !r.readI32(va) ||
            !r.readF32(nd.lineSpacing) || !r.readBool(nd.shaded) || !r.readBool(nd.noDepthTest) ||
            !r.readF32(nd.transparency) || !r.readBool(nd.visible) || !r.readF32Array(nd.transform)) {
            error = "binary layout node3d"; return false;
        }
        nd.fontSize = fs; nd.horizontalAlignment = ha; nd.verticalAlignment = va;
    }

    // Instances
    if (!readCount(n)) { error = "binary layout instances"; return false; }
    parsed.instances.resize(n);
    for (auto& inst : parsed.instances) {
        int32_t bm = 0;
        if (!r.readString(inst.path) || !r.readString(inst.meshFile) || !r.readString(inst.overrideTexture) ||
            !r.readI32(bm) || !r.readU32(inst.layers) || !r.readBool(inst.visible) ||
            !r.readF32(inst.visibilityRangeEnd) || !r.readF32Array(inst.transform)) {
            error = "binary layout instance"; return false;
        }
        inst.blendMode = bm;
    }

    // Lights
    if (!readCount(n)) { error = "binary layout lights"; return false; }
    parsed.lights.resize(n);
    for (auto& l : parsed.lights) {
        if (!r.readString(l.path) ||
            !r.readF32(l.position[0]) || !r.readF32(l.position[1]) || !r.readF32(l.position[2]) ||
            !r.readF32(l.color[0]) || !r.readF32(l.color[1]) || !r.readF32(l.color[2]) ||
            !r.readF32(l.energy) || !r.readF32(l.range) || !r.readF32(l.attenuation) ||
            !r.readBool(l.visible) || !r.readU32(l.cullMask) ||
            !r.readBool(l.negative) || !r.readBool(l.shadow) || !r.readBool(l.directional) ||
            !r.readF32(l.direction[0]) || !r.readF32(l.direction[1]) || !r.readF32(l.direction[2])) {
            error = "binary layout light"; return false;
        }
    }

    // Skins
    if (!readCount(n)) { error = "binary layout skins"; return false; }
    parsed.skins.resize(n);
    for (auto& s : parsed.skins) {
        uint32_t bc = 0;
        if (!r.readString(s.path) || !r.readString(s.file) || !r.readString(s.skeleton) || !readCount(bc)) {
            error = "binary layout skin"; return false;
        }
        s.binds.resize(bc);
        for (auto& b : s.binds) if (!r.readString(b.bone) || !r.readF32Array(b.transform)) { error = "binary layout skin bind"; return false; }
    }

    // Bone attachments
    if (!readCount(n)) { error = "binary layout boneAttachments"; return false; }
    parsed.boneAttachments.resize(n);
    for (auto& a : parsed.boneAttachments) {
        if (!r.readString(a.path) || !r.readString(a.skeleton) || !r.readString(a.bone)) { error = "binary layout boneAttachment"; return false; }
    }

    // Bone poses
    if (!readCount(n)) { error = "binary layout bonePoses"; return false; }
    parsed.bonePoses.resize(n);
    for (auto& p : parsed.bonePoses) {
        if (!r.readString(p.skeleton) || !r.readString(p.bone) || !r.readF32Array(p.transform)) { error = "binary layout bonePose"; return false; }
    }

    if (r.pos != r.size) { error = "trailing bytes in binary layout"; return false; }
    if (!parsed.camera.hasTransform) { error = "camera_transform missing in binary layout"; return false; }
    out = std::move(parsed);
    return true;
}

bool loadSceneLayoutFromFile(const std::string& path, SceneLayout& out, std::string& error) {
    // Prefer precompiled sibling .blayout when present (single fread, zero stringstream parsing).
    if (path.size() > 7 && path.compare(path.size() - 7, 7, ".layout") == 0) {
        const std::string binPath = path.substr(0, path.size() - 7) + ".blayout";
        std::vector<uint8_t> binData;
        if (readWholeLayoutFile(binPath, binData) && binData.size() >= 4 && std::memcmp(binData.data(), "OBL1", 4) == 0) {
            if (loadSceneLayoutFromBinary(binData.data(), binData.size(), out, error)) return true;
        }
    }

    std::vector<uint8_t> raw;
    if (!readWholeLayoutFile(path, raw)) {
        error = "layout file not found: " + path;
        return false;
    }
    if (raw.size() >= 4 && std::memcmp(raw.data(), "OBL1", 4) == 0) {
        if (loadSceneLayoutFromBinary(raw.data(), raw.size(), out, error)) return true;
        error = path + ": " + error;
        return false;
    }

    std::string buf(reinterpret_cast<const char*>(raw.data()), raw.size());
    std::istringstream in(std::move(buf));
    if (loadSceneLayout(in, out, error)) return true;
    error = path + ": " + error;
    return false;
}

bool loadSceneLayout(std::istream& in, SceneLayout& out, std::string& error) {
    SceneLayout parsed;
    std::unordered_map<std::string, size_t> uiNodeIndex;
    std::unordered_map<std::string, size_t> managerIndex;
    std::unordered_map<std::string, size_t> resourceIndex;
    std::unordered_map<std::string, size_t> instanceIndex;
    std::string line;
    int lineNo = 0;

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

        if (kind == "physics_state") {
            LayoutPhysicsState state; int disabled;
            if (!(ss >> std::quoted(state.path) >> state.layer >> state.mask >> disabled)) {
                error="invalid physics state at line "+std::to_string(lineNo); return false;
            }
            state.disabled=disabled!=0; parsed.physicsStates.push_back(std::move(state)); continue;
        }
        if (kind == "environment_sky") {
            std::string path, texture; float energy; Vec3 rotation;
            if (!(ss >> std::quoted(path) >> std::quoted(texture) >> energy >> rotation.x >> rotation.y >> rotation.z)) {
                error="invalid environment sky at line "+std::to_string(lineNo); return false;
            }
            for (auto& env : parsed.environments) if (env.path == path) {
                env.skyTexture=texture; env.skyEnergy=energy; env.skyRotation=rotation;
            }
            continue;
        }
        if (kind == "environment_fog") {
            std::string path; int enabled=0; float density,energy,height,heightDensity; std::array<float,3> color;
            if (!(ss >> std::quoted(path) >> enabled >> density) || !parseFloatArray(ss,color) || !(ss >> energy >> height >> heightDensity)) {
                error="invalid environment fog at line "+std::to_string(lineNo); return false;
            }
            for(auto& env:parsed.environments) if(env.path==path) {
                env.fogEnabled=enabled!=0; env.fogDensity=density; env.fogColor=color; env.fogEnergy=energy; env.fogHeight=height; env.fogHeightDensity=heightDensity;
            }
            continue;
        }
        if (kind == "environment") {
            LayoutEnvironment env;
            int enabled = 0;
            if (!(ss >> std::quoted(env.path) >> enabled >> env.brightness >> env.contrast >> env.saturation >> env.backgroundMode) ||
                    !parseFloatArray(ss, env.background) || (enabled != 0 && enabled != 1)) {
                error = "invalid environment at line " + std::to_string(lineNo); return false;
            }
            ss >> env.ambientColor[0] >> env.ambientColor[1] >> env.ambientColor[2] >> env.ambientEnergy >> env.exposure >> env.tonemapMode;
            env.enabled = enabled != 0;
            parsed.environments.push_back(std::move(env));
            continue;
        }
        if (kind == "camera_fov") {
            if (!(ss >> parsed.camera.fovDegrees)) {
                error = "invalid camera_fov at line " + std::to_string(lineNo);
                return false;
            }
            continue;
        }

        if (kind == "camera_near") {
            if (!(ss >> parsed.camera.nearClip)) {
                error = "invalid camera_near at line " + std::to_string(lineNo);
                return false;
            }
            continue;
        }

        if (kind == "camera_far") {
            if (!(ss >> parsed.camera.farClip)) {
                error = "invalid camera_far at line " + std::to_string(lineNo);
                return false;
            }
            continue;
        }

        if (kind == "camera_cull_mask") {
            uint32_t mask = 0;
            if (!(ss >> mask)) {
                error = "invalid camera_cull_mask at line " + std::to_string(lineNo);
                return false;
            }
            parsed.camera.cullMask = mask;
            continue;
        }

        if (kind == "camera_transform") {
            if (!parseFloatArray(ss, parsed.camera.transform)) {
                error = "invalid camera_transform at line " + std::to_string(lineNo);
                return false;
            }
            parsed.camera.hasTransform = true;
            continue;
        }

        if (kind == "camera_lerp_dur") {
            if (!(ss >> parsed.camera.lerpDuration)) {
                error = "invalid camera_lerp_dur at line " + std::to_string(lineNo);
                return false;
            }
            continue;
        }

        if (kind == "camera_pan_sound") {
            int enabled = 0;
            if (!(ss >> enabled)) {
                error = "invalid camera_pan_sound at line " + std::to_string(lineNo);
                return false;
            }
            parsed.camera.panSoundEnabled = (enabled != 0);
            continue;
        }

        if (kind == "camera_socket") {
            LayoutCameraSocket socket;
            if (!(ss >> std::quoted(socket.socketName))) {
                error = "invalid camera_socket name at line " + std::to_string(lineNo);
                return false;
            }
            if (!(ss >> socket.pos.x >> socket.pos.y >> socket.pos.z
                  >> socket.rotDegrees.x >> socket.rotDegrees.y >> socket.rotDegrees.z
                  >> socket.fovDegrees)) {
                error = "invalid camera_socket payload at line " + std::to_string(lineNo);
                return false;
            }
            parsed.cameraSockets.push_back(std::move(socket));
            continue;
        }

        if (kind == "mesh_material") {
            LayoutMaterialLink link;
            int overrideAll = 0;
            if (!(ss >> std::quoted(link.path) >> std::quoted(link.material) >> overrideAll)) {
                error = "invalid mesh_material"; return false;
            }
            link.overrideAll = overrideAll != 0;
            parsed.materialLinks.push_back(std::move(link));
            continue;
        }
        if (kind == "prefab_name") {
            if (!(ss >> std::quoted(parsed.prefabName))) { error = "invalid prefab_name"; return false; }
            continue;
        }
        if (kind == "material") {
            LayoutMaterial material;
            int enabled = 0;
            if (!(ss >> std::quoted(material.id) >> material.albedo.x >> material.albedo.y >> material.albedo.z >> material.albedo.w
                  >> material.emission.x >> material.emission.y >> material.emission.z >> material.emission.w
                  >> enabled >> material.energy >> material.metallic >> material.roughness >> material.transparency
                  >> std::quoted(material.texture))) { error = "invalid material at line " + std::to_string(lineNo); return false; }
            ss >> material.depthDrawMode;
            material.emissionEnabled = enabled != 0;
            parsed.materials.push_back(std::move(material));
            continue;
        }
        if (kind == "child_order") {
            LayoutChildOrder order;
            int count = 0;
            if (!(ss >> std::quoted(order.parent) >> count) || count < 0 || count > 10000) {
                error = "invalid child_order at line " + std::to_string(lineNo); return false;
            }
            for (int i = 0; i < count; ++i) {
                std::string name;
                if (!(ss >> std::quoted(name))) { error = "invalid child_order name"; return false; }
                order.names.push_back(std::move(name));
            }
            parsed.childOrders.push_back(std::move(order));
            continue;
        }
        if (kind == "mesh_surface") {
            LayoutSurface surface;
            if (!(ss >> std::quoted(surface.path) >> std::quoted(surface.owner) >> surface.index)
                    || surface.index < 0 || surface.index > 1024) {
                error = "invalid mesh_surface at line " + std::to_string(lineNo); return false;
            }
            parsed.surfaces.push_back(std::move(surface));
            continue;
        }
        if (kind == "signal_connection") {
            LayoutSignalConnection connection;
            if (!parseSignalConnection(ss, connection)) {
                error = "invalid signal connection at line " + std::to_string(lineNo);
                return false;
            }
            parsed.signalConnections.push_back(std::move(connection));
            continue;
        }

        if (kind == "node") {
            LayoutNode node;
            if (!(ss >> std::quoted(node.path) >> std::quoted(node.type))) {
                error = "invalid node header at line " + std::to_string(lineNo);
                return false;
            }
            int visible = 1;
            if (ss >> visible) {
                node.visible = (visible != 0);
            }
            parsed.genericNodes.push_back(std::move(node));
            continue;
        }

        if (kind == "ui_node") {
            LayoutUiNode node;
            if (!(ss >> std::quoted(node.path) >> std::quoted(node.type))) {
                error = "invalid ui_node header at line " + std::to_string(lineNo);
                return false;
            }
            int visible = 1;
            if (!(ss >> visible
                  >> node.left >> node.top >> node.right >> node.bottom
                  >> node.scale.x >> node.scale.y
                  >> node.pivot.x >> node.pivot.y
                  >> node.rotation
                  >> node.modulate.x >> node.modulate.y >> node.modulate.z >> node.modulate.w
                  >> node.selfModulate.x >> node.selfModulate.y >> node.selfModulate.z >> node.selfModulate.w
                  >> node.color.x >> node.color.y >> node.color.z >> node.color.w
                  >> node.fontColor.x >> node.fontColor.y >> node.fontColor.z >> node.fontColor.w
                  >> node.fontSize >> node.horizontalAlignment >> node.verticalAlignment
                  >> std::quoted(node.texturePath) >> std::quoted(node.text) >> std::quoted(node.fontResourcePath))) {
                error = "invalid ui_node payload at line " + std::to_string(lineNo);
                return false;
            }
            node.visible = (visible != 0);
            // z_index is an optional trailing field; older layouts omit it. On a
            // failed extraction std::istream sets the target to 0 (C++11), so the
            // default zIndex=0 is preserved when the field is absent.
            if (ss >> node.zIndex) {
                if (ss >> node.mouseFilter >> node.focusMode >> node.disabled) {
                    if (ss >> node.maxLinesVisible >> node.visibleCharacters >> node.visibleRatio)
                        ss >> node.patchMargins.x >> node.patchMargins.y >> node.patchMargins.z >> node.patchMargins.w
                           >> node.patchScale >> node.patchDrawCenter;
                }
            }
            node.text = decodeLayoutString(std::move(node.text));
            uiNodeIndex.try_emplace(node.path, parsed.uiNodes.size());
            parsed.uiNodes.push_back(std::move(node));
            continue;
        }

        if (kind == "ui_layout") {
            std::string path, language; Vec4 anchors, offsets; int growH, growV; Vec2 minimum;
            if (!(ss >> std::quoted(path) >> std::quoted(language) >> anchors.x >> anchors.y >> anchors.z >> anchors.w
                     >> offsets.x >> offsets.y >> offsets.z >> offsets.w >> growH >> growV >> minimum.x >> minimum.y)) {
                error="invalid ui_layout at line "+std::to_string(lineNo); return false;
            }
            if (auto it = uiNodeIndex.find(path); it != uiNodeIndex.end()) {
                auto& ui = parsed.uiNodes[it->second];
                ui.authoredLayout=true; ui.anchors=anchors; ui.offsets=offsets;
                ui.growH=growH; ui.growV=growV; ui.minimumByLocale[language]=minimum;
            }
            continue;
        }

        if (kind == "manager") {
            LayoutManager manager;
            if (!parseManagerHeader(ss, manager)) {
                error = "invalid manager header at line " + std::to_string(lineNo);
                return false;
            }
            managerIndex.try_emplace(manager.path, parsed.managers.size());
            parsed.managers.push_back(std::move(manager));
            continue;
        }

        if (kind == "manager_bind") {
            std::string managerPath;
            LayoutManagerBinding binding;
            if (!parseManagerBindingHeader(ss, managerPath, binding)) {
                error = "invalid manager_bind header at line " + std::to_string(lineNo);
                return false;
            }

            auto itManagerIdx = managerIndex.find(managerPath);
            if (itManagerIdx == managerIndex.end()) {
                error = "manager_bind references unknown manager at line " + std::to_string(lineNo);
                return false;
            }

            if (!parseBindingPayload(ss, binding, error, lineNo)) {
                return false;
            }

            parsed.managers[itManagerIdx->second].bindings.push_back(std::move(binding));
            continue;
        }

        if (kind == "resource") {
            LayoutResource resource;
            if (!(ss >> std::quoted(resource.id) >> std::quoted(resource.scriptPath))) {
                error = "invalid resource header at line " + std::to_string(lineNo);
                return false;
            }
            resourceIndex[resource.id] = parsed.resources.size();
            parsed.resources.push_back(std::move(resource));
            continue;
        }

        if (kind == "resource_prop") {
            std::string resourceId;
            LayoutManagerBinding prop;
            if (!(ss >> std::quoted(resourceId) >> std::quoted(prop.kind) >> std::quoted(prop.field))) {
                error = "invalid resource_prop header at line " + std::to_string(lineNo);
                return false;
            }
            auto itResourceIdx = resourceIndex.find(resourceId);
            if (itResourceIdx == resourceIndex.end()) {
                error = "resource_prop references unknown resource at line " + std::to_string(lineNo);
                return false;
            }
            if (!parseBindingPayload(ss, prop, error, lineNo)) {
                return false;
            }
            parsed.resources[itResourceIdx->second].props.push_back(std::move(prop));
            continue;
        }

        if (kind == "project_setting") {
            ExportedProjectSetting property;
            if (!(ss >> std::quoted(property.name)) || property.name.empty() ||
                    !readSceneValue(ss, property.value) || !(ss >> std::ws).eof()) {
                error = "invalid project setting at line " + std::to_string(lineNo);
                return false;
            }
            parsed.projectSettings.push_back(std::move(property));
            continue;
        }

        if (kind == "audio_server_property") {
            ExportedAudioProperty property;
            if (!(ss >> std::quoted(property.name) >> std::quoted(property.className)
                    >> std::quoted(property.hintString) >> property.type >> property.hint >> property.usage) ||
                    property.name.empty() || !(ss >> std::ws).eof()) {
                error = "invalid audio server property at line " + std::to_string(lineNo);
                return false;
            }
            parsed.audioServerProperties.push_back(std::move(property));
            continue;
        }

        if (kind == "audio_bus") {
            AudioBusDefinition bus;
            int mute = 0;
            if (parsed.audioBuses.size() >= 256 || !(ss >> std::quoted(bus.name) >> std::quoted(bus.send)) ||
                    !readSceneFloat(ss, bus.volumeDb) || !(ss >> mute) || (mute != 0 && mute != 1) ||
                    !(ss >> std::ws).eof()) {
                error = "invalid audio bus at line " + std::to_string(lineNo);
                return false;
            }
            bus.mute = mute == 1;
            parsed.audioBuses.push_back(std::move(bus));
            continue;
        }

        if (kind == "audio_low_pass") {
            AudioLowPassDefinition effect;
            int enabled = 0;
            if (!(ss >> effect.bus >> effect.slot) || effect.bus < 0 || effect.slot < 0 ||
                    !readSceneFloat(ss, effect.effect.cutoff_hz) ||
                    !readSceneFloat(ss, effect.effect.resonance) ||
                    !(ss >> enabled) || (enabled != 0 && enabled != 1) || !(ss >> std::ws).eof()) {
                error = "invalid audio low-pass filter at line " + std::to_string(lineNo);
                return false;
            }
            effect.effect.enabled = enabled == 1;
            parsed.audioLowPass.push_back(effect);
            continue;
        }

        if (kind == "speaker") {
            LayoutSpeaker speaker;
            int autoplay = 0;
            if (!(ss >> std::quoted(speaker.path) >> std::quoted(speaker.streamPath)
                     >> speaker.volumeDb >> speaker.pitchScale
                     >> std::quoted(speaker.bus) >> autoplay)) {
                error = "invalid speaker payload at line " + std::to_string(lineNo);
                return false;
            }
            speaker.autoplay = (autoplay != 0);
            int looping=0;
            if (ss >> looping) { speaker.looping = looping != 0; ss >> speaker.maxPolyphony; }
            parsed.speakers.push_back(std::move(speaker));
            continue;
        }

        if (kind == "collider") {
            LayoutCollider collider;
            std::string shapeKind;
            if (!(ss >> std::quoted(collider.bodyPath) >> std::quoted(shapeKind)) ||
                !parseFloatArray(ss, collider.transform)) {
                error = "invalid collider header at line " + std::to_string(lineNo);
                return false;
            }
            bool ok = true;
            if (shapeKind == "box") {
                collider.kind = LayoutCollider::BOX;
                ok = static_cast<bool>(ss >> collider.size.x >> collider.size.y >> collider.size.z);
            } else if (shapeKind == "sphere") {
                collider.kind = LayoutCollider::SPHERE;
                ok = static_cast<bool>(ss >> collider.radius);
            } else if (shapeKind == "capsule") {
                collider.kind = LayoutCollider::CAPSULE;
                ok = static_cast<bool>(ss >> collider.radius >> collider.height);
            } else if (shapeKind == "cylinder") {
                collider.kind = LayoutCollider::CYLINDER;
                ok = static_cast<bool>(ss >> collider.radius >> collider.height);
            } else if (shapeKind == "concave") {
                collider.kind = LayoutCollider::CONCAVE;
                int count = 0;
                ok = static_cast<bool>(ss >> count) && count >= 0 && count % 9 == 0;
                if (ok) {
                    collider.triangles.reserve(static_cast<std::size_t>(count));
                    for (int i = 0; i < count && ok; ++i) {
                        float value = 0.0f;
                        ok = static_cast<bool>(ss >> value);
                        collider.triangles.push_back(value);
                    }
                }
            } else {
                ok = false;
            }
            if (!ok) {
                error = "invalid collider payload at line " + std::to_string(lineNo);
                return false;
            }
            ss >> std::quoted(collider.shapePath);
            parsed.colliders.push_back(std::move(collider));
            continue;
        }

        if (kind == "music_track") {
            LayoutMusicTrack track;
            if (!(ss >> track.batchIndex
                     >> track.bpmIncrement
                     >> track.defaultLowPassHz
                     >> std::quoted(track.audioPath)
                     >> std::quoted(track.audioSecondLoopPath)
                     >> std::quoted(track.trackName))) {
                error = "invalid music_track payload at line " + std::to_string(lineNo);
                return false;
            }
            parsed.musicTracks.push_back(std::move(track));
            continue;
        }

        if (kind == "camera_shaker_intensity") {
            if (!(ss >> parsed.shakers.cameraIntensity)) {
                error = "invalid camera_shaker_intensity at line " + std::to_string(lineNo);
                return false;
            }
            continue;
        }

        if (kind == "camera_shaker_duration") {
            if (!(ss >> parsed.shakers.cameraDuration)) {
                error = "invalid camera_shaker_duration at line " + std::to_string(lineNo);
                return false;
            }
            continue;
        }

        if (kind == "text_shaker_delay") {
            if (!(ss >> parsed.shakers.textDelay)) {
                error = "invalid text_shaker_delay at line " + std::to_string(lineNo);
                return false;
            }
            continue;
        }

        if (kind == "text_shaker_offset1") {
            if (!(ss >> parsed.shakers.textOffset1)) {
                error = "invalid text_shaker_offset1 at line " + std::to_string(lineNo);
                return false;
            }
            continue;
        }

        if (kind == "text_shaker_offset2") {
            if (!(ss >> parsed.shakers.textOffset2)) {
                error = "invalid text_shaker_offset2 at line " + std::to_string(lineNo);
                return false;
            }
            continue;
        }

        if (kind == "shotgun_shaker_delay") {
            if (!(ss >> parsed.shakers.shotgunDelay)) {
                error = "invalid shotgun_shaker_delay at line " + std::to_string(lineNo);
                return false;
            }
            continue;
        }

        if (kind == "shotgun_shaker_offset1") {
            if (!(ss >> parsed.shakers.shotgunOffset1)) {
                error = "invalid shotgun_shaker_offset1 at line " + std::to_string(lineNo);
                return false;
            }
            continue;
        }

        if (kind == "shotgun_shaker_offset2") {
            if (!(ss >> parsed.shakers.shotgunOffset2)) {
                error = "invalid shotgun_shaker_offset2 at line " + std::to_string(lineNo);
                return false;
            }
            continue;
        }

        if (kind == "instance") {
            LayoutInstance inst;
            if (!(ss >> std::quoted(inst.path) >> std::quoted(inst.meshFile))) {
                error = "invalid instance header at line " + std::to_string(lineNo);
                return false;
            }
            if (!parseFloatArray(ss, inst.transform)) {
                error = "invalid instance transform at line " + std::to_string(lineNo);
                return false;
            }
            uint32_t layers = 1u;
            if (ss >> layers) {
                inst.layers = layers;
            }
            instanceIndex.try_emplace(inst.path, parsed.instances.size());
            parsed.instances.push_back(std::move(inst));
            continue;
        }

        if (kind == "skinned_mesh") {
            LayoutSkin skin; size_t count=0;
            if (!(ss >> std::quoted(skin.path) >> std::quoted(skin.file) >> std::quoted(skin.skeleton) >> count) || count>1024) {
                error="invalid skinned_mesh header"; return false;
            }
            for(size_t i=0;i<count;++i) {
                LayoutSkinBind bind;
                if (!(ss >> std::quoted(bind.bone)) || !parseFloatArray(ss,bind.transform)) {
                    error="invalid skin bind"; return false;
                }
                skin.binds.push_back(std::move(bind));
            }
            parsed.skins.push_back(std::move(skin)); continue;
        }
        if (kind == "bone_attachment") {
            LayoutBoneAttachment attachment;
            if (!(ss >> std::quoted(attachment.path) >> std::quoted(attachment.skeleton) >> std::quoted(attachment.bone))) {
                error="invalid bone attachment"; return false;
            }
            parsed.boneAttachments.push_back(std::move(attachment)); continue;
        }
        if (kind == "bone_pose") {
            LayoutBonePose pose;
            if (!(ss >> std::quoted(pose.skeleton) >> std::quoted(pose.bone)) || !parseFloatArray(ss,pose.transform)) {
                error="invalid bone pose"; return false;
            }
            parsed.bonePoses.push_back(std::move(pose)); continue;
        }
        if (kind == "mesh_render") {
            LayoutMeshRender render;
            if (!(ss >> std::quoted(render.path) >> render.cullMode >> render.shadingMode)) {
                error="invalid mesh rendering properties at line "+std::to_string(lineNo); return false;
            }
            if (ss >> render.transparency) {
                if (ss >> render.textureFilter) ss >> render.materialTransparency;
            }
            parsed.meshRender.push_back(std::move(render)); continue;
        }

        if (kind == "particle") {
            LayoutParticles particle;
            if (!(ss >> std::quoted(particle.path) >> std::quoted(particle.data))) {
                error="invalid particle record at line "+std::to_string(lineNo); return false;
            }
            parsed.particles.push_back(std::move(particle)); continue;
        }

        if (kind == "node3d") {
            LayoutNode3D node;
            if (!(ss >> std::quoted(node.path))) {
                error = "invalid node3d path at line " + std::to_string(lineNo);
                return false;
            }
            if (!parseFloatArray(ss, node.transform)) {
                error = "invalid node3d transform at line " + std::to_string(lineNo);
                return false;
            }
            int visible = 1;
            if (ss >> visible) {
                node.visible = (visible != 0);
            }
            // v5 optional payload for Node3D-derived render helpers, currently Label3D:
            // node3d "path" <transform12> <visible> "type" "text" "font" <fontSize>
            //        <modulate4> <fontColor4>
            ss >> std::quoted(node.type);
            if (!node.type.empty()) {
                ss >> std::quoted(node.text);
                ss >> std::quoted(node.fontResourcePath);
                ss >> node.fontSize;
                ss >> node.modulate.x >> node.modulate.y >> node.modulate.z >> node.modulate.w;
                ss >> node.fontColor.x >> node.fontColor.y >> node.fontColor.z >> node.fontColor.w;
                int shaded = 0, noDepthTest = 0;
                if (ss >> node.pixelSize >> node.horizontalAlignment >> node.verticalAlignment >> node.lineSpacing >> shaded >> noDepthTest) {
                    node.shaded = shaded != 0; node.noDepthTest = noDepthTest != 0;
                    ss >> node.transparency;
                }
            }
            node.text = decodeLayoutString(std::move(node.text));
            parsed.nodes.push_back(std::move(node));
            continue;
        }

        if (kind == "mesh_instance") {
            LayoutInstance inst;
            if (!(ss >> std::quoted(inst.path) >> std::quoted(inst.meshFile))) {
                error = "invalid mesh_instance header at line " + std::to_string(lineNo);
                return false;
            }
            if (!parseFloatArray(ss, inst.transform)) {
                error = "invalid mesh_instance transform at line " + std::to_string(lineNo);
                return false;
            }
            uint32_t layers = 1u;
            if (ss >> layers) {
                inst.layers = layers;
            }
            int visible = 1;
            if (ss >> visible) {
                inst.visible = (visible != 0);
            }
            // Optional: material override texture basename (e.g. "bracket selection_square2.bmp")
            ss >> std::quoted(inst.overrideTexture);
            if (!inst.overrideTexture.empty()) {
                ss >> inst.blendMode;
            }
            instanceIndex.try_emplace(inst.path, parsed.instances.size());
            parsed.instances.push_back(std::move(inst));
            continue;
        }

        if (kind == "visrange") {
            // Godot visibility_range_end (per-mesh HLOD distance cull). Emitted after the
            // mesh_instances, keyed by instance path. Attach to the matching instance.
            std::string path;
            float range = 0.0f;
            if (ss >> std::quoted(path) >> range) {
                if (auto it = instanceIndex.find(path); it != instanceIndex.end()) {
                    parsed.instances[it->second].visibilityRangeEnd = range;
                }
            }
            continue;
        }

        if (kind == "light") {
            // OmniLight3D (Phase D dynamic lighting): world pos, colour, energy, range,
            // attenuation, visibility.
            LayoutLight light;
            if (!(ss >> std::quoted(light.path)
                     >> light.position[0] >> light.position[1] >> light.position[2]
                     >> light.color[0] >> light.color[1] >> light.color[2]
                     >> light.energy >> light.range >> light.attenuation)) {
                error = "invalid light directive at line " + std::to_string(lineNo);
                return false;
            }
            int visible = 1;
            if (ss >> visible) {
                light.visible = (visible != 0);
            }
            int negative = 0, shadow = 0;
            if (ss >> light.cullMask >> negative >> shadow) { light.negative = negative != 0; light.shadow = shadow != 0; }
            int directional=0;
            if (ss >> directional >> light.direction[0] >> light.direction[1] >> light.direction[2]) light.directional=directional!=0;
            parsed.lights.push_back(std::move(light));
            continue;
        }

        error = "unknown layout directive '" + kind + "' at line " + std::to_string(lineNo);
        return false;
    }

    if (!parsed.camera.hasTransform) {
        error = "camera_transform missing in layout";
        return false;
    }

    out = std::move(parsed);
    return true;
}

Mat4 transform3DToMat4(const std::array<float, 12>& tr) {
    // Godot serialises a Transform3D basis ROW-major: tr[0..2] = rows[0] = (xx,xy,xz),
    // and the X AXIS (column) is (xx,yx,zx) = (tr[0],tr[3],tr[6]). Our Mat4 is
    // column-major (m[0..2] = column 0 = X axis). Reading tr[0..2] straight into
    // column 0 (as before) TRANSPOSED every basis — invisible for symmetric/axis-
    // aligned nodes (180°, identity) but wrong for tilted ones (the angled club walls,
    // the Cube_120_CLUB blockout), which then rendered rotated the wrong way. Transpose
    // the 3x3 here so each axis lands in the correct Mat4 column.
    Mat4 out = Mat4::identity();
    out.m[0] = tr[0];  out.m[1] = tr[3];  out.m[2]  = tr[6];   // column 0 = Godot X axis
    out.m[4] = tr[1];  out.m[5] = tr[4];  out.m[6]  = tr[7];   // column 1 = Godot Y axis
    out.m[8] = tr[2];  out.m[9] = tr[5];  out.m[10] = tr[8];   // column 2 = Godot Z axis
    out.m[12] = tr[9]; out.m[13] = tr[10]; out.m[14] = tr[11]; // translation
    return out;
}

} // namespace content
