#pragma once

#include "../core/timer_queue.h"

struct ExportedAudioProperty {
    std::string name, className, hintString;
    int type = 0;
    int hint = 0;
    int usage = 0;
};

namespace audio_server_properties {

inline Variant::Array properties;

inline void configure(const std::vector<ExportedAudioProperty>& definitions) {
    if (definitions.empty()) return;
    properties.clear();
    properties.reserve(definitions.size());
    for (const auto& metadata : definitions) {
        properties.push_back(Variant::Dictionary{
            {"name", metadata.name}, {"class_name", metadata.className}, {"hint_string", metadata.hintString},
            {"type", metadata.type}, {"hint", metadata.hint}, {"usage", metadata.usage},
        });
    }
}

inline Variant::Array get() { return properties; }

} // namespace audio_server_properties
