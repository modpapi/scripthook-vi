<h1 align="center">ScriptHook VI</h1>

<p align="center">
  <b>The script hook engine and native SDK for GTA VI story mode.</b><br>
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
> **There is no GTA VI PC build yet.** Everything here runs against the **Xbox Series executable
> (`game_scarlett_master.exe`, version 1.0.2.1)**, which Windows runs through an Xbox-to-PC compatibility
> layer based on [VIctory](https://github.com/Marvisak/VIctory). Signatures, offsets and native tables are
> per game build; the goal is one generic core plus a small per-build profile.

## What this repository is

This repository is the **engine** and the **SDK**. It builds and releases exactly two things:

| Output | What it is |
|---|---|
| `ScriptHookVI.dll` | The engine: loads plugins (`.asi`) into the game, runs their scripts every frame, calls the game's natives, draws their overlay, and turns itself off outside story mode |
| `shvi-sdk-<version>.tar.gz` | The SDK mods build against: C ABI and C++ headers, `shvi_add_mod()` CMake, the portable engine and the offline simulator |

**Installing is not done here.** The [`shvi` CLI](https://github.com/modpapi/shvi) downloads the engine and the
SDK from this repository's releases, sets the engine up for your host, and creates, builds, tests and packages
mods. What the engine expects to find on disk is specified in [docs/RUNTIME.md](docs/RUNTIME.md).

**PS5?** The PS5 runtime lives in [scripthook-vi-ps5](https://github.com/modpapi/scripthook-vi-ps5), which
uses this SDK.

## Status

Pre-alpha. Details and roadmap: [docs/PROGRESS.md](docs/PROGRESS.md).

| Platform | State |
|---|---|
| **Xbox Series exe 1.0.2.1 on Windows** (VIctory-based layers, larp, darner) | The engine, the overlay and the sample trainer work in story mode |
| **Simulator** | Builds and tests run in CI |
| **PC** | There is no GTA VI PC build yet |
| **PS5** | [scripthook-vi-ps5](https://github.com/modpapi/scripthook-vi-ps5) |

## How it works

GTA VI is not GTA V with new content. Its script VM is a C#-like IL runtime with linked modules, natives have
no stable name hashes (the VM calls handlers by a build-specific code offset), and entity handles are 16-byte
GUIDs. So the engine is built from the VI binary, not ported from ScriptHookV:

| Piece | What it does |
|---|---|
| **Start** | A proxy DLL, a host layer that loads the engine directly, or a mods folder: see [Start kinds](docs/RUNTIME.md#start-kinds) |
| **Scanner + profiles** | Multi-candidate signatures with validators locate ~18 engine targets per build. If one is missing the engine stays inert and logs which |
| **Tick** | A detour on the script manager update runs plugin scripts once per frame, on a script thread, behind a game-ready gate |
| **Invoker** | Calls native handlers with the VI 24-byte native context, vector fix-up, SEH guards and a denylist |
| **Native table** | Per-build `shvi/natives/<PE timestamp>.json`; the loader refuses other builds and checks each handler id before binding a name |
| **Fiber scheduler** | `script_wait`, crash isolation per script, removal |
| **Online guard** | Plugins run only in story mode; the guard latches off for the session on an online session or a loaded anti-cheat client |
| **Overlay** | Generic DXGI/D3D12 hooks + Dear ImGui DX12 backend; plugins draw through a double-buffered draw list |
| **SDK** | Stable C ABI (`shvi.h`), C++ layer (`shvi.hpp`), menu toolkit (`ui.hpp`), typed natives (`natives_full.hpp`) |

```
 plugins (.asi)            samples/trainer, samples/menu_demo, samples/hello_engine, samples/script_tasks
     │  C ABI  shvi.h (ABI 1.12)
 ┌───┴──────────────────────────────────────────────────────────────────────────────┐
 │ src/core (generic)                                                               │
 │  start · scanner + PE mapper · invoker · fibers · online guard                   │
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

Captured on 2026-11-26 (Xbox exe 1.0.2.1 under the VIctory-based layer, RTX 3090, 1920×1080). The menu,
the overlay and the coordinate line come from ScriptHook VI and the sample trainer.

## Build

You need Visual Studio 2022 or 2026 (MSVC, MASM) and CMake ≥ 3.24. CMake fetches MinHook, Dear ImGui and
Zydis at configure time, each pinned by commit.

```bat
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

The engine is `build\Release\ScriptHookVI.dll`. The same tree builds the proxy loaders, the crash report
helper, the samples, the research tools (`shvi_scan`, `shvi_pick_proxy`, `shvi_nativedb`) and the simulator.

On Linux or macOS, `cmake -S . -B build/sim` builds the portable engine, the simulator, the samples as `.so`
and their tests. The unit tests need no game. With your own copy of the exe, `-DSHVI_GTA6_XBOX_EXE=<path>`
adds the offline signature and native table checks.

To package the SDK as a release does: `bun tools/release/package-sdk.ts` (writes `dist/shvi-sdk-<version>.tar.gz`).

## Writing mods

Start with the [`shvi` CLI](https://github.com/modpapi/shvi) (`shvi new`), or read
[docs/SDK.md](docs/SDK.md): the C ABI, the C++ layer, the menu toolkit, portable mods and the simulator. The
samples in [`samples/`](samples/) are built with the same `shvi_add_mod()` as any mod.

## NativeDB

[`nativedb/db/1794606036/natives.json`](nativedb/db/1794606036/) types every one of the 6,829 natives in the
1.0.2.1 exe and names 2,053 of them, each with a confidence level, in the layout of the GTA V / RDR2
NativeDBs. Method and confidence levels: [docs/NATIVEDB.md](docs/NATIVEDB.md). The data is licensed under
[CC BY 4.0](nativedb/db/LICENSE); attribution in [nativedb/README.md](nativedb/README.md).

## Layout

```
src/core/           GENERIC engine: scanner, PE, invoker, fibers, guard, native table, overlay, console, core DLL
src/games/gta6/     PER BUILD: Xbox 1.0.2.1 signatures, script runtime model, PC placeholder
src/engine/         PORTABLE engine: shvi_api host, fiber/ucontext scheduler, plugin loader (simulator)
src/loader/         proxy loaders: MASM jump stubs + per-DLL export lists
src/crash/          crash guard and the crash report helper (shvi_crash.exe)
sdk/                the SDK: include/shvi (C ABI, C++ layer, natives), cmake/ShviMod.cmake (shvi_add_mod)
nativedb/db/        NativeDB per game build (PE timestamp)
crossmap/           default native table per game build
samples/            hello_engine (C), menu_demo, script_tasks, trainer (C++)
tools/              sim (shvi_sim), scan, pick_proxy, nativedb, entity_names, docgen, fontbake, release (SDK archive)
tests/              unit tests (no game), proxy forwarding, NativeDB, D3D12 overlay (WARP)
docs/               architecture, runtime, SDK, NativeDB, trainer, progress, versioning
```

## Docs

| Doc | What it covers |
|---|---|
| [docs/RUNTIME.md](docs/RUNTIME.md) | What the engine reads and writes on disk: start kinds, the `shvi` folder, option files, log, hot reload, native console, call tracer |
| [docs/SDK.md](docs/SDK.md) | Writing mods: C ABI, C++ layer, `shvi_add_mod`, portable mods, HUD text, the simulator |
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | Layer diagram, layers A to G |
| [docs/PROGRESS.md](docs/PROGRESS.md) | What works in game, what is tested, the roadmap |
| [docs/NATIVEDB.md](docs/NATIVEDB.md) | The NativeDB: files, hashes, naming method and confidence levels |
| [docs/TRAINER.md](docs/TRAINER.md) | The sample trainer: features, gating, what was confirmed in game |
| [docs/SCRIPT_MODDING.md](docs/SCRIPT_MODDING.md) | The VI script runtime and routes to mod scripts |
| [docs/REFERENCE_ANALYSIS.md](docs/REFERENCE_ANALYSIS.md) | How ScriptHookV-era projects locate and invoke natives and schedule scripts |
| [docs/reference/TEXT_MARKUP.md](docs/reference/TEXT_MARKUP.md) | Game text markup for HUD text |
| [docs/VERSIONING.md](docs/VERSIONING.md) | Versions, the plugin ABI, and how a release happens |

## Purpose and rules

ScriptHook VI is a research and education project. It studies GTA VI with reverse engineering.

- **Research and education only.** The project is non-commercial.
- **No proprietary files.** The repository holds no game files and no game-derived content: no executables,
  archives, assets or script programs, no decompiled game code, no encryption keys, and no anti-cheat or DRM
  bypass. It holds code, and metadata about natives (names, ids, parameter types). To run or re-derive
  anything, you use your own legal copy of the game.
- **Story mode and offline only.** The online guard turns the engine off for the session when it finds an
  online session or an anti-cheat client. The project adds no evasion code.
- **No affiliation.** Rockstar Games and Take-Two Interactive do not endorse this project. GTA VI is their
  trademark. The screenshots show the game only for identification and documentation.

## Contribute

Send a pull request; see [CONTRIBUTING.md](CONTRIBUTING.md).

## License

Copyright (C) 2026 the ScriptHook VI contributors.

- The source code is licensed under the [GNU General Public License](LICENSE), version 3 or (at your option)
  any later version (`GPL-3.0-or-later`). It comes with no warranty.
- The NativeDB data in [`nativedb/db/`](nativedb/db/) is licensed under [CC BY 4.0](nativedb/db/LICENSE).
- Third-party components keep their own licenses.
- No license here gives rights to GTA VI, to its files or to third-party trademarks.
