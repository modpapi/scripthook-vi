#!/usr/bin/env bash
# Builds the player packages of a release from the CI artifacts:
#   scripthook-vi-<v>-mods-folder.zip   cmake install prefix's mods/    (unpatched VIctory, forks, darner, larp)
#   scripthook-vi-<v>-game-folder.zip   cmake install prefix's game/    (patched VIctory, PC build)
#   scripthook-vi-<v>-runner.zip        cmake install prefix's runner/  (runner exe that maps the game)
#   scripthook-vi-<v>-ps5.zip           shvi_run.elf, shvi_loader.elf and the sample mod images
# Each zip also holds INSTALL.txt, LICENSE and extras/native_table_full.json.
#
#   tools/release/package-players.sh --version 0.1.0 --win64 <install prefix> --ps5 <dir of .elf> --out dist
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
VERSION="" WIN64="" PS5="" OUT="$ROOT/dist"
while [ $# -gt 0 ]; do
  case "$1" in
    --version) VERSION="$2"; shift 2 ;;
    --win64) WIN64="$(cd "$2" && pwd)"; shift 2 ;;
    --ps5) PS5="$(cd "$2" && pwd)"; shift 2 ;;
    --out) mkdir -p "$2"; OUT="$(cd "$2" && pwd)"; shift 2 ;;
    *) echo "unknown option $1" >&2; exit 2 ;;
  esac
done
[ -n "$VERSION" ] || { echo "--version is required" >&2; exit 2; }

STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT

# common <dir>: the files every player zip carries.
common() {
  sed "s/@VERSION@/$VERSION/g" "$ROOT/tools/release/INSTALL.txt" > "$1/INSTALL.txt"
  cp "$ROOT/LICENSE" "$1/LICENSE.txt"
  mkdir -p "$1/extras"
  cp "$ROOT/nativedb/db/1794606036/native_table_full.json" "$1/extras/native_table_full.json"
}

# pack <name> <stage dir>
pack() {
  local zip="$OUT/scripthook-vi-$VERSION-$1.zip"
  rm -f "$zip"
  if command -v zip >/dev/null; then (cd "$2" && zip -qr -X "$zip" .)
  else (cd "$2" && python3 -m zipfile -c "$zip" $(ls -A)); fi
  echo "$zip: $(cd "$2" && find . -type f | wc -l) files"
}

if [ -n "$WIN64" ]; then
  for layout in mods game runner; do
    if [ ! -d "$WIN64/$layout" ]; then
      # runner/ exists only when SHVI_PROXIES has xinput1_4 (the default).
      [ "$layout" = runner ] && { echo "warning: $WIN64/runner missing, no runner zip" >&2; continue; }
      echo "$WIN64/$layout missing (cmake --install first)" >&2; exit 1
    fi
    d="$STAGE/$layout"
    mkdir -p "$d"
    cp -r "$WIN64/$layout" "$d/$layout"
    common "$d"
    case "$layout" in
      mods) pack mods-folder "$d" ;;
      game) pack game-folder "$d" ;;
      runner) pack runner "$d" ;;
    esac
  done
fi

if [ -n "$PS5" ]; then
  d="$STAGE/ps5"
  mkdir -p "$d/mods"
  for f in shvi_run.elf shvi_loader.elf; do
    [ -f "$PS5/$f" ] || { echo "$PS5/$f missing" >&2; exit 1; }
    cp "$PS5/$f" "$d/$f"
  done
  for f in "$PS5"/*.elf; do
    case "$(basename "$f")" in shvi_*) ;; *) cp "$f" "$d/mods/" ;; esac
  done
  common "$d"
  pack ps5 "$d"
fi
