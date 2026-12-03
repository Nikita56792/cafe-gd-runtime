#pragma once

#include <memory>
#include <string>

#include "../scene/special_nodes.h"

namespace content {

// Load runtime .mesh format written by tools/wiiu_port/convert_meshes.py.
// Returns true on success and fills outMesh; otherwise returns false and sets errorMessage.
bool loadMeshFromFile(const std::string& path, std::unique_ptr<Mesh>& outMesh, std::string& errorMessage);

} // namespace content

