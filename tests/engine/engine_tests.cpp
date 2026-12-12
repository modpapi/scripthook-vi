// Unit tests of the portable engine (src/engine). No game, no console.
#include "engine/draw.h"
#include "engine/host.h"

#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

using namespace shvi::engine;

static int g_failures = 0;
#define CHECK(c)                                                              \
    do {                                                                      \
        if (!(c)) {                                                           \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);          \
            ++g_failures;                                                     \
        }                                                                     \
    } while (0)

static std::uint64_t g_now = 0;
static std::vector<std::string> g_lines;
static HostConfig Config(NativeBackend* n = nullptr) {
    HostConfig c;
    c.clock = [] { return g_now; };
    c.log = [](const char* l) { g_lines.emplace_back(l); };
    c.natives = n;
    c.ownerOf = [](void* a) { return a; };  // tests use plain addresses as owners
    return c;
}
static bool Logged(const char* text) {
    for (auto& l : g_lines)
        if (l.find(text) != std::string::npos) return true;
    return false;
}

// ---- scheduler
static std::vector<int> g_trace;
static void ScriptA(void*) {
    for (int i = 0; i < 3; ++i) {
        g_trace.push_back(1);
        Scheduler::Wait(0);
    }
}
static void ScriptB(void*) {
    for (;;) {
        g_trace.push_back(2);
        Scheduler::Wait(100);
    }
}
static void Thrower(void*) { throw std::runtime_error("boom"); }

static void TestScheduler() {
    g_now = 0;
    g_trace.clear();
    Scheduler s([] { return g_now; });
    int owner = 0;
    s.Add(&owner, ScriptA, nullptr);
    s.Add(&owner, ScriptB, nullptr);
    CHECK(s.Live() == 2);
    for (int f = 0; f < 5; ++f) {
        s.Tick();
        g_now += 50;
    }
    // A runs frames 0,1,2 then ends at frame 3; B runs at t=0, then every >=100 ms (t=100, 200).
    int a = 0, b = 0;
    for (int v : g_trace) (v == 1 ? a : b)++;
    CHECK(a == 3);
    CHECK(b == 3);
    CHECK(s.Live() == 1);
    CHECK(!Scheduler::InScript());
    s.RemoveOwner(&owner);
    s.Tick();
    CHECK(s.Live() == 0);

    s.Add(&owner, Thrower, nullptr);
    s.Tick();
    CHECK(s.Crashed() == 1);
    CHECK(s.Live() == 0);

    s.Add(&owner, ScriptB, nullptr);
    s.KillAll();
    s.Tick();
    CHECK(s.Live() == 0);
}

// ---- host ABI contract
class CountingNatives final : public NativeBackend {
public:
    int calls = 0;
    std::uint64_t lastHash = 0, ret[4] = {};
    std::vector<std::uint64_t> args;
    void Begin(std::uint64_t h) override { lastHash = h; args.clear(); }
    void Push(std::uint64_t v) override { args.push_back(v); }
    std::uint64_t* Call() override {
        ++calls;
        ret[0] = 42;
        return ret;
    }
    bool Exists(std::uint64_t h) override { return h == shvi_engine_hash("PLAYER_PED_ID"); }
};

static const shvi_api* g_api;
static std::uint64_t g_seen = 0;
static void NativeScript(void*) {
    g_api->native_init(shvi_engine_hash("PLAYER_PED_ID"));
    g_api->native_push64(7);
    g_seen = g_api->native_call()[0];
    for (;;) g_api->script_wait(0);
}
static std::uint64_t AddThree(std::uint64_t a, std::uint64_t b, std::uint64_t c) { return a + b + c; }  // game_call target
static int g_ticks = 0;
static void TickFn(void*) { ++g_ticks; }
static std::vector<std::uint32_t> g_keys;
static void KeyFn(std::uint32_t vk, int down, void*) {
    if (down) g_keys.push_back(vk);
}

static void TestHost() {
    g_lines.clear();
    CountingNatives n;
    Host h(Config(&n));
    g_api = h.Api();
    CHECK(Host::Current() == &h);
    CHECK(shvi_api_compatible(g_api));
    CHECK(g_api->abi_major == SHVI_ABI_MAJOR);
    CHECK(g_api->native_exists(shvi_engine_hash("PLAYER_PED_ID")) == 1);
    CHECK(g_api->native_exists(shvi_engine_hash("NOPE")) == 0);

    // Outside a script, native_call is refused with zeros and does not reach the backend.
    g_api->native_init(1);
    CHECK(g_api->native_call()[0] == 0);
    CHECK(n.calls == 0);
    CHECK(Logged("refused"));

    int owner = 0;
    CHECK(g_api->script_register(&owner, NativeScript, nullptr) == SHVI_OK);
    CHECK(g_api->tick_register(&owner, TickFn, nullptr) == SHVI_OK);
    CHECK(g_api->keyboard_register(KeyFn, nullptr) == SHVI_OK);
    h.Frame();
    CHECK(g_seen == 42);
    CHECK(n.args.size() == 1 && n.args[0] == 7);
    CHECK(g_ticks == 1);
    h.Key(0x73, true);
    CHECK(g_keys.size() == 1 && g_keys[0] == 0x73);

    // Unsupported surfaces say so instead of crashing.
    CHECK(g_api->world_get_all(SHVI_ENTITY_PED, nullptr, 0) == SHVI_E_UNSUPPORTED);
    CHECK(g_api->present_register(nullptr, nullptr) == SHVI_E_UNSUPPORTED);
    {  // ABI 1.12: no game to create a ped in
        shvi_entity_ref ped{};
        CHECK(SHVI_API_HAS(g_api, ped_create));
        CHECK(g_api->ped_create(0x6B13B6B43F959856ull, 0, 0, 0, 0, 0, &ped) == SHVI_E_UNSUPPORTED);
        CHECK(g_api->ped_create(0x6B13B6B43F959856ull, 0, 0, 0, 0, 0, nullptr) == SHVI_E_INVALID_ARG);
        CHECK(g_api->ped_create(0, 0, 0, 0, 0, 0, &ped) == SHVI_E_INVALID_ARG);
    }
    {  // ABI 1.13: no game image unless the platform gives one
        std::size_t size = 123;
        CHECK(SHVI_API_HAS(g_api, game_image));
        CHECK(g_api->game_image(&size) == nullptr && size == 0);
        CHECK(g_api->game_image(nullptr) == nullptr);
    }
    {  // ABI 1.14: no image to search, no hooks here, and calls only from a callback
        std::uint32_t matches = 9;
        void* original = &matches;
        std::uint64_t ret = 0;
        CHECK(SHVI_API_HAS(g_api, game_unhook));
        CHECK(g_api->game_find("48 8B", &matches) == nullptr && matches == 0);
        CHECK(g_api->game_hook(&owner, &matches, &matches, &original) == SHVI_E_UNSUPPORTED);
        CHECK(g_api->game_unhook(&matches) == SHVI_E_UNSUPPORTED);
        CHECK(g_api->game_call(reinterpret_cast<void*>(&AddThree), 0, nullptr, 0, &ret) == SHVI_E_NOT_READY);
    }

    // module_unregister removes scripts and callbacks of that owner.
    g_api->module_unregister(&owner);
    h.Frame();
    CHECK(g_ticks == 1);
    CHECK(h.Scripts().Live() == 0);

    // The guard latch stops everything and refuses new registrations.
    CHECK(g_api->script_register(&owner, NativeScript, nullptr) == SHVI_OK);
    h.Block("test");
    CHECK(g_api->is_blocked() == 1);
    CHECK(g_api->script_register(&owner, NativeScript, nullptr) == SHVI_E_BLOCKED);
    h.Frame();
    CHECK(h.Scripts().Live() <= 1);  // reaped on the next scheduler tick
    CHECK(Logged("online guard latched"));
}

// ---- ABI 1.13 game_image
static void TestGameImage() {
    static unsigned char image[64];
    HostConfig cfg;
    cfg.gameImage = [](std::size_t* size) -> void* {
        *size = sizeof(image);
        return image;
    };
    Host h(std::move(cfg));
    const shvi_api* api = h.Api();
    std::size_t size = 0;
    CHECK(api->game_image(&size) == image && size == sizeof(image));
    CHECK(api->game_image(nullptr) == image);
    h.Block("test");  // the guard latch hides it
    size = 1;
    CHECK(api->game_image(&size) == nullptr && size == 0);
}

// ---- ABI 1.14 game_find, game_call
static std::uint64_t g_callResult;
static int g_callStatus = 1, g_heapStatus = 1, g_badArgs = 1, g_tooMany = 1;
static void CallTick(void*) {
    const std::uint64_t args[3] = {40, 1, 1};
    g_callStatus = g_api->game_call(reinterpret_cast<void*>(&AddThree), 0, args, 3, &g_callResult);
    g_heapStatus = g_api->game_call(reinterpret_cast<void*>(&AddThree), SHVI_CALL_SCRIPT_HEAP, args, 3, nullptr);
    g_badArgs = g_api->game_call(nullptr, 0, args, 3, nullptr);
    g_tooMany = g_api->game_call(reinterpret_cast<void*>(&AddThree), 0, args, SHVI_CALL_MAX_ARGS + 1, nullptr);
}
static void TestGameCode() {
    static unsigned char image[64];
    std::memset(image, 0x90, sizeof(image));
    const unsigned char once[] = {0x48, 0x8D, 0x0D, 0x11, 0x22, 0x33, 0x44, 0xE8};
    const unsigned char twice[] = {0x41, 0x56, 0x57};
    std::memcpy(image + 10, once, sizeof(once));
    std::memcpy(image + 30, twice, sizeof(twice));
    std::memcpy(image + 61, twice, sizeof(twice));  // the last bytes of the image count too
    HostConfig cfg;
    cfg.gameImage = [](std::size_t* size) -> void* {
        *size = sizeof(image);
        return image;
    };
    Host h(std::move(cfg));
    g_api = h.Api();
    std::uint32_t matches = 0;
    CHECK(g_api->game_find("48 8D 0D ? ? ? ? E8", &matches) == image + 10 && matches == 1);
    CHECK(g_api->game_find("48 8d 0d ?? ?? ?? ?? e8", nullptr) == image + 10);
    CHECK(g_api->game_find("41 56 57", &matches) == nullptr && matches == 2);   // not unique
    CHECK(g_api->game_find("CC CC", &matches) == nullptr && matches == 0);      // not there
    CHECK(g_api->game_find("? 8D", &matches) == nullptr && matches == 0);       // a wildcard at an end
    CHECK(g_api->game_find("48 8", &matches) == nullptr && matches == 0);       // not a byte
    CHECK(g_api->game_find("", &matches) == nullptr && g_api->game_find(nullptr, &matches) == nullptr);

    int owner = 0;
    CHECK(g_api->tick_register(&owner, CallTick, nullptr) == SHVI_OK);
    h.Frame();
    CHECK(g_callStatus == SHVI_OK && g_callResult == 42);
    CHECK(g_heapStatus == SHVI_E_UNSUPPORTED);  // no script backend with a heap here
    CHECK(g_badArgs == SHVI_E_INVALID_ARG && g_tooMany == SHVI_E_INVALID_ARG);
    h.Block("test");
    CHECK(g_api->game_find("48 8D 0D ? ? ? ? E8", &matches) == nullptr && matches == 0);
}

// ---- ABI 1.12 ped_create
class FakePedScripts final : public ScriptBackend {
public:
    std::uint64_t lastModel = 0;
    int frames_ = 0, framesUntilDone_ = 3;
    bool supported_ = true, ownerReady_ = true, refuse_ = false;  // refuse_: the task finishes with no ped
    int callCount = 0;
    std::uint64_t taskBuf_[7] = {};

    bool SupportsPedCreate() const override { return supported_; }
    int OwnerTick() override { return ownerReady_ ? SHVI_OK : SHVI_E_NOT_READY; }
    int PedCreateStart(std::uint64_t model, float, float, float, float, std::uint64_t* task) override {
        ++callCount;
        if (!supported_) return SHVI_E_UNSUPPORTED;
        if (!ownerReady_) return SHVI_E_NOT_READY;
        lastModel = model;
        frames_ = 0;
        taskBuf_[0] = taskBuf_[1] = 0;
        *task = reinterpret_cast<std::uint64_t>(taskBuf_);
        return SHVI_OK;
    }
    int ReadCreationTask(std::uint64_t task, std::int32_t* status, std::uint64_t ref[2]) override {
        if (!task) return SHVI_E_INVALID_ARG;
        auto* q = reinterpret_cast<std::uint64_t*>(task);
        *status = frames_ >= framesUntilDone_ ? 5 : 3;
        const bool ped = frames_ >= framesUntilDone_ && !refuse_;
        ref[0] = ped ? 0x1234567890ABCDEFull : 0;
        ref[1] = ped ? 0xFEDCBA0987654321ull : 0;
        q[2] = static_cast<std::uint64_t>(*status) << 16;
        q[5] = ref[0];
        q[6] = ref[1];
        return SHVI_OK;
    }
    int PinObject(std::uint64_t, std::uint64_t* pin) override {
        *pin = 1;
        return SHVI_OK;
    }
    int UnpinObject(std::uint64_t) override { return SHVI_OK; }
    int TaskIsCompleted(std::uint64_t, std::int32_t*) override { return SHVI_E_UNSUPPORTED; }
    void Tick() { ++frames_; }
};

class FakePedNatives final : public NativeBackend {
public:
    std::vector<std::string> calls;
    std::uint64_t ret[4] = {};

    void Begin(std::uint64_t hash) override {
        if (hash == shvi_engine_hash("SET_ENTITY_VISIBLE")) calls.push_back("SET_ENTITY_VISIBLE");
    }
    void Push(std::uint64_t) override {}
    std::uint64_t* Call() override { return ret; }
    bool Exists(std::uint64_t hash) override { return hash == shvi_engine_hash("SET_ENTITY_VISIBLE"); }
};

static void TestPedCreate() {
    g_lines.clear();
    FakePedNatives natives;
    FakePedScripts scripts;
    HostConfig cfg = Config(&natives);
    cfg.scripts = &scripts;
    Host h(cfg);
    g_api = h.Api();

    // With no backend support, unsupported.
    scripts.supported_ = false;
    shvi_entity_ref ped{};
    CHECK(g_api->ped_create(0x6B13B6B43F959856ull, 1.0f, 2.0f, 3.0f, 0.5f, 1000, &ped) == SHVI_E_UNSUPPORTED);

    // With support but not in a script fiber, not ready.
    scripts.supported_ = true;
    CHECK(g_api->ped_create(0x6B13B6B43F959856ull, 1.0f, 2.0f, 3.0f, 0.5f, 1000, &ped) == SHVI_E_NOT_READY);

    // Inside a script, it creates and waits.
    int owner = 0;
    static bool runScript = false;
    auto script = [](void*) {
        shvi_entity_ref ped{};
        CHECK(g_api->ped_create(0x6B13B6B43F959856ull, 1.0f, 2.0f, 3.0f, 0.5f, 10000, &ped) == SHVI_OK);
        CHECK(ped.lo == 0x1234567890ABCDEFull);
        CHECK(ped.hi == 0xFEDCBA0987654321ull);
        runScript = true;
        for (;;) g_api->script_wait(0);
    };
    CHECK(g_api->script_register(&owner, script, nullptr) == SHVI_OK);

    // Tick until the ped is created (3 frames).
    for (int i = 0; i < 5; ++i) {
        h.Frame();
        scripts.Tick();
        g_now += 50;
    }
    CHECK(runScript);
    CHECK(natives.calls.size() > 0 && natives.calls[0] == "SET_ENTITY_VISIBLE");
    CHECK(Logged("ped_create:"));
    CHECK(Logged("ok"));
}

static void TestPedCreateFailures() {
    g_lines.clear();
    FakePedScripts scripts;
    HostConfig cfg = Config();
    cfg.scripts = &scripts;
    Host h(cfg);
    g_api = h.Api();

    // Task with no reference is a failure.
    int owner = 0;
    scripts.framesUntilDone_ = 1;  // the task finishes with status 5 but no ref
    scripts.refuse_ = true;
    static bool didFail = false;
    auto script = [](void*) {
        shvi_entity_ref ped{};
        int rc = g_api->ped_create(0x6B13B6B43F959856ull, 0, 0, 0, 0, 1000, &ped);
        CHECK(rc == SHVI_E_FAILED);
        CHECK(ped.lo == 0 && ped.hi == 0);
        didFail = true;
        for (;;) g_api->script_wait(0);
    };
    CHECK(g_api->script_register(&owner, script, nullptr) == SHVI_OK);
    for (int i = 0; i < 5; ++i) {
        h.Frame();
        scripts.Tick();
        g_now += 50;
    }
    CHECK(didFail);
    CHECK(Logged("the game refused it"));
}

// ---- shared draw layer (src/engine/draw.h)
static void TestDrawListPublishClear() {
    shvi::draw::DrawList d;
    d.AddRect(0.1f, 0.2f, 0.3f, 0.4f, 0xFF0000FFu);
    d.AddText("hi", 0.5f, 0.5f, 0.4f, 0xFFFFFFFFu, 1);
    CHECK(d.Pending() == 2 && d.Front()->empty());
    auto g = d.Generation();
    d.Publish();
    auto f = d.Front();
    CHECK(f->size() == 2 && d.Pending() == 0 && d.Generation() == g + 1);
    CHECK((*f)[0].kind == shvi::draw::Item::Kind::Rect && (*f)[0].h == 0.4f && (*f)[0].rgba == 0xFF0000FFu);
    CHECK((*f)[1].kind == shvi::draw::Item::Kind::Text && (*f)[1].text == "hi" && (*f)[1].align == 1);
    d.AddRect(0, 0, 1, 1, 0);
    d.Clear();
    CHECK(d.Front()->empty() && d.Pending() == 0);
    CHECK(f->size() == 2);  // a frame a consumer still holds stays intact
}

static void TestDrawTextClamps() {
    shvi::draw::DrawList d;
    d.AddText("a", 0, 0, 0.3f, 0, -1, -5);
    d.AddText("b", 0, 0, 0.3f, 0, 7, 99);
    d.AddText("c", 0, 0, 0.3f, 0, 2, shvi::draw::kFontDisplay);
    d.Publish();
    auto f = d.Front();
    CHECK((*f)[0].align == 0 && (*f)[0].font == shvi::draw::kFontRegular);
    CHECK((*f)[1].align == 2 && (*f)[1].font == shvi::draw::kFontRegular);
    CHECK((*f)[2].align == 2 && (*f)[2].font == shvi::draw::kFontDisplay);
}

static void TestDrawUiEntryPoints() {
    auto& d = shvi::draw::List();
    d.Clear();
    shvi::draw::Rect(0.25f, 0.1f, 0.5f, 0.2f, 0x112233FFu);
    shvi::draw::Text(nullptr, 0.1f, 0.1f, 0.35f, 0, 0xFFFFFFFFu, 0);  // ignored
    char s[] = "MENU";
    shvi::draw::Text(s, 0.5f, 0.12f, 0.4f, shvi::draw::kFontBold, 0xFFFFFFFFu, 1);
    s[0] = 'X';  // the text was copied
    shvi::draw::FinishTick(true);
    auto f = d.Front();
    CHECK(f->size() == 2 && (*f)[1].text == "MENU" && (*f)[1].font == shvi::draw::kFontBold && (*f)[1].scale == 0.4f);
    shvi::draw::FinishTick(false);
    CHECK(d.Front()->empty());
}

static void TestDrawPlatform() {
    struct Counter final : shvi::draw::Platform {
        int n = 0;
        void DisableMenuControls() override { ++n; }
    } c;
    shvi::draw::SetPlatform(nullptr);
    shvi::draw::DisableMenuControls();  // no platform: no-op
    shvi::draw::SetPlatform(&c);
    shvi::draw::DisableMenuControls();
    shvi::draw::DisableMenuControls();
    CHECK(c.n == 2);
    shvi::draw::SetPlatform(nullptr);
}

int main() {
    TestScheduler();
    TestHost();
    TestDrawListPublishClear();
    TestDrawTextClamps();
    TestDrawUiEntryPoints();
    TestDrawPlatform();
    TestPedCreate();
    TestPedCreateFailures();
    TestGameImage();
    TestGameCode();
    if (g_failures) {
        std::printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("engine tests passed\n");
    return 0;
}
