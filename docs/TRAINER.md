# Trainer (mod-menu logic)

Updated 2026-11-25. `samples/trainer` is a trainer for GTA VI story mode. It is built on the NativeDB
(`NATIVEDB.md`). It is the menu logic only. It has no D3D12 hook and no renderer of its own. It ran in the
game on 2026-11-25. The script started. The full table bound all 181 features. The calls that the trainer
tried behaved as expected. Most features are only analysed, not yet run.

> This is a research and education project that uses reverse engineering. It shares no
> proprietary files. See [Purpose and rules](../README.md#purpose-and-rules).

## 1. Parts

| File | What |
|---|---|
| `samples/trainer/trainer.hpp` | The logic: 181 features in 9 categories, availability, per-frame holds, menu building. Header-only; game calls only through `shvi/natives_full.hpp` |
| `samples/trainer/trainer_main.cpp` | The plugin (`trainer.asi`): input, the frame loop, the model list file, drawing through `shvi/vi_ui.hpp` |
| `samples/trainer/trainer_data.inc` | Generated: hash literals the shipped scripts pass to natives (weather types, weapons, ammo types, weapon collections, controls), named where a wordlist name hashes to the literal |
| `samples/trainer/trainer_models.hpp`, `trainer_models.inc` | Model names: 1,135 ped and 327 vehicle models with the joaat and the 64-bit key of each name, and the lookup between them (§5, "Model names"). The `.inc` is generated |
| `samples/trainer/trainer_names_objects.txt` | 26,531 object model names, a ready `shvi\trainer_names.txt` |
| `tests/trainer_tests.cpp` | 17 tests against a fake host (ctest `trainer_logic`) |
| `tests/trainer_summary.cpp` | Prints the feature counts below |

Drawing goes through `ui::Backend`. The plugin uses `vi::EngineBackend`. The backend calls `UI_DRAW_RECT` /
`UI_DRAW_TEXT` by name. On the Xbox build the host binds those to its overlay draw list. Another renderer
only has to implement `ui::Backend::Draw`.

## 2. How a feature is gated

Each feature lists the natives it calls. The trainer calls nothing on trust:

1. **Bound?** `Trainer::Refresh()` asks the host for every needed name (`native_exists`, ABI 1.5). A
   feature with a missing native shows dimmed with an `N/A` badge and does nothing. The footer
   names what it needs. The default native table has 43 behaviour-checked names, so only a handful are
   available. Install `nativedb/db/<build>/native_table_full.json` to bind all 181 (seen in game).
2. **Trusted?** The weakest name confidence among its natives decides. A feature is *experimental* when
   that confidence is `guide`, `inferred-medium` or `guide-order-conflict`, or when the code marks an
   argument as a guess (`guess = true`). An experimental feature carries a `LOCKED` badge until you switch
   on "Allow experimental features" in Settings. It then carries an `EXP` badge. A feature blocked for a
   known fault shows `BLOCKED`.
3. **Held.** The trainer re-applies a toggle every frame (`Hold::Frame`) or every `reapplyMs`
   (`Hold::Interval`, default 750 ms), because game scripts set the same state. When you switch it off, the
   trainer applies the off value once.

The host's own rules still apply underneath: story mode only (the online guard), handler id check at bind
time, and SEH around every call.

## 3. Features

`shvi_trainer_summary` output with every native bound:

| Category | Features | Experimental |
|---|---|---|
| Player | 49 | 15 |
| Weapons | 16 | 4 |
| Vehicle | 35 | 6 |
| Spawn | 18 | 6 |
| Teleport | 19 | 1 |
| Time | 9 | 0 |
| Weather | 9 | 1 |
| World | 23 | 2 |
| Misc | 16 | 3 |
| **Total** | **194** | **38** |

Two features are blocked outright: they stay in the menu, are never run, and the label says why. They were
tried in the running game on 2026-12-06 and cannot work (see "Checked in the running game (2026-12-06)"
below): disable special ability, vehicle alarm.

By weakest native: 45 features rest on behaviour-checked names only, 106 on layout-corroborated names,
2 on strictly inferred names, 39 on guide-only or loosely inferred names, and 1 on a name that
contradicts the layout.

- **Player:** invincible, heal, keep health full, restore / keep all vitals, set one vital, max health,
  health recharge, set wanted level, clear wanted, never wanted, max wanted level, disable wanted system,
  everyone ignores player, police ignore player, invisible, opacity, no ragdoll, cannot be damaged, only damaged by player, all
  proofs, infinite stamina, move rate (set / hold), freeze, no gravity (two routes), no collision, launch
  upwards, unlimited breath, jump, activate / disable special ability, auto-walk, accuracy, sweat, put out fire, clean, stop
  action, suicide, change model.
- **Weapons:** infinite clip, refill, keep full, fill clip of best weapon, give weapon collection, give
  one weapon / every listed weapon (async item native), equip weapon, set ammo by type, drop weapon,
  remove all ammo, hide weapons, keep weapons when dead.
- **Vehicle** (the one the player uses): repair, wash, indestructible, auto repair, engine, boost, stop,
  set on wheels, lights, full beam, hazards, interior light, alarm, door locks, open / close / break off
  doors, handbrake, burnout, engine power, top speed limit, steering bias, never fall off, no gravity,
  invisible, burst / fix tyres, mark as owned, launch upwards, put out fire, enter nearest vehicle,
  explode, delete.
  As Jason, enter any car and choose **Vehicle → Personal vehicle → Replace Jason's personal vehicle**.
  The trainer uses the car you are in, regardless of model. Wait for confirmation before saving.
  Replacing the car can remove the previous one from Jason's garage.
- **Spawn:** vehicle / ped / object from a model list or as a copy of the nearest one (or of the player),
  delete nearby peds / vehicles.
- **Teleport** (moves the vehicle when driving): map waypoint (go to / remove), step forward / up / down, nine save
  slots, go to X Y Z (direct, or through the engine's own player teleport that loads the area), heading,
  no-clip along the camera.
- **Time:** hour, minute, ±1 hour, presets, freeze clock, game speed (set / hold), follow system clock.
- **Weather:** type (14 values seen in scripts), hold, random, clear override, rain, wind speed and
  direction.
- **World:** traffic and pedestrian density (ambient peds too), everyone flees, gravity level, clear area, kill / stop nearby pedestrians,
  explode / repair / launch nearby vehicles, explosion ahead, put out fires, no random police / trains /
  boats, pause.
- **Misc:** camera shake (set / stop), clear screen effects, colour filter strength, next radio station,
  log position, log models, log entity counts, status line.

Nearby entities come from the host's pool walk (`world_get_all`), not from a native.

### Features built on natives found in this pass (read in IDA)

| Feature | Native | What the code shows |
|---|---|---|
| Set wanted level | `VI_RAISE_PLAYER_WANTED_LEVEL(ped, level)` (`0x3E91DB0`) | Reaches the only script-side writer of the wanted score and level besides the clear native. It only raises, so the trainer clears first. No effect seen in game yet (below) |
| Vitals | `VI_SET_PED_VITAL`, `VI_GET_PED_VITAL`, `VI_GET_PED_VITAL_MAX` | Six per-ped pools `{current, max}`; lowering one goes through the damage path. The game's own "restore" script sets all six to max, which is what "Restore all vitals" does. Which index is armour is not known |
| Spawn vehicle / ped / object | `VI_CREATE_VEHICLE_ASYNC`, `VI_CREATE_PED_ASYNC`, `VI_CREATE_OBJECT_ASYNC` | Async creators found at the layout positions of `CreateVehicle`, `CreatePed`, `CreateObject`. Blocked: see §5 |
| Give weapon | `VI_GIVE_ITEM_TO_PED_ASYNC` | 48-byte item block as scripts fill it (item hash, count mode, count, reason hash, flag), through a script wrapper the core builds (§5). Checked in game |
| Gravity level | `SET_GRAVITY_LEVEL` | Stores one int in a global; sits where `CommandSetGravityLevel` sorts |
| Police ignore player | `SET_POLICE_IGNORE_PLAYER` (`0x3E90FF0`) | Flag 6 of the script-owned ped flag set; freeze = 0, invincible = 1, collision = 2, visible = 3, everyone ignores = 7 use the same two functions |

### Checked in the running game (2026-11-25)

| Feature or native | What the run showed |
|---|---|
| Status line (`PLAYER_PED_ID`, `GET_ENTITY_COORDS`, heading, speed) | Real position, updated as the game moved the player |
| Set hour (`SET_CLOCK_TIME`) | Clock read 08:00 before, 09:00 after |
| Max health (`SET_PED_MAX_HEALTH`, `SET_ENTITY_HEALTH`) | 130/130 → 200/200 |
| Max wanted level (`SET_MAX_WANTED_LEVEL`, `GET_MAX_WANTED_LEVEL`) | 6 → 3 → 5 |
| Step up / down (`SET_ENTITY_COORDS`) | z moved by the 5 m asked for |
| Heal, invincible on / off, clear wanted | Called without fault; no read-back that would show a change (health was already full, wanted 0) |
| Entity counts (`world_get_all`) | 30 peds, 146 vehicles, 4,290 objects |
| Probe getters | Mutually consistent |
| Heading (`SET_ENTITY_HEADING`) | Not confirmed by read-back (the intro keeps moving the player). Both natives are radians in the code, so the trainer converts from degrees |
| Set wanted level (`VI_RAISE_PLAYER_WANTED_LEVEL`) | Called with 2 and 3: the level still read 0 up to 30 s later, during the intro. Not confirmed; the feature is experimental |
| Restore vitals | The six vitals read -1 (none) for the intro ped, so nothing to restore there. Not confirmed |

`shvi\trainer_autorun.txt` drives such a run without a keyboard. It holds one step per line,
`<seconds> <feature id> [on|off|number]`, counted from the first frame with a player ped. `misc.probe`
logs what the getters return.

### Checked in the running game (2026-12-06)

One pass over every category, in free roam as Lucia (Xbox Series build 1.0.2.1 under Larp). Each feature was run
from `shvi\trainer_cmd.txt` and checked with a getter, a position, a screenshot or an entity count.

**Fixed in this pass**

| Feature | What was wrong | Fix |
|---|---|---|
| Any native that faults | The handler holds the game's native lock when it faults, so every later native call hung | The core reads the lock from the handlers' code and releases it after a fault (`vi_native_lock.h`) |
| Spawn ped, clone, ped copy | Created nothing when the tick's script could not own entities | The core puts the call off (`SHVI_E_NOT_READY`) and asks for a tick that follows such a script; the trainer tries again |
| Delete vehicle, delete nearby / spawned peds and vehicles | `DELETE_PED` / `DELETE_VEHICLE` delete only what the calling script owns: nothing went | They run on an owner tick (ABI 1.9 `script_owner_tick`) after `SET_ENTITY_AS_MISSION_ENTITY`. 19 of 19 vehicles gone |
| Pause clock | `PAUSE_CLOCK` faulted without an owning script | Runs on an owner tick |
| Free camera | `CREATE_CAMERA` faulted for the same reason | Camera made and destroyed on an owner tick. The view moves, the field of view changes, and it returns on off |
| Engine teleport (streamed) | With all six flags false the player fell under the map | Flags `(1,1,1,0,0,1)`, as most game scripts pass. Lands on the ground at the point |
| Auto-walk | Walked towards heading 0 | Passes the ped's own heading. About 4.7 m in 5 s |
| Log current character | Printed a hash | Prints the name (`player_lucia`) |
| Move rate | Range went past what the engine accepts | Range 0.2 to 1.15 |
| Top speed limit | `SET_VEHICLE_MAX_SPEED` left a car at 19.9 m/s with a limit of 5 | Uses `SET_ENTITY_MAX_SPEED`: 4.98 m/s with a limit of 5 |
| Pause game | `SET_GAME_PAUSED` stops the scripts the trainer runs on, so nothing could switch it off | Freezes the world with `SET_TIME_SCALE(0)`; scripts keep running. The game timer stood still while on |
| Launch upwards | Velocity and forces on the player's ped on foot are overridden (0.8 m at most) | Raises the player with `SET_ENTITY_COORDS` every frame at 12 m/s less gravity: 2.95 m to 10.64 m, then the fall (health 200 to 184) |
| Fill clip | `SET_AMMO_IN_CLIP` takes a pointer to a 16-byte inventory id, not a weapon hash: it faulted | Takes the id from `GET_BEST_PED_SHORTARM_GUID`. Clip 9 to 10 |
| Special ability charge / keep charged | The amount did not change | `VI_CHARGE_SPECIAL_ABILITY` needs its fourth argument true: 10 to 20 (20 is full) |
| Steering bias | Set once, it was gone the next frame | Applied every frame while not 0 |
| Any repeated `SET_ENTITY_COORDS` (teleports, launch, no-clip) | The native waits with no time limit for the entity's update jobs (`0x14542C600`). On a plugin tick a pending job does not finish while the tick waits: the thread stayed in `WaitForSingleObject` and the game's watchdog ended the game 30 s later. About one teleport in fifty, and no-clip within seconds | The core looks at the entity's jobs first and leaves the call out while one is pending, keeps the move and makes it at the start of a later tick (dropped after 3 s; the log counts them). No hang since. Checked with the test switch `shvi\move_putoff_test.txt` (N = put the next N moves off first): 20 teleports were all put off and all made on later ticks |
| Teleports, launch upwards, no-clip | `SET_ENTITY_COORDS` with its first flag false ends the ped's tasks on each call. Repeated quickly, that faulted inside the game's task teardown (`0x143652E11`) and the game ended in its own update of the same tasks: at the third launch, seconds into a second no-clip session, and at the tenth teleport of two a second | Every move passes the first flag true (keep tasks). 90 teleports at two a second, 18 launches and 15 no-clip sessions without a fault |
| Give weapon, give every listed weapon | Blocked: the native needs a task type of a script program, and the block's count mode held the count | The host's native task call (ABI 1.9) runs it from a script wrapper with the game's own Task type (§5), and the block is filled as scripts fill it: 3 to 12 listed weapons |
| Switch to the other story character (new) | No feature; story characters by hash have no handle in free roam | The game's own wrapper `native.func_029143` (character hash, cancellation token, flags 0, 1, 0) started through a script call: Lucia to Jason and back on 2026-12-07, the character hash changed each time |
| Burnout | Blocked: `SET_VEHICLE_BURNOUT` only sets a script flag | The toggle now holds the car where it stands every frame (`SET_ENTITY_VELOCITY` 0): with the throttle down the driven tyres spin and smoke. 9 s of full throttle moved the car 1.3 m; switched off, it drove away (2026-12-07) |
| Max health | Blocked: stays at 200 | The engine only raises the maximum and stops at 200. Jason starts at 180: the feature is now "Raise max health to 200 and heal" (180 to 200 seen) |
| Jump | The game has no free jump: the pad buttons, `TASK_JUMP` and a forced jump input all left `IS_PED_JUMPING` at 0 with no height change | A small launch: the player is raised frame by frame and falls back. Three hops from 3.14 m to about 4.5 m and back within a second, health unchanged |
| Gravity | `SET_GRAVITY_LEVEL` writes one global that nothing in the code reads: a car dropped from 24 m fell the same at level 0 and 3 | Now "Gravity for vehicles nearby" (normal / none), through `SET_VEHICLE_GRAVITY` on every vehicle within 150 m and the player's own. A launched car came back down in 1.6 s at normal; at none it rose to 5.99 m and stayed. Back at normal, a vehicle at rest in the air comes down when it next moves |
| Bring the second character, teleport to the second character | Read as "nothing to act on" earlier | The second character's ped does exist in free roam (`VI_GET_SECONDARY_PLAYER_PED`). Brought 6 m ahead of the player; the teleport then put the player 1 m from that point |
| Refill ammo, keep ammo full | `_REFILL_AMMO_IN_CURRENT_PED_WEAPON` left the reserve where it was (296 of 300 after four shots) | Also raises every listed ammo type with `SET_PED_AMMO_BY_TYPE`, which stops at the type's maximum: 292 to 300 |
| Set ammo | Read as "no effect" earlier the same day | The counts were already at their maximum. Below it, 296 to 300. It never lowers |
| Rain, wind | `SET_RAIN` and `SET_WIND_SPEED` change nothing the getters show, set once or every frame | They pick the weather that has the level: rain 0 / 0.45 / 1.0 and wind 1.5 / 9.0 / 28.3 m/s for SUNNY / THUNDERSTORM / HURRICANE |
| Engine power boost | `SET_VEHICLE_CHEAT_POWER_INCREASE` changed nothing | `MODIFY_VEHICLE_TOP_SPEED` (percent): about 19 m/s after 5 s of full throttle at 0, 37 m/s after 3.2 s at 100, and back to standard at 0 |
| Entity lists (`world_get_all`) | Every call made new script references; the pool of 1,850 ran out and the game stopped (three crashes) | Looks up existing references first and keeps a quarter of the pool free; entries past that are null |

**Confirmed working**

- Player: wanted level set / clear / "disable wanted system" (stays 0 while on, 2 when off), heading (degrees in, radians read back).
- Time: pause, scale, hold scale, sync, set hour. Weather: type, random, clear.
- Vehicle: warp into nearest, boost, stop, launch, locks, open / close doors, burst / fix tyres, invisible, repair, auto-repair, invincible, no gravity, explode, delete (the driver was on foot afterwards).
- Spawn: vehicle by name and by copy, ped by name and by copy, object copy, clone, collect vehicle models, delete spawned.
- Teleport: forward, up, save / load, go to coordinates, map waypoint (go to / remove; the waypoint was set on the map with the pad).
- Vehicle, later the same day: engine off / on (off delays the start by about 1 s), steering bias.
- World: kill nearby peds (health 150 to 0), explode and repair nearby vehicles (engine health 1.0, 0, 0.99), launch nearby vehicles (parked ones rise 13 m in 0.6 s; traffic driving on a road ignores it), clear area (144 to 104 peds), density at 0 for 20 s (431 to 344 vehicles, 144 to 95 peds).
- Misc: colour filter (screenshot), free camera, probe, counts.
- Weapons: equip, collections, drop.

**Blocked (never run; the label gives the reason)**

| Feature | What the run showed |
|---|---|
| Max health | Stays at 200 with 150 or 300 asked, and with 400 through `SET_ENTITY_MAX_HEALTH`. As Jason (2026-12-07): 180 at start, 400 asked gave 200, 150 asked left 200. So it is a raise to 200 only |
| Disable special ability | `IS_SPECIAL_ABILITY_ENABLED` stayed 1. The meter cannot be emptied either: reset leaves it at 10 of 20 and a negative charge changes nothing |
| Burnout | The native under this name only sets bit 26 of the vehicle's script flags. The car drove off as usual and `IS_VEHICLE_IN_BURNOUT` stayed 0, also with throttle and brake held. `TASK_VEHICLE_TEMP_ACTION` 23 and 30 on the player's car did not start one either |
| Vehicle alarm | The native under this name sets a generic flag of the vehicle; `IS_VEHICLE_ALARM_ACTIVATED` stayed 0. `START_VEHICLE_ALARM` is not bound in this build |

**Ran without fault, no effect seen (experimental)**

| Feature | What the run showed |
|---|---|
| Remove all ammo, lowering with set ammo | No count went down. The engine takes items away only from an inventory of kind `0xC0000001` or a mission inventory (`0xBFFFFFFA`..`C`); its check (`0x1404DD0A0`) refuses every other kind, whatever the reason key. Lucia's inventory is kind `0xC0000002` and Jason's `0xC0000003` (read in the running game: the check answers 0 for all four keys), so neither can lose ammo in free roam (Jason: 300 and 100 stayed). Remove all ammo did empty the pistol on 2026-11-26, in the intro. Vitals read -1 for Jason too |
| Restore / keep vitals, set one vital | `VI_GET_PED_VITAL` and `VI_GET_PED_VITAL_MAX` answer -1 for all six indices in free roam (read again after setting each to half): this ped has no vitals, so there is nothing to set |
| Story characters by hash (spawn, list, bring) | 0 of 22 story characters have a handle in free roam: the game registers their definitions only at certain points of the story |
| No-clip | Holds the entity with gravity and collision off and moves it along the camera with the stick or W/S (120 m in 12 s each way). Fifteen sessions with launches between them ran without a fault once the move kept the ped's tasks (above). It stays experimental: it was tested only on this build under the emulator at 17 to 28 frames a second, and it moves only forward and back along the camera |

Ran without fault, effect not read back: vehicle lights, full beam, hazards, interior light, handbrake, seatbelt,
clean, extinguish, own, break doors, flip;
camera shake; next radio station; flee; no cops / trains / boats; put out fires; explosion ahead (no damage at the
default distance). "Replace Jason's personal vehicle" refused as Lucia, as it should (it was checked as
Jason in an earlier pass).

Two things to know when testing:

- Equipping a weapon once brought up the game's "autosave failed" dialog, which pauses the game (`GET_GAME_TIMER`
  stops). Anything run after that reads as "no effect". Read the timer before and after a batch.
- Two crashes with no cause found, neither repeated on replay: one 60 ms after no-clip on (after deleting ambient
  entities and one under-the-map teleport), one 30 ms after a teleport up in a motorbike that had been boosted into
  a wall with a speed limit set.
- "Enter nearest vehicle" faulted once in `SET_PED_INTO_VEHICLE` (the nearest vehicle was a motorbike lying on its
  side); the game went on. A boost on a motorbike throws the rider off.
- The trainer's command file answers "refused" for an experimental feature unless `settings.experimental on`
  came first; read the answer before reading the effect.
- A parked vehicle that is launched stops being the nearest one: read it back by its own handle.
- Ammo counts belong to an ammo type, and the held weapon's type is not always the obvious one (the handgun here
  uses `AMMO_SMG`, 0x6C7D23B8). `_GET_CURRENT_AMMO_TYPE_FROM_GUID` with the id from `GET_BEST_PED_SHORTARM_GUID`
  gives it.
- `SET_ENTITY_COORDS` puts the entity's base at the point; `GET_ENTITY_COORDS` returns its centre (about 1 m
  higher for a ped, 0.7 m for a car). Setting what was just read lifts the entity each time.
- `SET_TIME_SCALE(0)` freezes the world and scripts keep running; `SET_GAME_PAUSED` stops scripts too.

## 4. Against the GTA V NativeTrainer

`../ScriptHookV/SDK/samples/NativeTrainer` (and `ImguiTrainer`) is the reference feature list.
`analysis/nativedb/ref_trainer_gap.py` compares the 194 natives those two call with the VI database. This
trainer uses 46 of them under the same name. The database names 32 more. 43 exist only as unconfirmed
candidates. 73 have no counterpart; many of those are GTA V's text drawing and DLC queries.

| NativeTrainer entry | Here | How |
|---|---|---|
| Fix player, invincible | ✅ | `SET_ENTITY_HEALTH`, `SET_ENTITY_INVINCIBLE` (behaviour-checked) |
| Wanted up / down, never wanted | ◐ | Clear and never wanted; "Set wanted level" is experimental (no effect seen in game yet) |
| Police ignored | ✅ | `SET_POLICE_IGNORE_PLAYER`, found by behaviour: it sets flag 6 of the same script-owned flag set in which "everyone ignores" is flag 7 and invincible is flag 1 |
| Fast run, fast swim | ◐ | Move rate (`SET_PED_MOVE_RATE_OVERRIDE`). The matcher's candidates for the player multipliers were read in IDA and are per-viewport angle setters, not multipliers |
| Super jump | ◐ | "Jump" (`TASK_JUMP`) and "Launch upwards" (velocity); no jump-height native |
| Unlimited ability, noiseless | ◐ / ❌ | Activate / disable special ability (guide names, experimental); no meter-fill or noise native identified |
| Add cash | ❌ | `SET_PED_MONEY` exists but only sets the cash a ped carries as loot (a u16 on a ped component), not the player's balance |
| Skin changer, reset skin | ◐ | Change player model (experimental); no component-variation natives identified |
| Teleport (marker, places) | ◐ | Waypoint, slots, coordinates, steps, no-clip; no named place list for the VI map |
| Get all weapons | ◐ | Give weapon collection (guide name, experimental). Giving single weapons is blocked (§5) |
| No reload | ✅ | `SET_PED_INFINITE_AMMO_CLIP` |
| Fire / explosive ammo, explosive melee, vehicle rockets | ❌ | No such natives identified; "Explosion ahead" exists |
| Car spawner | ✅ | "Spawn vehicle" (listed model, or a copy of the current or nearest one), through a script wrapper the core builds (§5). Peds and objects spawn through the game's own wrappers |
| Wrap in spawned | ◐ | Not automatic; "Enter nearest vehicle" after the spawn |
| Paint random, mods | ❌ | Checked: no native in the `SetVehicleColour…` layout bracket takes colour values; none found elsewhere |
| Fix, seat belt, invincible, strong wheels, speed boost | ✅ | Repair, never fall off, indestructible, boost |
| Moon gravity | ◐ | Gravity level (experimental) |
| Random cops / trains / boats | ✅ | Same natives |
| Garbage trucks | ❌ | Candidate only |
| Hour forward / backward, clock paused, sync with system | ✅ | Same natives, plus presets and game speed |
| Weather types, wind, set persist | ✅ / ◐ | `SET_WEATHER_TYPE` (behaviour-checked); the flag arguments are a guess; 5 of 14 type names known |
| Next radio track | ✅ | `SKIP_RADIO_FORWARD` |
| Hide HUD | ❌ | Searched the named set for HUD, radar, minimap, letterbox and UI families: only minimap fog-of-war, blips and world-to-screen natives exist. The UI is driven by data binding, not by hide/show natives |

Beyond the reference: vitals, stamina, opacity, proofs, density sliders, nearby-entity actions, door and
light controls, tyres, save slots, no-clip, game speed, screen-effect reset.

## 5. The async natives (spawn, give weapon)

GTA VI creates entities and gives items through natives that return a task (`NATIVEDB.md` §7). They
build the task first, from their last argument: a token for `Task<T>` in the calling script program's
type space. A plugin is not a script program, so the trainer tried the engine's built-in types instead.
The trainer ran both in the game on 2026-11-25. Both failed:

| Token | Type | What happened |
|---|---|---|
| `0x8000002F` | `System.Threading.Tasks.Task`1` (run 8) | The item-give native returned a task object. Seconds later the garbage collector crashed on it: an object of the open generic type has no runtime type behind its header |
| `0x8000002E` | `System.Threading.Tasks.Task` (run 9) | The native faulted inside task setup (caught), returned nothing, and the game exited shortly after |

The runs did confirm two things: a current script thread is present when the trainer ticks (the trainer
needed no thread context setting), and the item-give native accepts the block the trainer builds.

**The script-wrapper route** (runs 10–15). The hook gained `script_function_call` (ABI 1.6). The
trainer calls the game's own wrappers in module `native` (`func_018247` creates a ped, `func_01BE38` an
object). These wrappers pass a valid `Task<T>` themselves. The runs showed this:

| Run | Arguments | Result |
|---|---|---|
| 10 | flags zero | Nothing ran: the thread was still marked "returned", so the VM exited at once. Fixed in the hook |
| 11, 12 | flags zero | The wrapper ran and returned a real task; the game kept running. No ped appeared within 30 s |
| 13, 14 | the flags a shipped script sets (the third flag and the one after the int = 1) | The engine faulted in its pooled-object allocator (`0x1406728F0`): the per-thread table it registers new objects in (script heap `+0x17D8`) is not valid on the worker thread at tick time. The game died in run 13 and survived in run 14 |
| 15 | same, with the engine's script scope entered first (`thread_context.txt` = `scope`) | Crashed at the first tick in the hook's own scope code, which read script-instance pointers from thread storage without checking them. That read is now guarded; the mode is fail-safe but not shown to work |

| 16 | same flags, with the tick moved to just before the game's own script call (inside the engine's scope) | Ordinary natives worked the same; ped creation faulted at the same allocator spot. So scope timing is not the cause. Reverted |

| 17 | same flags, call made under script heap 1 | The call succeeded (status 0, a task came back). The game crashed 3 s later on another thread, in code walking heap 1's pool table |
| 18–21 | same, under script heap 2 | The call succeeds and the game keeps running. No ped appears within 90 s. The task is a live object at return and is zeroed by the next tick, about 30 ms later |
| 22 | same, with the 16-bit count at task `+0x10` raised by one | No difference: zeroed by the next tick |

**What the fault was.** The engine has three script heaps. Each pooled script type has a region in the
pool table of heaps 1 and 2, and none in heap 0. (The `Task<T>` the async natives build is one such type.)
A game script call arrives under heap 0, 1 or 2, depending on the script. The worker thread our tick lands
on was under heap 0 every time, so the task allocation indexed past heap 0's table. The hook now reads the
heaps. With `shvi\script_heap.txt` (`auto`, `0`, `1` or `2`), it enters a heap around
`script_function_call` with the engine's own enter and leave functions. This is fixed-address code for
this build only.

**What is still wrong.** A pooled object records the id of the script instance that created it (header
`+0x08`). The task we get back is freed almost at once. Nothing in the owning script refers to it, so
the script runtime reclaims it. The engine's request keeps only a handle to it. In a shipped script the
calling function's state object stores the task, and the script's own stack keeps that object alive. A
plugin has no such place. So the remaining problem is no longer the call but the lifetime of its result.
There are two routes: a script context of our own (a script program the game runs for us), or a direct
call to the engine function that builds the ped once the request is ready.

**Solved for peds and objects (2026-11-26).** There were two separate faults. We found both in the code and confirmed both in game:

1. *The task was weakly held.* Each script heap has GC handle tables 64 bytes apart from `+5512`
   (`+5520` slots as `object | count << 56`, `+5536` in-use bitmap, `+5552` cleared on allocation). A handle id
   is `0x80000000 | heap << 28 | slot << 4 | table`. The async natives register their task in **table 0,
   which is weak** (`0x14192D3C0`). So the runtime reclaims it once no script refers to it, and the request dies
   with it. **Table 2 is strong**: the engine uses it to hold script objects from C++. Its own helper
   `0x14381A110(holder[4], object)` enters heap 2, allocates a table-2 handle, and registers it with the current
   script instance. `0x14205D410(holder)` releases it. The hook exposes the pair as **ABI 1.7
   `script_object_pin` / `script_object_unpin`**. The trainer pins each creation task until it reads the result.
   (Run 58 had rewritten the top byte of a table-0 slot. That byte is a count, not a type, so it changed
   nothing.)
2. *The model was truncated.* GTA VI model keys are **64 bits** (the player's is `0x6B13B6B43F959856`; neither
   half is the name's joaat, which the model info keeps at `+0x68`). The generated wrappers type models as a 32-bit `Hash`, so every model the
   trainer passed had lost its high half. With the 32-bit key the creation fails its model check
   (`0x1400BF810`, type at `+153 & 7` must be 6), and `0x14115B2F0` returns an already-completed task (status 5)
   with no entity: exactly the "task never changes" of runs 18-22. The trainer now reads models with the full
   cell (`ModelOf`), and model lists accept `0x` + 16 hex digits.

With both faults fixed, ped creation through `native.func_018247` and object creation through `native.func_01BE38`
complete in about 200 ms (task status 3, then 5 with the entity reference at `+0x28`). The entity is
1 m from the requested point. Five spawn features are unblocked. The engine can also refuse a creation when the
script thread the tick borrowed has no instance that may own entities (`0x144F61E80` returns 0). The trainer
then sees the task complete at once with no entity, and retries on later ticks. The core logs the gates of the first
calls ("ped creation gates", "owner check"). The hook now runs `script_function_call` under heap 2 by default
on this build (`shvi\script_heap.txt` = `auto`, `0`-`2` or `off` overrides).

**Single-weapon give (2026-12-06).** Called directly with a built-in task type it crashed in runs 8 and 9, and
module `native` has no wrapper for `VI_GIVE_ITEM_TO_PED_ASYNC` (`0x4A87F20`, 10 cells: ped, the 48-byte block,
cancellation token, task type). But that module's type table does hold the task type the game's own callers
pass (token `0x8C4`, the same type hash as in `lib_C3607FD5`). The trainer passes that type hash
(`0x8DD851918FCDCCA4`) to the host's `script_native_task` (ABI 1.9), which builds the wrapper: enter with 9
arguments, push them, push type `0x8C4`, call the native, return. The trainer pins the returned task for 5 s.

The block, as the engine reads it (`0x14192DA80`): item hash `+0x10`, count mode `+0x18` (0 = count times the
item's standard amount, 1 = count as given, 2 = the engine's own amount), count `+0x1C`, reason hash `+0x24`,
flag `+0x28`. The trainer first filled the mode with the count and the count with -1; scripts pass mode 2 and
count -1, and so does the trainer now for an amount of 1.

In game: `HAS_PED_GOT_WEAPON` for `0x9B877501` went from 0 to 1 after "Give the weapon selected above", and
"Give every listed weapon" took the player from 3 to 12 listed weapons. The engine refuses some hashes at once
(the task comes back already complete, state 5; an accepted one is in state 3): 10 of the 22 hashes first
listed, among them the three the player already had. The log says "accepted" or "refused at once" for each.

**Vehicle spawning.** We found no script wrapper for
`VI_CREATE_VEHICLE_ASYNC` (`0x4A80260`, 14 cells), so the core builds one. It copies the ped wrapper of
program `0x48391B87` (`kPedOffset 0x18247`, 35 bytes, checked byte for byte), re-encodes two operands (the
closed task type `0xAFA` and the vehicle native), and calls it through `script_function_call` with the
sentinel offset `0xFFFFFF01`. The core does not change the game's code. The wrapper goes in a page allocated
within 4 GiB after the code. Under VIctory the guest window is fully reserved (no `MEM_FREE` page), so the
core falls back to the zero tail of the committed read-write view that ends the program (after its import
table, at least 4 KiB from its last byte), checked again on every call. The core accepts only build
`1794606036`, program `0x48391B87`, 13 arguments and 1 return. Anything else returns `SHVI_E_UNSUPPORTED`
without calling a native. Confirmed in game (2026-11-27): "Spawn vehicle" and "Spawn a copy of the nearest
vehicle" create the vehicle at the requested point. The features were first behind an environment variable
(`SHVI_EXPERIMENTAL_VEHICLE=1`) and showed as blocked without it; the switch is gone and they are ordinary
menu items. Like peds and objects, a vehicle request that the engine refuses at once (task complete with no
entity) is repeated on later ticks, up to 30 times.

**Model names (2026-12-06).** A model has two hashes of the same lower-cased name. The joaat (32 bits) is what
a script writer knows it by, and the model info keeps it at `+0x68`. The key (64 bits, the low half of
MurmurHash3_x64_128) is what the creation natives take. Neither gives the other, so the trainer goes through
the name: `trainer_models.inc` lists 1,135 ped and 327 vehicle models as `{joaat, key, name, display name,
group}`. The names come from [ragetools/vi-data](https://github.com/ragetools/vi-data) (`peds.json`,
`vehicles.json`, commit `83e3ab2`) and from `nativedb/db/1794606036/names/ped_models.tsv`.
`tools/entity_names/gen_trainer_models.py` writes the table. The 327 vehicle names hash to exactly the 327 keys
of the game's vehicle model table (we had names for 197 of them before). 863 of the ped names are in our own ped table; the other 272 come from vi-data only and are not checked against the game.

With the table, a plugin spawns by joaat the way a GTA V script does:

```cpp
std::uint32_t model = 0xD7C0CDFF;  // cs_mandy
t.SpawnPedNearby(model);           // also SpawnVehicleNearby, SpawnObjectNearby
t.SpawnNearby("spawn.ped", "cs_mandy");  // or by text: a name, a joaat or a 64-bit key
```

The call finds the name, takes its key (`0x95460BFDB3907738`) and sends the same request as the menu (script
wrapper, pinned task, retries; the feature's gating applies). An unknown joaat is refused and logged. The
rest of the spawner uses the names too:

- **Menu.** Spawn → "Peds by name" (one page per name prefix) and "Vehicles by name" (one page per vehicle
  class, with the display name). Selecting a row spawns the model; the footer shows its name and joaat.
- **Model list** (`shvi\trainer_models.txt`). A line may be a name (`cs_mandy`: the key is computed, so any
  correct name works, listed or not), the joaat of a known name (`0xD7C0CDFF`), the key (`0x` + 16 hex
  digits), or `name  0xKEY`. `samples/trainer/trainer_models_vehicles.txt` is a ready list of all vehicles.
- **Name list** (`shvi\trainer_names.txt`, optional). One model name per line. These models are then known by
  name and by joaat as well. `samples/trainer/trainer_names_objects.txt` holds the 26,531 object names of
  vi-data's `objects.json`. They are not compiled in: the PS5 image has no room for them.
- **Command and autorun files.** `spawn.ped cs_mandy`, `spawn.ped 0xD7C0CDFF`, `spawn.vehicle sultan`,
  `spawn.object a_td_dcdoor_double_frame`.
- **Log.** Spawn lines name the model: `cs_mandy (0x95460BFDB3907738)`.

**Vehicle classes.** The "Vehicle class" row filters the "Model" row. A line `CLASS - Name  0xKEY` of
`trainer_models.txt` is shown as `Name` under `CLASS`; a known vehicle without a prefix is listed under its
own class.

**Vehicle pictures** (optional). Put pictures in `shvi\previews\`, one per model, named after the model:
`banshee.jpg`, `sultan.png`. While the cursor is on the "Model" row or on a row of "Vehicles by name", the
trainer shows the picture of that vehicle left of the menu. 640x360 is enough. A model without a picture shows
none. The repository ships no pictures: they would be made from game files.

"Add nearby vehicle models to the list" (Spawn page) adds the model of every vehicle within 150 m that is not
listed yet, and appends it to `shvi\trainer_models.txt` as `name  0xKEY`.

Not run in game yet: this change was built and tested against the fake host only (ctest `trainer_logic`).

What is known and reusable: the call path works. The ped native's cells are model, position (2), heading,
three flags, one unused cell, a 12-byte block (2 cells), a flag, a pointer, and an int. A finished task holds
the 16-byte entity reference at `+0x28`.

**A ped without spawning.** The second story character's ped always exists, parked off-world
(`VI_GET_SECONDARY_PLAYER_PED`, run 23). "Bring the second character here" (Player) moves it in front of the
player with `SET_ENTITY_COORDS`. Run 24 read it back 6 m ahead and still there 22 s later. "Teleport to the
second character" (Teleport) refuses while the ped is parked.

**Special ability.** We read four natives from the code (`NATIVEDB.md`, `reviews.json`): an amount
getter, a charge, a reset, and a per-part fill. The trainer has "Charge special ability", "Keep special
ability charged" and "Reset special ability", all experimental. Run 27 could not judge them, because the
game had both abilities disabled at that point.

**Story characters.** Spawn page: "Story character" (22 character hashes from the scripts; `player_jason`,
`player_lucia` and `chester` are named), "Spawn that story character here", "Log which story characters are
available", "Log / Bring / Despawn the spawned character". They use the synchronous persistent-character
natives (`_CREATE_PERSISTENT_CHARACTER`, `_FORCE_SPAWN_PERSCHAR`, `_GET_PERSCHAR_PED_INDEX`, guide names).
Run 39 confirmed the path for `player_jason`. A character is available only while the game has its
definition loaded. The others return no handle.

**Weapons without the async native.** "Give weapon collection" and "Give the largest weapon collection"
(Weapons page) use the synchronous `_GIVE_WEAPON_COLLECTION_TO_PED`. Confirmed in game (runs 47 and 50).
A collection replaces what the ped carries, so this route cannot add weapons one by one. Single-weapon
give does that (§5).

## 5a. VI-Patch, with natives (2026-12-06)

[ZiZc3/VI-Patch](https://github.com/ZiZc3/VI-Patch) (commit `c6f5ac2`) is a set of patches for the PS5 build:
machine code written over the game's code, plus code caves. A patch can be done with natives only where a
native reaches the same state. We read every patch and moved the ones that have such a native into the
trainer. They work on every platform the hook runs on, but they are **not run in game yet**: built and tested
against the fake host only. All but the weather ones are experimental (assumed argument forms).

| VI-Patch | Trainer | How, and what differs |
|---|---|---|
| Mandy / Vicky replaces Lucia | Player → "Play as Mandy / Vicky / Lucia" | The patch writes the model key `0x95460BFDB3907738` / `0x63073D1EE4A0783A` over Lucia's `0x6B13B6B43F959856`. Those are `cs_mandy`, `cs_vicki` and `player_story000_00` in our name table. The trainer passes the same key to `SET_PLAYER_MODEL`. Model only: the patch also re-dresses the ped after a load, the trainer does not |
| Color filter | Misc → "Colour filter", "Colour filter strength", "Keep colour filter" | The patch writes the game's timecycle override slot. Its seven game presets are timecycle modifiers, named in vi-data's `timecycles.json` (Vice Neon = `MISSION_Prolgue_intro19`, Night Vision = `EquipmentNightVision_Dark`, ...). The trainer sets them with `SET_TRANSITION_TIMECYCLE_MODIFIER`. The patch's own four looks (Mexico, Bleach, Cold Blue, Matrix) are parameter lists written into game memory: not possible with a native |
| Freecam | Misc → "Free camera", speed, field of view | The patch overwrites the camera frame in a code hook and hides the pad from the game. The trainer makes a script camera (`CREATE_CAMERA` with `default_scripted_camera`, `RENDER_SCRIPT_CAMS`), moves it with the look and move controls (and W/S), and freezes the player |
| Third person FOV | Free camera field of view only | No native sets the gameplay camera's field of view; `SET_CAM_FOV` works on script cameras |
| No Camera Shake | Misc → "No camera shake" | `STOP_GAMEPLAY_CAM_SHAKING` every frame. The patch returns from the shake functions, so it also covers shakes this native does not stop |
| Weather fix | Weather → named types, "Weather cycle" | The patch repairs the game's season logic in code. The trainer cannot; it offers every weather type by name (all 14 script-set hashes now have one, and 10 more base types such as `RAIN` and `THUNDER` are listed) and a timer that sets a random weather |

Not possible with natives (no native reaches that state; these stay code patches):

| VI-Patch | Why |
|---|---|
| Unlock FPS, 60 FPS, 40 FPS, 120 Hz, 1080p, 720p, PS5 Pro presets, Ultrawide | Frame pacing, render resolution and projection are engine code and settings |
| No Motion Blur, No Bloom, No Vignette, No Dark Edges, No depth of field, No lens flare | Post-processing code. The blur and depth-of-field natives we have take a script camera, so they only apply to the free camera |
| First person | No native in the database switches the view mode (`IS_FIRST_PERSON_CAMERA_ACTIVE` only reads it) |
| No clothing | The outfit natives (`_SET_PERSCHAR_OUTFIT`, `VI_REQUEST_PED_OUTFIT_ASYNC`) are not understood yet; the patch works on item sets from code |
| Gore dead bodies, Dismemberment | Damage thresholds inside the damage code |
| Gyro aim, Custom radio, Unlock hidden settings | Pad sensor input, an audio stream and menu rows the scripts never see |
| Skip intro logos, Close game fix, Uncensored | Boot, shutdown and region code |

## 6. What is still missing, and why

| Wanted | State |
|---|---|
| Vehicle colours, mods, plates, extras | Looked for: the natives sorted where `SetVehicleColour…` would be all take `(Vehicle, BOOL)`. No colour or mod setter found by signature anywhere in the vehicle code regions |
| Armour as its own value | Not a separate native. Either one of the six vitals or not present in this build |
| Single-weapon give | Works (§5) through a wrapper the core builds; the engine refuses some item hashes at once |
| Explosive / fire ammo, super jump, abilities, cash, HUD toggles | No native identified |
| Display names for weapons and models | Ped and vehicle models have names, and vehicles have display names (§5, "Model names"). Object names come from a list file. Weapons: only hashes that scripts pass as literals are known, and none of them is a weapon name of vi-data's `weapons.json` |

## 7. Assumptions to check on first run

- Argument meanings where VI added parameters: `SET_ENTITY_COORDS` flags (`false ×4, -1.0f` as most
  scripts pass), `SET_WEATHER_TYPE` flags, `SET_VEHICLE_ON_GROUND_PROPERLY`, `SET_ENTITY_COLLISION`.
- `DELETE_VEHICLE` / `DELETE_PED` take a script reference. The trainer passes the address of a 16-byte
  reference. Checked 2026-12-06: they delete only what the calling script owns, so they run on an owner tick.
- `SET_MAX_WANTED_LEVEL(5)` when "never wanted" is switched off.
- No-clip uses GTA V's camera rotation order (2) and Euler convention.
- Headings are radians in VI (seen in game). The spawner passes the raw heading on. The heading setter converts from degrees.

## 8. Build and install

```bat
cmake --build build --config Release --target trainer shvi_trainer_tests
build\Release\shvi_trainer_tests.exe
```

`cmake --install` puts `trainer.asi` in `game\shvi\plugins`. For the full feature set, copy
`nativedb\db\1794606036\native_table_full.json` to `<game>\shvi\natives\1794606036.json`. That replaces
the behaviour-checked table with one whose names are mostly unchecked: see `NATIVEDB.md` §5.

To add a feature, make one `Action` / `Toggle` / `Int` / `Float` / `Choice` call in `Trainer::Register()`
with the list of natives it calls. The tests fail if a listed native is not in the database.
