#pragma once
// ─── co_task.h ────────────────────────────────────────────────────────────────
// Coroutine runtime for translated GDScript. The original game is full of
// `await get_tree().create_timer(t).timeout` and `await someCoroutine()` — i.e.
// methods that suspend, wait, and resume, which is exactly what drives the game's
// chronology / cinematography. The gd_to_cpp_transpiler emits those methods as
// C++20 coroutines returning co::Task, with:
//     await create_timer(t).timeout   ->   co_await co::wait(t)
//     <non-awaited coroutine call>     ->   co::detach( obj->Method(args) )
//     await obj->Method(args)          ->   co_await obj->Method(args)
//
// Lifetime model (lazy start + explicit detach — race-free, single destroy):
//   • initial_suspend = suspend_always: a Task does NOT run until something
//     starts it (co::detach or co_await). This matches GDScript semantics once
//     we start it eagerly: detach()/co_await resume it immediately, so it runs
//     synchronously up to its first await (or to completion) just like GDScript.
//   • Detached (fire-and-forget) tasks free their frame as they finish.
//   • Awaited tasks resume their awaiter via symmetric transfer; the awaiter owns
//     the callee handle (the Task temporary lives across the suspension per
//     [class.temporary]) and destroys it in ~Task once done().
//
// Timers reuse the existing global TimerQueue (g_timers); no extra scheduler.

#include <coroutine>
#include <memory>
#include <optional>
#include <type_traits>
#include <vector>
#include <utility>
#include <cstdlib>     // malloc/free for the custom coroutine-frame allocator

#include "core/timer_queue.h"

extern TimerQueue* g_timers;   // defined in main.cpp

namespace co {

struct Cancelled {};
inline constexpr Cancelled cancelled{};

namespace detail {
template<class Result> struct ReturnValue {
    bool cancelled = false;
    std::optional<Result>* destination = nullptr;
    void return_value(Result result) {
        if (destination) destination->emplace(std::move(result));
    }
    void return_value(Cancelled) noexcept { cancelled = true; }
};

template<> struct ReturnValue<void> {
    bool cancelled = false;
    void return_void() noexcept {}
};

template<class Result> struct TaskResult {
    std::optional<Result> value;
};

template<> struct TaskResult<void> {};
} // namespace detail

// Compiled code checks the result of each suspension. Checked tasks can finish
// cooperatively on cancellation, avoiding the external destroy dispatch that
// fails for suspended frames on the PowerPC target.
template<bool Checked, class Result = void> class [[nodiscard("Start translated coroutine with co::detach or co_await")]] BasicTask {
public:
    struct promise_type : detail::ReturnValue<Result> {
        static constexpr bool checked = Checked;
        using Handle = std::coroutine_handle<promise_type>;
        std::coroutine_handle<> continuation{};
        bool* callerCancelled = nullptr;

        // Custom coroutine-frame allocator: route every frame through plain malloc/free.
        // This is REQUIRED, not an optimisation — it pairs with destroyIfOwned()'s
        // std::free(handle.address()) (the external handle.destroy() dispatch is broken
        // on this toolchain, so an awaited callee's frame is freed by hand, which is only
        // valid if WE malloc'd it). It also keeps allocation uniform (disables HALO).
        static void* operator new(std::size_t n) {
            return std::malloc(n);
        }
        static void operator delete(void* p) noexcept {
            std::free(p);
        }

        BasicTask get_return_object() noexcept {
            return BasicTask{Handle::from_promise(*this)};
        }
        // Lazy: do not run until detach()/co_await resumes us.
        std::suspend_always initial_suspend() noexcept { return {}; }

        // final_suspend, decided by await_ready (no handle arg, so capture continuation):
        //   • Detached (no continuation): await_ready()==true -> do not suspend -> run off
        //     the end -> the compiler's INLINE frame cleanup runs operator delete (works).
        //   • Awaited (continuation set): await_ready()==false -> symmetric-transfer back
        //     to the awaiter; this callee stays suspended at final (done()), and the
        //     awaiter's Task temporary frees it in ~Task (see destroyIfOwned).
        // NB: returning a coroutine_handle here (symmetric transfer) is required — the
        // bool/void await_suspend forms miscompile coroutines on this toolchain.
        struct FinalAwaiter {
            std::coroutine_handle<> continuation;
            bool await_ready() noexcept { return !continuation; }
            std::coroutine_handle<> await_suspend(
                std::coroutine_handle<promise_type>) noexcept {
                return continuation;   // awaited: hand control back to the awaiter
            }
            void await_resume() noexcept {}
        };
        FinalAwaiter final_suspend() noexcept {
            if constexpr (!std::is_void_v<Result>) {
                if (this->cancelled && this->destination) this->destination->reset();
            }
            if (this->cancelled && callerCancelled) *callerCancelled = true;
            return FinalAwaiter{continuation};
        }

        void unhandled_exception() noexcept {}   // target: no exceptions
    };

    using handle_t = std::coroutine_handle<promise_type>;

    BasicTask() = default;
    explicit BasicTask(handle_t h) noexcept : handle_(h) {}
    BasicTask(BasicTask&& o) noexcept : handle_(std::exchange(o.handle_, {})) {}
    BasicTask& operator=(BasicTask&& o) noexcept {
        if (this != &o) {
            destroyIfOwned();
            handle_ = std::exchange(o.handle_, {});
        }
        return *this;
    }
    BasicTask(const BasicTask&) = delete;
    BasicTask& operator=(const BasicTask&) = delete;
    ~BasicTask() { destroyIfOwned(); }

    // ── Awaitable: `co_await someCoroutine()` ──────────────────────────────────
    bool await_ready() const noexcept { return !handle_ || handle_.done(); }
    template<class Promise>
    std::coroutine_handle<> await_suspend(std::coroutine_handle<Promise> awaiter) noexcept {
        auto& callee = handle_.promise();
        callee.continuation = awaiter;
        if constexpr (Checked) {
            static_assert(Promise::checked);
            callee.callerCancelled = &awaiter.promise().cancelled;
        }
        if constexpr (!std::is_void_v<Result>) callee.destination = &result_.value;
        return handle_;
    }

    auto await_resume() {
        if constexpr (!std::is_void_v<Result>) return std::move(result_.value);
        else if constexpr (Checked) return !handle_ || !handle_.promise().cancelled;
        else return true;
    }

    // Used by co::detach to take ownership away from this Task wrapper.
    handle_t release() noexcept { return std::exchange(handle_, {}); }
    bool valid() const noexcept { return static_cast<bool>(handle_); }

private:
    // Free an awaited callee that has run to its final suspend point (done()). We must
    // NOT use handle_.destroy() — the external type-erased destroy dispatch is broken on
    // this toolchain (hangs/faults). Instead free the frame directly: with our custom
    // frame allocator the coroutine frame IS the malloc() block at handle.address(), and
    // a done() coroutine has already destroyed all its locals and has a trivially-
    // destructible promise, so std::free is equivalent to operator delete here and skips
    // the broken destroy path. (Detached tasks already self-freed inline at final_suspend
    // and released their handle to co::detach, so handle_ is null for them.)
    void destroyIfOwned() noexcept {
        if (handle_ && handle_.done()) {
            std::free(handle_.address());
        }
        handle_ = {};
    }

    handle_t handle_{};
    [[no_unique_address]] detail::TaskResult<Result> result_;
};

using Task = BasicTask<false>;
using CheckedTask = BasicTask<true>;
template<class T> using CheckedValueTask = BasicTask<true, T>;

template<class T> inline constexpr bool is_task_v = false;
template<bool Checked, class Result>
inline constexpr bool is_task_v<BasicTask<Checked, Result>> = true;

// Start a coroutine fire-and-forget (the GDScript `foo()` call to an async func).
// Runs it eagerly up to its first await (or to completion) right now. With no
// continuation, if it completes it auto-frees its own frame at final_suspend.
template<bool Checked, class Result>
inline void detach(BasicTask<Checked, Result>&& t) {
    auto h = t.release();
    if (!h) return;
    h.resume();   // run until first suspend, or to completion (then it self-frees)
}

// `co_await co::wait(seconds)` — suspends and resumes after a TimerQueue one-shot.
struct WaitAwaiter {
    float seconds;
    // A zero-time scene timer still resumes in the next timer update.
    bool await_ready() const noexcept { return !g_timers; }
    void await_suspend(std::coroutine_handle<> h) const noexcept {
        if (g_timers) {
            // TimerQueue captures the current owner and restores its guard
            // before invoking the callback. Keeping a second weak_ptr in each
            // coroutine awaiter is redundant and makes every suspend point
            // carry a nontrivial lifetime through the PPC resume dispatch.
            g_timers->createOneShot(seconds, [h]() {
                if (h && !h.done()) h.resume();
            });
        } else {
            // No timer service: resume immediately (degrade gracefully).
            if (h && !h.done()) h.resume();
        }
    }
    void await_resume() const noexcept {}
};
inline WaitAwaiter wait(float seconds) noexcept { return WaitAwaiter{seconds}; }

namespace detail {

struct Continuation {
    std::coroutine_handle<> frame;
    bool* cancelled;
    bool* succeeded;
    runtime_owner::Context owner;

    void resume(bool delivered) const {
        runtime_owner::Guard guard(owner);
        *succeeded = delivered && owner.alive();
        if (!*succeeded) *cancelled = true;
        frame.resume();
    }
};

inline std::vector<Continuation>& cancelledWaits() {
    // Emitters with static storage can disconnect during application shutdown.
    // Keep the cancellation queue available through their destruction.
    static auto* waits = new std::vector<Continuation>();
    return *waits;
}

class WaitRegistration {
    Continuation next_;
public:
    explicit WaitRegistration(Continuation next) : next_(std::move(next)) {}
    ~WaitRegistration() { cancel(); }
    bool expiredOwner() const { return next_.frame && !next_.owner.alive(); }

    template<class Capture>
    void deliver(Capture&& capture) {
        auto next = std::exchange(next_, {});
        if (next.frame) next.resume(next.owner.alive() && capture());
    }

    void deliver() { deliver([] { return true; }); }

    void cancel() {
        auto next = std::exchange(next_, {});
        if (next.frame) cancelledWaits().push_back(std::move(next));
    }
};

inline std::vector<std::weak_ptr<WaitRegistration>> liveWaits;

template<class Promise>
std::shared_ptr<WaitRegistration> registerWait(std::coroutine_handle<Promise> frame, bool& succeeded) {
    auto registration = std::make_shared<WaitRegistration>(Continuation{
        frame, &frame.promise().cancelled, &succeeded, runtime_owner::current
    });
    if (runtime_owner::current.bound) liveWaits.emplace_back(registration);
    return registration;
}

} // namespace detail

inline void drainDeferredDestroy() {
    std::erase_if(detail::liveWaits, [](const auto& weak) {
        const auto registration = weak.lock();
        if (!registration) return true;
        if (!registration->expiredOwner()) return false;
        registration->cancel();
        return true;
    });
    auto cancelled = std::move(detail::cancelledWaits());
    detail::cancelledWaits().clear();
    for (const auto& wait : cancelled) wait.resume(false);
}

struct CheckedTimer {
    float seconds;
    bool processAlways;
    bool ignoreTimeScale;
    bool succeeded = false;
    bool await_ready() const noexcept { return false; }
    template<class Promise>
    void await_suspend(std::coroutine_handle<Promise> frame) {
        static_assert(Promise::checked);
        auto registration = detail::registerWait(frame, succeeded);
        if (g_timers) {
            g_timers->createSceneTimer(seconds, processAlways, ignoreTimeScale,
                                       [registration] { registration->deliver(); });
        } else {
            registration->cancel();
        }
    }
    bool await_resume() const noexcept { return succeeded; }
};

// The generator guards a signal wait in both task modes. On cancellation
// control returns to that guard so the coroutine unwinds on PowerPC.
struct CheckedSignal {
    GodotSignal* signal;
    bool succeeded = false;
    bool await_ready() const noexcept { return false; }
    template<class Promise>
    void await_suspend(std::coroutine_handle<Promise> frame) {
        auto registration = detail::registerWait(frame, succeeded);
        if (signal) {
            signal->connectOnce([registration] { registration->deliver(); });
        } else {
            registration->cancel();
        }
    }
    bool await_resume() const noexcept { return succeeded; }
};

template<class Payload> struct CheckedSignalValue {
    GodotSignal& signal;
    std::size_t arity;
    bool succeeded = false;
    std::optional<Payload> value;

    bool await_ready() const noexcept { return false; }
    template<class Promise>
    void await_suspend(std::coroutine_handle<Promise> frame) {
        static_assert(Promise::checked);
        auto registration = detail::registerWait(frame, succeeded);
        signal.connectOnce([registration, this](std::span<const Variant> args) {
            registration->deliver([&] {
                if (args.size() != arity) return false;
                if constexpr (std::is_same_v<Payload, Variant>) value.emplace(args.front());
                else value.emplace(args.begin(), args.end());
                return true;
            });
        });
    }
    std::optional<Payload> await_resume() {
        if (!succeeded) return std::nullopt;
        return std::move(value);
    }
};

inline CheckedSignalValue<Variant> waitSignalValue(GodotSignal& signal) { return {signal, 1}; }
inline CheckedSignalValue<GdArray<Variant>> waitSignalArguments(GodotSignal& signal, std::size_t arity) {
    return {signal, arity};
}

inline CheckedTimer waitChecked(float seconds, bool processAlways = true, bool ignoreTimeScale = false) {
    return {seconds, processAlways, ignoreTimeScale};
}
inline CheckedSignal waitSignal(GodotSignal* signal) { return {signal}; }
inline CheckedSignal waitSignal(GodotSignal& signal) { return {&signal}; }

} // namespace co
