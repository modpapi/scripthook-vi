#include "guard.h"

#include <cstdio>

#if defined(_MSC_VER)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace shvi::script {
namespace {
thread_local const char* t_runtime = nullptr;
thread_local const std::string* t_script = nullptr;
thread_local const char* t_native = nullptr;

#if defined(_MSC_VER)
std::string Where(const void* addr) {
    HMODULE mod = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<const char*>(addr), &mod) ||
        !mod)
        return "unknown module";
    char path[MAX_PATH] = {};
    GetModuleFileNameA(mod, path, MAX_PATH);
    const char* base = path;
    for (const char* c = path; *c; ++c)
        if (*c == '\\' || *c == '/') base = c + 1;
    char buf[MAX_PATH + 32];
    std::snprintf(buf, sizeof(buf), "%s+0x%llX", base, static_cast<unsigned long long>(static_cast<const char*>(addr) - reinterpret_cast<const char*>(mod)));
    return buf;
}

struct Raw {
    unsigned code = 0;
    const void* addr = nullptr;
};

int Filter(EXCEPTION_POINTERS* ep, Raw* f) {
    const DWORD code = ep->ExceptionRecord->ExceptionCode;
    switch (code) {
        case 0xE06D7363:  // a C++ exception: the language runtimes handle those themselves
        case 0xE0434352:  // a CLR exception
        case 0x40010006:  // OutputDebugString
        case 0x406D1388:  // thread name
        case 0x80000003:  // breakpoint
        case 0x80000004:  // single step
            return EXCEPTION_CONTINUE_SEARCH;
        default: break;
    }
    if ((code & 0xC0000000) != 0xC0000000) return EXCEPTION_CONTINUE_SEARCH;  // not an error
    if (f) {
        f->code = code;
        f->addr = ep->ExceptionRecord->ExceptionAddress;
    }
    return EXCEPTION_EXECUTE_HANDLER;
}
#endif
}  // namespace

#if defined(_MSC_VER)
// No C++ objects here: __try cannot sit in a function that unwinds.
static bool GuardedRaw(void (*fn)(void*), void* arg, Raw* raw) {
    __try {
        fn(arg);
        return true;
    } __except (Filter(GetExceptionInformation(), raw)) {
        return false;
    }
}
#endif

bool GuardedCall(void (*fn)(void*), void* arg, Fault* fault) {
#if defined(_MSC_VER)
    Raw raw;
    if (GuardedRaw(fn, arg, &raw)) return true;
    if (fault) {
        fault->code = raw.code;
        fault->addr = raw.addr;
        fault->where = Where(raw.addr);
    }
    return false;
#else
    (void)fault;
    fn(arg);
    return true;
#endif
}

ScriptScope::ScriptScope(const char* runtime, const std::string& script) : prevRuntime_(t_runtime), prevScript_(t_script) {
    t_runtime = runtime;
    t_script = &script;
}
ScriptScope::~ScriptScope() {
    t_runtime = prevRuntime_;
    t_script = prevScript_;
}

NativeScope::NativeScope(const char* name) : prev_(t_native) { t_native = name; }
NativeScope::~NativeScope() { t_native = prev_; }

std::string CurrentContext() {
    std::string s;
    if (t_runtime) s += t_runtime;
    if (t_script) s += std::string(s.empty() ? "" : " ") + *t_script;
    if (t_native) s += std::string(s.empty() ? "" : ", ") + "in native " + t_native;
    return s;
}

std::string Describe(const Fault& f) {
    char buf[96];
    std::snprintf(buf, sizeof(buf), "fault 0x%08X at %s", f.code, f.where.empty() ? "?" : f.where.c_str());
    std::string s = buf;
    const std::string ctx = CurrentContext();
    if (!ctx.empty()) s += " (" + ctx + ")";
    return s;
}

}  // namespace shvi::script
