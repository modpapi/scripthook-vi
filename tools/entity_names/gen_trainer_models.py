"""Model name tables for the trainer's spawner (pure stdlib).

A GTA VI model has two hashes of the same lower-cased name:
  joaat  32 bits, what a script writer knows a model by (0xD7C0CDFF = cs_mandy)
  mm3    64 bits, the model key the creation natives take (0x95460BFDB3907738)
Neither can be computed from the other, so the trainer needs the names to go from one to the other.

Input:
  --vi-data DIR   a checkout of https://github.com/ragetools/vi-data (peds.json, vehicles.json, objects.json,
                  weather.json)
  --names DIR     nativedb/db/<build>/names of this repository (ped_models.tsv)
  --rev TEXT      the vi-data commit, written into the headers

Output (in --out DIR, default samples/trainer):
  trainer_models.inc           kPedModels, kVehicleModels: {joaat, key, name, display name, group}, by joaat;
                               kWeatherList: {joaat, name}, the types scripts set first, then the other base types
  trainer_models_vehicles.txt  "name  0xKEY" per vehicle, a ready model list (shvi\\trainer_models.txt)
  trainer_names_objects.txt    one object model name per line, a ready name list (shvi\\trainer_names.txt)

    py tools/entity_names/gen_trainer_models.py --vi-data ../vi-data --rev 83e3ab2
"""
import argparse
import collections
import csv
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from vihash import joaat, mm3  # noqa: E402

SMALL_GROUP = 8  # ped name prefixes with fewer models share the group "other"


def load(path, key):
    with open(path, encoding='utf-8') as f:
        return json.load(f)[key]


def cstr(s):
    if s is None:
        return 'nullptr'
    return '"' + s.replace('\\', '\\\\').replace('"', '\\"') + '"'


def ped_rows(vi, names):
    found = {k['name'].lower() for k in load(os.path.join(vi, 'peds.json'), 'kits')}
    with open(os.path.join(names, 'ped_models.tsv'), encoding='utf-8') as f:
        found |= {r['model'].lower() for r in csv.DictReader(f, delimiter='\t', quoting=csv.QUOTE_NONE)}
    prefix = {n: n.split('_', 1)[0] for n in found}
    size = collections.Counter(prefix.values())
    return [(n, None, prefix[n] if size[prefix[n]] >= SMALL_GROUP else 'other') for n in sorted(found)]


def vehicle_rows(vi):
    rows = []
    for v in load(os.path.join(vi, 'vehicles.json'), 'vehicles'):
        cls = ((v.get('model') or {}).get('vehicleClass') or 'VC_OTHER')[3:].replace('_', ' ').capitalize()
        rows.append((v['name'].lower(), v.get('displayName') or None, 'SUV' if cls == 'Suv' else cls))
    return sorted(rows)


def weather_rows(vi, trainer_data):
    """The weather types the shipped scripts set (kWeatherTypes of trainer_data.inc, most used first), named, then
    the base types (not the AM_ variants) no script literal sets."""
    weathers = load(os.path.join(vi, 'weather.json'), 'weathers')
    by_hash = {joaat(w['name']): w['name'] for w in weathers}
    with open(trainer_data, encoding='utf-8') as f:
        text = f.read()
    block = text[text.index('kWeatherTypes[]'):]
    block = block[:block.index('};')]
    rows = []
    for h in [int(x, 16) for x in re.findall(r'[{]0x([0-9A-F]{8})u', block)]:
        rows.append((h, by_hash.get(h, '0x%08X' % h)))
    seen = {h for h, _ in rows}
    for w in weathers:
        if w.get('category') == 'base' and joaat(w['name']) not in seen and w['name'].upper() != 'CALIBRATION':
            rows.append((joaat(w['name']), w['name']))
    return rows


def table(out, name, rows):
    out.append('inline constexpr ModelName %s[] = {' % name)
    for n, label, group in sorted(rows, key=lambda r: joaat(r[0])):
        out.append('    {0x%08Xu, 0x%016Xull, %s, %s, %s},' % (joaat(n), mm3(n), cstr(n), cstr(label), cstr(group)))
    out.append('};')
    out.append('')


def write(path, lines):
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(lines) + '\n')
    print('%s: %d lines' % (path, len(lines)))


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    root = os.path.normpath(os.path.join(here, '..', '..'))
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--vi-data', required=True)
    ap.add_argument('--names', default=os.path.join(root, 'nativedb', 'db', '1794606036', 'names'))
    ap.add_argument('--trainer-data', default=os.path.join(root, 'samples', 'trainer', 'trainer_data.inc'))
    ap.add_argument('--rev', default='unknown')
    ap.add_argument('--out', default=os.path.join(root, 'samples', 'trainer'))
    a = ap.parse_args()

    peds, vehicles = ped_rows(a.vi_data, a.names), vehicle_rows(a.vi_data)
    objects = sorted({o['name'].lower() for o in load(os.path.join(a.vi_data, 'objects.json'), 'objects')})
    seen = collections.defaultdict(set)
    for n in [r[0] for r in peds + vehicles] + objects:
        seen[joaat(n)].add(n)
    clash = [sorted(v) for v in seen.values() if len(v) > 1]
    if clash:
        sys.exit('joaat collision between model names: %r' % clash[:5])

    src = 'ragetools/vi-data@%s' % a.rev
    inc = ['// GENERATED by tools/entity_names/gen_trainer_models.py. Do not edit.',
           '// Model names from %s (peds.json, vehicles.json) and nativedb/db/1794606036/names/ped_models.tsv.' % src,
           '// {joaat(name), model key = mm3 low 64 of the name, name, display name, group}, sorted by joaat.',
           '// %d ped models, %d vehicle models.' % (len(peds), len(vehicles)), '']
    table(inc, 'kPedModels', peds)
    table(inc, 'kVehicleModels', vehicles)
    weather = weather_rows(a.vi_data, a.trainer_data)
    inc.append('// Weather types: those that script literals set (most used first), then the other base types. Names from')
    inc.append('// %s (weather.json).' % src)
    inc.append('inline constexpr NamedHash kWeatherList[] = {')
    inc += ['    {0x%08Xu, %s},' % (h, cstr(n)) for h, n in weather]
    inc += ['};', '']
    write(os.path.join(a.out, 'trainer_models.inc'), inc[:-1])
    write(os.path.join(a.out, 'trainer_models_vehicles.txt'),
          ['# GTA VI vehicle models (Xbox build 1794606036): internal model name, then the 64-bit key. Names from %s.' % src]
          + ['%s  0x%016X' % (n, mm3(n)) for n, _, _ in vehicles])
    write(os.path.join(a.out, 'trainer_names_objects.txt'),
          ['# GTA VI object model names from %s (objects.json). Copy to shvi\\trainer_names.txt: the trainer then' % src,
           '# knows these models by name and by joaat. The model key is the mm3 hash of the name.'] + objects)


if __name__ == '__main__':
    main()
