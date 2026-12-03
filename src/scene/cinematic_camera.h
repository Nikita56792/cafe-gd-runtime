#pragma once
#include "node.h"

// Paths are the authored scene nodes, including the space in MP's shared camera.
// Cinematics override personal player cameras only while explicitly current.
inline Node* activeCinematicCamera(Node* sceneRoot) {
    if (!sceneRoot) return nullptr;
    for (const char* path : {"global camera", "intro parent/camera_intro", "camera_intro",
                             "outro parent/global_camera", "global_camera"}) {
        if (Node* camera = sceneRoot->getNode(path))
            if (camera->current) return camera;
    }
    return nullptr;
}
