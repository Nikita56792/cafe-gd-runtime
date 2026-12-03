#pragma once
#include <string>
#include <utility>

class CompressedTexture2D {
public:
    std::string sourcePath;
    explicit CompressedTexture2D(std::string path = {}) : sourcePath(std::move(path)) {}
};
