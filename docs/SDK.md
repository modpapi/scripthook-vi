# ScriptHook VI SDK: one mod, every platform

This SDK builds a GTA VI story-mode mod from **one source tree** for:

| Target | Output | Runs in | Status |
|---|---|---|---|
| `pc` | `<mod>.asi` (Windows DLL) | ScriptHook VI core (`dinput8.dll` + `shvi/ScriptHookVI.dll`), today under the VIctory-based layer | in game ✅ |
| `ps5` | `<mod>.elf` (mod + PS5 runtime + engine, one PIE ELF in payload format) and `shvi_loader.elf` | the console's ELF loader: dry run in its own process; injection into the game is the next milestone | builds ✅ · console 🧪 |
| `sim` | `<mod>.so` / the PC `.asi` | `shvi_sim`, the offline simulator: no game, scripted keys, menu as text | ✅ (CI) |

Story mode and offline only. Every host stops all mods when it detects an online session.

> This is a research and education project that uses reverse engineering. It shares no proprietary files. See [Purpose and rules](../README.md#purpose-and-rules).

## Quick start (the `shvi` CLI)

```sh
# install (single binary + SDK into ~/.shvi)
curl -fsSL https://github.com/modpapi/scripthook-vi/releases/latest/download/install.sh | bash       # Linux / macOS / WSL
irm https://github.com/modpapi/scripthook-vi/releases/latest/download/install.ps1 | iex              # Windows PowerShell
# or from a checkout:  cd tools/shvi-cli && bun link     (then `shvi` runs the sources)

shvi doctor                 # what this machine can build, and how to fix the rest
shvi new                    # guided: name, platforms (PC, PS5), language (C++ / C), template, CI workflow
cd my-mod
shvi build                  # every target in shvi.json   (--target pc|ps5|sim)
shvi test                   # build + run the mod in the simulator (ctest)
shvi sim                    # run it in the simulator and print the menu
shvi package                # dist/<id>-<version>-pc.zip / -ps5.zip
shvi deploy ps5 --host 192.168.1.50            # FTP the image, send shvi_loader.elf (asks first)
shvi deploy ps5 --host 192.168.1.50 --dry-run  # send the mod image itself: runs outside the game
shvi deploy pc --game "D:\Games\GTA VI"
```

`shvi new` without flags asks everything. For scripts: `shvi new --yes --name "My Mod" --targets pc,ps5 --lang cpp --template trainer`.

### Templates

| Template | Language | What you get |
|---|---|---|
| `blank` | C or C++ | one script loop that logs every 5 s |
| `menu` | C++ | a menu (F4 / L1+R3) with Player, World and Settings pages |
| `trainer` | C++ | a mod-menu trainer: heal, god mode, never wanted, teleport, vehicle repair, lock time; a feature appears only when the running build binds its natives |

### A generated project

```
my-mod/
  shvi.json                    name, id, version, language, template, targets, SDK version
  CMakeLists.txt               include(ShviMod.cmake) + shvi_add_mod(my_mod SOURCES src/main.cpp)
  src/main.cpp                 your mod (src/features.hpp for the trainer)
  .github/workflows/build.yml  simulate + pc (windows) + ps5 (ubuntu) jobs; zips attached to v* releases
  README.md  .gitignore
```

## What each platform needs

| Target | Host | Tools |
|---|---|---|
| `pc` | Windows | Visual Studio 2022+ with C++ (MSVC x64), CMake ≥ 3.24 (VS ships one) |
| `ps5` | Linux, or WSL from Windows | [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk) v0.50 (`shvi doctor --install-ps5-sdk`), clang-18, lld-18, CMake |
| `sim` | Linux / macOS (on Windows the PC build is simulated) | any C++20 compiler, CMake |

Only open-source homebrew tooling is used for PS5: no Sony SDK material.

## Without the CLI

```cmake
cmake_minimum_required(VERSION 3.24)
project(my_mod LANGUAGES C CXX)
include($ENV{SHVI_SDK}/sdk/cmake/ShviMod.cmake)
enable_testing()
shvi_add_mod(my_mod SOURCES src/main.cpp)   # .asi / .elf / .so depending on the platform
shvi_add_ps5_loader()                       # PS5 only: also build ScriptHookVI.elf and shvi_loader.elf
```

```sh
cmake -S . -B build/pc -A x64 && cmake --build build/pc --config Release                                  # pc
cmake -S . -B build/ps5 -DCMAKE_TOOLCHAIN_FILE=$SHVI_SDK/sdk/cmake/toolchains/ps5.cmake && cmake --build build/ps5   # ps5
cmake -S . -B build/sim && cmake --build build/sim && ctest --test-dir build/sim                          # sim
```

`shvi_add_mod(<name> SOURCES ... [INCLUDES ...] [DEFINES ...] [LIBS ...] [SIM_ARGS ...] [NO_INSTALL])`.
On `pc` and `sim` it also builds `shvi_sim`. It adds a `<name>_sim` test (300 frames, opens and walks the menu).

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

## PS5 specifics

- A PS5 mod image links **one** mod with the runtime (`platforms/ps5/runtime`) and the portable engine
  (`src/engine`) into a payload-format PIE ELF. The game process cannot `dlopen` our code, so we map it in
  ourselves. There are no shared plugins on PS5: one mod is one image.
- **Dry run.** Send `<mod>.elf` on its own to the ELF loader. It runs the mod for 10 s at 60 fps in its own
  process (natives return zeros). It reports by notification and in `/data/shvi/shvi.log`. This checks
  that the image loads, schedules, and takes pad input on the console before any game runs.
- **`shvi_loader.elf`** finds the game process, proves it can run code inside it (milestone 1: the game writes
  `/data/shvi/hello.log`), and lists the images in `/data/shvi/mods/`. The next milestone maps an image into
  the game and hooks the script tick (see `platforms/ps5/README.md`).
- Natives: no PS5 native table exists yet. So `native_exists` is 0 for everything on PS5, and gated
  features stay hidden. The table comes from the PS5 NativeDB census, like the PC one.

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

`shvi.h` is append-only (`SHVI_ABI_MAJOR`.`SHVI_ABI_MINOR`, 1.12 in this SDK). Every release ships an
SDK, `shvi-sdk-<version>.tar.gz` / `.zip`, tested before it is published: a mod from every template is built
against the archive itself. `shvi/version.h` (`SHVI_SDK_VERSION_STRING`, included by `shvi.h`) and the
archive's `VERSION` and `ABI` files say which release you have. We release the CLI and the SDK together:
shvi x.y.z creates mods against SDK x.y.z. `shvi.json` pins `sdk.version`. On first use, `shvi` downloads that SDK release into `~/.shvi/sdk/<version>`.
`--sdk <dir>` or `SHVI_SDK` points at a checkout instead.
