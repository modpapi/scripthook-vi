# Lua, JavaScript and C# scripts

ScriptHook VI runs mods written in **Lua 5.5**, **JavaScript** (QuickJS-ng 0.18, ES2023+, top-level `await`) and **.NET 10**
(C#, F#, any language that makes a class library). Each language is a plugin (`shvi_lua.asi`, `shvi_js.asi`,
`shvi_dotnet.asi`) that finds scripts in `<shvi>\scripts` and runs every script on its own fiber. The syntax follows the
GTA V habit, so the examples on [rage.tools](https://github.com/ragetools/rage.tools) run with the model hash replaced by
the one of your game. The .NET API borrows the shape of [ScriptHookVDotNet](https://github.com/scripthookvdotnet/scripthookvdotnet).

Story mode only. Stay offline.

## Install

Copy the plugins you want into `<shvi>\plugins` and the scripts into `<shvi>\scripts`:

```
<shvi>\plugins\shvi_lua.asi        Lua      *.lua           or  <name>\main.lua
<shvi>\plugins\shvi_js.asi         JS       *.js, *.mjs     or  <name>\main.js
<shvi>\plugins\shvi_dotnet.asi     .NET     *.dll           or  <name>\<name>.dll
<shvi>\dotnet\                     ScriptHookVI.Net.dll + .runtimeconfig.json (the .NET host needs the .NET 10 runtime)
<shvi>\scripts\                    your scripts
```

A script is started when it appears, restarted when you save it and stopped when you delete it (every second).
`scripts\hot_reload.off` turns that off. `SHVI_SCRIPTS` overrides the folder. Lua and JS also find modules in
the script's own folder (`require "util"`, `import "./util.mjs"`).

## The same example in three languages

```lua
-- Lua
local model = joaat("a_f_x_aa_activewear_casual_mixed_low_00")   -- 0xE674C64F
RequestModel(model)
while not HasModelLoaded(model) do Wait(0) end
local ped = CreatePed(5, model, x, y, z, heading, true, false)
```
```js
// JavaScript
const model = GetHashKey('a_f_x_aa_activewear_casual_mixed_low_00');
RequestModel(model);
while (!HasModelLoaded(model)) await Delay(0);
const ped = CreatePed(5, model, x, y, z, heading, true, false);
```
```csharp
// C#
uint model = (uint)API.GetHashKey("a_f_x_aa_activewear_casual_mixed_low_00");
API.RequestModel(model);
while (!API.HasModelLoaded(model)) Script.Wait(0);
int ped = API.CreatePed(5, model, x, y, z, heading, true, false);
```

Samples: [`samples/scripts`](../samples/scripts), [`samples/dotnet/HelloScript`](../samples/dotnet/HelloScript).

## Natives

Every native of the build's table (2257 with a known signature) is a function. Spell it `SetEntityCoords`,
`SET_ENTITY_COORDS` or `ENTITY.SET_ENTITY_COORDS` (Lua, JS) or `API.SetEntityCoords` (C#). Matching ignores case and
underscores.

| Concept | Lua / JS | C# |
|---|---|---|
| Entity (ped, vehicle, object) | integer handle (the game's 16-byte reference sits in a table) | `int` |
| Vector3 argument | `x, y, z` flat, or one `vec3(x,y,z)` / `[x,y,z]` | flat floats, or a `Vector3` where the wrapper has one |
| Vector3 result | Lua: three results. JS: `[x, y, z]` | `Vector3` |
| Out parameter (`Hash* weapon`) | returned after the result: `local ok, weapon = GetCurrentPedWeapon(ped, 0, false)` | `out uint weapon` |
| Hash | joaat, 32-bit | `uint` |
| Model | see below | `ulong` or `uint` |
| Heading | degrees (the game takes radians; the helpers convert) | degrees |

A native the build does not bind logs once and returns zeros, so a script written for a later build still starts.

### Models

GTA VI keys models by a 64-bit hash (`mm3` of the lower-case name) instead of joaat. `GetHashKey("name")` returns the
joaat you know and records the name; every model native (`RequestModel`, `HasModelLoaded`, `CreatePed` ...) then maps that
32-bit value to the 64-bit key. Ped and vehicle names of the game are known without `GetHashKey`. `GetModelKey("name")`
returns the 64-bit key itself (a BigInt in JS) and a 64-bit value passes through unchanged.

### CreatePed, CreateVehicle, CreateObject

The game has no `CREATE_PED`. These functions call the game's script wrappers (the mechanism of the trainer's spawn menu)
and return the entity handle, or `0` after logging why. They need game build 1794606036. The `isNetwork` and
`bScriptHostPed` arguments are accepted and ignored.

`CreatePed` first asks the core through `ped_create` (ABI 1.12, see [SDK.md](SDK.md)). The core then creates the ped with the
offsets from its own game profile and makes it visible. If the core reports `SHVI_E_UNSUPPORTED` (no profile entry for this
build, or the simulator), `CreatePed` calls the script wrapper as described above. Any other failure returns `0` and goes to the log.

## Other helpers

`Wait(ms)`, `GetGameTimer`, `IsKeyDown(vk)`, `OnKeyDown(vk, fn)`, `OnKeyUp(vk, fn)`, `Notify(text)`, `ShowHelp(text, ms)`,
`ClearHelp()`, `ShowSubtitle(text, ms)`, `GetAllPeds()`, `GetAllVehicles()`, `GetAllObjects()`, `GetAllPickups()`,
`IsNativeAvailable(name)`, `GetGameBuild()`, `Joaat(s)`.

* **Lua**: `Wait` yields, `CreateThread(fn)` starts another coroutine, `vec3`/`vector3` with `+ - *`, `print` goes to `shvi.log`.
  `os.execute`, `io.popen` and `package.loadlib` are removed.
* **JS**: `await Delay(ms)`, `setTick(fn)`, `setTimeout`, `setInterval`, `console.log`. Classic scripts allow top-level `await`;
  `.mjs` files and anything with `import`/`export` are modules. 64-bit values are BigInt.
* **C#**: derive from `Script`. Subscribe to `Tick`, `KeyDown`, `KeyUp` in the constructor, or override `Run()` and call
  `Script.Wait(ms)`. `Game`, `World`, `Ped`, `Vehicle`, `Prop` wrap the common calls.

## The game's code from .NET

`GameCode` and `Memory` (C# only for now) reach what has no native: a game function found by its bytes, called on the
game's script thread or replaced by a method of the script. They sit on the SDK's `game_find`, `game_call` and
`game_hook` (ABI 1.14, see [SDK.md](SDK.md)).

```csharp
public unsafe class PhoneEvents : Script
{
    private static nint _original;
    private static volatile uint _lastEvent;

    [UnmanagedCallersOnly]
    private static long OnPost(nint manager, uint channel, uint* ev)
    {
        if (channel == 0xC44A10D7) _lastEvent = *ev;          // note it: this is a game thread, not the script
        return ((delegate* unmanaged<nint, uint, uint*, long>)_original)(manager, channel, ev);
    }

    protected override void Run()
    {
        nint post = GameCode.Find("41 56 56 57 53 48 83 EC ? 48 8B F1 8B FA", out int matches);
        if (post == 0) { Log($"event post: {matches} matches"); return; }
        _original = GameCode.Hook(post, (nint)(delegate* unmanaged<nint, uint, uint*, long>)&OnPost);
        while (true)
        {
            if (_lastEvent != 0) { Log($"event 0x{_lastEvent:X8}"); _lastEvent = 0; }
            Wait(0);
        }
    }
}
```

| Member | What it does |
|---|---|
| `GameCode.Find(pattern)` / `Find(pattern, out matches)` | The address of `"48 8D 0D ? ? ? ? E8"` in the game's code, 0 unless exactly one place matches. Scan once. |
| `GameCode.Relative(operand, after)` | The target of a `call`, `jmp` or `lea [rip+x]` operand found with a pattern. |
| `GameCode.Call(function, args...)` | Calls a game function on the script thread: up to 12 integer or pointer arguments, integer result. Throws `GameCodeException`. |
| `GameCode.CallInScriptHeap(function, args...)` | The same inside the game's script heap, for functions that create script objects. |
| `GameCode.TryCall(function, out result, out status, args...)` | `Call` without the exception. |
| `GameCode.Hook(target, detour)` / `Unhook(target)` | Runs an `[UnmanagedCallersOnly]` static method in place of a game function; returns the game's own code to call. Removed when the script ends or reloads. |
| `GameCode.ImageBase`, `ImageSize` | The game's mapped executable. |
| `API.Invoke(id, cells...)` | Calls a native by its 64-bit id with raw argument cells, for one that has no name yet. Returns the first result cell. |
| `Memory.Read<T>`, `Write<T>`, `ReadPointer`, `ReadBytes`, `ReadString`, `Alloc`, `AllocString`, `Free` | Game memory at an address. |

A detour runs on the game's threads while the script's own thread is parked: do not call natives, `Wait` or `GameCode`
in it. Store what you saw in a static field and act on it in `Run`. The project needs
`<AllowUnsafeBlocks>true</AllowUnsafeBlocks>`. Everything here depends on one game build: check `Game.Build`.

## How .NET scripts run

A .NET script wants to block in `Wait`, which a fiber cannot do under the CLR. Every script therefore gets a .NET thread, and
only one thing runs at a time: the script thread posts a request (a native, a wait, a spawn) to its fiber on the game thread,
the fiber runs it and replies. A script that does not answer for 10 seconds is dropped. Script assemblies load into a
collectible `AssemblyLoadContext` from memory, so rebuilding does not need the game closed.

## Regenerating

`src/script/natives_sig.inc`, `src/script/model_names.inc` and `runtimes/dotnet/ScriptHookVI.Net/Natives.g.cs` come from the
NativeDB of the build: `node tools/script/gen_sigs.js`. Run it again for a new game build (the PC build will).

## Tests

`ctest -R script` runs the core unit tests (`shvi_script_tests`) and the rage.tools example in every language against the
simulator (`script_lua_rage_example`, `script_js_rage_example`, `script_dotnet_rage_example`).

## The PC build

The runtimes do not depend on the layer: they are ordinary plugins of the core, and the PC build uses the same
`<shvi>\plugins` / `<shvi>\scripts` layout (the `game` install layout). Three things are per game build, and are what a new
build needs:

1. **Native table and signatures.** `node tools/script/gen_sigs.js nativedb/db/<build>` regenerates
   `natives_sig.inc`, `model_names.inc` and `Natives.g.cs`. A native the build does not bind logs once and returns zeros.
2. **Script wrapper offsets** for `CreatePed` / `CreateVehicle` / `CreateObject` (`src/script/compat.cpp`, `kKnownBuild`).
   They are offsets into the game's script program, so on any other build these three functions refuse and log which build
   they know, instead of calling a wrong address. If the PC build's script program turns out to be the same, an empty `scripts\spawn_any_build.on`
   tries the known offsets there. Everything else (every other native, the helpers) works. When the core's game profile supports
   `ped_create` on a build, `CreatePed` works there without these offsets.
3. **Model names**: the 64-bit model keys (`mm3` of the name) are expected to hold; if the PC build changes the hash, change
   `Mm3` in `src/script/hash.h`.

Not tested on a PC build: there is none yet.

## Crash handling

A script that fails is stopped and logged; the game and the other scripts go on. Lua errors, JS exceptions and C# exceptions
are logged with their stack. A hardware fault (a bad pointer in a native, a bug in an interpreter) is caught per script and
logged with the script, the native and `module+offset`. The .NET host runs all managed calls on a thread of its own; if the
runtime stops answering (30 s) it is marked lost, .NET scripts stay off until the game restarts, and Lua and JS go on.
A fault outside any script still goes to `shvi_crash.exe` (reports in `shvi\crashes`).
