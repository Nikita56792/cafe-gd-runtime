#pragma once
#include <string>
#include <functional>
#include <cstdlib>
#include "random_range.h"

// ─── OpenBRGlobal ─────────────────────────────────────────────────────────────
// Maps the Godot autoload singleton "OpenBRGlobal" that the original GDScript
// references everywhere.  All fields are defaults-safe so generated code can
// compile without further wiring.  Connect real subsystems at runtime.
//
// Usage: OpenBRGlobal.field  (global instance, not a pointer)

// Forward declarations for manager pointers.
class RoundManager;
class OptionsManager;
class Menu;
class SceneManager;
struct SceneTree;
// The generated main-scene class (GDScript `main.gd` → class `main`). Holds
// starting_health etc. Referred to here only by pointer (full def in main.h is
// pulled in by the translation units that dereference OpenBRGlobal.main).
class main;

struct OpenBRGlobalData {
    // ── Flags ─────────────────────────────────────────────────────────────────
    bool pointer_controls = false; // Wii U stick/touch mouse mode after the menu
    bool is_multiplayer  = false;
    bool WATCH_ONLY      = false;
    bool is_fullscreen   = true;
    bool music_enabled   = true;

    // ── Manager back-refs (set by each manager's init()) ─────────────────────
    RoundManager*   round_manager   = nullptr;
    OptionsManager* options_manager = nullptr;
    Menu*           menu            = nullptr;
    // Other manager back-refs accessed via OpenBRGlobal (set by each at init()).
    void*           ending_manager  = nullptr;

    // ── "main" scene — holds starting_health (custom-difficulty HP) etc. ──────
    // Set by main._ready() to the scene instance; dereferenced by managers that
    // include main.h (e.g. HealthCounter reads main->starting_health).
    class main* main = nullptr;

    // ── Utilities ─────────────────────────────────────────────────────────────
    bool is_android() const { return false; }   // Wii U is not Android

    // Random int in [lo, hi] inclusive — mirrors GDScript randi_range()
    static int randi(int lo, int hi) {
        return gd_randi_range(lo, hi);
    }

    // Open a URI (no-op on Wii U)
    void uri(const std::string& /*url*/) {}

    // fetch_tree() — returns nullptr on Wii U (await-timer paths use g_timers)
    SceneTree* fetch_tree() { return nullptr; }

    // Autoload methods used by managers (full bodies live in the generated
    // _OpenBR_Global translation; these stubs let callers compile and are routed
    // to the real logic at the wiring phase).
    std::function<void(const std::string&)> actionHandler;
    void action(const std::string& name) { if (actionHandler) actionHandler(name); }
    std::function<void(const std::string&)> interactionHandler;
    void interact_with(const std::string& alias) { if (interactionHandler) interactionHandler(alias); }
    float get_touch_delay() const { return 0.0f; }
    bool  is_mobile_renderer() const; // exported source renderer branch
    bool  is_mobile() const { return false; }
    // Timestamp string for the logger (real clock bound at the wiring phase).
    std::string get_formatted_time() const { return "0000-00-00 00:00:00"; }
};

// Global instance — defined in main.cpp
extern OpenBRGlobalData OpenBRGlobal;
