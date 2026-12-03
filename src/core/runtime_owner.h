#pragma once
#include <memory>
#include <utility>

// Callbacks from translated scripts belong to the node that registered them.
// A removed item or replaced scene must never resume against a freed receiver.
namespace runtime_owner {
struct Context {
    std::weak_ptr<int> lifetime;
    bool bound = false;
    bool alive() const { return !bound || !lifetime.expired(); }
};
inline Context current;
struct Guard {
    Context previous;
    explicit Guard(Context next) : previous(current) { current = std::move(next); }
    explicit Guard(const std::shared_ptr<int>& lifetime) : Guard(Context{lifetime, true}) {}
    ~Guard() { current = std::move(previous); }
};
}
