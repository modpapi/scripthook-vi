# entity_names: name tables from the game files

> This is a research and education project that uses reverse engineering. It shares no
> proprietary files. See [Purpose and rules](../../README.md#purpose-and-rules).

This tool generates lookup tables of GTA VI entity names (vehicles, peds, weapons, loadouts, vehicle
presets, every named model key and script hash, and named text labels with their English text). Every
name comes from a string in the game. The tool keeps a name only when it hashes to a value the game
uses. The data is for the Xbox Series build 1.0.2.1 (ts 1794606036). The PS5 01.002.001 data and code
are the same, but the PS5 exe strips most strings.

`gen_trainer_models.py` is separate and needs no game files. It writes the trainer's model name table
(`samples/trainer/trainer_models.inc`: joaat, 64-bit key, name) and two list files from a checkout of
[ragetools/vi-data](https://github.com/ragetools/vi-data) and `ped_models.tsv`:

```
py tools/entity_names/gen_trainer_models.py --vi-data ../vi-data --rev <commit>
```

## How names are found

| step | input | what it gives |
|---|---|---|
| `ida_dump.py` | Xbox and PS5 IDA databases | every string literal (`strings.tsv`), and with `consts` every 32/64-bit code immediate (`consts.tsv`) |
| `script_hashes.js` | decrypted script programs (`.rsc`) | every i32/u64 constant in script code, with the natives called right after it (`script_literals.tsv`) |
| `gen_entity_names.py` | the RPF9 archives, the two dumps above, optional wordlists | the tables |

`gen_entity_names.py`:

1. **Candidate names.** It collects them from the IDA strings, from the contents of `data.rpf` and
   `common.rpf` (meta XML, binary RBF datasets, resources), and from any `--words` list. It tries
   each token, its base name and its base name without extension, all lower-cased. It also tries
   the model inside a label: `PROG_VEHICLES_<M>`, `VEHICLESPEC_<M>_BASE_SPEC_ITEM`, `GRID_SML_L_VEH_<M>`.
2. **Hash targets.** These are values the game itself uses:
   - script u64 literals, the RPF9 TOC entry name hashes (of every archive, read from the TOC only)
     and optional `--key-list` files, all `mm3`;
   - script i32 literals and the text‑table label hashes, all `joaat`;
   - the code immediates of both executables.
3. **Display text.** It reads the display text from the text tables (`textdb.py`). Each language
   archive in `data.rpf` holds about 1,100 `0DRP` tables. The script merges the tables of the English
   archive.
   - Display label: the name itself (weapon specs), `PROG_VEHICLES_<M>`, or `VEHICLESPEC_<M>_BASE_SPEC_ITEM`.
4. **Classes.** A model key is a vehicle when it has a vehicle label or appears in a `vehicle` key
   list. Otherwise the natives that take it in the scripts decide whether it is a vehicle, ped or
   object: `SET_VEHICLE_MODEL_IS_SUPPRESSED`, `IS_MODEL_A_VEHICLE`, `VI_CREATE_PED_ASYNC`, `IS_PED_MODEL`, ...
   - A class then spreads over its archive group, which is all resources of one (archive, resource
     version). For example, `packs.rpf/0055…` version 113 holds the 2,715 ped models. `packs.rpf/0026…`
     version 3 holds the animals.
   - The rule has three conditions: at least 10 members with direct evidence, no other class in the
     group, and the archive is not `anim.rpf`, `navmeshes.rpf` or `audio.rpf`. Those archives hold
     clips and navmeshes named after models.
   - `report.md` lists every group that spread.

Hashes (`vihash.py`, checked against values read in game):

- `mm3(name)`: the low 64 bits of MurmurHash3_x64_128, seed 0, of the lower-cased name. The tool uses
  it for model keys (vehicles, peds, objects), RPF9 TOC names (`mm3("global")` = `0x0691181643BACE08`,
  the text table) and script type ids. All 197 vehicles of `samples/trainer/trainer_models_vehicles.txt` match.
- `joaat(name)`: the 32-bit Jenkins one-at-a-time of the lower-cased name. The tool uses it for text
  labels, weapon specs, kits, presets and recipes, loadouts, and vehicle presets.

A 64-bit match is certain. A 32-bit match among 600k targets is not certain. For the i32 rows,
`script_hashes.tsv` gives `programs` and `names_for_value`. The prefix tables list names that are
game strings in their own right. `seen_in` says where their hash is used.

## Run

`T` = `C:/Users/RTX3050/Downloads/temp`. Use `py -I` everywhere. Steps 1 and 2 are slow (minutes per
database). You only run them once per build.

```bash
E=tools/entity_names
# 1. IDA dumps, one idat at a time (read-only: DBFL_KILL)
cd $T/analysis/gta6_xbox && idat -A -S"$E/ida_dump.py <out>/ida_xbox consts" -L<out>/ida_xbox.log game.i64
cd $T/analysis/gta6_ps5  && idat -A -S"$E/ida_dump.py <out>/ida_ps5 consts"  -L<out>/ida_ps5.log  game.i64
# 2. script literals (programs from rpf9extract.py: story000_script, script_rpf)
node $E/script_hashes.js $T/analysis/script_decomp nativedb/db/1794606036/natives.json <out>/scripts \
     $T/extracted/story000_script $T/extracted/script_rpf
# 3. tables
py -I $E/gen_entity_names.py --game $T/devbuild --rpf9 $T/rpf9-decrypt --keys $T/rpf9_keys \
     --ida xbox=<out>/ida_xbox --ida ps5=<out>/ida_ps5 --scripts <out>/scripts \
     --words $T/analysis/name_recovery/inputs/Codex.Games.GTA6.strings.txt \
     --key-list vehicle=samples/trainer/trainer_models_vehicles.txt --out <out>/names
py -I $E/test_entity_names.py      # ok
```

Every input is optional except `--game`/`--rpf9`/`--keys`. `--words` is the largest single source
of model names: the RPF9 TOC names recovered by hash search. Without `--words`, the names come only
from the game's own strings.

## Output

| file | columns |
|---|---|
| `vehicles.tsv` | `model mm3_lo64 label display` |
| `ped_models.tsv` | `model mm3_lo64 seen_in` |
| `weapons.tsv`, `loadouts.tsv`, `vehicle_presets.tsv` | `<name> joaat display seen_in name_from` |
| `models.tsv` | `name mm3_lo64 class seen_in natives name_from archives`: every named 64-bit key |
| `script_hashes.tsv` | `kind value name sites programs names_for_value natives seen_in`: every named script literal |
| `labels.tsv` | `label joaat text`: text labels whose name is known |
| `counts.json`, `report.md` | row counts, coverage, and archives that could not be read |

The project publishes the name and hash tables for build 1794606036 in
[`nativedb/db/1794606036/names/`](../../nativedb/db/1794606036/names/README.md). It does not publish
`labels.tsv`, because that file is the game's English text.

## Limits

- 1,625 nested archives (in `levels.rpf`, `packs.rpf` and `data.rpf/0026`) use RPF9 keys `0x10009`
  (1,338), `0x1000B` (232) or `0x10008` (56). The key dump does not hold those keys
  (`dump_rpf9_keys.sh` records the keys registered at boot). So the tool does not read their TOC
  names and contents. For this reason, the TOCs do not show most vehicle model files and the weapon data.
- The tool decodes only the English text. The other languages carry gender and plural variant blocks
  (`0x10075946`, `0x956A9DF5`) that shift the string ordinals. `textdb.parse` rejects those tables
  rather than return wrong text.
- The tool does not generate clothing and animation tables. Clip dictionaries live in `anim.rpf`, and
  the tool reads that archive only as a TOC.
