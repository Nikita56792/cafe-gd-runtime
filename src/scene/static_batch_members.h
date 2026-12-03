#pragma once
#include "node.h"
#include <vector>

// A batch is immutable on the GPU. When one member changes, draw that group's
// surviving objects individually, without rebaking the rest of the world.
class StaticBatchMembers {
    struct Member { Node* node; std::weak_ptr<int> lifetime; };
    std::vector<Member> members_;
public:
    void add(Node& node) { members_.push_back({&node,node.lifetime}); }
    void activate() const {
        for (const auto& member:members_) if (!member.lifetime.expired())
            member.node->inStaticRenderBatch=true;
    }
    const char* debugName() const {
        for(const auto& member:members_) if(!member.lifetime.expired()) return member.node->name.c_str();
        return "empty static batch";
    }
    bool unchanged() const {
        for (const auto& member:members_)
            if (member.lifetime.expired() || !member.node->isRuntimeStatic()) return false;
        return true;
    }
    void detach() const {
        for (const auto& member:members_) if (!member.lifetime.expired())
            member.node->inStaticRenderBatch=false;
    }
};
