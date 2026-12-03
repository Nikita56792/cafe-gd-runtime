#pragma once
#include "scene/node.h"
#include <string>
#include <string_view>

// Compile-time class name of T (GCC __PRETTY_FUNCTION__ — the toolchain is
// fixed devkitPPC GCC). Pure constexpr std::string_view avoids static-local
// __cxa_guard_acquire/pthread_mutex_unlock and heap allocation on every type.
template <typename T>
constexpr std::string_view gd_class_name() {
    constexpr std::string_view sig = __PRETTY_FUNCTION__;
    constexpr auto p = sig.find("T = ");
    if constexpr (p == std::string_view::npos) {
        return {};
    } else {
        constexpr std::string_view rest = sig.substr(p + 4);
        constexpr auto e = rest.find_first_of("];,");
        return (e == std::string_view::npos) ? rest : rest.substr(0, e);
    }
}

// `node is SomeType` over a Node*: real discrimination. Engine node classes are
// `using X = Node` aliases (gd_class_name resolves them to "Node") — those keep
// the permissive non-null match. Translated-script classes (InteractionBranch,
// PickupIndicator, …) match the scriptClass tag the manager factory stamps on
// constructed objects — plain scene nodes (tag null) correctly DON'T match.
template <typename T>
inline bool godot_is_type(Node* ptr) {
    if (!ptr) return false;
    if (ptr->scriptInstance) ptr = ptr->scriptInstance;
    constexpr std::string_view n = gd_class_name<T>();
    if constexpr (n.empty()) return false;
    if constexpr (n == "Node") return true;
    return ptr->scriptClass && n == std::string_view(ptr->scriptClass);
}


inline bool gd_engine_is_type(Node* node, const std::string& type) {
    if (!node) return false;
    if (node->scriptHost) node = node->scriptHost;
    return node->ui.typeName == type;
}

// A translated get_node assignment to a script-typed field must resolve the
// attached script instance when the renderer keeps a specialized host node.
template<class T> inline T* gd_script_cast(Node* node) {
    if (node && node->scriptInstance) node=node->scriptInstance;
    return godot_is_type<T>(node) ? static_cast<T*>(node) : nullptr;
}
