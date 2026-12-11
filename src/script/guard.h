// PORTABLE. Crash handling shared by the Lua, JavaScript and .NET runtimes.
//
// A script can fault (a bad pointer in a native, a bug in an interpreter, a hang in the .NET host). The game must go on:
//   * GuardedCall runs a script's body behind an SEH filter (MSVC) and reports a hardware fault instead of letting it
//     reach the unhandled-exception filter, which would take the whole game down.
//   * ScriptScope / NativeScope record what the thread is running, so the log line says which script and which native.
// Faults that do reach the process (outside any script) still go to shvi_crash.exe like before.
#pragma once
#include <string>

namespace shvi::script {

struct Fault {
    unsigned code = 0;      // the exception code (0xC0000005 ...)
    const void* addr = nullptr;
    std::string where;      // "module+0xOFFSET"
};

// Runs fn(arg). Returns true if it returned; false if a hardware fault ended it (`*fault` says which). C++ exceptions
// pass through untouched. Only the stack of the fiber is unwound: objects it owns are leaked, as after any fault.
bool GuardedCall(void (*fn)(void*), void* arg, Fault* fault);

// What this thread is running, for fault reports. Both nest.
class ScriptScope {
public:
    ScriptScope(const char* runtime, const std::string& script);
    ~ScriptScope();
    ScriptScope(const ScriptScope&) = delete;
    ScriptScope& operator=(const ScriptScope&) = delete;

private:
    const char* prevRuntime_;
    const std::string* prevScript_;
};

class NativeScope {
public:
    explicit NativeScope(const char* name);  // a native's name; must outlive the scope
    ~NativeScope();
    NativeScope(const NativeScope&) = delete;
    NativeScope& operator=(const NativeScope&) = delete;

private:
    const char* prev_;
};

// "lua probe.lua, in native SET_ENTITY_COORDS" for the calling thread ("" when none).
std::string CurrentContext();

// "Fault code at module+0x..., in <context>" for a log line.
std::string Describe(const Fault& f);

}  // namespace shvi::script
