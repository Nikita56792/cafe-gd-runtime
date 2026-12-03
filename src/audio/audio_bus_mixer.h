#pragma once

#include <cmath>
#include <string>
#include <vector>

struct AudioBusDefinition {
    std::string name;
    std::string send;
    float volumeDb = 0;
    bool mute = false;
};

class AudioBusMixer {
    struct Bus {
        std::string name;
        int send;
        float volumeDb;
        bool mute;
    };
    std::vector<Bus> buses_{{"Master", -1, 0.f, false}};

    bool valid(int index) const {
        return index >= 0 && static_cast<std::size_t>(index) < buses_.size();
    }

public:
    bool configure(const std::vector<AudioBusDefinition>& layout) {
        if (layout.empty()) return true;
        if (layout[0].name != "Master" || !layout[0].send.empty()) return false;
        std::vector<Bus> replacement;
        replacement.reserve(layout.size());
        for (const auto& definition : layout) {
            if (definition.name.empty() || !std::isfinite(definition.volumeDb)) return false;
            int send = -1;
            for (std::size_t i = 0; i < replacement.size(); ++i) {
                if (replacement[i].name == definition.name) return false;
                if (replacement[i].name == definition.send) send = static_cast<int>(i);
            }
            if (!replacement.empty() && send < 0) return false;
            replacement.push_back({definition.name, send, definition.volumeDb, definition.mute});
        }
        // Loads of another scene in the same project preserve bus adjustments.
        if (replacement.size() == buses_.size()) {
            bool same = true;
            for (std::size_t i = 0; i < buses_.size(); ++i)
                same &= replacement[i].name == buses_[i].name && replacement[i].send == buses_[i].send;
            if (same && configured_) return true;
        }
        buses_ = std::move(replacement);
        configured_ = true;
        return true;
    }

    int parent(int bus) const { return valid(bus) ? buses_[bus].send : 0; }
    int count() const { return static_cast<int>(buses_.size()); }
    int index(const std::string& name) const {
        for (std::size_t i = 0; i < buses_.size(); ++i)
            if (buses_[i].name == name) return static_cast<int>(i);
        return -1;
    }
    float volumeDb(int bus) const { return valid(bus) ? buses_[bus].volumeDb : 0.f; }
    bool muted(int bus) const { return valid(bus) && buses_[bus].mute; }

    bool setVolumeDb(int bus, float db) {
        if (!valid(bus) || std::isnan(db) || buses_[bus].volumeDb == db) return false;
        buses_[bus].volumeDb = db;
        return true;
    }
    bool setMute(int bus, bool mute) {
        if (!valid(bus) || buses_[bus].mute == mute) return false;
        buses_[bus].mute = mute;
        return true;
    }

    float gain(int bus) const {
        float totalDb = 0.f;
        if (!valid(bus)) bus = 0;
        for (; bus >= 0; bus = buses_[bus].send) {
            if (buses_[bus].mute) return 0.f;
            totalDb += buses_[bus].volumeDb;
        }
        return std::pow(10.f, totalDb / 20.f);
    }

private:
    bool configured_ = false;
};
