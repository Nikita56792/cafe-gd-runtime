#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <numbers>
#include <utility>
#include <vector>

struct AudioLowPassEffect {
    float cutoff_hz = 2000.f;
    float resonance = 0.5f;
    bool enabled = true;

    bool operator==(const AudioLowPassEffect&) const = default;
};

struct AudioLowPassDefinition {
    int bus = 0;
    int slot = 0;
    AudioLowPassEffect effect;

    bool operator==(const AudioLowPassDefinition&) const = default;
};

// AX's biquad uses signed Q2.14 taps and additive feedback.
struct LowPassCoefficients {
    bool enabled = false;
    std::array<int16_t, 5> taps{};
    bool operator==(const LowPassCoefficients&) const = default;
};

inline LowPassCoefficients calculateLowPass(const AudioLowPassEffect& filter, double rate) {
    if (!filter.enabled || !std::isfinite(rate) || rate <= 2.1 || !std::isfinite(filter.cutoff_hz) || !std::isfinite(filter.resonance) ||
            filter.cutoff_hz >= rate * 0.5) return {};
    const double cutoff = std::clamp<double>(filter.cutoff_hz, 1.0, rate * 0.495);
    const double angular = 2.0 * std::numbers::pi * cutoff / rate;
    const double cosine = std::cos(angular);
    const double alpha = std::sin(angular) / (2.0 * std::max<double>(0.0001, filter.resonance));
    const double scale = 16384.0 / (1.0 + alpha);
    const int a2 = std::clamp(static_cast<int>(std::lround(-(1.0 - alpha) * scale)), -16383, 16383);
    const int a1 = std::clamp(static_cast<int>(std::lround(2.0 * cosine * scale)),
                              -16383 + a2, std::min(32767, 16383 - a2));
    // Preserve DC gain after rounding and preserve stability close to the minimum cutoff.
    const int feed = 16384 - a1 - a2;
    const int outer = (feed + 2) / 4;
    return {true, {static_cast<int16_t>(outer), static_cast<int16_t>(feed - 2 * outer),
                   static_cast<int16_t>(outer), static_cast<int16_t>(a1), static_cast<int16_t>(a2)}};
}

class AudioLowPassBank {
    struct Slot {
        AudioLowPassEffect effect;
        AudioLowPassEffect measured{0.f, 0.f, false};
        LowPassCoefficients coefficients;
    };
    std::vector<AudioLowPassDefinition> definitions_;
    std::map<std::pair<int, int>, Slot> slots_;

public:
    void configure(const std::vector<AudioLowPassDefinition>& definitions) {
        if (definitions_ == definitions) return;
        definitions_ = definitions;
        slots_.clear();
        for (const auto& def : definitions) slots_[{def.bus, def.slot}].effect = def.effect;
    }

    AudioLowPassEffect* get(int bus, int slot) {
        const auto found = slots_.find({bus, slot});
        return found == slots_.end() ? nullptr : &found->second.effect;
    }

    // The AX voice can host one biquad. The first enabled stage on the bus
    // route has priority. Disabled stages remain accessible to script code.
    LowPassCoefficients coefficients(int bus, double rate) {
        auto item = slots_.lower_bound({bus, 0});
        for (; item != slots_.end() && item->first.first == bus; ++item) {
            auto& slot = item->second;
            if (!slot.effect.enabled) continue;
            if (slot.measured != slot.effect) {
                slot.coefficients = calculateLowPass(slot.effect, rate);
                slot.measured = slot.effect;
            }
            return slot.coefficients;
        }
        return {};
    }
};
