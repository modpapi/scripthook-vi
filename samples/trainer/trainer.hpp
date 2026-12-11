// ScriptHook VI trainer: the mod-menu logic (no rendering, no D3D hook).
//
//   Trainer        a registry of features in categories (player, weapons, vehicle, teleport, time,
//                  weather, world, misc). Each feature names the natives it needs.
//   Refresh()      asks the host which of those natives are bound in the running build
//                  (ABI 1.5 native_exists) and enables only the features it can serve.
//   Tick()         once per frame from a script fiber: refreshes the player/vehicle context and
//                  re-applies the toggles that have to be held (every frame or every interval).
//   BuildMenu()    fills a shvi::ui::Menu; drawing is whatever ui::Backend the plugin picks.
//
// Natives are called through the generated NativeDB wrappers (shvi/natives_full.hpp). Every name has
// a confidence (shvi/natives_meta.inc). A feature is "experimental" when its weakest native is not at
// least corroborated by the code layout, or when the meaning of an argument is a guess; experimental
// features stay off until the user allows them (Settings).
//
// Story mode / offline only: the host's online guard still applies to every call made here.
#pragma once
#include <shvi/natives_full.hpp>
#include <shvi/shvi.hpp>
#include <shvi/ui.hpp>

#include "trainer_models.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <string>
#include <tuple>
#include <vector>

namespace trainer {

namespace A = shvi::nativedb::all;
using shvi::nativedb::Vec3;
using Ref = shvi_entity_ref;

// ------------------------------------------------------------------ data
struct HashName {
    std::uint32_t hash;
    const char* name;
    int uses;
};
#include "trainer_data.inc"

// Reads and writes of script objects the trainer does not own (the experimental task features). On MSVC
// they run under SEH; elsewhere there is no portable fault guard yet, so they are refused (return false)
// and those features report "unreadable" instead of risking a crash.
namespace guarded {
#if defined(_MSC_VER)
inline bool Copy(void* dst, std::uintptr_t src, std::size_t n) {
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(src), n);
        return true;
    } __except (1) {
        return false;
    }
}
inline bool Bump16(std::uintptr_t at) {
    __try {
        ++*reinterpret_cast<std::uint16_t*>(at);
        return true;
    } __except (1) {
        return false;
    }
}
#else
inline bool Copy(void*, std::uintptr_t, std::size_t) { return false; }
inline bool Bump16(std::uintptr_t) { return false; }
#endif
}  // namespace guarded

enum class Conf : std::uint8_t { Verified = 0, Corroborated = 1, Inferred = 2, Guide = 3, Conflict = 4, Denied = 5, Unknown = 6 };

struct NativeMeta {
    const char* name;
    int conf;
};
inline constexpr NativeMeta kNativeMeta[] = {
#include <shvi/natives_meta.inc>
};

inline Conf ConfidenceOf(const char* name) {
    std::size_t lo = 0, hi = sizeof(kNativeMeta) / sizeof(kNativeMeta[0]);
    while (lo < hi) {
        std::size_t mid = (lo + hi) / 2;
        int c = std::strcmp(kNativeMeta[mid].name, name);
        if (c == 0) return static_cast<Conf>(kNativeMeta[mid].conf);
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return Conf::Unknown;
}
inline const char* ConfName(Conf c) {
    switch (c) {
        case Conf::Verified: return "verified";
        case Conf::Corroborated: return "corroborated";
        case Conf::Inferred: return "inferred";
        case Conf::Guide: return "guide";
        case Conf::Conflict: return "conflict";
        case Conf::Denied: return "denied";
        default: return "unknown";
    }
}

// ------------------------------------------------------------------ helpers
inline bool Valid(const Ref& r) { return r.lo != 0 || r.hi != 0; }
inline bool Same(const Ref& a, const Ref& b) { return a.lo == b.lo && a.hi == b.hi; }
// Headings are radians in GTA VI: seen in game (3.8 for a forward vector at 219 degrees) and in the code of both natives.
inline constexpr float kRadToDeg = 57.29578f, kDegToRad = 0.017453292f;
inline Vec3 V(float x, float y, float z) { return Vec3{x, y, z, 0.0f}; }
inline Vec3 Add(const Vec3& a, const Vec3& b) { return V(a.x + b.x, a.y + b.y, a.z + b.z); }
inline Vec3 Mul(const Vec3& a, float s) { return V(a.x * s, a.y * s, a.z * s); }
inline float Dist2(const Vec3& a, const Vec3& b) {
    float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return dx * dx + dy * dy + dz * dz;
}

inline std::uint64_t PackXY(const Vec3& v) { return shvi_f2u(v.x) | (shvi_f2u(v.y) << 32); }

// GTA VI model keys are 64 bits and neither half is the name's joaat (model info +0x68 holds that) (seen in game
// 2026-11-26: the player's model is 0x6B13B6B43F959856; IS_MODEL_A_PED is 1 for it and 0 for 0x3F959856). The
// generated wrappers type models as a 32-bit Hash and drop the high half, so model natives go through these.
// The key is a hash of the model's name (ModelKeyOf, trainer_models.hpp), which is how a joaat finds its key.
inline ModelKey ModelOf(const Ref& r) {
    return shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash("GET_ENTITY_MODEL"), r.lo, r.hi);
}
inline bool ModelQuery(std::string_view native, ModelKey m) {
    return (shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash(native), m) & 0xFF) != 0;
}

// Async natives build a script Task before they do anything and take its type as their last argument:
// a token for Task<T> in the calling script program's type space. A plugin is not a script program.
// Both built-in types were tried in game on 2026-11-25 and neither works:
//   0x8000002F  System.Threading.Tasks.Task`1 (run 8): the native returned a task, and seconds later the
//               garbage collector crashed on it. An object of the open generic type has no runtime type.
//   0x8000002E  System.Threading.Tasks.Task (run 9): the native faulted inside task setup; the game exited.
// So these calls need a real instantiated Task<T> from a loaded program. The way to get one is to call the
// game's own script wrappers (module "native": func_018247 creates a ped, func_01BE38 an object) through
// the VM instead of the native. Until the hook can call script functions, the features are blocked.
inline constexpr std::int32_t kTaskTypeToken = static_cast<std::int32_t>(0x8000002Eu);
// Argument forms: where a native takes flags whose meaning is not known, the trainer passes the form shipped
// scripts use most (tally of literal call sites, 2026-11-25). SET_WEATHER_TYPE only worked in game in that form.
inline constexpr const char* kGiveChecked = "2026-12-06: give every listed weapon took the player from 3 to 12 listed weapons";
// Creation through the script wrappers (runs 10-15): with every flag zero the wrapper returns a task and
// nothing is created; with the flags a shipped script sets, the engine allocates a pooled object and
// faults in the allocator (0x1406728F0), because the per-thread table it registers objects in (script
// heap +0x17D8) is not valid on the worker thread at tick time. Entering the engine's script scope first
// is the likely fix; that path crashed on its first try and is now only fail-safe, not working.
inline constexpr const char* kSpawnBlocked = "the ped is not created (flags zero) or the engine faults (script flags): runs 10-15";
// What unblocked it (2026-11-26): the native registers its task under a weak GC handle, so the task was reclaimed
// and the request died with it; ABI 1.7 script_object_pin holds a strong one. And the model must be the full
// 64-bit key: with the 32-bit hash the creation fails its model check and completes at once with no entity.
inline constexpr const char* kSpawnChecked = "2026-11-26: ped and object creation through the script wrappers completes with the new entity once the task is pinned (ABI 1.7) and the model is the full 64-bit key";
// Vehicles (2026-11-27): the game's scripts have no wrapper for the vehicle native, so the core builds one from
// the ped wrapper (same shape, with the closed Task<T> type and the native re-encoded) and runs it the same way.
inline constexpr const char* kVehicleChecked = "2026-11-27: vehicle creation through the wrapper the core builds from the ped wrapper creates the vehicle at the requested point (task pinned, 64-bit model key)";

enum class Category { Player, Weapons, Vehicle, Spawn, Teleport, Time, Weather, World, Misc, Count };
inline const char* CategoryName(Category c) {
    static const char* n[] = {"PLAYER", "WEAPONS", "VEHICLE", "SPAWN", "TELEPORT", "TIME", "WEATHER", "WORLD", "MISC"};
    return n[static_cast<int>(c)];
}

// What a feature sees each frame.
struct Ctx {
    Ref ped{};             // player ped
    Ref veh{};             // vehicle the player uses, or zero
    bool inVehicle = false;
    std::uint32_t nowMs = 0;
    float dt = 0.0f;
    Ref Target() const { return inVehicle ? veh : ped; }  // what "teleport me" moves
};

enum class Kind { Action, Toggle, Int, Float, Choice };
enum class Hold { None, Interval, Frame };  // how a switched-on toggle is kept applied

struct Feature {
    std::string id, label;
    Category cat = Category::Misc;
    Kind kind = Kind::Action;
    Hold hold = Hold::None;
    std::vector<const char*> needs;  // every native the feature calls
    bool guess = false;              // an argument's meaning is assumed (GTA V analogy), not checked
    const char* blocked = nullptr;   // set when the feature is known not to work: never run, the label says why
    bool scriptCall = false;         // goes through a script function (ABI 1.6 script_function_call)
    const char* checked = nullptr;   // confirmed by read-back in the running game (which run, what it showed):
                                     // lifts "experimental" whatever the names' confidence
    // state
    bool on = false;
    int i = 0, imin = 0, imax = 0, istep = 1;
    float f = 0, fmin = 0, fmax = 0, fstep = 0.1f;
    std::vector<std::string> options;
    // behaviour
    std::function<void(Ctx&, Feature&)> run;   // Action: do it. Toggle: apply current `on`. Value: apply the value.
    std::function<void(Ctx&, Feature&)> tick;  // optional: every frame while on (Hold::Frame)
    // computed by Refresh()
    bool available = false, experimental = false;
    Conf weakest = Conf::Unknown;
    std::string missing;
    std::uint32_t lastApply = 0;
};

struct Settings {
    bool allowExperimental = false;  // run features whose natives are not corroborated
    int reapplyMs = 750;             // Hold::Interval period
    bool showStatus = true;
    bool pinTask = false;            // run-22 experiment, autorun step settings.pintask
    bool runBlocked = false;         // run features marked blocked anyway: for tests and for retrying them in a run, not in the menu
};

class Trainer {
public:
    using Exists = std::function<bool(const char*)>;
    using Clock = std::function<std::uint32_t()>;

    Trainer() {
        exists_ = [](const char* n) { return shvi::native_exists(std::string_view(n)); };
        canScriptCall_ = [] { return shvi::api() && SHVI_API_HAS(shvi::api(), script_function_call); };
        callScript_ = [](std::uint32_t prog, std::uint32_t off, const std::uint64_t* args, std::uint32_t argc, std::uint64_t* ret, std::uint32_t retc) {
            return shvi::script_function_call(prog, off, args, argc, ret, retc);
        };
        ownerTick_ = [] {
            const shvi_api* a = shvi::api();
            return a && SHVI_API_HAS(a, script_owner_tick) && a->script_owner_tick ? a->script_owner_tick() : SHVI_OK;
        };
        nativeTask_ = [](std::uint64_t native, std::uint64_t type, const std::uint64_t* args, std::uint32_t argc, std::uint64_t* task) {
            return shvi::script_native_task(native, type, args, argc, task);
        };
        pedCreate_ = [](ModelKey model, float x, float y, float z, float heading, Ref* out) {
            return shvi::ped_create(model, x, y, z, heading, 0, out);
        };
        pinScript_ = [](std::uint64_t obj, std::uint64_t* pin) { return shvi::script_object_pin(obj, pin); };
        unpinScript_ = [](std::uint64_t pin) { return shvi::script_object_unpin(pin); };
        clock_ = [] {
            using namespace std::chrono;
            return static_cast<std::uint32_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
        };
        Register();
    }
    // Test seams: replace how natives are probed and how time is read.
    void SetExists(Exists e) { exists_ = std::move(e); }
    void SetClock(Clock c) { clock_ = std::move(c); }
    using ScriptCall = std::function<int(std::uint32_t, std::uint32_t, const std::uint64_t*, std::uint32_t, std::uint64_t*, std::uint32_t)>;
    void SetScriptCall(std::function<bool()> can, ScriptCall call) { canScriptCall_ = std::move(can); callScript_ = std::move(call); }
    void SetOwnerTick(std::function<int()> f) { ownerTick_ = std::move(f); }
    using PedCreateFn = std::function<int(ModelKey, float, float, float, float, Ref*)>;
    void SetPedCreate(PedCreateFn f) { pedCreate_ = std::move(f); }
    using NativeTaskFn = std::function<int(std::uint64_t, std::uint64_t, const std::uint64_t*, std::uint32_t, std::uint64_t*)>;
    void SetNativeTask(NativeTaskFn f) { nativeTask_ = std::move(f); }
    using PinFn = std::function<int(std::uint64_t, std::uint64_t*)>;
    using UnpinFn = std::function<int(std::uint64_t)>;
    void SetPin(PinFn pin, UnpinFn unpin) { pinScript_ = std::move(pin); unpinScript_ = std::move(unpin); }

    Settings settings;
    std::vector<Feature>& Features() { return features_; }
    Feature* Find(const std::string& id) {
        for (auto& f : features_)
            if (f.id == id) return &f;
        return nullptr;
    }
    const Ctx& Context() const { return ctx_; }
    bool HasNotice() const { return !notice_.empty() && ctx_.nowMs - noticeTime_ < 5000; }
    const std::string& Status() const { return HasNotice() ? notice_ : status_; }
    void Notify(const std::string& message) {
        notice_ = message;
        noticeTime_ = ctx_.nowMs;
        Log("trainer: " + message);
    }

    // Which features can run in this build. Call once the host has bound its native table, and again
    // whenever that may have changed (cheap: one lookup per needed native).
    void Refresh() {
        haveCore_ = exists_("PLAYER_PED_ID");
        for (auto& f : features_) {
            f.missing.clear();
            f.weakest = Conf::Verified;
            for (const char* n : f.needs) {
                if (!exists_(n)) {
                    if (!f.missing.empty()) f.missing += ", ";
                    f.missing += n;
                }
                Conf c = ConfidenceOf(n);
                if (static_cast<int>(c) > static_cast<int>(f.weakest)) f.weakest = c;
            }
            if (f.scriptCall && !canScriptCall_()) {
                if (!f.missing.empty()) f.missing += ", ";
                f.missing += "script_function_call (host ABI 1.6)";
            }
            f.available = f.missing.empty() && haveCore_ && f.weakest != Conf::Denied && (!f.blocked || settings.runBlocked);
            f.experimental = !f.checked && (f.guess || f.scriptCall || static_cast<int>(f.weakest) > static_cast<int>(Conf::Inferred));
        }
    }
    bool Usable(const Feature& f) const { return f.available && (!f.experimental || settings.allowExperimental); }

    // The label a menu shows: availability and confidence are visible, never silent.
    std::string Label(const Feature& f) const {
        if (f.blocked && !settings.runBlocked) return "[blocked] " + f.label;
        if (!f.available) return "[n/a] " + f.label;
        if (f.experimental) return (settings.allowExperimental ? "[exp] " : "[locked] ") + f.label;
        return f.label;
    }

    // Per frame, from a script fiber.
    void Tick() {
        std::uint32_t now = clock_();
        ctx_.dt = lastTick_ ? (now - lastTick_) / 1000.0f : 0.0f;
        ctx_.nowMs = now;
        lastTick_ = now;
        if (!haveCore_) return;
        ctx_.ped = A::PLAYER_PED_ID();
        ctx_.veh = Ref{};
        ctx_.inVehicle = false;
        if (Valid(ctx_.ped) && exists_("GET_VEHICLE_PED_IS_USING")) {
            ctx_.veh = A::GET_VEHICLE_PED_IS_USING(ctx_.ped, false);
            ctx_.inVehicle = Valid(ctx_.veh);
        }
        if (Valid(registrationVehicle_)) StepRegistration();
        if (!Valid(ctx_.ped)) return;
        for (auto& f : features_) {
            if (f.kind != Kind::Toggle || !f.on || !Usable(f)) continue;
            if (f.hold == Hold::Frame) {
                if (f.tick) f.tick(ctx_, f);
                else if (f.run) f.run(ctx_, f);
            } else if (f.hold == Hold::Interval && now - f.lastApply >= static_cast<std::uint32_t>(settings.reapplyMs)) {
                f.lastApply = now;
                if (f.run) f.run(ctx_, f);
            }
        }
        if (settings.showStatus) UpdateStatus();
        CheckSpawnWatch();
        StepRetry();
        StepOwnerWork();
        StepFrameHolds();
        StepCollectionScan();
        StepGivePins();
        StepGravity();
    }

    // Runs an action, or applies a toggle/value that the menu just changed.
    bool Activate(Feature& f) {
        if (!Usable(f)) {
            Log(f.blocked ? "blocked: " + f.label + " (" + f.blocked + ")"
                : f.available ? "locked (experimental natives are off): " + f.label
                              : "not available: " + f.label + " needs " + f.missing);
            if (f.kind == Kind::Toggle) f.on = false;
            return false;
        }
        if (!Valid(ctx_.ped)) return false;
        f.lastApply = ctx_.nowMs;
        if (f.run) f.run(ctx_, f);
        return true;
    }
    bool Activate(const std::string& id) {
        Feature* f = Find(id);
        return f && Activate(*f);
    }
    bool Set(const std::string& id, bool on) {
        Feature* f = Find(id);
        if (!f || f->kind != Kind::Toggle) return false;
        f->on = on;
        return Activate(*f);
    }

    // Menu order: each category's features under section headings (kSections), in that order; features the
    // table does not name follow at the end under "More". The pair's section is set on a group's first feature.
    std::vector<std::pair<const char*, Feature*>> Ordered(Category cat) {
        struct Group { Category cat; const char* title; std::vector<const char*> ids; };
        using C = Category;
        static const std::vector<Group> kSections = {
            {C::Player, "Health", {"player.god", "player.heal", "player.autoheal", "player.maxhealth", "player.regen", "player.vitals",
                                   "player.keepvitals", "player.vitalindex", "player.vitalvalue", "player.nodamage", "player.proofs",
                                   "player.onlyplayerdamage", "player.noragdoll", "player.suicide"}},
            {C::Player, "Wanted level", {"player.clearwanted", "player.neverwanted", "player.setwanted", "player.maxwanted",
                                         "player.wantedoff", "player.ignored", "player.policeignore"}},
            {C::Player, "Abilities", {"player.stamina", "player.breath", "player.ability", "player.abilitycharge", "player.abilityfull",
                                      "player.abilityreset", "player.abilityoff", "player.accuracy"}},
            {C::Player, "Movement", {"player.moverate", "player.fastrun", "player.autowalk", "player.jump", "player.launch", "player.freeze",
                                     "player.nogravity", "player.nocollision"}},
            {C::Player, "Appearance", {"player.invisible", "player.alpha", "player.model", "player.mandy", "player.vicky", "player.lucia", "player.sweat", "player.clean", "player.extinguish"}},
            {C::Player, "Story", {"player.bringsecond", "player.switchchar", "player.stoptasks"}},
            {C::Weapons, "Ammo", {"weapon.infclip", "weapon.refill", "weapon.autorefill", "weapon.fillclip", "weapon.ammotype",
                                  "weapon.setammo", "weapon.removeammo"}},
            {C::Weapons, "Weapons", {"weapon.collection", "weapon.bestcollection", "weapon.equip", "weapon.givecount", "weapon.give",
                                     "weapon.giveall", "weapon.drop", "weapon.hide", "weapon.keepdrop"}},
            {C::Vehicle, "Condition", {"veh.repair", "veh.autorepair", "veh.god", "veh.clean", "veh.fixtyres", "veh.bursttyres",
                                       "veh.extinguish", "veh.explode", "veh.delete"}},
            {C::Vehicle, "Driving", {"veh.engine", "veh.boostspeed", "veh.boost", "veh.stop", "veh.power", "veh.maxspeed", "veh.steerbias",
                                     "veh.handbrake", "veh.burnout", "veh.flip", "veh.launch", "veh.nogravity", "veh.seatbelt"}},
            {C::Vehicle, "Lights and doors", {"veh.lights", "veh.fullbeam", "veh.hazards", "veh.interiorlight", "veh.alarm", "veh.locks",
                                              "veh.opendoors", "veh.closedoors", "veh.breakdoors"}},
            {C::Vehicle, "Personal vehicle", {"veh.jasonpersonal"}},
            {C::Spawn, "Story characters", {"spawn.character", "spawn.charspawn", "spawn.charlist", "spawn.charinfo", "spawn.charbring",
                                            "spawn.chardespawn"}},
            {C::Spawn, "Models", {"spawn.class", "spawn.model", "spawn.distance", "spawn.vehicle", "spawn.vehiclecopy", "spawn.collectvehicles", "spawn.ped", "spawn.pedcopy",
                                  "spawn.clone", "spawn.object", "spawn.objectcopy"}},
            {C::Spawn, "Clean up", {"spawn.deletepeds", "spawn.deletevehicles"}},
            {C::Teleport, "Quick", {"teleport.tosecond", "tp.waypoint", "tp.clearwaypoint", "tp.step", "tp.forward", "tp.up", "tp.down",
                                    "tp.noclip", "tp.heading"}},
            {C::Teleport, "Saved positions", {"tp.slot", "tp.save", "tp.load"}},
            {C::Teleport, "Coordinates", {"tp.x", "tp.y", "tp.z", "tp.fill", "tp.go", "tp.streamed", "tp.streamedstop"}},
            {C::World, "Population", {"world.traffic", "world.holdtraffic", "world.peds", "world.holdpeds", "world.holdambient",
                                      "world.flee", "world.nocops", "world.notrains", "world.noboats"}},
            {C::World, "Nearby", {"world.radius", "world.cleararea", "world.killpeds", "world.freezepeds", "world.deletepeds",
                                  "world.deletevehicles", "world.explodevehicles", "world.repairvehicles", "world.launchvehicles",
                                  "world.stopfires"}},
            {C::World, "Physics", {"world.explosiontype", "world.explosion", "world.gravity", "world.pause"}},
            {C::Misc, "Screen and sound", {"misc.camshake", "misc.stopshake", "misc.noshake", "misc.filter", "misc.tcstrength", "misc.filterhold",
                                           "misc.clearfx", "misc.radionext"}},
            {C::Misc, "Free camera", {"misc.freecam", "misc.freecamspeed", "misc.freecamfov"}},
            {C::Misc, "Logging", {"misc.logpos", "misc.logmodel", "misc.character", "misc.probe", "misc.counts"}},
        };
        std::vector<std::pair<const char*, Feature*>> out;
        std::vector<const Feature*> placed;
        bool anyGroup = false;
        for (const Group& g : kSections) {
            if (g.cat != cat) continue;
            const char* head = g.title;
            for (const char* id : g.ids) {
                Feature* f = Find(id);
                if (!f || f->cat != cat) continue;
                out.emplace_back(head, f);
                placed.push_back(f);
                head = nullptr;
                anyGroup = true;
            }
        }
        const char* head = anyGroup ? "More" : nullptr;
        for (auto& f : features_) {
            if (f.cat != cat || std::find(placed.begin(), placed.end(), &f) != placed.end()) continue;
            out.emplace_back(head, &f);
            head = nullptr;
        }
        return out;
    }

    // The badge a menu row shows for a feature that is not plain usable, and its colour.
    static constexpr shvi::ui::Color kTagExp{217, 119, 6, 235}, kTagLocked{120, 85, 20, 235}, kTagBlocked{200, 40, 50, 235},
        kTagNa{70, 70, 80, 235}, kTagCount{255, 255, 255, 34};
    std::string Tag(const Feature& f) const {
        if (f.blocked && !settings.runBlocked) return "BLOCKED";
        if (!f.available) return "N/A";
        if (f.experimental) return settings.allowExperimental ? "EXP" : "LOCKED";
        return {};
    }
    shvi::ui::Color TagColor(const Feature& f) const {
        if (f.blocked && !settings.runBlocked) return kTagBlocked;
        if (!f.available) return kTagNa;
        return settings.allowExperimental ? kTagExp : kTagLocked;
    }
    // The footer line for a feature: why it is unavailable, or what to expect.
    std::string Hint(const Feature& f) const {
        if (f.blocked && !settings.runBlocked) return std::string("Blocked: ") + f.blocked;
        if (!f.available) return f.missing.empty() ? "Not available in this build" : "Needs " + f.missing;
        if (f.experimental && !settings.allowExperimental) return "Experimental: allow it in Settings";
        if (f.experimental) return std::string("Experimental: ") + (f.guess ? "an argument is assumed" : "native names are unconfirmed");
        if (f.id == "veh.jasonpersonal") return "Replacing Jason's vehicle can remove his previous car from the garage.";
        return {};
    }

    // One page per category plus settings. Call after Refresh(); call again to rebuild labels.
    void BuildMenu(shvi::ui::Menu& menu) {
        using shvi::ui::Page;
        static const char* const kTitles[] = {"Player", "Weapons", "Vehicle", "Spawn", "Teleport", "Time", "Weather", "World", "Misc"};
        static const char* const kHints[] = {"Health, wanted level, abilities, movement",
                                             "Ammo, weapon collections, equip",
                                             "The vehicle you are in: repair, handling, lights, doors",
                                             "Story characters, models, nearby entities",
                                             "Waypoint, slots, coordinates, no-clip",
                                             "Clock, presets, game speed",
                                             "Weather type, rain and wind",
                                             "Traffic, pedestrians, nearby actions, gravity",
                                             "Camera, screen effects, radio, logging"};
        Page* pages[static_cast<int>(Category::Count)] = {};
        for (int c = 0; c < static_cast<int>(Category::Count); ++c) pages[c] = &menu.AddPage(CategoryName(static_cast<Category>(c)));
        Page& set = menu.AddPage("SETTINGS");
        for (int c = 0; c < static_cast<int>(Category::Count); ++c) {
            int total = 0, usable = 0;
            for (auto& f : features_)
                if (static_cast<int>(f.cat) == c) { ++total; usable += Usable(f) ? 1 : 0; }
            char count[32];
            std::snprintf(count, sizeof(count), "%d/%d", usable, total);
            menu.Root().Submenu(kTitles[c], *pages[c]).Tag(count, kTagCount).Hint(kHints[c]);
        }
        menu.Root().Submenu("Settings", set).Hint("Experimental features, re-apply interval, status line");
        for (int c = 0; c < static_cast<int>(Category::Count); ++c)
        for (const auto& entry : Ordered(static_cast<Category>(c))) {
            Page& p = *pages[c];
            if (entry.first) p.Section(entry.first);
            Feature* fp = entry.second;
            Feature& f = *fp;
            switch (f.kind) {
                case Kind::Action: p.Button(f.label, [this, fp] { Activate(*fp); }); break;
                case Kind::Toggle: p.Toggle(f.label, &f.on, [this, fp] { Activate(*fp); }); break;
                case Kind::Int: p.Int(f.label, &f.i, f.imin, f.imax, f.istep, [this, fp] { Activate(*fp); }); break;
                case Kind::Float: p.Float(f.label, &f.f, f.fmin, f.fmax, f.fstep, 2, [this, fp] { Activate(*fp); }); break;
                case Kind::Choice: p.Choice(f.label, &f.i, f.options, [this, fp] { Activate(*fp); }); break;
            }
            std::string tag = Tag(f);
            if (!tag.empty()) p.Tag(tag, TagColor(f));
            p.Hint(Hint(f)).Dim(!Usable(f));
        }
        Page& spawn = *pages[static_cast<int>(Category::Spawn)];
        spawn.Section("By name");
        vehicleRows_.clear();
        AddModelPages(menu, spawn, "Peds by name", "Every known ped model, grouped by name prefix", kPedModels, "spawn.ped");
        AddModelPages(menu, spawn, "Vehicles by name", "Every vehicle model, grouped by class", kVehicleModels, "spawn.vehicle");
        set.Toggle("Allow experimental features", &settings.allowExperimental)
            .Hint("Runs features whose natives or arguments are not confirmed yet")
            .Int("Re-apply interval (ms)", &settings.reapplyMs, 100, 5000, 50)
            .Hint("How often held toggles are applied again")
            .Toggle("Status line", &settings.showStatus)
            .Hint("Position, heading and speed at the top left")
            .Button("Log feature availability", [this] { LogAvailability(); })
            .Hint("Writes every feature's state to shvi.log");
    }

    // A page per group of a model table, under one row of `parent`. Selecting a model spawns it ahead of the
    // player through `featureId`, so that feature's gating applies. The footer shows the name and its joaat.
    template <std::size_t N>
    void AddModelPages(shvi::ui::Menu& menu, shvi::ui::Page& parent, const char* title, const char* hint,
                       const ModelName (&table)[N], const char* featureId) {
        Feature* f = Find(featureId);
        const bool usable = f && Usable(*f);
        std::vector<const ModelName*> rows;
        for (const ModelName& m : table) rows.push_back(&m);
        auto text = [](const ModelName* m) { return std::string_view(m->label ? m->label : m->name); };
        auto last = [](const ModelName* m) { return std::strcmp(m->group, "other") == 0; };
        std::sort(rows.begin(), rows.end(), [&](const ModelName* a, const ModelName* b) {
            if (last(a) != last(b)) return last(b);
            int g = std::strcmp(a->group, b->group);
            return g ? g < 0 : text(a) < text(b);
        });
        char buf[128];
        shvi::ui::Page& top = menu.AddPage(title);
        std::snprintf(buf, sizeof(buf), "%zu", rows.size());
        parent.Submenu(title, top).Tag(buf, kTagCount).Hint(usable || !f ? hint : Hint(*f)).Dim(!usable);
        for (std::size_t i = 0; i < rows.size();) {
            std::size_t end = i;
            while (end < rows.size() && !std::strcmp(rows[end]->group, rows[i]->group)) ++end;
            shvi::ui::Page& page = menu.AddPage(rows[i]->group);
            std::snprintf(buf, sizeof(buf), "%zu", end - i);
            top.Submenu(rows[i]->group, page).Tag(buf, kTagCount).Hint(std::string(rows[i]->name) + " ... " + rows[end - 1]->name).Dim(!usable);
            for (; i < end; ++i) {
                const ModelKey key = rows[i]->key;
                std::snprintf(buf, sizeof(buf), "%s  joaat 0x%08X", rows[i]->name, rows[i]->hash);
                page.Button(std::string(text(rows[i])), [this, featureId, key] { SpawnModel(featureId, key); }).Hint(buf).Dim(!usable);
                if (!std::strcmp(featureId, "spawn.vehicle")) vehicleRows_.emplace_back(buf, key);
            }
        }
    }

    void LogAvailability() {
        int n = 0, ok = 0, exp = 0;
        for (auto& f : features_) {
            ++n;
            ok += f.available ? 1 : 0;
            exp += (f.available && f.experimental) ? 1 : 0;
            char line[512];
            std::snprintf(line, sizeof(line), "trainer: %-28s %s%s%s%s", f.id.c_str(), f.available ? "ok" : "n/a",
                          f.experimental ? " experimental" : "", f.available ? " weakest=" : " missing=",
                          f.available ? ConfName(f.weakest) : f.missing.c_str());
            Log(line);
        }
        char sum[128];
        std::snprintf(sum, sizeof(sum), "trainer: %d features, %d available, %d of them experimental", n, ok, exp);
        Log(sum);
    }

    static void Log(const std::string& s) {
        if (shvi::api() && shvi::api()->log) shvi::api()->log(s.c_str());
    }

private:
    // ---------------------------------------------------------------- registration
    Feature& Make(Category cat, Kind kind, const char* id, const char* label, std::vector<const char*> needs) {
        Feature f;
        f.cat = cat;
        f.kind = kind;
        f.id = id;
        f.label = label;
        f.needs = std::move(needs);
        features_.push_back(std::move(f));
        return features_.back();
    }
    Feature& Action(Category c, const char* id, const char* label, std::vector<const char*> needs,
                    std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Action, id, label, std::move(needs));
        f.run = std::move(run);
        return f;
    }
    Feature& Toggle(Category c, const char* id, const char* label, std::vector<const char*> needs, Hold hold,
                    std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Toggle, id, label, std::move(needs));
        f.hold = hold;
        f.run = std::move(run);
        return f;
    }
    Feature& Int(Category c, const char* id, const char* label, std::vector<const char*> needs, int v, int mn, int mx,
                 int step, std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Int, id, label, std::move(needs));
        f.i = v; f.imin = mn; f.imax = mx; f.istep = step;
        f.run = std::move(run);
        return f;
    }
    Feature& Float(Category c, const char* id, const char* label, std::vector<const char*> needs, float v, float mn,
                   float mx, float step, std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Float, id, label, std::move(needs));
        f.f = v; f.fmin = mn; f.fmax = mx; f.fstep = step;
        f.run = std::move(run);
        return f;
    }
    template <std::size_t N>
    Feature& Choice(Category c, const char* id, const char* label, std::vector<const char*> needs, const HashName (&tbl)[N],
                    std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Choice, id, label, std::move(needs));
        for (const auto& h : tbl)
            if (h.hash) f.options.emplace_back(h.name);
        if (f.options.empty()) f.options.emplace_back("(none)");
        f.run = std::move(run);
        return f;
    }
    Feature& ChoiceList(Category c, const char* id, const char* label, std::vector<const char*> needs,
                        std::vector<std::string> options, std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Choice, id, label, std::move(needs));
        f.options = std::move(options);
        f.run = std::move(run);
        return f;
    }
    template <std::size_t N>
    static std::uint32_t HashAt(const HashName (&tbl)[N], int index) {
        int k = 0;
        for (const auto& h : tbl)
            if (h.hash && k++ == index) return h.hash;
        return 0;
    }

    // Entities of one kind around the player, nearest first.
    static std::vector<Ref> Nearby(const Ctx& c, std::uint32_t kind, float radius, bool skipOwn) {
        std::vector<Ref> buf(512);
        int n = shvi::world_get_all(kind, buf.data(), static_cast<int>(buf.size()));
        if (n < 0) n = 0;
        buf.resize(static_cast<std::size_t>(std::min<int>(n, static_cast<int>(buf.size()))));
        Vec3 me = A::GET_ENTITY_COORDS(c.ped, true);
        std::vector<std::pair<float, Ref>> out;
        for (const Ref& r : buf) {
            if (!Valid(r) || (skipOwn && (Same(r, c.ped) || Same(r, c.veh)))) continue;
            float d = Dist2(A::GET_ENTITY_COORDS(r, false), me);
            if (d <= radius * radius) out.emplace_back(d, r);
        }
        std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        std::vector<Ref> refs;
        for (auto& p : out) refs.push_back(p.second);
        return refs;
    }

    static void MoveTo(const Ctx& c, const Vec3& p) {
        // SET_ENTITY_COORDS(entity, pos, 4 flags, float): layout verified. With the first flag false the engine
        // ends a ped's tasks on each call (0x145C30320 sets bit 0x10 from it, 0x141CAAD90 tears the tasks down
        // without). Repeated quickly that faulted inside the game's task teardown and the game ended: at the
        // third launch, seconds into a second no-clip session, and at the tenth teleport of two a second
        // (2026-12-06). True keeps the tasks, and the ped still lands where it is sent.
        A::SET_ENTITY_COORDS(c.Target(), p, true, false, false, false, -1.0f);
    }
    static void MoveKeepingTasks(const Ctx& c, const Vec3& p) { MoveTo(c, p); }

    static void RefillAmmo(const Ref& ped) {
        A::_REFILL_AMMO_IN_CURRENT_PED_WEAPON(ped);
        for (const HashName& a : kAmmoTypes)
            if (a.hash) A::SET_PED_AMMO_BY_TYPE(ped, a.hash, 9999, 0u);
    }
    static constexpr int kVitals = 6;  // the engine accepts index 0..5
    static void RestoreVitals(const Ref& ped) {
        for (int i = 0; i < kVitals; ++i) {
            float mx = A::VI_GET_PED_VITAL_MAX(ped, i);
            if (mx > 0.0f) A::VI_SET_PED_VITAL(ped, mx, i);
        }
    }
    // The 48-byte item block, as the engine reads it (0x14192DA80): item hash +0x10, count mode +0x18
    // (0 = count times the item's standard amount, 1 = count as given, 2 = the engine's own amount, which is
    // what scripts pass with count -1), count +0x1C, reason hash +0x24 (0xE4DF46D5 in scripts), flag +0x28.
    // Then the cancellation token (none) and the Task type.
    // The native builds its task from a type of the calling script program, so it is not called directly
    // (runs 8 and 9 crashed the game). It goes through the host's native task call (ABI 1.9), which runs it
    // from a script wrapper with the closed Task type the game's own callers pass (type hash below, read from
    // lib_C3607FD5). The task is pinned for a few seconds: the native holds it weakly, and the request dies
    // with a reclaimed task (as with entity creation).
    static constexpr std::uint64_t kGiveItemTask = 0x8DD851918FCDCCA4ull;
    struct GivePin { std::uint64_t pin = 0; std::uint32_t until = 0; std::uint64_t task = 0; };
    std::vector<GivePin> givePins_;
    void GiveItem(const Ref& ped, std::uint32_t item, int count) {
        if (!nativeTask_ || !pinScript_ || !unpinScript_) { Log("trainer: item give needs native tasks and task pins (ABI 1.9)"); return; }
        std::uint64_t a[9] = {};
        a[0] = ped.lo;
        a[1] = ped.hi;
        a[4] = item;
        // One: exactly what scripts pass (the engine's own amount). More: that many times the standard amount.
        a[5] = count <= 1 ? (2ull | (0xFFFFFFFFull << 32)) : (static_cast<std::uint64_t>(static_cast<std::uint32_t>(count)) << 32);
        a[6] = 0xE4DF46D5ull << 32;
        a[7] = 1;
        std::uint64_t task = 0;
        const int rc = nativeTask_(shvi::sdk::EngineHash("VI_GIVE_ITEM_TO_PED_ASYNC"), kGiveItemTask, a, 9, &task);
        // Task state 3 is a running request; 5 at return means the engine refused it at once (the ped cannot
        // take this item, as with 10 of the 22 listed hashes in the 2026-12-06 run).
        std::uint64_t q[4] = {};
        const int state = rc == SHVI_OK && task && ReadWordsAt(task, q, 4) ? static_cast<int>((q[2] >> 16) & 0xFF) : -1;
        char m[160];
        std::snprintf(m, sizeof(m), "trainer: item give 0x%08X -> status %d, task 0x%llX, %s", item, rc, static_cast<unsigned long long>(task),
                      state == 5 ? "refused at once" : state == 3 ? "accepted" : "state unknown");
        Log(m);
        if (rc != SHVI_OK || !task) return;
        std::uint64_t pin = 0;
        if (pinScript_(task, &pin) == SHVI_OK && pin) givePins_.push_back({pin, ctx_.nowMs + 5000, task});
    }
    int gravityLevel_ = 0;
    bool gravityRestore_ = false;
    // Each vehicle is told once per change; new vehicles are picked up twice a second. A vehicle at rest keeps
    // its state until it next moves (a car left hanging stayed up for 9 s after the switch back), so there are
    // no levels between.
    std::vector<Ref> gravityTold_;
    bool gravityOn_ = true;
    std::uint32_t gravityScanMs_ = 0;
    void StepGravity() {
        if ((gravityLevel_ == 0 && !gravityRestore_) || !Valid(ctx_.ped)) return;
        const bool on = gravityLevel_ == 0;
        const bool changed = on != gravityOn_ || gravityRestore_;
        if (!changed && ctx_.nowMs - gravityScanMs_ < 500) return;
        gravityScanMs_ = ctx_.nowMs;
        if (changed) gravityTold_.clear();
        gravityOn_ = on;
        gravityRestore_ = false;
        // The player's own vehicle by its own handle too, in case the entity list leaves it out.
        std::vector<Ref> all = Nearby(ctx_, SHVI_ENTITY_VEHICLE, 150.0f, false);
        if (ctx_.inVehicle && Valid(ctx_.veh)) all.push_back(ctx_.veh);
        for (Ref v : all) {
            bool told = false;
            for (const Ref& t : gravityTold_) told = told || Same(t, v);
            if (told) continue;
            A::SET_VEHICLE_GRAVITY(v, on);
            gravityTold_.push_back(v);
        }
        if (gravityLevel_ == 0) gravityTold_.clear();
    }
    void StepGivePins() {
        for (std::size_t i = 0; i < givePins_.size();) {
            if (ctx_.nowMs < givePins_[i].until) { ++i; continue; }
            unpinScript_(givePins_[i].pin);
            givePins_.erase(givePins_.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
    Vec3 Ahead(const Ctx& c) {
        return Add(A::GET_ENTITY_COORDS(c.ped, true), Mul(A::GET_ENTITY_FORWARD_VECTOR(c.ped), Find("spawn.distance")->f));
    }
    std::string M(ModelKey key) const { return names_.Describe(key); }  // a model in a log line: its name, when known
    // One request by model key, through the feature that owns that kind of spawn (so its gating applies).
    bool SpawnModel(const char* featureId, ModelKey key) {
        Feature* f = Find(featureId);
        if (!f) return false;
        if (!key) { Log("trainer: no such model"); return false; }
        if (!Usable(*f)) {
            Log(f->blocked ? "blocked: " + f->label + " (" + f->blocked + ")"
                : f->available ? "locked (experimental natives are off): " + f->label
                               : "not available: " + f->label + " needs " + f->missing);
            return false;
        }
        if (!Valid(ctx_.ped)) return false;
        Notify("Spawning " + M(key));
        if (f->id == "spawn.vehicle") SpawnVehicle(ctx_, key);
        else if (f->id == "spawn.object") SpawnObject(ctx_, key);
        else SpawnPed(ctx_, key);
        return true;
    }
    bool SpawnHash(const char* featureId, std::uint32_t joaat) {
        ModelKey key = names_.Key(joaat);
        if (!key) {
            char b[160];
            std::snprintf(b, sizeof(b), "trainer: no model name is known for joaat 0x%08X (add the name to shvi\\trainer_names.txt)", joaat);
            Log(b);
        }
        return key && SpawnModel(featureId, key);
    }
    void SetPlayerModel(ModelKey model) {
        using shvi::invoke;
        using shvi::sdk::EngineHash;
        if (!model || !ModelQuery("IS_MODEL_VALID", model)) { Log("trainer: model not valid: " + M(model)); return; }
        invoke<void>(EngineHash("REQUEST_MODEL"), model, false);
        for (int i = 0; i < 200 && !ModelQuery("HAS_MODEL_LOADED", model); ++i) shvi::wait(0);
        if (ModelQuery("HAS_MODEL_LOADED", model)) {
            invoke<void>(EngineHash("SET_PLAYER_MODEL"), A::GET_PLAYER_INDEX(), model, false);
            Notify("Player model: " + M(model));
        } else Log("trainer: model did not load: " + M(model));
        invoke<void>(EngineHash("SET_MODEL_AS_NO_LONGER_NEEDED"), model);
    }
    // Free camera (VI-Patch "Freecam" writes the camera frame from a code hook; this is a script camera instead).
    // Look and move come from the game's own controls, W/S (the no-clip keys) also move. The player is frozen.
    struct Freecam {
        bool on = false;
        std::int32_t cam = 0;
        Vec3 pos{}, rot{};  // rot as GET_GAMEPLAY_CAM_ROT(2) gives it: x pitch, z yaw
        Ref frozen{};
    };
    Freecam freecam_;
    void StepFreecam(Ctx& c, Feature& f) {
        constexpr std::uint32_t kScriptedCamera = 0x019286A9u;  // default_scripted_camera, what scripts pass to CREATE_CAMERA
        constexpr std::uint32_t kLookLR = 0xA987235Fu, kLookUD = 0xD2047988u, kMoveLR = 0x4D8FB4C1u, kMoveUD = 0xFDA83190u;  // INPUT_*
        if (!f.on) {
            if (!freecam_.on) return;
            A::RENDER_SCRIPT_CAMS(false, false, 0, true, false, 0);
            A::FREEZE_ENTITY_POSITION(freecam_.frozen, false);
            const auto cam = freecam_.cam;
            freecam_ = Freecam{};
            OnOwnerTick([cam](Ctx&) { A::DESTROY_CAM(cam, false); });  // a camera belongs to the script that made it
            return;
        }
        if (!freecam_.on) {
            // CREATE_CAMERA registers the camera with the running script: after a script that owns nothing it
            // faulted (2026-12-06). Wait for a tick that has one; this runs again every frame until then.
            if (ownerTick_() != SHVI_OK) return;
            freecam_.cam = A::CREATE_CAMERA(kScriptedCamera, true);
            if (!freecam_.cam) { Log("trainer: free camera: no camera was created"); f.on = false; return; }
            freecam_.on = true;
            freecam_.pos = A::GET_GAMEPLAY_CAM_COORD();
            freecam_.rot = A::GET_GAMEPLAY_CAM_ROT(2);
            Feature* fov = Find("misc.freecamfov");
            fov->f = std::clamp(A::GET_GAMEPLAY_CAM_FOV(), fov->fmin, fov->fmax);
            freecam_.frozen = c.Target();
            A::FREEZE_ENTITY_POSITION(freecam_.frozen, true);
            A::SET_CAM_ACTIVE(freecam_.cam, true);
            A::RENDER_SCRIPT_CAMS(true, false, 0, true, false, 0);
        } else {  // the frame that creates the camera only places it
            freecam_.rot.z -= A::GET_CONTROL_NORMAL(0, kLookLR) * 90.0f * c.dt;
            freecam_.rot.x = std::clamp(freecam_.rot.x - A::GET_CONTROL_NORMAL(0, kLookUD) * 90.0f * c.dt, -89.0f, 89.0f);
            const float yaw = freecam_.rot.z * kDegToRad, pitch = freecam_.rot.x * kDegToRad;
            const Vec3 forward = V(-std::sin(yaw) * std::cos(pitch), std::cos(yaw) * std::cos(pitch), std::sin(pitch));
            const Vec3 right = V(std::cos(yaw), std::sin(yaw), 0.0f);
            const float step = Find("misc.freecamspeed")->f * c.dt;
            freecam_.pos = Add(freecam_.pos, Mul(forward, (noclipInput_ - A::GET_CONTROL_NORMAL(0, kMoveUD)) * step));
            freecam_.pos = Add(freecam_.pos, Mul(right, A::GET_CONTROL_NORMAL(0, kMoveLR) * step));
        }
        A::SET_CAM_COORD(freecam_.cam, freecam_.pos, false);
        A::SET_CAM_ROT(freecam_.cam, freecam_.rot, 2, false);
        A::SET_CAM_FOV(freecam_.cam, Find("misc.freecamfov")->f);
    }
    // VI-Patch "Color filter", the presets that are timecycle modifiers of the game (its own four are parameter
    // lists written into game memory: no native does that). Modifier names from ragetools/vi-data timecycles.json.
    struct ColourFilter { const char* label; const char* modifier; };
    static constexpr ColourFilter kColourFilters[] = {
        {"Off", nullptr},
        {"Vice Neon", "MISSION_Prolgue_intro19"},
        {"Miami Pink", "TC_MOD_Volume_Test"},
        {"Golden Hour", "MISSION_Prolgue_intro24"},
        {"Synthwave", "MISSION_Prolgue_intro18"},
        {"Noir", "Game_MeditationEndFail_Dark"},
        {"Old Film", "Overlay_DroneDesat"},
        {"Night Vision", "EquipmentNightVision_Dark"},
    };
    void ApplyColourFilter() {
        const int i = std::clamp(Find("misc.filter")->i, 0, static_cast<int>(std::size(kColourFilters)) - 1);
        if (!kColourFilters[i].modifier) { A::CLEAR_TIMECYCLE_MODIFIER(); return; }
        A::SET_TRANSITION_TIMECYCLE_MODIFIER(static_cast<std::int32_t>(HashName32(kColourFilters[i].modifier)), 0.0f);
        A::SET_TIMECYCLE_MODIFIER_STRENGTH(Find("misc.tcstrength")->f);
    }
    // A story character's name from its hash (kCharacters: player_jason, player_lucia, ...), or "other".
    static const char* CharacterName(std::uint32_t hash) {
        for (const HashName& c : kCharacters)
            if (c.hash == hash) return c.name;
        return "other";
    }
    static constexpr std::uint32_t kWeatherSunny = 0x614A1F91u, kWeatherThunderstorm = 0x7C1C4A13u, kWeatherHurricane = 0x320D0951u;
    static void SetWeatherNow(std::uint32_t type) { A::SET_WEATHER_TYPE(type, true, true, false, 0.0f, false, true); }
    static std::uint32_t WeatherAt(int index) {
        return index >= 0 && index < static_cast<int>(std::size(kWeatherList)) ? kWeatherList[index].hash : 0;
    }
    std::uint32_t weatherCycleNext_ = 0;
    ModelKey SelectedModel() {
        Feature* m = Find("spawn.model");
        if (models_.empty() || m->i < 0 || m->i >= static_cast<int>(models_.size())) return 0;
        return models_[static_cast<std::size_t>(m->i)];
    }
    // The 12-cell block exactly as the game's own initializer (native.func_00D151) and its caller leave it:
    // model +0x00, -1 +0x1C, position +0x20, heading +0x30, byte +0x3A = 1, byte +0x45 = 1, -1.0f +0x54.
    void SpawnVehicle(const Ctx& c, ModelKey model) {
        if (!model) { Log("trainer: no model selected"); return; }
        Vec3 p = Ahead(c);
        std::uint64_t b[12] = {};
        b[0] = model;
        b[3] = 0xFFFFFFFFull << 32;
        b[4] = PackXY(p);
        b[5] = shvi_f2u(p.z);
        b[6] = shvi_f2u(A::GET_ENTITY_HEADING(c.ped));
        b[7] = 1ull << 16;
        b[8] = 1ull << 40;
        b[10] = static_cast<std::uint64_t>(shvi_f2u(-1.0f)) << 32;
        // Unpinned, the task is reclaimed within frames and the request dies with it: no call without the pin.
        if (!shvi::api() || !SHVI_API_HAS(shvi::api(), script_object_pin) || !SHVI_API_HAS(shvi::api(), script_object_unpin) ||
            !shvi::api()->script_object_pin || !shvi::api()->script_object_unpin) {
            Log("trainer: vehicle creation needs task pin support (ABI 1.7)");
            retry_.active = false;
            return;
        }
        std::uint64_t args[13] = {};
        std::copy(std::begin(b), std::end(b), args);
        StartSpawnWatch(SHVI_ENTITY_VEHICLE, model, p);
        std::uint64_t task = 0;
        const int rc = callScript_(kNativeModule, kCreateVehicleWrapper, args, 13, &task, 1);
        LogScriptCall("vehicle creation", model, rc, task);
        watch_.task = rc == SHVI_OK ? task : 0;
        if (!watch_.task) { retry_.active = false; EndWatch(); return; }
        if (FailedAtOnce(watch_.task)) { ScheduleRetry(SHVI_ENTITY_VEHICLE, model); return; }
        retry_.active = false;
        PinWatchedTask();
        if (!watch_.pin) {
            Log("trainer: vehicle task could not be pinned; no further attempt will be made");
            EndWatch();
        }
    }
    // Peds and objects are created through the game's own script wrappers in module "native"
    // (program 0x48391B87), which pass a valid Task<T> type themselves:
    //   func_018247(model, pos (2 cells), heading, 3 flags, 2 cells, int, flag, 2 cells) -> task   (ped)
    //   func_01BE38(model, pos (2 cells), 2 flags, 1 cell, 2 flags, int, cancellation token) -> task (object)
    // The offsets are for build 1794606036. The flags' meaning is not known; they are left false.
    // The vehicle native has no wrapper in the game's scripts: the core builds one from the ped wrapper and
    // runs it for this sentinel offset (docs/TRAINER.md, section 5).
    static constexpr std::uint32_t kNativeModule = 0x48391B87u, kCreatePedWrapper = 0x18247u, kCreateObjectWrapper = 0x1BE38u,
                                   kCreateVehicleWrapper = 0xFFFFFF01u;
    void LogScriptCall(const char* what, ModelKey model, int rc, std::uint64_t task) {
        char m[224];
        std::snprintf(m, sizeof(m), "trainer: %s %s -> status %d, task 0x%llX", what, M(model).c_str(), rc, static_cast<unsigned long long>(task));
        Log(m);
        if (rc == SHVI_OK && task) DumpTask(task, "at return");
    }
    static void BumpWord(std::uint64_t at) { guarded::Bump16(static_cast<std::uintptr_t>(at)); }
    static bool ReadWordsAt(std::uint64_t at, std::uint64_t* q, int n) {
        return guarded::Copy(q, static_cast<std::uintptr_t>(at), static_cast<std::size_t>(n) * 8);
    }
    void DumpTask(std::uint64_t task, const char* when) {  // the 24-byte object header sits before the reference
        std::uint64_t q[12] = {};
        char d[360];
        if (!ReadWordsAt(task - 0x20, q, 12)) { Log("trainer: task unreadable"); return; }
        std::snprintf(d, sizeof(d), "trainer: task %s -0x20 %llX %llX %llX %llX | +0x00 %llX %llX %llX %llX | +0x20 %llX %llX %llX %llX", when,
                      (unsigned long long)q[0], (unsigned long long)q[1], (unsigned long long)q[2], (unsigned long long)q[3],
                      (unsigned long long)q[4], (unsigned long long)q[5], (unsigned long long)q[6], (unsigned long long)q[7],
                      (unsigned long long)q[8], (unsigned long long)q[9], (unsigned long long)q[10], (unsigned long long)q[11]);
        Log(d);
    }
    // After a creation request: look for a new entity of that model near the requested point, for 90 s.
    struct CollectionScan {
        bool active = false;
        int index = -1, best = -1, bestCount = -1;
        std::uint32_t next = 0;
    };
    CollectionScan scan_;
    int CountListedWeapons(const Ref& ped) {
        int n = 0;
        for (const HashName& w : kWeapons) n += A::HAS_PED_GOT_WEAPON(ped, w.hash, 0, false) ? 1 : 0;
        return n;
    }
    void StepCollectionScan() {
        if (!scan_.active || ctx_.nowMs < scan_.next || !Valid(ctx_.ped)) return;
        const int total = static_cast<int>(std::size(kWeaponCollections));
        char b[160];
        if (scan_.index >= 0 && scan_.index < total) {  // result of the collection applied last time
            int n = CountListedWeapons(ctx_.ped);
            std::snprintf(b, sizeof(b), "trainer: collection %d %s (0x%08X): %d listed weapons", scan_.index, kWeaponCollections[scan_.index].name,
                          kWeaponCollections[scan_.index].hash, n);
            Log(b);
            if (n > scan_.bestCount) { scan_.bestCount = n; scan_.best = scan_.index; }
        }
        ++scan_.index;
        while (scan_.index < total && kWeaponCollections[scan_.index].hash == 0x066532DDu) ++scan_.index;  // the type constant, not a collection
        if (scan_.index < total) {
            A::_GIVE_WEAPON_COLLECTION_TO_PED(ctx_.ped, kWeaponCollections[scan_.index].hash, 0x066532DDu);
            scan_.next = ctx_.nowMs + 5000;  // the weapons arrive some seconds after the call (0.5 s read nothing, run 48)
            return;
        }
        scan_.active = false;
        if (scan_.best >= 0) {
            A::_GIVE_WEAPON_COLLECTION_TO_PED(ctx_.ped, kWeaponCollections[scan_.best].hash, 0x066532DDu);
            std::snprintf(b, sizeof(b), "trainer: largest collection is %d %s with %d listed weapons; applied", scan_.best,
                          kWeaponCollections[scan_.best].name, scan_.bestCount);
            Log(b);
        }
    }
    struct SpawnWatch {
        bool active = false;
        std::uint32_t kind = 0;
        ModelKey model = 0;
        std::uint32_t until = 0, next = 0;
        Vec3 pos{};
        int before = 0;
        std::uint64_t task = 0;  // the Task the wrapper returned; scripts read its result at +0x28 (native.func_00F428)
        std::uint64_t pin = 0;   // ABI 1.7 pin that keeps the task alive while it is watched
        std::vector<Ref> known;  // every entity of that kind that existed before the request
        int newLogged = 0;
        int dumps = 0, changes = 0;
        std::uint64_t last[12] = {};
    };
    static bool ReadTaskWords(std::uint64_t task, std::uint64_t* q) {
        return guarded::Copy(q, static_cast<std::uintptr_t>(task), 64);
    }
    // The task is a script object we do not own; it may be gone. Read it under SEH.
    static bool ReadTaskResult(std::uint64_t task, Ref* out) {
        return guarded::Copy(out, static_cast<std::uintptr_t>(task) + 0x28, sizeof(Ref));
    }
    SpawnWatch watch_;
    Ref lastSpawned_{};
    Ref lastCharacter_{};
    int CountModelNear(std::uint32_t kind, ModelKey model, const Vec3& pos, float radius) {
        if (!exists_("GET_ENTITY_MODEL") || !exists_("GET_ENTITY_COORDS")) return -1;
        std::vector<Ref> buf(512);
        int n = shvi::world_get_all(kind, buf.data(), static_cast<int>(buf.size()));
        int hits = 0;
        for (int i = 0; i < n && i < static_cast<int>(buf.size()); ++i) {
            const Ref& r = buf[static_cast<std::size_t>(i)];
            if (!Valid(r) || ModelOf(r) != model) continue;
            if (Dist2(A::GET_ENTITY_COORDS(r, false), pos) <= radius * radius) ++hits;
        }
        return hits;
    }
    void StartSpawnWatch(std::uint32_t kind, ModelKey model, const Vec3& pos) {
        if (watch_.active) EndWatch();
        watch_ = SpawnWatch{true, kind, model, ctx_.nowMs + 90000, ctx_.nowMs + 1000, pos, CountModelNear(kind, model, pos, 30.0f)};
        watch_.known.resize(1024);
        int n = shvi::world_get_all(kind, watch_.known.data(), 1024);
        watch_.known.resize(static_cast<std::size_t>(n < 0 ? 0 : (n > 1024 ? 1024 : n)));
    }
    // Any entity of the watched kind that did not exist before the request, wherever it is.
    void LogNewEntities() {
        if (!watch_.active || watch_.newLogged >= 12) return;
        std::vector<Ref> all(1024);
        int n = shvi::world_get_all(watch_.kind, all.data(), static_cast<int>(all.size()));
        for (int i = 0; i < n && i < static_cast<int>(all.size()); ++i) {
            const Ref& r = all[static_cast<std::size_t>(i)];
            if (!Valid(r)) continue;
            bool old = false;
            for (const Ref& k : watch_.known)
                if (k.lo == r.lo && k.hi == r.hi) { old = true; break; }
            if (old) continue;
            watch_.known.push_back(r);
            ModelKey mdl = ModelOf(r);
            if (mdl != watch_.model) continue;  // ambient entities come and go; only our model matters
            Vec3 at = A::GET_ENTITY_COORDS(r, true);
            char b[288];
            std::snprintf(b, sizeof(b), "trainer: NEW entity with the requested model %s: %llX:%llX at %.1f %.1f %.1f (%.1f m from the request point)", M(mdl).c_str(),
                          (unsigned long long)r.lo, (unsigned long long)r.hi, at.x, at.y, at.z, std::sqrt(Dist2(at, watch_.pos)));
            Log(b);
            lastSpawned_ = r;
            ++watch_.newLogged;
        }
    }
    void CheckSpawnWatch() {
        LogNewEntities();
        if (watch_.active && watch_.task && watch_.changes < 14) {  // every tick: log the task whenever it changes
            std::uint64_t q[12] = {};
            if (ReadWordsAt(watch_.task - 0x20, q, 12) && std::memcmp(q, watch_.last, sizeof(q)) != 0) {
                std::memcpy(watch_.last, q, sizeof(q));
                ++watch_.changes;
                DumpTask(watch_.task, "changed");
                Ref made{q[9], q[10]};  // +0x28
                if (Valid(made)) {
                    char d[264];
                    Vec3 at = A::GET_ENTITY_COORDS(made, false);
                    std::snprintf(d, sizeof(d), "trainer: task result %llX:%llX, model %s, at %.1f %.1f %.1f", (unsigned long long)made.lo,
                                  (unsigned long long)made.hi, M(ModelOf(made)).c_str(), at.x, at.y, at.z);
                    Log(d);
                    lastSpawned_ = made;
                }
            }
        }
        if (!watch_.active || ctx_.nowMs < watch_.next) return;
        watch_.next = ctx_.nowMs + 1000;
        int now = CountModelNear(watch_.kind, watch_.model, watch_.pos, 30.0f);
        char m[264];
        Ref made{};
        if (watch_.task && ReadTaskResult(watch_.task, &made) && Valid(made)) {
            ModelKey mdl = ModelOf(made);
            Vec3 at = A::GET_ENTITY_COORDS(made, false);
            std::snprintf(m, sizeof(m), "trainer: spawn confirmed by the task: reference %llX:%llX, model %s, at %.1f %.1f %.1f",
                          static_cast<unsigned long long>(made.lo), static_cast<unsigned long long>(made.hi), M(mdl).c_str(), at.x, at.y, at.z);
            Log(m);
            lastSpawned_ = made;
            EndWatch();
            return;
        }
        if (watch_.task && (watch_.dumps < 3 || watch_.dumps % 10 == 0)) {
            DumpTask(watch_.task, "later");
            std::vector<Ref> all(512);
            char d[96];
            std::snprintf(d, sizeof(d), "trainer: %d entities of that kind in the world", shvi::world_get_all(watch_.kind, all.data(), 512));
            Log(d);
        }
        ++watch_.dumps;
        if (now > watch_.before) {
            std::snprintf(m, sizeof(m), "trainer: spawn confirmed: %d entit%s of model %s near the spawn point (was %d)", now, now == 1 ? "y" : "ies",
                          M(watch_.model).c_str(), watch_.before);
            Log(m);
            EndWatch();
        } else if (ctx_.nowMs >= watch_.until) {
            std::snprintf(m, sizeof(m), "trainer: spawn not seen after 90 s: %d of model %s near the spawn point (was %d)", now, M(watch_.model).c_str(), watch_.before);
            Log(m);
            EndWatch();
        }
    }
    void SpawnPed(const Ctx& c, ModelKey model) {
        if (!model) { Log("trainer: no model selected"); return; }
        Vec3 p = Ahead(c);
        // ABI 1.12: the core creates the ped, pins the task and waits for it. Needs a script fiber (the trainer runs in
        // one). A host without it answers UNSUPPORTED and the request goes through the script wrapper below.
        Ref made{};
        const int created = pedCreate_(model, p.x, p.y, p.z, A::GET_ENTITY_HEADING(c.ped), &made);
        if (created != SHVI_E_UNSUPPORTED) {
            char m[200];
            if (created == SHVI_OK && Valid(made)) {
                Vec3 at = A::GET_ENTITY_COORDS(made, false);
                std::snprintf(m, sizeof(m), "trainer: ped_create: reference %llX:%llX, model %s, at %.1f %.1f %.1f",
                              static_cast<unsigned long long>(made.lo), static_cast<unsigned long long>(made.hi), M(model).c_str(), at.x, at.y, at.z);
                lastSpawned_ = made;
            } else {
                std::snprintf(m, sizeof(m), "trainer: ped_create of %s failed: status %d (shvi.log has the reason)", M(model).c_str(), created);
            }
            Log(m);
            return;
        }
        StartSpawnWatch(SHVI_ENTITY_PED, model, p);
        std::uint64_t a[13] = {};
        a[0] = model;
        a[1] = PackXY(p);
        a[2] = shvi_f2u(p.z);
        a[3] = shvi_f2u(A::GET_ENTITY_HEADING(c.ped));
        a[6] = 1;   // the third flag and the one after the int are 1 where a shipped script calls the native
        a[10] = 1;  // directly (lib_C3607FD5 func_06F906); the two cells and the int between them stay 0
        std::uint64_t task = 0;
        int rc = callScript_(kNativeModule, kCreatePedWrapper, a, 13, &task, 1);
        if (rc == SHVI_E_NOT_READY) {  // no script instance on this tick's thread may own a ped: the core sends a tick that has one
            watch_.task = 0;
            if (!retry_.active || retry_.model != model || retry_.kind != SHVI_ENTITY_PED) retry_ = Retry{true, SHVI_ENTITY_PED, model, 0, 0};
            retry_.next = 0;
            if (++retry_.waits == 1) Log("trainer: ped creation waits for a script thread that may own a ped");
            if (retry_.waits > 600) {
                Log("trainer: no script thread that may own a ped in 600 ticks; giving up");
                retry_.active = false;
                EndWatch();
            }
            return;
        }
        LogScriptCall("ped creation", model, rc, task);
        watch_.task = rc == SHVI_OK ? task : 0;
        if (FailedAtOnce(watch_.task)) { ScheduleRetry(SHVI_ENTITY_PED, model); return; }
        retry_.active = false;
        PinWatchedTask();
    }
    // A creation that fails one of the engine's gates (0x14115B2F0: no script instance that may own entities on
    // this thread, model, pool) hands back a task that is already complete (status 5) with no entity. The owner
    // depends on the script thread the tick borrowed, so the same request on a later tick can pass.
    static bool FailedAtOnce(std::uint64_t task) {
        std::uint64_t q[4] = {};
        if (!task || !ReadWordsAt(task, q, 4)) return false;
        Ref made{};
        ReadTaskResult(task, &made);
        return ((q[2] >> 16) & 0xFF) == 5 && !Valid(made);
    }
    struct Retry {
        bool active = false;
        std::uint32_t kind = 0;  // SHVI_ENTITY_PED, _VEHICLE or _OBJECT
        ModelKey model = 0;
        int attempts = 0;
        std::uint32_t next = 0;
        int waits = 0;  // ticks the core answered "not ready" on
    };
    Retry retry_;
    PedCreateFn pedCreate_;
    // Natives that act for "the script that is running" (delete an entity, PAUSE_CLOCK) only work on a tick
    // that follows a game script which may own entities (ABI 1.10 script_owner_tick). Work that needs them runs
    // at once on such a tick; otherwise it waits here for the tick the core then sends.
    std::function<int()> ownerTick_;
    std::vector<std::function<void(Ctx&)>> ownerWork_;
    int ownerWaits_ = 0;
    void OnOwnerTick(std::function<void(Ctx&)> work) {
        if (ownerTick_() == SHVI_OK) { work(ctx_); return; }
        if (ownerWork_.empty()) ownerWaits_ = 0;
        ownerWork_.push_back(std::move(work));
    }
    void StepOwnerWork() {
        if (ownerWork_.empty()) return;
        if (ownerTick_() != SHVI_OK) {
            if (++ownerWaits_ > 600) {
                Log("trainer: no game script that may own entities ran in 600 ticks; the waiting action was dropped");
                ownerWork_.clear();
            }
            return;
        }
        auto work = std::move(ownerWork_);
        ownerWork_.clear();
        for (auto& w : work) w(ctx_);
    }
    // Deletes the entities of a kind around the player. The engine deletes only what the calling script owns:
    // SET_ENTITY_AS_MISSION_ENTITY (grab) hands the entity to it first. Both need the running script.
    void DeleteNearby(std::uint32_t kind, const char* what) {
        const float radius = Find("world.radius")->f;
        OnOwnerTick([this, kind, radius, what](Ctx& c) {
            if (!Valid(c.ped)) return;
            int n = 0;
            for (Ref e : Nearby(c, kind, radius, true)) {
                A::SET_ENTITY_AS_MISSION_ENTITY(e, true, true);
                if (kind == SHVI_ENTITY_PED) A::DELETE_PED(shvi_p2u(&e));  // takes the address of the reference and clears it
                else A::DELETE_VEHICLE(shvi_p2u(&e));
                ++n;
            }
            char b[96];
            std::snprintf(b, sizeof(b), "trainer: asked to delete %d %s within %.0f m", n, what, radius);
            Log(b);
        });
    }
    void ScheduleRetry(std::uint32_t kind, ModelKey model) {
        if (!retry_.active || retry_.model != model || retry_.kind != kind) retry_ = Retry{true, kind, model, 0, 0};
        if (++retry_.attempts > 30) {
            Log("trainer: creation still refused after 30 tries (model, position or no owning script on any thread)");
            retry_.active = false;
            EndWatch();
            return;
        }
        retry_.next = ctx_.nowMs + 100;
        watch_.task = 0;
        if (retry_.attempts == 1 || retry_.attempts % 10 == 0) {
            char m[128];
            std::snprintf(m, sizeof(m), "trainer: creation refused at once (try %d); trying again on a later tick", retry_.attempts);
            Log(m);
        }
    }
    void StepRetry() {
        if (!retry_.active || ctx_.nowMs < retry_.next || !Valid(ctx_.ped)) return;
        if (retry_.kind == SHVI_ENTITY_PED) SpawnPed(ctx_, retry_.model);
        else if (retry_.kind == SHVI_ENTITY_VEHICLE) SpawnVehicle(ctx_, retry_.model);
        else SpawnObject(ctx_, retry_.model);
    }
    // The async native registers its task under a weak handle, so the runtime reclaims it within frames and the
    // request dies with it (runs 18-22, 58). A strong, script-owned pin (ABI 1.7) keeps it until the watch ends.
    void PinWatchedTask() {
        if (!watch_.task) return;
        std::uint64_t pin = 0;
        int rc = pinScript_(watch_.task, &pin);
        watch_.pin = rc == SHVI_OK ? pin : 0;
        char m[128];
        std::snprintf(m, sizeof(m), "trainer: task 0x%llX pinned: status %d, pin %llu", static_cast<unsigned long long>(watch_.task), rc,
                      static_cast<unsigned long long>(pin));
        Log(m);
    }
    void EndWatch() {
        watch_.active = false;
        if (watch_.pin) {
            int rc = unpinScript_(watch_.pin);
            char m[96];
            std::snprintf(m, sizeof(m), "trainer: task unpinned: status %d", rc);
            Log(m);
            watch_.pin = 0;
        }
    }
    void SpawnObject(const Ctx& c, ModelKey model) {
        if (!model) { Log("trainer: no model selected"); return; }
        Vec3 p = Ahead(c);
        StartSpawnWatch(SHVI_ENTITY_OBJECT, model, p);
        std::uint64_t a[10] = {};
        a[0] = model;
        a[1] = PackXY(p);
        a[2] = shvi_f2u(p.z);
        std::uint64_t task = 0;
        int rc = callScript_(kNativeModule, kCreateObjectWrapper, a, 10, &task, 1);
        LogScriptCall("object creation", model, rc, task);
        watch_.task = rc == SHVI_OK ? task : 0;
        if (FailedAtOnce(watch_.task)) { ScheduleRetry(SHVI_ENTITY_OBJECT, model); return; }
        retry_.active = false;
        PinWatchedTask();
    }

    void FinishRegistration(const char* message) {
        registrationVehicle_ = {};
        Notify(message);
    }

    std::uint32_t GarageItemSerial(std::uint64_t inventory, const std::uint64_t* guid) {
        if (!guid[0] && !guid[1]) return 0;
        std::uint64_t item = 0, valid = 0, detail = 0;
        const std::uint64_t lookup[]{inventory, guid[0], guid[1], reinterpret_cast<std::uint64_t>(&item)};
        if (callScript_(0x08D17348u, 0x6F19F, lookup, 4, &valid, 1) != SHVI_OK ||
            !static_cast<std::uint32_t>(valid) || !item) return 0;
        if (callScript_(0x08D17348u, 0x2756B9, &item, 1, &detail, 1) != SHVI_OK || !detail) return 0;
        return shvi::invoke<std::uint32_t>(shvi::sdk::EngineHash("VI_GET_JASON_VEHICLE_ITEM_SERIAL"), detail);
    }

    bool EquippedVehicleSerial(std::uint64_t manager, std::uint64_t (&guid)[2], std::uint32_t& serial) {
        constexpr std::uint32_t playerJason = 0x072B3FF4u;
        alignas(16) std::uint64_t inventory = 0, ready = 0;
        const std::uint64_t lookup[]{manager, playerJason, reinterpret_cast<std::uint64_t>(&inventory), 0};
        if (callScript_(0x0E8E47D1u, 0x4C5B7, lookup, 4, &ready, 1) != SHVI_OK ||
            !static_cast<std::uint32_t>(ready) || !inventory) return false;
        if (callScript_(0x08D17348u, 0x6E0BD, &inventory, 1, guid, 2) != SHVI_OK) return false;
        serial = GarageItemSerial(inventory, guid);
        if (serial) return true;
        // After loading a save the cached GUID can still reference a demoted car.
        // Walk the same owned-item list the game uses when updating vehicle equipment.
        std::uint64_t list = 0, count = 0;
        const std::uint64_t owned[]{inventory, reinterpret_cast<std::uint64_t>(&list)};
        if (callScript_(0x08D17348u, 0x612CD5, owned, 2, &ready, 1) != SHVI_OK || !list ||
            callScript_(0xB6CB0CEBu, 0x81050, &list, 1, &count, 1) != SHVI_OK) return false;
        for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(count); ++i) {
            std::uint64_t row[8]{};
            const std::uint64_t index[]{list, i};
            if (callScript_(0xB6CB0CEBu, 0x810A2, index, 2, row, 8) != SHVI_OK) return false;
            serial = GarageItemSerial(inventory, row);
            if (serial) {
                guid[0] = row[0];
                guid[1] = row[1];
                return true;
            }
        }
        return !(guid[0] || guid[1]);  // An unreadable cached car is not an empty garage.
    }

    void StepRegistration() {
        constexpr std::uint32_t playerJason = 0x072B3FF4u;
        if (!registrationSent_ && (!Same(ctx_.veh, registrationVehicle_) ||
            A::VI_GET_PLAYER_CHARACTER_HASH(A::GET_PLAYER_INDEX()) != playerJason)) {
            FinishRegistration("Stay in the selected vehicle as Jason.");
            return;
        }
        if (ctx_.nowMs - registrationStart_ >= 10000) {
            FinishRegistration(registrationSent_ ? "Game did not confirm the personal vehicle swap."
                                                 : "Story vehicle service is unavailable.");
            return;
        }
        if (registrationSent_ && ctx_.nowMs - registrationChecked_ < 200) return;
        const auto manager = shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash("VI_GET_JASON_VEHICLE_SERVICE"));
        if (manager == 1) return;  // Wait for the main story VM.
        if (!manager) {
            if (!registrationSent_) FinishRegistration("Story vehicle service is unavailable.");
            return;
        }
        registrationChecked_ = ctx_.nowMs;
        // A car without a serial receives one during the game's registration.
        if (!registrationSerial_ && A::DOES_ENTITY_EXIST(registrationVehicle_))
            registrationSerial_ = static_cast<std::uint32_t>(A::DECOR_GET_INT(registrationVehicle_, 0x45EEBD7D));
        std::uint32_t equipped = 0;
        alignas(16) std::uint64_t guid[2]{};
        if (!EquippedVehicleSerial(manager, guid, equipped)) {
            if (!registrationSent_) FinishRegistration("Could not read Jason's equipped vehicle.");
            return;
        }
        const std::uint64_t lookup[]{manager, playerJason};
        std::uint64_t result = 0;
        if (callScript_(0x0E8E47D1u, 0x2373F9, lookup, 2, &result, 1) != SHVI_OK) {
            if (!registrationSent_) FinishRegistration("Could not read Jason's personal vehicle.");
            return;
        }
        const auto tracked = static_cast<std::uint32_t>(result);
        if (!registrationSent_) registrationPrevious_ = tracked;
        if (registrationSerial_ && registrationSerial_ != UINT32_MAX && registrationSerial_ == equipped) {
            if (tracked == equipped) {
                FinishRegistration(registrationSent_ ? "Jason's personal vehicle is now this vehicle."
                                                     : "This is already Jason's personal vehicle.");
                return;
            }
            if (registrationFinalized_ || (registrationSent_ && ctx_.nowMs - registrationGrant_ < 1000)) return;
            // The garage grant may finish before its story tracking callback.
            // Resume that callback with the actual equipped GUID, once, while
            // the same vehicle and original personal slot can still be verified.
            if (tracked && tracked != UINT32_MAX && tracked != registrationPrevious_) {
                FinishRegistration("Jason's personal vehicle changed during registration.");
                return;
            }
            if (A::VI_GET_PLAYER_CHARACTER_HASH(A::GET_PLAYER_INDEX()) != playerJason ||
                !A::DOES_ENTITY_EXIST(registrationVehicle_) ||
                static_cast<std::uint32_t>(A::DECOR_GET_INT(registrationVehicle_, 0x45EEBD7D)) != equipped) return;
            const auto previous = tracked == UINT32_MAX ? 0u : tracked;
            const std::uint64_t finish[]{manager, registrationVehicle_.lo, registrationVehicle_.hi, 1,
                                         equipped, guid[0], guid[1], previous, previous ? 1u : 0u};
            registrationFinalized_ = registrationSent_ = true;
            if (callScript_(0x0E8E47D1u, 0x3A1A82, finish, 9, nullptr, 0) != SHVI_OK)
                FinishRegistration("Game could not finish tracking the equipped vehicle.");
            return;
        }
        if (registrationSent_) return;
        registrationSent_ = true;
        registrationGrant_ = ctx_.nowMs;
        // Register through the same service as the shop, using the story grant cost.
        const std::uint64_t args[]{manager, registrationVehicle_.lo, registrationVehicle_.hi,
                                  0, 0, 0, 1, 0, 1, 1, 0, 0, 0, 0x8DDD3E99};
        if (callScript_(0x0E8E47D1u, 0x3B079C, args, 14, nullptr, 0) != SHVI_OK)
            FinishRegistration("Game refused the personal vehicle swap.");
    }

    void UpdateStatus() {
        if (!exists_("GET_ENTITY_COORDS")) return;
        Vec3 p = A::GET_ENTITY_COORDS(ctx_.Target(), true);
        float h = exists_("GET_ENTITY_HEADING") ? A::GET_ENTITY_HEADING(ctx_.Target()) : 0.0f;
        float s = exists_("GET_ENTITY_SPEED") ? A::GET_ENTITY_SPEED(ctx_.Target()) : 0.0f;
        char b[160];
        std::snprintf(b, sizeof(b), "X %.1f  Y %.1f  Z %.1f  H %.0f  %.0f km/h%s", p.x, p.y, p.z, h * kRadToDeg, s * 3.6f,
                      ctx_.inVehicle ? "  [vehicle]" : "");
        status_ = b;
    }

    void Register() {
        using C = Category;
        const Ref none{};

        // ============================================================ PLAYER
        Toggle(C::Player, "player.god", "Invincible", {"SET_ENTITY_INVINCIBLE"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_INVINCIBLE(c.ped, f.on); });
        // The game's own wrapper in module "native" (func_029143: character hash, cancellation token, three
        // flags) passes the Task type itself. Scripts call the native with the flags 0, 1, 0.
        { Feature& sf = Action(C::Player, "player.switchchar", "Switch to the other story character",
                               {"VI_SWITCH_PLAYER_CHARACTER_ASYNC", "VI_GET_PLAYER_CHARACTER_HASH", "GET_PLAYER_INDEX"}, [this](Ctx&, Feature&) {
              constexpr std::uint32_t jason = 0x072B3FF4u, lucia = 0xD058819Fu;
              const std::uint32_t now = static_cast<std::uint32_t>(A::VI_GET_PLAYER_CHARACTER_HASH(A::GET_PLAYER_INDEX()));
              const std::uint64_t a[5] = {now == jason ? lucia : jason, 0, 0, 1, 0};
              std::uint64_t task = 0;
              const int rc = callScript_(kNativeModule, 0x29143u, a, 5, &task, 1);
              char m[160];
              std::snprintf(m, sizeof(m), "trainer: character switch from 0x%08X to 0x%08X -> status %d, task 0x%llX", now,
                            static_cast<std::uint32_t>(a[0]), rc, static_cast<unsigned long long>(task));
              Log(m);
              std::uint64_t pin = 0;
              if (rc == SHVI_OK && task && pinScript_ && pinScript_(task, &pin) == SHVI_OK && pin) givePins_.push_back({pin, ctx_.nowMs + 30000, task});
          }); sf.scriptCall = true;
          sf.checked = "2026-12-07: Lucia to Jason and back; the character hash changed each time and the game kept running"; }
        // The second story character's ped exists all the time, parked off-world (seen in game, run 23).
        Action(C::Player, "player.bringsecond", "Bring the second character here", {"VI_GET_SECONDARY_PLAYER_PED", "SET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   Ref o = A::VI_GET_SECONDARY_PLAYER_PED();
                   if (!Valid(o) || (o.lo == c.ped.lo && o.hi == c.ped.hi)) { Log("trainer: no second character ped"); return; }
                   A::SET_ENTITY_COORDS(o, Ahead(c), true, false, false, false, -1.0f);
               })
            .checked = "2026-12-06: brought ahead of the player; teleport to the second character then put the player 1 m from that point";
        Action(C::Teleport, "teleport.tosecond", "Teleport to the second character", {"VI_GET_SECONDARY_PLAYER_PED", "GET_ENTITY_COORDS", "SET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   Ref o = A::VI_GET_SECONDARY_PLAYER_PED();
                   if (!Valid(o) || (o.lo == c.ped.lo && o.hi == c.ped.hi)) { Log("trainer: no second character ped"); return; }
                   Vec3 q = A::GET_ENTITY_COORDS(o, false);
                   if (q.z > 2000.0f) { Log("trainer: the second character is parked off-world; bring it here instead"); return; }
                   A::SET_ENTITY_COORDS(c.Target(), Vec3{q.x + 1.0f, q.y, q.z}, true, false, false, false, -1.0f);
               })
            .checked = "2026-12-06: after bringing the second character 6 m ahead, the player landed 1 m from that point";
        Action(C::Player, "player.heal", "Heal", {"SET_ENTITY_HEALTH", "GET_ENTITY_MAX_HEALTH"}, [none](Ctx& c, Feature&) {
            A::SET_ENTITY_HEALTH(c.ped, A::GET_ENTITY_MAX_HEALTH(c.ped, false), none, false, false);
        });
        Toggle(C::Player, "player.autoheal", "Keep health full", {"SET_ENTITY_HEALTH", "GET_ENTITY_MAX_HEALTH", "GET_ENTITY_HEALTH"},
               Hold::Interval, [none](Ctx& c, Feature& f) {
                   if (!f.on) return;
                   int mx = A::GET_ENTITY_MAX_HEALTH(c.ped, false);
                   if (A::GET_ENTITY_HEALTH(c.ped) < mx) A::SET_ENTITY_HEALTH(c.ped, mx, none, false, false);
               });
        // The vitals exist only where the game gives the ped that component: in free roam as Lucia all six read
        // -1 (2026-12-06) and these do nothing, by design (a maximum of -1 is skipped).
        Action(C::Player, "player.vitals", "Restore all vitals (health, armour, ...)", {"VI_SET_PED_VITAL", "VI_GET_PED_VITAL_MAX"},
               [](Ctx& c, Feature&) { RestoreVitals(c.ped); });
        Toggle(C::Player, "player.keepvitals", "Keep all vitals full", {"VI_SET_PED_VITAL", "VI_GET_PED_VITAL_MAX", "VI_GET_PED_VITAL"}, Hold::Interval,
               [](Ctx& c, Feature& f) {
                   if (!f.on) return;
                   for (int i = 0; i < kVitals; ++i) {
                       float mx = A::VI_GET_PED_VITAL_MAX(c.ped, i);
                       if (mx > 0.0f && A::VI_GET_PED_VITAL(c.ped, i) < mx) A::VI_SET_PED_VITAL(c.ped, mx, i);
                   }
               });
        Int(C::Player, "player.vitalindex", "Vital index", {}, 0, 0, kVitals - 1, 1, [](Ctx&, Feature&) {});
        Float(C::Player, "player.vitalvalue", "Set that vital (fraction of max)", {"VI_SET_PED_VITAL", "VI_GET_PED_VITAL_MAX"}, 1.0f, 0.0f, 1.0f, 0.1f,
              [this](Ctx& c, Feature& f) {
                  int i = Find("player.vitalindex")->i;
                  float mx = A::VI_GET_PED_VITAL_MAX(c.ped, i);
                  if (mx > 0.0f) A::VI_SET_PED_VITAL(c.ped, mx * f.f, i);
              });
        // The engine raises the maximum and stops at 200; it never lowers it. Lucia starts at 200 (nothing to
        // see), Jason at 180: 400 asked gave 200, 150 asked left 200 (2026-12-07).
        Action(C::Player, "player.maxhealth", "Raise max health to 200 (the game's limit) and heal", {"SET_PED_MAX_HEALTH", "SET_ENTITY_HEALTH"},
               [none](Ctx& c, Feature&) {
                   A::SET_PED_MAX_HEALTH(c.ped, 200);
                   A::SET_ENTITY_HEALTH(c.ped, 200, none, false, false);
               })
            .checked = "2026-12-07: as Jason the maximum went from 180 to 200";
        Float(C::Player, "player.regen", "Health recharge multiplier", {"SET_PLAYER_HEALTH_RECHARGE_MULTIPLIER", "GET_PLAYER_INDEX"},
              1.0f, 0.0f, 20.0f, 0.5f,
              [](Ctx&, Feature& f) { A::SET_PLAYER_HEALTH_RECHARGE_MULTIPLIER(A::GET_PLAYER_INDEX(), f.f); });
        Action(C::Player, "player.clearwanted", "Clear wanted level", {"CLEAR_PLAYER_WANTED_LEVEL"},
               [](Ctx& c, Feature&) { A::CLEAR_PLAYER_WANTED_LEVEL(c.ped); });
        Toggle(C::Player, "player.neverwanted", "Never wanted", {"CLEAR_PLAYER_WANTED_LEVEL", "SET_MAX_WANTED_LEVEL", "GET_PLAYER_WANTED_LEVEL"},
               Hold::Interval, [](Ctx& c, Feature& f) {
                   if (f.on) {
                       A::SET_MAX_WANTED_LEVEL(0);
                       if (A::GET_PLAYER_WANTED_LEVEL(c.ped) > 0) A::CLEAR_PLAYER_WANTED_LEVEL(c.ped);
                   } else {
                       A::SET_MAX_WANTED_LEVEL(5);  // the command clamps at 6; 5 is the stock story maximum
                   }
               });
        Int(C::Player, "player.setwanted", "Set wanted level", {"VI_RAISE_PLAYER_WANTED_LEVEL", "CLEAR_PLAYER_WANTED_LEVEL"}, 0, 0, 5, 1,
            [](Ctx& c, Feature& f) {
                // the raise native never lowers, so clear first
                A::CLEAR_PLAYER_WANTED_LEVEL(c.ped);
                if (f.i > 0) A::VI_RAISE_PLAYER_WANTED_LEVEL(c.ped, f.i);
            });
        Int(C::Player, "player.maxwanted", "Max wanted level", {"SET_MAX_WANTED_LEVEL"}, 5, 0, 6, 1,
            [](Ctx&, Feature& f) { A::SET_MAX_WANTED_LEVEL(f.i); });
        Toggle(C::Player, "player.wantedoff", "Disable wanted system", {"_SET_DISABLE_PLAYER_WANTED_LEVEL"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::_SET_DISABLE_PLAYER_WANTED_LEVEL(c.ped, f.on); });
        Toggle(C::Player, "player.ignored", "Everyone ignores player", {"SET_EVERYONE_IGNORE_PLAYER"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_EVERYONE_IGNORE_PLAYER(c.ped, f.on); });
        Toggle(C::Player, "player.policeignore", "Police ignore player", {"SET_POLICE_IGNORE_PLAYER"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_POLICE_IGNORE_PLAYER(c.ped, f.on); });
        Toggle(C::Player, "player.invisible", "Invisible", {"SET_ENTITY_VISIBLE"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_VISIBLE(c.ped, !f.on); });
        Int(C::Player, "player.alpha", "Opacity", {"SET_ENTITY_ALPHA"}, 255, 0, 255, 15,
            [](Ctx& c, Feature& f) { A::SET_ENTITY_ALPHA(c.ped, f.i, false); });
        Toggle(C::Player, "player.noragdoll", "No ragdoll", {"SET_PED_CAN_RAGDOLL"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_PED_CAN_RAGDOLL(c.ped, !f.on); });
        Toggle(C::Player, "player.nodamage", "Cannot be damaged", {"SET_ENTITY_CAN_BE_DAMAGED"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_CAN_BE_DAMAGED(c.ped, !f.on); });
        Toggle(C::Player, "player.proofs", "All damage proofs", {"SET_ENTITY_PROOFS"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_PROOFS(c.ped, f.on ? 0x7FFFFFFF : 0, f.on); })
            .guess = true;  // VI takes a bit set here (GTA V took eight bools); which bit is which is not known
        Toggle(C::Player, "player.stamina", "Infinite stamina", {"_RESTORE_PED_STAMINA", "_GET_PED_MAX_STAMINA"}, Hold::Interval,
               [](Ctx& c, Feature& f) {
                   if (f.on) A::_RESTORE_PED_STAMINA(c.ped, A::_GET_PED_MAX_STAMINA(c.ped));
               });
        // The engine takes 0 to 1.15 and drops the whole call for anything else (0x144BE35C0), so the range ends there.
        Float(C::Player, "player.moverate", "Move rate (up to 1.15)", {"SET_PED_MOVE_RATE_OVERRIDE"}, 1.0f, 0.2f, 1.15f, 0.05f,
              [](Ctx& c, Feature& f) { A::SET_PED_MOVE_RATE_OVERRIDE(c.ped, std::clamp(f.f, 0.0f, 1.15f)); });
        Toggle(C::Player, "player.fastrun", "Hold move rate", {"SET_PED_MOVE_RATE_OVERRIDE"}, Hold::Frame,
               [this](Ctx& c, Feature& f) {
                   Feature* r = Find("player.moverate");
                   if (f.on && r) A::SET_PED_MOVE_RATE_OVERRIDE(c.ped, std::clamp(r->f, 0.0f, 1.15f));
               });
        Toggle(C::Player, "player.freeze", "Freeze position", {"FREEZE_ENTITY_POSITION"}, Hold::None,
               [](Ctx& c, Feature& f) { A::FREEZE_ENTITY_POSITION(c.ped, f.on); });
        Toggle(C::Player, "player.nogravity", "No gravity", {"SET_PED_GRAVITY"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_PED_GRAVITY(c.ped, !f.on); });
        Toggle(C::Player, "player.nocollision", "No collision", {"SET_ENTITY_COLLISION"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_COLLISION(c.ped, !f.on, false, false); })
            .checked = "2026-11-26: GET_ENTITY_COLLISION_DISABLED read 1 on, 0 off";  // VI added a second bool; both are set alike here
        Action(C::Player, "player.clean", "Clean blood and water", {"CLEAR_PED_BLOOD_DAMAGE", "CLEAR_PED_WETNESS"},
               [](Ctx& c, Feature&) {
                   A::CLEAR_PED_BLOOD_DAMAGE(c.ped);
                   A::CLEAR_PED_WETNESS(c.ped);
               });
        // Risky on the player while a script is driving it: in the game's first scene this killed the game in
        // 3 of 7 uses (runs 35, 36 and 45; a fatal write on an engine thread at image+0x2215C35), with either
        // value of the last flag. It is also what frees the ped from the scripted action there. Experimental.
        Action(C::Player, "player.stoptasks", "Stop current action (can crash in scripted scenes)", {"CLEAR_PED_TASKS_IMMEDIATELY"},
               [](Ctx& c, Feature&) { A::CLEAR_PED_TASKS_IMMEDIATELY(c.ped, false, false); }).guess = true;
        Action(C::Player, "player.suicide", "Suicide", {"SET_ENTITY_HEALTH"},
               [none](Ctx& c, Feature&) { A::SET_ENTITY_HEALTH(c.ped, 0, none, false, false); });

        Action(C::Player, "player.launch", "Launch upwards (on foot; the fall can hurt)", {"SET_ENTITY_COORDS", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   if (c.inVehicle) return;
                   launchSpeed_ = 12.0f;
                   launchLastMs_ = c.nowMs;
                   launchZ_ = A::GET_ENTITY_COORDS(c.ped, true).z - 1.0f;  // the feet
               })
            .checked = "2026-12-06: the player rose from 2.95 m to 10.64 m and fell back; health 200 -> 184";
        Int(C::Player, "player.accuracy", "Accuracy", {"SET_PED_ACCURACY"}, 100, 0, 100, 10,
            [](Ctx& c, Feature& f) { A::SET_PED_ACCURACY(c.ped, f.i); });
        Float(C::Player, "player.sweat", "Sweat", {"SET_PED_SWEAT"}, 0.0f, 0.0f, 100.0f, 10.0f,
              [](Ctx& c, Feature& f) { A::SET_PED_SWEAT(c.ped, f.f); });
        Action(C::Player, "player.extinguish", "Put out fire on player", {"STOP_ENTITY_FIRE"},
               [](Ctx& c, Feature&) { A::STOP_ENTITY_FIRE(c.ped, false, true); });
        Toggle(C::Player, "player.onlyplayerdamage", "Only damaged by player", {"SET_ENTITY_ONLY_DAMAGED_BY_PLAYER"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_ONLY_DAMAGED_BY_PLAYER(c.ped, f.on); });

        Action(C::Player, "player.model", "Change player model: model selected in SPAWN",
               {"SET_PLAYER_MODEL", "GET_PLAYER_INDEX", "REQUEST_MODEL", "HAS_MODEL_LOADED", "IS_MODEL_VALID", "SET_MODEL_AS_NO_LONGER_NEEDED"},
               [this](Ctx&, Feature&) { SetPlayerModel(SelectedModel()); }).guess = true;  // GTA V's sequence; VI's extra flag arguments are left false
        // VI-Patch "Mandy / Vicky replaces Lucia" swaps the model key where the game creates Lucia's ped and then
        // re-dresses her from code. Here the same keys go through the player-model native: the model only, no
        // outfit handling, and nothing survives a load.
        for (const auto& [id, label, name] : {std::tuple{"player.mandy", "Play as Mandy (cs_mandy)", "cs_mandy"},
                                              std::tuple{"player.vicky", "Play as Vicky (cs_vicki)", "cs_vicki"},
                                              std::tuple{"player.lucia", "Play as Lucia (player_story000_00)", "player_story000_00"}}) {
            const ModelKey key = ModelKeyOf(name);
            Action(C::Player, id, label,
                   {"SET_PLAYER_MODEL", "GET_PLAYER_INDEX", "REQUEST_MODEL", "HAS_MODEL_LOADED", "IS_MODEL_VALID", "SET_MODEL_AS_NO_LONGER_NEEDED"},
                   [this, key](Ctx&, Feature&) { SetPlayerModel(key); }).guess = true;
        }

        Toggle(C::Player, "player.breath", "Unlimited breath underwater", {"SET_PED_MAX_TIME_UNDERWATER", "SET_PED_MAX_TIME_IN_WATER"}, Hold::Interval,
               [](Ctx& c, Feature& f) {
                   // seconds; scripts pass values of this order to lift the limit. Off restores a short default.
                   A::SET_PED_MAX_TIME_UNDERWATER(c.ped, f.on ? 100000.0f : 30.0f);
                   A::SET_PED_MAX_TIME_IN_WATER(c.ped, f.on ? 100000.0f : 30.0f);
               }).guess = true;  // the stock limits are not known, so "off" is an assumed 30 s
        // The game has no free jump here: TASK_JUMP, a simulated jump press and every pad button left the player
        // on the ground (2026-12-06). So this is a small launch: the player is raised frame by frame and falls back.
        Action(C::Player, "player.jump", "Jump (a hop of about 1.3 m)", {"SET_ENTITY_COORDS", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            if (c.inVehicle || launchSpeed_ > 0.0f) return;
            launchSpeed_ = 5.0f;
            launchLastMs_ = c.nowMs;
            launchZ_ = A::GET_ENTITY_COORDS(c.ped, true).z - 1.0f;
        }).checked = "2026-12-06: three hops, each from 3.14 m to about 4.5 m and back in a second; health stayed 200";
        Action(C::Player, "player.ability", "Activate special ability", {"_SPECIAL_ABILITY_SET_ACTIVATE"},
               [](Ctx& c, Feature&) { A::_SPECIAL_ABILITY_SET_ACTIVATE(c.ped, 0); });
        // The ability meter (types 0 and 1 are the only ones scripts use). Names read from the code, not yet
        // confirmed in game: experimental through their confidence.
        Action(C::Player, "player.abilitycharge", "Charge special ability", {"VI_CHARGE_SPECIAL_ABILITY"}, [](Ctx& c, Feature&) {
            A::VI_CHARGE_SPECIAL_ABILITY(c.ped, 0, 1.0f, true, false);  // with the first flag false nothing changed; with it true 10 -> 20, the full meter (2026-12-06)
            A::VI_CHARGE_SPECIAL_ABILITY(c.ped, 1, 1.0f, true, false);
        });
        // The amount getter is not a 0..1 fraction (read 10.0 in game), so this charges on every interval.
        Toggle(C::Player, "player.abilityfull", "Keep special ability charged", {"VI_CHARGE_SPECIAL_ABILITY"}, Hold::Interval,
               [](Ctx& c, Feature& f) {
                   if (!f.on) return;
                   for (int t = 0; t < 2; ++t) A::VI_CHARGE_SPECIAL_ABILITY(c.ped, t, 1.0f, true, false);
               });
        Action(C::Player, "player.abilityreset", "Reset special ability", {"VI_RESET_PLAYER_SPECIAL_ABILITY"},
               [](Ctx& c, Feature&) { A::VI_RESET_PLAYER_SPECIAL_ABILITY(c.ped, 0); });
        Toggle(C::Player, "player.abilityoff", "Disable special ability", {"_SPECIAL_ABILITY_SET_DISABLED"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::_SPECIAL_ABILITY_SET_DISABLED(c.ped, 0, f.on); });
        Toggle(C::Player, "player.autowalk", "Auto-walk forward", {"SIMULATE_PLAYER_INPUT_GAIT", "GET_PLAYER_INDEX", "GET_ENTITY_HEADING"}, Hold::Interval,
               [](Ctx& c, Feature& f) {
                   // (player, speed 1.0, a duration in ms, heading, two flags). The heading is absolute: with the 0
                   // most scripts pass, the ped turned to face heading 0 and walked into a wall (2026-12-06).
                   if (f.on) A::SIMULATE_PLAYER_INPUT_GAIT(A::GET_PLAYER_INDEX(), 1.0f, 1000, A::GET_ENTITY_HEADING(c.ped), false, false);
               });

        // ============================================================ WEAPONS
        Toggle(C::Weapons, "weapon.infclip", "Infinite ammo (no reload)", {"SET_PED_INFINITE_AMMO_CLIP"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_PED_INFINITE_AMMO_CLIP(c.ped, f.on); });
        // _REFILL_AMMO_IN_CURRENT_PED_WEAPON alone left the reserve where it was (296 of 300 after four shots,
        // 2026-12-06); SET_PED_AMMO_BY_TYPE raises a type and stops at its maximum, so asking for a large count
        // of every listed type fills them all.
        Action(C::Weapons, "weapon.refill", "Refill ammo (every type, to its maximum)",
               {"_REFILL_AMMO_IN_CURRENT_PED_WEAPON", "SET_PED_AMMO_BY_TYPE"}, [](Ctx& c, Feature&) { RefillAmmo(c.ped); })
            .checked = "2026-12-06: four shots took the held weapon's type from 300 to 296; refill put it back to 300";
        Toggle(C::Weapons, "weapon.autorefill", "Keep ammo full", {"_REFILL_AMMO_IN_CURRENT_PED_WEAPON", "SET_PED_AMMO_BY_TYPE"},
               Hold::Interval, [](Ctx& c, Feature& f) {
                   if (f.on) RefillAmmo(c.ped);
               });
        // SET_AMMO_IN_CLIP reads its second argument as a pointer to the weapon's 16-byte inventory id, not as a
        // weapon hash (a hash there faulted, 2026-12-06). The id of the best handgun comes from the game.
        Action(C::Weapons, "weapon.fillclip", "Fill clip of best handgun",
               {"GET_BEST_PED_SHORTARM_GUID", "SET_AMMO_IN_CLIP", "_GET_AMMO_IN_CLIP_BY_INVENTORY_UID"}, [](Ctx& c, Feature&) {
                   std::uint64_t id[2] = {0, 0};
                   A::GET_BEST_PED_SHORTARM_GUID(c.ped, shvi_p2u(id), true, true);
                   if (!id[0] && !id[1]) { Log("trainer: no handgun in the inventory"); return; }
                   std::uint64_t before = 0, after = 0;
                   A::_GET_AMMO_IN_CLIP_BY_INVENTORY_UID(c.ped, shvi_p2u(&before), shvi_p2u(id));
                   const shvi_api* a = shvi::api();
                   a->native_init(shvi::sdk::EngineHash("SET_AMMO_IN_CLIP"));
                   a->native_push64(c.ped.lo); a->native_push64(c.ped.hi);
                   a->native_push64(shvi_p2u(id));
                   a->native_push64(static_cast<std::uint64_t>(kFillClipRounds));
                   a->native_call();
                   A::_GET_AMMO_IN_CLIP_BY_INVENTORY_UID(c.ped, shvi_p2u(&after), shvi_p2u(id));
                   char b[96];
                   std::snprintf(b, sizeof(b), "trainer: clip %d -> %d", static_cast<int>(before), static_cast<int>(after));
                   Log(b);
               })
            .checked = "2026-12-06: after one shot the clip read 9, then 10 (the engine keeps what the clip holds)";
        Choice(C::Weapons, "weapon.collection", "Give weapon collection", {"_GIVE_WEAPON_COLLECTION_TO_PED"}, kWeaponCollections,
               [](Ctx& c, Feature& f) {
                   // scripts call it as (ped, collection, 0x066532DD "LoadOut")
                   std::uint32_t h = HashAt(kWeaponCollections, f.i);
                   if (h) A::_GIVE_WEAPON_COLLECTION_TO_PED(c.ped, h, 0x066532DDu);
               }).checked = "runs 47, 50 and 2026-11-26: the listed weapons change with each collection (1 to 4)";
        // A collection replaces the ped's weapons (seen in game, run 47: 1 -> 2 -> 4 -> 2 listed weapons). This
        // applies each collection in turn, counts the listed weapons the ped then has,
        // logs the table and ends on the largest one. Five seconds apart: the weapons arrive late.
        Action(C::Weapons, "weapon.bestcollection", "Give the largest weapon collection",
               {"_GIVE_WEAPON_COLLECTION_TO_PED", "HAS_PED_GOT_WEAPON"}, [this](Ctx&, Feature&) {
                   scan_ = CollectionScan{};
                   scan_.active = true;
                   Log("trainer: trying every weapon collection");
               }).checked = "2026-11-26: scanned all collections, applied the largest (4 listed weapons)";
        Choice(C::Weapons, "weapon.equip", "Equip weapon", {"SET_CURRENT_PED_WEAPON"}, kWeapons, [](Ctx& c, Feature& f) {
            std::uint32_t h = HashAt(kWeapons, f.i);
            if (h) A::SET_CURRENT_PED_WEAPON(c.ped, h, true, 0, false, false, 4);
        });
        Int(C::Weapons, "weapon.givecount", "Give: amount (1 = the game's own, more = times the standard)", {}, 1, 1, 10, 1, [](Ctx&, Feature&) {});
        { Feature& gf = Action(C::Weapons, "weapon.give", "Give the weapon selected above", {"VI_GIVE_ITEM_TO_PED_ASYNC"}, [this](Ctx& c, Feature&) {
            std::uint32_t h = HashAt(kWeapons, Find("weapon.equip")->i);
            if (h) GiveItem(c.ped, h, Find("weapon.givecount")->i);
        }); gf.scriptCall = true; gf.checked = kGiveChecked; }
        { Feature& gf = Action(C::Weapons, "weapon.giveall", "Give every listed weapon", {"VI_GIVE_ITEM_TO_PED_ASYNC"}, [this](Ctx& c, Feature&) {
            for (const auto& w : kWeapons)
                if (w.hash) GiveItem(c.ped, w.hash, 1);
        }); gf.scriptCall = true; gf.checked = kGiveChecked; }
        Choice(C::Weapons, "weapon.ammotype", "Ammo type", {}, kAmmoTypes, [](Ctx&, Feature&) {});
        // In game the native only raises the count and stops at the type's maximum: 0 -> 37 -> 60 took, 60 -> 10
        // did not, 250 gave 100. To lower, remove all ammo first.
        // The engine takes rounds away only for four context keys (read in the code); with 0 a lower count is
        // ignored. Raising passes 0, as checked. On 2026-12-06 (Lucia, free roam) raising worked again (296 ->
        // 300, the maximum); lowering did not, with any of the four keys.
        Int(C::Weapons, "weapon.setammo", "Set ammo of that type to", {"SET_PED_AMMO_BY_TYPE", "GET_PED_AMMO_BY_TYPE"}, 250, 0, 9999, 50,
            [this](Ctx& c, Feature& f) {
                constexpr std::uint32_t kRemoveContext = 0x518E7A1Cu;
                Feature* t = Find("weapon.ammotype");
                std::uint32_t h = t ? HashAt(kAmmoTypes, t->i) : 0;
                if (h) A::SET_PED_AMMO_BY_TYPE(c.ped, h, f.i, f.i < A::GET_PED_AMMO_BY_TYPE(c.ped, h) ? kRemoveContext : 0u);
            })
            .checked = "2026-11-26: pistol ammo 0 -> 37 -> 60 by read-back; 2026-12-06: 296 -> 300. Never lowers, stops at the type's maximum";
        Action(C::Weapons, "weapon.drop", "Drop current weapon", {"MAKE_PED_DROP_WEAPON"},
               [](Ctx& c, Feature&) { A::MAKE_PED_DROP_WEAPON(c.ped, true, 0, false, false); });
        // The engine takes items away only from an inventory whose kind is 0xC0000001 or a mission inventory
        // (0xBFFFFFFA..C): the check at 0x1404DD0A0 refuses every other kind, whatever the reason key. In free
        // roam Lucia's inventory is kind 0xC0000002 and Jason's 0xC0000003 (read in the running game), so no
        // count went down for either; on 2026-11-26, in the intro, the same native emptied pistol 100 and a
        // second type 12. The same check stops SET_PED_AMMO_BY_TYPE from lowering.
        Action(C::Weapons, "weapon.removeammo", "Remove all ammo (the game allows it in missions only)", {"_REMOVE_ALL_PED_AMMO"},
               [](Ctx& c, Feature&) { A::_REMOVE_ALL_PED_AMMO(c.ped); })
            .guess = true;
        Toggle(C::Weapons, "weapon.hide", "Hide carried weapons", {"_HIDE_PED_WEAPONS"}, Hold::None,
               [](Ctx& c, Feature& f) {
                   if (f.on) A::_HIDE_PED_WEAPONS(c.ped, 2, true);
               });
        Toggle(C::Weapons, "weapon.keepdrop", "Keep weapons when dead", {"SET_PED_DROPS_WEAPONS_WHEN_DEAD"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_PED_DROPS_WEAPONS_WHEN_DEAD(c.ped, 0, !f.on); });

        // ============================================================ VEHICLE
        Action(C::Vehicle, "veh.repair", "Repair",
               {"SET_VEHICLE_FIXED", "SET_VEHICLE_ENGINE_HEALTH", "SET_VEHICLE_BODY_HEALTH", "SET_VEHICLE_PETROL_TANK_HEALTH"},
               [](Ctx& c, Feature&) {
                   if (!c.inVehicle) return;
                   A::SET_VEHICLE_FIXED(c.veh);
                   // VI healths are 0..1, not GTA V's 0..1000: an untouched vehicle read 1 / 1 / 1 in game (run 25).
                   A::SET_VEHICLE_ENGINE_HEALTH(c.veh, 1.0f);
                   A::SET_VEHICLE_BODY_HEALTH(c.veh, 1.0f);
                   A::SET_VEHICLE_PETROL_TANK_HEALTH(c.veh, 1.0f);
               });
        Action(C::Vehicle, "veh.clean", "Wash", {"SET_VEHICLE_DIRT_LEVEL"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_VEHICLE_DIRT_LEVEL(c.veh, 0.0f);
        });
        Toggle(C::Vehicle, "veh.god", "Indestructible",
               {"SET_ENTITY_INVINCIBLE", "SET_VEHICLE_STRONG", "SET_VEHICLE_TYRES_CAN_BURST", "SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED"},
               Hold::Interval, [](Ctx& c, Feature& f) {
                   if (!c.inVehicle) return;
                   A::SET_ENTITY_INVINCIBLE(c.veh, f.on);
                   A::SET_VEHICLE_STRONG(c.veh, f.on);
                   A::SET_VEHICLE_TYRES_CAN_BURST(c.veh, !f.on);
                   A::SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED(c.veh, !f.on);
               });
        Toggle(C::Vehicle, "veh.autorepair", "Auto repair", {"SET_VEHICLE_FIXED", "GET_VEHICLE_ENGINE_HEALTH", "GET_VEHICLE_BODY_HEALTH"},
               Hold::Interval, [](Ctx& c, Feature& f) {
                   if (!f.on || !c.inVehicle) return;
                   if (A::GET_VEHICLE_ENGINE_HEALTH(c.veh) < 900.0f || A::GET_VEHICLE_BODY_HEALTH(c.veh) < 900.0f) A::SET_VEHICLE_FIXED(c.veh);
               });
        Toggle(C::Vehicle, "veh.engine", "Engine running", {"SET_VEHICLE_ENGINE_ON"}, Hold::None, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_ENGINE_ON(c.veh, f.on, true, false);
        }).checked = "2026-12-06: switched off, the car started moving 1 s later under full throttle (the driver starts it again)";
        Float(C::Vehicle, "veh.boostspeed", "Boost speed (m/s)", {}, 40.0f, 5.0f, 150.0f, 5.0f, [](Ctx&, Feature&) {});
        Action(C::Vehicle, "veh.boost", "Boost", {"SET_VEHICLE_FORWARD_SPEED"}, [this](Ctx& c, Feature&) {
            Feature* s = Find("veh.boostspeed");
            if (c.inVehicle) A::SET_VEHICLE_FORWARD_SPEED(c.veh, s ? s->f : 40.0f, false);
        });
        Action(C::Vehicle, "veh.stop", "Stop dead", {"SET_VEHICLE_FORWARD_SPEED"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_VEHICLE_FORWARD_SPEED(c.veh, 0.0f, false);
        });
        Action(C::Vehicle, "veh.flip", "Set on wheels", {"SET_VEHICLE_ON_GROUND_PROPERLY"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_VEHICLE_ON_GROUND_PROPERLY(c.veh, true, 0, false);
        });
        ChoiceList(C::Vehicle, "veh.lights", "Lights", {"SET_VEHICLE_LIGHTS"}, {"Normal", "Off", "On", "On (3)"},
                   [](Ctx& c, Feature& f) {
                       if (c.inVehicle) A::SET_VEHICLE_LIGHTS(c.veh, f.i);
                   });
        ChoiceList(C::Vehicle, "veh.locks", "Door locks", {"SET_VEHICLE_DOORS_LOCKED"},
                   {"None", "Unlocked", "Locked", "Locked for player", "Locked (player inside)"}, [](Ctx& c, Feature& f) {
                       if (c.inVehicle) A::SET_VEHICLE_DOORS_LOCKED(c.veh, f.i);
                   });
        Action(C::Vehicle, "veh.opendoors", "Open all doors", {"SET_VEHICLE_DOOR_OPEN"}, [](Ctx& c, Feature&) {
            if (!c.inVehicle) return;
            for (int d = 0; d < 6; ++d) A::SET_VEHICLE_DOOR_OPEN(c.veh, d, false, true);
        });
        Action(C::Vehicle, "veh.closedoors", "Close all doors", {"SET_VEHICLE_DOORS_SHUT"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_VEHICLE_DOORS_SHUT(c.veh, true);
        });
        Toggle(C::Vehicle, "veh.seatbelt", "Never fall off or fly out", {"SET_PED_CAN_BE_KNOCKED_OFF_VEHICLE"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_PED_CAN_BE_KNOCKED_OFF_VEHICLE(c.ped, f.on ? 1 : 0); });
        Toggle(C::Vehicle, "veh.nogravity", "No gravity", {"SET_VEHICLE_GRAVITY"}, Hold::Interval, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_GRAVITY(c.veh, !f.on);
        });
        Toggle(C::Vehicle, "veh.invisible", "Invisible vehicle", {"SET_ENTITY_VISIBLE"}, Hold::Interval, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_ENTITY_VISIBLE(c.veh, !f.on);
        });
        Action(C::Vehicle, "veh.bursttyres", "Burst tyres", {"SET_VEHICLE_TYRE_BURST"}, [](Ctx& c, Feature&) {
            if (!c.inVehicle) return;
            for (int t = 0; t < 8; ++t) A::SET_VEHICLE_TYRE_BURST(c.veh, t, true, 1000.0f);
        });
        Action(C::Vehicle, "veh.warpnearest", "Enter nearest vehicle", {"SET_PED_INTO_VEHICLE", "GET_ENTITY_COORDS"},
               [](Ctx& c, Feature&) {
                   auto v = Nearby(c, SHVI_ENTITY_VEHICLE, 80.0f, true);
                   if (!v.empty()) A::SET_PED_INTO_VEHICLE(c.ped, v.front(), -1);
               });
        Action(C::Vehicle, "veh.explode", "Explode", {"EXPLODE_VEHICLE"}, [none](Ctx& c, Feature&) {
            if (c.inVehicle) A::EXPLODE_VEHICLE(c.veh, true, false, none);
        });
        Action(C::Vehicle, "veh.delete", "Delete", {"DELETE_VEHICLE", "SET_ENTITY_AS_MISSION_ENTITY"}, [this](Ctx& c, Feature&) {
            if (!c.inVehicle) return;
            OnOwnerTick([](Ctx& o) {
                if (!o.inVehicle) return;
                Ref v = o.veh;
                A::SET_ENTITY_AS_MISSION_ENTITY(v, true, true);  // the engine deletes only what the calling script owns
                A::DELETE_VEHICLE(shvi_p2u(&v));                 // takes the address of the reference and clears it
            });
        });

        Toggle(C::Vehicle, "veh.handbrake", "Handbrake", {"SET_VEHICLE_HANDBRAKE"}, Hold::Interval, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_HANDBRAKE(c.veh, f.on);
        });
        Toggle(C::Vehicle, "veh.interiorlight", "Interior light", {"SET_VEHICLE_INTERIORLIGHT"}, Hold::None, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_INTERIORLIGHT(c.veh, f.on);
        });
        Toggle(C::Vehicle, "veh.fullbeam", "Full beam", {"SET_VEHICLE_FULLBEAM"}, Hold::None, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_FULLBEAM(c.veh, f.on);
        });
        Toggle(C::Vehicle, "veh.hazards", "Hazard lights", {"SET_VEHICLE_INDICATOR_LIGHTS"}, Hold::None, [](Ctx& c, Feature& f) {
            if (!c.inVehicle) return;
            A::SET_VEHICLE_INDICATOR_LIGHTS(c.veh, false, f.on);
            A::SET_VEHICLE_INDICATOR_LIGHTS(c.veh, true, f.on);
        });
        Toggle(C::Vehicle, "veh.alarm", "Alarm", {"SET_VEHICLE_ALARM"}, Hold::None, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_ALARM(c.veh, f.on);
        });
        // SET_VEHICLE_BURNOUT only sets bit 26 of the vehicle's script flags (no burnout seen). So the car is
        // held where it stands every frame: with the throttle down the driven wheels spin on the spot.
        Toggle(C::Vehicle, "veh.burnout", "Burnout (holds the car in place: accelerate to spin the wheels)", {"SET_ENTITY_VELOCITY"}, Hold::Frame,
               [](Ctx& c, Feature& f) {
                   if (f.on && c.inVehicle) A::SET_ENTITY_VELOCITY(c.veh, V(0, 0, 0));
               })
            .checked = "2026-12-07: 9 s of full throttle moved the car 1.3 m with the driven tyres smoking; off, it drove away";
        Action(C::Vehicle, "veh.fixtyres", "Fix tyres", {"SET_VEHICLE_TYRE_FIXED"}, [](Ctx& c, Feature&) {
            if (!c.inVehicle) return;
            for (int t = 0; t < 8; ++t) A::SET_VEHICLE_TYRE_FIXED(c.veh, t);
        });
        Action(C::Vehicle, "veh.breakdoors", "Break off doors", {"SET_VEHICLE_DOOR_BROKEN"}, [](Ctx& c, Feature&) {
            if (!c.inVehicle) return;
            for (int d = 0; d < 6; ++d) A::SET_VEHICLE_DOOR_BROKEN(c.veh, d, false);
        });
        // SET_VEHICLE_CHEAT_POWER_INCREASE changed nothing, set once or every frame. MODIFY_VEHICLE_TOP_SPEED
        // does: after 3.5 s of full throttle a car reached 22.8 m/s without it and 36.9 m/s with 100.
        Float(C::Vehicle, "veh.power", "Engine power boost (percent, 0 = standard)", {"MODIFY_VEHICLE_TOP_SPEED"}, 0.0f, 0.0f, 300.0f, 25.0f,
              [](Ctx& c, Feature& f) {
                  if (c.inVehicle) A::MODIFY_VEHICLE_TOP_SPEED(c.veh, f.f);
              })
            .checked = "2026-12-06: 3.5 s of full throttle gave 22.8 m/s at 0 and 36.9 m/s at 100";
        // SET_VEHICLE_MAX_SPEED left a boosted car at 19.9 m/s with a limit of 5; the entity limit holds it.
        Float(C::Vehicle, "veh.maxspeed", "Top speed limit (m/s)", {"SET_ENTITY_MAX_SPEED"}, 80.0f, 5.0f, 300.0f, 5.0f,
              [](Ctx& c, Feature& f) {
                  if (c.inVehicle) A::SET_ENTITY_MAX_SPEED(c.veh, f.f);
              })
            .checked = "2026-12-06: a car set to 20 m/s read 19.9 without a limit and 4.98 with a limit of 5";
        Float(C::Vehicle, "veh.steerbias", "Steering bias", {"SET_VEHICLE_STEER_BIAS"}, 0.0f, -1.0f, 1.0f, 0.1f,
              [](Ctx& c, Feature& f) {
                  if (c.inVehicle) A::SET_VEHICLE_STEER_BIAS(c.veh, f.f);
              })
            .checked = "2026-12-06: sent every frame (StepFrameHolds) the car turned by itself, 0.7 rad in 4 s at 1; sent once it did nothing";
        Action(C::Vehicle, "veh.own", "Mark as owned, not stolen", {"SET_VEHICLE_HAS_BEEN_OWNED_BY_PLAYER", "SET_VEHICLE_IS_STOLEN"},
               [](Ctx& c, Feature&) {
                   if (!c.inVehicle) return;
                   A::SET_VEHICLE_HAS_BEEN_OWNED_BY_PLAYER(c.veh, true);
                   A::SET_VEHICLE_IS_STOLEN(c.veh, false);
               });
        auto& registration = Action(C::Vehicle, "veh.jasonpersonal", "Replace Jason's personal vehicle",
               {"GET_VEHICLE_PED_IS_USING", "VI_GET_PLAYER_CHARACTER_HASH", "GET_PLAYER_INDEX",
                "DECOR_GET_INT", "DOES_ENTITY_EXIST",
                "VI_GET_JASON_VEHICLE_ITEM_SERIAL", "VI_GET_JASON_VEHICLE_SERVICE"}, [this](Ctx& c, Feature&) {
                   if (!c.inVehicle) { Notify("Enter the vehicle you want to register as Jason."); return; }
                   if (Valid(registrationVehicle_)) return;
                   registrationVehicle_ = c.veh;
                   registrationStart_ = c.nowMs;
                   registrationSerial_ = 0;
                   registrationSent_ = false;
                   registrationFinalized_ = false;
                   Notify("Checking Jason's personal vehicle...");
                   StepRegistration();
               });
        registration.scriptCall = true;
        registration.checked = "Uses the main story vehicle service and confirms Jason's registered serial.";
        Action(C::Vehicle, "veh.launch", "Launch upwards", {"SET_ENTITY_VELOCITY"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_ENTITY_VELOCITY(c.veh, V(0, 0, 25.0f));
        });
        Action(C::Vehicle, "veh.extinguish", "Put out fire on vehicle", {"STOP_ENTITY_FIRE"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::STOP_ENTITY_FIRE(c.veh, false, true);
        });

        // ============================================================ SPAWN
        // Creation is asynchronous in GTA VI (docs/NATIVEDB.md, section 7): the natives return a task, and
        // the entity shows up in its pool some frames later. Nothing here reads the task.
        ChoiceList(C::Spawn, "spawn.class", "Vehicle class (filters the model list)", {}, {"All"},
                   [this](Ctx&, Feature&) { FilterModels(); });
        Feature& model = ChoiceList(C::Spawn, "spawn.model", "Model (shvi\\trainer_models.txt)", {}, {"(list is empty)"}, [](Ctx&, Feature&) {});
        (void)model;
        Float(C::Spawn, "spawn.distance", "Distance ahead (m)", {}, 6.0f, 1.0f, 50.0f, 1.0f, [](Ctx&, Feature&) {});
        { Feature& vf = Action(C::Spawn, "spawn.vehicle", "Spawn vehicle: listed model", {"VI_CREATE_VEHICLE_ASYNC", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) { SpawnVehicle(c, SelectedModel()); });
          vf.scriptCall = true; vf.checked = kVehicleChecked; }
        { Feature& vf = Action(C::Spawn, "spawn.vehiclecopy", "Spawn vehicle: same model as mine or nearest",
               {"VI_CREATE_VEHICLE_ASYNC", "GET_ENTITY_MODEL", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) {
                   Ref src = c.veh;
                   if (!c.inVehicle) {
                       auto v = Nearby(c, SHVI_ENTITY_VEHICLE, 100.0f, true);
                       if (!v.empty()) src = v.front();
                   }
                   if (Valid(src)) SpawnVehicle(c, ModelOf(src));
                   else Log("trainer: no vehicle to copy");
               });
          vf.scriptCall = true; vf.checked = kVehicleChecked; }
        Action(C::Spawn, "spawn.collectvehicles", "Add nearby vehicle models to the list", {"GET_ENTITY_MODEL", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) { CollectVehicleModels(c); });
        { Feature& sf = Action(C::Spawn, "spawn.ped", "Spawn ped: listed model", {"GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) { SpawnPed(c, SelectedModel()); }); sf.scriptCall = true; sf.checked = kSpawnChecked; }
        { Feature& sf = Action(C::Spawn, "spawn.pedcopy", "Spawn ped: same model as nearest",
               {"GET_ENTITY_MODEL", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) {
                   auto v = Nearby(c, SHVI_ENTITY_PED, 100.0f, true);
                   if (!v.empty()) SpawnPed(c, ModelOf(v.front()));
                   else Log("trainer: no ped to copy");
               }); sf.scriptCall = true; sf.checked = kSpawnChecked; }
        // Story characters ("persistent characters") have synchronous natives: no Task, so none of the async
        // spawn problems. Flow as in shipped scripts: handle by character hash, force the spawn, take the ped.
        // The names are the guide's (RDR2-style) and unverified: experimental through their confidence.
        Choice(C::Spawn, "spawn.character", "Story character", {"_CREATE_PERSISTENT_CHARACTER"}, kCharacters, [](Ctx&, Feature&) {});
        Action(C::Spawn, "spawn.charspawn", "Spawn that story character here",
               {"_CREATE_PERSISTENT_CHARACTER", "_FORCE_SPAWN_PERSCHAR", "_GET_PERSCHAR_PED_INDEX", "_IS_PERSISTENT_CHARACTER_VALID",
                "SET_ENTITY_COORDS", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   std::uint32_t h = HashAt(kCharacters, Find("spawn.character")->i);
                   if (!h) { Log("trainer: no character selected"); return; }
                   char b[220];
                   Ref pc = A::_CREATE_PERSISTENT_CHARACTER(h);
                   bool valid = Valid(pc) && A::_IS_PERSISTENT_CHARACTER_VALID(pc);
                   std::snprintf(b, sizeof(b), "trainer: character 0x%08X -> handle %llX:%llX, valid %d", h, (unsigned long long)pc.lo,
                                 (unsigned long long)pc.hi, valid ? 1 : 0);
                   Log(b);
                   if (!valid) return;
                   Ref before = A::_GET_PERSCHAR_PED_INDEX(pc);
                   A::_FORCE_SPAWN_PERSCHAR(pc);
                   Ref ped = A::_GET_PERSCHAR_PED_INDEX(pc);
                   std::snprintf(b, sizeof(b), "trainer: character ped before the spawn %llX:%llX, after %llX:%llX", (unsigned long long)before.lo,
                                 (unsigned long long)before.hi, (unsigned long long)ped.lo, (unsigned long long)ped.hi);
                   Log(b);
                   lastCharacter_ = pc;
                   if (!Valid(ped)) return;
                   A::SET_ENTITY_COORDS(ped, Ahead(c), false, false, false, false, -1.0f);
                   lastSpawned_ = ped;
               });
        // A handle comes back only for characters whose definition is registered at that point of the game
        // (0x144FCD1C0); the others return zero. This lists which ones are, and whether they have a ped.
        Action(C::Spawn, "spawn.charlist", "Log which story characters are available",
               {"_CREATE_PERSISTENT_CHARACTER", "_GET_PERSCHAR_PED_INDEX", "_IS_PERSISTENT_CHARACTER_VALID"}, [this](Ctx&, Feature&) {
                   int ok = 0, n = 0;
                   for (const HashName& hn : kCharacters) {
                       ++n;
                       Ref pc = A::_CREATE_PERSISTENT_CHARACTER(hn.hash);
                       if (!Valid(pc)) continue;
                       ++ok;
                       Ref ped = A::_GET_PERSCHAR_PED_INDEX(pc);
                       char b[200];
                       std::snprintf(b, sizeof(b), "trainer: character %s (0x%08X): handle %llX:%llX valid %d, ped %s", hn.name, hn.hash,
                                     (unsigned long long)pc.lo, (unsigned long long)pc.hi, A::_IS_PERSISTENT_CHARACTER_VALID(pc) ? 1 : 0,
                                     Valid(ped) ? "exists" : "none");
                       Log(b);
                   }
                   char b[96];
                   std::snprintf(b, sizeof(b), "trainer: %d of %d story characters have a handle here", ok, n);
                   Log(b);
               });
        Action(C::Spawn, "spawn.charinfo", "Log the spawned character", {"_GET_PERSCHAR_PED_INDEX", "GET_ENTITY_COORDS", "GET_ENTITY_MODEL"},
               [this](Ctx& c, Feature&) {
                   char b[220];
                   Ref ped = Valid(lastCharacter_) ? A::_GET_PERSCHAR_PED_INDEX(lastCharacter_) : Ref{};
                   if (!Valid(ped)) { Log("trainer: character ped: none"); return; }
                   Vec3 q = A::GET_ENTITY_COORDS(ped, false), me = A::GET_ENTITY_COORDS(c.ped, false);
                   std::snprintf(b, sizeof(b), "trainer: character ped %llX:%llX model 0x%08X at %.1f %.1f %.1f, %.1f m from the player",
                                 (unsigned long long)ped.lo, (unsigned long long)ped.hi, A::GET_ENTITY_MODEL(ped), q.x, q.y, q.z,
                                 std::sqrt(Dist2(q, me)));
                   Log(b);
               });
        Action(C::Spawn, "spawn.charbring", "Bring the spawned character here", {"_GET_PERSCHAR_PED_INDEX", "SET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   Ref ped = Valid(lastCharacter_) ? A::_GET_PERSCHAR_PED_INDEX(lastCharacter_) : Ref{};
                   if (Valid(ped)) A::SET_ENTITY_COORDS(ped, Ahead(c), false, false, false, false, -1.0f);
               });
        Action(C::Spawn, "spawn.chardespawn", "Despawn the spawned character", {"_FORCE_DESPAWN_PERSCHAR"}, [this](Ctx&, Feature&) {
            if (Valid(lastCharacter_)) A::_FORCE_DESPAWN_PERSCHAR(lastCharacter_);
        });
        { Feature& sf = Action(C::Spawn, "spawn.clone", "Spawn ped: same model as player", {"GET_ENTITY_MODEL", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) { SpawnPed(c, ModelOf(c.ped)); }); sf.scriptCall = true; sf.checked = kSpawnChecked; }
        { Feature& sf = Action(C::Spawn, "spawn.object", "Spawn object: listed model", {"GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR"},
               [this](Ctx& c, Feature&) { SpawnObject(c, SelectedModel()); }); sf.scriptCall = true; sf.checked = kSpawnChecked; }
        { Feature& sf = Action(C::Spawn, "spawn.objectcopy", "Spawn object: same model as nearest", {"GET_ENTITY_MODEL", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR"},
               [this](Ctx& c, Feature&) {
                   auto v = Nearby(c, SHVI_ENTITY_OBJECT, 60.0f, true);
                   if (!v.empty()) SpawnObject(c, ModelOf(v.front()));
                   else Log("trainer: no object to copy");
               }); sf.scriptCall = true; sf.checked = kSpawnChecked; }
        Action(C::Spawn, "spawn.deletepeds", "Delete nearby peds", {"DELETE_PED", "SET_ENTITY_AS_MISSION_ENTITY", "GET_ENTITY_COORDS"},
               [this](Ctx&, Feature&) { DeleteNearby(SHVI_ENTITY_PED, "peds"); });
        Action(C::Spawn, "spawn.deletevehicles", "Delete nearby vehicles", {"DELETE_VEHICLE", "SET_ENTITY_AS_MISSION_ENTITY", "GET_ENTITY_COORDS"},
               [this](Ctx&, Feature&) { DeleteNearby(SHVI_ENTITY_VEHICLE, "vehicles"); });

        // ============================================================ TELEPORT
        Action(C::Teleport, "tp.waypoint", "To map waypoint", {"IS_WAYPOINT_ACTIVE", "_GET_WAYPOINT_COORDS", "SET_ENTITY_COORDS", "GET_ENTITY_COORDS"},
               [](Ctx& c, Feature&) {
                   if (!A::IS_WAYPOINT_ACTIVE()) { Log("trainer: no waypoint set"); return; }
                   Vec3 w = A::_GET_WAYPOINT_COORDS();
                   Vec3 me = A::GET_ENTITY_COORDS(c.Target(), true);
                   MoveTo(c, V(w.x, w.y, w.z != 0.0f ? w.z : me.z));
               })
            .checked = "2026-12-06: with a waypoint set on the map the car moved 349 m to it and stood on the ground";
        Action(C::Teleport, "tp.clearwaypoint", "Remove map waypoint", {"SET_WAYPOINT_OFF"}, [](Ctx&, Feature&) { A::SET_WAYPOINT_OFF(); })
            .checked = "2026-12-06: IS_WAYPOINT_ACTIVE 1 -> 0";
        Float(C::Teleport, "tp.step", "Step (m)", {}, 5.0f, 1.0f, 500.0f, 1.0f, [](Ctx&, Feature&) {});
        Action(C::Teleport, "tp.forward", "Step forward", {"GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_COORDS", "SET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   float d = Find("tp.step")->f;
                   MoveTo(c, Add(A::GET_ENTITY_COORDS(c.Target(), true), Mul(A::GET_ENTITY_FORWARD_VECTOR(c.Target()), d)));
               });
        Action(C::Teleport, "tp.up", "Step up", {"GET_ENTITY_COORDS", "SET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            MoveTo(c, Add(A::GET_ENTITY_COORDS(c.Target(), true), V(0, 0, Find("tp.step")->f)));
        });
        Action(C::Teleport, "tp.down", "Step down", {"GET_ENTITY_COORDS", "SET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            MoveTo(c, Add(A::GET_ENTITY_COORDS(c.Target(), true), V(0, 0, -Find("tp.step")->f)));
        });
        Int(C::Teleport, "tp.slot", "Slot", {}, 1, 1, kSlots, 1, [](Ctx&, Feature&) {});
        Action(C::Teleport, "tp.save", "Save position to slot", {"GET_ENTITY_COORDS", "GET_ENTITY_HEADING"}, [this](Ctx& c, Feature&) {
            Slot& s = slots_[Find("tp.slot")->i - 1];
            s.pos = A::GET_ENTITY_COORDS(c.Target(), true);
            s.heading = A::GET_ENTITY_HEADING(c.Target());
            s.used = true;
        });
        Action(C::Teleport, "tp.load", "Go to slot", {"SET_ENTITY_COORDS", "SET_ENTITY_HEADING"}, [this](Ctx& c, Feature&) {
            const Slot& s = slots_[Find("tp.slot")->i - 1];
            if (!s.used) { Log("trainer: slot is empty"); return; }
            MoveTo(c, s.pos);
            A::SET_ENTITY_HEADING(c.Target(), s.heading);
        });
        Float(C::Teleport, "tp.x", "X", {}, 0.0f, -20000.0f, 20000.0f, 10.0f, [](Ctx&, Feature&) {});
        Float(C::Teleport, "tp.y", "Y", {}, 0.0f, -20000.0f, 20000.0f, 10.0f, [](Ctx&, Feature&) {});
        Float(C::Teleport, "tp.z", "Z", {}, 50.0f, -500.0f, 5000.0f, 5.0f, [](Ctx&, Feature&) {});
        Action(C::Teleport, "tp.go", "Go to X Y Z", {"SET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            MoveTo(c, V(Find("tp.x")->f, Find("tp.y")->f, Find("tp.z")->f));
        });
        Action(C::Teleport, "tp.fill", "Copy current position to X Y Z", {"GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            Vec3 p = A::GET_ENTITY_COORDS(c.Target(), true);
            Find("tp.x")->f = p.x; Find("tp.y")->f = p.y; Find("tp.z")->f = p.z;
        });
        Action(C::Teleport, "tp.streamed", "Go to X Y Z (engine teleport, loads the area)", {"START_PLAYER_TELEPORT", "GET_PLAYER_INDEX", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) {
                   A::START_PLAYER_TELEPORT(A::GET_PLAYER_INDEX(), V(Find("tp.x")->f, Find("tp.y")->f, Find("tp.z")->f),
                                            A::GET_ENTITY_HEADING(c.ped), true, true, true, false, false, true);
               }).checked = "2026-12-06: (1,1,1,0,0,1), the form most game scripts pass, put the player at the point and on the ground; with all six false the player fell under the map";
        Action(C::Teleport, "tp.streamedstop", "Cancel engine teleport", {"STOP_PLAYER_TELEPORT"}, [](Ctx&, Feature&) { A::STOP_PLAYER_TELEPORT(); });
        Float(C::Teleport, "tp.heading", "Heading (degrees)", {"SET_ENTITY_HEADING"}, 0.0f, 0.0f, 359.0f, 15.0f,
              [](Ctx& c, Feature& f) { A::SET_ENTITY_HEADING(c.Target(), f.f * kDegToRad); });  // radians on both sides: the getter is atan2 folded into [0, 2pi) (0x142084FA0), the setter wraps with pi and 2pi (0x143C27550)
        // SET_ENTITY_COORDS puts the entity's base at the point, and GET_ENTITY_COORDS gives its centre (about
        // 1 m higher for a ped). Setting what was read every frame lifted a frozen ped 1 m per frame, and after
        // 13 such frames the call never came back: the game stopped 30 s later (2026-12-06). It also hung without
        // the lift, after 3 s of moving a frozen ped. So the entity is not frozen: gravity and collision off hold
        // it in the air (a ped stayed at 6.89 m for 5 s). The wanted point is kept here, the entity is moved only
        // while there is input, and the height the call adds is measured from the frame after it.
        Toggle(C::Teleport, "tp.noclip", "No-clip (W/S or left stick, along the camera)",
               {"SET_PED_GRAVITY", "SET_VEHICLE_GRAVITY", "SET_ENTITY_COLLISION", "SET_ENTITY_COORDS", "GET_ENTITY_COORDS", "GET_GAMEPLAY_CAM_ROT",
                "GET_CONTROL_NORMAL"},
               Hold::Frame, [this](Ctx& c, Feature& f) {
                   constexpr std::uint32_t kMoveUD = 0xFDA83190u;  // INPUT_MOVE_UD
                   auto hold = [](const Ref& e, bool vehicle, bool on) {
                       if (vehicle) A::SET_VEHICLE_GRAVITY(e, !on);
                       else A::SET_PED_GRAVITY(e, !on);
                       A::SET_ENTITY_COLLISION(e, !on, !on, false);
                   };
                   Ref t = c.Target();
                   if (!f.on || (noclip_.on && !Same(t, noclip_.entity))) {  // switched off, or got in or out of a vehicle
                       if (noclip_.on) hold(noclip_.entity, noclip_.vehicle, false);
                       noclip_ = Noclip{};
                       if (!f.on) return;
                   }
                   Vec3 at = A::GET_ENTITY_COORDS(t, true);
                   if (!noclip_.on) {
                       noclip_.on = true;
                       noclip_.entity = t;
                       noclip_.vehicle = c.inVehicle;
                       noclip_.want = at;
                       hold(t, c.inVehicle, true);
                   }
                   if (noclip_.moved) {
                       noclip_.moved = false;
                       const float dx = at.x - noclip_.want.x, dy = at.y - noclip_.want.y, dz = at.z - noclip_.want.z;
                       if (dx * dx + dy * dy < 0.25f && std::fabs(dz) < 2.0f)
                           noclip_.lift += dz;  // held in place, so the difference is what the last move added
                       else
                           noclip_.want = at;  // the core left the move out (an update job was pending): go on from here
                   }
                   const float input = noclipInput_ - A::GET_CONTROL_NORMAL(0, kMoveUD);
                   const float step = Find("tp.step")->f * std::min(c.dt, 0.1f) * input;
                   if (std::fabs(step) < 1e-4f) return;
                   // glide along the camera direction at `tp.step` metres per second
                   Vec3 rot = A::GET_GAMEPLAY_CAM_ROT(2);
                   float yaw = rot.z * 0.0174532925f, pitch = rot.x * 0.0174532925f;
                   Vec3 dir = V(-std::sin(yaw) * std::cos(pitch), std::cos(yaw) * std::cos(pitch), std::sin(pitch));
                   noclip_.want = Add(noclip_.want, Mul(dir, step));
                   MoveKeepingTasks(c, V(noclip_.want.x, noclip_.want.y, noclip_.want.z - noclip_.lift));
                   noclip_.moved = true;
               })
            .guess = true;  // camera rotation order 2 and the Euler convention are GTA V's

        // ============================================================ TIME
        Int(C::Time, "time.hour", "Hour", {"SET_CLOCK_TIME", "GET_CLOCK_MINUTES"}, 12, 0, 23, 1,
            [](Ctx&, Feature& f) { A::SET_CLOCK_TIME(f.i, A::GET_CLOCK_MINUTES(), 0, false); });
        Int(C::Time, "time.minute", "Minute", {"SET_CLOCK_TIME", "GET_CLOCK_HOURS"}, 0, 0, 59, 5,
            [](Ctx&, Feature& f) { A::SET_CLOCK_TIME(A::GET_CLOCK_HOURS(), f.i, 0, false); });
        Action(C::Time, "time.plus1", "Forward one hour", {"ADD_TO_CLOCK_TIME"}, [](Ctx&, Feature&) { A::ADD_TO_CLOCK_TIME(1, 0, 0); });
        Action(C::Time, "time.minus1", "Back one hour", {"SET_CLOCK_TIME", "GET_CLOCK_HOURS", "GET_CLOCK_MINUTES"}, [](Ctx&, Feature&) {
            A::SET_CLOCK_TIME((A::GET_CLOCK_HOURS() + 23) % 24, A::GET_CLOCK_MINUTES(), 0, false);
        });
        ChoiceList(C::Time, "time.preset", "Preset", {"SET_CLOCK_TIME"}, {"Dawn 06:00", "Morning 09:00", "Noon 12:00", "Afternoon 16:00", "Dusk 19:30", "Midnight 00:00"},
                   [](Ctx&, Feature& f) {
                       static const int hm[][2] = {{6, 0}, {9, 0}, {12, 0}, {16, 0}, {19, 30}, {0, 0}};
                       A::SET_CLOCK_TIME(hm[f.i][0], hm[f.i][1], 0, false);
                   });
        // Once per switch, not held. The native sets the global pause flag and then a flag on the calling script's
        // instance (0x1429974E0). After a script with no such instance the second write faults (2026-12-06: the
        // fault left the native lock held and the game stopped; the core now releases it), so it waits for a
        // tick that has one.
        Toggle(C::Time, "time.pause", "Freeze clock", {"PAUSE_CLOCK"}, Hold::None, [this](Ctx&, Feature& f) {
            const bool on = f.on;
            OnOwnerTick([on](Ctx&) { A::PAUSE_CLOCK(on, false); });
        });
        Float(C::Time, "time.scale", "Game speed", {"SET_TIME_SCALE"}, 1.0f, 0.05f, 1.0f, 0.05f,
              [](Ctx&, Feature& f) { A::SET_TIME_SCALE(f.f); });
        Toggle(C::Time, "time.holdscale", "Hold game speed", {"SET_TIME_SCALE"}, Hold::Frame, [this](Ctx&, Feature& f) {
            A::SET_TIME_SCALE(f.on ? Find("time.scale")->f : 1.0f);
        });
        Toggle(C::Time, "time.sync", "Follow system clock", {"SET_CLOCK_TIME"}, Hold::Interval, [](Ctx&, Feature& f) {
            if (!f.on) return;
            std::time_t t = std::time(nullptr);
            std::tm lt{};
#if defined(_WIN32)
            localtime_s(&lt, &t);
#else
            localtime_r(&t, &lt);
#endif
            A::SET_CLOCK_TIME(lt.tm_hour, lt.tm_min, lt.tm_sec, false);
        });

        // ============================================================ WEATHER
        std::vector<std::string> weatherNames;  // the script-set types first (kWeatherTypes order), then the other base types
        for (const NamedHash& w : kWeatherList) weatherNames.emplace_back(w.name);
        ChoiceList(C::Weather, "weather.type", "Weather", {"SET_WEATHER_TYPE"}, std::move(weatherNames), [](Ctx&, Feature& f) {
            // (hash, bool, bool, bool, transition seconds, bool, bool). (h, 1, 1, 0, 0, 0, 1) is the form scripts use most
            // (34 of 55 literal call sites); the earlier (1, 0, 1, 0, 0, 0) had no readable effect in game (run 33).
            std::uint32_t h = WeatherAt(f.i);
            if (h) A::SET_WEATHER_TYPE(h, true, true, false, 0.0f, false, true);
        }).checked = "2026-11-26: each type gives its own weather read-back (SUNNY 0x57F53C65, OVERCAST 0x5EBC0DF0, FOG 0x9033FF87)";
        // The getter reports a different hash than the one set (above): it names the weather the game resolves to.
        Toggle(C::Weather, "weather.hold", "Hold selected weather", {"SET_WEATHER_TYPE"}, Hold::Interval, [this](Ctx&, Feature& f) {
            std::uint32_t h = WeatherAt(Find("weather.type")->i);
            if (f.on && h) A::SET_WEATHER_TYPE(h, true, true, false, 0.0f, false, true);
        }).checked = "2026-11-26: same call as Weather, re-applied";
        // VI-Patch "Weather fix" repairs the game's own season logic in code. The nearest thing natives give is
        // variety: a new random weather every few minutes.
        Int(C::Weather, "weather.cyclemin", "Weather cycle: minutes between changes", {}, 10, 1, 120, 1, [](Ctx&, Feature&) {});
        Toggle(C::Weather, "weather.cycle", "Weather cycle: random weather on a timer", {"SET_RANDOM_WEATHER_TYPE"}, Hold::Frame,
               [this](Ctx& c, Feature& f) {
                   if (!f.on || c.nowMs < weatherCycleNext_) return;
                   weatherCycleNext_ = c.nowMs + static_cast<std::uint32_t>(Find("weather.cyclemin")->i) * 60000u;
                   A::SET_RANDOM_WEATHER_TYPE(false, false);
               });
        Action(C::Weather, "weather.random", "Random weather", {"SET_RANDOM_WEATHER_TYPE"}, [](Ctx&, Feature&) { A::SET_RANDOM_WEATHER_TYPE(false, false); });
        Action(C::Weather, "weather.clear", "Clear weather override", {"CLEAR_OVERRIDE_WEATHER", "CLEAR_WEATHER_TYPE_PERSIST"}, [](Ctx&, Feature&) {
            A::CLEAR_OVERRIDE_WEATHER();
            A::CLEAR_WEATHER_TYPE_PERSIST();
        });
        // SET_RAIN and SET_WIND_SPEED have no readable effect, set once or every frame (GET_RAIN_LEVEL stayed 0,
        // GET_WIND_SPEED kept its drift; runs 33, 52 and 2026-12-06). The weather type does move both: SUNNY
        // reads rain 0 / wind 1.4, THUNDERSTORM 0.4 / 9.7, HURRICANE 1.0 / 30.5. So these two pick the weather
        // that has the level asked for, and still pass the value to the native.
        Float(C::Weather, "weather.rain", "Rain (0 none, from 0.2 storm, from 0.7 hurricane; sets the weather)", {"SET_RAIN", "SET_WEATHER_TYPE"},
              0.0f, 0.0f, 1.0f, 0.1f, [](Ctx&, Feature& f) {
                  A::SET_RAIN(f.f);
                  SetWeatherNow(f.f >= 0.7f ? kWeatherHurricane : f.f >= 0.2f ? kWeatherThunderstorm : kWeatherSunny);
              })
            .checked = "2026-12-06: GET_RAIN_LEVEL 0 in SUNNY, 0.37 to 0.47 in THUNDERSTORM, 1.0 in HURRICANE";
        Float(C::Weather, "weather.wind", "Wind (below 6 calm, from 6 storm, from 20 hurricane; sets the weather)", {"SET_WIND_SPEED", "SET_WEATHER_TYPE"},
              0.0f, 0.0f, 30.0f, 1.0f, [](Ctx&, Feature& f) {
                  A::SET_WIND_SPEED(f.f);
                  SetWeatherNow(f.f >= 20.0f ? kWeatherHurricane : f.f >= 6.0f ? kWeatherThunderstorm : kWeatherSunny);
              })
            .checked = "2026-12-06: GET_WIND_SPEED 1.4 in SUNNY, 9.7 in THUNDERSTORM, 30.5 in HURRICANE";
        Float(C::Weather, "weather.winddir", "Wind direction", {"SET_WIND_DIRECTION"}, 0.0f, 0.0f, 6.28f, 0.2f, [](Ctx&, Feature& f) { A::SET_WIND_DIRECTION(f.f); });

        // ============================================================ WORLD
        Float(C::World, "world.traffic", "Traffic density", {}, 1.0f, 0.0f, 3.0f, 0.1f, [](Ctx&, Feature&) {});
        Toggle(C::World, "world.holdtraffic", "Apply traffic density",
               {"SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME", "SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME", "SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME"},
               Hold::Frame, [this](Ctx&, Feature& f) {
                   if (!f.on) return;
                   float d = Find("world.traffic")->f;
                   A::SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME(d);
                   A::SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME(d);
                   A::SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME(d);
               });
        Float(C::World, "world.peds", "Pedestrian density", {}, 1.0f, 0.0f, 3.0f, 0.1f, [](Ctx&, Feature&) {});
        Toggle(C::World, "world.holdpeds", "Apply pedestrian density",
               {"SET_PED_DENSITY_MULTIPLIER_THIS_FRAME", "SET_SCENARIO_PED_DENSITY_MULTIPLIER_THIS_FRAME"}, Hold::Frame,
               [this](Ctx&, Feature& f) {
                   if (!f.on) return;
                   float d = Find("world.peds")->f;
                   A::SET_PED_DENSITY_MULTIPLIER_THIS_FRAME(d);
                   A::SET_SCENARIO_PED_DENSITY_MULTIPLIER_THIS_FRAME(d);
               });
        Toggle(C::World, "world.flee", "Everyone flees from player", {"SET_ALL_RANDOM_PEDS_FLEE_THIS_FRAME"}, Hold::Frame,
               [](Ctx& c, Feature& f) {
                   if (f.on) A::SET_ALL_RANDOM_PEDS_FLEE_THIS_FRAME(c.ped);
               });
        Toggle(C::World, "world.holdambient", "Apply pedestrian density to ambient peds too", {"_SET_AMBIENT_PED_DENSITY_MULTIPLIER_THIS_FRAME"}, Hold::Frame,
               [this](Ctx&, Feature& f) {
                   if (f.on) A::_SET_AMBIENT_PED_DENSITY_MULTIPLIER_THIS_FRAME(Find("world.peds")->f);
               });
        Float(C::World, "world.radius", "Radius (m)", {}, 30.0f, 5.0f, 300.0f, 5.0f, [](Ctx&, Feature&) {});
        Action(C::World, "world.cleararea", "Clear area", {"CLEAR_AREA", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            // The last argument is a bit mask of what to clear (0x145A9A300 hands it to the query): 0 clears nothing
            // (runs 33, 52). 0x0B5C0583 is the mask shipped scripts pass most often (44 of 150 literal call sites).
            A::CLEAR_AREA(A::GET_ENTITY_COORDS(c.ped, true), Find("world.radius")->f, 0x0B5C0583);
        });  // confirmed in game with this mask (run 54: 4 vehicles within 80 m -> 0); what each bit clears is not known
        Action(C::World, "world.killpeds", "Kill nearby pedestrians", {"SET_ENTITY_HEALTH", "GET_ENTITY_COORDS"}, [this, none](Ctx& c, Feature&) {
            for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, Find("world.radius")->f, true)) A::SET_ENTITY_HEALTH(p, 0, none, false, false);
        });
        // Deleting takes the address of a 16-byte reference and clears it (0x144AB70F0). The player's own
        // vehicle was not removed in run 55; these work on the entities around the player instead.
        // Run 56: the vehicles stayed and the ped delete faulted 56 times and ended the game. Both came from calling
        // on a tick with no owning script (the faults left the native lock held). They wait for an owner tick now.
        Action(C::World, "world.deletevehicles", "Delete nearby vehicles", {"DELETE_VEHICLE", "SET_ENTITY_AS_MISSION_ENTITY", "GET_ENTITY_COORDS"},
               [this](Ctx&, Feature&) { DeleteNearby(SHVI_ENTITY_VEHICLE, "vehicles"); });
        Action(C::World, "world.deletepeds", "Delete nearby pedestrians", {"DELETE_PED", "SET_ENTITY_AS_MISSION_ENTITY", "GET_ENTITY_COORDS"},
               [this](Ctx&, Feature&) { DeleteNearby(SHVI_ENTITY_PED, "pedestrians"); });
        Action(C::World, "world.freezepeds", "Stop nearby pedestrians", {"CLEAR_PED_TASKS_IMMEDIATELY", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, Find("world.radius")->f, true)) A::CLEAR_PED_TASKS_IMMEDIATELY(p, false, false);
        });
        Action(C::World, "world.explodevehicles", "Explode nearby vehicles", {"EXPLODE_VEHICLE", "GET_ENTITY_COORDS"}, [this, none](Ctx& c, Feature&) {
            for (const Ref& v : Nearby(c, SHVI_ENTITY_VEHICLE, Find("world.radius")->f, true)) A::EXPLODE_VEHICLE(v, true, false, none);
        });
        Action(C::World, "world.repairvehicles", "Repair nearby vehicles", {"SET_VEHICLE_FIXED", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            for (const Ref& v : Nearby(c, SHVI_ENTITY_VEHICLE, Find("world.radius")->f, false)) A::SET_VEHICLE_FIXED(v);
        });
        Action(C::World, "world.launchvehicles", "Launch nearby vehicles", {"SET_ENTITY_VELOCITY", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            for (const Ref& v : Nearby(c, SHVI_ENTITY_VEHICLE, Find("world.radius")->f, true)) A::SET_ENTITY_VELOCITY(v, V(0, 0, 25.0f));
        }).checked = "2026-12-06: parked vehicles rose 13 m in 0.6 s; traffic driving on a road ignores it";
        Int(C::World, "world.explosiontype", "Explosion type", {}, 0, 0, 80, 1, [](Ctx&, Feature&) {});
        Action(C::World, "world.explosion", "Explosion ahead", {"ADD_EXPLOSION", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR"},
               [this](Ctx& c, Feature&) {
                   Vec3 p = Add(A::GET_ENTITY_COORDS(c.ped, true), Mul(A::GET_ENTITY_FORWARD_VECTOR(c.ped), 12.0f));
                   A::ADD_EXPLOSION(p, Find("world.explosiontype")->i, 1.0f, true, false, 1.0f);
               });
        // SET_GRAVITY_LEVEL stores a level that nothing in this build reads (2026-12-06). SET_VEHICLE_GRAVITY does
        // work per vehicle, so "none" switches it off for every vehicle nearby (StepGravity).
        ChoiceList(C::World, "world.gravity", "Gravity for vehicles nearby", {"SET_VEHICLE_GRAVITY"}, {"Normal", "None"},
                   [this](Ctx&, Feature& f) {
                       gravityLevel_ = f.i;
                       gravityRestore_ = true;
                   })
            .checked = "2026-12-06: a launched car came back down in 1.6 s at normal; at none it rose to 5.99 m and stayed there. Back at normal it comes down when it next moves";
        // SET_GAME_PAUSED stops the scripts this runs on, so nothing could switch it off again (2026-12-06).
        // Game speed 0 stops the world and leaves the scripts running.
        Toggle(C::World, "world.pause", "Pause game (freeze the world)", {"SET_TIME_SCALE"}, Hold::Frame, [this](Ctx&, Feature& f) {
            Feature* hold = Find("time.holdscale");
            A::SET_TIME_SCALE(f.on ? 0.0f : hold && hold->on ? Find("time.scale")->f : 1.0f);
        }).checked = "2026-12-06: GET_GAME_TIMER moved 19 ms in 3 s at speed 0 and the trainer still answered";

        Action(C::World, "world.stopfires", "Put out fires nearby", {"STOP_FIRE_IN_RANGE", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            A::STOP_FIRE_IN_RANGE(A::GET_ENTITY_COORDS(c.ped, true), Find("world.radius")->f);
        });
        Toggle(C::World, "world.nocops", "No random police", {"SET_CREATE_RANDOM_COPS"}, Hold::Interval,
               [](Ctx&, Feature& f) { A::SET_CREATE_RANDOM_COPS(!f.on); });
        Toggle(C::World, "world.notrains", "No random trains", {"SET_RANDOM_TRAINS"}, Hold::Interval,
               [](Ctx&, Feature& f) { A::SET_RANDOM_TRAINS(!f.on); });
        Toggle(C::World, "world.noboats", "No random boats", {"SET_RANDOM_BOATS"}, Hold::Interval,
               [](Ctx&, Feature& f) { A::SET_RANDOM_BOATS(!f.on); });

        // ============================================================ MISC
        Float(C::Misc, "misc.camshake", "Camera shake", {"SET_GAMEPLAY_CAM_SHAKE_AMPLITUDE"}, 0.0f, 0.0f, 5.0f, 0.25f,
              [](Ctx&, Feature& f) { A::SET_GAMEPLAY_CAM_SHAKE_AMPLITUDE(f.f); });
        Action(C::Misc, "misc.stopshake", "Stop camera shake", {"STOP_GAMEPLAY_CAM_SHAKING"},
               [](Ctx&, Feature&) { A::STOP_GAMEPLAY_CAM_SHAKING(true); });
        // VI-Patch "No Camera Shake" returns from the shake functions; this stops the gameplay camera's shake every frame.
        Toggle(C::Misc, "misc.noshake", "No camera shake", {"STOP_GAMEPLAY_CAM_SHAKING"}, Hold::Frame,
               [](Ctx&, Feature& f) { if (f.on) A::STOP_GAMEPLAY_CAM_SHAKING(true); });
        { std::vector<std::string> looks;
          for (const ColourFilter& cf : kColourFilters) looks.emplace_back(cf.label);
          ChoiceList(C::Misc, "misc.filter", "Colour filter", {"SET_TRANSITION_TIMECYCLE_MODIFIER", "SET_TIMECYCLE_MODIFIER_STRENGTH", "CLEAR_TIMECYCLE_MODIFIER"},
                     std::move(looks), [this](Ctx&, Feature&) { ApplyColourFilter(); }).guess = true; }  // the second argument is taken for a blend time
        Toggle(C::Misc, "misc.filterhold", "Keep colour filter", {"SET_TRANSITION_TIMECYCLE_MODIFIER", "SET_TIMECYCLE_MODIFIER_STRENGTH", "CLEAR_TIMECYCLE_MODIFIER"},
               Hold::Interval, [this](Ctx&, Feature& f) { if (f.on) ApplyColourFilter(); }).guess = true;  // the game's own effects replace the modifier
        Toggle(C::Misc, "misc.freecam", "Free camera (look and move sticks, W/S)",
               {"CREATE_CAMERA", "DESTROY_CAM", "SET_CAM_ACTIVE", "SET_CAM_COORD", "SET_CAM_ROT", "SET_CAM_FOV", "RENDER_SCRIPT_CAMS", "GET_GAMEPLAY_CAM_COORD",
                "GET_GAMEPLAY_CAM_ROT", "GET_GAMEPLAY_CAM_FOV", "GET_CONTROL_NORMAL", "FREEZE_ENTITY_POSITION"},
               Hold::Frame, [this](Ctx& c, Feature& f) { StepFreecam(c, f); })
            .guess = true;  // GTA V's argument forms, rotation order 2 and degrees; the control index 0
        Float(C::Misc, "misc.freecamspeed", "Free camera speed (m/s)", {}, 10.0f, 1.0f, 200.0f, 5.0f, [](Ctx&, Feature&) {});
        Float(C::Misc, "misc.freecamfov", "Free camera field of view", {}, 50.0f, 10.0f, 130.0f, 5.0f, [](Ctx&, Feature&) {});
        Action(C::Misc, "misc.clearfx", "Clear screen effects", {"ANIMPOSTFX_STOP_ALL", "CLEAR_TIMECYCLE_MODIFIER"}, [](Ctx&, Feature&) {
            A::ANIMPOSTFX_STOP_ALL();
            A::CLEAR_TIMECYCLE_MODIFIER();
        });
        Float(C::Misc, "misc.tcstrength", "Colour filter strength", {"SET_TIMECYCLE_MODIFIER_STRENGTH"}, 1.0f, 0.0f, 2.0f, 0.1f,
              [](Ctx&, Feature& f) { A::SET_TIMECYCLE_MODIFIER_STRENGTH(f.f); });
        Action(C::Misc, "misc.radionext", "Next radio station", {"SKIP_RADIO_FORWARD"}, [](Ctx&, Feature&) { A::SKIP_RADIO_FORWARD(); });
        Action(C::Misc, "misc.logpos", "Log position", {"GET_ENTITY_COORDS", "GET_ENTITY_HEADING"}, [](Ctx& c, Feature&) {
            Vec3 p = A::GET_ENTITY_COORDS(c.Target(), true);
            char b[128];
            std::snprintf(b, sizeof(b), "trainer: position %.3f, %.3f, %.3f heading %.1f deg", p.x, p.y, p.z, A::GET_ENTITY_HEADING(c.Target()) * kRadToDeg);
            Log(b);
        });
        Action(C::Misc, "misc.logmodel", "Log model of player and vehicle", {"GET_ENTITY_MODEL"}, [this](Ctx& c, Feature&) {
            Log("trainer: ped model " + M(ModelOf(c.ped)) + ", vehicle model " + (c.inVehicle ? M(ModelOf(c.veh)) : std::string("none")) +
                " (a name or the 64-bit key works in trainer_models.txt)");
        });
        Action(C::Misc, "misc.character", "Log current character", {"VI_GET_PLAYER_CHARACTER_HASH", "GET_PLAYER_INDEX"}, [](Ctx&, Feature&) {
            std::uint32_t h = static_cast<std::uint32_t>(A::VI_GET_PLAYER_CHARACTER_HASH(A::GET_PLAYER_INDEX()));
            char b[96];
            std::snprintf(b, sizeof(b), "trainer: playing as %s (0x%08X)", CharacterName(h), h);
            Log(b);
        });
        // Read-only: logs what the getters return, each only if its native is bound. For checking names in a run.
        Action(C::Misc, "misc.probe", "Log a read-only probe of the player", {"GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            auto has = [this](const char* n) { return exists_(n); };
            char b[256];
            Vec3 p = A::GET_ENTITY_COORDS(c.ped, true);
            std::snprintf(b, sizeof(b), "trainer: probe pos %.2f %.2f %.2f", p.x, p.y, p.z);
            Log(b);
            if (has("GET_ENTITY_HEALTH") && has("GET_ENTITY_MAX_HEALTH")) {
                std::snprintf(b, sizeof(b), "trainer: probe health %d / %d", A::GET_ENTITY_HEALTH(c.ped), A::GET_ENTITY_MAX_HEALTH(c.ped, false));
                Log(b);
            }
            if (has("VI_GET_SECONDARY_PLAYER_PED")) {
                Ref o = A::VI_GET_SECONDARY_PLAYER_PED();
                if (!Valid(o)) Log("trainer: probe second character: none");
                else {
                    Vec3 q = A::GET_ENTITY_COORDS(o, false);
                    std::snprintf(b, sizeof(b), "trainer: probe second character: %s the player ped, model 0x%08X, at %.1f %.1f %.1f",
                                  (o.lo == c.ped.lo && o.hi == c.ped.hi) ? "IS" : "is NOT", has("GET_ENTITY_MODEL") ? A::GET_ENTITY_MODEL(o) : 0, q.x, q.y, q.z);
                    Log(b);
                }
            }
            if (has("VI_GET_PLAYER_SPECIAL_ABILITY_AMOUNT") && has("IS_SPECIAL_ABILITY_ACTIVE") && has("IS_SPECIAL_ABILITY_ENABLED")) {
                std::snprintf(b, sizeof(b), "trainer: probe ability 0: amount %.3f enabled %d active %d | ability 1: amount %.3f enabled %d active %d",
                              A::VI_GET_PLAYER_SPECIAL_ABILITY_AMOUNT(c.ped, 0), A::IS_SPECIAL_ABILITY_ENABLED(c.ped, 0) ? 1 : 0,
                              A::IS_SPECIAL_ABILITY_ACTIVE(c.ped, 0) ? 1 : 0, A::VI_GET_PLAYER_SPECIAL_ABILITY_AMOUNT(c.ped, 1),
                              A::IS_SPECIAL_ABILITY_ENABLED(c.ped, 1) ? 1 : 0, A::IS_SPECIAL_ABILITY_ACTIVE(c.ped, 1) ? 1 : 0);
                Log(b);
            }
            if (has("VI_GET_PLAYER_CHARACTER_HASH")) {
                std::snprintf(b, sizeof(b), "trainer: probe player character 0x%08X, player model 0x%08X", A::VI_GET_PLAYER_CHARACTER_HASH(0),
                              has("GET_ENTITY_MODEL") ? A::GET_ENTITY_MODEL(c.ped) : 0);
                Log(b);
            }
            if (has("GET_PLAYER_WANTED_LEVEL")) {
                std::snprintf(b, sizeof(b), "trainer: probe wanted level %d", A::GET_PLAYER_WANTED_LEVEL(c.ped));
                Log(b);
            }
            if (has("GET_CLOCK_HOURS") && has("GET_CLOCK_MINUTES")) {
                std::snprintf(b, sizeof(b), "trainer: probe clock %02d:%02d", A::GET_CLOCK_HOURS(), A::GET_CLOCK_MINUTES());
                Log(b);
            }
            if (has("GET_ENTITY_HEADING") && has("GET_ENTITY_SPEED")) {
                float hd = A::GET_ENTITY_HEADING(c.ped);
                std::snprintf(b, sizeof(b), "trainer: probe heading %.3f rad (%.1f deg) speed %.2f", hd, hd * kRadToDeg, A::GET_ENTITY_SPEED(c.ped));
                Log(b);
            }
            if (has("GET_ENTITY_FORWARD_VECTOR")) {
                Vec3 f = A::GET_ENTITY_FORWARD_VECTOR(c.ped);
                std::snprintf(b, sizeof(b), "trainer: probe forward %.3f %.3f %.3f (length %.3f)", f.x, f.y, f.z, std::sqrt(f.x * f.x + f.y * f.y + f.z * f.z));
                Log(b);
            }
            if (has("GET_ENTITY_MODEL")) {
                std::snprintf(b, sizeof(b), "trainer: probe ped model 0x%08X", A::GET_ENTITY_MODEL(c.ped));
                Log(b);
            }
            if (has("GET_PLAYER_INDEX")) {
                int idx = A::GET_PLAYER_INDEX();
                std::snprintf(b, sizeof(b), "trainer: probe player index %d", idx);
                Log(b);
                if (has("VI_GET_PLAYER_CHARACTER_HASH")) {
                    std::uint32_t h = static_cast<std::uint32_t>(A::VI_GET_PLAYER_CHARACTER_HASH(idx));
                    std::snprintf(b, sizeof(b), "trainer: probe character 0x%08X (%s)", h, CharacterName(h));
                    Log(b);
                }
                if (has("GET_PLAYER_PED")) {
                    Ref pp = A::GET_PLAYER_PED(idx);
                    std::snprintf(b, sizeof(b), "trainer: probe GET_PLAYER_PED(index) %s PLAYER_PED_ID()", Same(pp, c.ped) ? "==" : "!=");
                    Log(b);
                }
            }
            if (has("VI_GET_PED_VITAL") && has("VI_GET_PED_VITAL_MAX"))
                for (int i = 0; i < kVitals; ++i) {
                    std::snprintf(b, sizeof(b), "trainer: probe vital %d = %.1f / %.1f", i, A::VI_GET_PED_VITAL(c.ped, i), A::VI_GET_PED_VITAL_MAX(c.ped, i));
                    Log(b);
                }
            if (has("IS_PED_IN_ANY_VEHICLE") && has("IS_PED_ON_FOOT") && has("IS_ENTITY_DEAD")) {
                std::snprintf(b, sizeof(b), "trainer: probe in vehicle %d, on foot %d, dead %d", A::IS_PED_IN_ANY_VEHICLE(c.ped, false, false, true) ? 1 : 0,
                              A::IS_PED_ON_FOOT(c.ped) ? 1 : 0, A::IS_ENTITY_DEAD(c.ped) ? 1 : 0);
                Log(b);
            }
            if (c.inVehicle && has("GET_ENTITY_SPEED")) {
                Vec3 vp = A::GET_ENTITY_COORDS(c.veh, false);
                std::snprintf(b, sizeof(b), "trainer: probe vehicle model 0x%08X at %.1f %.1f %.1f speed %.2f, engine %.0f body %.0f tank %.0f",
                              has("GET_ENTITY_MODEL") ? A::GET_ENTITY_MODEL(c.veh) : 0, vp.x, vp.y, vp.z, A::GET_ENTITY_SPEED(c.veh),
                              has("GET_VEHICLE_ENGINE_HEALTH") ? A::GET_VEHICLE_ENGINE_HEALTH(c.veh) : -1.0f,
                              has("GET_VEHICLE_BODY_HEALTH") ? A::GET_VEHICLE_BODY_HEALTH(c.veh) : -1.0f,
                              has("GET_VEHICLE_PETROL_TANK_HEALTH") ? A::GET_VEHICLE_PETROL_TANK_HEALTH(c.veh) : -1.0f);
                Log(b);
                if (has("GET_VEHICLE_DOOR_LOCK_STATUS") && has("IS_ENTITY_VISIBLE") && has("IS_ENTITY_DEAD")) {
                    std::snprintf(b, sizeof(b), "trainer: probe vehicle state lock %d visible %d dead %d", A::GET_VEHICLE_DOOR_LOCK_STATUS(c.veh),
                                  A::IS_ENTITY_VISIBLE(c.veh) ? 1 : 0, A::IS_ENTITY_DEAD(c.veh) ? 1 : 0);
                    Log(b);
                }
            } else {
                auto near = Nearby(c, SHVI_ENTITY_VEHICLE, 80.0f, true);
                auto nearPeds = Nearby(c, SHVI_ENTITY_PED, 80.0f, true);
                std::snprintf(b, sizeof(b), "trainer: probe not in a vehicle; %zu vehicles and %zu peds within 80 m", near.size(), nearPeds.size());
                Log(b);
            }
            if (has("IS_ENTITY_VISIBLE") && has("GET_ENTITY_ALPHA") && has("GET_ENTITY_COLLISION_DISABLED") && has("GET_ENTITY_CAN_BE_DAMAGED") &&
                has("GET_PED_ACCURACY")) {
                std::snprintf(b, sizeof(b), "trainer: probe state visible %d alpha %d collision-off %d can-be-damaged %d accuracy %d on-fire %d",
                              A::IS_ENTITY_VISIBLE(c.ped) ? 1 : 0, A::GET_ENTITY_ALPHA(c.ped), A::GET_ENTITY_COLLISION_DISABLED(c.ped) ? 1 : 0,
                              A::GET_ENTITY_CAN_BE_DAMAGED(c.ped) ? 1 : 0, A::GET_PED_ACCURACY(c.ped),
                              has("IS_ENTITY_ON_FIRE") && A::IS_ENTITY_ON_FIRE(c.ped) ? 1 : 0);
                Log(b);
            }
            if (has("GET_RAIN_LEVEL") && has("GET_WIND_SPEED") && has("GET_CLOCK_MINUTES") && has("GET_NEXT_WEATHER_TYPE_HASH_NAME") &&
                has("GET_PREV_WEATHER_TYPE_HASH_NAME")) {
                std::snprintf(b, sizeof(b), "trainer: probe world rain %.2f wind %.2f minutes %d weather prev 0x%08X next 0x%08X snow %.2f",
                              A::GET_RAIN_LEVEL(), A::GET_WIND_SPEED(), A::GET_CLOCK_MINUTES(), A::GET_PREV_WEATHER_TYPE_HASH_NAME(),
                              A::GET_NEXT_WEATHER_TYPE_HASH_NAME(), has("GET_SNOW_LEVEL") ? A::GET_SNOW_LEVEL() : -1.0f);
                Log(b);
            }
            if (has("GET_BEST_PED_WEAPON") && has("HAS_PED_GOT_WEAPON") && has("IS_PED_ARMED")) {
                int have = 0;
                std::uint32_t first = 0;
                for (const HashName& w : kWeapons)
                    if (A::HAS_PED_GOT_WEAPON(c.ped, w.hash, 0, false)) {
                        if (!have) first = w.hash;
                        ++have;
                    }
                std::snprintf(b, sizeof(b), "trainer: probe weapons best 0x%08X, has %d of %zu listed (first 0x%08X), armed %d",
                              A::GET_BEST_PED_WEAPON(c.ped, false, true), have, std::size(kWeapons), first, A::IS_PED_ARMED(c.ped, 7) ? 1 : 0);
                Log(b);
            }
            if (has("GET_GAMEPLAY_CAM_COORD") && has("GET_GAMEPLAY_CAM_FOV")) {
                Vec3 cam = A::GET_GAMEPLAY_CAM_COORD();
                std::snprintf(b, sizeof(b), "trainer: probe camera %.2f %.2f %.2f fov %.1f", cam.x, cam.y, cam.z, A::GET_GAMEPLAY_CAM_FOV());
                Log(b);
            }
            if (has("GET_FRAME_COUNT") && has("GET_GAME_TIMER") && has("GET_FRAME_TIME")) {
                std::snprintf(b, sizeof(b), "trainer: probe frame %d, game timer %d ms, frame time %.4f s", A::GET_FRAME_COUNT(), A::GET_GAME_TIMER(), A::GET_FRAME_TIME());
                Log(b);
            }
            if (has("IS_WAYPOINT_ACTIVE") && has("GET_MAX_WANTED_LEVEL") && has("IS_SCREEN_FADED_IN")) {
                std::snprintf(b, sizeof(b), "trainer: probe waypoint %d, max wanted %d, screen faded in %d", A::IS_WAYPOINT_ACTIVE() ? 1 : 0, A::GET_MAX_WANTED_LEVEL(),
                              A::IS_SCREEN_FADED_IN() ? 1 : 0);
                Log(b);
            }
            if (has("_GET_PED_STAMINA") && has("_GET_PED_MAX_STAMINA")) {
                std::snprintf(b, sizeof(b), "trainer: probe stamina %.1f / %.1f", A::_GET_PED_STAMINA(c.ped), A::_GET_PED_MAX_STAMINA(c.ped));
                Log(b);
            }
            // Read-backs for the experimental features (what each one should change).
            if (has("GET_WANTED_SCORE")) {
                std::snprintf(b, sizeof(b), "trainer: probe wanted score %d", A::GET_WANTED_SCORE(c.ped));
                Log(b);
            }
            if (has("_GET_CURRENT_PED_WEAPON_AMMO_TYPE") && has("GET_PED_AMMO_BY_TYPE")) {
                std::uint32_t at = A::_GET_CURRENT_PED_WEAPON_AMMO_TYPE(c.ped, Ref{});
                std::snprintf(b, sizeof(b), "trainer: probe current ammo type 0x%08X: %d rounds", at, at ? A::GET_PED_AMMO_BY_TYPE(c.ped, at) : -1);
                Log(b);
                int shown = 0;
                for (const HashName& a : kAmmoTypes) {
                    if (!a.hash || shown >= 6) continue;
                    int n = A::GET_PED_AMMO_BY_TYPE(c.ped, a.hash);
                    if (n <= 0) continue;
                    ++shown;
                    std::snprintf(b, sizeof(b), "trainer: probe ammo %s (0x%08X) %d", a.name, a.hash, n);
                    Log(b);
                }
            }
            if (has("IS_PLAYER_TELEPORT_ACTIVE") && has("IS_ENTITY_IN_WATER") && has("GET_ENTITY_HEIGHT_ABOVE_GROUND")) {
                std::snprintf(b, sizeof(b), "trainer: probe teleport active %d, in water %d, height above ground %.2f", A::IS_PLAYER_TELEPORT_ACTIVE() ? 1 : 0,
                              A::IS_ENTITY_IN_WATER(c.ped) ? 1 : 0, A::GET_ENTITY_HEIGHT_ABOVE_GROUND(c.ped, true));
                Log(b);
            }
            if (c.inVehicle && has("IS_VEHICLE_TYRE_BURST") && has("IS_VEHICLE_ALARM_ACTIVATED")) {
                int burst = 0;
                for (int w = 0; w < 8; ++w) burst += A::IS_VEHICLE_TYRE_BURST(c.veh, w, false) ? 1 : 0;
                std::snprintf(b, sizeof(b), "trainer: probe vehicle tyres burst %d, alarm %d, tyres can burst %d", burst, A::IS_VEHICLE_ALARM_ACTIVATED(c.veh) ? 1 : 0,
                              has("GET_VEHICLE_TYRES_CAN_BURST") && A::GET_VEHICLE_TYRES_CAN_BURST(c.veh) ? 1 : 0);
                Log(b);
            }
        });
        Action(C::Misc, "misc.counts", "Log entity counts", {}, [](Ctx&, Feature&) {
            char b[128];
            std::snprintf(b, sizeof(b), "trainer: %d peds, %d vehicles, %d objects", shvi::world_get_all(SHVI_ENTITY_PED, nullptr, 0),
                          shvi::world_get_all(SHVI_ENTITY_VEHICLE, nullptr, 0), shvi::world_get_all(SHVI_ENTITY_OBJECT, nullptr, 0));
            Log(b);
        });

        // Tried in the running game on 2026-12-06 (free roam, Lucia, each with a read-back) and found to do
        // nothing, or harm. They stay in the menu as blocked, with the reason, until someone finds the right call.
        static constexpr struct { const char* id; const char* why; } kTestedNoEffect[] = {
            {"veh.alarm", "no alarm: the native found under this name only sets a generic flag of the vehicle, and IS_VEHICLE_ALARM_ACTIVATED stayed 0"},
            {"player.abilityoff", "no effect: IS_SPECIAL_ABILITY_ENABLED stayed 1"},
        };
        for (const auto& t : kTestedNoEffect)
            if (Feature* f = Find(t.id); f && !f->blocked) f->blocked = t.why;
    }

    // Adds the model of every vehicle within 150 m that is not listed yet, to the menu list and to
    // shvi\trainer_models.txt when SetModelFile was called: "name  0xKEY" when the key has a known name.
    // Values the engine takes for one frame only: set once they did nothing (2026-12-06), so they are sent
    // every frame while they differ from their neutral value.
    static constexpr int kFillClipRounds = 999;  // the engine keeps what the clip holds
    struct Noclip { bool on = false; bool moved = false; bool vehicle = false; Ref entity{}; Vec3 want{}; float lift = 0.0f; };
    Noclip noclip_;
    float launchSpeed_ = 0.0f;
    float launchZ_ = 0.0f;
    decltype(Ctx::nowMs) launchLastMs_ = 0;
    void StepFrameHolds() {
        const Ctx& c = ctx_;
        // On foot the engine holds the player's ped to the ground: a velocity or a force gives a 1.4 m hop at
        // most (2026-12-06). The rise is done by moving the ped; the fall after it is the game's own.
        if (launchSpeed_ > 0.0f) {
            // SET_ENTITY_COORDS takes the ped's feet and GET_ENTITY_COORDS gives its centre, about 1 m higher:
            // adding a step to what was read lifted the ped 1 m more every frame (24 m, a fatal fall). The
            // height is kept here instead and only x and y are read.
            const float dt = std::clamp(static_cast<float>(c.nowMs - launchLastMs_) / 1000.0f, 0.0f, 0.1f);
            launchLastMs_ = c.nowMs;
            launchZ_ += launchSpeed_ * dt;
            Vec3 p = A::GET_ENTITY_COORDS(c.ped, true);
            MoveKeepingTasks(c, V(p.x, p.y, launchZ_));
            launchSpeed_ -= 9.8f * dt;
        }
        if (!c.inVehicle) return;
        if (Feature* f = Find("veh.steerbias"); f && f->available && f->f != 0.0f) A::SET_VEHICLE_STEER_BIAS(c.veh, f->f);
    }

    void CollectVehicleModels(const Ctx& c) {
        Feature* m = Find("spawn.model");
        if (models_.empty()) m->options.clear();
        int added = 0;
        for (Ref v : Nearby(c, SHVI_ENTITY_VEHICLE, 150.0f, false)) {
            ModelKey key = ModelOf(v);
            if (!key || std::find(models_.begin(), models_.end(), key) != models_.end()) continue;
            char hex[24];
            std::snprintf(hex, sizeof(hex), "0x%016llX", static_cast<unsigned long long>(key));
            const std::string name = names_.Name(key);
            const std::string e = name.empty() ? std::string(hex) : name + "  " + hex;
            models_.push_back(key);
            m->options.push_back(name.empty() ? e : name);
            listed_.push_back(MakeListed(name.empty() ? e : name, key));
            menuDirty = true;
            if (!modelFile_.empty())
                if (std::FILE* f = std::fopen(modelFile_.c_str(), "a")) { std::fprintf(f, "%s\n", e.c_str()); std::fclose(f); }
            ++added;
        }
        if (m->options.empty()) m->options.emplace_back("(list is empty)");
        if (m->i < 0 || m->i >= static_cast<int>(m->options.size())) m->i = 0;
        char b[96];
        std::snprintf(b, sizeof(b), "trainer: %d new vehicle model(s) listed, %zu in total", added, models_.size());
        Log(b);
    }
    std::string modelFile_;
    // Every entry of the model list; the "Vehicle class" row picks which of them the "Model" row shows.
    struct Listed {
        std::string text, group;  // group: the vehicle class, empty when unknown
        ModelKey key;
    };
    std::vector<Listed> listed_;
    // "CLASS - Name  0xKEY" shows as "Name" under CLASS. Without a prefix, a known vehicle gets its own class.
    Listed MakeListed(const std::string& entry, ModelKey key) const {
        const std::size_t dash = entry.find(" - ");
        if (dash != std::string::npos) {
            std::string text = entry.substr(dash + 3);
            if (const std::size_t hex = text.rfind(" 0x"); hex != std::string::npos) text.erase(hex);
            while (!text.empty() && text.back() == ' ') text.pop_back();
            return {text, entry.substr(0, dash), key};
        }
        const ModelName* known = FindModelByKey(key);
        return {entry, known && known->label ? known->group : "", key};
    }
    void FilterModels() {
        const Feature* cls = Find("spawn.class");
        Feature* m = Find("spawn.model");
        const std::string want = cls->i > 0 && cls->i < static_cast<int>(cls->options.size())
                                     ? cls->options[static_cast<std::size_t>(cls->i)] : std::string();
        models_.clear();
        m->options.clear();
        for (const Listed& l : listed_) {
            if (!want.empty() && l.group != want) continue;
            models_.push_back(l.key);
            m->options.push_back(l.text);
        }
        if (m->options.empty()) m->options.emplace_back("(list is empty)");
        m->i = 0;
        menuDirty = true;
    }
    std::vector<std::pair<std::string, ModelKey>> vehicleRows_;  // footer hint -> model, for PreviewModel

public:
    // The model list changed. A menu holds copies of the option lists, so the host must build it again.
    bool menuDirty = false;
    // The vehicle the selected menu row stands for, so the host can show a picture of it: the "Model" row of the
    // Spawn page, or a row of "Vehicles by name". 0 for every other row.
    ModelKey PreviewModel(const shvi::ui::Menu& menu) {
        const auto& items = menu.Current().Items();
        const int cursor = menu.Cursor();
        if (!menu.IsOpen() || cursor < 0 || cursor >= static_cast<int>(items.size())) return 0;
        const shvi::ui::Item& item = items[static_cast<std::size_t>(cursor)];
        if (const Feature* m = Find("spawn.model"); m && item.label == m->label) return SelectedModel();
        for (const auto& [hint, key] : vehicleRows_)
            if (item.hint == hint) return key;
        return 0;
    }
    void SetModelFile(std::string path) { modelFile_ = std::move(path); }
    // Model list for the spawner, one model per entry: a name, the joaat of a known name ("0x" + up to 8 hex
    // digits), the 64-bit key, or "name  0xKEY" (ModelNames::Resolve). Call before BuildMenu().
    void SetModelList(const std::vector<std::string>& entries) {
        listed_.clear();
        Feature* cls = Find("spawn.class");
        cls->options = {"All"};
        cls->i = 0;
        for (const auto& e : entries) {
            if (e.empty() || e[0] == '#' || e[0] == ';') continue;
            const ModelKey key = names_.Resolve(e);
            const std::string name = e[0] == '0' ? names_.Name(key) : std::string();  // a bare hash shows its name
            listed_.push_back(MakeListed(name.empty() ? e : name, key));
            const std::string& group = listed_.back().group;
            if (!group.empty() && std::find(cls->options.begin(), cls->options.end(), group) == cls->options.end())
                cls->options.push_back(group);
        }
        FilterModels();
    }

    // More model names than the built-in ped and vehicle tables: one name per entry (a name list file).
    void AddModelNames(const std::vector<std::string>& names) {
        for (const auto& n : names) names_.Add(n);
    }
    const ModelNames& Names() const { return names_; }

    // Spawn by the joaat of the model's name, a few metres ahead of the player:
    //     std::uint32_t model = 0xD7C0CDFF;  // cs_mandy
    //     t.SpawnPedNearby(model);
    // The joaat finds the name, the name gives the 64-bit key the game wants, and the request goes the same way
    // as the menu's (script wrapper, pinned task, retries). False: unknown joaat, or the spawn feature is not usable.
    bool SpawnPedNearby(std::uint32_t joaat) { return SpawnHash("spawn.ped", joaat); }
    bool SpawnVehicleNearby(std::uint32_t joaat) { return SpawnHash("spawn.vehicle", joaat); }
    bool SpawnObjectNearby(std::uint32_t joaat) { return SpawnHash("spawn.object", joaat); }
    // The same by text: a name ("cs_mandy"), a joaat ("0xD7C0CDFF") or a 64-bit key. kind: spawn.ped / .vehicle / .object.
    bool SpawnNearby(const std::string& kind, std::string_view model) { return SpawnModel(kind.c_str(), names_.Resolve(model)); }

    // For test commands (the plugin's "call" lines): the nearest other entity of a kind within 100 m, the entity
    // spawned last, and the player's position `ahead` metres along its forward vector. Script fiber only.
    Ref NearestEntity(std::uint32_t kind) {
        if (!Valid(ctx_.ped) || !exists_("GET_ENTITY_COORDS")) return {};
        auto v = Nearby(ctx_, kind, 100.0f, true);
        return v.empty() ? Ref{} : v.front();
    }
    Ref LastSpawned() const { return lastSpawned_; }
    Vec3 PlayerPosition(float ahead) {
        if (!Valid(ctx_.ped) || !exists_("GET_ENTITY_COORDS")) return {};
        Vec3 p = A::GET_ENTITY_COORDS(ctx_.ped, true);
        return ahead != 0.0f && exists_("GET_ENTITY_FORWARD_VECTOR") ? Add(p, Mul(A::GET_ENTITY_FORWARD_VECTOR(ctx_.ped), ahead)) : p;
    }

    // No-clip speed factor: -1 back, 0 stand, +1 forward. Set from the plugin's input handling.
    void SetNoclipInput(float v) { noclipInput_ = v; }

private:
    static constexpr int kSlots = 9;
    struct Slot {
        Vec3 pos{};
        float heading = 0;
        bool used = false;
    };
    std::vector<Feature> features_;
    std::vector<ModelKey> models_;
    ModelNames names_;
    Slot slots_[kSlots]{};
    Ctx ctx_;
    Exists exists_;
    Clock clock_;
    std::function<bool()> canScriptCall_;
    ScriptCall callScript_;
    NativeTaskFn nativeTask_;
    PinFn pinScript_;
    UnpinFn unpinScript_;
    std::string status_;
    std::string notice_;
    std::uint32_t noticeTime_ = 0;
    Ref registrationVehicle_{};
    std::uint32_t registrationStart_ = 0, registrationChecked_ = 0, registrationSerial_ = 0;
    std::uint32_t registrationGrant_ = 0, registrationPrevious_ = 0;
    bool registrationSent_ = false, registrationFinalized_ = false;
    std::uint32_t lastTick_ = 0;
    float noclipInput_ = 0.0f;
    bool haveCore_ = false;
};

}  // namespace trainer
