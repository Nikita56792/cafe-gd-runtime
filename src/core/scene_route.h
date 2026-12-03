#pragma once
#include <string>

// Accept original single-player and local offline multiplayer scenes.
// A missing scene must never silently turn into another copy of main.
inline std::string singlePlayerLayout(const std::string& path,
                                      const std::string& current = {}) {
    if (path.empty()) return current;
    for (const char* scene : {"menu", "main", "death", "win", "heaven"}) {
        const std::string name(scene);
        if (path == name + ".layout" || path == "res://scenes/" + name + ".tscn")
            return name + ".layout";
    }
    for (const char* scene : {"mp_lobby", "mp_main"}) {
        const std::string name(scene);
        if (path == name + ".layout" || path == "res://multiplayer/scenes/" + name + ".tscn")
            return name + ".layout";
    }
    return {};
}

inline bool isMultiplayerLayout(const std::string& layoutName) {
    return layoutName == "mp_lobby.layout" || layoutName == "mp_main.layout";
}
