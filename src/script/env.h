// PORTABLE. The shared environment of a script runtime plugin (Lua, JavaScript, .NET): the host API, the
// entity handle table, the model-key registry, key events and every function a script can call.
//
// Scripts see the GTA V way of working with natives:
//   * a native by its PascalCase, UPPER_SNAKE or NAMESPACE.NAME spelling (CreatePed, CREATE_PED, PED.CREATE_PED);
//   * entities as plain integer handles (GTA VI's 16-byte references are interned in the HandleTable);
//   * a Vector3 parameter as x, y, z arguments (or one vector); a Vector3 result as x, y, z results;
//   * out parameters come back after the result, in order.
// A few GTA V functions have no VI native with the same shape (CreatePed, CreateVehicle, CreateObject,
// GetHashKey, ...): compat.cpp implements them on top of the VI natives and script wrappers.
#pragma once
#include "sig.h"
#include "value.h"

#include <shvi/shvi.h>

#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace shvi::script {

class Env;
using Args = std::vector<Value>;
using CompatFn = bool (*)(Env&, const Args& args, Args& out, std::string& err);

// One function a script can call: a native (sig) or a compat function.
struct Function {
    std::string name;    // PascalCase, what scripts call
    std::string upper;   // UPPER_SNAKE (the engine name, or the compat function's GTA V name)
    std::string ns;      // namespace object it is also reachable through ("" for compat functions)
    const Sig* sig = nullptr;
    CompatFn compat = nullptr;
    std::uint64_t hash = 0;  // engine hash of sig->name
    bool shadowed = false;   // a compat function owns this spelling as a global; still reachable as NAMESPACE.NAME
};

// GTA VI entity references are 16 bytes; scripts keep them as ints. 0 is the null reference.
class HandleTable {
public:
    std::int32_t Intern(const shvi_entity_ref& r);
    shvi_entity_ref Lookup(std::int64_t handle) const;
    std::size_t Size() const { return refs_.size(); }

private:
    struct Hash {
        std::size_t operator()(const std::pair<std::uint64_t, std::uint64_t>& p) const { return static_cast<std::size_t>(p.first * 0x9E3779B97F4A7C15ull ^ p.second); }
    };
    std::vector<shvi_entity_ref> refs_;
    std::unordered_map<std::pair<std::uint64_t, std::uint64_t>, std::int32_t, Hash> index_;
};

// GTA VI model keys are 64-bit name hashes (hash.h Mm3). Scripts write 32-bit joaat hashes (GetHashKey): this
// maps a joaat back to the key of a model name it has seen, or of a known ped/vehicle name.
class ModelRegistry {
public:
    ModelRegistry();
    std::uint64_t Note(std::string_view name);           // remembers joaat(name) -> mm3(name); returns the key
    std::uint64_t Resolve(std::uint64_t modelOrHash) const;  // a 64-bit key stays; a known joaat becomes its key
    bool Known(std::uint64_t modelOrHash) const;

private:
    std::unordered_map<std::uint32_t, std::uint64_t> byJoaat_;
};

struct KeyEvent {
    std::uint64_t seq;
    std::uint32_t vk;
    bool down;
};

class Env {
public:
    explicit Env(const shvi_api* api, std::string runtimeName);
    ~Env();
    Env(const Env&) = delete;
    Env& operator=(const Env&) = delete;

    const shvi_api* api;
    std::string runtime;  // "lua", "js", "dotnet": the log prefix
    HandleTable handles;
    ModelRegistry models;

    void Log(const std::string& line) const;
    // Milliseconds for Wait-style timers: the game clock (GET_GAME_TIMER) where this build binds it, else the machine clock.
    // Script callbacks only (it may call a native).
    std::int64_t NowMs();

    // Every function (natives with a signature, then compat functions), PascalCase name order.
    const std::vector<Function>& Functions() const { return functions_; }
    // Name as a script spells it, optionally "NS." / "NS::" qualified.
    const Function* Find(std::string_view name) const;
    // Runs a function. false + err on a bad argument; a native this build does not bind logs once and returns zeros.
    bool Call(const Function& f, const Args& args, Args& out, std::string& err);

    // Keys (any thread feeds them, scripts drain them from their own cursor).
    bool KeyDown(std::uint32_t vk) const { return vk < 256 && keys_[vk]; }
    std::uint64_t KeyCursor() const;
    std::vector<KeyEvent> KeysSince(std::uint64_t& cursor);

private:
    friend struct CompatAccess;
    bool CallNative(const Function& f, const Args& args, Args& out, std::string& err);
    void OnKey(std::uint32_t vk, bool down);
    static void KeyThunk(std::uint32_t vk, int down, void* user);

    std::vector<Function> functions_;
    std::unordered_map<std::string, std::size_t> byKey_;
    mutable std::mutex keyMutex_;
    std::deque<KeyEvent> keyLog_;
    std::uint64_t keySeq_ = 0;
    std::uint32_t lastTimer_ = 0;
    std::int64_t timerBase_ = 0;
    bool keys_[256] = {};
    std::unordered_map<std::uint64_t, bool> warned_;
};

// Creates an entity through the game's own script wrappers (the trainer's route, docs/TRAINER.md section 5) and waits for it
// with script_wait: call from a script fiber only. `model` is a 64-bit key (ModelRegistry::Resolve), the heading is in degrees.
bool SpawnPed(Env& e, std::uint64_t model, float x, float y, float z, float headingDeg, shvi_entity_ref* made, std::string& err);
bool SpawnVehicle(Env& e, std::uint64_t model, float x, float y, float z, float headingDeg, shvi_entity_ref* made, std::string& err);
bool SpawnObject(Env& e, std::uint64_t model, float x, float y, float z, shvi_entity_ref* made, std::string& err);

// compat.cpp: GTA V-shaped functions that are not (or not only) a VI native. Appended to Env::Functions().
struct CompatEntry {
    const char* name;
    CompatFn fn;
};
const CompatEntry* CompatTable(std::size_t* count);

}  // namespace shvi::script
