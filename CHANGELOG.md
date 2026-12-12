# Changelog

Every release has a `## [x.y.z]` section here. From 0.1.0 on, release-please writes the sections from the
PR titles merged since the last release (see `docs/VERSIONING.md`), and the release workflow publishes
the section as the release notes. Don't edit this file by hand.

## [0.5.0](https://github.com/modpapi/scripthook-vi/compare/v0.4.0...v0.5.0) (2026-12-12)


### Features

* **nativedb:** name the two UI binding natives ([#47](https://github.com/modpapi/scripthook-vi/issues/47)) ([1c13ee4](https://github.com/modpapi/scripthook-vi/commit/1c13ee4336f408c7a0794d42a95bee4f93165fe3))
* **sdk:** find, call and hook game code from plugins and scripts (ABI 1.14) ([#46](https://github.com/modpapi/scripthook-vi/issues/46)) ([cc8eaf0](https://github.com/modpapi/scripthook-vi/commit/cc8eaf09cc09c756d601f00df0116342f95780ca))
* **sdk:** game_image in the plugin API (ABI 1.13) ([#44](https://github.com/modpapi/scripthook-vi/issues/44)) ([35f171f](https://github.com/modpapi/scripthook-vi/commit/35f171f6e3699853522bcdc7f9d2cd86c8f924b1))

## [0.4.0](https://github.com/modpapi/scripthook-vi/compare/v0.3.1...v0.4.0) (2026-12-11)


### Features

* **release:** game build registry and a release manifest for tools ([#38](https://github.com/modpapi/scripthook-vi/issues/38)) ([6833933](https://github.com/modpapi/scripthook-vi/commit/6833933ff12d77ec8c6a8c1d38f8466c3b174eb6))

## [0.3.1](https://github.com/modpapi/scripthook-vi/compare/v0.3.0...v0.3.1) (2026-12-11)


### Fixes

* **sdk:** restore shvi_add_ps5_loader and load the PS5 add-on ([#36](https://github.com/modpapi/scripthook-vi/issues/36)) ([38e93ce](https://github.com/modpapi/scripthook-vi/commit/38e93cea610078799276fec9cad53204b5def614))

## [0.3.0](https://github.com/modpapi/scripthook-vi/compare/v0.2.0...v0.3.0) (2026-12-11)


### Features

* run Lua, JavaScript and C# scripts as plugins ([#34](https://github.com/modpapi/scripthook-vi/issues/34)) ([2322ad6](https://github.com/modpapi/scripthook-vi/commit/2322ad63c986b1cd85075f2c15777b326d2474f5))

## [0.2.0](https://github.com/modpapi/scripthook-vi/compare/v0.1.0...v0.2.0) (2026-12-11)


### Features

* **ps5:** implement ped_create (ABI 1.12) for PS5 runtime ([5cb07f6](https://github.com/modpapi/scripthook-vi/commit/5cb07f6cb99d7f51b02ba5681099074bb4d7f737))
* **sdk:** ped_create spawns a ped in one call ([#28](https://github.com/modpapi/scripthook-vi/issues/28)) ([e61d4ce](https://github.com/modpapi/scripthook-vi/commit/e61d4ce640e4eb5250c9507c23a83a4475ce3d99))


### Fixes

* **ps5:** make ped_create compile and keep unsupported builds unsupported ([#31](https://github.com/modpapi/scripthook-vi/issues/31)) ([58ccfaa](https://github.com/modpapi/scripthook-vi/commit/58ccfaa72f7784c3b01bcac70ca1767316149b66))

## [0.1.0] - 2026-12-10

The first release. Pre-alpha: story mode only, stay offline. Target: GTA VI Xbox Series exe 1.0.2.1
(PE timestamp 1794606036) on Windows under a VIctory-based layer, and the PS5 game 01.002.001 on a
jailbroken console. There is no GTA VI PC build yet.

### Hook and runtime (PC)

- Script hook core: signature scan of the mapped image, native invoker with handler-id checks, fiber
  scripts on the game's script thread, crash reports with minidumps (`shvi_crash.exe`).
- Fail-closed online guard: plugins run only in story mode, and the guard latches off for the session on
  an online session or a loaded anti-cheat client.
- D3D12 overlay (Dear ImGui) for menus, text, rectangles and images.
- The core is `ScriptHookVI.dll` (PC) and `ScriptHookVI.elf` (PS5).
- Four ways to start: an `xinput1_4.dll` proxy beside `larp.exe` (larp imports it), a layer's mods folder
  (unpatched VIctory, its forks, darner; new), `VICTORY_LOAD_DLLS` with `hosts/victory/load_host_dlls.patch`,
  and a `dinput8.dll` proxy for the future PC build.
- Hot reload of plugins (`shvi\hot_reload.on`): edit, rebuild, and the plugin reloads in the running game.
- In-game native console and native call tracer (`shvi\console.on`).
- Native fault cut-off: a native that faults 3 plugin calls in a row is switched off for the session.

### Plugin ABI 1.11 and SDK

- C ABI (`shvi/shvi.h`) and C++ wrappers (`shvi/shvi.hpp`): natives, script fibers, keyboard and pad
  input, callbacks, async native tasks, script contexts, HUD help text and subtitles.
- New in 1.11: `input_block` (hide keys and pad navigation from the game while a menu is open), `notify`
  (on-screen notifications), `texture_load` and `draw_image` (PNG/JPEG/BMP in the overlay).
- Typed NativeDB headers (`natives_full.hpp`, `natives_vi.hpp`) and a menu toolkit (`ui.hpp`, `vi_ui.hpp`).
- `shvi` CLI: `shvi new`, `shvi build --target pc|ps5`, `shvi test` (simulator), `shvi package`,
  `shvi doctor`, `shvi sdk install`.
- Every release ships the SDK (`shvi-sdk-<version>.tar.gz` / `.zip`) and publishes it only after a mod
  from every CLI template has been built, tested and packaged against that archive on Windows and Linux.
  `shvi/version.h` (`SHVI_SDK_VERSION_STRING`) and the archive's `VERSION` and `ABI` files name the release.

### NativeDB

- 6,829 natives of build 1794606036 with handler ids and RVAs. Default table: behaviour-checked names only.
  `native_table_full.json` (in the release zips under `extras/`) binds all of them.

### Samples

- `trainer.asi` (F4): 181 features in player, weapons, vehicle, spawn, teleport, time, weather and world.
  `menu_demo.asi` and `hello_engine.asi` as starting points.

### PS5

- `ScriptHookVI.elf` starts the runtime inside the game: script tick, pad hook (L1+R3 opens the menu) and the
  GPU menu overlay. Mods are PS5 images built by the CLI. The online guard is not connected on PS5.

### Known limits

- The features new in this release (mods-folder start, input blocking, notifications, images, console,
  tracer, hot reload, fault cut-off) pass the offline tests but were not yet run in the game.
- Signatures, offsets and native tables are per game build. Other builds need a new profile.
