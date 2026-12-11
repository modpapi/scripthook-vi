# Progress and roadmap

Date of this status: 2026-12-02. The project is pre-alpha.

Legend: ✅ done and verified in game · 🧪 done, unit-tested, not yet confirmed in game · 🚧 in progress · 📐 designed · ⏳ waiting on the PC release

## Progress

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
| Async natives (`Task<T>`): spawning peds, objects and vehicles | ✅ | ABI 1.7 `script_object_pin` holds the task with a strong GC handle; models are 64-bit keys ([TRAINER.md](TRAINER.md) §5). The game has no script wrapper for vehicles, so the core builds one from the ped wrapper. Single-item give still needs its script wrapper |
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
| Script function hooks (in-VM detours) | 📐 | [SCRIPT_MODDING.md](SCRIPT_MODDING.md) |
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

