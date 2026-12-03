#pragma once
#include "node.h"

// Both local players animate FP and TP models in the same tree. Godot's
// network-owner visibility arrays alone do not cover these complete branches.
inline void applyPlayerViewVisibility(Node* root, bool ownView) {
    if(!root) return;
    if(Node* first=root->getNode("user first person view")) first->viewVisible=ownView;
    if(Node* third=root->getNode("user third person view")) third->viewVisible=!ownView;
}
