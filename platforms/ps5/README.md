# ScriptHook VI on PS5

The PS5 platform of the one ScriptHook VI engine. Story mode and offline only; keep the console off PSN.
Merged from the former `scripthook-vi-ps5` repository (history up to `15420bf`); its design notes are in
[`docs/ps5/`](../../docs/ps5/).

## Layout

| Path | What |
|---|---|
| `runtime/` | the PS5 runtime: the portable engine (`src/engine`) + log, pad mapping, lifecycle. Linked with one mod into `<mod>.elf` by `shvi_add_mod` |
| `runtime/runtime_main.cpp` | the image's standalone entry: the **dry run** (mod in its own process, no game) |
| `runtime/draw.cpp` | the menu renderer: answers `UI_DRAW_RECT` / `UI_DRAW_TEXT` / `UI_DISABLE_MENU_CONTROLS` (the names `shvi/vi_ui.hpp` calls), hands each frame to the flip thread, and rasterizes it on the CPU (`shvi_ps5_runtime_draw`) |
| `runtime/menu_font.inc` | generated glyph table (DroidSans + Roboto Medium, 32 px, 4-bit) from `tools/fontbake` |
| `runtime/pad_map.c` | DualSense buttons → SHVI key codes (L1+R3 = F4, d-pad = arrows, Cross = Return, Circle = Back) |
| `payload/` | `shvi_loader.elf`, sent to the ELF loader: finds the game, runs code inside it, lists mod images |
| `tools/self2elf.py` | converts a decrypted fake-signed SELF (your own dump) to a plain ELF for offline analysis |
| `tests/` | host tests: `test_self2elf.py`, `test_proc.c` (`make test`) |
| `work/` | game-derived files: git-ignored, never committed or shared |

## Build

```sh
# with the shvi CLI (Linux, or WSL from Windows): builds every mod image + the loader
shvi build --target ps5
# or plain CMake on this repo (samples as PS5 images + shvi_loader.elf)
cmake -S . -B build/ps5 -DCMAKE_TOOLCHAIN_FILE=sdk/cmake/toolchains/ps5.cmake && cmake --build build/ps5
make -C platforms/ps5 test        # host tests (python + C)
```

Toolchain: [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk) v0.50 (GPLv3, John Törnblom), clang-18,
lld-18. `shvi doctor --install-ps5-sdk` fetches the SDK into `~/.shvi/ps5-payload-sdk`.

## Run (ask before every console action)

1. FTP `<mod>.elf` to `/data/shvi/mods/`.
2. Start GTA VI, story mode, offline.
3. Send `shvi_loader.elf` to elfldr: `nc -q0 <ip> 9021 < shvi_loader.elf` (or `shvi deploy ps5 --host <ip>`).

Dry run: send `<mod>.elf` itself. Expected notification: `shvi: dry run done, 600 frames, 1 script(s) live, 0 crashed`.
With the `menu` argument the dry run also opens the menu, draws it into a 1920x1080 frame with the PS5 renderer and
saves `/data/shvi/menu_dryrun.bmp`. FTP it back to see exactly what the flip hook will draw.

## Drawing

A PS4 GTA V menu draws through the game: `DRAW_RECT`, `SET_TEXT_*` and `END_TEXT_COMMAND_DISPLAY_TEXT`, called every
frame from a hooked native. GTA VI has no script draw natives (`src/games/gta6/vi_ui_adapters.h`), so on PS5 the
runtime draws itself:

1. Mods lay the menu out with `shvi::ui` and submit it through `shvi::vi::EngineBackend`, the same code as on Windows.
   The runtime's native backend (`draw.cpp`, `DrawNatives`) catches the three `UI_*` names and hands them to the
   shared draw layer (`src/engine/draw.h`, the same list Windows uses); other hashes go on to the native table. The
   PS5's `draw::Platform` is `PadClaim`, which `UI_DISABLE_MENU_CONTROLS` reaches.
2. `shvi_ps5_runtime_frame` publishes the frame's items, or clears them once the online guard latches.
   `shvi_ps5_runtime_frame_at(frame_id)` is for a hook that fires several times per frame. A PS4 menu does the same
   when it patches `IS_PLAYER_ONLINE` and gates on `GET_FRAME_COUNT`.
3. The flip hook calls `shvi_ps5_runtime_draw(&surface)` on the frame about to be shown. Text is sized like the Windows
   overlay (line height = scale x screen height x 0.06), so a menu looks the same on both platforms.
4. While a mod calls `UI_DISABLE_MENU_CONTROLS`, `shvi_ps5_runtime_pad` returns the buttons without the d-pad and face
   buttons (`SHVI_PAD_MENU_MASK`), and the pad hook passes that to the game.

The flip buffers, read on hardware with `payload/probe.c` (`shvi_probe.elf`, read-only) on GTA VI in 4K output:
- Two buffers, 3840x2160, 8-bit R8G8B8A8 unorm (CB_COLOR0_INFO format 8_8_8_8, standard swap; the game's own format
  id is 28), mapped CPU read/write (protection 0xF3).
- **Tiled**: AMD GFX10 `SW_64K_R_X`, 16 pipes, pipe/bank xor 0. That is 128x128-pixel 64 KiB tiles in row-major order,
  30 x 17 tiles. The renderer writes tiled pixels itself (`SHVI_PS5_TILE_GFX10_64K_R_X`). The equation was picked by
  scoring every 64 KiB pattern in Mesa's addrlib against the dump; drawing the menu into the dump and detiling it gives
  a clean composite.
- Still open: whether the mapping is cacheable. Blending reads the buffer back, and reads from write-combined memory are
  slow. The menu covers a small part of the frame, so measure it in the flip hook before optimising.

## Status

| Piece | State |
|---|---|
| Toolchain, CMake toolchain file, mod images + loader build | ✅ built in WSL and CI |
| Runtime: engine, ucontext scheduler, log, pad mapping | ✅ host-tested (Windows + Linux); 🧪 on console (dry run not yet run) |
| Loader milestone 1: find the game, remote-call `open`/`write`/`close` inside it | ✅ attach/call/detach run on hardware, game stays alive (`docs/ps5/STATUS.md`); the in-game file write lands outside the game's sandbox fs |
| W^X code-mapping primitive: map a page, make it R-X via the kernel, run a stub (`shvi_jit_selftest.elf`) | ✅ run on hardware, stub returned 0x5176, game alive |
| Map a mod image into the game and call `shvi_ps5_runtime_start` | ✅ run on hardware (`docs/ps5/STATUS.md`) |
| Game-profile resolver + shared control page (`payload/profile.c`) | ✅ host-tested; 🧪 console |
| Script-tick detour → `shvi_ps5_runtime_frame`, pad GOT hook → `shvi_ps5_runtime_pad` (`hooks.cpp`/`hooks.c`, `shvi_run.elf`) | ✅ built + host-tested; tick anchor resolved (PLAYER_PED_ID + frame-count dedup); 🧪 console |
| `DISABLE_CONTROL_ACTION` per-frame block (`native_call.c`) | ✅ host-tested; default id list wired (GTA control enum, 🧪 confirm numbering on VI) |
| PS5 signature profile + native table (from `work/game_prospero_master.elf`) | 📐 until then `native_exists` = 0 |
| Online guard (game mode read) → `shvi_ps5_runtime_block` | 📐 |
| Drawing: `UI_DRAW_*` captured, CPU renderer, `shvi_ps5_runtime_draw` | ✅ host-tested + dry-run screenshot; 🧪 on console |
| Drawing through the game: Scaleform/GFx backend `shvi_ps5_runtime_draw_scaleform` (`draw_scaleform.cpp`) | ✅ translation + `GFx::Value` ABI host-tested (type@+0x18, value@+0x20); 🧪 console (`hud_movie_root` is a runtime pointer, still TODO) |
| Flip-buffer layout (tiled GFX10 `SW_64K_R_X`, R8G8B8A8, 2 x 3840x2160) | ✅ read on hardware; renderer draws tiled, checked on a real frame dump |
| Flip hook calling `shvi_ps5_runtime_draw` on the game's frame | 📐 |

## Licensing

The payload is built against the ps5-payload-sdk (GPLv3). The ptrace privilege swap in `payload/inject.c`
follows that SDK's `samples/test_privileges/main.c`; the process walk in `payload/proc.c` follows its
`samples/ps/main.c`. No third-party source is vendored.

The glyph bitmaps in `runtime/menu_font.inc` are rendered from DroidSans and Roboto Medium (both Apache License 2.0,
as shipped in Dear ImGui's `misc/fonts`) with stb_truetype (public domain) by `tools/fontbake`.
