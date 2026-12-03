#pragma once
#include <string>
#include <functional>

// ─── AppController ────────────────────────────────────────────────────────────
// Singleton facade that generated code uses for application-level operations:
// quit, scene reload, pause, and OS-shell calls (URIs, platform queries).
// The actual implementation lives in main.cpp and is wired up at startup.

class AppController {
public:
    // ── Lifecycle ────────────────────────────────────────────────────────────
    void quit();                            // get_tree().quit()
    void reloadScene(const std::string& name = ""); // change_scene_to_file(...)
    bool isPaused() const { return paused_; }
    void setPaused(bool paused);            // get_tree().paused = paused

    // ── Platform queries ─────────────────────────────────────────────────────
    bool isAndroid() const { return false; } // Wii U is never Android
    bool isMultiplayer() const { return multiplayer_; }
    void setMultiplayer(bool v) { multiplayer_ = v; }

    // ── OS shell ─────────────────────────────────────────────────────────────
    void openURI(const std::string& /*uri*/) {}  // no-op on Wii U

    // ── Time scale ───────────────────────────────────────────────────────────
    float getTimeScale() const { return timeScale_; }
    void  setTimeScale(float s) { timeScale_ = s; }

    // ── Callbacks (set from main.cpp) ─────────────────────────────────────────
    std::function<void()>            onQuit;
    std::function<void(std::string)> onSceneChange;
    std::function<void(bool)>        onPauseChange;

private:
    bool  paused_      = false;
    bool  multiplayer_ = false;
    float timeScale_   = 1.0f;
};

// Global instance – defined in main.cpp
extern AppController* g_app;
