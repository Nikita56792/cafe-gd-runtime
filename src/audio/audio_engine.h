#pragma once
// ─── audio_engine.h — compatibility shim ─────────────────────────────────────
// The old SDL_mixer-based AudioEngine has been replaced by AXAudioEngine which
// drives the Wii U hardware DSP (sndcore2 / AX) for zero-CPU audio mixing.
//
// Generated translation units (src/generated/*.cpp) declare:
//   extern AudioEngine* g_audio;
// and call the same playSFX / playMusic / stopMusic / setMasterVolume API.
// The type alias below makes those extern declarations resolve to AXAudioEngine*
// without any changes to the generated files.
//
// DO NOT restore the SDL_mixer implementation here — it caused ~3-5 % CPU load
// per active channel on the 1.24 GHz Espresso core.  AX routes all mixing to
// the Latte chip's embedded DSP, leaving Core 0 free for gameplay.
//
// Public API parity:
//   AXAudioEngine provides the exact same member function signatures as the old
//   AudioEngine class (init, shutdown, loadSFX, playSFX, playLoopingSFX,
//   stopChannel, loadMusic, playMusic, stopMusic, setMasterVolume, update) so
//   callers need zero changes.

#include "ax_audio_engine.h"

// Forward the old name to the new implementation.
using AudioEngine = AXAudioEngine;
