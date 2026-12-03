#pragma once

#include "timer_queue.h"
#include "../content/scene_value.h"

struct ExportedProjectSetting {
    std::string name;
    content::SceneValue value;
};

class ProjectSettings {
    inline static std::unordered_map<std::string, Variant> values_;

public:
    static void configure(const std::vector<ExportedProjectSetting>& properties) {
        if (properties.empty()) return;
        values_.clear();
        values_.reserve(properties.size());
        for (const auto& property : properties) {
            std::visit([&](const auto& value) { values_.insert_or_assign(property.name, Variant(value)); },
                       property.value);
        }
    }

    static Variant get_setting(const std::string& name, const Variant& fallback = {}) {
        const auto property = values_.find(name);
        return property == values_.end() ? fallback : property->second;
    }
};
