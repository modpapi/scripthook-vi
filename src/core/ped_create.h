// ABI 1.12 ped_create: the whole request as one function over a set of operations, so the logic (gates, owner
// tick, pin, wait, timeout, unpin rules) is the same in the core and in the tests, and only the operations differ.
// The game specifics (the script wrapper and its arguments, the task layout) sit behind Ops in the profile.
#pragma once
#include "shvi/shvi.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>

namespace shvi::pedcreate {

struct Ops {
    std::function<bool()> blocked;      // the online guard latched
    std::function<bool()> inFiber;      // running in a plugin script fiber
    std::function<bool()> supported;    // this game build can create a ped through the script wrapper
    std::function<int()> ownerTick;     // 0 on a tick that follows a script that may own entities, -2 otherwise
    // Starts the creation and returns the Task. SHVI_E_NOT_READY: this tick's script may not own the ped (ask again).
    std::function<int(std::uint64_t model, float x, float y, float z, float heading, std::uint64_t* task)> start;
    std::function<int(std::uint64_t task, std::uint64_t* pin)> pin;
    std::function<int(std::uint64_t pin)> unpin;
    std::function<int(std::uint64_t task, std::int32_t* done)> isCompleted;
    // Task status byte and the entity reference it holds (zero while there is none).
    std::function<int(std::uint64_t task, std::int32_t* status, std::uint64_t ref[2])> readTask;
    std::function<void(const std::uint64_t ref[2])> setVisible;
    std::function<void(std::uint32_t ms)> wait;
    std::function<std::uint64_t()> nowMs;
    std::function<void(const std::string&)> log;
};

inline constexpr std::uint32_t kDefaultTimeoutMs = 10000;
inline constexpr std::int32_t kTaskDoneStatus = 5;

namespace detail {
inline const char* Name(int rc) {
    switch (rc) {
        case SHVI_OK: return "ok";
        case SHVI_E_INVALID_ARG: return "invalid argument";
        case SHVI_E_NOT_READY: return "not ready";
        case SHVI_E_BLOCKED: return "blocked";
        case SHVI_E_UNSUPPORTED: return "unsupported";
        case SHVI_E_FAILED: return "failed";
        default: return "error";
    }
}
}  // namespace detail

// Creates the ped and waits for it. One log line per call that got as far as the game: model, result, frames
// waited and, on failure, the reason.
inline int Run(const Ops& ops, std::uint64_t model, float x, float y, float z, float heading, std::uint32_t timeoutMs,
               shvi_entity_ref* out) {
    if (!out || !model || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || !std::isfinite(heading))
        return SHVI_E_INVALID_ARG;
    out->lo = out->hi = 0;
    if (ops.blocked()) return SHVI_E_BLOCKED;
    if (!ops.inFiber()) return SHVI_E_NOT_READY;
    if (!ops.supported()) return SHVI_E_UNSUPPORTED;
    if (!timeoutMs) timeoutMs = kDefaultTimeoutMs;

    const std::uint64_t began = ops.nowMs();
    std::uint32_t frames = 0;
    auto expired = [&] { return ops.nowMs() - began >= timeoutMs; };
    auto finish = [&](int rc, const char* why) {
        char m[200];
        std::snprintf(m, sizeof(m), "ped_create: model %016llX -> %s (%d), %u frame%s%s%s", static_cast<unsigned long long>(model),
                      detail::Name(rc), rc, frames, frames == 1 ? "" : "s", why && *why ? ": " : "", why ? why : "");
        ops.log(m);
        return rc;
    };

    std::uint64_t task = 0;
    for (;;) {  // an owner tick, then the request; a request that finds the owner gone goes back to waiting
        for (;;) {
            const int rc = ops.ownerTick();
            if (rc == SHVI_OK) break;
            if (rc != SHVI_E_NOT_READY) return finish(rc, "owner tick");
            if (expired()) return finish(SHVI_E_NOT_READY, "no tick that follows a script that may own a ped before the timeout");
            ops.wait(0);
            ++frames;
        }
        task = 0;
        const int rc = ops.start(model, x, y, z, heading, &task);
        if (rc == SHVI_OK) break;
        if (rc != SHVI_E_NOT_READY) return finish(rc == SHVI_E_UNSUPPORTED || rc == SHVI_E_BLOCKED ? rc : SHVI_E_FAILED, "the script wrapper did not run");
        if (expired()) return finish(SHVI_E_NOT_READY, "the script on this tick may not own a ped, and no later one did before the timeout");
        ops.wait(0);
        ++frames;
    }
    if (!task) return finish(SHVI_E_FAILED, "the script wrapper returned no task");

    // The task is held weakly by the game: pin it in this tick, or it is reclaimed and the request dies with it.
    std::uint64_t pin = 0;
    if (ops.pin(task, &pin) != SHVI_OK || !pin)
        return finish(SHVI_E_FAILED, "the task could not be pinned; it is left to finish on its own");

    bool done = false;
    for (;;) {
        std::int32_t completed = 0, status = -1;
        std::uint64_t ref[2] = {};
        ops.isCompleted(task, &completed);
        const bool read = ops.readTask(task, &status, ref) == SHVI_OK;
        done = completed != 0 || (read && status == kTaskDoneStatus);
        if (done) break;
        if (expired()) break;
        ops.wait(0);
        ++frames;
    }
    if (!done) {  // never release a task that is still running: that corrupted the heap in ViceHook's tests
        char why[120];
        std::snprintf(why, sizeof(why), "the task had not finished after %u ms; it stays pinned", timeoutMs);
        return finish(SHVI_E_FAILED, why);
    }

    std::int32_t status = -1;
    std::uint64_t ref[2] = {};
    ops.readTask(task, &status, ref);
    ops.unpin(pin);
    if (!ref[0] && !ref[1]) return finish(SHVI_E_FAILED, "the game refused it (the task finished with no ped)");
    ops.setVisible(ref);  // the async create leaves a new ped invisible until a script shows it
    out->lo = ref[0];
    out->hi = ref[1];
    return finish(SHVI_OK, nullptr);
}

}  // namespace shvi::pedcreate
