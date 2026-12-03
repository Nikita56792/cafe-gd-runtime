#pragma once

#include <string>

#include "../gameplay/global_vars.h"
#include "../input/input_manager.h"

// NativeSaveFileManager — сохраняет и загружает PlayerData (key=value) с fallback-путями.
// Формат файла текстовый для переносимости между host/Wii U.
class NativeSaveFileManager {
public:
    void setStoragePath(std::string path) { resolvedPath_ = std::move(path); fixedPath_ = true; }
    bool loadFromDisk(GlobalVars& vars, InputManager* input = nullptr);
    bool saveToDisk(const GlobalVars& vars, const InputManager* input = nullptr);
    bool clearSave();

    const std::string& lastResolvedPath() const { return resolvedPath_; }

private:
    std::string resolvedPath_;
    bool fixedPath_ = false;
};
