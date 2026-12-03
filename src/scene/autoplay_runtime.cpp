#include "autoplay_runtime.h"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace {

Quat quatNormalize(const Quat& q) {
    const float l2 = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
    if (l2 > 0.9998f && l2 < 1.0002f) {
        return q;
    }
    const float len = std::sqrt(l2);
    if (len <= 0.000001f) {
        return {0.0f, 0.0f, 0.0f, 1.0f};
    }
    const float inv = 1.0f / len;
    return {q.x * inv, q.y * inv, q.z * inv, q.w * inv};
}

Quat quatMultiply(const Quat& a, const Quat& b) {
    return {
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    };
}

Quat quatAxisAngle(float x, float y, float z, float angle) {
    const float half = angle * 0.5f;
    const float s = std::sin(half);
    return {x * s, y * s, z * s, std::cos(half)};
}

Quat quatFromEulerYXZ(const Vec3& eulerRad) {
    const Quat qy = quatAxisAngle(0.0f, 1.0f, 0.0f, eulerRad.y);
    const Quat qx = quatAxisAngle(1.0f, 0.0f, 0.0f, eulerRad.x);
    const Quat qz = quatAxisAngle(0.0f, 0.0f, 1.0f, eulerRad.z);
    return quatNormalize(quatMultiply(quatMultiply(qy, qx), qz));
}

int keySpanForTime(const std::vector<float>& times, float t) {
    if (times.size() < 2) return -1;
    for (std::size_t i = 0; i + 1 < times.size(); ++i) {
        if (t >= times[i] && t <= times[i + 1]) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

// Time-aware Catmull-Rom interpolation (Barry-Goldman construction), matching
// Godot's Animation value tracks, including clamped and cyclic neighbours.
double cubicValue(double before, double a, double b, double after,
                  double beforeTime, double duration, double afterTime, double weight) {
    const double t = weight * duration;
    const auto mix = [](double x, double y, double w) { return x + (y - x) * w; };
    const double left = mix(before, a, beforeTime == 0 ? 0 : (t - beforeTime) / -beforeTime);
    const double center = mix(a, b, duration == 0 ? .5 : t / duration);
    const double right = mix(b, after, afterTime == duration ? 1 : (t - duration) / (afterTime - duration));
    const double l = mix(left, center, duration == beforeTime ? 0 : (t - beforeTime) / (duration - beforeTime));
    const double r = mix(center, right, afterTime == 0 ? 1 : t / afterTime);
    return mix(l, r, duration == 0 ? .5 : t / duration);
}

struct SampledValue {
    float data[5]{};
    int count = 0;
    bool empty() const { return count <= 0; }
    int size() const { return count; }
    float operator[](int i) const { return data[i]; }
};

static int findKeyIndexFast(const std::vector<float>& times, float t, int* hint) {
    const int count = static_cast<int>(times.size());
    if (count == 0) return -1;
    if (hint && *hint >= 0 && *hint < count) {
        const int i = *hint;
        if (t >= times[i]) {
            if (i + 1 >= count || t < times[i + 1]) return i;
            if (i + 2 < count && t < times[i + 2]) { *hint = i + 1; return i + 1; }
            if (i + 1 == count - 1) { *hint = i + 1; return i + 1; }
        } else if (i > 0 && t >= times[i - 1]) {
            *hint = i - 1;
            return i - 1;
        }
    }
    const int idx = static_cast<int>(std::upper_bound(times.begin(), times.end(), t) - times.begin()) - 1;
    if (hint) *hint = std::clamp(idx, 0, count - 1);
    return idx;
}

SampledValue sampleTrackLinear(const content::AutoplayTrack& track, float t, int* keyCursor,
                               bool isBezier, bool isRotQuat) {
    const int width = std::clamp(track.valueWidth, 1, 5);
    const int count = static_cast<int>(track.times.size());
    SampledValue out;
    out.count = width;
    if (!count || track.values.size() != track.times.size() * static_cast<size_t>(width)) return out;
    const bool wrap = track.loopWrap && track.clipLength > 0 && count > 1 && !isBezier;
    const auto keyIndex = [&](int key) { return wrap ? (key % count + count) % count : std::clamp(key, 0, count - 1); };
    const auto keyTime = [&](int key) {
        const int index = keyIndex(key);
        return track.times[index] + (wrap ? ((key - index) / count) * track.clipLength : 0);
    };
    const auto value = [&](int key, int component) { return track.values[keyIndex(key) * width + component]; };
    int from = findKeyIndexFast(track.times, t, keyCursor);
    if (!wrap && (from < 0 || from >= count - 1)) {
        const int index = from < 0 ? 0 : count - 1;
        for (int c = 0; c < width; ++c) out.data[c] = value(index, c);
        return out;
    }
    const float begin = keyTime(from), duration = keyTime(from + 1) - begin;
    float alpha = duration == 0 ? 0 : (t - begin) / duration;
    if (isBezier && width == 5) {
        const auto point = [&](float u) {
            const float v = 1 - u;
            return Vec2{3*v*v*u*value(from, 3) + 3*v*u*u*(duration + value(from+1, 1)) + u*u*u*duration,
                v*v*v*value(from, 0) + 3*v*v*u*(value(from, 0)+value(from, 4)) +
                3*v*u*u*(value(from+1, 0)+value(from+1, 2)) + u*u*u*value(from+1, 0)};
        };
        float lo = 0, hi = 1;
        for (int i = 0; i < 10; ++i) { float mid = (lo + hi) * .5f; if (point(mid).x < t - begin) lo = mid; else hi = mid; }
        const Vec2 a = point(lo), b = point(hi);
        out.data[0] = a.y + (b.y-a.y) * (b.x == a.x ? 0 : (t-begin-a.x)/(b.x-a.x));
        return out;
    }
    if (static_cast<size_t>(keyIndex(from)) < track.transitions.size()) {
        const float transition = track.transitions[keyIndex(from)];
        if (transition == 0) alpha = 0;
        else if (transition != 1) alpha = static_cast<float>(godot_ease(alpha, transition));
    }
    if (isRotQuat && width == 4) {
        const Quat rotation = quat_slerp({value(from,0),value(from,1),value(from,2),value(from,3)},
            {value(from+1,0),value(from+1,1),value(from+1,2),value(from+1,3)}, alpha);
        out.data[0] = rotation.x; out.data[1] = rotation.y; out.data[2] = rotation.z; out.data[3] = rotation.w;
        return out;
    }
    for (int c = 0; c < width; ++c) {
        out.data[c] = track.interpMode == 2 ? static_cast<float>(cubicValue(
            value(from-1,c), value(from,c), value(from+1,c), value(from+2,c),
            keyTime(from-1)-begin, duration, keyTime(from+2)-begin, alpha)) :
            value(from,c) + (value(from+1,c)-value(from,c))*alpha;
    }
    return out;
}

SampledValue sampleTrackStep(const content::AutoplayTrack& track, float t, int* keyCursor) {
    const int width = std::clamp(track.valueWidth, 1, 5);
    SampledValue out;
    out.count = width;
    if (track.times.empty() || track.values.empty()) {
        return out;
    }

    int keyIndex = findKeyIndexFast(track.times, t, keyCursor);
    if (keyIndex < 0) keyIndex = 0;

    const int base = keyIndex * width;
    if (base < 0 || base + width > static_cast<int>(track.values.size())) {
        return out;
    }
    for (int c = 0; c < width; ++c) {
        out.data[c] = track.values[static_cast<std::size_t>(base + c)];
    }
    return out;
}

std::string collapseDuplicatePathSegments(const std::string& path) {
    if (path.empty()) {
        return path;
    }

    std::stringstream ss(path);
    std::string segment;
    std::vector<std::string> segments;
    while (std::getline(ss, segment, '/')) {
        if (segment.empty()) {
            continue;
        }
        if (!segments.empty() && segments.back() == segment) {
            continue;
        }
        segments.push_back(segment);
    }

    if (segments.empty()) {
        return {};
    }

    std::string out = segments.front();
    for (std::size_t i = 1; i < segments.size(); ++i) {
        out += "/";
        out += segments[i];
    }
    return out;
}

} // namespace

AutoplayRuntime::~AutoplayRuntime() {
    if (root && !rootLifetime.expired() && root->boundAutoplay == this) {
        root->boundAutoplay = nullptr;
    }
    processing = false;
    clear();
}

void AutoplayRuntime::clear() {
    clearMirroredPose();
    if (processing) {
        pending.push_back([this] { clear(); });
        return;
    }
    if (root && !rootLifetime.expired() && root->boundAutoplay == this) {
        root->boundAutoplay = nullptr;
    }
    root = nullptr;
    rootLifetime.reset();
    methodScope.reset();
    active.clear();
    nodeCache.clear();
    library.clear();
    playerPaths_.clear();
    boundSet_.reset();
    queued.clear();
    speeds.clear();
    pending.clear();
}

void AutoplayRuntime::bind(Node* sceneRoot, const content::AutoplaySet& set) {
    bind(sceneRoot, std::make_shared<content::AutoplaySet>(set));
}

void AutoplayRuntime::bind(Node* sceneRoot, std::shared_ptr<const content::AutoplaySet> set) {
    if (processing) {
        auto lifetime = sceneRoot ? std::weak_ptr<int>(sceneRoot->lifetime) : std::weak_ptr<int>();
        pending.push_back([this, sceneRoot, lifetime, set = std::move(set)]() mutable {
            bind(lifetime.expired() ? nullptr : sceneRoot, std::move(set));
        });
        return;
    }
    clear();
    root = sceneRoot;
    if (!root || !set) return;
    rootLifetime = root->lifetime;
    root->boundAutoplay = this;
    methodScope = std::make_shared<int>(0);
    boundSet_ = std::move(set);

    library.reserve(boundSet_->animations.size());
    playerPaths_.reserve(boundSet_->animations.size());
    active.reserve(boundSet_->animations.size());
    for (const auto& animation : boundSet_->animations) {
        library[makeLibraryKey(animation.playerPath, animation.animationName)] = &animation;
        playerPaths_.insert(animation.playerPath);
        speeds.try_emplace(animation.playerPath, animation.speedScale);
        if (!animation.autoplay) {
            continue;
        }
        ActiveAnimation a;
        a.animation = &animation;
        a.t = 0.0f;
        a.finished = false;
        active.push_back(std::move(a));
    }

    // Godot applies every "RESET" animation at scene load to establish the
    // baseline node state (visible flags, colors, positions) regardless of
    // the autoplay flag. Do the same here so UI nodes start in the correct
    // initial state before any game logic or user-triggered animations run.
    for (const auto& animation : boundSet_->animations) {
        if (!legacyResetBaseline || animation.animationName != "RESET") continue;
        for (const auto& track : animation.tracks) {
            Node* target = resolveTrackTarget(track);
            if (!target) continue;
            applyTrack(target, track, animation.length);
        }
    }

    // Apply t=0 pose immediately for autoplay animations.
    process(0.0f);
}

std::string AutoplayRuntime::makeLibraryKey(const std::string& playerPath, const std::string& animationName) const {
    return playerPath + "\n" + animationName;
}

bool AutoplayRuntime::hasPlayer(const std::string& playerPath) const {
    return playerPaths_.find(playerPath) != playerPaths_.end();
}

std::string AutoplayRuntime::pathForNode(const Node* node) const {
    if (!node) return {};
    const Node* host = node->scriptHost ? node->scriptHost : node;
    const Node* stopRoot = rootNode();
    std::vector<std::string> parts;
    for (const Node* cur = host; cur && cur != stopRoot; cur = cur->parent) {
        if (!cur->parent && !stopRoot) break; // stop before scene root when unbound
        parts.push_back(cur->name);
    }
    std::string rel;
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
        if (!rel.empty()) rel += '/';
        rel += *it;
    }
    if (rel.empty()) {
        return hasPlayer("__prefab") ? std::string("__prefab") : std::string{};
    }
    const std::string prefabPath = "__prefab/" + rel;
    if (hasPlayer(prefabPath)) return prefabPath;
    return rel;
}

void AutoplayRuntime::markAnimatedNodesDynamic() {
    // Reserve animated geometry before the first draw. Otherwise the first
    // write to each animation target repeatedly rebakes the whole static world.
    for (const auto& [key, animation] : library) {
        if (!animation || animation->animationName == "RESET") continue;
        for (const auto& track : animation->tracks)
            if (Node* node = resolveTrackTarget(track)) node->markRuntimeDynamic();
    }
}

Node* AutoplayRuntime::resolveNode(const std::string& path) {
    if (!root || rootLifetime.expired()) return nullptr;
    if (path.empty() || path == ".") return root;

    const auto it = nodeCache.find(path);
    if (it != nodeCache.end() && !it->second.lifetime.expired()) {
        return it->second.node;
    }

    Node* found = root->getNode(path);
    if (!found) {
        if (path == "__prefab") found = root;
        else if (path.rfind("__prefab/", 0) == 0) found = root->getNode(path.substr(9));
    }
    if (!found) {
        const std::string collapsed = collapseDuplicatePathSegments(path);
        if (!collapsed.empty() && collapsed != path) {
            found = root->getNode(collapsed);
        }
    }
    if (found) nodeCache[path] = {found, found->lifetime, true};
    return found;
}

Node* AutoplayRuntime::resolveTrackTarget(const content::AutoplayTrack& track) {
    if (!root || rootLifetime.expired()) return nullptr;
    const auto cached = nodeCache.find(track.targetPath);
    if (cached != nodeCache.end()) {
        if (!cached->second.node) return nullptr;
        if (!cached->second.lifetime.expired()) return cached->second.node;
    }

    Node* direct = resolveNode(track.targetPath);
    if (direct) {
        return direct;
    }

    const std::size_t colon = track.targetPath.rfind(':');
    if (colon == std::string::npos) {
        return nullptr;
    }

    const std::string skeletonPath = track.targetPath.substr(0, colon);
    const std::string boneName = track.targetPath.substr(colon + 1);
    if (skeletonPath.empty() || boneName.empty()) {
        return nullptr;
    }

    Node* resolved = nullptr;
    if (Node* skeleton = resolveNode(skeletonPath)) {
        if (Node* bones = skeleton->getNode("__bones")) {
            resolved = bones->findChild(boneName);
        }
        if (!resolved) {
            resolved = resolveNode(skeletonPath + "/" + boneName);
        }
        if (!resolved) {
            resolved = skeleton->findChild(boneName);
        }
    }
    if (resolved) {
        nodeCache[track.targetPath] = {resolved, resolved->lifetime, true};
    }
    return resolved;
}

namespace {
bool isViewTransformTrack(const content::AutoplayTrack& track) {
    const auto kind=track.propKind==content::TrackProp::Unknown ? content::classifyTrackProperty(track.property):track.propKind;
    return kind==content::TrackProp::Position || kind==content::TrackProp::Scale ||
        kind==content::TrackProp::RotationQuat || kind==content::TrackProp::RotationEuler;
}
bool isViewMirroredTrack(const content::AutoplayTrack& track) {
    const auto kind=track.propKind==content::TrackProp::Unknown ? content::classifyTrackProperty(track.property):track.propKind;
    return isViewTransformTrack(track) || kind==content::TrackProp::Visible;
}
}
void AutoplayRuntime::clearMirroredPose() {
    for(const auto& ref:viewPoseNodes_) if(ref.node && !ref.lifetime.expired())ref.node->clearViewTransform();
    viewPoseNodes_.clear();
    for(const auto& ref:viewVisNodes_) if(ref.node && !ref.lifetime.expired())ref.node->clearViewVisible();
    viewVisNodes_.clear();
}
void AutoplayRuntime::applyMirroredPose(bool thirdPerson) {
    if (!thirdPerson) {
        clearMirroredPose();
        return;
    }
    struct Pose { Node* node; Vec3 p, s; Quat q; };
    std::vector<Pose> poses;
    std::vector<NodeReference> nextPoseNodes;
    std::vector<NodeReference> nextVisNodes;
    for (auto& clip : active) {
        if (clip.viewOnlyTracks.empty() || assignedAnimation(clip.mirrorPlayer) != clip.mirrorAnimation) continue;
        for (size_t i = 0; i < clip.viewOnlyTracks.size(); ++i) {
            if (!clip.viewOnlyTracks[i]) continue;
            const auto& track = clip.animation->tracks[i];
            Node* node = nullptr;
            if (i < clip.resolvedTargets.size() && clip.resolvedTargets[i].resolved &&
                clip.resolvedTargets[i].node && !clip.resolvedTargets[i].lifetime.expired()) {
                node = clip.resolvedTargets[i].node;
            } else {
                node = resolveTrackTarget(track);
            }
            if (!node) continue;
            const auto kind = track.propKind == content::TrackProp::Unknown ? content::classifyTrackProperty(track.property) : track.propKind;
            if (kind == content::TrackProp::Visible) {
                const auto value = sampleTrackStep(track, clip.t, nullptr);
                if (!value.empty()) {
                    node->setViewVisible(value[0] >= 0.5f);
                    nextVisNodes.push_back({node, node->lifetime, true});
                }
                continue;
            }
            auto found = std::find_if(poses.begin(), poses.end(), [&](const auto& p) { return p.node == node; });
            if (found == poses.end()) {
                poses.push_back({node, node->getLocalPosition(), node->getLocalScale(), node->getLocalRotationQuaternion()});
                found = poses.end() - 1;
            }
            const auto value = (track.interpMode == 0 || track.updateMode == 1)
                ? sampleTrackStep(track, clip.t, nullptr)
                : sampleTrackLinear(track, clip.t, nullptr, track.type == "bezier", kind == content::TrackProp::RotationQuat);
            if (kind == content::TrackProp::Position && value.size() >= 3) found->p = {value[0], value[1], value[2]};
            else if (kind == content::TrackProp::Scale && value.size() >= 3) found->s = {value[0], value[1], value[2]};
            else if (kind == content::TrackProp::RotationEuler && value.size() >= 3) found->q = quatFromEulerYXZ({value[0], value[1], value[2]});
            else if (kind == content::TrackProp::RotationQuat && value.size() >= 4) found->q = quatNormalize({value[0], value[1], value[2], value[3]});
        }
    }
    // Clear only previously mirrored nodes that are no longer mirrored this pass,
    // preserving existing viewTransform_ on unchanged poses so Node::setViewTransform's
    // memcmp avoids dirtying transformVersion_ and invalidating skin bone signatures.
    for (const auto& prev : viewPoseNodes_) {
        if (!prev.node || prev.lifetime.expired()) continue;
        const bool kept = std::any_of(poses.begin(), poses.end(), [&](const Pose& p) { return p.node == prev.node; });
        if (!kept) prev.node->clearViewTransform();
    }
    for (const auto& prev : viewVisNodes_) {
        if (!prev.node || prev.lifetime.expired()) continue;
        const bool kept = std::any_of(nextVisNodes.begin(), nextVisNodes.end(), [&](const NodeReference& r) { return r.node == prev.node; });
        if (!kept) prev.node->clearViewVisible();
    }
    nextPoseNodes.reserve(poses.size());
    for (const auto& pose : poses) {
        Mat4 matrix = mat4_rotateQuat(pose.q);
        matrix.m[0] *= pose.s.x; matrix.m[1] *= pose.s.x; matrix.m[2] *= pose.s.x;
        matrix.m[4] *= pose.s.y; matrix.m[5] *= pose.s.y; matrix.m[6] *= pose.s.y;
        matrix.m[8] *= pose.s.z; matrix.m[9] *= pose.s.z; matrix.m[10] *= pose.s.z;
        matrix.m[12] = pose.p.x; matrix.m[13] = pose.p.y; matrix.m[14] = pose.p.z;
        pose.node->setViewTransform(matrix);
        nextPoseNodes.push_back({pose.node, pose.node->lifetime, true});
    }
    viewPoseNodes_ = std::move(nextPoseNodes);
    viewVisNodes_ = std::move(nextVisNodes);
}

void AutoplayRuntime::applyTrack(Node* target, const content::AutoplayTrack& track, float t, int* keyCursor) {
    if (!target || track.times.empty()) return;

    const bool hasMeta = (track.propKind != content::TrackProp::Unknown);
    const content::TrackProp kind = hasMeta ? track.propKind : content::classifyTrackProperty(track.property);
    const bool isStep = hasMeta ? track.isStep : (kind == content::TrackProp::Visible || track.interpMode == 0 || track.updateMode == 1);
    const bool isBezier = hasMeta ? track.isBezier : (track.type == "bezier");
    const SampledValue sampled = isStep
        ? sampleTrackStep(track, t, keyCursor)
        : sampleTrackLinear(track, t, keyCursor, isBezier, kind == content::TrackProp::RotationQuat);
    if (sampled.empty()) {
        return;
    }

    switch (kind) {
        case content::TrackProp::Position:
            if (sampled.size() >= 3) target->setLocalPosition({sampled[0], sampled[1], sampled[2]});
            return;
        case content::TrackProp::RotationQuat:
            if (sampled.size() >= 4) target->setLocalRotationQuaternion(quatNormalize({sampled[0], sampled[1], sampled[2], sampled[3]}));
            return;
        case content::TrackProp::Scale:
            if (sampled.size() >= 3) {
                target->setLocalScale({sampled[0], sampled[1], sampled[2]});
                if (target->ui.enabled && target->ui.typeName != "Label3D") {
                    target->ui.scale2D = {sampled[0], sampled[1]};
                }
            }
            return;
        case content::TrackProp::RotationEuler:
            if (sampled.size() >= 3) target->setLocalRotationQuaternion(quatFromEulerYXZ({sampled[0], sampled[1], sampled[2]}));
            return;
        case content::TrackProp::RotationX: {
            Vec3 euler = target->rotation_degrees;
            euler.x = sampled[0] * (180.0f / 3.14159265358979323846f);
            target->rotation_degrees = euler;
            target->markRuntimeDynamic();
            return;
        }
        case content::TrackProp::RotationY: {
            Vec3 euler = target->rotation_degrees;
            euler.y = sampled[0] * (180.0f / 3.14159265358979323846f);
            target->rotation_degrees = euler;
            target->markRuntimeDynamic();
            return;
        }
        case content::TrackProp::RotationZ:
            if (target->ui.enabled) {
                target->ui.rotation = sampled[0];
                return;
            }
            target->setLocalRotationQuaternion(quatFromEulerYXZ({0.0f, 0.0f, sampled[0]}));
            return;
        case content::TrackProp::Visible:
            target->setVisible(sampled[0] >= 0.5f);
            return;
        case content::TrackProp::ModulateColor:
            if (sampled.size() >= 4) target->setModulateColor({sampled[0], sampled[1], sampled[2], sampled[3]});
            return;
        case content::TrackProp::UiFontColor:
            if (sampled.size() >= 4) target->ui.fontColor = {sampled[0], sampled[1], sampled[2], sampled[3]};
            return;
        case content::TrackProp::UiColor:
            if (sampled.size() >= 4) target->ui.color = {sampled[0], sampled[1], sampled[2], sampled[3]};
            return;
        case content::TrackProp::UiPosition:
            if (sampled.size() >= 2 && target->ui.enabled) {
                target->ui.animOffset2D = {
                    sampled[0] - target->ui.basePosition2D.x,
                    sampled[1] - target->ui.basePosition2D.y,
                };
            }
            return;
        case content::TrackProp::VisibleCharacters:
            target->visible_characters = static_cast<int>(sampled[0]);
            if (target->visible_characters >= 0) target->visible_ratio = 1.0f;
            return;
        case content::TrackProp::MaxLinesVisible:
            target->max_lines_visible = static_cast<int>(sampled[0]);
            return;
        case content::TrackProp::VisibleRatio:
            target->visible_ratio = sampled[0];
            target->visible_characters = -1;
            return;
        case content::TrackProp::VhsResolution:
            if (sampled.size() >= 2) target->vhsResolution = {sampled[0], sampled[1]};
            return;
        case content::TrackProp::VhsIntensity:
            target->vhsIntensity = sampled[0];
            return;
        case content::TrackProp::VhsTransparency:
            target->vhsTransparency = sampled[0];
            return;
        case content::TrackProp::Focused: {
            Node* script = resolveMethodTarget ? resolveMethodTarget(track.targetPath) : target;
            if (script) if (auto setter = script->resolveScriptMethod("__property_focused", 1)) {
                Variant value(sampled[0] >= .5f); setter(std::span<const Variant>(&value, 1));
            }
            return;
        }
        case content::TrackProp::CastShadow:
            target->castShadow = static_cast<int>(sampled[0]);
            return;
        case content::TrackProp::Fov:
            target->fov = sampled[0];
            return;
        case content::TrackProp::LightEnergy:
            target->light_energy = sampled[0];
            return;
        case content::TrackProp::OmniRange:
            target->omni_range = sampled[0];
            return;
        case content::TrackProp::Transparency:
            target->transparency = sampled[0];
            target->markRuntimeDynamic();
            return;
        case content::TrackProp::Layers:
            target->set_layer_mask(static_cast<int>(sampled[0]));
            return;
        case content::TrackProp::Emitting:
            target->emitting = sampled[0] >= 0.5f;
            return;
        case content::TrackProp::SelfModulate:
            if (sampled.size() >= 4) target->ui.selfModulate = {sampled[0], sampled[1], sampled[2], sampled[3]};
            return;
        case content::TrackProp::EnvBrightness:
            target->environment->adjustment_brightness = sampled[0];
            if (onGradeProperty) onGradeProperty(track.property, sampled[0]);
            return;
        case content::TrackProp::EnvContrast:
            target->environment->adjustment_contrast = sampled[0];
            if (onGradeProperty) onGradeProperty(track.property, sampled[0]);
            return;
        case content::TrackProp::VignetteBrightness:
            if (onGradeProperty) onGradeProperty(track.property, sampled[0]);
            return;
        case content::TrackProp::MaterialAlbedo:
            if (sampled.size() >= 4 && target->material_override) {
                target->material_override->albedo_color = {sampled[0], sampled[1], sampled[2], sampled[3]};
            }
            return;
        case content::TrackProp::Surface0Albedo:
            if (sampled.size() >= 4) {
                Node* surface = target->meshSurfaces.empty() ? target : target->meshSurfaces[0];
                if (surface) {
                    auto* material = surface->surfaceMaterial ? surface->surfaceMaterial : surface->authoredMaterial;
                    if (!material) { material = surface->material_override; surface->surfaceMaterial = material; }
                    if (material) material->albedo_color = {sampled[0], sampled[1], sampled[2], sampled[3]};
                }
            }
            return;
        case content::TrackProp::MaterialEmissionEnergy:
            if (target->material_override) target->material_override->emission_energy = sampled[0];
            return;
        case content::TrackProp::MaterialUvOffset:
            if (sampled.size() >= 3 && target->material_override) {
                target->material_override->uv1_offset = {sampled[0], sampled[1], sampled[2]};
            }
            return;
        case content::TrackProp::MaterialUvScale:
            if (sampled.size() >= 3 && target->material_override) {
                target->material_override->uv1_scale = {sampled[0], sampled[1], sampled[2]};
            }
            return;
        case content::TrackProp::Unknown:
        default:
            return;
    }
}

bool AutoplayRuntime::timeCrossed(float prev, float curr, float eventTime, bool looped) const {
    if (!looped) {
        return eventTime > prev && eventTime <= curr;
    }
    if (prev <= curr) {
        return eventTime > prev && eventTime <= curr;
    }
    return eventTime > prev || eventTime <= curr;
}

void AutoplayRuntime::dispatchMethod(const content::AutoplayMethodCall& call) {
    if (!call.arguments) {
        if (onMethodCall) onMethodCall(call.targetPath, call.method, call.argsRaw);
        return;
    }
    Node* target = resolveMethodTarget ? resolveMethodTarget(call.targetPath) : nullptr;
    if (!target) target = resolveNode(call.targetPath);
    auto method = target ? target->resolveScriptMethod(call.method, call.arguments->size()) : Node::ScriptMethod{};
    if (!method) {
        if (call.arguments->empty() && onMethodCall) {
            if (call.deferred) {
                deferred_calls::push([this, scope = std::weak_ptr<int>(methodScope), owner = rootLifetime,
                                      path = call.targetPath, name = call.method] {
                    if (!scope.expired() && !owner.expired() && onMethodCall) onMethodCall(path, name, "[]");
                });
            } else {
                onMethodCall(call.targetPath, call.method, "[]");
            }
        } else if (onMethodError) {
            onMethodError(call.targetPath + ':' + call.method + " has no compatible method");
        }
        return;
    }

    std::vector<Variant> args;
    args.reserve(call.arguments->size());
    for (const auto& value : *call.arguments) {
        std::visit([&](const auto& item) { args.emplace_back(item); }, value);
    }
    auto invoke = [this, scope = std::weak_ptr<int>(methodScope),
                   owner = runtime_owner::Context{target->lifetime, true}, method = std::move(method),
                   targetPath = call.targetPath, methodName = call.method,
                   location = call.targetPath + ':' + call.method, args = std::move(args)] {
        if (scope.expired() || !owner.alive()) return;
        if (onMethodDispatched) onMethodDispatched(targetPath, methodName);
        runtime_owner::Guard guard(owner);
        if (!method(args) && onMethodError) onMethodError(location + " rejected its arguments");
    };
    if (call.deferred) deferred_calls::push(std::move(invoke));
    else invoke();
}

void AutoplayRuntime::dispatchEvents(ActiveAnimation& anim, float prev, float curr, bool looped) {
    if (!anim.animation) return;
    const auto& methodCalls = anim.useFilteredEvents ? anim.filteredMethodCalls : anim.animation->methodCalls;
    const auto& audioCalls  = anim.useFilteredEvents ? anim.filteredAudioCalls  : anim.animation->audioCalls;
    if (!anim.started) {
        for (const auto& call : methodCalls) {
            if (call.time <= 0.0f) dispatchMethod(call);
        }
        for (const auto& call : audioCalls) {
            if (call.time <= 0.0f && onAudioCall) {
                onAudioCall(call.targetPath, call.streamPath, call.startOffset, call.endOffset);
            }
        }
        anim.started = true;
    }

    for (const auto& call : methodCalls) {
        if (!(anim.direction < 0 ? timeCrossed(curr, prev, call.time, looped) : timeCrossed(prev, curr, call.time, looped))) {
            continue;
        }
        dispatchMethod(call);
    }

    for (const auto& call : audioCalls) {
        if (!(anim.direction < 0 ? timeCrossed(curr, prev, call.time, looped) : timeCrossed(prev, curr, call.time, looped))) {
            continue;
        }
        if (onAudioCall) {
            onAudioCall(call.targetPath, call.streamPath, call.startOffset, call.endOffset);
        }
    }
}

void AutoplayRuntime::applyAnimationFinal(const std::string& playerPath, const std::string& animationName) {
    if (!root) return;
    const auto it = library.find(makeLibraryKey(playerPath, animationName));
    if (it == library.end() || !it->second) return;
    const auto& anim = *it->second;
    for (const auto& track : anim.tracks) {
        Node* target = resolveTrackTarget(track);
        if (!target) continue;
        applyTrack(target, track, anim.length);
    }
}

bool AutoplayRuntime::playAnimation(const std::string& playerPath, const std::string& animationName, bool restart, const std::string& mirrorPlayer, const std::string& mirrorAnimation) {
    if (processing) {
        if (!library.count(makeLibraryKey(playerPath, animationName))) return false;
        pending.push_back([=, this] { playAnimation(playerPath, animationName, restart, mirrorPlayer, mirrorAnimation); });
        return true;
    }
    if (!root || playerPath.empty() || animationName.empty()) {
        return false;
    }

    const auto itLib = library.find(makeLibraryKey(playerPath, animationName));
    if (itLib == library.end() || !itLib->second) {
        return false;
    }

    // When restart=false, keep the animation running if it is already playing.
    // Check BEFORE erasing to avoid removing the animation and then early-returning
    // without re-adding it (which silently stops the animation).
    if (!restart) {
        for (const auto& a : active) {
            if (a.animation &&
                a.animation->playerPath == playerPath &&
                !a.finished &&
                a.animation->animationName == animationName) {
                return true;
            }
        }
    }

    // Stop every currently-active animation for this player, then start the new one.
    active.erase(
        std::remove_if(active.begin(), active.end(),
            [&](const ActiveAnimation& a) {
                return !a.animation || a.animation->playerPath == playerPath;
            }),
        active.end()
    );

    ActiveAnimation a;
    a.animation = itLib->second;
    if (!mirrorPlayer.empty()) {
        const auto primary = library.find(makeLibraryKey(mirrorPlayer, mirrorAnimation));
        if (primary != library.end() && primary->second) {
            a.useFilteredEvents = true;
            a.mirrorPlayer=mirrorPlayer;a.mirrorAnimation=mirrorAnimation;
            a.viewOnlyTracks.resize(a.animation->tracks.size(),false);
            for(size_t i=0;i<a.animation->tracks.size();++i) {
                const auto& track=a.animation->tracks[i];
                if(!isViewMirroredTrack(track))continue;
                Node* target=resolveTrackTarget(track);
                a.viewOnlyTracks[i]=target && std::any_of(primary->second->tracks.begin(),primary->second->tracks.end(),[&](const auto& fp) {
                    return isViewMirroredTrack(fp) && fp.property==track.property && resolveTrackTarget(fp)==target;
                });
            }
            a.filteredMethodCalls = a.animation->methodCalls;
            auto& calls = a.filteredMethodCalls;
            calls.erase(std::remove_if(calls.begin(), calls.end(), [&](const auto& call) {
                return std::any_of(primary->second->methodCalls.begin(), primary->second->methodCalls.end(), [&](const auto& other) {
                    return call.targetPath == other.targetPath && call.method == other.method &&
                        call.argsRaw == other.argsRaw && call.arguments == other.arguments;
                });
            }), calls.end());
            a.filteredAudioCalls = a.animation->audioCalls;
            auto& audio = a.filteredAudioCalls;
            audio.erase(std::remove_if(audio.begin(), audio.end(), [&](const auto& call) {
                return std::any_of(primary->second->audioCalls.begin(), primary->second->audioCalls.end(), [&](const auto& other) {
                    return call.targetPath == other.targetPath && call.streamPath == other.streamPath &&
                        call.startOffset == other.startOffset && call.endOffset == other.endOffset;
                });
            }), audio.end());
        }
    }

    a.t = 0.0f;
    a.finished = false;
    a.started = false;
    active.push_back(std::move(a));

    process(0.0f);
    return true;
}

std::string AutoplayRuntime::assignedAnimation(const std::string& path) const {
    for (const auto& clip : active) if (clip.animation && clip.animation->playerPath == path) return clip.animation->animationName;
    return {};
}
void AutoplayRuntime::playBackwards(const std::string& path, const std::string& name) {
    if (processing) { pending.push_back([this, path, name] { playBackwards(path, name); }); return; }
    if (!playAnimation(path, name, true)) return;
    for (auto& clip : active) if (clip.animation && clip.animation->playerPath == path) {
        clip.direction = -1; clip.t = clip.animation->length; clip.finished = false;
        for (const auto& track : clip.animation->tracks) if (Node* node = resolveTrackTarget(track)) applyTrack(node, track, clip.t);
    }
}

void AutoplayRuntime::stopPlayerAnimations(const std::string& playerPath) {
    if (processing) {
        pending.push_back([=, this] { stopPlayerAnimations(playerPath); });
        return;
    }
    if (playerPath.empty()) {
        return;
    }
    active.erase(
        std::remove_if(active.begin(), active.end(),
            [&](const ActiveAnimation& a) { return !a.animation || a.animation->playerPath == playerPath; }),
        active.end()
    );
    queued.erase(playerPath);
}

void AutoplayRuntime::stopAllAnimations() {
    if (processing) { pending.push_back([this] { stopAllAnimations(); }); return; }
    active.clear();
    queued.clear();
}

bool AutoplayRuntime::isPlaying(const std::string& playerPath, const std::string& animationName) const {
    for (const auto& anim : active) {
        if (!anim.animation || anim.finished || anim.paused) {
            continue;
        }
        if (anim.animation->playerPath == playerPath && anim.animation->animationName == animationName) {
            return true;
        }
    }
    return false;
}

float AutoplayRuntime::currentAnimationTime(const std::string& playerPath, const std::string& animationName) const {
    for (const auto& anim : active) {
        if (!anim.animation || anim.finished || anim.paused) {
            continue;
        }
        if (anim.animation->playerPath == playerPath && anim.animation->animationName == animationName) {
            return anim.t;
        }
    }
    return -1.0f;
}

bool AutoplayRuntime::activeOrFinishedTimeWithPrefix(const std::string& playerPath,
                                                     const std::string& namePrefix,
                                                     float& outTime) const {
    for (const auto& anim : active) {
        if (!anim.animation) continue;
        if (anim.animation->playerPath != playerPath) continue;
        if (anim.animation->animationName.rfind(namePrefix, 0) != 0) continue;
        outTime = anim.finished ? anim.animation->length : anim.t;
        return true;
    }
    return false;
}

bool AutoplayRuntime::sampleAnimationToNode(const std::string& playerPath,
                                            const std::string& animationName,
                                            float time,
                                            Node& target) const {
    const auto it = library.find(makeLibraryKey(playerPath, animationName));
    if (it == library.end() || !it->second) return false;
    const auto& clip = *it->second;
    const float clamped = (clip.length > 0.0f) ? std::clamp(time, 0.0f, clip.length) : std::max(0.0f, time);
    for (const auto& track : clip.tracks) {
        if (track.times.empty() || track.values.empty()) continue;
        const bool hasMeta = (track.propKind != content::TrackProp::Unknown);
        const content::TrackProp kind = hasMeta ? track.propKind : content::classifyTrackProperty(track.property);
        const bool isStep = hasMeta ? track.isStep : (kind == content::TrackProp::Visible || track.interpMode == 0 || track.updateMode == 1);
        const bool isBezier = hasMeta ? track.isBezier : (track.type == "bezier");
        const SampledValue sampled = isStep
            ? sampleTrackStep(track, clamped, nullptr)
            : sampleTrackLinear(track, clamped, nullptr, isBezier, kind == content::TrackProp::RotationQuat);
        if (sampled.empty()) continue;
        switch (kind) {
            case content::TrackProp::Position:
                if (sampled.size() >= 3) target.setLocalPosition({sampled[0], sampled[1], sampled[2]});
                break;
            case content::TrackProp::RotationQuat:
                if (sampled.size() >= 4) target.setLocalRotationQuaternion(quatNormalize({sampled[0], sampled[1], sampled[2], sampled[3]}));
                break;
            case content::TrackProp::RotationEuler:
                if (sampled.size() >= 3) target.setLocalRotationQuaternion(quatFromEulerYXZ({sampled[0], sampled[1], sampled[2]}));
                break;
            case content::TrackProp::Scale:
                if (sampled.size() >= 3) target.setLocalScale({sampled[0], sampled[1], sampled[2]});
                break;
            case content::TrackProp::Fov:
                target.fov = sampled[0];
                break;
            default:
                break;
        }
    }
    return true;
}

void AutoplayRuntime::process(float dt) {
    if (!root || rootLifetime.expired() || processing) return;
    processing = true;
    struct BatchedDirtyGuard {
        BatchedDirtyGuard() { Node::beginBatchedDirty(); }
        ~BatchedDirtyGuard() { Node::endBatchedDirty(); }
    } dirtyGuard;
    const uint32_t currentTopo = Node::getTopologyVersion();

    for (auto& anim : active) {
        if (!anim.animation || anim.finished || anim.paused) {
            continue;
        }
        const auto& clip = *anim.animation;

        const float prev = anim.t;
        const float speed = speedScale(clip.playerPath) * anim.direction;
        float next = anim.t + dt * speed;
        bool looped = false;

        const float length = clip.length;
        if (length > 0.000001f) {
            if (clip.loop) {
                float wrapped = std::fmod(next, length);
                if (wrapped < 0.0f) wrapped += length;
                if (next >= length || next < 0.0f) {
                    looped = true;
                }
                next = wrapped;
            } else if (speed < 0 && next <= 0) {
                next = 0;
                anim.finished = true;
            } else if (speed >= 0 && next >= length) {
                next = length;
                anim.finished = true;
            }
        }
        else if (!clip.loop) anim.finished = true;
        anim.t = next;

        const size_t trackCount = clip.tracks.size();
        if (anim.resolvedTargets.size() != trackCount) {
            anim.resolvedTargets.assign(trackCount, NodeReference{});
            anim.trackKeyCursors.assign(trackCount, 0);
            anim.lastCheckedTopo = 0;
        } else if (looped) {
            std::fill(anim.trackKeyCursors.begin(), anim.trackKeyCursors.end(), 0);
        }
        const bool needTopoVerify = (anim.lastCheckedTopo != currentTopo);
        for (size_t ti = 0; ti < trackCount; ++ti) {
            const auto& track = clip.tracks[ti];
            if(ti<anim.viewOnlyTracks.size() && anim.viewOnlyTracks[ti])continue;
            if (track.updateMode == 1) {
                const auto crossed = [&](float time) {
                    return (!anim.started && time == 0.0f) || (speed < 0 ? timeCrossed(anim.t, prev, time, looped) : timeCrossed(prev, anim.t, time, looped));
                };
                if (std::none_of(track.times.begin(), track.times.end(), crossed)) continue;
            }
            NodeReference& ref = anim.resolvedTargets[ti];
            Node* target = nullptr;
            if (ref.resolved) {
                if (ref.node) {
                    if (!needTopoVerify || !ref.lifetime.expired()) {
                        target = ref.node;
                    } else {
                        ref.node = nullptr;
                        ref.lifetime.reset();
                        ref.resolved = false;
                    }
                } else if (needTopoVerify) {
                    ref.resolved = false;
                }
            }
            if (!ref.resolved) {
                target = resolveTrackTarget(track);
                ref.resolved = true;
                if (target) {
                    ref.node = target;
                    ref.lifetime = target->lifetime;
                } else {
                    ref.node = nullptr;
                    ref.lifetime.reset();
                }
            }
            if (!target) continue;
            applyTrack(target, track, anim.t, &anim.trackKeyCursors[ti]);
        }
        if (needTopoVerify) anim.lastCheckedTopo = currentTopo;

        dispatchEvents(anim, prev, anim.t, looped);
        if (anim.finished) {
            if (auto* player = resolveNode(clip.playerPath)) {
                player->emit_signal("animation_finished", clip.animationName);
            }
            auto& queue = queued[clip.playerPath];
            if (!queue.empty()) {
                const auto path = clip.playerPath;
                const auto name = queue.front();
                queue.erase(queue.begin());
                pending.push_back([=, this] {
                    const auto replacement = std::find_if(active.begin(), active.end(), [&](const auto& activeClip) {
                        return activeClip.animation && activeClip.animation->playerPath == path && !activeClip.finished;
                    });
                    if (replacement == active.end()) playAnimation(path, name);
                });
            }
        }
    }
    processing = false;
    auto commands = std::move(pending);
    pending.clear();
    for (auto& command : commands) command();
}

bool AutoplayRuntime::isPlayerPlaying(const std::string& path) const {
    for (const auto& anim : active)
        if (anim.animation && anim.animation->playerPath == path && !anim.finished && !anim.paused) return true;
    return false;
}
float AutoplayRuntime::animationLength(const std::string& path, const std::string& name) const {
    const auto it = library.find(makeLibraryKey(path, name));
    return (it == library.end() || !it->second) ? 0.0f : it->second->length;
}
void AutoplayRuntime::queueAnimation(const std::string& path, const std::string& name) {
    if (!library.count(makeLibraryKey(path, name))) return;
    if (isPlayerPlaying(path)) queued[path].push_back(name);
    else playAnimation(path, name);
}
float AutoplayRuntime::speedScale(const std::string& path) const {
    const auto it = speeds.find(path);
    return it == speeds.end() ? 1.0f : it->second;
}

void AutoplayRuntime::setSpeedScale(const std::string& path, float rate) {
    if (std::isfinite(rate) && rate >= 0.0f) speeds[path] = rate;
}

GodotSignal* AutoplayRuntime::finishedSignal(const std::string& path) {
    Node* player = resolveNode(path);
    return player ? &player->signal("animation_finished") : nullptr;
}

bool AutoplayRuntime::connectFinished(const std::string& path,
                                      std::function<void(const std::string&)> callback, bool once) {
    auto* signal = finishedSignal(path);
    if (!signal || !callback) return false;
    auto handler = [callback = std::move(callback)](std::span<const Variant> arguments) {
        if (!arguments.empty()) callback(arguments.front().asString());
    };
    return once ? signal->connectOnce(std::move(handler)) : signal->connect(std::move(handler));
}

void AutoplayRuntime::pausePlayer(const std::string& path, bool paused) {
    for (auto& anim : active) if (anim.animation && anim.animation->playerPath == path) anim.paused = paused;
}
void AutoplayRuntime::seekPlayer(const std::string& path, float time, bool update) {
    for (auto& anim : active) {
        if (!anim.animation || anim.animation->playerPath != path) continue;
        anim.t = std::clamp(time, 0.0f, anim.animation->length);
        std::fill(anim.trackKeyCursors.begin(), anim.trackKeyCursors.end(), 0);
        if (update) for (const auto& track : anim.animation->tracks)
            if (Node* target = resolveTrackTarget(track)) applyTrack(target, track, anim.t);
    }
}
