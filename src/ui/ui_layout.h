#pragma once

#include <algorithm>

#include "../math/math.h"
#include "../scene/node.h"
#include "../core/localization.h"

struct UiWorldRect {
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;
};

// Godot Control anchors are relative to the parent's unscaled layout size.
// Its translated minimum size is resolved by Godot's own text/theme engine.
inline UiWorldRect uiAuthoredRect(const Node* node) {
    if(!node || !node->ui.enabled) return {0,0,1280,720};
    const auto& ui=node->ui;
    if(!ui.authoredLayout) return {ui.left,ui.top,ui.right,ui.bottom};
    if(ui.layoutCacheValid && ui.layoutCacheLocale==localization::locale)
        return {ui.layoutCacheRect.x,ui.layoutCacheRect.y,ui.layoutCacheRect.z,ui.layoutCacheRect.w};
    const Node* parent=node->parent;
    while(parent && !parent->ui.enabled) parent=parent->parent;
    auto p=uiAuthoredRect(parent);
    const float w=p.right-p.left,h=p.bottom-p.top;
    UiWorldRect r{p.left+w*ui.anchors.x+ui.offsets.x,p.top+h*ui.anchors.y+ui.offsets.y,
                  p.left+w*ui.anchors.z+ui.offsets.z,p.top+h*ui.anchors.w+ui.offsets.w};
    auto it=ui.minimumByLocale.find(localization::locale);
    if(it==ui.minimumByLocale.end()) it=ui.minimumByLocale.find("EN");
    if(it!=ui.minimumByLocale.end()) {
        const float dx=std::max(0.f,it->second.x-(r.right-r.left)),dy=std::max(0.f,it->second.y-(r.bottom-r.top));
        r.left-=dx*(ui.growH==0 ? 1.f : ui.growH==2 ? .5f : 0.f); r.right=r.left+std::max(it->second.x,w*(ui.anchors.z-ui.anchors.x)+ui.offsets.z-ui.offsets.x);
        r.top-=dy*(ui.growV==0 ? 1.f : ui.growV==2 ? .5f : 0.f); r.bottom=r.top+std::max(it->second.y,h*(ui.anchors.w-ui.anchors.y)+ui.offsets.w-ui.offsets.y);
    }
    ui.layoutCacheRect={r.left,r.top,r.right,r.bottom};
    ui.layoutCacheLocale=localization::locale; ui.layoutCacheValid=true;
    return r;
}

inline Vec2 uiWorldScale(const Node* node) {
    Vec2 scale = {1.0f, 1.0f};
    for (const Node* cur = node; cur; cur = cur->parent) {
        if (!cur->ui.enabled) {
            continue;
        }
        scale.x *= cur->ui.scale2D.x;
        scale.y *= cur->ui.scale2D.y;
    }
    return scale;
}

inline Vec2 uiWorldOffset(const Node* node) {
    Vec2 offset = {0.0f, 0.0f};
    for (const Node* cur = node; cur; cur = cur->parent) {
        if (!cur->ui.enabled) {
            continue;
        }
        // Authored rectangles already include the initial Control position.
        // Script position is its live displacement (TextShaker, for example),
        // independent of AnimationPlayer's exported offset.
        offset.x += cur->ui.animOffset2D.x + cur->position.x;
        offset.y += cur->ui.animOffset2D.y + cur->position.y;
    }
    return offset;
}

inline Vec2 uiApplyScaleChain(const Node* node, Vec2 point) {
    for (const Node* cur = node; cur; cur = cur->parent) {
        if (!cur->ui.enabled) {
            continue;
        }
        const auto authored=uiAuthoredRect(cur);
        const float pivotX = authored.left + cur->ui.pivot.x;
        const float pivotY = authored.top + cur->ui.pivot.y;
        point.x = pivotX + (point.x - pivotX) * cur->ui.scale2D.x;
        point.y = pivotY + (point.y - pivotY) * cur->ui.scale2D.y;
    }
    return point;
}

inline Vec2 uiWorldPivot(const Node* node) {
    if (!node || !node->ui.enabled) {
        return {0.0f, 0.0f};
    }
    const auto authored=uiAuthoredRect(node);
    Vec2 pivot = uiApplyScaleChain(node, {authored.left + node->ui.pivot.x, authored.top + node->ui.pivot.y});
    const Vec2 offset = uiWorldOffset(node);
    pivot.x += offset.x;
    pivot.y += offset.y;
    return pivot;
}

inline float uiWorldRotation(const Node* node) {
    float rotation = 0.0f;
    for (const Node* cur = node; cur; cur = cur->parent) {
        if (!cur->ui.enabled) {
            continue;
        }
        rotation += cur->ui.rotation;
    }
    return rotation;
}

inline UiWorldRect uiWorldRect(const Node* node) {
    UiWorldRect out;
    if (!node || !node->ui.enabled) {
        return out;
    }

    const auto authored=uiAuthoredRect(node);
    Vec2 p0 = uiApplyScaleChain(node, {authored.left, authored.top});
    Vec2 p1 = uiApplyScaleChain(node, {authored.right, authored.top});
    Vec2 p2 = uiApplyScaleChain(node, {authored.right, authored.bottom});
    Vec2 p3 = uiApplyScaleChain(node, {authored.left, authored.bottom});
    const Vec2 offset = uiWorldOffset(node);
    p0.x += offset.x; p0.y += offset.y;
    p1.x += offset.x; p1.y += offset.y;
    p2.x += offset.x; p2.y += offset.y;
    p3.x += offset.x; p3.y += offset.y;

    out.left = std::min(std::min(p0.x, p1.x), std::min(p2.x, p3.x));
    out.top = std::min(std::min(p0.y, p1.y), std::min(p2.y, p3.y));
    out.right = std::max(std::max(p0.x, p1.x), std::max(p2.x, p3.x));
    out.bottom = std::max(std::max(p0.y, p1.y), std::max(p2.y, p3.y));
    return out;
}
