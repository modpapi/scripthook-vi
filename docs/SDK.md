# ScriptHook VI SDK: one mod, every platform

This SDK builds a GTA VI story-mode mod from **one source tree** for:

| Target | Output | Runs in | Status |
|---|---|---|---|
| `pc` | `<mod>.asi` (Windows DLL) | The engine, `ScriptHookVI.dll` (today the Xbox exe under a VIctory-based layer, larp or darner) | in game ✅ |
| `sim` | `<mod>.so` / the PC `.asi` | `shvi_sim`, the offline simulator: no game, scripted keys, menu as text | ✅ (CI) |

PS5 mods are built from the same source with the separate
[scripthook-vi-ps5](https://github.com/modpapi/scripthook-vi-ps5) repository, which uses this SDK as a submodule.

Story mode and offline only. Every host stops all mods when it detects an online session.

> This is a research and education project that uses reverse engineering. It shares no proprietary files. See [Purpose and rules](../README.md#purpose-and-rules).

## Quick start (the `shvi` CLI)

The [`shvi` CLI](https://github.com/modpapi/shvi) has its own repository, releases and install guide. It fetches
this SDK and the engine for you.

```sh
shvi doctor                 # what this machine can build, and how to fix the rest
shvi new                    # guided: name, language (C++ / C), template, CI workflow
cd my-mod
shvi build                  # every target in shvi.json   (--target pc|sim)
shvi test                   # build + run the mod in the simulator (ctest)
shvi sim                    # run it in the simulator and print the menu
shvi package                # dist/<id>-<version>-pc.zip
shvi deploy pc --game "D:\Games\GTA VI"
```

`shvi new` without flags asks everything. For scripts: `shvi new --yes --name "My Mod" --lang cpp --template trainer`.

### Templates

| Template | Language | What you get |
|---|---|---|
| `blank` | C or C++ | one script loop that logs every 5 s |
| `menu` | C++ | a menu (F4) with Player, World and Settings pages |
| `trainer` | C++ | a mod-menu trainer: heal, god mode, never wanted, teleport, vehicle repair, lock time; a feature appears only when the running build binds its natives |

### A generated project

```
my-mod/
  shvi.json                    name, id, version, language, template, targets, SDK version
  CMakeLists.txt               include(ShviMod.cmake) + shvi_add_mod(my_mod SOURCES src/main.cpp)
  src/main.cpp                 your mod (src/features.hpp for the trainer)
  .github/workflows/build.yml  simulate (ubuntu) + pc (windows) jobs; zips attached to v* releases
  README.md  .gitignore
```

## What each platform needs

| Target | Host | Tools |
|---|---|---|
| `pc` | Windows | Visual Studio 2022+ with C++ (MSVC x64), CMake ≥ 3.24 (VS ships one) |
| `sim` | Linux / macOS (on Windows the PC build is simulated) | any C++20 compiler, CMake |

## Without the CLI

```cmake
cmake_minimum_required(VERSION 3.24)
project(my_mod LANGUAGES C CXX)
include($ENV{SHVI_SDK}/sdk/cmake/ShviMod.cmake)
enable_testing()
shvi_add_mod(my_mod SOURCES src/main.cpp)   # .asi / .so depending on the platform
```

```sh
cmake -S . -B build/pc -A x64 && cmake --build build/pc --config Release           # pc
cmake -S . -B build/sim && cmake --build build/sim && ctest --test-dir build/sim   # sim
```

`shvi_add_mod(<name> SOURCES ... [INCLUDES ...] [DEFINES ...] [LIBS ...] [SIM_ARGS ...] [NO_INSTALL])`.
On `pc` and `sim` it also builds `shvi_sim`. It adds a `<name>_sim` test (300 frames, opens and walks the menu).

## Writing a plugin

### C

```c
#include <shvi/shvi.h>
static const shvi_api* api;

static void main_loop(void* user) {
    for (;;) {
        api->native_init(shvi_engine_hash("STRING_HASH"));  /* a function the profile bound */
        api->native_push64(shvi_p2u("name"));
        api->native_push64(0);
        uint32_t h = (uint32_t)api->native_call()[0];
        /* ... */
        api->script_wait(0);
    }
}
SHVI_PLUGIN_EXPORT int shvi_plugin_load(const shvi_api* a) {
    if (!shvi_api_compatible(a)) return SHVI_E_ABI_MISMATCH;
    api = a;
    return a->script_register(SHVI_THIS_MODULE, main_loop, NULL);  /* same on PC and PS5 */
}
```

You can call natives only from script callbacks (fibers) and `tick_register` callbacks. The host refuses
calls from `shvi_plugin_load`, from keyboard callbacks and from your own threads.

### C++ with the typed NativeDB and a menu

```cpp
#include <shvi/shvi.hpp>
#include <shvi/natives_full.hpp>
#include <shvi/ui.hpp>
#include <shvi/vi_ui.hpp>

shvi::ui::InputQueue g_input;  // a->keyboard_register(&shvi::ui::InputQueue::OnKey, &g_input) in shvi_plugin_load

void ScriptMain(void*) {
    using namespace shvi;
    using namespace shvi::nativedb::all;
    ui::Style style;
    ui::Menu menu("MY MOD");
    menu.Root().Button("Heal", [] { auto me = PLAYER_PED_ID(); SET_ENTITY_HEALTH(me, GET_ENTITY_MAX_HEALTH(me, false), {}, false, false); });
    vi::EngineBackend backend;
    for (;;) {
        for (ui::Action a; (a = g_input.Pop()) != ui::Action::None;) menu.Handle(a);  // F4 opens
        if (menu.IsOpen()) {
            vi::DisableMenuControls();                                          // game control actions
            input_block(SHVI_INPUT_BLOCK_KEYBOARD | SHVI_INPUT_BLOCK_PAD_NAV);  // ABI 1.11: keys, d-pad/A/B
        }
        ui::Submit(backend, menu.Layout(style));
        wait(0);
    }
}
```

GTA VI natives have no name hashes, so the host binds names from the per-build table.
`shvi_engine_hash("NAME")` / `shvi::sdk::EngineHash("NAME")` = `0x5649 << 48 | atStringHash(name)`.
An unbound name returns zeros. `native_exists` (ABI 1.5) tells a plugin what is available.
`samples/trainer` shows the full pattern: it gates by availability and name confidence, and holds per frame.

`input_block` (ABI 1.11) keeps input from the game for one frame: call it on every tick the menu is open.
The core answers the host's `GetAsyncKeyState` and `XInputGetState` calls with "not pressed" (every key; the
pad's d-pad, A and B; the sticks still pass). Your keyboard callbacks still get every key. A block lapses
about 500 ms after the last tick, and it is off while the game-ready gate is closed or the guard has latched.

A native that faults three plugin calls in a row is cut off for the session: its calls return zeros at once,
and `shvi.log` names it once. A call that returns resets the count. Each fault leaves the game mid-call, and
many of them make it assert.

### Notifications and images (ABI 1.11)

```cpp
shvi::notify("Trainer loaded");                  // any thread; duration <= 0: about 4.5 s
std::uint32_t logo = 0;
shvi::texture_load("trainer/logo.png", &logo);   // at load; relative to the plugin's folder
// in a script or tick callback, every frame it should show:
shvi::draw_image(logo, 0.02f, 0.05f, 0.12f, 0.0f);  // h <= 0 keeps the aspect ratio
shvi::draw_image(logo, 0.02f, 0.30f, 0.12f, 0.0f, 0xFFFFFF80u);  // rgba tint: half opaque
```

- `notify` shows a one-line message bottom-left, above the minimap: up to 5 at once, newest at the bottom,
  the oldest pushed out first, each fading over its last 0.4 s (at most a minute). They are drawn by the
  tick, so they need the game's script thread running; they also show while plugins are paused by the
  ready gate (loading screens, pause menu), not after the online guard latched. Hot reload uses them to
  say which plugin was loaded, reloaded, unloaded, or failed.
- `texture_load` takes PNG, JPEG, BMP (anything WIC decodes), up to 4096 px a side. It only checks that the
  file exists; the overlay decodes it the first time a frame draws it. A file that fails to decode is
  logged once in `shvi.log` and never drawn. Textures belong to the plugin and are freed when it unloads.
- `draw_image` draws like `UI_DRAW_RECT`, in call order with rects and text: coordinates are 0..1 of the
  screen, script and tick callbacks only. The PS5 renderers skip images.

While you develop, turn on [hot reload](RUNTIME.md#hot-reload): the engine reloads a plugin when its `.asi`
changes.

## Writing portable mods

The C ABI (`shvi/shvi.h`) is the same on every platform. Three rules keep a mod portable:

1. **Register with `SHVI_THIS_MODULE`**, never `&__ImageBase`:
   `api->script_register(SHVI_THIS_MODULE, ScriptMain, nullptr)`.
2. **No OS headers in the mod.** For files next to the mod use `shvi/platform.h`:
   `shvi_mod_data_dir(buf, n)` gives `<game>\shvi\` on PC and `/data/shvi/` on PS5. Use `<chrono>` for time.
3. **Gate on availability.** `shvi::native_exists("NAME")` (ABI 1.5) tells you whether the running build binds a
   native. The hook binds natives per game build *and* per platform. A mod that checks runs everywhere and offers
   what is there. `world_get_all`, `present_register`, `script_function_call` return `SHVI_E_UNSUPPORTED`
   where a platform lacks them.

Input is the same everywhere: keys arrive as Windows virtual-key codes (`shvi::ui::vk`). On PS5 the runtime
maps the pad: **L1 + R3 → F4** (menu), d-pad → arrows, Cross → Return, Circle → Back, Square → Numpad5,
Triangle → Numpad0. `shvi::ui::InputQueue` works unchanged.

Platform macros, if you really need one: `SHVI_PLATFORM_WIN64`, `SHVI_PLATFORM_PS5`, `SHVI_PLATFORM_SIM`,
and the string `SHVI_PLATFORM_NAME`.

## Game HUD text (ABI 1.8)

The game draws these itself, so they look like the game's own UI. They work under hosts where the overlay
does not show.

```cpp
std::uint64_t id = 0;
shvi::hud_help_show("Skip this task?~n~~INPUT_SCRIPT_PAD_DOWN~ Skip", -1, &id);  // help box, top left
shvi::hud_help_clear(id);
shvi::hud_subtitle_show("Hello from a mod", 5000);                               // subtitle line, bottom centre
shvi::hud_subtitle_clear();
```

- Text is UTF-8, at most 511 bytes. It uses the game's markup: `~n~` is a new line, `~INPUT_<NAME>~` is
  a button icon.
  Colours, icons and modifiers such as `|UrgentPulse` are in
  [reference/TEXT_MARKUP.md](reference/TEXT_MARKUP.md).
- A duration of `-1` keeps the text shown until you clear it.
- The subtitle line is the game's objective text. There is one line, and a mission can replace it.
- Call these from a script callback. They return `SHVI_E_UNSUPPORTED` on hosts and builds without support.
  The help box needs build 1794606036 for now.

How it works on the Xbox build: the core calls the game's own code paths and swaps the text in at the
last step.
- **Subtitle:** `UILOG_SET_CACHED_OBJECTIVE` with no text, then `_UILOG_PRINT_CACHED_OBJECTIVE`. A one-shot
  detour on the routine that copies the objective string gives it the mod's text.
- **Help box:** the shared script library `08d17348` builds a type 4 HUD message and posts it with
  `_PLAY_HUD_MESSAGE_04`. A one-shot detour on the native message constructor replaces the text it copied.
  `_CLEAR_MESSAGE_REQUEST(4, id)` removes it.
- Both detours act only on the calling thread, once per call. See `src/games/gta6/vi_hud.h`.

## The simulator

```
shvi_sim <plugin-file|dir> [--frames N] [--frame-ms N] [--key F:KEY]... [--bind NAMES] [--bind-all]
                           [--draw] [--trace] [--block-at F] [--expect TEXT]...
```

It hosts the portable engine with a simulated clock. Natives return zeros. It answers pure natives
exactly (`STRING_HASH`). `--draw` prints the last frame's `UI_DRAW_TEXT` calls, that is, your menu as text.
`--block-at` latches the online guard and checks that the mod stops. The exit status is non-zero if a plugin
fails to load, a script crashes, or an `--expect` text never appears in the log.

## PS5

The PS5 runtime, ELF loader payload, toolchain file and deployment guide live in
[scripthook-vi-ps5](https://github.com/modpapi/scripthook-vi-ps5). A mod that follows the portability rules
above builds there unchanged.

## Owner tick (ABI 1.10)

Some natives act for the script that calls them: creating a camera, `PAUSE_CLOCK`, `DELETE_PED` / `DELETE_VEHICLE`
(they delete only what that script owns, so take the entity with `SET_ENTITY_AS_MISSION_ENTITY` first). The tick
runs after a game script, and not every one of those may own entities. Called from one that may not, these
natives fault or do nothing.

```cpp
if (shvi::script_owner_tick() == SHVI_OK) {
    // this tick follows a script that may own entities: call them now
} else {
    // SHVI_E_NOT_READY: the core will give such a tick soon (1 to 2 s, longer while loading). Ask again next tick
}
```

Hosts without it report `SHVI_OK`. Async creation (`script_function_call` of the ped wrapper) returns
`SHVI_E_NOT_READY` in the same case: call it again on a later tick.

`world_get_all` may leave entries null when the game's script reference pool is nearly full. Skip them.

## Creating a ped (ABI 1.12)

GTA VI has no `CREATE_PED`: the async native returns a Task, which the game holds weakly, needs a script program's
own task type, and works only on an owner tick. `ped_create` does all of it: it waits for an owner tick, runs the
game's ped wrapper, pins the task, waits for it, reads the ped's reference, unpins, and makes the ped visible.

```cpp
shvi_entity_ref ped;
if (shvi::ped_create(key, x, y, z, heading, 0, &ped) == SHVI_OK) { /* ped is a visible, live entity */ }
```

- Call it from a script fiber: it waits with `script_wait` (`SHVI_E_NOT_READY` from a tick or key callback).
- `key` is the full 64-bit model key: the low 64 bits of MurmurHash3 x64_128 (seed 0) of the lowercase model name.
  A 32-bit hash makes the game refuse the request. `heading` is in radians. `timeout_ms` 0 means 10 s.
- `SHVI_E_FAILED` (-6): the game refused it, or it timed out. A task that timed out is left pinned (releasing one
  that still runs corrupts the heap); the log (`shvi.log`, one `ped_create:` line per call) says why.
- `SHVI_E_UNSUPPORTED` in the simulator, on PS5 and on game builds without the wrapper (only 1794606036 has it).
  Check `SHVI_API_HAS(api, ped_create)` before relying on it.

## ABI and versions

`shvi.h` is append-only (`SHVI_ABI_MAJOR`.`SHVI_ABI_MINOR`, 1.12 in this SDK). A mod built for ABI 1.N loads
on any engine with ABI 1.M where M ≥ N.

Every release of this repository publishes the SDK as `shvi-sdk-<version>.tar.gz`, next to the engine
(`ScriptHookVI.dll`). `shvi/version.h` (`SHVI_SDK_VERSION_STRING`, included by `shvi.h`) and the archive's
`VERSION` and `ABI` files say which release you have. The CLI (modpapi/shvi) has its own versions: each CLI
release names the SDK it targets by default, `shvi.json` pins `sdk.version`, and the CLI downloads that SDK
into `~/.shvi/sdk/<version>`. `--sdk <dir>` or `SHVI_SDK` points it at a checkout of this repository instead.
The CLI repository's CI builds a mod from every template against this SDK.
