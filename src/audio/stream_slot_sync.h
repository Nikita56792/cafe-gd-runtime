#pragma once
// ─── Race-Free Single-Word Atomic Audio Stream Slot Ownership Protocol ─────────
// Coordinates Core 0 (main thread: start / requestHalf / stopAndWait) and
// Core 2 (audio worker: tryClaimWork / finishWork) using ONE 32-bit atomic word
// (native lock-free lwarx/stwcx. on 32-bit Wii U PowerPC, portable on host).
//
// Invariants guaranteed across weak memory models (PowerPC):
//  1. Worker atomically claims (generation, half) and transitions Requested ->
//     Working in a single CAS — zero window where stopAndWait() can miss an
//     in-flight worker.
//  2. stopAndWait() transitions Idle/Requested -> Stopped directly, or sets
//     stopPending on Working and waits until the worker transitions
//     Working -> Stopped, guaranteeing exclusive ownership before fclose()/restart.
//  3. finishWork(claimedGen) transitions only its own Working generation to
//     Idle (or Stopped if stopPending was set), never overwriting a newer
//     generation's buffer or pending request.

#include <atomic>
#include <cstdint>

namespace openbr_audio {

class StreamSlotSync {
public:
    enum Phase : uint32_t {
        kStopped   = 0u,
        kIdle      = 1u,
        kRequested = 2u,
        kWorking   = 3u,
    };

    struct ClaimedWork {
        uint32_t generation = 0;
        int      half       = -1;
    };

    static constexpr uint32_t kPhaseMask   = 0x3u;
    static constexpr uint32_t kHalfBit     = 0x4u;
    static constexpr uint32_t kStopBit     = 0x8u;
    static constexpr uint32_t kGenShift    = 4u;
    static constexpr uint32_t kGenMask     = 0x0FFFFFFFu;

    static constexpr uint32_t pack(uint32_t gen, Phase phase, int half, bool stopPending) {
        return ((gen & kGenMask) << kGenShift)
             | (stopPending ? kStopBit : 0u)
             | ((half == 1) ? kHalfBit : 0u)
             | (static_cast<uint32_t>(phase) & kPhaseMask);
    }

    static constexpr Phase unpackPhase(uint32_t s) {
        return static_cast<Phase>(s & kPhaseMask);
    }
    static constexpr int unpackHalf(uint32_t s) {
        return (s & kHalfBit) ? 1 : 0;
    }
    static constexpr bool unpackStopPending(uint32_t s) {
        return (s & kStopBit) != 0u;
    }
    static constexpr uint32_t unpackGen(uint32_t s) {
        return (s >> kGenShift) & kGenMask;
    }

    // Main thread: publish a newly initialized slot (must be called while Stopped).
    // Returns the new non-zero generation id.
    uint32_t publishStart(int initialRequestHalf) {
        const uint32_t cur = state_.load(std::memory_order_acquire);
        uint32_t nextGen = (unpackGen(cur) + 1u) & kGenMask;
        if (nextGen == 0u) nextGen = 1u;
        const Phase nextPhase = (initialRequestHalf >= 0) ? kRequested : kIdle;
        const int half = (initialRequestHalf == 1) ? 1 : 0;
        state_.store(pack(nextGen, nextPhase, half, false), std::memory_order_release);
        return nextGen;
    }

    // Main thread: enqueue a half-buffer refill if slot is active and idle.
    bool requestHalf(int half) {
        if (half != 0 && half != 1) return false;
        uint32_t cur = state_.load(std::memory_order_acquire);
        while (true) {
            if (unpackPhase(cur) != kIdle || unpackStopPending(cur)) {
                return false;
            }
            const uint32_t desired = pack(unpackGen(cur), kRequested, half, false);
            if (state_.compare_exchange_weak(cur, desired,
                                             std::memory_order_acq_rel,
                                             std::memory_order_acquire)) {
                return true;
            }
        }
    }

    // Worker thread: atomically claim a pending request and enter Working state.
    bool tryClaimWork(ClaimedWork& out) {
        uint32_t cur = state_.load(std::memory_order_acquire);
        while (true) {
            if (unpackPhase(cur) != kRequested || unpackStopPending(cur)) {
                return false;
            }
            const uint32_t gen = unpackGen(cur);
            const int half = unpackHalf(cur);
            const uint32_t desired = pack(gen, kWorking, half, false);
            if (state_.compare_exchange_weak(cur, desired,
                                             std::memory_order_acq_rel,
                                             std::memory_order_acquire)) {
                out.generation = gen;
                out.half = half;
                return true;
            }
        }
    }

    // Worker thread: release Working state for the claimed generation.
    void finishWork(uint32_t claimedGen) {
        uint32_t cur = state_.load(std::memory_order_acquire);
        while (true) {
            if (unpackPhase(cur) != kWorking || unpackGen(cur) != claimedGen) {
                return;
            }
            const Phase nextPhase = unpackStopPending(cur) ? kStopped : kIdle;
            const uint32_t desired = pack(claimedGen, nextPhase, 0, false);
            if (state_.compare_exchange_weak(cur, desired,
                                             std::memory_order_acq_rel,
                                             std::memory_order_acquire)) {
                return;
            }
        }
    }

    // Main thread: stop the slot and block via `waitFn()` until any in-flight
    // worker has completely released the slot (state == kStopped).
    template <typename WaitFn>
    void stopAndWait(WaitFn&& waitFn) {
        uint32_t cur = state_.load(std::memory_order_acquire);
        while (true) {
            const Phase ph = unpackPhase(cur);
            if (ph == kStopped) {
                return;
            }
            if (ph == kIdle || ph == kRequested) {
                const uint32_t desired = pack(unpackGen(cur), kStopped, 0, false);
                if (state_.compare_exchange_weak(cur, desired,
                                                 std::memory_order_acq_rel,
                                                 std::memory_order_acquire)) {
                    return;
                }
                continue;
            }
            // ph == kWorking: set stopPending bit if not set, then wait for worker to finish.
            if (!unpackStopPending(cur)) {
                const uint32_t desired = pack(unpackGen(cur), kWorking, unpackHalf(cur), true);
                if (!state_.compare_exchange_weak(cur, desired,
                                                  std::memory_order_acq_rel,
                                                  std::memory_order_acquire)) {
                    continue;
                }
            }
            waitFn();
            cur = state_.load(std::memory_order_acquire);
        }
    }

    bool isActive() const {
        const uint32_t s = state_.load(std::memory_order_acquire);
        return unpackPhase(s) != kStopped && !unpackStopPending(s);
    }

    bool isIdle() const {
        const uint32_t s = state_.load(std::memory_order_acquire);
        return unpackPhase(s) == kIdle && !unpackStopPending(s);
    }

    uint32_t generation() const {
        return unpackGen(state_.load(std::memory_order_acquire));
    }

    Phase phase() const {
        return unpackPhase(state_.load(std::memory_order_acquire));
    }

private:
    std::atomic<uint32_t> state_{0u};
};

} // namespace openbr_audio
