// ScriptHook VI PS5 runtime (see runtime.h). Builds for PS5 (prospero-clang) and, for tests, for the
// desktop: the PS5-only parts are behind SHVI_PLATFORM_PS5.
#include "runtime.h"

#include "draw.h"
#include "engine/host.h"
#include "flip.h"
#include "game_profile.h"
#include "native_call.h"
#include "pad_map.h"

#include <atomic>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>

#if defined(SHVI_PLATFORM_PS5)
#  include <ps5/klog.h>
#  include <sys/stat.h>
#endif

// The shared control page: the loader allocates it in the game, fills the resolved profile and the
// hook-saved originals, and writes its game address into this pointer before calling runtime_start. The
// thunks (hooks.cpp) and the Scaleform backend read the profile from here; it is null in the dry run and
// on any path with no loader, so every consumer null-checks it and stays inert. Exported (shvi_ps5_*).
extern "C" shvi_ps5_control_page* shvi_ps5_runtime_ctrl = nullptr;

// The control-action ids the menu blocks each frame while it owns input (DISABLE_CONTROL_ACTION). Raw
// pad buttons are already masked by the pad hook (PadClaim -> runtime_pad); this additionally suppresses
// actions the game reads through the control manager (aim, attack, mapped menu nav). The id list is
// build-specific — resolve it against the PS5 build and set it with shvi_ps5_runtime_set_block_controls;
// empty by default, so the path is inert until then.
namespace {
const std::int32_t* g_blockIds = nullptr;
int g_blockCount = 0;

// The default control-action ids the menu blocks each frame while it owns input. These are the RAGE
// control-manager indices for the overlapping actions: the frontend nav/accept/cancel the menu drives,
// plus aim/attack so the player neither shoots nor aims while navigating. The values are the long-stable
// GTA control enum (GTA V / RDR2 / GTA Online), which GTA VI is expected to inherit for these core
// actions; CONFIRM the numbering against the PS5 build before trusting it on console (a wrong id disables
// the wrong action — harmless and reversible in story mode, but visible). The raw pad buttons are already
// masked by the pad hook (SHVI_PAD_MENU_MASK); this is the control-manager belt-and-braces. A mod can
// override the set via shvi_ps5_runtime_set_block_controls.
const std::int32_t kDefaultBlockControls[] = {
    24,   // INPUT_ATTACK
    25,   // INPUT_AIM
    140,  // INPUT_MELEE_ATTACK_LIGHT (so a Square/press doesn't swing)
    188,  // INPUT_FRONTEND_UP
    189,  // INPUT_FRONTEND_DOWN
    190,  // INPUT_FRONTEND_LEFT
    191,  // INPUT_FRONTEND_RIGHT
    201,  // INPUT_FRONTEND_ACCEPT
    202,  // INPUT_FRONTEND_CANCEL
    203,  // INPUT_FRONTEND_X
    204,  // INPUT_FRONTEND_Y
};
}  // namespace
extern "C" void shvi_ps5_runtime_set_block_controls(const std::int32_t* ids, int n) {
    g_blockIds = (ids && n > 0) ? ids : nullptr;
    g_blockCount = g_blockIds ? n : 0;
}

// The one mod linked into this image (shvi.h entry points, built with the mod's sources).
extern "C" int shvi_plugin_load(const shvi_api* api);
#if defined(_MSC_VER)  // host tests built with MSVC: no weak symbols, use a linker alias
extern "C" void shvi_plugin_unload(void);
extern "C" void shvi_ps5_no_unload(void) {}
#  pragma comment(linker, "/alternatename:shvi_plugin_unload=shvi_ps5_no_unload")
#  define SHVI_HAS_UNLOAD() (&shvi_plugin_unload != &shvi_ps5_no_unload)
#else
extern "C" __attribute__((weak)) void shvi_plugin_unload(void);
#  define SHVI_HAS_UNLOAD() (&shvi_plugin_unload != nullptr)
#endif

namespace {

using shvi::engine::Host;
using shvi::engine::HostConfig;

char g_owner;  // the image has one module: everything the mod registers belongs to it
std::unique_ptr<Host> g_host;
std::FILE* g_logFile = nullptr;
bool g_stdout = false;
std::mutex g_logMutex;
std::uint32_t g_pad = 0;
std::uint64_t g_lastFrameId = ~0ull;

// Frame decoupling (PS5): the tick hook fires on the game's hot PLAYER_PED_ID thread, mid-native-dispatch.
// Running the whole engine frame there (the stack-switching script scheduler) destabilizes the game
// (proven on hardware). So the tick only PUBLISHES the current frame id here, and a dedicated runtime
// thread (created in the game by the loader, see shvi_ps5_runtime_thread) picks up each new id and runs
// the engine frame off the hot path. g_frameRequest is written by the tick thread and read by the runtime
// thread; g_frameDone is touched only by the runtime thread (the single pump caller).
std::atomic<std::uint64_t> g_frameRequest{0};
std::uint64_t g_frameDone = 0;
std::atomic<bool> g_runtimeThreadRun{false};

shvi::ps5::PadClaim g_claim;                // UI_DISABLE_MENU_CONTROLS -> the pad hook
shvi::engine::NullNatives g_noNatives;      // until a PS5 native table exists
shvi::ps5::DrawNatives g_natives(g_noNatives);  // the menu goes to the shared draw::List()

void LogLine(const char* line) {
    std::lock_guard lock(g_logMutex);
    if (g_logFile) {
        std::fprintf(g_logFile, "%s\n", line);
        std::fflush(g_logFile);
    }
    if (g_stdout) std::printf("%s\n", line);
#if defined(SHVI_PLATFORM_PS5)
    klog_printf("[shvi] %s\n", line);
#endif
}

void EmitKey(std::uint32_t vk, int down, void*) {
    if (g_host) g_host->Key(vk, down != 0);
}

}  // namespace

extern "C" int shvi_ps5_runtime_start(const shvi_ps5_runtime_config* cfg) {
    if (g_host) return SHVI_E_INVALID_ARG;
    shvi_ps5_runtime_config c{};
    if (cfg) c = *cfg;
    std::string logPath = c.log_path ? c.log_path : "/data/shvi/shvi.log";
#if defined(SHVI_PLATFORM_PS5)
    mkdir("/data", 0777);
    mkdir("/data/shvi", 0777);
#endif
    g_logFile = std::fopen(logPath.c_str(), "a");
    g_stdout = c.to_stdout != 0;

    HostConfig hc;
    hc.gameName = c.game_name ? c.game_name : "GTA VI (PS5)";
    hc.gameBuild = c.game_build;
    hc.platform = "ps5";
    hc.log = &LogLine;
    hc.ownerOf = [](void*) -> void* { return &g_owner; };
    // natives: the UI_* draw names are answered here (draw.h); the rest return 0 until a PS5 profile and
    // native table exist
    hc.natives = &g_natives;
    shvi::draw::SetPlatform(&g_claim);
    g_host = std::make_unique<Host>(hc);
    g_host->Log("ScriptHook VI PS5 runtime: ABI %d.%d, platform %s", SHVI_ABI_MAJOR, SHVI_ABI_MINOR,
                SHVI_PLATFORM_NAME);
#if defined(SHVI_PLATFORM_PS5)
    // Install the default control-block set (the mod may replace it). Inert off-console / with no tick
    // hook: shvi_ps5_runtime_frame only issues the block while the menu owns input and the handler is
    // resolved.
    shvi_ps5_runtime_set_block_controls(kDefaultBlockControls,
                                        static_cast<int>(sizeof(kDefaultBlockControls) /
                                                         sizeof(kDefaultBlockControls[0])));
#endif
    int rc = shvi_plugin_load(g_host->Api());
    g_host->Log("mod: shvi_plugin_load -> %d", rc);
    if (rc != SHVI_OK) g_host->RemoveOwner(&g_owner);
    return rc;
}

extern "C" void shvi_ps5_runtime_frame(void) {
    if (!g_host) return;
#if defined(SHVI_PLATFORM_PS5) && defined(SHVI_RT_DIAG)
    // First-frame-only breadcrumbs: the last one printed before a SIGSEGV identifies the faulting sub-call
    // when runtime_frame runs on the decoupled shvi_rt thread. Only the first pump logs (the fault is
    // immediate), so klog is not spammed. Remove once the 0x70 fault is localized.
    static bool diag_once = true;
    const bool diag = diag_once;
    diag_once = false;
    if (diag) klog_printf("[shvi] rt-diag: frame begin (thread-local context test)\n");
#endif
    g_host->Frame();
#if defined(SHVI_PLATFORM_PS5) && defined(SHVI_RT_DIAG)
    if (diag) klog_printf("[shvi] rt-diag: after g_host->Frame()\n");
#endif
    // What the scripts drew this frame goes to the flip thread; after the online guard latched the
    // menu disappears instead of staying frozen on screen.
    shvi::draw::FinishTick(!g_host->Blocked());
#if defined(SHVI_PLATFORM_PS5) && defined(SHVI_RT_DIAG)
    if (diag) klog_printf("[shvi] rt-diag: after draw::FinishTick()\n");
#endif
    // While the menu owns input this frame, call DISABLE_CONTROL_ACTION for the overlapping actions so
    // the game's control manager (not just the raw pad) ignores them. We are on the tick thread, which
    // carries the game's GtaThread in TLS, so the native handler can run. Only on PS5 with a resolved
    // handler and a non-empty id list; inert everywhere else.
#if defined(SHVI_PLATFORM_PS5)
    if (shvi_ps5_runtime_ctrl && g_claim.Claimed() && g_blockCount) {
        auto fn = reinterpret_cast<shvi_vi_handler>(shvi_ps5_runtime_ctrl->profile.native_disable_control);
        shvi_vi_disable_controls(fn, g_blockIds, g_blockCount);
    }
#endif
#if defined(SHVI_PLATFORM_PS5) && defined(SHVI_RT_DIAG)
    if (diag) klog_printf("[shvi] rt-diag: after disable_controls gate\n");
#endif
    g_claim.EndFrame();
#if defined(SHVI_PLATFORM_PS5) && defined(SHVI_RT_DIAG)
    if (diag) klog_printf("[shvi] rt-diag: frame end OK (survived a full frame on shvi_rt)\n");
#endif
}

extern "C" void shvi_ps5_runtime_frame_at(std::uint64_t frame_id) {
    // A hook inside a function the game calls several times per frame (a PS4 menu patches
    // IS_PLAYER_ONLINE and gates on GET_FRAME_COUNT the same way) must not tick scripts more than once.
    if (frame_id == g_lastFrameId) return;
    g_lastFrameId = frame_id;
    shvi_ps5_runtime_frame();
}

// Called by the tick thunk (hooks.cpp) on the game's hot thread -- just records the current frame id. Must
// stay trivial: the heavy frame work is done by the runtime thread's pump, not here. Exported (shvi_ps5_*).
extern "C" void shvi_ps5_runtime_signal(std::uint64_t frame_id) {
    g_frameRequest.store(frame_id, std::memory_order_relaxed);
}

// Runs the engine frame once if the tick has published a new frame id since the last pump. Called only by
// the runtime thread (so g_frameDone needs no atomicity). Returns 1 if a frame ran, else 0. Exported so a
// host test can drive it directly in place of the thread loop.
extern "C" int shvi_ps5_runtime_pump(void) {
    std::uint64_t id = g_frameRequest.load(std::memory_order_relaxed);
    if (id == g_frameDone) return 0;
    g_frameDone = id;
    shvi_ps5_runtime_frame();
    return 1;
}

// Composite the mod menu onto the game's live scan-out buffer. The runtime is in-process, so it reads the
// game's video-out globals directly (addresses resolved into the profile by the loader) and hands each
// buffer to the tiled CPU rasterizer (shvi_ps5_runtime_draw). Degrades safely: nothing drawn unless the
// globals are resolved and pass shvi_ps5_flip_plan's validation; a closed menu draws zero items. TLS-free.
// M1 draws every registered buffer (front_only=0); M2 switches to the front buffer only.
#if defined(SHVI_PLATFORM_PS5)
static void shvi_ps5_overlay(void) {
    shvi_ps5_control_page* ctrl = shvi_ps5_runtime_ctrl;
    if (!ctrl) return;
    const shvi_ps5_game_profile& pr = ctrl->profile;
    if (!pr.flip_buffer_table || !pr.flip_buffer_count || !pr.flip_dims) return;

    shvi_ps5_flip_raw raw{};
    raw.count = *reinterpret_cast<volatile std::uint32_t*>(static_cast<std::uintptr_t>(pr.flip_buffer_count));
    raw.current = pr.flip_current_index
                      ? *reinterpret_cast<volatile std::uint32_t*>(static_cast<std::uintptr_t>(pr.flip_current_index))
                      : 0;
    std::uint64_t wh = *reinterpret_cast<volatile std::uint64_t*>(static_cast<std::uintptr_t>(pr.flip_dims));
    raw.width = static_cast<std::uint32_t>(wh);
    raw.height = static_cast<std::uint32_t>(wh >> 32);
    std::uint32_t n = raw.count < 8 ? raw.count : 8;
    for (std::uint32_t i = 0; i < n; ++i)
        raw.buffers[i] = *reinterpret_cast<volatile std::uint64_t*>(
            static_cast<std::uintptr_t>(pr.flip_buffer_table + i * SHVI_PS5_FLIP_TABLE_STRIDE));

    shvi_ps5_surface surf[8];
    // Draw only the buffer on screen now (front) when the game exposes its current-buffer index: the
    // clean, flicker-free path, and half the compositing of drawing both. Fall back to every buffer when
    // the index is unresolved.
    int front_only = pr.flip_current_index ? 1 : 0;
    int m = shvi_ps5_flip_plan(&raw, front_only, surf, 8);
    for (int i = 0; i < m; ++i) shvi_ps5_runtime_draw(&surf[i]);
}
#endif

// The decoupled runtime thread entry: the loader creates this as a real game thread (scePthreadCreate) so
// the engine frame runs on a clean stack we own, not on the borrowed PLAYER_PED_ID thread mid-native-
// dispatch (which crashes the game). It polls the tick's frame signal and pumps a frame per new game frame,
// sleeping through the game's sceKernelUsleep (from the control page) between polls. Exported (shvi_ps5_*).
extern "C" void* shvi_ps5_runtime_thread(void* arg) {
    (void)arg;
    g_runtimeThreadRun.store(true, std::memory_order_release);
    while (g_runtimeThreadRun.load(std::memory_order_acquire)) {
        shvi_ps5_runtime_pump();
#if defined(SHVI_PLATFORM_PS5)
        shvi_ps5_overlay();
#endif
        shvi_ps5_control_page* ctrl = shvi_ps5_runtime_ctrl;
        if (ctrl && ctrl->usleep_fn) {
            reinterpret_cast<void (*)(unsigned)>(static_cast<std::uintptr_t>(ctrl->usleep_fn))(2000u); // ~2ms
        } else {
            for (volatile int i = 0; i < 200000; ++i) { /* no sleep fn: coarse spin, should not happen */ }
        }
    }
    return nullptr;
}

extern "C" std::uint32_t shvi_ps5_runtime_pad(std::uint32_t buttons) {
    if (!g_host) return buttons;
    shvi_ps5_pad_edges(g_pad, buttons, &EmitKey, nullptr);
    g_pad = buttons;
    return g_claim.Claimed() ? buttons & ~SHVI_PAD_MENU_MASK : buttons;
}

extern "C" int shvi_ps5_runtime_draw(const shvi_ps5_surface* surface) {
    if (!surface) return 0;
    std::shared_ptr<const shvi::draw::Frame> frame = shvi::draw::List().Front();  // kept alive while drawing
    return frame->empty() ? 0 : shvi::ps5::Rasterize(*frame, *surface);
}

extern "C" void shvi_ps5_runtime_block(const char* why) {
    if (g_host) g_host->Block(why);
}

extern "C" unsigned shvi_ps5_runtime_live(void) {
    return g_host ? static_cast<unsigned>(g_host->Scripts().Live()) : 0;
}

extern "C" unsigned shvi_ps5_runtime_crashed(void) {
    return g_host ? static_cast<unsigned>(g_host->Scripts().Crashed()) : 0;
}

extern "C" void shvi_ps5_runtime_stop(void) {
    if (!g_host) return;
    g_runtimeThreadRun.store(false, std::memory_order_release);  // ask the runtime thread to exit its loop
    if (SHVI_HAS_UNLOAD()) shvi_plugin_unload();
    g_host->RemoveOwner(&g_owner);
    g_host->Scripts().Tick();  // reap the mod's scripts
    g_host->Log("runtime stopped");
    g_host.reset();
    shvi::draw::List().Clear();
    shvi::draw::SetPlatform(nullptr);
    g_lastFrameId = ~0ull;
    if (g_logFile) {
        std::fclose(g_logFile);
        g_logFile = nullptr;
    }
}
