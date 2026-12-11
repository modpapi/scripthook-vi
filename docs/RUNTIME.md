# ScriptHook VI runtime

What `ScriptHookVI.dll` reads and writes on disk, how it gets started, and the tools built into it. Installing
the engine is the job of the [`shvi` CLI](https://github.com/modpapi/shvi); this page is the contract the CLI
follows. The source of truth is the header comment of `src/core/core_main.cpp`.

## Start kinds

The engine never acts under the loader lock. One of these starts it; the first to claim the start wins, and
`shvi.log` names which one it was.

| Start | Who loads `ScriptHookVI.dll` | Where the `shvi` folder is | Log says |
|---|---|---|---|
| **Proxy** | A proxy DLL next to the game exe (`dinput8.dll` by default, see `shvi_pick_proxy`) loads `shvi\ScriptHookVI.dll` and calls `shvi_core_start()` | `<game>\shvi\` | `(proxy start)` |
| **Hosted** | A host layer that calls the engine's `victory_on_title_mapped` export once the title is mapped (a VIctory build patched to load DLLs from `VICTORY_LOAD_DLLS=<path>\ScriptHookVI.dll`); that patch is not part of this repository | the folder that holds the DLL | `(hosted start)` |
| **Runner** | A runner that maps the game itself (larp) loads a proxy it imports (`xinput1_4.dll`) from its own folder | `<runner folder>\shvi\` | `(runner start)` |
| **Mods folder** | A layer that loads every DLL in its mods folder: `%LOCALAPPDATA%\victory\mods` for VIctory and its forks, `%DARNER_HOME%\mods` (else `%LOCALAPPDATA%\darner\mods`) for darner | `<mods>\shvi\` (one level down, where the layer does not look) | `(mods-folder start)` |

In the mods-folder start, `DllMain` starts a thread that waits for the title image: the largest module whose
debug record names `game_scarlett_master.pdb`, or one named `victory-image-*` / `darner-image-*`, at least 64 MB.
The title may already be running by then; the engine copes. A `ScriptHookVI.dll` inside a folder named `shvi`
does not start this thread: there it waits for a proxy or a host to start it.

The engine checks the exe against its profiles before it acts, and stays inert in a launcher or any other
process. A proxy without `shvi\ScriptHookVI.dll` next to it is a pure pass-through.

## The `shvi` folder

```
shvi\
  ScriptHookVI.dll            the engine (proxy and runner starts; in the mods-folder start it sits one level up)
  shvi_crash.exe              crash report helper (optional); reports go to crashes\
  natives\<PE timestamp>.json native table for that game build (1794606036.json for Xbox 1.0.2.1)
  plugins\*.asi               plugins (C ABI, shvi.h); loaded by the engine, never by the layer
  denylist.txt                optional: natives plugins may never call
  crossmap\<build>.txt        optional: hash crossmap
  shvi.log                    written by the engine
  console.log, trace.log      written by the native console and the call tracer
  crashes\                    written by the crash helper
```

The release publishes the default native table as `natives-1794606036.json`: it goes in as
`natives\1794606036.json`. `nativedb/db/1794606036/native_table_full.json` has the same format and binds every
name the NativeDB has (most are not checked against the game's behaviour yet; see [NATIVEDB.md](NATIVEDB.md) §5).

## Option files

An empty file with this name in the `shvi` folder turns the option on (or off):

| File | Effect |
|---|---|
| `console.on` | [Native console](#native-console) and [call tracer](#native-call-tracer) |
| `hot_reload.on` | [Hot reload](#hot-reload): plugins reload when their `.asi` changes |
| `overlay.off` | No overlay |
| `crash_report.off` | No crash reports |
| `overlay_test.on` | Draws a magenta rectangle every frame, to check the overlay |

## Reading `shvi.log`

A good start logs the start kind, the scan report, the DXGI hooks and one line per plugin.

| Log says | Meaning |
|---|---|
| no `shvi.log` at all | The engine was not loaded: the files are not where the start kind expects them |
| `required signatures missing … staying inert` | The game build is not one the engine has a profile for (1.0.2.1) |
| `title not found … staying inert` | The layer did not map the game where the engine looks for it |
| `online guard LATCHED: …` | The game left story mode or an anti-cheat client loaded; restart the game in story mode, offline |
| `plugin …: LoadLibrary failed` / `faulted` | That plugin is broken or built for another ABI |
| trainer entries show as unavailable | Their natives are not in the installed native table |

## Hot reload

With `hot_reload.on`:

- Plugins load from copies in `%TEMP%\shvi-plugins\<pid>-<n>\` (with their `.pdb`), so the files in
  `shvi\plugins` stay free: build straight into that folder while the game runs.
- About a second after an `.asi` changes, the engine reloads that plugin alone, on the game thread between
  ticks. A new `.asi` is loaded and a deleted one is unloaded. `shvi.log` logs each step.
- `GetModuleFileName` still gives a plugin its path in `shvi\plugins` (so `shvi_mod_path` finds the files
  beside the `.asi`), also inside its `DllMain`.

Unloading a plugin calls its optional `shvi_plugin_unload` export; removes its scripts, tick, keyboard and
present callbacks and its images; frees its script fibers at once; waits for a keyboard callback still running
on the window thread; then calls `FreeLibrary`. A script fiber is freed where it waits, so destructors of
objects on its stack don't run: put cleanup in `shvi_plugin_unload`. Dependent DLLs are searched in
`shvi\plugins`, the process exe's folder and System32 (not `PATH`). Without `hot_reload.on`, plugins load in
place and stay loaded.

## Native console

A research tool: call any native by name in game and keep a record of what it did. Off unless `console.on`
exists, because it lets you call any native.

Press **`** (the key left of 1) to open or close it (Esc closes it too). While it is open, key presses go to the
console, not to the game or plugins. Type a native's name and its arguments; the result shows below and is kept
as `$1`, `$2`, ... Every command and result also goes to `shvi\console.log`.

```
SET_CLOCK_TIME 12 0 0
GET_ENTITY_COORDS me false                  $1 = (123.400, -456.700, 21.030)
SET_ENTITY_COORDS me $1 false false false false -1.0
GET_GROUND_Z_FOR_3D_COORD here &0 true      $2 = true, &0 = ... (the buffer it wrote)
DISABLE_CONTROL_ACTION 0 "INPUT_JUMP" true
```

Arguments are read by the native's parameter types from the native table: numbers (`12`, `-1`, `0x1F`,
`1.5`), `true`/`false`, `"text"` (its joaat for an `int`/`uint` parameter, else a pointer to the UTF-8 text),
`me` (the player ped), `veh` (the player's vehicle), `here` (the player's position), `x y z` for a vector,
`HI:LO` (hex) for an entity reference, `$n` for an earlier result, and `&0` ... `&7` for a zeroed 64-byte
buffer that is shown after the call.

Other commands: `call 0xID cells...` (any native by its id, raw cells, four result cells), `find TEXT`,
`info NAME`, `peek ADDR|$n|&n [bytes]` (hex dump of readable memory only), `trace ...` / `untrace` (below),
`# note`, `clear`, `help`. Tab completes a name, Up/Down recall earlier lines, PgUp/PgDn scroll.

`shvi\console.run` makes a session repeatable: whenever the file changes, its lines run as commands, even with
the console closed. `wait MS` pauses between lines. The lines wait until the game is in play.

The console calls natives only on the game thread, in the engine's tick, through the same gated invoker as
plugins. Once the online guard latches, the console closes for good and tracing stops.

## Native call tracer

From the console (so `console.on` is needed):

- `trace NAME`, `trace PREFIX*` or `trace 0xID` logs the game scripts' own calls to those natives to
  `shvi\trace.log`: each distinct call once (at most 40 per native), with the arguments and the result decoded
  by the table's types, and the calling script and VM thread.
- `trace count [SECONDS]` counts the game's calls to every native for a while (10 s by default) and logs the 60
  most called.
- `trace find V1 V2 ...` hooks every native and logs each call that has one of the values in the low 32 bits of
  an argument or result cell (each distinct argument list once per native, at most 6,000 lines).
- `trace` shows the status; `untrace` stops.

Calls made by the engine itself and by plugins are left out. Each traced handler gets a detour (MinHook, or the
tracer's own for the 122 handlers whose prologue MinHook can't decode); `untrace` switches them off. See
`src/core/trace.h`.

## Fault handling

- A plugin script that crashes is isolated and removed; the rest keep running.
- A fault inside a native call is caught and logged. A native that faults three plugin calls in a row is cut off
  for the session: its calls return zeros at once, and `shvi.log` names it once.
- With `shvi_crash.exe` present and no `crash_report.off`, a crash of the game writes a report and a dump to
  `shvi\crashes\`.
