#pragma once

#include <sndcore2/voice.h>
#include "audio_low_pass.h"

// The symbols are present in libwut's sndcore2 import library. These two
// prototypes are absent from the installed voice.h.
struct AXBiquadData {
    uint16_t mode;
    int16_t x1, x2, y1, y2;
    uint16_t b0, b1, b2, a1, a2;
};
static_assert(sizeof(AXBiquadData) == 20);

extern "C" void AXSetVoiceBiquad(AXVoice* voice, AXBiquadData* data);
extern "C" void AXSetVoiceBiquadCoefs(AXVoice* voice, uint16_t b0, uint16_t b1,
                                     uint16_t b2, uint16_t a1, uint16_t a2);

inline void applyVoiceLowPass(AXVoice* voice, const LowPassCoefficients& state, bool resetHistory) {
    const auto& tap = state.taps;
    if (resetHistory) {
        AXBiquadData data{static_cast<uint16_t>(state.enabled ? 2 : 0), 0, 0, 0, 0,
                           static_cast<uint16_t>(tap[0]), static_cast<uint16_t>(tap[1]),
                           static_cast<uint16_t>(tap[2]), static_cast<uint16_t>(tap[3]),
                           static_cast<uint16_t>(tap[4])};
        AXSetVoiceBiquad(voice, &data);
    } else if (state.enabled) {
        AXSetVoiceBiquadCoefs(voice, static_cast<uint16_t>(tap[0]), static_cast<uint16_t>(tap[1]),
                             static_cast<uint16_t>(tap[2]), static_cast<uint16_t>(tap[3]),
                             static_cast<uint16_t>(tap[4]));
    }
}
