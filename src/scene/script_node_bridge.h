#pragma once
#include "node.h"
#include <cstring>
#include <tuple>
#include <type_traits>

// A script attached to a specialized renderer node shares the node's properties.
// Merge only changed script fields, so an animation's later write is preserved.
inline auto scriptNodeProperties(Node& n) {
    return std::tie(n.position,n.rotation,n.rotation_degrees,n.scale,n.visible,n.emitting,
        n.modulateColor,n.transparency,n.fov,n.light_energy,n.light_color,n.omni_range,
        n.text,n.visible_characters,n.visible_ratio,n.v_offset,n.h_offset,n.mouse_filter,
        n.disabled,n.collision_layer,n.collision_mask,n.material_override,n.texture,
        n.ui.color,n.ui.fontColor,n.ui.selfModulate);
}
class ScriptNodeBridge {
    using References = decltype(scriptNodeProperties(std::declval<Node&>()));
    template<class... T> static std::tuple<std::remove_cvref_t<T>...> copy(const std::tuple<T...>& values) {
        return std::apply([](const auto&... value) { return std::make_tuple(value...); }, values);
    }
    using Values = decltype(copy(std::declval<References>()));
    Node* script_;
    Node* host_;
    Values previous_;
    template<class T> static bool equal(const T& a,const T& b) {
        if constexpr (std::is_same_v<T, std::string>) {
            return (a.empty() && b.empty()) || a == b;
        } else if constexpr (std::is_same_v<T, Vec3>) {
            return a.x == b.x && a.y == b.y && a.z == b.z;
        } else if constexpr (std::is_same_v<T, Vec4>) {
            return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w;
        } else if constexpr (std::is_same_v<T, Quat>) {
            return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w;
        } else if constexpr (std::is_arithmetic_v<T> || std::is_pointer_v<T>) {
            return a == b;
        } else if constexpr (std::is_trivially_copyable_v<T>) {
            return std::memcmp(&a,&b,sizeof(T)) == 0;
        } else {
            return a == b;
        }
    }
    template<size_t... I> void merge(std::index_sequence<I...>, bool& scriptDirty, bool& hostDirty) {
        auto script = scriptNodeProperties(*script_);
        auto host = scriptNodeProperties(*host_);
        const auto field = [&]<size_t Index>() {
            auto& value = std::get<Index>(script);
            auto& prev = std::get<Index>(previous_);
            if (!equal(value, prev)) {
                std::get<Index>(host) = value;
                prev = value;
                hostDirty = true;
            } else {
                auto& hval = std::get<Index>(host);
                if (!equal(hval, prev)) {
                    value = hval;
                    prev = hval;
                    scriptDirty = true;
                }
            }
        };
        (field.template operator()<I>(),...);
    }
public:
    ScriptNodeBridge(Node* script,Node* host):script_(script),host_(host),previous_(copy(scriptNodeProperties(*host))) {
        scriptNodeProperties(*script_) = scriptNodeProperties(*host_);
        script_->environment = host_->environment;
    }
    Node* scriptNode() const { return script_; }
    Node* hostNode() const { return host_; }
    void synchronize() {
        bool scriptDirty = false;
        bool hostDirty = false;
        merge(std::make_index_sequence<std::tuple_size_v<Values>>{}, scriptDirty, hostDirty);
        if (scriptDirty) script_->synchronizeProperties();
        if (hostDirty) host_->synchronizeProperties();
    }
};
