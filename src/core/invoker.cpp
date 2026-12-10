#include "invoker.h"

#include "log.h"
#include "trace.h"

#include <windows.h>

#include <cstdio>
#include <cstring>

namespace shvi {
namespace {

struct FaultInfo {
    DWORD code = 0;
    std::uintptr_t address = 0;
    std::uintptr_t target = 0;
};

int RecordFault(EXCEPTION_POINTERS* ep, FaultInfo* out) {
    out->code = ep->ExceptionRecord->ExceptionCode;
    out->address = reinterpret_cast<std::uintptr_t>(ep->ExceptionRecord->ExceptionAddress);
    if (ep->ExceptionRecord->NumberParameters >= 2) out->target = ep->ExceptionRecord->ExceptionInformation[1];
    return EXCEPTION_EXECUTE_HANDLER;
}

// The module and offset of an address, as "name+0x1234".
void DescribeAddress(std::uintptr_t address, char* out, std::size_t size) {
    HMODULE module = nullptr;
    char path[MAX_PATH] = {};
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(address), &module) &&
        GetModuleFileNameA(module, path, MAX_PATH)) {
        const char* name = std::strrchr(path, '\\');
        std::snprintf(out, size, "%s+0x%llX", name ? name + 1 : path,
                      static_cast<unsigned long long>(address - reinterpret_cast<std::uintptr_t>(module)));
        return;
    }
    std::snprintf(out, size, "0x%llX", static_cast<unsigned long long>(address));
}

// No C++ objects in here: __try can't coexist with unwinding in one frame.
bool CallTargetSeh(const NativeTarget* t, rage::NativeCallContext* ctx, rage::VectorFixupFn fix, FaultInfo* fault) {
    __try {
        if (t->handler) {
            t->handler(ctx);
            fix(ctx);
        } else {
            t->thunk(t->fn, ctx);  // writes script-layout results itself
        }
        return true;
    } __except (RecordFault(GetExceptionInformation(), fault)) {
        return false;
    }
}

}  // namespace

NativeTarget Invoker::Lookup(std::uint64_t hash) {
    if (auto it = cache_.find(hash); it != cache_.end()) return it->second;
    NativeTarget h = resolver_ ? resolver_(hash) : NativeTarget{};
    cache_.emplace(hash, h);  // negative results are cached too
    if (!h.Valid()) SHVI_LOG("invoker: native 0x%016llX is not registered in this build", hash);
    return h;
}

void Invoker::Begin(std::uint64_t hash) {
    requestedHash_ = hash;
    hash_ = crossmap_ ? crossmap_->Map(hash) : hash;
    ctx_ = {};
    ctx_.ret = ret_;
    ctx_.args = args_;
    std::memset(ret_, 0, sizeof(ret_));
    std::memset(args_, 0, sizeof(args_));  // engine thunks read missing args as 0
}

void Invoker::Push64(std::uint64_t v) {
    if (ctx_.argCount < kMaxArgs) args_[ctx_.argCount++] = v;
}

std::uint64_t* Invoker::CallImpl(bool gated) {
    lastFailed_ = true;
    if (gated && gate_ && !gate_()) return ret_;
    if (gated && denylist_ && (denylist_->Contains(hash_) || denylist_->Contains(requestedHash_))) {
        ++denied_;
        return ret_;
    }
    NativeTarget t = Lookup(hash_);
    if (!t.Valid()) {
        ++unresolved_;
        return ret_;
    }
    // Only plugin calls count: the guard's own probes are never cut off. Element references stay
    // valid across inserts, and nothing below inserts (calls are not reentrant).
    int* run = gated ? &faultRun_[hash_] : nullptr;
    if (run && *run >= kFaultCutoff) {
        ++cutOff_;
        return ret_;
    }
    const std::uint32_t mark = recovery_.mark ? recovery_.mark() : 0;
    FaultInfo fault;
    bool ok;
    {
        trace::OursScope ours;  // a plugin's or the hook's own call: the tracer leaves it out
        ok = CallTargetSeh(&t, &ctx_, fixup_, &fault);
    }
    if (!ok) {
        ++faults_;
        if (recovery_.restore) recovery_.restore(mark);
        std::memset(ret_, 0, sizeof(ret_));
        char where[MAX_PATH + 32];
        DescribeAddress(fault.address, where, sizeof(where));
        SHVI_LOG("invoker: native 0x%016llX faulted: exception 0x%08lX at %s, data address 0x%llX", hash_, fault.code,
                 where, static_cast<unsigned long long>(fault.target));
        if (run && ++*run == kFaultCutoff)
            SHVI_LOG("invoker: native 0x%016llX faulted %d calls in a row: cut off, not called again this session",
                     hash_, kFaultCutoff);
        return ret_;
    }
    if (run) *run = 0;
    lastFailed_ = false;
    return ret_;
}

}  // namespace shvi
