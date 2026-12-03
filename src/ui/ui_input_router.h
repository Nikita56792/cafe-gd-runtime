#pragma once
#include <limits>
#include <cmath>
#include "ui_layout.h"
#include "../core/open_br_global.h"

// Godot Control signals for the original scene buttons. Uses the same transformed
// rectangles as rendering, so animated/hidden buttons cannot keep a stale hitbox.
class UiInputRouter {
    Node* hover_ = nullptr;
    std::weak_ptr<int> hoverLife_;
    Node* pressed_ = nullptr;
    std::weak_ptr<int> pressLife_;
    bool wasDown_ = false;
    static bool visible(Node* node) {
        for (; node; node = node->parent) if (!node->visible) return false;
        return true;
    }
    static void collect(Node* node, std::vector<Node*>& buttons, bool pruneByUiFlag) {
        if (!node || !node->visible) return;
        if (pruneByUiFlag && !node->hasUiSubtree) return;
        if (node->ui.enabled && node->ui.typeName == "Button") buttons.push_back(node);
        for (auto& child : node->children) collect(child.get(), buttons, pruneByUiFlag);
    }
public:
    void reset() { hover_ = pressed_ = nullptr; hoverLife_.reset(); pressLife_.reset(); wasDown_ = false; }
    void pointer(Node* root, Vec2 position, bool down) {
        std::vector<Node*> buttons;
        collect(root, buttons, root && root->hasUiSubtree);
        std::stable_sort(buttons.begin(), buttons.end(), [](Node* a, Node* b) { return a->ui.zIndex < b->ui.zIndex; });
        Node* hit = nullptr;
        for (Node* button : buttons) {
            if (button->mouse_filter == 2 || button->disabled) continue;
            const auto rect = uiWorldRect(button);
            if (position.x >= rect.left && position.x <= rect.right && position.y >= rect.top && position.y <= rect.bottom &&
                    rect.right > rect.left && rect.bottom > rect.top) hit = button;
        }
        if (hoverLife_.expired()) hover_ = nullptr;
        if (hit != hover_) {
            if (hover_) hover_->emit_signal("mouse_exited");
            hover_ = hit; hoverLife_ = hit ? hit->lifetime : std::weak_ptr<int>{};
            if (hover_) hover_->emit_signal("mouse_entered");
        }
        if (down && !wasDown_) {
            pressed_ = hit; pressLife_ = hit ? hit->lifetime : std::weak_ptr<int>{};
            if (pressed_) { if (!OpenBRGlobal.pointer_controls) pressed_->grab_focus(); pressed_->emit_signal("button_down"); }
        }
        if (!down && wasDown_ && !pressLife_.expired()) {
            pressed_->emit_signal("button_up");
            if (pressed_ == hit && visible(pressed_)) pressed_->emit_signal("pressed");
            pressed_ = nullptr; pressLife_.reset();
        }
        wasDown_ = down;
    }
    void action(Node* root, const std::string& action) {
        std::vector<Node*> buttons;
        collect(root, buttons, root && root->hasUiSubtree);
        if (buttons.empty()) return;
        Node* focused = focus_runtime::get();
        if (action == "ui_accept") {
            if (focused && visible(focused)) focused->emit_signal("pressed");
            return;
        }
        Vec2 direction;
        if (action == "ui_left") direction = {-1, 0};
        else if (action == "ui_right") direction = {1, 0};
        else if (action == "ui_up") direction = {0, -1};
        else if (action == "ui_down") direction = {0, 1};
        else return;
        if (!focused || std::find(buttons.begin(), buttons.end(), focused) == buttons.end()) { buttons.front()->grab_focus(); return; }
        const auto from = uiWorldRect(focused);
        const Vec2 origin{(from.left + from.right) * .5f, (from.top + from.bottom) * .5f};
        Node* best = nullptr;
        float score = std::numeric_limits<float>::max();
        for (Node* button : buttons) {
            if (button == focused) continue;
            const auto rect = uiWorldRect(button);
            const Vec2 delta{(rect.left + rect.right) * .5f - origin.x, (rect.top + rect.bottom) * .5f - origin.y};
            const float forward = delta.x * direction.x + delta.y * direction.y;
            if (forward <= 0) continue;
            const float lateral = std::abs(delta.x * direction.y - delta.y * direction.x);
            const float candidate = forward + lateral * 4;
            if (candidate < score) { score = candidate; best = button; }
        }
        if (best) best->grab_focus();
    }
};
