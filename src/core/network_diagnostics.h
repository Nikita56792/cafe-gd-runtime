#pragma once
// Optional bounded real-time diagnostics + non-blocking UDP control channel
// + hardware exception interceptor (DSI/ISI/Alignment/Program) + Core 0 hang watchdog.
// The game thread never waits for a network peer; all socket I/O runs on CPU0.
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>

#ifdef __WIIU__
#include <arpa/inet.h>
#include <coreinit/context.h>
#include <coreinit/exception.h>
#include <coreinit/launch.h>
#include <coreinit/mutex.h>
#include <coreinit/performancemonitor.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <gx2/event.h>
#include <malloc.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sysapp/launch.h>
#include <unistd.h>
#include <whb/log.h>
#endif

namespace network_diagnostics {

enum Stage : uint32_t {
    Boot,
    Update,
    WaitGPU,
    TV3D,
    TVPost,
    TVUI,
    DRC3D,
    DRCPostUI,
    Present,
    Shutdown
};

inline const char* stageName(uint32_t n) {
    static const char* names[] = {
        "boot", "update", "wait_gpu", "tv_3d", "tv_post",
        "tv_ui", "drc_3d", "drc_post_ui", "present", "shutdown"
    };
    return n < std::size(names) ? names[n] : "unknown";
}

inline uint32_t clampElapsedMs(uint32_t nowMs, uint32_t sinceMs) {
    const int32_t delta = static_cast<int32_t>(nowMs - sinceMs);
    return delta > 0 ? static_cast<uint32_t>(delta) : 0u;
}

struct Packet {
    uint16_t size = 0;
    char text[1024]{};
};

// Host-testable bounded FIFO ring buffer for log packets.
template <std::size_t Capacity = 128>
struct PacketQueue {
    std::array<Packet, Capacity> packets{};
    std::size_t read = 0;
    std::size_t count = 0;
    uint32_t dropped = 0;

    void reset() {
        read = 0;
        count = 0;
        dropped = 0;
    }

    uint32_t pushMessage(const char* message) {
        if (!message) return 0;
        std::size_t remaining = std::strlen(message);
        uint32_t pushed = 0;
        while (remaining > 0) {
            const std::size_t length = std::min(remaining, sizeof(Packet::text) - 1);
            if (count == Capacity) {
                ++dropped;
                break;
            }
            auto& p = packets[(read + count) % Capacity];
            std::memcpy(p.text, message, length);
            p.text[length] = '\0';
            p.size = static_cast<uint16_t>(length);
            ++count;
            ++pushed;
            remaining -= length;
            message += length;
        }
        return pushed;
    }

    bool pop(Packet& out) {
        if (count == 0) return false;
        out = packets[read];
        read = (read + 1) % Capacity;
        --count;
        return true;
    }
};

inline int formatPacket(char* out, std::size_t outSize,
                        uint32_t session, uint32_t sequence, uint32_t clockMs,
                        const char* type, const char* bytes, std::size_t size) {
    if (!out || outSize == 0 || !type) return -1;
    const int header = std::snprintf(out, outSize, "OBR1 %08x %u %u %s ",
                                     session, sequence, clockMs, type);
    if (header <= 0 || static_cast<std::size_t>(header) >= outSize) return -1;
    if (size > outSize - static_cast<std::size_t>(header)) return -1;
    if (size > 0 && bytes) std::memcpy(out + header, bytes, size);
    return header + static_cast<int>(size);
}

struct ControlCommandState {
    // -1 = use config file default, 0 = force off, 1 = force on
    std::atomic<int> gpuProfileOverride{-1};
    std::atomic<int> gpuTraceOverride{-1};
    // 0 = off, 1 = L1D/branch profile, 2 = L2 data miss/castout profile
    std::atomic<int> pmcMode{0};
    // Core 0 hang watchdog timeout in ms (0 = disabled; default 15000 ms during gameplay)
    std::atomic<uint32_t> watchdogMs{15000};
    std::atomic<bool> profileOnceRequested{false};
    std::atomic<bool> memDumpRequested{false};
    std::atomic<bool> stackSampleRequested{false};
    std::atomic<bool> exitRequested{false};
    std::atomic<bool> killToMenuRequested{false};
    std::atomic<bool> rebootRequested{false};
};

// Parse a single ASCII control command into ControlCommandState.
// Returns a short static status reply string.
inline const char* applyControlCommand(const char* raw, ControlCommandState& ctl) {
    if (!raw) return "err=empty";
    char cmd[32]{};
    char arg[32]{};
    const int n = std::sscanf(raw, "%31s %31s", cmd, arg);
    if (n < 1) return "err=empty";
    if (std::strcmp(cmd, "PING") == 0) {
        return "ok=pong";
    }
    if (std::strcmp(cmd, "PROFILE") == 0 && n >= 2) {
        if (std::strcmp(arg, "1") == 0) { ctl.gpuProfileOverride.store(1, std::memory_order_relaxed); return "ok=profile_on"; }
        if (std::strcmp(arg, "0") == 0) { ctl.gpuProfileOverride.store(0, std::memory_order_relaxed); return "ok=profile_off"; }
        if (std::strcmp(arg, "ONCE") == 0) { ctl.profileOnceRequested.store(true, std::memory_order_relaxed); return "ok=profile_once"; }
        return "err=bad_profile_arg";
    }
    if (std::strcmp(cmd, "TRACE") == 0 && n >= 2) {
        if (std::strcmp(arg, "1") == 0) { ctl.gpuTraceOverride.store(1, std::memory_order_relaxed); return "ok=trace_on"; }
        if (std::strcmp(arg, "0") == 0) { ctl.gpuTraceOverride.store(0, std::memory_order_relaxed); return "ok=trace_off"; }
        return "err=bad_trace_arg";
    }
    if (std::strcmp(cmd, "PMC") == 0 && n >= 2) {
        if (std::strcmp(arg, "0") == 0) { ctl.pmcMode.store(0, std::memory_order_relaxed); return "ok=pmc_off"; }
        if (std::strcmp(arg, "1") == 0) { ctl.pmcMode.store(1, std::memory_order_relaxed); return "ok=pmc_l1"; }
        if (std::strcmp(arg, "2") == 0) { ctl.pmcMode.store(2, std::memory_order_relaxed); return "ok=pmc_l2"; }
        return "err=bad_pmc_arg";
    }
    if (std::strcmp(cmd, "WATCHDOG") == 0 && n >= 2) {
        char* end = nullptr;
        const unsigned long ms = std::strtoul(arg, &end, 10);
        if (!end || *end != '\0' || (ms != 0 && ms < 2000)) return "err=bad_watchdog_ms";
        ctl.watchdogMs.store(static_cast<uint32_t>(ms), std::memory_order_relaxed);
        return ms == 0 ? "ok=watchdog_off" : "ok=watchdog_set";
    }
    if (std::strcmp(cmd, "STACK") == 0) {
        ctl.stackSampleRequested.store(true, std::memory_order_relaxed);
        return "ok=stack_queued";
    }
    if (std::strcmp(cmd, "MEM") == 0) {
        ctl.memDumpRequested.store(true, std::memory_order_relaxed);
        return "ok=mem_queued";
    }
    if (std::strcmp(cmd, "EXIT") == 0) {
        ctl.exitRequested.store(true, std::memory_order_relaxed);
        return "ok=exit_queued";
    }
    if (std::strcmp(cmd, "KILL") == 0) {
        ctl.killToMenuRequested.store(true, std::memory_order_relaxed);
        return "ok=kill_to_menu";
    }
    if (std::strcmp(cmd, "REBOOT") == 0) {
        ctl.rebootRequested.store(true, std::memory_order_relaxed);
        return "ok=rebooting";
    }
    return "err=unknown_cmd";
}

#ifdef __WIIU__

inline uint32_t milliseconds() {
    return static_cast<uint32_t>(OSTicksToMilliseconds(OSGetTime()));
}

struct PmcSnapshot {
    int mode = 0;
    uint32_t cycles = 0;
    uint32_t instructions = 0;
    uint32_t pmc3 = 0;
    uint32_t pmc4 = 0;
    bool valid = false;
};

struct CrashReport {
    char kind[16]{};
    uint32_t core = 0;
    uint32_t srr0 = 0;
    uint32_t lr = 0;
    uint32_t dar = 0;
    uint32_t dsisr = 0;
    uint32_t sp = 0;
    uint32_t btCount = 0;
    uint32_t bt[8]{};
};

struct State {
    OSMutex mutex{};
    OSThread thread{};
    OSThread* mainThread = nullptr;
    void* stack = nullptr;
    PacketQueue<128> queue{};
    std::atomic<uint32_t> dropped{0};
    std::atomic<uint32_t> frame{0};
    std::atomic<uint32_t> stage{Boot};
    std::atomic<uint32_t> changedAt{0};
    std::atomic<const char*> detail{"init"};
    std::atomic<bool> gx2Active{false};
    // 32-bit lock-free atomics (32-bit PPC750 has no lock-free 64-bit atomics).
    std::atomic<uint32_t> gpuPending{0};
    std::atomic<uint32_t> swapCount{0};
    std::atomic<uint32_t> flipCount{0};
    std::atomic<bool> stop{false};
    std::atomic<bool> crashInProgress{false};
    std::atomic<bool> crashPending{false};
    std::atomic<bool> watchdogTriggered{false};
    CrashReport crash{};
    ControlCommandState control{};
    int socket = -1;
    int controlSocket = -1;
    sockaddr_in destination{};
    uint16_t logPort = 4405;
    uint16_t controlPort = 4406;
    bool started = false;
    bool exceptionsHooked = false;
    uint32_t session = 0;
    uint32_t sequence = 0;
    // Main-thread (Core 1) PMC tracking
    int activePmcMode = 0;
    uint32_t prevPmc1 = 0;
    uint32_t prevPmc2 = 0;
    uint32_t prevPmc3 = 0;
    uint32_t prevPmc4 = 0;
};

inline State& state() {
    static State value;
    return value;
}

alignas(16) inline uint8_t g_crashRecoveryStack[16 * 1024];

inline uint32_t walkPpcStack(uint32_t sp, uint32_t* out, uint32_t maxFrames) {
    uint32_t count = 0;
    uint32_t cur = sp;
    // Cafe OS user stacks live inside [0x0e000000, 0x50000000) (main thread ~0x0e28xxxx, worker stacks in MEM2).
    for (uint32_t i = 0; i < maxFrames; ++i) {
        if (cur < 0x0e000000u || cur >= 0x4FFFFFF0u || (cur & 3u) != 0u) break;
        const uint32_t* frame = reinterpret_cast<const uint32_t*>(cur);
        const uint32_t next = frame[0];
        const uint32_t savedLr = frame[1];
        if (savedLr != 0u) out[count++] = savedLr;
        if (next <= cur || next - cur > 0x01000000u) break;
        cur = next;
    }
    return count;
}

inline int formatBacktrace(char* out, std::size_t outSize, const uint32_t* bt, uint32_t count) {
    if (!out || outSize == 0) return 0;
    std::size_t pos = 0;
    out[0] = '\0';
    for (uint32_t i = 0; i < count && pos + 12 < outSize; ++i) {
        const int w = std::snprintf(out + pos, outSize - pos, "%s0x%08x", i ? "," : "", bt[i]);
        if (w <= 0) break;
        pos += static_cast<std::size_t>(w);
    }
    return static_cast<int>(pos);
}

inline void crashRecoveryLanding() {
    // Allow Core 0 UDP thread ~350 ms to blast redundant [CRASH] packets to Mac.
    OSSleepTicks(OSMillisecondsToTicks(350));
    SYSLaunchMenu();
    for (;;) {
        OSSleepTicks(OSMillisecondsToTicks(50));
    }
}

inline BOOL handleHardwareException(const char* kind, OSContext* ctx) {
    auto& s = state();
    if (!ctx || s.crashInProgress.exchange(true, std::memory_order_acq_rel)) {
        return FALSE;
    }
    std::strncpy(s.crash.kind, kind ? kind : "EXC", sizeof(s.crash.kind) - 1);
    s.crash.kind[sizeof(s.crash.kind) - 1] = '\0';
    s.crash.core = ctx->upir;
    s.crash.srr0 = ctx->srr0;
    s.crash.lr = ctx->lr;
    s.crash.dar = ctx->dar;
    s.crash.dsisr = ctx->dsisr;
    s.crash.sp = ctx->gpr[1];
    s.crash.btCount = walkPpcStack(ctx->gpr[1], s.crash.bt, 8);
    s.crashPending.store(true, std::memory_order_release);

    // Redirect the faulting thread to a clean recovery landing so Wii U returns to
    // the Aroma Wii U Menu (keeping Wiiload + FTPiiU alive) instead of hard-freezing.
    const uintptr_t top = reinterpret_cast<uintptr_t>(g_crashRecoveryStack + sizeof(g_crashRecoveryStack) - 64) & ~uintptr_t(15);
    ctx->gpr[1] = static_cast<uint32_t>(top);
    ctx->srr0 = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&crashRecoveryLanding));
    return TRUE;
}

inline BOOL onExceptionDSI(OSContext* ctx) { return handleHardwareException("DSI", ctx); }
inline BOOL onExceptionISI(OSContext* ctx) { return handleHardwareException("ISI", ctx); }
inline BOOL onExceptionAlign(OSContext* ctx) { return handleHardwareException("ALIGN", ctx); }
inline BOOL onExceptionProg(OSContext* ctx) { return handleHardwareException("PROG", ctx); }

inline void setDetail(const char* tag) {
    auto& s = state();
    if (!s.started) return;
    s.detail.store(tag ? tag : "none", std::memory_order_relaxed);
}

inline void setGx2Active(bool active) {
    state().gx2Active.store(active, std::memory_order_release);
}

inline void recordGpuStatus() {
    auto& s = state();
    if (!s.started || !s.gx2Active.load(std::memory_order_acquire)) return;
    const uint64_t sub = static_cast<uint64_t>(GX2GetLastSubmittedTimeStamp());
    const uint64_t ret = static_cast<uint64_t>(GX2GetRetiredTimeStamp());
    const uint32_t pending = sub > ret ? static_cast<uint32_t>(std::min<uint64_t>(sub - ret, 0xFFFFFFFFULL)) : 0u;
    uint32_t swaps = 0, flips = 0;
    OSTime lastFlip = 0, lastVsync = 0;
    GX2GetSwapStatus(&swaps, &flips, &lastFlip, &lastVsync);
    s.gpuPending.store(pending, std::memory_order_relaxed);
    s.swapCount.store(swaps, std::memory_order_relaxed);
    s.flipCount.store(flips, std::memory_order_relaxed);
}

inline void checkpoint(Stage stage, uint32_t frame, const char* detail = nullptr) {
    auto& s = state();
    if (!s.started) return;
    s.frame.store(frame, std::memory_order_relaxed);
    s.stage.store(stage, std::memory_order_relaxed);
    if (detail) s.detail.store(detail, std::memory_order_relaxed);
    s.changedAt.store(milliseconds(), std::memory_order_relaxed);
}

// Called from Core 1 (main thread) only. Samples Espresso hardware PMCs
// when PMC mode 1 (L1D + branch) or mode 2 (L2 miss + castouts) is enabled.
inline PmcSnapshot sampleCore1Pmc() {
    auto& s = state();
    PmcSnapshot out{};
    const int desired = s.control.pmcMode.load(std::memory_order_relaxed);
    if (desired != s.activePmcMode) {
        s.activePmcMode = desired;
        if (desired == 1) {
            OSSetPerformanceMonitor(
                OS_PM_ARG_MMCR0 | OS_PM_ARG_MMCR1 | OS_PM_ARG_PMC1 | OS_PM_ARG_PMC2 | OS_PM_ARG_PMC3 | OS_PM_ARG_PMC4,
                OS_PM_MMCR0_PMC1_CPU_CYCLES | OS_PM_MMCR0_PMC2_INSTRUCTIONS_COMPLETED,
                OS_PM_MMCR1_PMC3_L1_DCACHE_MISSES | OS_PM_MMCR1_PMC4_BRANCHES_MISPREDICTED,
                0, 0, 0, 0);
            s.prevPmc1 = OSGetUPMC1();
            s.prevPmc2 = OSGetUPMC2();
            s.prevPmc3 = OSGetUPMC3();
            s.prevPmc4 = OSGetUPMC4();
        } else if (desired == 2) {
            OSSetPerformanceMonitor(
                OS_PM_ARG_MMCR0 | OS_PM_ARG_MMCR1 | OS_PM_ARG_PMC1 | OS_PM_ARG_PMC2 | OS_PM_ARG_PMC3 | OS_PM_ARG_PMC4,
                OS_PM_MMCR0_PMC1_CPU_CYCLES | OS_PM_MMCR0_PMC2_INSTRUCTIONS_COMPLETED,
                OS_PM_MMCR1_PMC3_L2_DATA_MISSES | OS_PM_MMCR1_PMC4_L2_CASTOUTS,
                0, 0, 0, 0);
            s.prevPmc1 = OSGetUPMC1();
            s.prevPmc2 = OSGetUPMC2();
            s.prevPmc3 = OSGetUPMC3();
            s.prevPmc4 = OSGetUPMC4();
        } else {
            OSSetPerformanceMonitor(OS_PM_ARG_MMCR0 | OS_PM_ARG_MMCR1, 0, 0, 0, 0, 0, 0);
        }
        return out;
    }
    if (desired == 0) return out;
    const uint32_t c1 = OSGetUPMC1();
    const uint32_t c2 = OSGetUPMC2();
    const uint32_t c3 = OSGetUPMC3();
    const uint32_t c4 = OSGetUPMC4();
    out.mode = desired;
    out.cycles = c1 - s.prevPmc1;
    out.instructions = c2 - s.prevPmc2;
    out.pmc3 = c3 - s.prevPmc3;
    out.pmc4 = c4 - s.prevPmc4;
    s.prevPmc1 = c1;
    s.prevPmc2 = c2;
    s.prevPmc3 = c3;
    s.prevPmc4 = c4;
    out.valid = true;
    return out;
}

inline void enqueue(const char* message) {
    auto& s = state();
    if (!message || !s.started) return;
    OSLockMutex(&s.mutex);
    const uint32_t prevDrop = s.queue.dropped;
    s.queue.pushMessage(message);
    if (s.queue.dropped != prevDrop) {
        s.dropped.fetch_add(s.queue.dropped - prevDrop, std::memory_order_relaxed);
    }
    OSUnlockMutex(&s.mutex);
}

inline void sendPacketTo(const char* type, const char* bytes, std::size_t size,
                         const sockaddr_in* target = nullptr, bool advanceSeq = true) {
    auto& s = state();
    char output[1200];
    const uint32_t seq = advanceSeq ? ++s.sequence : s.sequence;
    const int total = formatPacket(output, sizeof(output), s.session, seq,
                                   milliseconds(), type, bytes, size);
    if (total <= 0) {
        s.dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const sockaddr_in& dst = target ? *target : s.destination;
    if (sendto(s.socket, output, static_cast<size_t>(total), 0,
               reinterpret_cast<const sockaddr*>(&dst), sizeof(dst)) < 0) {
        s.dropped.fetch_add(1, std::memory_order_relaxed);
    }
}

inline void emitMainThreadStack(const char* prefix, bool resumeAfter) {
    auto& s = state();
    if (!s.mainThread) return;
    OSSuspendThread(s.mainThread);
    const uint32_t srr0 = s.mainThread->context.srr0;
    const uint32_t lr = s.mainThread->context.lr;
    const uint32_t sp = s.mainThread->context.gpr[1];
    uint32_t bt[8]{};
    const uint32_t btCount = walkPpcStack(sp, bt, 8);
    if (resumeAfter) OSResumeThread(s.mainThread);

    char btBuf[128]{};
    formatBacktrace(btBuf, sizeof(btBuf), bt, btCount);
    uint32_t pending = s.gpuPending.load(std::memory_order_relaxed);
    if (s.gx2Active.load(std::memory_order_acquire)) {
        const uint64_t sub = static_cast<uint64_t>(GX2GetLastSubmittedTimeStamp());
        const uint64_t ret = static_cast<uint64_t>(GX2GetRetiredTimeStamp());
        pending = sub > ret ? static_cast<uint32_t>(std::min<uint64_t>(sub - ret, 0xFFFFFFFFULL)) : 0u;
    }
    const char* det = s.detail.load(std::memory_order_relaxed);
    char msg[384];
    const int len = std::snprintf(
        msg, sizeof(msg),
        "%s frame=%u stage=%s detail=%s gpu_pending=%u srr0=0x%08x lr=0x%08x sp=0x%08x bt=%s",
        prefix,
        s.frame.load(std::memory_order_relaxed),
        stageName(s.stage.load(std::memory_order_relaxed)),
        det ? det : "none",
        pending, srr0, lr, sp, btBuf);
    if (len > 0) {
        const int repeats = resumeAfter ? 1 : 4;
        for (int i = 0; i < repeats; ++i) {
            sendPacketTo("log", msg, static_cast<std::size_t>(len));
            if (!resumeAfter) OSSleepTicks(OSMillisecondsToTicks(25));
        }
    }
}

inline void pollControlCommands() {
    auto& s = state();
    if (s.controlSocket < 0) return;
    for (int i = 0; i < 4; ++i) {
        char buf[128]{};
        sockaddr_in sender{};
        socklen_t senderLen = sizeof(sender);
        const ssize_t got = recvfrom(s.controlSocket, buf, sizeof(buf) - 1, 0,
                                     reinterpret_cast<sockaddr*>(&sender), &senderLen);
        if (got <= 0) break;
        buf[got] = '\0';
        const char* reply = applyControlCommand(buf, s.control);
        char msg[192];
        const int len = std::snprintf(msg, sizeof(msg), "%s frame=%u stage=%s",
                                      reply,
                                      s.frame.load(std::memory_order_relaxed),
                                      stageName(s.stage.load(std::memory_order_relaxed)));
        if (len > 0) {
            sendPacketTo("cmd_ack", msg, static_cast<std::size_t>(len));
            if (sender.sin_port != 0) {
                sendPacketTo("cmd_ack", msg, static_cast<std::size_t>(len), &sender, false);
            }
        }
    }
}

inline int32_t worker(int32_t, const char**) {
    auto& s = state();
    uint32_t lastHeartbeat = 0;
    for (;;) {
        // 1. Immediate crash burst if a hardware exception fired on any core.
        if (s.crashPending.exchange(false, std::memory_order_acq_rel)) {
            char btBuf[128]{};
            formatBacktrace(btBuf, sizeof(btBuf), s.crash.bt, s.crash.btCount);
            char msg[384];
            const int len = std::snprintf(
                msg, sizeof(msg),
                "[CRASH] type=%s core=%u frame=%u stage=%s srr0=0x%08x lr=0x%08x dar=0x%08x dsisr=0x%08x sp=0x%08x bt=%s",
                s.crash.kind, s.crash.core,
                s.frame.load(std::memory_order_relaxed),
                stageName(s.stage.load(std::memory_order_relaxed)),
                s.crash.srr0, s.crash.lr, s.crash.dar, s.crash.dsisr, s.crash.sp, btBuf);
            if (len > 0) {
                for (int i = 0; i < 4; ++i) {
                    sendPacketTo("log", msg, static_cast<std::size_t>(len));
                    OSSleepTicks(OSMillisecondsToTicks(25));
                }
            }
        }

        // 2. Poll incoming live UDP commands (works even when Core 1 is hung!).
        pollControlCommands();

        if (s.control.stackSampleRequested.exchange(false, std::memory_order_relaxed)) {
            emitMainThreadStack("[STACK]", true);
        }
        if (s.control.killToMenuRequested.exchange(false, std::memory_order_relaxed)) {
            emitMainThreadStack("[KILL]", false);
            OSSleepTicks(OSMillisecondsToTicks(150));
            SYSLaunchMenu();
        }
        if (s.control.rebootRequested.exchange(false, std::memory_order_relaxed)) {
            emitMainThreadStack("[REBOOT]", false);
            OSSleepTicks(OSMillisecondsToTicks(150));
            OSLaunchTitlel(OS_TITLE_ID_REBOOT, 0);
        }

        // 3. Drain bounded log queue.
        Packet packet;
        bool have = false;
        OSLockMutex(&s.mutex);
        have = s.queue.pop(packet);
        OSUnlockMutex(&s.mutex);

        if (!have && s.stop.load(std::memory_order_relaxed)) break;
        if (have) sendPacketTo("log", packet.text, packet.size);

        // 4. Periodic 500 ms heartbeat + Core 0 hang watchdog.
        const uint32_t now = milliseconds();
        if (uint32_t(now - lastHeartbeat) >= 500) {
            const uint32_t st = s.stage.load(std::memory_order_relaxed);
            const uint32_t stalled = clampElapsedMs(now, s.changedAt.load(std::memory_order_relaxed));
            uint32_t pending = s.gpuPending.load(std::memory_order_relaxed);
            const uint32_t swaps = s.swapCount.load(std::memory_order_relaxed);
            const uint32_t flips = s.flipCount.load(std::memory_order_relaxed);
            if (stalled >= 500 && s.gx2Active.load(std::memory_order_acquire)) {
                const uint64_t sub = static_cast<uint64_t>(GX2GetLastSubmittedTimeStamp());
                const uint64_t ret = static_cast<uint64_t>(GX2GetRetiredTimeStamp());
                pending = sub > ret ? static_cast<uint32_t>(std::min<uint64_t>(sub - ret, 0xFFFFFFFFULL)) : 0u;
            }
            const char* det = s.detail.load(std::memory_order_relaxed);
            char text[256];
            const int size = std::snprintf(
                text, sizeof(text),
                "frame=%u stage=%s detail=%s stalled_ms=%u gpu_pending=%u swaps=%u flips=%u dropped=%u",
                s.frame.load(std::memory_order_relaxed),
                stageName(st),
                det ? det : "none",
                stalled, pending, swaps, flips,
                s.dropped.load(std::memory_order_relaxed));
            if (size > 0) sendPacketTo("heartbeat", text, static_cast<std::size_t>(size));
            lastHeartbeat = now;

            // Core 0 Hang Watchdog: fires only during active gameplay (never during Boot/Shutdown/scene_load).
            const uint32_t wdMs = s.control.watchdogMs.load(std::memory_order_relaxed);
            if (wdMs > 0 && st != Boot && st != Shutdown && stalled >= wdMs &&
                !s.watchdogTriggered.exchange(true, std::memory_order_acq_rel)) {
                emitMainThreadStack("[WATCHDOG]", false);
                OSSleepTicks(OSMillisecondsToTicks(200));
                SYSLaunchMenu();
            }
        }
        if (!have) OSSleepTicks(OSMillisecondsToTicks(10));
    }
    return 0;
}

inline bool start() {
    auto& s = state();
    if (s.started) return true;
    auto* config = std::fopen("/vol/external01/openbr_network.cfg", "r");
    if (!config) return false;
    char host[64]{};
    unsigned port = 4405;
    char extra[32]{};
    const int fields = std::fscanf(config, "%63s %u %31s", host, &port, extra);
    std::fclose(config);
    if (fields < 1 || !std::strcmp(host, "0") || port == 0 || port > 65535) return false;
    if (!std::strcmp(host, "1")) std::strcpy(host, "255.255.255.255");
    if (fields >= 3) {
        if (!std::strcmp(extra, "pmc") || !std::strcmp(extra, "pmc1")) s.control.pmcMode.store(1, std::memory_order_relaxed);
        else if (!std::strcmp(extra, "pmc2")) s.control.pmcMode.store(2, std::memory_order_relaxed);
        else if (!std::strcmp(extra, "nowatchdog")) s.control.watchdogMs.store(0, std::memory_order_relaxed);
    }

    s.logPort = static_cast<uint16_t>(port);
    s.controlPort = static_cast<uint16_t>(port < 65535 ? port + 1 : 4406);
    s.destination = {};
    s.destination.sin_family = AF_INET;
    s.destination.sin_port = htons(s.logPort);
    if (inet_pton(AF_INET, host, &s.destination.sin_addr) != 1) return false;

    s.socket = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s.socket < 0) return false;
    int enabled = 1;
    setsockopt(s.socket, SOL_SOCKET, SO_BROADCAST, &enabled, sizeof(enabled));
    if (ioctl(s.socket, FIONBIO, &enabled) < 0) {
        ::close(s.socket);
        s.socket = -1;
        return false;
    }

    // Non-blocking UDP control listener on port+1 (default 4406).
    s.controlSocket = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s.controlSocket >= 0) {
        int reuse = 1;
        setsockopt(s.controlSocket, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        sockaddr_in bindAddr{};
        bindAddr.sin_family = AF_INET;
        bindAddr.sin_addr.s_addr = htonl(INADDR_ANY);
        bindAddr.sin_port = htons(s.controlPort);
        if (ioctl(s.controlSocket, FIONBIO, &reuse) < 0 ||
            ::bind(s.controlSocket, reinterpret_cast<sockaddr*>(&bindAddr), sizeof(bindAddr)) < 0) {
            ::close(s.controlSocket);
            s.controlSocket = -1;
        }
    }

    OSInitMutex(&s.mutex);
    s.queue.reset();
    s.dropped.store(0, std::memory_order_relaxed);
    s.mainThread = OSGetCurrentThread();
    s.stack = memalign(32, 64 * 1024);
    if (!s.stack) {
        if (s.controlSocket >= 0) { ::close(s.controlSocket); s.controlSocket = -1; }
        ::close(s.socket);
        s.socket = -1;
        return false;
    }
    s.session = static_cast<uint32_t>(OSGetTime());
    s.sequence = 0;
    s.changedAt.store(milliseconds(), std::memory_order_relaxed);
    s.stop.store(false, std::memory_order_relaxed);
    s.crashInProgress.store(false, std::memory_order_relaxed);
    s.crashPending.store(false, std::memory_order_relaxed);
    s.watchdogTriggered.store(false, std::memory_order_relaxed);
    s.started = OSCreateThread(&s.thread, worker, 0, nullptr,
                               static_cast<char*>(s.stack) + 64 * 1024, 64 * 1024,
                               24, OS_THREAD_ATTRIB_AFFINITY_CPU0);
    if (!s.started) {
        free(s.stack);
        s.stack = nullptr;
        if (s.controlSocket >= 0) { ::close(s.controlSocket); s.controlSocket = -1; }
        ::close(s.socket);
        s.socket = -1;
        return false;
    }

    // Hook hardware exceptions (DSI/ISI/Alignment/Program) so crashes stream exact
    // PPC PC/LR/DAR/backtrace to Mac and auto-return to Aroma Menu instead of locking up.
    OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_DSI, onExceptionDSI);
    OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_ISI, onExceptionISI);
    OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_ALIGNMENT, onExceptionAlign);
    OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_PROGRAM, onExceptionProg);
    s.exceptionsHooked = true;

    WHBAddLogHandler(enqueue);
    OSResumeThread(&s.thread);
    WHBLogPrintf("[Network] queued UDP diagnostics -> %s:%u (ctl=%d port=%u watchdog=%u ms exc=1); 128 KiB queue",
                 host, port, s.controlSocket >= 0 ? 1 : 0,
                 static_cast<unsigned>(s.controlPort),
                 static_cast<unsigned>(s.control.watchdogMs.load(std::memory_order_relaxed)));
    return true;
}

inline void shutdown() {
    auto& s = state();
    if (!s.started) return;
    s.gx2Active.store(false, std::memory_order_release);
    if (s.exceptionsHooked) {
        OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_DSI, nullptr);
        OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_ISI, nullptr);
        OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_ALIGNMENT, nullptr);
        OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_PROGRAM, nullptr);
        s.exceptionsHooked = false;
    }
    WHBRemoveLogHandler(enqueue);
    s.stop.store(true, std::memory_order_relaxed);
    OSJoinThread(&s.thread, nullptr);
    if (s.controlSocket >= 0) {
        ::close(s.controlSocket);
        s.controlSocket = -1;
    }
    ::close(s.socket);
    s.socket = -1;
    free(s.stack);
    s.stack = nullptr;
    s.started = false;
}

#endif // __WIIU__

} // namespace network_diagnostics
