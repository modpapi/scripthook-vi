// Sample plugin (C++, ABI 1.9): script contexts, script arrays and native tasks.
// Build output: script_tasks.asi -> <game>\shvi\plugins\
//
// F9 runs the checks once and writes the results to shvi.log, then one result line. None of them changes the player.
// 1. Worn kits: _GET_EQUIPPED_ITEM_KIT_DATA_FOR_PED returns a script array. The native looks its element
//    type up in the calling script, so it runs inside a ScriptContext for story000.
// 2. Model: requests the ped model cs_abel as a NativeTask, then checks HAS_MODEL_LOADED and releases it.
// 3. Outfit fetch: copies the player's outfit into a new collection, starts the async fetch of its kits
//    as a NativeTask, waits for the game to report it done, then releases the collection.
// Build 1794606036 only.
#include <shvi/natives_full.hpp>
#include <shvi/shvi.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>

namespace {

namespace N = shvi::nativedb;

constexpr std::uint32_t kStory000 = 0x5B5EEFFEu;
// Task<DynamicOutfitHandle>, the task type the game's wardrobe code awaits.
constexpr std::uint64_t kOutfitTask = 0xAF22FD63D109E336ull;
// Task<T> that _REQUEST_MODEL_ASYNC takes (program native type 0xDA9).
constexpr std::uint64_t kModelTask = 0xDCC858896274F316ull;
// Model key of "cs_abel": low 64 bits of MurmurHash3_x64_128 of the lower-cased name. Model natives take it by value.
constexpr std::uint64_t kCsAbel = 0xF9B2513AFA3DB54Cull;
constexpr int kLoadFrames = 60;
constexpr std::uint32_t kKeyF9 = 0x78;
constexpr std::uint32_t kTimeoutMs = 5000;

std::atomic<bool> g_run{false};

void Log(const char* text) { shvi::api()->log(text); }

struct Kit {
    std::uint32_t kit, state, category, value;
};

bool LogWornKits(shvi_entity_ref ped) {
    char msg[160];
    shvi::ScriptContext ctx(kStory000);
    if (!ctx.Ok()) {
        Log("script_tasks: story000 is not running");
        return false;
    }
    shvi::ScriptArray kits(N::MISC::_0x21657BA953693A3B(ped));
    std::snprintf(msg, sizeof(msg), "script_tasks: worn kits: ok %d, count %u, element size %u", kits.Ok(),
                  kits.Count(), kits.Stride());
    Log(msg);
    for (std::uint32_t i = 0; i < kits.Count() && i < 8; ++i) {
        Kit k{};
        if (!kits.Read(i, &k)) break;
        std::snprintf(msg, sizeof(msg), "script_tasks:   kit %08X state %08X category %08X", k.kit, k.state,
                      k.category);
        Log(msg);
    }
    return kits.Ok() && kits.Count() > 0;
}

bool ModelLoaded(std::uint64_t model) {
    return (shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash("HAS_MODEL_LOADED"), model) & 0xFF) != 0;
}

bool RequestModel() {
    char msg[160];
    const bool before = ModelLoaded(kCsAbel);
    // The model key and no cancellation token.
    const std::uint64_t args[] = {kCsAbel, 0};
    shvi::NativeTask request(shvi::sdk::EngineHash("_0x8D3BF9249A7145EE"), kModelTask, args, 2);
    const bool done = request.Wait(kTimeoutMs);
    // The model can finish loading a few frames after the task.
    int frames = 0;
    while (!ModelLoaded(kCsAbel) && frames < kLoadFrames) {
        shvi::wait(0);
        ++frames;
    }
    const bool after = ModelLoaded(kCsAbel);
    std::snprintf(msg, sizeof(msg),
                  "script_tasks: model cs_abel: loaded before %d, start %d, done %d, loaded after %d (%d frames)", before,
                  request.Result(), done, after, frames);
    Log(msg);
    // Lets the game unload the model again.
    shvi::invoke<void>(shvi::sdk::EngineHash("SET_MODEL_AS_NO_LONGER_NEEDED"), kCsAbel);
    return done && after;
}

bool FetchOutfit(shvi_entity_ref ped) {
    char msg[160];
    bool done = false;
    // Creates a new, empty outfit collection.
    const std::int32_t collection = N::PLAYER::_0xF3C87E2F9F2FF6B1();
    // 0 or -1: no collection was made, so there is nothing to fill or release.
    if (collection == 0 || collection == -1) {
        std::snprintf(msg, sizeof(msg), "script_tasks: outfit fetch: no collection (%d)", collection);
        Log(msg);
        return false;
    }
    // Copies the player's current outfit into the collection. The ped is only read.
    const bool copied = N::_UNNAMED::_0xB50C7619AE6B8700(ped, collection);
    {
        const std::uint64_t args[] = {shvi::to_slot(collection), 0};
        // Starts loading the collection's kits as a task. Nothing is put on the ped.
        shvi::NativeTask fetch(shvi::sdk::EngineHash("_0x7CB2C44217AD78A0"), kOutfitTask, args, 2);
        // Waits until the game's Task.IsCompleted is true, or the timeout passes.
        done = fetch.Wait(kTimeoutMs);
        std::snprintf(msg, sizeof(msg), "script_tasks: outfit fetch: copied %d, start %d, done %d", copied,
                      fetch.Result(), done);
        Log(msg);
    }
    // Releases the collection again.
    N::_UNNAMED::_0x8D7FC24751107432(collection);
    return copied && done;
}

void ScriptMain(void*) {
    Log("script_tasks: F9 runs the ABI 1.9 checks");
    for (;;) {
        shvi::wait(100);
        if (!g_run.exchange(false)) continue;
        const shvi_entity_ref ped = N::PLAYER::PLAYER_PED_ID();
        int passed = LogWornKits(ped);
        passed += RequestModel();
        passed += FetchOutfit(ped);
        char msg[80];
        std::snprintf(msg, sizeof(msg), "script_tasks: result: %d of 3 checks passed", passed);
        Log(msg);
    }
}

void OnKey(std::uint32_t vk, int down, void*) {
    if (vk == kKeyF9 && down) g_run = true;
}

}  // namespace

extern "C" SHVI_PLUGIN_EXPORT int shvi_plugin_load(const shvi_api* a) {
    if (!shvi_api_compatible(a)) return SHVI_E_ABI_MISMATCH;
    shvi::api() = a;
    a->keyboard_register(OnKey, nullptr);
    return a->script_register(SHVI_THIS_MODULE, ScriptMain, nullptr);
}
