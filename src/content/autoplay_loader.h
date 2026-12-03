#pragma once

#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
#include <vector>
#include "scene_value.h"

namespace content {

enum class TrackProp : uint8_t {
    Unknown = 0,
    VisibleCharacters,
    MaxLinesVisible,
    VisibleRatio,
    VhsResolution,
    VhsIntensity,
    VhsTransparency,
    Focused,
    CastShadow,
    Fov,
    LightEnergy,
    OmniRange,
    Transparency,
    Layers,
    Emitting,
    SelfModulate,
    EnvBrightness,
    EnvContrast,
    VignetteBrightness,
    MaterialAlbedo,
    Surface0Albedo,
    MaterialEmissionEnergy,
    MaterialUvOffset,
    MaterialUvScale,
    UiPosition,
    Position,
    Scale,
    RotationQuat,
    RotationEuler,
    RotationX,
    RotationY,
    RotationZ,
    Visible,
    ModulateColor,
    UiFontColor,
    UiColor,
};

struct AutoplayTrack {
    std::string type;
    std::string targetPath;
    std::string property;
    int valueWidth = 1;
    int interpMode = 1;
    std::vector<float> times;
    std::vector<float> values;
    int updateMode = 0;
    std::vector<float> transitions;
    bool loopWrap = false;
    float clipLength = 0.0f;
    // Pre-classified metadata populated on load for O(1) runtime dispatch.
    TrackProp propKind = TrackProp::Unknown;
    bool isBezier = false;
    bool isStep = false;
};

struct AutoplayMethodCall {
    std::string targetPath;
    float time = 0.0f;
    std::string method;
    std::string argsRaw;
    std::optional<std::vector<SceneValue>> arguments;
    bool deferred = false;
};

struct AutoplayAudioCall {
    std::string targetPath;
    float time = 0.0f;
    std::string streamPath;
    float startOffset = 0.0f;
    float endOffset = 0.0f;
};

struct AutoplayAnimation {
    std::string playerPath;
    std::string animationName;
    float speedScale = 1.0f;
    bool loop = false;
    float length = 0.0f;
    bool autoplay = false;
    std::vector<AutoplayTrack> tracks;
    std::vector<AutoplayMethodCall> methodCalls;
    std::vector<AutoplayAudioCall> audioCalls;
};

struct AutoplaySet {
    std::vector<AutoplayAnimation> animations;
};

TrackProp classifyTrackProperty(const std::string& prop);
void finalizeTrackMeta(AutoplayTrack& track);

bool loadAutoplaySet(std::istream& stream, AutoplaySet& out, std::string& error);
bool loadAutoplaySetFromBinary(const uint8_t* data, size_t size, AutoplaySet& out, std::string& error);
bool saveAutoplaySetToBinaryFile(const std::string& path, const AutoplaySet& set, std::string& error);
bool loadAutoplaySetFromFile(const std::string& path, AutoplaySet& out, std::string& error);

} // namespace content
