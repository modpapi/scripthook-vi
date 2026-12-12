# GTA VI NativeDB (Xbox 1.0.2.1, build 1794606036)

Written 2026-11-25. This is a database of every script native in the exe. It uses the style of the GTA V
and RDR2 NativeDBs: hash, name, parameters, return type. Static analysis builds it. On 2026-11-25, the
loader bound the full table in the running game. A first set of natives was then called and read back
(see the README).

> This is a research and education project that uses reverse engineering. It shares no
> proprietary files. See [Purpose and rules](../README.md#purpose-and-rules).

| | |
|---|---|
| Natives | 6,829 (all handlers in the exe; 6,800 are called by the shipped scripts) |
| With hash, RVA, cell counts, typed parameters and return type | 6,829 |
| With a name | 2,260 (2,081 ours, 147 from the scout catalog, 32 from vi-natives: section 4) |
| Unnamed, with a ranked candidate name | 2,712 |

## 1. Files

| File | What |
|---|---|
| `nativedb/db/1794606036/natives.json` | The database. alloc8or layout (`{NAMESPACE: {"0x<hash>": {name, params, return_type, comment}}}`) plus a `vi` object per native |
| `nativedb/db/1794606036/native_table_full.json` | The same natives in the loader's table format (`crossmap/…json`), with a `confidence` per entry |
| `nativedb/db/1794606036/coverage.md` | Counts by confidence, type and namespace; the guide names that contradict the layout |
| `nativedb/db/1794606036/validation.md` | Hold-out tests of the naming method |
| `sdk/include/shvi/natives_full.hpp` | A typed C++ wrapper for 6,823 natives (`shvi::nativedb::<NS>::<NAME>`, and every named one again in `shvi::nativedb::all`) |
| `sdk/include/shvi/natives_meta.inc` | Name → confidence table for plugins |
| `../analysis/nativedb/` | The pipeline (section 6) |

The `vi` object of an entry:

| Field | Meaning |
|---|---|
| `rva` | Handler RVA in this build |
| `argc`, `retc` | Argument and return size in 8-byte VM cells, as the scripts call it |
| `cells` | Cells per parameter (an entity reference and a Vector3 take 2) |
| `confidence` | How the name was established (section 4) |
| `param_evidence`, `return_evidence` | Why each type was chosen |
| `layout_bracket` | The nearest order-checked names before and after this handler |
| `candidates` | Ranked candidate names for an unnamed native (never used as its name) |
| `call_sites`, `programs` | How often the shipped scripts call it |
| `ref_gta5db`, `ref_rdr3db` | The hash of the same-named native in those databases |
| `scout` | What the scout catalog says about this native (402 natives): its `name`, its `confidence` (high or low), its typed `signature`, `cells_agree` (its cell counts equal ours) and, where we also hold a name, `name_agrees` |
| `vi_natives` | For a native named from the vi-natives catalog: its `name`, its `confidence` there and `cells_agree` (its cell counts equal ours) |
| `param_name_source` | Per parameter, `scout` where the name was taken from the scout signature because ours was a placeholder (`any0`, `i1`, ...); the types are always ours |
| `pointer_access` | Per parameter, how the wrapper's machine code uses the memory a pointer argument points to: `read`, `written` or both, with the byte range (467 natives; from scout's `native-modref.tsv`). `null` = not a bounded pointer access |
| `task_type` | For an async native, the type the scripts ask it to build, read from the type token they pass last and named by the calling program's type table, e.g. ``System.Threading.Tasks.Task`1<RSGS.Core.Ped>`` (18 natives) |
| `async_callers` | Named C# async methods whose compiled state machine calls this native directly (`methods` = how many distinct method names; `top` = the six on most classes, each with one class as example). A lead for naming, not a name |
| `hash_args` | Per parameter that receives 32-bit hash constants in the shipped scripts: how many distinct constants, how many uses, and the six commonest with their count and, where a string with that hash is known, its name (931 natives) |

## 2. Hashes

Each handler starts with `cmp dword [ctx+10h], 0 ; js`. In the cold block, the handler writes one 64-bit
constant. That constant is the native's hash. It is the id that the script files carry next to the handler
offset. The hashes are not a hash of the name. They are also not a transform of GTA V or RDR2 hashes (the
research notes test 840 combinations). So you cannot check a name by hashing it.

## 3. Parameters and return types

We read all of this from the exe and from the game's own scripts. No reference database is involved.

1. **Cell counts** come from the scripts. Opcode 139 carries the argument and return cell counts. Our own
   decompiler walks all 745 programs (`collect_calls.js`). 6,617 of 6,800 called handlers read exactly that
   many cells. The rest leave trailing cells unread.
2. **Cell types** come from a dataflow over each handler's instructions (`sigs.py`):

   | Pattern in the handler | Type |
   |---|---|
   | `movss xmm, [args+k]` | `float` |
   | `cmp dword [args+k], 0 ; setnz` | `BOOL` |
   | 32-bit load | `int`, or `Hash` when the scripts mostly pass joaat-looking literals |
   | 16-byte load, or two 8-byte loads copied to one stack slot | a 2-cell value: an entity reference or a Vector3 |
   | 8-byte load with the inline string unpack (`[p+20] & 4`, text at `+40`) | `const char*` (a `System.String`) |
   | other 8-byte load | `Any*` (a script reference), or `Any` when the command takes it by value |
   | cell never read | `Any` (or the literal kind the scripts pass) |

3. **Entity or Vector3.** A 2-cell value is a Vector3 in two cases: the command takes it as `float*` /
   `__m128*` (Hex-Rays prototype), or scripts pass vector literals. Otherwise a union-find spreads the
   known types to the rest. The union-find works over "the result of native A is passed as cell k of
   native B".
4. **Entity class.** Handlers resolve a reference through one of seven 49-byte functions. Each function
   checks one class with `IsA`:

   | Resolver RVA | Class | Type in the DB |
   |---|---|---|
   | `0x526E340` | `CPed` | `Ped` |
   | `0xD35050` | `CVehicle` | `Vehicle` |
   | `0x133BBD0` | `CObject` | `Object` |
   | `0x350170`, `0x7BA630`, `0xC51680`, `0x445650` | `CEntity`, `CDynamicEntity`, `fwEntity`, `0x830B8272` | `Entity` |

   So `Ped`, `Vehicle` and `Object` parameters are what the handler really asks for.
5. **Return type** is how the handler stores the result: `movss` → `float`, `movzx al` → `BOOL`,
   `movsxd` → `int`, zero-extended 32 bits → `Hash`, 16 bytes → entity or Vector3 (resolved as in 3).

A named native also gets parameter **names** and handle types such as `Cam` or `Blip`. These come from the
GTA V or RDR2 signature of the same name. They apply only to parameters whose binary type fits. The layout
always follows the exe. VI's `SET_ENTITY_HEALTH` is `(Entity, int, Entity, BOOL, BOOL)`, not GTA V's three
parameters.

What GTA VI changed, as seen across the whole table:

- Entities are 16-byte references (2 cells). A Vector3 is 2 cells (x and y packed in one, z in the next).
- Most strings became hashes. Only 35 parameters are real strings.
- "Player" natives take the player's `Ped` reference. A few take an `int` player index (`GET_PLAYER_INDEX`).
- Weapons follow RDR2's inventory model (collections, item GUIDs, attach points).
- Entity creation is asynchronous and takes a parameter block. See section 7.

## 4. Names

The exe has no native names. Names come from outside. We accept a name on binary evidence.

### The layout order

**Inside each code region, handlers are laid out in ascending order of the C++ command function name.**
The comparison is case-sensitive. A name sorts after every longer name that it prefixes
(`CommandAddExplosionWithUserVfx` comes before `CommandAddExplosion`). The key is the C++ function, not the
script name. GTA V registers `GET_FINAL_RENDERED_CAM_COORD` as `CommandGetRenderedCamCoord`. In VI it sits
between `GetPosixTime` and `GetSecondsSince…`, where "GetR…" belongs. There are about ten large regions.
Each region runs A to W and holds several namespaces.

So the neighbours bracket a handler's name. This gives a check that does not depend on who proposed the
name:

- With GTA V's registration list as the source of sort keys, 97.7% of the guide names that have such a
  key are in exact order (1,010 of 1,034).
- With a CamelCase guess of the public name as the key, 87%.

The command functions behind the handlers follow in the same order reversed. So they add no second
ordering.

### Confidence levels

| `confidence` | Natives | How the name got there |
|---|---|---|
| `verified-high`, `-medium`, `-descriptive`, `-deny` | 62 | Behaviour-checked by hand in IDA: the entries of `crossmap/gta6_xbox_1.0.2.1.json` plus those accepted in `analysis/nativedb/reviews.json` |
| `corroborated` | 1,165 | A guide name whose sort key is in layout order with its neighbours |
| `inferred-high` | 41 | No guide name. The only candidate that fits the bracket and the signature, by a wide margin |
| `inferred-medium` | 211 | As above with a smaller margin, or a reviewed name whose behaviour is only partly read |
| `guide` | 550 | A guide name with a community-invented spelling (leading `_`): it has no sort key, so the layout can't check it |
| `scout-high` | 147 | No name of ours. The descriptive name the scout catalog gives it with its own confidence `high`, written with a leading `_`. Cell counts agree with ours; we have not read the code |
| `vi-natives` | 32 | No name of ours. The name the vi-natives catalog gives it, where its page there gives evidence for the name. Cell counts agree with ours; we have not read the code |
| `guide-order-conflict` | 52 | A guide name that sorts outside its neighbours: the name is wrong, or the function is named differently |
| `unnamed` | 4,569 | `_0x<hash>` |

The guide is the third-party decompiled script dump. We never take it on its word. A guide name is
`corroborated` only when the layout agrees. The two classes that the layout cannot confirm carry that
label. Candidate names come from the GTA V registration list and the GTA V and RDR2 NativeDBs.

### A second source: scout

scout (github.com/voidstar0/scout, MIT) is an independent toolchain for the same script VM: an archive
extractor, a decompiler, and a catalog of 402 natives named from reading the wrappers and their callers.
`analysis/nativedb/scout_merge.py` compares it with this database and `build_db.py` merges the result.

- **Census.** scout's own pass over the 746 script programs resolves 6,786 called natives. For all 6,786
  the cells in, the cells out and the number of call sites equal ours. It cannot read the id of 14 called
  wrappers that we resolve. Two tools written separately agree on every count they both have.
- **Catalog.** All 402 entries have our cell counts. 54 carry the name we hold, 160 a different one, 188
  were unnamed here. scout's names are descriptive, like our `VI_` names: `SET_ENTITY_REASON_FLAG_4` is
  what it calls `SET_ENTITY_INVINCIBLE`. So a different name is often the same finding in other words, and
  it never replaces a name of ours. `coverage.md` lists all 160, commonest first; the rows where the
  subject differs (our conversation natives are anim-scene natives in scout, `TASK_FLEE_PED` is
  `TASK_MOVE_TO_PED`, the waypoint-recording natives are a generic keyed asset) are the ones to read in IDA.
- **New names.** 147 unnamed natives take the scout name (`scout-high`). The other 41 stay unnamed with
  the scout name as a candidate: 38 are scout's own `low`, 3 would repeat a name already in use.
- **Parameter names.** 495 placeholder names on 231 natives are replaced by scout's where both sides cut
  the cells into the same parameters. Types stay ours, so no wrapper in `natives_full.hpp` changes shape.

scout is a guide like the script dump: nothing of it is taken as fact without a count of ours to hold it
against, and what could not be checked says so in its confidence.

### A third source: vi-natives

vi-natives (github.com/ragetools/vi-natives) is a community catalog with one page per native: hash, name,
confidence and the evidence behind the name. It names every native. Many of those names are estimates
with no evidence on the page.

- **New names.** 32 unnamed natives take the vi-natives name (`vi-natives`). Each one is called by a sample or a
  mod, so the name replaces a hex id in code that people read. Each has evidence on its page there and
  our cell counts. `coverage.md` lists them.
- **What stays ours.** Namespaces, parameter names and types do not change, so no wrapper in
  `natives_full.hpp` changes shape. A wrapper keeps its namespace and only its name changes.
- **Not from the pipeline.** These names were applied to the generated files by hand. Add them to
  `reviews.json` before the next `build_db.py` run, or the run puts the hex ids back.

### Names from the scripts' own type names

The script programs keep the C# type names of their classes (132,861 are verified by hash in scout's
catalog), and the compiler-generated async state machines keep the method they came from:
`RSGS.Core.Resources.Model+<RequestAsync>d__13` is `Model.RequestAsync`. Plain methods keep no name.
`analysis/nativedb/scout_types.py` lists, for every named type, the natives each of its methods calls;
`scout_tasktypes.py` names the type token an async native receives. Three patterns gave names
(27 in `reviews.json`, 2026-12-03), each first proven on natives we had already named:

| Pattern | Proof on known names | New names |
|---|---|---|
| `IResource` slots 2, 3, 4 = request, loaded, release | `Model`: `IS_MODEL_VALID` + `REQUEST_MODEL`, `HAS_MODEL_LOADED`, `SET_MODEL_AS_NO_LONGER_NEEDED`; `Graphics+Texture`: the streamed-TXD three | `VI_REQUEST_PED_PROFILE`, `VI_HAS_PED_PROFILE_LOADED`, `VI_RELEASE_PED_PROFILE`; `VI_DOES_TEXT_BLOCK_EXIST`, `TEXT_BLOCK_REQUEST`, `TEXT_BLOCK_IS_LOADED`, `TEXT_BLOCK_DELETE` (the RDR2 spellings: the three handlers lie in that sort order); `VI_RELEASE_PROP_SET`; `SET_STREAMED_TXD_AS_NO_LONGER_NEEDED` moves from `guide-order-conflict` to `inferred-high` |
| Struct slots 1, 2, 3 = `ToString`, `GetHashCode`, `Equals`; slot 0 of a one-handle class = its cleanup | `GamerHandle`: `NETWORK_HASH_FROM_GAMER_HANDLE`, `NETWORK_ARE_HANDLES_THE_SAME`; `ArcadeGamePauseStateToken`: `SET_GAME_PAUSED` | `VI_TEXT_LABEL_TO_STRING`; `VI_RELEASE_AUDIO_OBJECT`, `_AUDIO_OBJECT_SET`, `_SOUND`, `_SOUND_SET`, `_MIXER_SCENE`, `_MIXER_SCENE_SET` |
| Async method name + `Task<T>` token + layout bracket | `VI_CREATE_VEHICLE_ASYNC` is called from `VehicleMethods+<CreateAsync>` with `Task<Vehicle>`, `VI_CREATE_PED_ASYNC` with `Task<Ped>`, `VI_CREATE_OBJECT_ASYNC` from `PropMethods+<CreateAsync>` with `Task<Prop>` | `VI_REQUEST_MODEL_ASYNC`, `VI_SWITCH_PLAYER_CHARACTER_ASYNC`, `VI_CREATE_PED_INSIDE_VEHICLE_ASYNC`, `VI_CREATE_PED_FROM_MODEL_ASYNC`, `VI_CREATE_PED_ASYNC_V2` to `_V4`, `VI_CREATE_OBJECT_ASYNC_V2`, `VI_CREATE_PROP_ASYNC`, `VI_REQUEST_PED_OUTFIT_ASYNC`, `VI_REQUEST_PTFX_ASSET_ASYNC` |

These names say what the script layer uses a native for. No handler was read in IDA for them, so the
`_V2`..`_V4` creators carry a neutral suffix (what tells the overloads apart is unknown) and the
argument names are placeholders except where the evidence line says otherwise. The method stops here:
outside the `Native` program (0x48391B87), which is the scripts' binding layer, natives are called from
mission code, where a class name is context and not a name. That context is kept in `vi.async_callers`.

### Inferred names

For each run of unnamed handlers between two order-checked names (`align.py`):

1. take the candidates whose sort key falls inside the bracket and that are not used elsewhere;
2. score each candidate against each handler by an edit distance between the reference signature and the
   binary signature (entity class included);
3. find the best order-preserving assignment;
4. for each assigned handler, compute the margin to the best assignment in which it gets another name or
   none, and the chance that an unrelated handler would fit that signature as well.

Margin and chance fit decide whether a name stays as `inferred-high` or `inferred-medium`. Everything
weaker goes to `candidates`, and the native stays unnamed.

Hold-out tests (`validation.md`, 5 runs of 300 hidden names) hide known names and try to recover them:

| | `inferred-high` | `inferred-medium` | candidate only |
|---|---|---|---|
| Hidden names all still among the candidates | 100% right (187 of 187) | 90% (291 of 322) | 47% |
| Half of them also removed from the candidates | 95% (96 of 101) | 62% (133 of 213) | 23% |

The second row is what a native new to VI looks like. It is the closer estimate for the handlers that are
still unnamed. That is why we do not use the candidate tier for names.

### An independent check: entity class

The class a handler asks for (section 3, point 4) did not help accept guide names, so it tests them.
Consider every guide name whose reference signature starts with a Ped, Vehicle or Object and whose handler
resolves a specific class. The two agree in **618 of 618** cases: 409 layout-consistent names, 22
layout-rejected ones and 187 of the guide-only names that the layout cannot check. So the guide's names are
consistent in entity class everywhere this test can run. This includes the 53 that sit out of layout order.
For most of them, this points to a differently named C++ function rather than a wrong name.

### Reviews

`analysis/nativedb/reviews.json` holds hand decisions applied after the automatic naming. `accept` gives
a native a name after we read its handler and command in IDA (our own names carry a `VI_` prefix).
`reject` removes a proposed name that the code contradicts. We have rejected one inferred name so far:
`GET_PED_ARMOUR` for `0xBF2AA3CD5056E70C`, which reads a combat-component field. That is the looser tier
doing what its 62% says. Treat every `inferred-medium` name as a lead to check.

#### The UI binding natives

Two natives of the scripts' UI layer were named this way (`inferred-medium`, namespace `_UNNAMED`). Both
handlers were read in IDA on xbox-1.0.2.1. Neither was called on Xbox hardware or under the Xbox runtime,
so the names say what the code was read to do, not what was seen.

- **`VI_NOTIFY_SCRIPT_FIELD_CHANGED(Any fieldAddress)`**, `0x635B9DBEC306DF1D` (handler RVA 0x44CC9A0). One
  argument cell, the address of a field of a script object. The handler passes it to the function at RVA
  0x1517F10, which builds a message of kind 2 with type id 0x3E97B7D7 and posts it. The scripts call it at
  5,532 sites in 70 programs, always after a store to a field (UI view-model classes). scout's own
  low-confidence candidate, `SUBMIT_SCRIPT_FIELD_REFERENCE`, reads the argument the same way.
- **`VI_REGISTER_UI_BINDING_ROOT(int nameHash, Any* objectRef)`**, `0xA6F162820AC173A1` (handler RVA
  0x44CCEE0). Two argument cells, a 32-bit name hash and a reference to a script object. The handler calls
  RVA 0x59D4340(hash, object**), which stores the object under that hash in the UI binding registry (with
  the GC write barrier inline). 103 call sites in 14 programs.
- **What PS5 adds.** On ps5-01.002.001 the natives have the same ids (handlers 0x71604f0 and 0x7160b50).
  The FruitBasket phone SDK (github.com/hadobedo/FruitBasket, `sdk/runtime/host.c`) registers its own
  view models with the second one under the joaat of names such as "PhoneApp", the game's UI files then
  bind to them by that name, and it calls the first one after it writes a bound field so that the UI reads
  the new value. That is FruitBasket's result on PS5 hardware. We did not run it.
- **Not from the pipeline.** Like the vi-natives names, these were applied to the generated files by hand.
  Both are in `reviews.json` as `accept` entries, so a `build_db.py` run keeps them.

### What did not work

- Hashing names to get the native hash (earlier work; 0 hits).
- Constants shared between a GTA V command's source body and the VI command: 0 of 368 pairs share one.
- A second ordering from the command functions: it is the handler order mirrored.
- The cfx string list holds no native names.
- Getter/setter twins (`twin_check.py`: does `SET_X` write a field that `GET_X` / `IS_X` reads?). The
  signal is real: 7 of 67 known pairs share a field, against 0.23% by chance. But it confirmed no candidate
  name: 0 of the 54 pairs that involve a candidate share a field.

## 5. Using it

- **Loader.** `native_table_full.json` has the loader's format. Install it as
  `<game>\shvi\natives\1794606036.json`. It then binds every name whose handler id matches at its RVA.
  `shvi_scan <exe> --crossmap native_table_full.json` checks that offline: all 6,829 IDs match.
  The 21 longer prologues place the argument-count comparison at offsets `+0x18` through `+0x40`.
  `HandlerId` checks instruction boundaries in their stack setup before it reads the ID.
  The default table is still `crossmap/gta6_xbox_1.0.2.1.json` (behaviour-checked names only). Installing
  the full table is a choice. We have not checked most of its names against behaviour.
- **SDK.** `#include <shvi/natives_full.hpp>`; `shvi::nativedb::all::SET_VEHICLE_FIXED(veh)`. The comment
  above each wrapper gives the confidence and the script-level signature. An unbound name returns zeros.
  `shvi::native_exists("NAME")` (ABI 1.5) tells a plugin whether a name is bound.
- **Trainer.** `samples/trainer` is built on these wrappers (`TRAINER.md`).

## 6. Rebuilding (per game patch)

All commands run in `../analysis/nativedb`. `py -I` is the system Python 3. `idat` is IDA 9.5 batch mode
(`../analysis/gta6_xbox/IDAT_USAGE.md`). The inputs are the exe's IDA database, the extracted script
programs (`../extracted/*`), the census from `shvi_nativedb census`, and the reference tables.

| Step | Command | Output | Time |
|---|---|---|---|
| 1 | `idat -A -Sn01_dump.py game.i64` (in `../gta6_xbox`) | `ida_dump.jsonl`: pseudocode of every handler and command | 5 min |
| 2 | `idat -A -Sn02_asm.py game.i64` | `ida_asm.jsonl`: handler instructions | 1 min |
| 3 | `node collect_calls.js <rsc dirs> calls.json` | Script-side cell counts, literal kinds, native-to-native flows | 8 min |
| 4 | `py -I sigs.py` | `sigs.json`: per-handler cell accesses and call parameters | 10 s |
| 5 | `py -I typing_stage.py` | `typed.json`: typed signatures | 10 s |
| 6 | `py -I cands.py` | `cands.json`: candidate names with sort keys and reference signatures | 5 s |
| 6b | `py -I scout_merge.py` (after `sc-rpf extract`, `sc-modref` and `sc-xref` over the scripts; commands in `../analysis/nativedb/README.md`) | `scout.json`: catalog, pointer access, census and hash constants per native. Optional: without it step 7 builds the database as before | 10 s |
| 6c | `py -I scout_types.py <source dir> > all.types.tsv`, `py -I scout_callers.py all.types.tsv`, `py -I scout_tasktypes.py <raw dir>` (after `sc-decompiler --source` and `--raw --type-table --isolated` over the scripts) | `script_methods.json`, `task_types.json`. Optional | 5 min |
| 7 | `py -I build_db.py` | The database, the table, the header, `coverage.md` | 1 min |
| 8 | `py -I validate.py` | `validation.md` | 15 min |
| 9 | `py -I gen_trainer_data.py` | `samples/trainer/trainer_data.inc` | 1 min |

Steps 4 to 9 are deterministic. The same inputs give the same bytes.

On a new build, rerun `shvi_nativedb census` and steps 1 to 7, then compare. If hashes are stable across
builds (not known yet), names carry over by hash, and the layout check re-validates them for free. The
resolver RVAs in `typing_stage.py` (`RESOLVERS`) are per build. `n03_resolvers.py` finds them again.

Helpers (all in `../analysis/nativedb`): `who_calls.py <rva>…` and `who_calls_range.py <lo> <hi>` list natives that reach given engine functions. `n04_dec.py` (IDA) decompiles a list of addresses. `n05_writers.py` (IDA) finds the functions that write a field offset and the natives that reach them. `ref_trainer_gap.py` compares a GTA V trainer's natives with the database. `q.py <regex>…` searches names and candidates. `nb.py <name|rva> [n] [-v]` shows a native's
neighbours in layout order with the script-side argument kinds. `show.py <name|rva>` prints the handler
and command pseudocode. `callsites.js <rsc dirs> <rva>` prints decompiled script functions that call a
native.

## 7. Findings that matter for mods

- **52 natives are async.** Their last argument is a type token for the `Task<T>` they return. A
  cancellation token comes before it. Scripts push the type token with the float-constant opcode, e.g.
  `4.26751434e-41f` = `0x76F6`, an index into the calling program's types. The command builds the task
  first (`0x14192D3C0`: current script thread from TLS `+5240`; a token with bit 31 set indexes the
  built-in type table at `0x14ABC3CB0` instead of the program's). The command then queues the work.
  Built-in tokens are the last-but-one argument of the registration calls in `0x143DECAF0` (`Task` =
  `0x8000002E`, `Task`1` = `0x8000002F`). On completion, `0x140BCCB60` queues or copies the 16-byte
  result. It clamps to the destination object's type size (`u16 +112` of the type record). In game,
  neither built-in type works as the token (`TRAINER.md` §5). A plugin cannot call these natives directly,
  only through a script.
- **Model keys are 64 bits.** `GET_ENTITY_MODEL` returns the full 8-byte cell (model info `+96`). The player's
  model is `0x6B13B6B43F959856`. Neither half is the name's joaat. The joaat of the model name is the `u32` at
  model info `+0x68`, right after the key (2026-11-27: 200 of 327 vehicle model infos matched a known name there,
  none in either half of their key). The model natives look the whole key up (`0x1400BF810`), so a 32-bit hash is not a valid model. `IS_MODEL_A_PED(0x3F959856)` is 0,
  and the full key is 1 (2026-11-26). The generated wrappers still type these parameters and returns as a 32-bit
  `Hash`. Call model natives with the full cell (the trainer's `ModelOf` / `ModelQuery`).
- **There is no `CREATE_VEHICLE(model, x, y, z, heading)`.** Creation is async. We found it by layout position:

  | Native | RVA | Cells | Arguments |
  |---|---|---|---|
  | `VI_CREATE_VEHICLE_ASYNC` | `0x4A80260` | 14 | 96-byte block, cancellation token, task type |
  | `VI_CREATE_PED_ASYNC` (+4 siblings) | `0x4BC8CF0` | 14 | model, position, heading, flags, task type |
  | `VI_CREATE_OBJECT_ASYNC` (+2 siblings) | `0x4C129C0` | 11 | model, position, flags, cancellation token, task type |
  | `VI_CREATE_WORLD_ITEM_ASYNC` | `0x4A803B0` | 20 | 144-byte block (item keys, not models), token, task type |

  The vehicle block, from the game's own initializer (`native.func_00D151`) and its caller: model as
  u64 `+0x00`, `-1` `+0x1C`, position `+0x20`, heading `+0x30`, flag bytes `+0x38..+0x4D` (the caller
  leaves `+0x3A` and `+0x45` set), `-1.0f` `+0x54`.
- **Giving weapons** goes through the inventory. `_GIVE_WEAPON_COLLECTION_TO_PED(ped, collection, 0x066532DD)`
  is the common call (610 sites; `0x066532DD` is `LoadOut`). A single item is
  `VI_GIVE_ITEM_TO_PED_ASYNC(ped, 48-byte block, cancellation token, task type)` (`0x4A87F20`, 231
  sites): item hash `+0x10`, count mode `+0x18` (0 = times the standard amount, 1 = as given, 2 = the engine's
  own amount, which scripts pass), count `+0x1C` (`-1` with mode 2), reason hash `0xE4DF46D5` `+0x24`, flag `+0x28`.
- **Wanted level** comes from a wanted score (player info `+24360`, level `+24364`). Scripts raise
  it with `VI_RAISE_PLAYER_WANTED_LEVEL(ped, level)` (`0x3E91DB0`). Nothing sets it downwards except the
  clear native.
- **Peds have six "vitals"** (`VI_SET_PED_VITAL` / `VI_GET_PED_VITAL` / `VI_GET_PED_VITAL_MAX`, index
  0..5). They are `{current, max}` pools tied to the damage system. We found no separate armour native.
- **Scripts fetch their entities by name.** The five most-called unnamed natives (about 204,000 call sites
  together) are one template. They look a name hash up in the calling script's own registry and return what
  was registered. They are `VI_GET_SCRIPT_ENTITY_BY_NAME` (123,713 sites), `…_VEHICLE_…` (type tag
  `atStringHash("vehicle")`), `…_PROP_…` (`"prop"`), `…_REFERENCE_…` (tag `0x041F8F66`, not recovered)
  and `VI_GET_SCRIPT_INDEX_BY_NAME`. They resolve in the caller's script scope (TLS `+4532`). So they
  are of use to script hooks, not to a plugin calling from outside a script.
- **A script-owned flag set on entities.** `0x141A33B30` / `0x141171240` set and clear a numbered flag under
  owner tag `0x48391B87` (the hash of the `native` script module). Flag 0 = freeze position, 1 =
  invincible, 2 = collision, 3 = visible, 6 = police ignore player, 7 = everyone ignores player. Six natives
  use it. This ties their names together by behaviour.
- **No vehicle colour or mod setters.** The natives sorted where `SetVehicleColour…` would be
  all take `(Vehicle, BOOL)`.
- **1,838 natives return BOOL and 320 return a constant** (stubs in this build).

## 8. Limits

- Mostly static. In game, we have exercised about 30 names so far. All behaved as their
  names say, including 15 that were only layout-corroborated or guide names. A `corroborated` name says the handler sits where a function of that name would be, and
  that its signature is compatible. It does not prove behaviour. Only the 62 `verified-*` entries prove behaviour.
- Argument *meanings* follow the reference signature where the types fit. VI added and reordered
  parameters, so a `BOOL p3` may not mean what it meant in GTA V.
- 4,569 natives are unnamed. Most have no counterpart name in GTA V or RDR2 to find.
- The sort keys of RDR2-only names are guesses (CamelCase of the public name).
- `GET_ENTITY_HEADING` returns radians, not GTA V's degrees. Units can differ even when the name fits.
- One build. We know nothing yet about hash stability across builds or on PC.
