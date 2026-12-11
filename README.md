<h1 align="center">ScriptHook VI</h1>

<p align="center">
  <b>A script hook, native SDK and mod-menu toolkit for GTA VI story mode.</b><br>
  C ABI for plugins · typed NativeDB · fiber scripts · D3D12 overlay · fail-closed online guard
</p>

<p align="center">
  <sub>A research and education project that uses reverse engineering. It shares no proprietary files.
  See <a href="#purpose-and-rules">Purpose and rules</a>.</sub>
</p>

<p align="center">
  <a href="https://github.com/modpapi/scripthook-vi/releases/latest"><img alt="release" src="https://img.shields.io/github/v/release/modpapi/scripthook-vi"></a>
  <img alt="status" src="https://img.shields.io/badge/status-pre--alpha-orange">
  <img alt="abi" src="https://img.shields.io/badge/ABI-1.12-blue">
  <img alt="target" src="https://img.shields.io/badge/target-GTA%20VI%201.0.2.1%20(Xbox%20Series%20exe)-lightgrey">
  <a href="LICENSE"><img alt="license" src="https://img.shields.io/badge/license-GPL--3.0--or--later-blue"></a>
  <img alt="scope" src="https://img.shields.io/badge/scope-story%20mode%20%2F%20offline%20only-green">
</p>

<p align="center">
  <img src="assets/trainer-menu.jpg" alt="The sample trainer's menu drawn by the ScriptHook VI overlay in GTA VI" width="820"><br>
  <sub>The sample trainer in the first story scene: Xbox exe 1.0.2.1 running on Windows under a VIctory-based layer</sub>
</p>

> [!IMPORTANT]
> **There is no GTA VI PC build yet.** Everything here runs today against the **Xbox Series executable
> (`game_scarlett_master.exe`, version 1.0.2.1)**. Windows runs that executable through a
> work-in-progress **Xbox-to-PC compatibility layer based on [VIctory](#how-it-runs-today-the-victory-host)**
> (the fork in use is cool_fox). A small host patch loads the hook into that process.
>
> All signatures, offsets and native tables are **per game build**. You must re-derive them for every
> version, and for the PC release. The project's goal is a **generic hook**: one core, plus a small
> per-build profile that the tools in this repository produce. The hook is not tied to a single build.

## Contents

- [Current status](#current-status)
- [Install](#install)
- [Purpose and rules](#purpose-and-rules)
- [What it is](#what-it-is)
- [One engine, every platform: PC, PS5, simulator](#one-engine-every-platform-pc-ps5-simulator)
- [Screenshots](#screenshots)
- [How it runs today: the VIctory host](#how-it-runs-today-the-victory-host)
- [Current progress](#current-progress)
- [Roadmap](#roadmap)
- [Architecture](#architecture)
- [Build](#build)
- [Run it](#run-it)
- [Writing a plugin](#writing-a-plugin)
- [NativeDB](#nativedb)
- [Native console](#native-console)
- [Native call tracer](#native-call-tracer)
- [What is (and is not) in this repository](#what-is-and-is-not-in-this-repository)
- [Scope and rules](#scope-and-rules)
- [Docs](#docs)
- [Contribute](#contribute)
- [License](#license)

## Current status

Date of this status: 2026-12-02. The project is pre-alpha.

| Platform | State |
|---|---|
| **Xbox Series exe 1.0.2.1 on Windows** (VIctory-based layer) | The hook, the overlay and the sample trainer operate in story mode |
| **PS5**, game version 01.002.001, jailbroken console | `ScriptHookVI.elf` starts the runtime in the game. The pad hook, the script tick and the menu operate. 177 of 182 trainer features were available in the hardware test. The online guard is not connected on PS5: stay offline |
| **Simulator** | Builds and tests run in CI |
| **PC** | There is no GTA VI PC build yet |

For details, see [Current progress](#current-progress) and the [PS5 platform](platforms/ps5/README.md).

## Install

> [!WARNING]
> Story mode only. Stay offline. You need your own legal copy of the game. This is pre-alpha software:
> keep a backup of your saves.

### 1. Pick the package

Download one zip from the [latest release](https://github.com/modpapi/scripthook-vi/releases/latest).

| You run GTA VI… | Download | Section |
|---|---|---|
| Xbox exe 1.0.2.1 under **larp (LarpCity)** | `scripthook-vi-<version>-runner.zip` | [larp](#a-larp-larpcity) |
| Xbox exe 1.0.2.1 under VIctory, a VIctory fork (cool_fox, p1nkman-VI…) or darner, **without patching the layer** | `scripthook-vi-<version>-mods-folder.zip` | [Mods folder](#b-mods-folder-victory-and-darner) |
| Xbox exe 1.0.2.1 under a VIctory build with `hosts/victory/load_host_dlls.patch` | `scripthook-vi-<version>-game-folder.zip` | [Patched VIctory](#c-patched-victory-victory_load_dlls) |
| PS5, game 01.002.001, jailbroken console with an ELF loader | `scripthook-vi-<version>-ps5.zip` | [PS5](#d-ps5) |

Every zip has an `INSTALL.txt` with these steps, the licence, and `extras/native_table_full.json`
([all trainer features](#all-trainer-features-optional)). Check a download against `SHA256SUMS.txt`
(`Get-FileHash <zip>` in PowerShell).

Check your game build first. On the Xbox exe, right-click `game_scarlett_master.exe` → Properties → Details:
the file version must be **1.0.2.1**. ScriptHook VI stays inert on other builds and says so in its log.

### A. larp (LarpCity)

larp loads `xinput1_4.dll` from beside `larp.exe`, so ScriptHook VI goes there. Nothing needs patching.

1. Copy **the contents of the zip's `runner\` folder** into `Larp\bin\`, beside `larp.exe`. You should end
   up with:

   ```
   Larp\bin\larp.exe
   Larp\bin\xinput1_4.dll                  starts ScriptHook VI, then forwards to Windows' own xinput1_4.dll
   Larp\bin\shvi\ScriptHookVI.dll
   Larp\bin\shvi\shvi_crash.exe
   Larp\bin\shvi\natives\1794606036.json
   Larp\bin\shvi\plugins\trainer.asi       plugins: the core loads every .asi here
   Larp\bin\shvi\plugins\menu_demo.asi
   Larp\bin\shvi\plugins\hello_engine.asi
   ```

2. Start the game with `series-x.cmd` or `series-s.cmd` as usual.
3. Press **F4** in the game window for the trainer. Arrows or numpad move, Enter selects, Backspace goes back.

The log is `Larp\bin\shvi\shvi.log`; its first line ends in `(runner start)`. larp's UPDATE zip keeps these
files; in a new FULL folder, copy them again. Other runner exes that map the game themselves and import
`xinput1_4.dll` take the same files beside the exe.

### B. Mods folder (VIctory and darner)

The layer loads every DLL in its mods folder, so nothing needs patching.

1. Open the layer's mods folder. Create it if it is missing.

   | Layer | Mods folder |
   |---|---|
   | VIctory and its forks | `%LOCALAPPDATA%\victory\mods` |
   | darner | `%DARNER_HOME%\mods`, else `%LOCALAPPDATA%\darner\mods` |

2. Copy **the contents of the zip's `mods\` folder** into it. You should end up with:

   ```
   <mods>\ScriptHookVI.dll                 the only DLL the layer loads
   <mods>\shvi\shvi_crash.exe              writes crash reports
   <mods>\shvi\natives\1794606036.json     the native table
   <mods>\shvi\plugins\trainer.asi         plugins: the core loads every .asi here
   <mods>\shvi\plugins\menu_demo.asi
   <mods>\shvi\plugins\hello_engine.asi
   ```

   Do not put `ScriptHookVI.dll` inside the `shvi` folder: there it waits for a proxy loader and never starts.

3. Start the game under the layer as you normally do.
4. Press **F4** in the game window for the trainer.

### C. Patched VIctory (`VICTORY_LOAD_DLLS`)

1. Copy the zip's `game\shvi\` folder next to `game_scarlett_master.exe`. (`game\dinput8.dll` is for the PC
   build; the layer does not need it.)
2. Start the layer with the hook:

   ```powershell
   $env:VICTORY_LOAD_DLLS = "<game>\shvi\ScriptHookVI.dll"
   .\victory.exe run "<game>\game_scarlett_master.exe" --console series-s --execute
   ```

3. Press **F4** for the trainer.

### D. PS5

Ask yourself before every console action: this runs code inside the game process.

1. FTP one mod image, for example `mods/trainer.elf`, to `/data/shvi/mods/` on the console. Keep only one
   `.elf` in that folder.
2. Start GTA VI in story mode. Stay offline and off PSN.
3. Send `ScriptHookVI.elf` to the ELF loader: `nc -q0 <ps5-ip> 9021 < ScriptHookVI.elf`. Send it once per game start.
4. Press **L1+R3** for the menu. D-pad moves, Cross selects, Circle goes back.

The online guard is not connected on PS5 yet. More in the [PS5 platform README](platforms/ps5/README.md).

### Check that it works

ScriptHook VI writes `shvi.log` in its `shvi` folder (`Larp\bin\shvi\shvi.log`, `<mods>\shvi\shvi.log` or
`<game>\shvi\shvi.log`). A good start logs the start kind (`(runner start)`, `(mods-folder start)` or
`(hosted start)`), the
scan report, the DXGI hooks and one line per plugin. If the menu does not open:

| Log says | Fix |
|---|---|
| no `shvi.log` at all | The core was not loaded: check where you copied the files (step A.1 or B.2), or `VICTORY_LOAD_DLLS` |
| `required signatures missing … staying inert` | Your game build is not 1.0.2.1 |
| `title not found … staying inert` | The layer did not map the game where the core looks for it: open an issue with the log |
| `online guard LATCHED: …` | The game left story mode or an anti-cheat client loaded. Restart the game in story mode, offline |
| `plugin …: LoadLibrary failed` / `faulted` | That plugin is broken or built for another ABI: remove it from `shvi\plugins` |
| trainer entries show as unavailable | Their natives are not in the default table: see [all trainer features](#all-trainer-features-optional) |

Crash reports go to `shvi\crashes\`. Open an issue with the log and the report.

### All trainer features (optional)

The installed native table holds only names checked against the game's behaviour, so some trainer features
show as unavailable. To bind every feature, copy `extras\native_table_full.json` from the zip over
`shvi\natives\1794606036.json`. Most of its names are not checked yet (see [NativeDB](#nativedb)).

### Options

Create an empty file with this name in the `shvi` folder:

| File | Effect |
|---|---|
| `console.on` | [Native console](#native-console) (key left of 1) and [call tracer](#native-call-tracer) |
| `hot_reload.on` | [Hot reload](#hot-reload): plugins reload when their `.asi` changes |
| `overlay.off` | No overlay |
| `crash_report.off` | No crash reports |
| `overlay_test.on` | Draws a magenta rectangle every frame, to check the overlay |

### Add more plugins

Put the plugin's `.asi` in `shvi\plugins\` and restart (or turn on hot reload).

### Uninstall

Delete `ScriptHookVI.dll` (or `dinput8.dll` / `xinput1_4.dll`) and the `shvi` folder.

### For mod authors: the SDK and CLI

```powershell
irm https://github.com/modpapi/scripthook-vi/releases/latest/download/install.ps1 | iex   # Windows
```

```sh
curl -fsSL https://github.com/modpapi/scripthook-vi/releases/latest/download/install.sh | bash   # Linux, macOS
```

That installs the `shvi` CLI into `~/.shvi/bin` and the matching SDK. Then `shvi doctor`, `shvi new`,
`shvi build`. See [Writing a plugin](#writing-a-plugin) and [docs/SDK.md](docs/SDK.md). To build
ScriptHook VI itself, see [Build](#build).

## Purpose and rules

ScriptHook VI is a research and education project. It studies GTA VI with reverse engineering. It is
a modding engine. Its design comes from an earlier modding engine that older titles used.

The project keeps these rules:

- **Research and education only.** The project is non-commercial. It shows how the game loads and
  runs script mods.
- **No proprietary files.** The repository holds no game files and no game-derived content. The
  project never shares or distributes such files. To run or rebuild anything, you use your own legal
  copy of the game.
- **Story mode and offline only.** The hook runs only in single-player story mode. The online guard
  turns the hook off for the session when it finds an online session or an anti-cheat client. The
  project adds no evasion code.
- **PS5 support follows the community rules.** The PS5 platform uses only open-source homebrew tools.
  It uses no Sony SDK material. It shares or distributes no proprietary files. Keep the console off
  PSN.
- **No affiliation.** Rockstar Games and Take-Two Interactive do not endorse this project. GTA VI is
  their trademark. The screenshots show the game only for identification and documentation.

## What it is

ScriptHook VI does for GTA VI what ScriptHookV did for GTA V. It loads plugins (`.asi`) into the game.
The plugins run script code every frame, call the game's natives, read the world and draw a menu.

GTA VI is not GTA V with new content. Its script VM is a C#-like IL runtime with linked modules. The
natives have no stable name hashes, because the VM calls handlers by a build-specific code offset. The
entity handles are 16-byte GUIDs. So the hook comes from the VI binary. It is not a port of GTA V:

| Piece | What it does |
|---|---|
| **Loader** | A proxy DLL (`dinput8.dll` / `version.dll`, or any DLL the exe imports via `shvi_pick_proxy`), or a *hosted start* when a compatibility layer loads the core directly |
| **Scanner + profiles** | Multi-candidate signatures with validators locate ~18 engine targets per build (script VM, script manager update, string hash, TLS thread slot, opcode permutation, native base, ...). If one is missing the hook stays inert and logs which |
| **Tick** | A detour on the script manager update runs plugin scripts once per frame, on a script thread, behind a game-ready gate |
| **Invoker** | Calls native handlers with the VI 24-byte native context, vector fix-up, SEH guards and a denylist |
| **Native table** | Per-build `shvi/natives/<PE timestamp>.json`; the loader refuses other builds and checks each handler id before binding a name |
| **Fiber scheduler** | `script_wait`, crash isolation per script, removal |
| **Online guard** | Reads the game mode; plugins run only in story mode, and the guard latches off for the session on an online session or a loaded anti-cheat client |
| **Overlay** | Generic DXGI/D3D12 hooks + Dear ImGui DX12 backend; plugins draw through a double-buffered draw list |
| **SDK** | Stable C ABI (`shvi.h`), C++ sugar (`shvi.hpp`), menu toolkit (`ui.hpp`), typed natives (`natives_full.hpp`) |

## One engine, every platform: PC, PS5, simulator

One mod source builds for every platform. The SDK picks the binary format. The `shvi` CLI does the rest:

```sh
shvi new                      # guided: name, platforms (PC / PS5), language (C++ / C), template, CI workflow
shvi build                    # pc -> <mod>.asi   ps5 -> <mod>.elf + shvi_loader.elf   (PS5 via WSL on Windows)
shvi test                     # run the mod offline in the simulator: no game, scripted keys, menu as text
shvi package                  # dist/<mod>-<version>-pc.zip / -ps5.zip
shvi deploy ps5 --host <ip>   # FTP the image, send the loader to the console's ELF loader (asks first)
```

| Platform | Mod binary | Host | State |
|---|---|---|---|
| **PC** (`win64`) | `<mod>.asi` | `src/core` (this README) | in game ✅ |
| **PS5** (`ps5`) | `<mod>.elf`: the mod + PS5 runtime + portable engine, one payload ELF; plus `shvi_loader.elf` | [`platforms/ps5`](platforms/ps5/README.md) | builds ✅, host-tested ✅, in-game runtime and menu on console ✅, online guard 📐 |
| **Simulator** (`sim`) | `<mod>.so`, or the PC `.asi` | `tools/sim` on `src/engine` | ✅ CI |

- **Templates**: `blank` (C or C++), `menu`, `trainer` (a mod-menu trainer whose features appear only when the
  running build binds their natives). Each one is generated, built and run in CI on Windows, Linux and PS5.
- **SDK**: `sdk/include` (the C ABI and C++ layers, ABI 1.12) plus `sdk/cmake/ShviMod.cmake`
  (`shvi_add_mod()`) and `sdk/cmake/toolchains/ps5.cmake` (ps5-payload-sdk). Mods register with `SHVI_THIS_MODULE`;
  `shvi/platform.h` gives the data folder on each platform; the PS5 pad arrives as the same key codes (L1+R3 = F4).
- **Portable engine** (`src/engine`): the `shvi_api` table, a fiber/ucontext script scheduler, the plugin loader.
  The simulator and the PS5 runtime use it; the Windows core keeps its in-game verified implementation of the same ABI.
- **Install the CLI**: `curl -fsSL https://github.com/modpapi/scripthook-vi/releases/latest/download/install.sh | bash`
  (or `install.ps1` with `irm … | iex` on Windows), or from a checkout `cd tools/shvi-cli && bun link`.
- **GitHub automation**: `.github/workflows/ci.yml` builds and tests win64, sim and ps5 (with ps5-payload-sdk) and
  runs the CLI end to end. `release.yml` publishes the SDK, the CLI binaries and the install scripts on `v*` tags.
  Generated mods get their own `build.yml` (simulate, pc, ps5, release).

The mod developer guide is [docs/SDK.md](docs/SDK.md).

## Screenshots

<table>
  <tr>
    <td width="33%"><img src="assets/trainer-player.jpg" alt="Trainer player page"></td>
    <td width="33%"><img src="assets/trainer-vehicle.jpg" alt="Trainer vehicle page"></td>
    <td width="33%"><img src="assets/trainer-time.jpg" alt="Trainer time page"></td>
  </tr>
  <tr>
    <td align="center"><b>Player</b>: 46 features in sections; <code>LOCKED</code> ones wait for a stronger native name</td>
    <td align="center"><b>Vehicle</b>: 34 features, grouped by condition, driving, handling…</td>
    <td align="center"><b>Time</b>: clock, presets, game speed</td>
  </tr>
</table>

Captured on 2026-11-26 (Xbox exe 1.0.2.1 under the VIctory-based layer, RTX 3090, 1920×1080, about 20 fps).
The menu, the overlay and the coordinate line at the top left come from ScriptHook VI and the sample
trainer. The root page counts the features bound for this build in each category. In that run 171 of
181 were available, 51 of them experimental. F4 opened the menu, and the keyboard drove it.

## How it runs today: the VIctory host

[VIctory](https://github.com/Marvisak/VIctory) is an open-source (GPL-3.0) layer. It runs the Xbox Series
build of GTA VI on Windows. It maps the title, provides the Xbox system libraries and translates the GPU
work to D3D12. The fork used for the current runs is **cool_fox** by codec-d (snapshot `f4b48ad`, 2026-11-26; itself based on community VIctory forks). Earlier runs used p1nkman-VI `9aaa9ec`.

```
 victory.exe ─ maps game_scarlett_master.exe
     │
     ├─ VICTORY_LOAD_DLLS=…\shvi\ScriptHookVI.dll      (hosts/victory/load_host_dlls.patch)
     │       └─ shvi_core!victory_on_title_mapped(image base, size, exe path)   ← "hosted start"
     │             scan the mapped image → install tick detour, DXGI hooks, guard
     │
     └─ title code runs → script manager ticks → plugins (trainer.asi, …) run on script threads
```

- The layer has **no plugin loading upstream**. `hosts/victory/load_host_dlls.patch` (about 60 lines,
  GPL-3.0 like the code it patches) adds `VICTORY_LOAD_DLLS`. The layer loads each listed DLL and calls its
  `victory_on_title_mapped` export once the title is mapped, before any title code runs.
- The hook needs nothing else from the layer. It copes with the layer's rewrites. For example, `gs:[58h]`
  TLS reads become a thunk call, and the hook calls the same thunk.
- The layer itself changes fast, and each fork or commit behaves differently in frame rate, in which data
  folder works and in which scenes play. The run recipe in [Run it](#run-it) is the one that works on the
  commit above.

**Why per-version adaptation is needed.** Three things are tied to one build of one platform:

1. the **signature profile** (`src/games/gta6/gta6_profile.cpp`): patterns, validators, operand keys,
   opcode multiplier and offsets for the Xbox 1.0.2.1 exe;
2. the **native table** (`nativedb/db/1794606036/`): handler ids and RVAs differ in every build;
3. the **host glue**: the hosted start for the layer today, the proxy DLL for the PC build later.

The generic part (scanner, invoker, fibers, guard, overlay, ABI, SDK, menu toolkit) is already
build-independent. The roadmap below makes the per-build part *generated* instead of hand-written. You run
`shvi_scan` and the NativeDB census on a new exe, and you get a profile and a table.

## Current progress

Legend: ✅ done and verified in game · 🧪 done, unit-tested, not yet confirmed in game · 🚧 in progress · 📐 designed · ⏳ waiting on the PC release

### Core and SDK

| Part | State | Notes |
|---|---|---|
| Hosted start under the VIctory-based layer | ✅ | Every run since 2026-11-24 |
| Signature scan of the live image (18 targets) | ✅ | Same profile resolves offline with `shvi_scan` (ctest `scan_gta6_xbox`) |
| Per-frame tick, game-ready gate, worker-thread pinning | ✅ | Scripts run on worker threads; the gate follows them |
| Online guard (story mode = `joaat("Story000")`, read live) | ✅ | Reports offline in story mode; latch unit-tested |
| Native table binding with handler-id check | ✅ | 41/41 default names; all 181 trainer features bound with the full table |
| Natives called and read back | ✅ | Clock, health, wanted cap, coordinates, visibility, alpha, collision, accuracy, weather, vehicles |
| Fiber scheduler, `script_wait`, crash isolation | ✅ | |
| Keyboard (`keyboard_register`, window subclass) | ✅ | F4 / arrows / Enter / Backspace drive the trainer |
| D3D12 overlay + `present_register` + `UI_DRAW_RECT/TEXT` | ✅ | WARP ctests + in game (screenshots above) |
| Entity API (`world_get_all`, `entity_ptr`), `static_ptr` | ✅ / 🧪 | Pool walk seen in game (peds, vehicles, objects); statics only unit-tested |
| `script_function_call` (ABI 1.6): call a function of a linked script | ✅ | Runs on the borrowed script thread |
| Async natives (`Task<T>`): spawning peds, objects and vehicles | ✅ | ABI 1.7 `script_object_pin` holds the task with a strong GC handle; models are 64-bit keys ([TRAINER.md](docs/TRAINER.md) §5). The game has no script wrapper for vehicles, so the core builds one from the ped wrapper. Single-item give still needs its script wrapper |
| Game HUD text (ABI 1.8): help box and mission subtitle line with the mod's own text | ✅ | `hud_help_show` / `hud_subtitle_show`; button icons (`~INPUT_...~`) render. Help box gated on build 1794606036 |
| Proxy loader for the PC build | 🧪 | Forwarding verified by test; no PC exe to load into yet |
| GTA VI PC profile | ⏳ | Placeholder, starts from the Xbox signature set |

### NativeDB and samples

| Part | State | Notes |
|---|---|---|
| Native census of the exe | ✅ | 6,829 handlers, matched against an independent IDA census with nothing unexplained |
| Typed NativeDB (`natives.json`, alloc8or layout) | ✅ | All 6,829 typed; 2,053 named with a confidence level; names checked by code-layout order |
| Generated C++ wrappers `natives_full.hpp` | ✅ | 6,823 wrappers, `shvi::nativedb::<NS>::<NAME>` |
| Sample trainer (`samples/trainer`) | ✅ / 🚧 | 181 features in 9 categories, sectioned menu with status badges; 176 usable, 44 still experimental; confirmed features are marked in the code with what the read-back showed |
| Sample menu (`samples/menu_demo`), C sample (`samples/hello_engine`) | ✅ | `hello_engine` calls the game's string hash in game and matches the SDK |
| Script contexts, script arrays, native tasks (ABI 1.9), sample `samples/script_tasks` | ✅ | Build 1794606036. `script_tasks` reads the worn kits, loads a model and fetches an outfit in game (3 of 3 checks) |
| Script inventory (logs every linked program) | ✅ | |
| Script function hooks (in-VM detours) | 📐 | `docs/SCRIPT_MODDING.md` |
| .NET / Lua hosts | 📐 | `tick_register` (ABI 1.1) is the entry point |

## Roadmap

### Phase A: Xbox build under the layer (now)

- [x] Hook, tick, guard, overlay, native table and trainer working in the first gameplay scene
- [x] NativeDB census, typing, naming, generated SDK headers
- [x] Async natives (`Task<T>`): spawn peds and objects through the game's own script wrappers, task pinned (ABI 1.7)
- [x] Game HUD text: the help box and the mission subtitle line with a mod's own text (ABI 1.8)
- [x] Owner tick (ABI 1.10): natives that act for the calling script (delete, pause clock, cameras); the native lock is released after a native faults
- [ ] Help box: find its script function by signature instead of a fixed offset
- [x] Vehicle spawning: a wrapper the core builds from the ped wrapper, no opt-in needed
- [ ] Single-item give: locate its script wrapper
- [ ] Confirm the remaining trainer features by read-back (wanted level, abilities, vitals, weather overrides)
- [ ] Name more natives (behaviour checks; the 2,813 ranked candidates)

### Phase B: make the per-build part generic

- [ ] `shvi_scan --emit-profile`: resolve targets on any build and write a data profile instead of C++ code
- [ ] One-command NativeDB census + table for a new exe (`shvi_nativedb`), carrying names over by handler
      layout and call-site shape
- [ ] Host-agnostic start: the same core under the proxy loader, the VIctory hosted start, and other
      layers, with no `#ifdef` per host
- [ ] Profile/table versioning in `shvi/natives/<PE timestamp>.json`; refuse unknown builds by default

### Phase C: PC release day

- [ ] Triage the PC exe: graphics API, proxy DLL (`shvi_pick_proxy`), build id, anti-cheat presence
- [ ] Port the Xbox signature set to a `Gta6Pc` profile until `shvi_scan` passes
- [ ] First boot in story mode, offline; check tick, guard, mode values and layouts in the log
- [ ] Verify the online latch on the PC build's online entry points

### Phase D: parity and beyond

- [ ] Plugin unload / reload hotkeys with fiber teardown
- [ ] Script function hooks (`script_hook`) and story statics by module + field
- [ ] CoreCLR host (ScriptHookVDotNet style), then Lua
- [ ] Release packaging and a user-facing install guide

## Architecture

```
 plugins (.asi)            samples/trainer, samples/menu_demo, samples/hello_engine, samples/script_tasks
     │  C ABI  shvi.h (ABI 1.12)
 ┌───┴──────────────────────────────────────────────────────────────────────────────┐
 │ src/core (generic)                                                               │
 │  loader/hosted start · scanner + PE mapper · invoker · fibers · online guard     │
 │  native table loader · denylist · keyboard · D3D12 overlay · log                 │
 └───┬──────────────────────────────────────────────────────────────────────────────┘
     │  game profile interface
 ┌───┴──────────────────────────────────────────────┐   ┌──────────────────────────┐
 │ src/games/gta6 (per build)                       │   │ nativedb/db/<PE stamp>/  │
 │  Xbox 1.0.2.1 signatures, script runtime model,  │   │  natives.json, table     │
 │  mode values, thread context      PC: ⏳         │   │  → sdk natives_full.hpp  │
 └──────────────────────────────────────────────────┘   └──────────────────────────┘
```

Details: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Build

You need Visual Studio 2022 or 2026 (MSVC, MASM) and CMake ≥ 3.24. CMake fetches MinHook v1.3.4 and Dear
ImGui v1.93.0 at configure time. It pins each one by commit.

```bat
cmake -S . -B build -G "Visual Studio 18 2026" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
cmake --install build --config Release --prefix dist
```

Other platforms (the same tree): `cmake -S . -B build/sim` on Linux/macOS (engine, simulator, samples as `.so`,
tests), and `cmake -S . -B build/ps5 -DCMAKE_TOOLCHAIN_FILE=sdk/cmake/toolchains/ps5.cmake` with ps5-payload-sdk
(`shvi_loader.elf` and the samples as PS5 mod images).

The unit tests need no game. With your own copy of the exe, `-DSHVI_GTA6_XBOX_EXE=<path>` adds the offline
signature checks and the crossmap checks as ctests.

### Check signatures offline

```bat
dist\tools\shvi_scan.exe <path>\game_scarlett_master.exe          :: resolve the matching profile's targets
dist\tools\shvi_scan.exe <exe> --all                                :: every profile's targets
dist\tools\shvi_scan.exe <exe> --hash 144FC21D0 "Models\Adder"     :: call a pure u32(const char*, seed) by IDA VA
dist\tools\shvi_scan.exe <exe> --crossmap <table.json> --hookable  :: handler ids match; the tracer can detour each
```

The tool maps the exe like the loader does, with sections at their RVAs and relocations applied. It never
starts the exe. It calls only pure functions, such as the string hash.

## Run it

### Under the VIctory-based layer (today)

You need your own legal copy of the Xbox build. You also need a build of the layer with
`hosts/victory/load_host_dlls.patch` applied.

1. Download `scripthook-vi-<version>-game-folder.zip` ([Install](#install)), or build and install ScriptHook VI (above).
2. Copy `dist\game\shvi\` next to `game_scarlett_master.exe`:
   `<game>\shvi\ScriptHookVI.dll`, `<game>\shvi\plugins\*.asi`, `<game>\shvi\natives\1794606036.json`.
   For the trainer's full feature set use `nativedb\db\1794606036\native_table_full.json` as that json.
3. Optional: an empty `<game>\shvi\overlay_test.on` draws a magenta rect every frame (proves the overlay).
   An empty `<game>\shvi\hot_reload.on` turns on [hot reload](#hot-reload) for plugin development.
   An empty `<game>\shvi\console.on` turns on the [native console](#native-console) and the
   [call tracer](#native-call-tracer).
4. Start the layer with the hook:

   ```powershell
   $env:VICTORY_LOAD_DLLS = "<game>\shvi\ScriptHookVI.dll"
   .\target\diag\victory.exe run "<game>\game_scarlett_master.exe" --console series-s --execute
   ```

5. Press **F4** in the game window to open the trainer. Arrows / numpad move, Enter selects, Backspace goes
   back.

`<game>\shvi\shvi.log` shows `(hosted start)`, the scan report, the DXGI hooks, the guard's mode changes,
the script inventory and the plugin results. The layer's own README warnings apply: it runs your copy of
the game and can hang the GPU.

### Under an unpatched VIctory, VIctory fork or darner

No host patch needed. These layers load every DLL in their mods folder: `%LOCALAPPDATA%\victory\mods` for
VIctory and its forks, `%DARNER_HOME%\mods` (else `%LOCALAPPDATA%\darner\mods`) for darner. For larp, see
[larp](#a-larp-larpcity): it has no mods folder.

1. Download `scripthook-vi-<version>-mods-folder.zip` ([Install](#install)), or build and install
   ScriptHook VI (above): `dist\mods\` holds this layout.
2. Copy `dist\mods\*` into the layer's mods folder (make it if it isn't there):

   ```
   <mods>\ScriptHookVI.dll                      the only file the layer loads
   <mods>\shvi\shvi.log
   <mods>\shvi\shvi_crash.exe
   <mods>\shvi\natives\1794606036.json
   <mods>\shvi\plugins\*.asi                 loaded by the core, not by the layer
   ```

   The optional `.on` / `.off` / `.txt` files go in `<mods>\shvi\` as well.
3. Start the game under the layer as usual.

The core starts a thread when the layer loads it, waits for the title image (the largest module whose
debug record names `game_scarlett_master.pdb`, or named `victory-image-*` / `darner-image-*`, at least
64 MB) and starts from there. `<mods>\shvi\shvi.log` shows `(mods-folder start)` and the module it found.
The title may already be running by then; the hook copes, as it does for the runner start. Keep
`ScriptHookVI.dll` out of a folder named `shvi` here: there the core waits for the proxy loader to start it.
The same holds when `VICTORY_LOAD_DLLS` names `ScriptHookVI.dll` (the hosted start above).

### On the PC build (when it exists)

Copy `dist/game/*` into the game folder (`dinput8.dll`, `shvi\ScriptHookVI.dll`, `shvi\plugins\*.asi`). Start
story mode offline, and read `shvi\shvi.log`. Until a PC profile exists, the hook stays inert and reports
which target is missing.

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

### Hot reload

For plugin development on Windows, create an empty `<game>\shvi\hot_reload.on`. Then:

- Plugins load from copies in `%TEMP%\shvi-plugins\<pid>-<n>\` (with their `.pdb`), so the files in
  `shvi\plugins` stay free: build straight into that folder while the game runs.
- About a second after an `.asi` changes, the core reloads that plugin alone, on the game thread
  between ticks. A new `.asi` is loaded and a deleted one is unloaded. `shvi.log` logs each step.
- `GetModuleFileName` still gives a plugin its path in `shvi\plugins` (so `shvi_mod_path` finds the files
  beside the `.asi`), also inside its `DllMain`.

The unload of a plugin:

1. calls its optional `shvi_plugin_unload` export;
2. removes its scripts, tick, keyboard and present callbacks, and its images (`texture_load`);
3. frees its script fibers at once;
4. waits for a keyboard callback that is still running on the window thread;
5. calls `FreeLibrary`.

A script fiber is freed where it waits: destructors of objects on its stack don't run. So put cleanup in
`shvi_plugin_unload`, and there stop every thread the plugin started, and release what it holds
(D3D resources from `present_register`, script object pins, entities it should not leave behind).
Dependent DLLs are searched in `shvi\plugins`, the process exe's folder and System32 (not `PATH`).
Without `hot_reload.on` nothing changes: plugins load in place and stay loaded.

## NativeDB

`nativedb/db/1794606036/natives.json` follows the layout of the GTA V / RDR2 NativeDBs
(`{NAMESPACE: {"0x<hash>": {name, params, return_type, comment}}}`). It adds a `vi` object per native. That
object holds the handler RVA, the argument and return cell counts, the name confidence and the evidence
behind each type.

| | |
|---|---|
| Natives | 6,829 (every handler in the 1.0.2.1 exe) |
| Typed (params, return type, cell counts) | 6,829 |
| Named | 2,053, each with a confidence level |
| Unnamed with ranked candidate names | 2,813 |

Every name carries a confidence level (`behaviour-checked`, `corroborated`, `guide`, `inferred-*`, ...).
The trainer enables a feature only when its natives meet a confidence bar. For the details and the method,
see [docs/NATIVEDB.md](docs/NATIVEDB.md).

The data in [`nativedb/db/`](nativedb/db/) is licensed under [CC BY 4.0](nativedb/db/LICENSE). The code
has a different license: see [License](#license). For attribution and the origin of the names, see
[nativedb/README.md](nativedb/README.md).

## Native console

A research tool: call any native by name in game and keep a record of what it did. It is off unless an
empty `<game>\shvi\console.on` exists, because it lets you call any native.

Press **`** (the key left of 1) to open or close it (Esc closes it too). While it is open, key presses go
to the console, not to the game or plugins. Type a native's name and its arguments; the result shows
below and is kept as `$1`, `$2`, ... Every command and result also goes to `shvi\console.log`.

```
SET_CLOCK_TIME 12 0 0
GET_ENTITY_COORDS me false                  $1 = (123.400, -456.700, 21.030)
SET_ENTITY_COORDS me $1 false false false false -1.0
GET_GROUND_Z_FOR_3D_COORD here &0 true      $2 = true, &0 = ... (the buffer it wrote)
DISABLE_CONTROL_ACTION 0 "INPUT_JUMP" true
```

Arguments are read by the native's parameter types from the native table (`shvi\natives\<build>.json`):
numbers (`12`, `-1`, `0x1F`, `1.5`), `true`/`false`, `"text"` (its joaat for an `int`/`uint`
parameter, else a pointer to the UTF-8 text), `me` (the player ped), `veh` (the player's vehicle),
`here` (the player's position), `x y z` for a vector, `HI:LO` (hex) for an entity reference, `$n` for an
earlier result, and `&0` ... `&7` for a zeroed 64-byte buffer that is shown after the call.

Other commands: `call 0xID cells...` (any native by its id, raw cells, four result cells), `find TEXT`,
`info NAME`, `peek ADDR|$n|&n [bytes]` (hex dump of readable memory only), `trace ...` / `untrace`
(below), `# note`, `clear`, `help`. Tab completes a name, Up/Down recall earlier lines, PgUp/PgDn scroll.

`shvi\console.run` makes a session repeatable: whenever the file changes, its lines run as commands, even
with the console closed. `wait MS` pauses between lines. The lines wait until the game is in play.

The console calls natives only on the game thread, in the core's tick, through the same gated invoker as
plugins. While the game is not in play its natives are off. Once the online guard latches, the console
closes for good and tracing stops.

## Native call tracer

From the console (so `shvi\console.on` is needed):

- `trace NAME`, `trace PREFIX*` or `trace 0xID` logs the game scripts' own calls to those natives to
  `shvi\trace.log`: each distinct call once (at most 40 per native), with the arguments and the result
  decoded by the table's types, and the calling script (its program's name hash) and VM thread.
- `trace count [SECONDS]` counts the game's calls to every native for a while (10 s by default) and logs
  the 60 most called. Do something in game meanwhile (open a door, start a car) to see which natives it
  uses.
- `trace find V1 V2 ...` hooks every native and logs each call that has one of the values in the low 32
  bits of an argument or result cell (each distinct argument list once per native, at most 6,000 lines).
- `trace` shows the status; `untrace` stops.

Calls made by ScriptHook VI itself and by plugins are left out. This is the quickest way to find out what
an unnamed native (`_0x...` in the table) does. Each traced handler gets a detour (MinHook, or for 122
handlers whose prologue MinHook can't decode, the tracer's own); `untrace` switches the detours off. See
`src/core/trace.h`.

## What is (and is not) in this repository

The repository follows what the GTA V / RDR2 modding projects publish: **code, and metadata about
natives (names, ids, parameter types)**. It holds **no** game files and **no** game-derived content:

- no game executables, archives, assets, shaders or script programs;
- no decompiled game scripts, no game code, and no tables copied from third-party script dumps;
- no encryption keys, and nothing that decrypts game archives;
- no anti-cheat bypass and no DRM bypass.

To run or re-derive anything, you need your own copy of the game. The research tools that work on the exe
(IDA databases, query scripts) stay outside the repository. See also [Purpose and rules](#purpose-and-rules).

## Scope and rules

See [Purpose and rules](#purpose-and-rules) for the full list. In short:

- **Story mode, offline, non-commercial.** The online guard switches the hook off for the session when it
  detects an online session or a loaded anti-cheat client. The project adds no evasion code.
- The hook isolates and removes a plugin that crashes. It catches and logs a fault in a native call, and
  stops calling a native that faulted three calls in a row.
- Rockstar Games and Take-Two Interactive do not endorse this project. GTA VI is their trademark. The
  screenshots show the game only for identification and documentation.

## Docs

| Doc | What it covers |
|---|---|
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | Layer diagram, layers A to G |
| [docs/REFERENCE_ANALYSIS.md](docs/REFERENCE_ANALYSIS.md) | How ScriptHookV-era projects locate natives, invoke them, impersonate threads and schedule scripts |
| [docs/SCRIPT_MODDING.md](docs/SCRIPT_MODDING.md) | The VI script runtime (C#-like IL, linked modules), the engine's script patch system, routes to mod scripts and draw menus |
| [docs/SDK.md](docs/SDK.md) | Mod developer guide: the `shvi` CLI, templates, `shvi_add_mod`, portable mods, the simulator, PS5 |
| [platforms/ps5/README.md](platforms/ps5/README.md) | The PS5 platform: runtime, loader payload, status; design notes in [docs/ps5/](docs/ps5/) |
| [docs/NATIVEDB.md](docs/NATIVEDB.md) | The NativeDB: files, hashes, naming method and confidence levels |
| [docs/TRAINER.md](docs/TRAINER.md) | The sample trainer: features, gating, what was confirmed in game |
| [docs/reference/TEXT_MARKUP.md](docs/reference/TEXT_MARKUP.md) | Game text markup for HUD text: styles, button icons and their modifiers, icons; token lists in [TEXT_MARKUP_TOKENS.md](docs/reference/TEXT_MARKUP_TOKENS.md) |
| [hosts/victory/](hosts/victory/) | The host patch for VIctory-based layers |

## Layout

```
sdk/include/shvi/   shvi.h (C ABI), shvi.hpp, platform.h, ui.hpp, vi_ui.hpp, natives_vi.hpp, natives_full.hpp
sdk/cmake/          ShviMod.cmake (shvi_add_mod, shvi_add_ps5_loader), toolchains/ps5.cmake
src/engine/         PORTABLE engine: shvi_api host, fiber/ucontext scheduler, plugin loader (sim, PS5)
platforms/ps5/      PS5: runtime (engine + pad + log), loader payload (shvi_loader.elf), self2elf, tests
src/loader/         generic proxy: MASM jump stubs + per-DLL export lists
src/core/           GENERIC: scanner, PE, invoker, fibers, guard, crossmap, native table, overlay, core DLL
src/games/gta6/     PER BUILD: Xbox 1.0.2.1 signatures, script runtime model, PC placeholder
nativedb/db/        NativeDB per build (PE timestamp)
crossmap/           default per-build native table
hosts/victory/      host patch for VIctory-based compatibility layers
tools/              shvi_scan, shvi_pick_proxy, shvi_nativedb, sim (shvi_sim), shvi-cli (bun), release
.github/workflows/  ci.yml (win64 + sim + ps5 + CLI e2e), release.yml (SDK + CLI binaries on v* tags)
samples/            hello_engine (C), menu_demo (C++), script_tasks (C++, ABI 1.9), trainer (C++, 181 features)
tests/              unit tests (no game), proxy forwarding, NativeDB, D3D12 overlay (WARP)
assets/             README screenshots
```

## Contribute

You can use, change and share this source code. To add a change to this repository, send a pull request.
See [CONTRIBUTING.md](CONTRIBUTING.md).

## License

Copyright (C) 2026 the ScriptHook VI contributors.

- The source code is licensed under the [GNU General Public License](LICENSE), version 3 or (at your option)
  any later version (`GPL-3.0-or-later`). It comes with no warranty.
- The NativeDB data in [`nativedb/db/`](nativedb/db/) is licensed under [CC BY 4.0](nativedb/db/LICENSE).
  See [nativedb/README.md](nativedb/README.md).
- Third-party components keep their own licenses.
- No license here gives rights to GTA VI, to its files or to third-party trademarks.
