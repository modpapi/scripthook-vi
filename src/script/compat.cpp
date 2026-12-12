// GTA V-shaped functions for scripts that have no VI native of the same shape. They run on top of the VI natives
// and, for spawning, the game's own script wrappers (the route samples/trainer uses: docs/TRAINER.md section 5).
#include "code_api.h"
#include "env.h"
#include "manager.h"
#include "hash.h"

#include <shvi/version.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>

#if defined(_MSC_VER)
#  include <excpt.h>
#endif

namespace shvi::script {

namespace {

constexpr float kDegToRad = 0.017453292f;

bool Need(const Args& a, std::size_t n, const char* fn, std::string& err) {
    if (a.size() >= n) return true;
    err = std::string(fn) + ": expected at least " + std::to_string(n) + " arguments";
    return false;
}

// A model as a script writes it: a name, a 32-bit joaat (GetHashKey) or a 64-bit key.
std::uint64_t ModelArg(Env& e, const Value& v) {
    if (v.kind == Value::Kind::Str) return e.models.Note(v.s);
    return e.models.Resolve(static_cast<std::uint64_t>(v.AsInt()));
}

// Reads game memory a script object lives in; false if it is not readable (the task was reclaimed).
bool ReadGame(const void* from, void* to, std::size_t n) {
#if defined(_MSC_VER)
    __try {
        std::memcpy(to, from, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
#else
    std::memcpy(to, from, n);
    return true;
#endif
}

// The script wrappers are offsets into the game's own script program, so they belong to one game build. A build with no
// entry here (the PC build, until its offsets are found with the trainer's spawn code) refuses instead of calling a wrong function.
constexpr std::uint32_t kKnownBuild = 1794606036u;

constexpr std::uint32_t kNativeModule = 0x48391B87u, kCreatePedWrapper = 0x18247u, kCreateObjectWrapper = 0x1BE38u, kCreateVehicleWrapper = 0xFFFFFF01u;

std::uint64_t PackXY(float x, float y) { return static_cast<std::uint64_t>(shvi_f2u(x)) | (static_cast<std::uint64_t>(shvi_f2u(y)) << 32); }

}  // namespace

// Runs one creation request: calls the wrapper (waiting for a script thread that may own entities), pins the task,
// waits for it to finish and returns the entity reference it holds. Blocks the calling script with script_wait.
static bool Spawn(Env& e, const char* what, std::uint32_t offset, std::uint64_t* args, std::uint32_t argc, shvi_entity_ref* made, std::string& err) {
    const shvi_api* a = e.api;
    if (!SHVI_API_HAS(a, script_function_call) || !SHVI_API_HAS(a, script_object_pin) || !a->script_function_call || !a->script_object_pin) {
        err = std::string(what) + ": this host cannot call script functions (ABI 1.7 or newer needed)";
        return false;
    }
    const std::uint32_t build = a->game_build ? a->game_build() : 0;
    // A switch file, scripts\spawn_any_build.on, tries the known offsets on another build (a PC build whose script program may be
    // the same): for people who test it, at their own risk.
    static const bool anyBuild = [] {
        std::error_code ec;
        return std::filesystem::exists(DefaultScriptsDir(reinterpret_cast<const void*>(&ReadTextFile)) / "spawn_any_build.on", ec);
    }();
    if (build != 0 && build != kKnownBuild && !anyBuild) {  // 0: the simulator
        err = std::string(what) + ": the script wrapper offsets are known for game build " + std::to_string(kKnownBuild) + ", not " + std::to_string(build) + "; the other natives work, creating entities needs the offsets of this build (src/script/compat.cpp), or an empty scripts\\spawn_any_build.on to try these ones";
        return false;
    }
    for (int attempt = 0; attempt < 5; ++attempt) {
        std::uint64_t task = 0;
        int rc = SHVI_E_NOT_READY;
        for (int tick = 0; tick < 600; ++tick) {  // no script thread that may own an entity yet: the core sends one in a moment
            rc = a->script_function_call(kNativeModule, offset, args, argc, &task, 1);
            if (rc != SHVI_E_NOT_READY) break;
            a->script_wait(0);
        }
        if (rc != SHVI_OK || !task) {
            err = std::string(what) + ": the creation call failed (status " + std::to_string(rc) + ")";
            return false;
        }
        std::uint64_t pin = 0;
        if (a->script_object_pin(task, &pin) != SHVI_OK) pin = 0;  // without it the task is reclaimed within frames
        bool retry = false, ok = false;
        for (int frame = 0; frame < 600 && !ok && !retry; ++frame) {
            std::uint64_t head[4] = {};
            shvi_entity_ref r{};
            const void* base = reinterpret_cast<const void*>(static_cast<std::uintptr_t>(task));
            if (ReadGame(base, head, sizeof(head)) && ReadGame(reinterpret_cast<const char*>(base) + 0x28, &r, sizeof(r))) {
                if (r.lo || r.hi) {
                    *made = r;
                    ok = true;
                } else if (((head[2] >> 16) & 0xFF) == 5) {  // finished with no entity: the engine refused this time
                    retry = true;
                }
            }
            if (!ok && !retry) a->script_wait(0);
        }
        if (pin && SHVI_API_HAS(a, script_object_unpin) && a->script_object_unpin) a->script_object_unpin(pin);
        if (ok) return true;
        if (!retry) {
            err = std::string(what) + ": no entity after 600 frames";
            return false;
        }
        for (int k = 0; k < 30; ++k) a->script_wait(0);
    }
    err = std::string(what) + ": the engine refused every attempt";
    return false;
}

bool SpawnPed(Env& e, std::uint64_t model, float x, float y, float z, float headingDeg, shvi_entity_ref* made, std::string& err) {
    // ABI 1.12: the host creates the ped itself (owner tick, pin, wait, visibility, the offsets of its own game build). A host
    // that cannot on this build (the simulator, a build without a profile entry) says SHVI_E_UNSUPPORTED: the wrapper path below.
    const shvi_api* a = e.api;
    if (SHVI_API_HAS(a, ped_create) && a->ped_create) {
        const int rc = a->ped_create(model, x, y, z, headingDeg * kDegToRad, 0, made);
        if (rc == SHVI_OK) return true;
        if (rc != SHVI_E_UNSUPPORTED) {
            err = "CreatePed: the host could not create the ped (status " + std::to_string(rc) + "; the log says why)";
            return false;
        }
    }
    std::uint64_t c[13] = {};
    c[0] = model;
    c[1] = PackXY(x, y);
    c[2] = shvi_f2u(z);
    c[3] = shvi_f2u(headingDeg * kDegToRad);  // headings are radians in GTA VI
    c[6] = 1;                                  // the flags a shipped script sets (docs/TRAINER.md)
    c[10] = 1;
    return Spawn(e, "CreatePed", kCreatePedWrapper, c, 13, made, err);
}

bool SpawnVehicle(Env& e, std::uint64_t model, float x, float y, float z, float headingDeg, shvi_entity_ref* made, std::string& err) {
    std::uint64_t c[13] = {};
    c[0] = model;
    c[3] = 0xFFFFFFFFull << 32;
    c[4] = PackXY(x, y);
    c[5] = shvi_f2u(z);
    c[6] = shvi_f2u(headingDeg * kDegToRad);
    c[7] = 1ull << 16;
    c[8] = 1ull << 40;
    c[10] = static_cast<std::uint64_t>(shvi_f2u(-1.0f)) << 32;
    return Spawn(e, "CreateVehicle", kCreateVehicleWrapper, c, 13, made, err);
}

bool SpawnObject(Env& e, std::uint64_t model, float x, float y, float z, shvi_entity_ref* made, std::string& err) {
    std::uint64_t c[10] = {};
    c[0] = model;
    c[1] = PackXY(x, y);
    c[2] = shvi_f2u(z);
    return Spawn(e, "CreateObject", kCreateObjectWrapper, c, 10, made, err);
}

namespace {

// ---------------------------------------------------------------- hashing
bool GetHashKey(Env& e, const Args& a, Args& out, std::string& err) {
    if (!Need(a, 1, "GetHashKey", err)) return false;
    if (a[0].kind != Value::Kind::Str) {
        out.push_back(Value::Int(static_cast<std::uint32_t>(a[0].AsInt())));
        return true;
    }
    e.models.Note(a[0].s);  // so RequestModel / CreatePed can turn this 32-bit hash into the model's 64-bit key
    out.push_back(Value::Int(Joaat(a[0].s)));
    return true;
}

bool GetModelKey(Env& e, const Args& a, Args& out, std::string& err) {
    if (!Need(a, 1, "GetModelKey", err)) return false;
    out.push_back(Value::Int(static_cast<std::int64_t>(ModelArg(e, a[0]))));
    return true;
}

// ---------------------------------------------------------------- spawning
Value SpawnResult(Env& e, bool ok, const shvi_entity_ref& made, std::string& err) {
    if (!ok) {
        e.Log(err);
        err.clear();
        return Value::Int(0);
    }
    return Value::Int(e.handles.Intern(made));
}

bool CreatePed(Env& e, const Args& a, Args& out, std::string& err) {  // CreatePed(type, model, x, y, z, heading [deg], networked, scriptHost)
    if (!Need(a, 6, "CreatePed", err)) return false;
    shvi_entity_ref made{};
    bool ok = SpawnPed(e, ModelArg(e, a[1]), static_cast<float>(a[2].AsFloat()), static_cast<float>(a[3].AsFloat()), static_cast<float>(a[4].AsFloat()),
                       static_cast<float>(a[5].AsFloat()), &made, err);
    out.push_back(SpawnResult(e, ok, made, err));
    return true;
}

bool CreateVehicle(Env& e, const Args& a, Args& out, std::string& err) {  // CreateVehicle(model, x, y, z, heading [deg], networked, ...)
    if (!Need(a, 5, "CreateVehicle", err)) return false;
    shvi_entity_ref made{};
    bool ok = SpawnVehicle(e, ModelArg(e, a[0]), static_cast<float>(a[1].AsFloat()), static_cast<float>(a[2].AsFloat()), static_cast<float>(a[3].AsFloat()),
                           static_cast<float>(a[4].AsFloat()), &made, err);
    out.push_back(SpawnResult(e, ok, made, err));
    return true;
}

bool CreateObject(Env& e, const Args& a, Args& out, std::string& err) {  // CreateObject(model, x, y, z, networked, ...)
    if (!Need(a, 4, "CreateObject", err)) return false;
    shvi_entity_ref made{};
    bool ok = SpawnObject(e, ModelArg(e, a[0]), static_cast<float>(a[1].AsFloat()), static_cast<float>(a[2].AsFloat()), static_cast<float>(a[3].AsFloat()), &made, err);
    out.push_back(SpawnResult(e, ok, made, err));
    return true;
}

// ---------------------------------------------------------------- the world and the game
bool Pool(Env& e, std::uint32_t kind, Args& out) {
    std::vector<shvi_entity_ref> refs(2048);
    int n = SHVI_API_HAS(e.api, world_get_all) && e.api->world_get_all ? e.api->world_get_all(kind, refs.data(), static_cast<int>(refs.size())) : 0;
    std::vector<Value> items;
    for (int i = 0; i < n && i < static_cast<int>(refs.size()); ++i) {
        std::int32_t h = e.handles.Intern(refs[static_cast<std::size_t>(i)]);
        if (h) items.push_back(Value::Int(h));
    }
    out.push_back(Value::List(std::move(items)));
    return true;
}
bool GetAllPeds(Env& e, const Args&, Args& out, std::string&) { return Pool(e, SHVI_ENTITY_PED, out); }
bool GetAllVehicles(Env& e, const Args&, Args& out, std::string&) { return Pool(e, SHVI_ENTITY_VEHICLE, out); }
bool GetAllObjects(Env& e, const Args&, Args& out, std::string&) { return Pool(e, SHVI_ENTITY_OBJECT, out); }
bool GetAllPickups(Env& e, const Args&, Args& out, std::string&) { return Pool(e, SHVI_ENTITY_PICKUP, out); }

bool Wait(Env& e, const Args& a, Args&, std::string&) {
    e.api->script_wait(a.empty() ? 0 : static_cast<std::uint32_t>(std::max<std::int64_t>(0, a[0].AsInt())));
    return true;
}

bool Notify(Env& e, const Args& a, Args&, std::string& err) {
    if (!Need(a, 1, "Notify", err)) return false;
    if (SHVI_API_HAS(e.api, notify) && e.api->notify) e.api->notify(a[0].s.c_str(), a.size() > 1 ? static_cast<std::int32_t>(a[1].AsInt()) : 0);
    return true;
}

bool ShowHelp(Env& e, const Args& a, Args& out, std::string& err) {
    if (!Need(a, 1, "ShowHelp", err)) return false;
    std::uint64_t id = 0;
    int rc = SHVI_E_UNSUPPORTED;
    if (SHVI_API_HAS(e.api, hud_help_clear) && e.api->hud_help_show)
        rc = e.api->hud_help_show(a[0].s.c_str(), a.size() > 1 ? static_cast<std::int32_t>(a[1].AsInt()) : 5000, &id);
    out.push_back(Value::Int(rc == SHVI_OK ? static_cast<std::int64_t>(id) : 0));
    return true;
}

bool ClearHelp(Env& e, const Args& a, Args&, std::string&) {
    if (!a.empty() && SHVI_API_HAS(e.api, hud_help_clear) && e.api->hud_help_clear) e.api->hud_help_clear(static_cast<std::uint64_t>(a[0].AsInt()));
    return true;
}

bool ShowSubtitle(Env& e, const Args& a, Args&, std::string& err) {
    if (!Need(a, 1, "ShowSubtitle", err)) return false;
    if (SHVI_API_HAS(e.api, hud_subtitle_clear) && e.api->hud_subtitle_show)
        e.api->hud_subtitle_show(a[0].s.c_str(), a.size() > 1 ? static_cast<std::int32_t>(a[1].AsInt()) : 5000);
    return true;
}

bool IsKeyDown(Env& e, const Args& a, Args& out, std::string& err) {
    if (!Need(a, 1, "IsKeyDown", err)) return false;
    out.push_back(Value::Bool(e.KeyDown(static_cast<std::uint32_t>(a[0].AsInt()))));
    return true;
}

bool IsNativeAvailable(Env& e, const Args& a, Args& out, std::string& err) {
    if (!Need(a, 1, "IsNativeAvailable", err)) return false;
    const Function* f = e.Find(a[0].s);
    bool ok = f && (f->compat || (f->sig && e.api->native_exists && e.api->native_exists(f->hash)));
    out.push_back(Value::Bool(ok));
    return true;
}

bool GetGameBuild(Env& e, const Args&, Args& out, std::string&) {
    out.push_back(Value::Int(e.api->game_build()));
    return true;
}
bool GetGameName(Env& e, const Args&, Args& out, std::string&) {
    out.push_back(Value::Str(e.api->game_name()));
    return true;
}
bool GetScriptHookVersion(Env&, const Args&, Args& out, std::string&) {
    out.push_back(Value::Str(SHVI_SDK_VERSION_STRING));
    return true;
}

const CompatEntry kCompat[] = {
    {"GetHashKey", GetHashKey},
    {"Joaat", GetHashKey},
    {"GetModelKey", GetModelKey},
    {"CreatePed", CreatePed},
    {"CreateVehicle", CreateVehicle},
    {"CreateObject", CreateObject},
    {"GetAllPeds", GetAllPeds},
    {"GetAllVehicles", GetAllVehicles},
    {"GetAllObjects", GetAllObjects},
    {"GetAllPickups", GetAllPickups},
    {"Wait", Wait},
    {"Notify", Notify},
    {"ShowHelp", ShowHelp},
    {"ClearHelp", ClearHelp},
    {"ShowSubtitle", ShowSubtitle},
    {"IsKeyDown", IsKeyDown},
    {"IsNativeAvailable", IsNativeAvailable},
    {"GetGameBuild", GetGameBuild},
    {"GetGameName", GetGameName},
    {"GetScriptHookVersion", GetScriptHookVersion},
    // The game's code (ABI 1.14): code_api.cpp.
    {"GameImage", code::GameImage},
    {"GameFind", code::GameFind},
    {"GameRelative", code::GameRelative},
    {"GameCall", code::GameCall},
    {"GameCallInScriptHeap", code::GameCallInScriptHeap},
    {"GameHook", code::GameHook},
    {"GameHookCalls", code::GameHookCalls},
    {"GameHookReturn", code::GameHookReturn},
    {"GameUnhook", code::GameUnhook},
    {"InvokeNative", code::InvokeNative},
    {"MemoryRead", code::MemoryRead},
    {"MemoryWrite", code::MemoryWrite},
    {"MemoryReadFloat", code::MemoryReadFloat},
    {"MemoryWriteFloat", code::MemoryWriteFloat},
    {"MemoryReadString", code::MemoryReadString},
    {"MemoryAlloc", code::MemoryAlloc},
    {"MemoryAllocString", code::MemoryAllocString},
    {"MemoryFree", code::MemoryFree},
};

}  // namespace

const CompatEntry* CompatTable(std::size_t* count) {
    *count = sizeof(kCompat) / sizeof(kCompat[0]);
    return kCompat;
}

}  // namespace shvi::script
