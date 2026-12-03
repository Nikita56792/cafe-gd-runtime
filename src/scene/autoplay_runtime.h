#pragma once

#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "node.h"
#include "../content/autoplay_loader.h"

class AutoplayRuntime {
public:
    ~AutoplayRuntime();
    bool legacyResetBaseline = false;
    std::function<void(const std::string& targetPath, const std::string& methodName, const std::string& argsRaw)> onMethodCall;
    std::function<void(const std::string& targetPath, const std::string& methodName)> onMethodDispatched;
    std::function<void(const std::string& targetPath, const std::string& streamPath, float startOffset, float endOffset)> onAudioCall;

    std::function<Node*(const std::string&)> resolveMethodTarget;
    std::function<void(const std::string&)> onMethodError;
    std::function<void(const std::string&, float)> onGradeProperty;
    void clear();
    void bind(Node* sceneRoot, const content::AutoplaySet& set);
    void bind(Node* sceneRoot, std::shared_ptr<const content::AutoplaySet> set);
    void process(float dt);
    bool playAnimation(const std::string& playerPath, const std::string& animationName, bool restart = true, const std::string& mirrorPlayer = {}, const std::string& mirrorAnimation = {});
    // Apply all tracks of an animation instantly at t=length without starting
    // the animation timeline. Used to skip intros / apply final state immediately.
    void applyAnimationFinal(const std::string& playerPath, const std::string& animationName);
    void playBackwards(const std::string& playerPath,const std::string& animationName);
    std::string assignedAnimation(const std::string& playerPath) const;
    void stopPlayerAnimations(const std::string& playerPath);
    void stopAllAnimations();
    bool isPlaying(const std::string& playerPath, const std::string& animationName) const;
    float currentAnimationTime(const std::string& playerPath, const std::string& animationName) const;
    bool activeOrFinishedTimeWithPrefix(const std::string& playerPath, const std::string& namePrefix, float& outTime) const;
    bool sampleAnimationToNode(const std::string& playerPath, const std::string& animationName, float time, Node& target) const;
    bool isPlayerPlaying(const std::string& playerPath) const;
    float animationLength(const std::string& playerPath, const std::string& name) const;
    void queueAnimation(const std::string& playerPath, const std::string& name);
    float speedScale(const std::string& path) const;
    void setSpeedScale(const std::string& path, float rate);
    GodotSignal* finishedSignal(const std::string& path);
    bool connectFinished(const std::string& path, std::function<void(const std::string&)> callback,
                         bool once = false);
    void pausePlayer(const std::string& playerPath, bool paused = true);
    void seekPlayer(const std::string& playerPath, float time, bool update);
    void markAnimatedNodesDynamic();
    void applyMirroredPose(bool thirdPerson);
    void clearMirroredPose();
    Node* rootNode() const { return (root && !rootLifetime.expired()) ? root : nullptr; }
    bool hasPlayer(const std::string& playerPath) const;
    std::string pathForNode(const Node* node) const;

private:
    struct NodeReference {
        Node* node = nullptr;
        std::weak_ptr<int> lifetime;
        bool resolved = false;
    };
    struct ActiveAnimation {
        const content::AutoplayAnimation* animation = nullptr;
        bool useFilteredEvents = false;
        std::string mirrorPlayer, mirrorAnimation;
        std::vector<bool> viewOnlyTracks;
        std::vector<content::AutoplayMethodCall> filteredMethodCalls;
        std::vector<content::AutoplayAudioCall> filteredAudioCalls;
        std::vector<NodeReference> resolvedTargets;
        std::vector<int> trackKeyCursors;
        uint32_t lastCheckedTopo = 0;
        float t = 0.0f;
        bool finished = false;
        bool started = false;
        bool paused = false;
        float direction = 1;
    };

    Node* root = nullptr;
    std::shared_ptr<const content::AutoplaySet> boundSet_;
    std::vector<ActiveAnimation> active;
    std::vector<NodeReference> viewPoseNodes_;
    std::vector<NodeReference> viewVisNodes_;
    std::weak_ptr<int> rootLifetime;
    std::shared_ptr<int> methodScope;
    std::unordered_map<std::string, NodeReference> nodeCache;
    std::unordered_map<std::string, const content::AutoplayAnimation*> library;
    std::unordered_set<std::string> playerPaths_;
    std::unordered_map<std::string, std::vector<std::string>> queued;
    std::unordered_map<std::string, float> speeds;
    bool processing = false;
    std::vector<std::function<void()>> pending;

    Node* resolveNode(const std::string& path);
    Node* resolveTrackTarget(const content::AutoplayTrack& track);
    void applyTrack(Node* target, const content::AutoplayTrack& track, float t, int* keyCursor = nullptr);
    bool timeCrossed(float prev, float curr, float eventTime, bool looped) const;
    void dispatchMethod(const content::AutoplayMethodCall& call);
    void dispatchEvents(ActiveAnimation& anim, float prev, float curr, bool looped);
    std::string makeLibraryKey(const std::string& playerPath, const std::string& animationName) const;
};

// Global runtime (defined in main.cpp) used by translated AnimationPlayer refs.
extern AutoplayRuntime* g_autoplay;

// Godot Animation resource (AnimationPlayer.get_animation(name) → Animation).
// Managers read its length to time follow-up actions. Real clip lengths are bound
// from the autoplay data at the wiring phase.
struct Animation {
    float length = 1.0f;
    float get_length() const { return length; }
    int   get_track_count() const { return 0; }
    void  set_length(float l) { length = l; }
    Animation* operator->() { return this; }
    const Animation* operator->() const { return this; }
};

// Translated GDScript represents each @export AnimationPlayer as an
// AnimationPlayerRef* — a handle holding the player node's scene path (bound from
// the layout's manager_bind) that forwards play/stop/queries to g_autoplay.
struct AnimationPlayerRef {
    class SpeedScale {
        std::string path_;
        AutoplayRuntime** rt_;
    public:
        explicit SpeedScale(std::string path, AutoplayRuntime** rt) : path_(std::move(path)), rt_(rt) {}
        AutoplayRuntime* target() const { return (rt_ && *rt_) ? *rt_ : g_autoplay; }
        operator float() const { auto* a = target(); return a ? a->speedScale(path_) : 1.0f; }
        SpeedScale& operator=(float rate) {
            if (auto* a = target()) a->setSpeedScale(path_, rate);
            return *this;
        }
        SpeedScale& operator=(const SpeedScale& other) { return operator=(static_cast<float>(other)); }
    };

    const std::string path;
    std::string current_animation;
    AutoplayRuntime* runtime = nullptr;   // null = global g_autoplay; set for per-prefab AutoplayRuntime
    SpeedScale speed_scale;
    Node* parent = nullptr;

    explicit AnimationPlayerRef(std::string playerPath = {}, Node* parentNode = nullptr, AutoplayRuntime* customRuntime = nullptr)
        : path(std::move(playerPath)), runtime(customRuntime), speed_scale(path, &runtime), parent(parentNode) {}

    AutoplayRuntime* activeRuntime() const { return runtime ? runtime : g_autoplay; }

    GodotSignal* finishedSignal() const {
        auto* a = activeRuntime();
        return a ? a->finishedSignal(path) : nullptr;
    }
    bool connect_finished(std::function<void(const std::string&)> callback, bool once = false) const {
        auto* a = activeRuntime();
        return a && a->connectFinished(path, std::move(callback), once);
    }

    void play(const std::string& anim) {
        current_animation = anim;
        if (auto* a = activeRuntime()) a->playAnimation(path, anim, true);
    }
    void playMirrored(const AnimationPlayerRef* primary, const std::string& anim) {
        current_animation=anim;
        if (auto* a=activeRuntime()) a->playAnimation(path,anim,true,
            primary ? primary->path : std::string{}, primary ? primary->current_animation : std::string{});
    }
    void play_backwards(const std::string& anim) {
        current_animation = anim;
        if (auto* a = activeRuntime()) a->playBackwards(path, anim);
    }
    void play() {                      // Godot resume — replay last animation
        if (auto* a = activeRuntime(); a && !current_animation.empty()) {
            a->pausePlayer(path, false);
            a->playAnimation(path, current_animation, false);
        }
    }
    void stop(bool /*keep_state*/ = false) { if (auto* a = activeRuntime()) a->stopPlayerAnimations(path); }
    bool is_playing() const { auto* a = activeRuntime(); return a && a->isPlayerPlaying(path); }
    bool isPlaying() const { return is_playing(); }
    bool isPlaying(const std::string& anim) const {
        auto* a = activeRuntime();
        return a && a->isPlaying(path, anim);
    }
    void pause() { if (auto* a = activeRuntime()) a->pausePlayer(path); }
    void seek(float t, bool update = false) { if (auto* a = activeRuntime()) a->seekPlayer(path, t, update); }
    void queue(const std::string& anim) { if (auto* a = activeRuntime()) a->queueAnimation(path, anim); }
    float get_animation_length(const std::string& anim) const {
        auto* a = activeRuntime();
        return a ? a->animationLength(path, anim) : 0.0f;
    }
    // Godot AnimationPlayer.get_animation(name) → the Animation resource. The port
    // drives animations via g_autoplay; return a stub the caller can query.
    mutable Animation clip;
    Animation get_animation(const std::string& name = "") const {
        clip.length = get_animation_length(name.empty() ? current_animation : name);
        return clip;
    }
};

// Convert a dynamic Node* (e.g. from get_child()/getNode()) to an AnimationPlayerRef*
// backed by the owning scene or prefab AutoplayRuntime (with lifetime-guarded cache).
inline AnimationPlayerRef* gd_as_anim_player(Node* n, AutoplayRuntime* rt = nullptr) {
    if (!n) return nullptr;
    Node* host = n->scriptHost ? n->scriptHost : n;
    if (!rt) {
        for (Node* p = host; p; p = p->parent) {
            if (p->boundAutoplay) {
                rt = p->boundAutoplay;
                break;
            }
        }
        if (!rt) rt = g_autoplay;
    }
    const std::string resolvedPath = rt ? rt->pathForNode(host) : host->nodePathFor(".");
    struct CachedAnimPlayer {
        std::weak_ptr<int> lifetime;
        std::unique_ptr<AnimationPlayerRef> ref;
    };
    static std::unordered_map<const Node*, CachedAnimPlayer> cache;
    if (cache.size() > 256) {
        for (auto it = cache.begin(); it != cache.end(); ) {
            if (it->second.lifetime.expired()) it = cache.erase(it);
            else ++it;
        }
    }
    auto& slot = cache[host];
    if (slot.lifetime.expired() || !slot.ref || slot.ref->runtime != rt || slot.ref->path != resolvedPath) {
        slot.lifetime = host->lifetime;
        slot.ref = std::make_unique<AnimationPlayerRef>(resolvedPath, host->parent, rt);
    }
    return slot.ref.get();
}
