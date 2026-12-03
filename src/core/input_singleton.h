#pragma once
#include "texture_resource.h"
#include "../math/math.h"
#include <optional>
#include <string>

bool gd_input_action_pressed(const std::string& action);
bool gd_input_action_just_pressed(const std::string& action);
bool gd_input_action_just_released(const std::string& action);
bool gd_input_key_pressed(int keycode);

struct InputSingleton {
    enum { MOUSE_MODE_VISIBLE = 0, MOUSE_MODE_HIDDEN = 1, MOUSE_MODE_CAPTURED = 2,
           MOUSE_MODE_CONFINED = 3 };
    InputSingleton*       operator->()       { return this; }
    const InputSingleton* operator->() const { return this; }
    bool is_action_pressed(const std::string& a, bool = false) const { return gd_input_action_pressed(a); }
    bool is_action_just_pressed(const std::string& a, bool = false) const { return gd_input_action_just_pressed(a); }
    bool is_action_just_released(const std::string& a) const { return gd_input_action_just_released(a); }
    bool is_key_pressed(int keycode) const { return gd_input_key_pressed(keycode); }
    int mouse_mode = MOUSE_MODE_VISIBLE;
    // Godot retains the cursor Resource independently of the scene that set it.
    // Our texture descriptor contains only the asset path; own that value too.
    std::optional<CompressedTexture2D> custom_cursor;
    Vec2 cursor_hotspot{};
    void set_mouse_mode(int mode) { mouse_mode = mode; }
    void set_custom_mouse_cursor(CompressedTexture2D* image, int = 0, Vec2 hotspot = {}) {
        if(image) custom_cursor = *image;
        else custom_cursor.reset();
        cursor_hotspot = hotspot;
    }
    GdArray<int> get_connected_joypads() const { return {}; }
    Vector2 get_vector(const std::string&, const std::string&,
                       const std::string&, const std::string&) const { return {0, 0}; }
};
inline InputSingleton Input;
