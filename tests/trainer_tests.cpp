// Trainer logic against a fake host: which natives each feature calls, with which cells, and that
// nothing is called when the native table does not bind what a feature needs.
#include "../samples/trainer/trainer.hpp"

#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

int g_fail = 0, g_checks = 0;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

// ------------------------------------------------------------------ fake host
struct Call {
    std::uint64_t hash;
    std::vector<std::uint64_t> args;
};
std::vector<Call> g_calls;
std::uint64_t g_hash;
std::vector<std::uint64_t> g_args;
alignas(16) std::uint64_t g_ret[4];
std::set<std::uint64_t> g_bound;
std::map<std::uint64_t, std::vector<std::uint64_t>> g_results;
std::vector<std::string> g_log;
std::vector<shvi_entity_ref> g_vehicles, g_peds;

std::uint64_t H(const char* n) { return shvi::sdk::EngineHash(n); }
void Init(std::uint64_t h) { g_hash = h; g_args.clear(); }
void Push(std::uint64_t v) { g_args.push_back(v); }
std::uint64_t* CallFn() {
    g_calls.push_back({g_hash, g_args});
    std::memset(g_ret, 0, sizeof(g_ret));
    if (auto it = g_results.find(g_hash); it != g_results.end())
        for (std::size_t i = 0; i < it->second.size() && i < 4; ++i) g_ret[i] = it->second[i];
    return g_ret;
}
int Exists(std::uint64_t h) { return g_bound.count(h) ? 1 : 0; }
void LogFn(const char* m) { g_log.emplace_back(m); }
int WorldGetAll(std::uint32_t kind, shvi_entity_ref* out, int max) {
    const auto& v = kind == SHVI_ENTITY_VEHICLE ? g_vehicles : g_peds;
    if (!out) return static_cast<int>(v.size());
    for (int i = 0; i < max && i < static_cast<int>(v.size()); ++i) out[i] = v[static_cast<std::size_t>(i)];
    return static_cast<int>(v.size());
}

shvi_api MakeApi() {
    shvi_api a{};
    a.size = sizeof(a);
    a.abi_major = SHVI_ABI_MAJOR;
    a.abi_minor = SHVI_ABI_MINOR;
    a.log = LogFn;
    a.native_init = Init;
    a.native_push64 = Push;
    a.native_call = CallFn;
    a.world_get_all = WorldGetAll;
    a.native_exists = Exists;
    a.script_wait = [](std::uint32_t) {};
    return a;
}

const shvi_entity_ref kPed{0x1111, 0x2222}, kVeh{0x3333, 0x4444};
std::uint64_t F(float f) { return shvi_f2u(f); }
std::uint64_t PackXY(float x, float y) { return F(x) | (F(y) << 32); }

const Call* Last(const char* name) {
    for (auto it = g_calls.rbegin(); it != g_calls.rend(); ++it)
        if (it->hash == H(name)) return &*it;
    return nullptr;
}
int Count(const char* name) {
    int n = 0;
    for (auto& c : g_calls) n += c.hash == H(name) ? 1 : 0;
    return n;
}

void Reset(bool bindAll) {
    g_calls.clear();
    g_results.clear();
    g_bound.clear();
    g_log.clear();
    g_vehicles.clear();
    g_peds.clear();
    g_results[H("PLAYER_PED_ID")] = {kPed.lo, kPed.hi};
    if (bindAll)
        for (const auto& m : trainer::kNativeMeta) g_bound.insert(H(m.name));
}

struct Fixture {
    shvi_api api = MakeApi();
    trainer::Trainer t;
    std::uint32_t now = 1000;
    explicit Fixture(bool bindAll = true, bool experimental = true) {
        Reset(bindAll);
        shvi::api() = &api;
        t.SetClock([this] { return now; });
        t.settings.allowExperimental = experimental;
        t.Refresh();
        t.Tick();
    }
    void Frame(std::uint32_t ms = 16) { now += ms; t.Tick(); }
};

// ------------------------------------------------------------------ tests
void TestMetaTable() {
    // sorted by name, so the binary search is valid
    for (std::size_t i = 1; i < sizeof(trainer::kNativeMeta) / sizeof(trainer::kNativeMeta[0]); ++i)
        CHECK(std::strcmp(trainer::kNativeMeta[i - 1].name, trainer::kNativeMeta[i].name) < 0);
    CHECK(trainer::ConfidenceOf("SET_ENTITY_HEALTH") == trainer::Conf::Verified);
    CHECK(trainer::ConfidenceOf("SET_VEHICLE_FIXED") == trainer::Conf::Corroborated);
    CHECK(trainer::ConfidenceOf("_REFILL_AMMO_IN_CURRENT_PED_WEAPON") == trainer::Conf::Guide);
    CHECK(trainer::ConfidenceOf("NO_SUCH_NATIVE") == trainer::Conf::Unknown);
}

void TestEveryNeedIsANamedNative() {
    Fixture fx;
    std::set<std::string> ids;
    for (auto& f : fx.t.Features()) {
        CHECK(ids.insert(f.id).second);  // ids are unique
        for (const char* n : f.needs) {
            bool known = trainer::ConfidenceOf(n) != trainer::Conf::Unknown;
            if (!known) std::printf("  feature %s needs unknown native %s\n", f.id.c_str(), n);
            CHECK(known);
        }
        CHECK(f.available || f.blocked);
    }
    CHECK(fx.t.Features().size() >= 90);
}

void TestNothingBoundMeansNothingCalled() {
    Fixture fx(false);
    for (auto& f : fx.t.Features()) CHECK(!f.available);
    std::size_t before = g_calls.size();
    for (auto& f : fx.t.Features()) {
        if (f.kind == trainer::Kind::Toggle) f.on = true;
        fx.t.Activate(f);
        CHECK(f.kind != trainer::Kind::Toggle || !f.on);  // a refused toggle falls back to off
    }
    fx.Frame();
    CHECK(g_calls.size() == before);  // not even PLAYER_PED_ID
    CHECK(fx.t.Label(*fx.t.Find("player.god")).rfind("[n/a] ", 0) == 0);
}

void TestMissingNativeDisablesOnlyItsFeatures() {
    Fixture fx;
    g_bound.erase(H("SET_VEHICLE_FIXED"));
    fx.t.Refresh();
    CHECK(!fx.t.Find("veh.repair")->available);
    CHECK(fx.t.Find("veh.repair")->missing == "SET_VEHICLE_FIXED");
    CHECK(!fx.t.Find("veh.autorepair")->available);
    CHECK(fx.t.Find("veh.clean")->available && fx.t.Find("player.god")->available);
}

void TestExperimentalGate() {
    Fixture fx(true, false);
    trainer::Feature* removeAmmo = fx.t.Find("weapon.removeammo");  // a guide-only name, no effect seen in game
    CHECK(removeAmmo->available && removeAmmo->experimental && !fx.t.Usable(*removeAmmo));
    CHECK(fx.t.Label(*removeAmmo).rfind("[locked] ", 0) == 0);
    CHECK(!fx.t.Activate(*removeAmmo) && Count("_REMOVE_ALL_PED_AMMO") == 0);
    trainer::Feature* god = fx.t.Find("player.god");  // behaviour-checked
    CHECK(!god->experimental && fx.t.Usable(*god));
    trainer::Feature* proofs = fx.t.Find("player.proofs");  // corroborated name, guessed argument
    CHECK(proofs->experimental);
    fx.t.settings.allowExperimental = true;
    CHECK(fx.t.Activate(*removeAmmo) && Count("_REMOVE_ALL_PED_AMMO") == 1);
    CHECK(fx.t.Label(*removeAmmo).rfind("[exp] ", 0) == 0);
}

void TestGodModeCellsAndReapply() {
    Fixture fx;
    CHECK(fx.t.Set("player.god", true));
    const Call* c = Last("SET_ENTITY_INVINCIBLE");
    CHECK(c && c->args == (std::vector<std::uint64_t>{kPed.lo, kPed.hi, 1}));
    int n = Count("SET_ENTITY_INVINCIBLE");
    fx.Frame(100);
    CHECK(Count("SET_ENTITY_INVINCIBLE") == n);  // inside the re-apply interval
    fx.Frame(800);
    CHECK(Count("SET_ENTITY_INVINCIBLE") == n + 1);
    CHECK(fx.t.Set("player.god", false));
    CHECK(Last("SET_ENTITY_INVINCIBLE")->args[2] == 0);
    n = Count("SET_ENTITY_INVINCIBLE");
    fx.Frame(2000);
    CHECK(Count("SET_ENTITY_INVINCIBLE") == n);  // off: not held
}

void TestHeal() {
    Fixture fx;
    g_results[H("GET_ENTITY_MAX_HEALTH")] = {350};
    CHECK(fx.t.Activate("player.heal"));
    const Call* c = Last("SET_ENTITY_HEALTH");
    // entity (2 cells), health, instigator (2 cells), two flags
    CHECK(c && c->args == (std::vector<std::uint64_t>{kPed.lo, kPed.hi, 350, 0, 0, 0, 0}));
}

void TestNeverWanted() {
    Fixture fx;
    g_results[H("GET_PLAYER_WANTED_LEVEL")] = {3};
    fx.t.Set("player.neverwanted", true);
    CHECK(Last("SET_MAX_WANTED_LEVEL")->args[0] == 0);
    CHECK(Count("CLEAR_PLAYER_WANTED_LEVEL") == 1);
    g_results[H("GET_PLAYER_WANTED_LEVEL")] = {0};
    fx.Frame(1000);
    CHECK(Count("CLEAR_PLAYER_WANTED_LEVEL") == 1);  // nothing to clear
    fx.t.Set("player.neverwanted", false);
    CHECK(Last("SET_MAX_WANTED_LEVEL")->args[0] == 5);
}

void TestVehicleFeaturesNeedAVehicle() {
    Fixture fx;
    fx.t.Activate("veh.repair");
    CHECK(Count("SET_VEHICLE_FIXED") == 0);  // on foot
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();
    CHECK(fx.t.Context().inVehicle);
    fx.t.Activate("veh.repair");
    CHECK(Last("SET_VEHICLE_FIXED")->args == (std::vector<std::uint64_t>{kVeh.lo, kVeh.hi}));
    CHECK(Last("SET_VEHICLE_ENGINE_HEALTH")->args == (std::vector<std::uint64_t>{kVeh.lo, kVeh.hi, F(1.0f)}));
    fx.t.Find("veh.boostspeed")->f = 60.0f;
    fx.t.Activate("veh.boost");
    CHECK(Last("SET_VEHICLE_FORWARD_SPEED")->args == (std::vector<std::uint64_t>{kVeh.lo, kVeh.hi, F(60.0f), 0}));
    fx.t.Activate("veh.opendoors");
    CHECK(Count("SET_VEHICLE_DOOR_OPEN") == 6);
}

void TestTeleportMovesTheVehicleWhenDriving() {
    Fixture fx;
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(10.0f, 20.0f), F(30.0f)};
    g_results[H("GET_ENTITY_FORWARD_VECTOR")] = {PackXY(0.0f, 1.0f), F(0.0f)};
    fx.t.Find("tp.step")->f = 5.0f;
    fx.t.Activate("tp.forward");
    const Call* c = Last("SET_ENTITY_COORDS");
    // entity, Vector3 (x,y packed + z), four flags, float
    CHECK(c && c->args.size() == 9);
    CHECK(c->args[0] == kPed.lo && c->args[1] == kPed.hi);
    CHECK(c->args[2] == PackXY(10.0f, 25.0f) && c->args[3] == F(30.0f));
    CHECK(c->args[8] == F(-1.0f));
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();
    fx.t.Activate("tp.up");
    c = Last("SET_ENTITY_COORDS");
    CHECK(c->args[0] == kVeh.lo && c->args[3] == F(35.0f));
    // slots
    fx.t.Find("tp.slot")->i = 3;
    fx.t.Activate("tp.load");
    CHECK(!g_log.empty() && g_log.back() == "trainer: slot is empty");
    fx.t.Activate("tp.save");
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(0.0f, 0.0f), F(0.0f)};
    fx.t.Activate("tp.load");
    c = Last("SET_ENTITY_COORDS");
    CHECK(c->args[2] == PackXY(10.0f, 20.0f) && c->args[3] == F(30.0f));
}

void TestWaypoint() {
    Fixture fx;
    g_results[H("IS_WAYPOINT_ACTIVE")] = {0};
    fx.t.Activate("tp.waypoint");
    CHECK(Count("SET_ENTITY_COORDS") == 0);
    g_results[H("IS_WAYPOINT_ACTIVE")] = {1};
    g_results[H("_GET_WAYPOINT_COORDS")] = {PackXY(100.0f, -200.0f), F(0.0f)};
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(1.0f, 2.0f), F(44.0f)};
    fx.t.Activate("tp.waypoint");
    const Call* c = Last("SET_ENTITY_COORDS");
    CHECK(c && c->args[2] == PackXY(100.0f, -200.0f) && c->args[3] == F(44.0f));  // keeps the height when the blip has none
}

void TestTimeAndWeather() {
    Fixture fx;
    g_results[H("GET_CLOCK_MINUTES")] = {42};
    fx.t.Find("time.hour")->i = 7;
    fx.t.Activate("time.hour");
    CHECK(Last("SET_CLOCK_TIME")->args == (std::vector<std::uint64_t>{7, 42, 0, 0}));
    fx.t.Find("time.preset")->i = 4;
    fx.t.Activate("time.preset");
    CHECK(Last("SET_CLOCK_TIME")->args == (std::vector<std::uint64_t>{19, 30, 0, 0}));
    fx.t.Find("weather.type")->i = 0;
    fx.t.Activate("weather.type");
    const Call* c = Last("SET_WEATHER_TYPE");
    CHECK(c && c->args.size() == 7 && c->args[0] == trainer::kWeatherTypes[0].hash);
    // per-frame hold
    fx.t.Find("time.scale")->f = 0.25f;
    fx.t.Set("time.holdscale", true);
    int n = Count("SET_TIME_SCALE");
    fx.Frame(); fx.Frame();
    CHECK(Count("SET_TIME_SCALE") == n + 2);
    CHECK(Last("SET_TIME_SCALE")->args[0] == F(0.25f));
}

// What VI-Patch does with code patches, done with natives where one exists.
void TestPatchEquivalents() {
    using namespace trainer;
    Fixture fx;
    // weather: every type has a name, the script-set ones keep their place, the other base types follow
    const auto& weather = fx.t.Find("weather.type")->options;
    CHECK(weather.size() == std::size(kWeatherList) && weather[0] == "AM_Clear");
    CHECK(std::find(weather.begin(), weather.end(), "RAIN") != weather.end());
    for (const NamedHash& w : kWeatherList) CHECK(HashName32(w.name) == w.hash);
    for (std::size_t i = 0; i < std::size(kWeatherTypes); ++i) CHECK(kWeatherList[i].hash == kWeatherTypes[i].hash);
    fx.t.Find("weather.type")->i = static_cast<int>(std::find(weather.begin(), weather.end(), "RAIN") - weather.begin());
    fx.t.Activate("weather.type");
    CHECK(Last("SET_WEATHER_TYPE")->args[0] == HashName32("RAIN"));
    // weather cycle: at once, then every `weather.cyclemin` minutes
    fx.t.Set("weather.cycle", true);
    CHECK(Count("SET_RANDOM_WEATHER_TYPE") == 1);
    fx.Frame();
    CHECK(Count("SET_RANDOM_WEATHER_TYPE") == 1);
    fx.Frame(10 * 60000);
    CHECK(Count("SET_RANDOM_WEATHER_TYPE") == 2);
    fx.t.Set("weather.cycle", false);

    // no camera shake: every frame while on
    fx.t.Set("misc.noshake", true);
    int n = Count("STOP_GAMEPLAY_CAM_SHAKING");
    fx.Frame(); fx.Frame();
    CHECK(Count("STOP_GAMEPLAY_CAM_SHAKING") == n + 2);
    fx.t.Set("misc.noshake", false);
    fx.Frame();
    CHECK(Count("STOP_GAMEPLAY_CAM_SHAKING") == n + 2);

    // colour filter: VI-Patch's game presets by modifier name (the hashes are the ones in its colorfilter table)
    const std::uint32_t looks[] = {0x31FF0742u, 0x1ED22753u, 0xBE2A1262u, 0x4C573BF2u, 0x4D59E4ECu, 0x01057E68u, 0xCBB5568Au};
    CHECK(fx.t.Find("misc.filter")->options.size() == std::size(looks) + 1);
    fx.t.Find("misc.tcstrength")->f = 0.8f;
    for (std::size_t i = 0; i < std::size(looks); ++i) {
        fx.t.Find("misc.filter")->i = static_cast<int>(i) + 1;
        CHECK(fx.t.Activate("misc.filter"));
        const Call* c = Last("SET_TRANSITION_TIMECYCLE_MODIFIER");
        CHECK(c && c->args.size() == 2 && static_cast<std::uint32_t>(c->args[0]) == looks[i] && c->args[1] == F(0.0f));
        CHECK(Last("SET_TIMECYCLE_MODIFIER_STRENGTH")->args[0] == F(0.8f));
    }
    n = Count("CLEAR_TIMECYCLE_MODIFIER");
    fx.t.Find("misc.filter")->i = 0;
    fx.t.Activate("misc.filter");
    CHECK(Count("CLEAR_TIMECYCLE_MODIFIER") == n + 1);

    // Mandy / Vicky replaces Lucia: the same 64-bit keys the patch writes, through the player-model native
    g_results[H("IS_MODEL_VALID")] = {1};
    g_results[H("HAS_MODEL_LOADED")] = {1};
    const std::pair<const char*, std::uint64_t> swaps[] = {{"player.mandy", 0x95460BFDB3907738ull}, {"player.vicky", 0x63073D1EE4A0783Aull},
                                                           {"player.lucia", 0x6B13B6B43F959856ull}};
    for (const auto& [id, key] : swaps) {
        CHECK(fx.t.Activate(id));
        CHECK(Last("SET_PLAYER_MODEL") && Last("SET_PLAYER_MODEL")->args[1] == key && Last("REQUEST_MODEL")->args[0] == key);
    }
    CHECK(fx.t.Status() == "Player model: player_story000_00 (0x6B13B6B43F959856)");

    // free camera: a script camera that starts where the gameplay camera is
    fx.t.Set("misc.freecam", true);  // no camera handle comes back: it switches itself off
    CHECK(!fx.t.Find("misc.freecam")->on && Count("RENDER_SCRIPT_CAMS") == 0);
    g_results[H("CREATE_CAMERA")] = {77};
    g_results[H("GET_GAMEPLAY_CAM_COORD")] = {PackXY(1.0f, 2.0f), F(3.0f)};
    g_results[H("GET_GAMEPLAY_CAM_FOV")] = {F(60.0f)};
    fx.t.SetNoclipInput(1.0f);
    fx.t.Set("misc.freecam", true);
    CHECK(Last("CREATE_CAMERA")->args == (std::vector<std::uint64_t>{0x019286A9u, 1}));  // default_scripted_camera
    CHECK(Last("RENDER_SCRIPT_CAMS")->args[0] == 1 && Last("SET_CAM_ACTIVE")->args == (std::vector<std::uint64_t>{77, 1}));
    CHECK(Last("FREEZE_ENTITY_POSITION")->args == (std::vector<std::uint64_t>{kPed.lo, kPed.hi, 1}));
    CHECK(fx.t.Find("misc.freecamfov")->f == 60.0f && Last("SET_CAM_FOV")->args == (std::vector<std::uint64_t>{77, F(60.0f)}));
    fx.Frame(1000);  // one second forward at 10 m/s, looking along +Y
    const Call* cam = Last("SET_CAM_COORD");
    CHECK(cam && cam->args[0] == 77 && cam->args[1] == PackXY(1.0f, 12.0f) && cam->args[2] == F(3.0f));
    fx.t.Set("misc.freecam", false);
    CHECK(Last("RENDER_SCRIPT_CAMS")->args[0] == 0 && Last("DESTROY_CAM")->args[0] == 77);
    CHECK(Last("FREEZE_ENTITY_POSITION")->args == (std::vector<std::uint64_t>{kPed.lo, kPed.hi, 0}));
    n = Count("SET_CAM_COORD");
    fx.Frame();
    CHECK(Count("SET_CAM_COORD") == n);
    fx.t.SetNoclipInput(0.0f);
}

void TestWorldUsesNearbyEntitiesOnly() {
    Fixture fx;
    const shvi_entity_ref near1{1, 1}, far1{2, 2};
    g_vehicles = {near1, far1, kVeh};
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();
    // GET_ENTITY_COORDS is the same for everyone in the fake, so distance is 0: the radius keeps all,
    // and the player's own vehicle must still be skipped.
    fx.t.Activate("world.explodevehicles");
    CHECK(Count("EXPLODE_VEHICLE") == 2);
    for (auto& c : g_calls)
        if (c.hash == H("EXPLODE_VEHICLE")) CHECK(!(c.args[0] == kVeh.lo && c.args[1] == kVeh.hi));
    fx.t.Activate("world.repairvehicles");  // repairing includes the player's own
    CHECK(Count("SET_VEHICLE_FIXED") == 3);
}

void TestMenuBuilds() {
    Fixture fx;
    shvi::ui::Menu menu("VI TRAINER");
    fx.t.BuildMenu(menu);
    menu.SetOpen(true);
    shvi::ui::Style st;
    auto list = menu.Layout(st);
    CHECK(!list.empty());
    bool sawPlayer = false, sawCount = false;
    for (auto& d : list) {
        sawPlayer = sawPlayer || d.text == "Player";
        sawCount = sawCount || (d.text.find('/') != std::string::npos && d.text.find(' ') == std::string::npos);  // the "usable/total" tag
    }
    CHECK(sawPlayer && sawCount);
    // open the first page (its first row is a section heading) and toggle its first item through the menu
    menu.Handle(shvi::ui::Action::Select);
    CHECK(menu.Current().Items()[0].kind == shvi::ui::Item::Section && menu.Cursor() == 1);
    menu.Handle(shvi::ui::Action::Select);
    CHECK(fx.t.Find("player.god")->on && Count("SET_ENTITY_INVINCIBLE") == 1);
}

// The host shows a picture of the vehicle under the cursor: the Model row, or a row of "Vehicles by name".
void TestPreviewModel() {
    Fixture fx;
    fx.t.SetModelList({"sultan", "banshee"});
    shvi::ui::Menu menu("VI TRAINER");
    fx.t.BuildMenu(menu);
    menu.SetOpen(true);
    auto select = [&menu](const std::string& label) {  // moves the cursor to a row of the current page
        for (std::size_t i = 0; i < menu.Current().Items().size(); ++i) {
            if (menu.Current().Items()[static_cast<std::size_t>(menu.Cursor())].label == label) return true;
            menu.Handle(shvi::ui::Action::Down);
        }
        return false;
    };
    CHECK(fx.t.PreviewModel(menu) == 0);
    CHECK(select("Spawn"));
    menu.Handle(shvi::ui::Action::Select);
    CHECK(select(fx.t.Find("spawn.model")->label));
    CHECK(fx.t.PreviewModel(menu) == trainer::ModelKeyOf("sultan"));
    menu.Handle(shvi::ui::Action::Right);
    CHECK(fx.t.PreviewModel(menu) == trainer::ModelKeyOf("banshee"));
    CHECK(select("Vehicles by name"));
    CHECK(fx.t.PreviewModel(menu) == 0);
    menu.Handle(shvi::ui::Action::Select);  // the classes
    menu.Handle(shvi::ui::Action::Select);  // the vehicles of the first class
    const trainer::ModelKey first = fx.t.PreviewModel(menu);
    CHECK(first != 0 && !fx.t.Names().Name(first).empty());
    menu.SetOpen(false);
    CHECK(fx.t.PreviewModel(menu) == 0);
}

// "CLASS - Name  0xKEY" lines group the model list: the class row filters it and the names drop the prefix.
void TestVehicleClassFilter() {
    Fixture fx;
    fx.t.SetModelList({"SEDAN - Sultan  0x1111111111111111", "BOAT - Dinghy  0x2222222222222222",
                       "SEDAN - Emperor  0x3333333333333333", "0x1234ABCD"});
    trainer::Feature* cls = fx.t.Find("spawn.class");
    const trainer::Feature* model = fx.t.Find("spawn.model");
    CHECK((cls->options == std::vector<std::string>{"All", "SEDAN", "BOAT"}));
    CHECK((model->options == std::vector<std::string>{"Sultan", "Dinghy", "Emperor", "0x1234ABCD"}));
    fx.t.menuDirty = false;
    cls->i = 1;
    CHECK(fx.t.Activate("spawn.class") && fx.t.menuDirty);
    CHECK((model->options == std::vector<std::string>{"Sultan", "Emperor"}));
    cls->i = 0;
    fx.t.Activate("spawn.class");
    CHECK(model->options.size() == 4);
}

void TestSetWantedAndVitals() {
    Fixture fx;
    fx.t.Find("player.setwanted")->i = 3;
    fx.t.Activate("player.setwanted");
    CHECK(Count("CLEAR_PLAYER_WANTED_LEVEL") == 1);  // the raise native never lowers
    CHECK(Last("VI_RAISE_PLAYER_WANTED_LEVEL")->args == (std::vector<std::uint64_t>{kPed.lo, kPed.hi, 3}));
    fx.t.Find("player.setwanted")->i = 0;
    fx.t.Activate("player.setwanted");
    CHECK(Count("VI_RAISE_PLAYER_WANTED_LEVEL") == 1 && Count("CLEAR_PLAYER_WANTED_LEVEL") == 2);
    CHECK(fx.t.Find("player.setwanted")->experimental);  // the raise native had no effect in the 2026-11-25 runs
    CHECK(!fx.t.Find("player.vitals")->experimental);
    g_results[H("VI_GET_PED_VITAL_MAX")] = {F(200.0f)};
    fx.t.Activate("player.vitals");
    CHECK(Count("VI_SET_PED_VITAL") == 6);  // indices 0..5, as the game's own restore script does
    CHECK(Last("VI_SET_PED_VITAL")->args == (std::vector<std::uint64_t>{kPed.lo, kPed.hi, F(200.0f), 5}));
    g_results[H("VI_GET_PED_VITAL_MAX")] = {F(-1.0f)};  // a ped without that pool
    fx.t.Activate("player.vitals");
    CHECK(Count("VI_SET_PED_VITAL") == 6);
}

void TestAsyncFeaturesAreBlocked() {
    // Runs 8 and 9 (2026-11-25): the async natives need a script program's Task<T>; both built-in tokens
    // took the game down. So the item-give features never call the native themselves: they go through the
    // host's native task call (ABI 1.9) with the game's own Task type, and pin the task it returns.
    Fixture fx;
    static int calls, pins;
    static std::vector<std::uint64_t> args;
    calls = pins = 0; args.clear();
    fx.t.SetScriptCall([] { return true; }, [](std::uint32_t, std::uint32_t, const std::uint64_t*, std::uint32_t, std::uint64_t*,
                                             std::uint32_t) { return SHVI_E_UNSUPPORTED; });
    fx.t.SetNativeTask([](std::uint64_t native, std::uint64_t type, const std::uint64_t* a, std::uint32_t n, std::uint64_t* task) {
        CHECK(native == shvi::sdk::EngineHash("VI_GIVE_ITEM_TO_PED_ASYNC") && type == 0x8DD851918FCDCCA4ull && n == 9);
        args.assign(a, a + n); ++calls; *task = 0x1234; return SHVI_OK;
    });
    fx.t.SetPin([](std::uint64_t task, std::uint64_t* pin) { CHECK(task == 0x1234); ++pins; *pin = 7; return SHVI_OK; },
                [](std::uint64_t) { return SHVI_OK; });
    fx.t.Refresh();
    for (const char* id : {"weapon.give", "weapon.giveall"}) {
        trainer::Feature* f = fx.t.Find(id);
        CHECK(f && !f->blocked && f->checked && f->available && fx.t.Usable(*f));
    }
    CHECK(fx.t.Activate("weapon.give"));
    CHECK(calls == 1 && pins == 1 && args.size() == 9);
    if (args.size() == 9) {
        CHECK(args[2] == 0 && args[3] == 0 && (args[4] & 0xFFFFFFFFu) != 0 && (args[4] >> 32) == 0);
        CHECK(args[5] == (2ull | (0xFFFFFFFFull << 32)));  // the engine's own amount, as scripts pass it
        CHECK(args[6] == (0xE4DF46D5ull << 32) && args[7] == 1 && args[8] == 0);
    }
    CHECK(Count("VI_GIVE_ITEM_TO_PED_ASYNC") == 0 && Count("VI_CREATE_VEHICLE_ASYNC") == 0);
    // the model list itself still works (the player-model feature uses it)
    fx.t.SetModelList({"# comment", "0x1234ABCD", "adder"});
    CHECK(fx.t.Find("spawn.model")->options.size() == 2);
    CHECK(trainer::HashName32("adder") == 0xB779A091u);  // joaat("adder"), the public GTA V value
}

// A model is known by the joaat of its name; the game wants the 64-bit key of the same name.
void TestModelNames() {
    using namespace trainer;
    static_assert(HashName32("cs_mandy") == 0xD7C0CDFFu && ModelKeyOf("cs_mandy") == 0x95460BFDB3907738ull);
    static_assert(ModelKeyOf("AIRBUS") == 0xEEBAE6AD3830E800ull && ModelKeyOf("") == 0);  // lower-cased, like the game
    static_assert(ModelKeyOf("216cstreamer") == 0xA10BB1F7EDA7D841ull);
    // every table row agrees with both hashes and the tables are sorted for the binary search (16+ byte names too)
    auto sound = [](const auto& table) {
        std::uint32_t prev = 0;
        bool ok = true, first = true, longName = false;
        for (const ModelName& m : table) {
            ok = ok && HashName32(m.name) == m.hash && ModelKeyOf(m.name) == m.key && (first || m.hash > prev) && m.group && *m.group;
            longName = longName || std::strlen(m.name) > 16;
            prev = m.hash;
            first = false;
        }
        return ok && longName;
    };
    CHECK(sound(kPedModels) && sound(kVehicleModels));
    CHECK(std::size(kVehicleModels) == 327 && std::size(kPedModels) > 1000);
    const ModelName* mandy = FindModel(0xD7C0CDFFu);
    CHECK(mandy && std::string(mandy->name) == "cs_mandy" && mandy->key == 0x95460BFDB3907738ull);
    const ModelName* bus = FindModelByKey(0xEEBAE6AD3830E800ull);
    CHECK(bus && std::string(bus->name) == "airbus" && bus->label && std::string(bus->label) == "Airport Bus");
    CHECK(!FindModel(0x12345678u) && !FindModelByKey(1));

    ModelNames names;
    CHECK(names.Key(0xD7C0CDFFu) == 0x95460BFDB3907738ull && names.Key(0x12345678u) == 0);
    CHECK(names.Resolve("cs_mandy") == 0x95460BFDB3907738ull && names.Resolve("  CS_Mandy\r") == 0x95460BFDB3907738ull);
    CHECK(names.Resolve("0xD7C0CDFF") == 0x95460BFDB3907738ull);            // the joaat of a known name
    CHECK(names.Resolve("0x1234ABCD") == 0x1234ABCDull);                    // an unknown one stays as written
    CHECK(names.Resolve("0x65A46D35B8A9CFAD") == 0x65A46D35B8A9CFADull);    // the key itself
    CHECK(names.Resolve("sultan  0x17E47FD641C94862") == 0x17E47FD641C94862ull);  // "name  0xKEY": the key is used
    CHECK(names.Resolve("a_td_dcdoor_double_frame") == ModelKeyOf("a_td_dcdoor_double_frame"));  // any name gives its key
    CHECK(names.Resolve("") == 0 && names.Describe(0x95460BFDB3907738ull) == "cs_mandy (0x95460BFDB3907738)");
    CHECK(names.Describe(0x1234) == "0x0000000000001234");
    // a name list adds models the tables do not have (objects)
    const std::uint32_t door = HashName32("a_td_dcdoor_double_frame");
    CHECK(names.Key(door) == 0);
    names.Add("# comment");
    names.Add("A_TD_DCDoor_Double_Frame");
    names.Add("cs_mandy");  // already built in
    CHECK(names.ExtraCount() == 1 && names.Key(door) == ModelKeyOf("a_td_dcdoor_double_frame"));
    CHECK(names.Name(ModelKeyOf("a_td_dcdoor_double_frame")) == "a_td_dcdoor_double_frame");
}

//     Hash model = 0xD7C0CDFF;  // cs_mandy
//     t.SpawnPedNearby(model);
void TestSpawnByJoaat() {
    Fixture fx;
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(10.0f, 20.0f), F(30.0f)};
    g_results[H("GET_ENTITY_FORWARD_VECTOR")] = {PackXY(1.0f, 0.0f), F(0.0f)};
    struct Sc { std::uint32_t off; std::uint64_t model; };
    static std::vector<Sc> calls;
    calls.clear();
    fx.t.SetScriptCall([] { return true; }, [](std::uint32_t, std::uint32_t off, const std::uint64_t* a, std::uint32_t, std::uint64_t* ret, std::uint32_t) {
        calls.push_back({off, a[0]});
        *ret = 0;
        return SHVI_OK;
    });
    fx.t.SetPin([](std::uint64_t, std::uint64_t* pin) { *pin = 0; return SHVI_OK; }, [](std::uint64_t) { return SHVI_OK; });
    fx.t.Refresh();
    fx.t.Tick();
    const std::uint32_t model = 0xD7C0CDFFu;  // cs_mandy
    CHECK(fx.t.SpawnPedNearby(model));
    CHECK(calls.size() == 1 && calls[0].off == 0x18247u && calls[0].model == 0x95460BFDB3907738ull);  // the ped wrapper gets the 64-bit key
    CHECK(fx.t.Status() == "Spawning cs_mandy (0x95460BFDB3907738)");
    CHECK(!fx.t.SpawnPedNearby(0x12345678u) && calls.size() == 1);  // no name has that joaat: nothing is called
    CHECK(g_log.back().find("no model name is known for joaat 0x12345678") != std::string::npos);
    CHECK(fx.t.SpawnNearby("spawn.ped", "0xD7C0CDFF") && calls.back().model == 0x95460BFDB3907738ull);
    CHECK(fx.t.SpawnNearby("spawn.object", "a_td_dcdoor_double_frame") && calls.back().off == 0x1BE38u &&
          calls.back().model == trainer::ModelKeyOf("a_td_dcdoor_double_frame"));
    CHECK(!fx.t.SpawnObjectNearby(trainer::HashName32("a_td_dcdoor_double_frame")));  // objects by joaat need the name list
    fx.t.AddModelNames({"a_td_dcdoor_double_frame"});
    CHECK(fx.t.SpawnObjectNearby(trainer::HashName32("a_td_dcdoor_double_frame")));
    const std::size_t before = calls.size();
    fx.api.script_object_pin = [](std::uint64_t, std::uint64_t*) { return SHVI_OK; };
    fx.api.script_object_unpin = [](std::uint64_t) { return SHVI_OK; };
    CHECK(fx.t.SpawnVehicleNearby(trainer::HashName32("airbus")) && calls.size() == before + 1);  // vehicles need no opt-in
    CHECK(calls.back().off == 0xFFFFFF01u && calls.back().model == 0xEEBAE6AD3830E800ull);  // the wrapper the core builds
    // model list entries: a name or a joaat gives the key, and a bare hash is shown by its name
    fx.t.SetModelList({"cs_mandy", "0xD7C0CDFF", "0xEEBAE6AD3830E800", "0x1234ABCD"});
    const auto& options = fx.t.Find("spawn.model")->options;
    CHECK(options.size() == 4 && options[1] == "cs_mandy" && options[2] == "airbus" && options[3] == "0x1234ABCD");
    for (int i = 0; i < 2; ++i) {
        fx.t.Find("spawn.model")->i = i;
        CHECK(fx.t.Activate("spawn.ped") && calls.back().model == 0x95460BFDB3907738ull);
    }
    // the menu lists every model by name, and a row spawns it
    shvi::ui::Menu menu("VI TRAINER");
    fx.t.BuildMenu(menu);
    const shvi::ui::Item* peds = nullptr;
    for (const auto& it : menu.Root().Items())
        if (it.label == "Spawn")
            for (const auto& row : it.page->Items())
                if (row.label == "Peds by name") peds = &row;
    CHECK(peds && peds->kind == shvi::ui::Item::Submenu && !peds->dim);
    std::size_t rows = 0;
    const shvi::ui::Item* mandy = nullptr;
    if (peds)
        for (const auto& group : peds->page->Items())
            for (const auto& row : group.page->Items()) {
                ++rows;
                if (row.label == "cs_mandy") mandy = &row;
            }
    CHECK(rows == std::size(trainer::kPedModels) && mandy && mandy->hint == "cs_mandy  joaat 0xD7C0CDFF");
    const std::size_t sent = calls.size();
    if (mandy) mandy->onSelect();
    CHECK(calls.size() == sent + 1 && calls.back().model == 0x95460BFDB3907738ull);
}

void TestSpawnThroughScriptWrappers() {
    Fixture fx;
    struct Rec { std::uint32_t prog, off; std::vector<std::uint64_t> args; std::uint32_t retc; };
    static std::vector<Rec> calls;
    calls.clear();
    static bool can = false;
    fx.t.SetScriptCall([] { return can; }, [](std::uint32_t p, std::uint32_t o, const std::uint64_t* a, std::uint32_t n, std::uint64_t* r, std::uint32_t rc) {
        calls.push_back({p, o, std::vector<std::uint64_t>(a, a + n), rc});
        if (r && rc) r[0] = 0x1234;
        return SHVI_OK;
    });
    can = false;
    fx.t.Refresh();
    CHECK(!fx.t.Find("spawn.clone")->available);  // a host without script_function_call
    CHECK(fx.t.Find("spawn.clone")->missing.find("script_function_call") != std::string::npos);
    can = true;
    fx.t.Refresh();
    // unblocked 2026-11-26 (pinned task, 64-bit model key) and confirmed in game: usable without any switch
    CHECK(!fx.t.Find("spawn.clone")->blocked && fx.t.Find("spawn.clone")->checked);
    CHECK(fx.t.Find("spawn.clone")->available && !fx.t.Find("spawn.clone")->experimental && fx.t.Usable(*fx.t.Find("spawn.clone")));
    CHECK(!fx.t.Find("spawn.vehicle")->blocked);  // the core builds the vehicle wrapper
    g_results[H("GET_ENTITY_MODEL")] = {0xCAFEu};
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(10.0f, 20.0f), F(30.0f)};
    g_results[H("GET_ENTITY_FORWARD_VECTOR")] = {PackXY(1.0f, 0.0f), F(0.0f)};
    g_results[H("GET_ENTITY_HEADING")] = {F(1.5f)};
    fx.t.Find("spawn.distance")->f = 6.0f;
    static std::vector<std::uint64_t> pinned, unpinned;
    pinned.clear();
    unpinned.clear();
    fx.t.SetPin([](std::uint64_t obj, std::uint64_t* pin) { pinned.push_back(obj); *pin = 7; return SHVI_OK; },
                [](std::uint64_t pin) { unpinned.push_back(pin); return SHVI_OK; });
    CHECK(fx.t.Activate("spawn.clone"));
    CHECK(pinned.size() == 1 && pinned[0] == 0x1234 && unpinned.empty());  // the returned task is pinned at once
    CHECK(calls.size() == 1 && calls[0].prog == 0x48391B87u && calls[0].off == 0x18247u && calls[0].retc == 1);
    CHECK(calls[0].args.size() == 13 && calls[0].args[0] == 0xCAFEu);
    CHECK(calls[0].args[1] == PackXY(16.0f, 20.0f) && calls[0].args[2] == F(30.0f) && calls[0].args[3] == F(1.5f));
    for (std::size_t i = 4; i < 13; ++i) CHECK(calls[0].args[i] == ((i == 6 || i == 10) ? 1u : 0u));  // the flags a shipped script sets
    fx.t.SetModelList({"0x1234ABCD"});
    CHECK(fx.t.Activate("spawn.object"));
    CHECK(calls.size() == 2 && calls[1].off == 0x1BE38u && calls[1].args.size() == 10 && calls[1].args[0] == 0x1234ABCDu);
    CHECK(unpinned.size() == 1 && unpinned[0] == 7 && pinned.size() == 2);  // a new watch releases the previous pin
    CHECK(Count("VI_CREATE_PED_ASYNC") == 0 && Count("VI_CREATE_OBJECT_ASYNC") == 0);  // never the natives directly
}

void TestVehicleSpawnUsesScriptAndPinOnly() {
    Fixture fx;
    static int calls = 0, pins = 0;
    static std::vector<std::uint64_t> args;
    calls = pins = 0; args.clear();
    fx.t.SetModelList({"0x123456789ABCDEF0"});
    fx.t.SetScriptCall([] { return true; }, [](std::uint32_t prog, std::uint32_t off,
                                             const std::uint64_t* a, std::uint32_t n,
                                             std::uint64_t* ret, std::uint32_t retc) {
        CHECK(prog == 0x48391B87u && off == 0xFFFFFF01u && retc == 1);
        args.assign(a, a + n); ++calls; *ret = 0x1234; return SHVI_OK;
    });
    fx.t.SetPin([](std::uint64_t task, std::uint64_t* pin) {
        CHECK(task == 0x1234); ++pins; *pin = 7; return SHVI_OK;
    }, [](std::uint64_t) { return SHVI_OK; });
    fx.t.Refresh();
    // confirmed in game 2026-11-27: usable without any switch, like peds and objects
    for (const char* id : {"spawn.vehicle", "spawn.vehiclecopy"}) {
        trainer::Feature* f = fx.t.Find(id);
        CHECK(f && !f->blocked && f->checked && f->available && fx.t.Usable(*f));
        CHECK(fx.t.Label(*f).rfind("[blocked] ", 0) != 0);
    }
    fx.api.script_object_pin = nullptr;
    fx.api.script_object_unpin = nullptr;
    CHECK(fx.t.Activate("spawn.vehicle")); // No pin API: refuse before script call.
    CHECK(calls == 0 && pins == 0);
    fx.api.script_object_pin = [](std::uint64_t, std::uint64_t*) { return SHVI_OK; };
    fx.api.script_object_unpin = [](std::uint64_t) { return SHVI_OK; };
    CHECK(fx.t.Activate("spawn.vehicle"));
    CHECK(calls == 1 && pins == 1 && args.size() == 13);
    CHECK(args.size() == 13 && args[0] == 0x123456789ABCDEF0ull && args[12] == 0);
    CHECK(Count("VI_CREATE_VEHICLE_ASYNC") == 0);
}

#if defined(_MSC_VER)  // the trainer reads the task under SEH; elsewhere it reads nothing
void TestVehicleSpawnRetriesWhenRefusedAtOnce() {
    // The engine refuses a creation when the borrowed script thread has no instance that may own entities:
    // the task comes back complete (status 5 at +0x12) with no entity. The same request passes on a later tick.
    Fixture fx;
    static int calls = 0, pins = 0;
    static std::uint64_t task[16];  // 0x20 bytes of header, then the object
    calls = pins = 0;
    std::fill(std::begin(task), std::end(task), 0);
    task[4 + 2] = 5ull << 16;
    fx.t.SetModelList({"0x123456789ABCDEF0"});
    fx.t.SetScriptCall([] { return true; }, [](std::uint32_t, std::uint32_t off, const std::uint64_t*, std::uint32_t,
                                             std::uint64_t* ret, std::uint32_t) {
        CHECK(off == 0xFFFFFF01u);
        ++calls; *ret = reinterpret_cast<std::uint64_t>(&task[4]); return SHVI_OK;
    });
    fx.t.SetPin([](std::uint64_t, std::uint64_t* pin) { ++pins; *pin = 7; return SHVI_OK; }, [](std::uint64_t) { return SHVI_OK; });
    fx.api.script_object_pin = [](std::uint64_t, std::uint64_t*) { return SHVI_OK; };
    fx.api.script_object_unpin = [](std::uint64_t) { return SHVI_OK; };
    fx.t.Refresh();
    CHECK(fx.t.Activate("spawn.vehicle"));
    CHECK(calls == 1 && pins == 0);  // refused: nothing to pin
    fx.Frame(200);
    CHECK(calls == 2 && pins == 0);  // asked again on a later tick
    task[4 + 2] = 3ull << 16;        // accepted: the task is pending
    fx.Frame(200);
    CHECK(calls == 3 && pins == 1);
    fx.Frame(200);
    CHECK(calls == 3 && pins == 1);  // and no further request
}
#endif

void TestQuaternionNativeCells() {
    Fixture fx;
    const char* name = "_0xAE4D2A87E110B846";
    g_results[H(name)] = {PackXY(0.25f, -0.5f), PackXY(0.75f, -1.0f)};

    const auto result = shvi::nativedb::_UNNAMED::_0xAE4D2A87E110B846(
        0.5f, {1.0f, 2.0f, 3.0f, -4.0f}, {-5.0f, 6.0f, 7.0f, 8.0f});
    const Call* c = Last(name);
    CHECK(c && c->args == (std::vector<std::uint64_t>{
        F(0.5f), PackXY(1.0f, 2.0f), PackXY(3.0f, -4.0f),
        PackXY(-5.0f, 6.0f), PackXY(7.0f, 8.0f)}));
    CHECK(result.x == 0.25f && result.y == -0.5f && result.z == 0.75f && result.w == -1.0f);
}

void TestJasonVehicleRegistration() {
    Fixture fx(true, false);
    constexpr std::uint64_t service = 0x6000, jason = 0x072B3FF4;
    std::uint32_t active = 0, tracked = 0x5678;
    bool staleCache = false;
    int lookups = 0, registrations = 0, finalizations = 0;
    fx.t.SetScriptCall([] { return true; }, [&](std::uint32_t program, std::uint32_t offset,
            const std::uint64_t* args, std::uint32_t argc, std::uint64_t* result, std::uint32_t retc) {
        if (offset == 0x4C5B7) {
            CHECK(program == 0x0E8E47D1 && argc == 4 && args[0] == service && args[1] == jason);
            CHECK(args[2] && args[3] == 0 && retc == 1 && result);
            *reinterpret_cast<std::uint64_t*>(args[2]) = 0x4000;
            *result = 1;
        } else if (offset == 0x6E0BD) {
            ++lookups;
            CHECK(program == 0x08D17348 && argc == 1 && args[0] == 0x4000);
            CHECK(retc == 2 && result);
            result[0] = active ? 0x80000000u : 0;
            result[1] = active ? (staleCache ? 0xB000u : 0x8000u) : 0;
        } else if (offset == 0x6F19F) {
            CHECK(program == 0x08D17348 && argc == 4 && args[0] == 0x4000 && args[1] == 0x80000000);
            CHECK(args[3] && retc == 1 && result);
            *reinterpret_cast<std::uint64_t*>(args[3]) = args[2] + 0x400;
            *result = 1;
        } else if (offset == 0x2756B9) {
            CHECK(program == 0x08D17348 && argc == 1 && retc == 1 && result);
            *result = args[0] + 0x400;
            g_results[H("VI_GET_JASON_VEHICLE_ITEM_SERIAL")] = {args[0] == 0x8400 ? active : 0};
        } else if (offset == 0x612CD5) {
            CHECK(program == 0x08D17348 && argc == 2 && args[0] == 0x4000 && args[1] && result);
            *reinterpret_cast<std::uint64_t*>(args[1]) = 0x10000;
            *result = active ? 1 : 0;
        } else if (offset == 0x81050) {
            CHECK(program == 0xB6CB0CEB && argc == 1 && args[0] == 0x10000 && retc == 1 && result);
            *result = active ? 2 : 0;
        } else if (offset == 0x810A2) {
            CHECK(program == 0xB6CB0CEB && argc == 2 && args[0] == 0x10000 && args[1] < 2 && retc == 8);
            result[0] = 0x80000000;
            result[1] = args[1] == 0 ? 0xB000 : 0x8000;
        } else if (offset == 0x2373F9) {
            CHECK(program == 0x0E8E47D1 && argc == 2 && args[0] == service && args[1] == jason);
            CHECK(retc == 1 && result);
            *result = tracked;
        } else if (offset == 0x3A1A82) {
            ++finalizations;
            CHECK(program == 0x0E8E47D1 && retc == 0 && !result);
            CHECK((std::vector<std::uint64_t>(args, args + argc) == std::vector<std::uint64_t>{
                       service, kVeh.lo, kVeh.hi, 1, 0x1234, 0x80000000, 0x8000, 0x5678, 1}));
        } else {
            CHECK(program == 0x0E8E47D1);
            ++registrations;
            CHECK(offset == 0x3B079C && retc == 0 && !result);
            CHECK((std::vector<std::uint64_t>(args, args + argc) == std::vector<std::uint64_t>{
                       service, kVeh.lo, kVeh.hi, 0, 0, 0, 1, 0, 1, 1, 0, 0, 0, 0x8DDD3E99}));
        }
        return SHVI_OK;
    });
    fx.t.Refresh();
    auto activate = [&] { CHECK(fx.t.Activate("veh.jasonpersonal")); };
    activate();
    CHECK(fx.t.Status().find("Enter the vehicle") != std::string::npos);
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();
    activate();
    CHECK(fx.t.Status().find("as Jason") != std::string::npos);
    g_results[H("VI_GET_PLAYER_CHARACTER_HASH")] = {jason};
    g_results[H("DOES_ENTITY_EXIST")] = {1};
    g_results[H("VI_GET_JASON_VEHICLE_SERVICE")] = {1};
    activate();
    fx.Frame();
    CHECK(lookups == 0 && registrations == 0);
    g_results[H("VI_GET_JASON_VEHICLE_SERVICE")] = {service};
    fx.Frame();  // Two zero serials must never count as the same registered vehicle.
    CHECK(lookups == 1 && registrations == 1);
    CHECK(Last("DECOR_GET_INT")->args == (std::vector<std::uint64_t>{kVeh.lo, kVeh.hi, 0x45EEBD7D}));
    activate();
    g_results[H("DECOR_GET_INT")] = {0x1234};
    fx.Frame(250);
    CHECK(registrations == 1 && fx.t.Status().find("now this vehicle") == std::string::npos);
    active = 0x1234;
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {};  // Stock registration may eject the player.
    g_results[H("DOES_ENTITY_EXIST")] = {0};
    fx.Frame(250);
    CHECK(finalizations == 0 && fx.t.Status().find("now this vehicle") == std::string::npos);
    tracked = active;  // The stock callback completed after the garage grant.
    fx.Frame(250);
    CHECK(fx.t.Status().find("now this vehicle") != std::string::npos);
    CHECK(Last("VI_GET_JASON_VEHICLE_ITEM_SERIAL")->args[0] == 0x8800);
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    g_results[H("DOES_ENTITY_EXIST")] = {1};
    fx.Frame();
    activate();
    CHECK(registrations == 1 && fx.t.Status().find("already") != std::string::npos);
    // A garage item can already be equipped while the story still tracks the prior car.
    tracked = 0x5678;
    staleCache = true;
    activate();
    CHECK(registrations == 1 && finalizations == 1);
    activate();
    fx.Frame(1050);
    CHECK(registrations == 1 && finalizations == 1 && fx.t.Status().find("now this vehicle") == std::string::npos);
    tracked = active;
    fx.Frame(250);
    CHECK(fx.t.Status().find("now this vehicle") != std::string::npos);
    g_results[H("VI_GET_JASON_VEHICLE_SERVICE")] = {1};
    activate();
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi + 1};
    fx.Frame();
    CHECK(registrations == 1 && fx.t.Status().find("Stay in the selected vehicle") != std::string::npos);
    activate();
    fx.Frame(10000);
    CHECK(fx.t.Status().find("unavailable") != std::string::npos);
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    g_results[H("VI_GET_JASON_VEHICLE_SERVICE")] = {service};
    active = 0x5678;
    fx.Frame();
    activate();
    fx.Frame(10000);
    CHECK(registrations == 2 && fx.t.Status().find("did not confirm") != std::string::npos);
    activate();
    active = 0x1234;
    tracked = 0x89AB;  // A different story operation replaced the original official car.
    fx.Frame(1250);
    CHECK(registrations == 3 && finalizations == 1 && fx.t.Status().find("changed during") != std::string::npos);
}

void TestStatusLine() {
    Fixture fx;
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(1.5f, 2.5f), F(3.5f)};
    g_results[H("GET_ENTITY_SPEED")] = {F(10.0f)};
    fx.Frame();
    CHECK(fx.t.Status().find("X 1.5") != std::string::npos && fx.t.Status().find("36 km/h") != std::string::npos);
}

}  // namespace

int main() {
    TestMetaTable();
    TestEveryNeedIsANamedNative();
    TestNothingBoundMeansNothingCalled();
    TestMissingNativeDisablesOnlyItsFeatures();
    TestExperimentalGate();
    TestGodModeCellsAndReapply();
    TestHeal();
    TestNeverWanted();
    TestVehicleFeaturesNeedAVehicle();
    TestTeleportMovesTheVehicleWhenDriving();
    TestWaypoint();
    TestTimeAndWeather();
    TestWorldUsesNearbyEntitiesOnly();
    TestMenuBuilds();
    TestQuaternionNativeCells();
    TestStatusLine();
    TestJasonVehicleRegistration();
    TestSetWantedAndVitals();
    TestAsyncFeaturesAreBlocked();
    TestPatchEquivalents();
    TestModelNames();
    TestPreviewModel();
    TestVehicleClassFilter();
    TestSpawnByJoaat();
    TestSpawnThroughScriptWrappers();
    TestVehicleSpawnUsesScriptAndPinOnly();
#if defined(_MSC_VER)
    TestVehicleSpawnRetriesWhenRefusedAtOnce();
#endif
    std::printf("trainer tests: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
