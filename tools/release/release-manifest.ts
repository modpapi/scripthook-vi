// The machine-readable description of a release, attached to it as shvi-release.json, and the check that keeps
// the game build registry (games/gta6/builds.json) true.
//
//   bun tools/release/release-manifest.ts --check                     registry <-> nativedb/db <-> crossmap
//   bun tools/release/release-manifest.ts --version 0.3.1 --dist dist  writes dist/shvi-release.json
//
// The shvi CLI and the release index on shvi.lol read the manifest to learn, without downloading a package,
// which plugin ABI and which game builds a release supports, which zip serves which install layer, and each
// asset's SHA-256. Schema changes that old readers cannot ignore raise "schema".
import { existsSync, readFileSync, readdirSync, statSync, writeFileSync } from "node:fs";
import { join, resolve } from "node:path";

const ROOT = resolve(import.meta.dir, "../..");
const args = process.argv.slice(2);
const opt = (name: string) => {
  const i = args.indexOf(`--${name}`);
  return i >= 0 ? args[i + 1] : undefined;
};

export const STATUSES = ["supported", "experimental", "dropped"] as const;
export interface GameBuild {
  id: string;
  platform: string;
  title_version: string;
  fingerprint: { exe: string; pe_timestamp: number };
  status: (typeof STATUSES)[number];
  nativedb: string;
  crossmap?: string;
  since: string;
}

// Reads the registry and returns its builds; throws with every problem found.
export function loadBuilds(root = ROOT): GameBuild[] {
  const path = join(root, "games", "gta6", "builds.json");
  const reg = JSON.parse(readFileSync(path, "utf8")) as { schema: number; builds: GameBuild[] };
  const problems: string[] = [];
  if (reg.schema !== 1) problems.push(`schema is ${reg.schema}, this tool reads 1`);
  const ids = new Set<string>();
  const stamps = new Set<number>();
  for (const b of reg.builds ?? []) {
    const at = `build "${b.id}"`;
    if (b.id !== `${b.platform}-${b.title_version}`) problems.push(`${at}: id must be <platform>-<title_version> (${b.platform}-${b.title_version})`);
    if (ids.has(b.id)) problems.push(`${at}: listed twice`);
    ids.add(b.id);
    if (!STATUSES.includes(b.status)) problems.push(`${at}: status "${b.status}" is not one of ${STATUSES.join(", ")}`);
    if (!/^\d+\.\d+\.\d+$/.test(b.since ?? "")) problems.push(`${at}: "since" must be an engine release x.y.z`);
    const ts = b.fingerprint?.pe_timestamp;
    if (!Number.isInteger(ts) || ts <= 0) problems.push(`${at}: fingerprint.pe_timestamp must be a positive integer`);
    else if (stamps.has(ts)) problems.push(`${at}: pe_timestamp ${ts} is used by another build`);
    stamps.add(ts);
    if (!b.fingerprint?.exe) problems.push(`${at}: fingerprint.exe is required`);
    if (b.nativedb !== `nativedb/db/${ts}`) problems.push(`${at}: nativedb must be nativedb/db/${ts}`);
    else if (b.status !== "dropped" && !existsSync(join(root, b.nativedb, "natives.json"))) problems.push(`${at}: ${b.nativedb}/natives.json is missing`);
    if (b.crossmap) {
      const p = join(root, b.crossmap);
      if (!existsSync(p)) problems.push(`${at}: ${b.crossmap} is missing`);
      else {
        const c = (JSON.parse(readFileSync(p, "utf8")) as { build?: { exe?: string; version?: string; pe_timestamp?: number } }).build ?? {};
        if (c.pe_timestamp !== ts || c.version !== b.title_version || c.exe !== b.fingerprint?.exe)
          problems.push(`${at}: ${b.crossmap} is for ${c.exe} ${c.version} (${c.pe_timestamp}), the registry says ${b.fingerprint?.exe} ${b.title_version} (${ts})`);
      }
    }
  }
  // Every NativeDB folder and every crossmap belongs to a registered build.
  const db = join(root, "nativedb", "db");
  for (const name of readdirSync(db)) {
    if (!statSync(join(db, name)).isDirectory()) continue;
    if (!stamps.has(Number(name))) problems.push(`nativedb/db/${name} has no entry in games/gta6/builds.json`);
  }
  const crossmaps = new Set((reg.builds ?? []).map((b) => b.crossmap).filter(Boolean));
  for (const name of readdirSync(join(root, "crossmap"))) {
    if (name.endsWith(".json") && !crossmaps.has(`crossmap/${name}`)) problems.push(`crossmap/${name} has no entry in games/gta6/builds.json`);
  }
  if (problems.length) throw new Error(`games/gta6/builds.json:\n  ${problems.join("\n  ")}`);
  return reg.builds;
}

const define = (file: string, name: string) => {
  const m = readFileSync(join(ROOT, "sdk", "include", "shvi", file), "utf8").match(new RegExp(`#define\\s+${name}\\s+"?([^"\\s]+)"?`));
  if (!m) throw new Error(`${name} not found in sdk/include/shvi/${file}`);
  return m[1];
};

// Which player zip serves which install layer of the shvi CLI (larp, mods, game, pc).
const PACKAGES: Record<string, { asset: (v: string) => string; layers?: string[] }> = {
  runner: { asset: (v) => `scripthook-vi-${v}-runner.zip`, layers: ["larp"] },
  mods: { asset: (v) => `scripthook-vi-${v}-mods-folder.zip`, layers: ["mods"] },
  game: { asset: (v) => `scripthook-vi-${v}-game-folder.zip`, layers: ["game", "pc"] },
  sdk: { asset: (v) => `shvi-sdk-${v}.tar.gz` },
  "sdk-zip": { asset: (v) => `shvi-sdk-${v}.zip` },
};

export function buildManifest(version: string, dist: string) {
  const builds = loadBuilds();
  const fileVersion = readFileSync(join(ROOT, "version.txt"), "utf8").trim();
  if (fileVersion !== version) throw new Error(`version.txt says ${fileVersion}, the manifest is for ${version}`);
  const packages: Record<string, { asset: string; layers?: string[]; sha256: string; size: number }> = {};
  for (const [name, p] of Object.entries(PACKAGES)) {
    const asset = p.asset(version);
    const path = join(dist, asset);
    if (!existsSync(path)) throw new Error(`${path} is missing: build the packages first`);
    const data = readFileSync(path);
    packages[name] = { asset, ...(p.layers ? { layers: p.layers } : {}), sha256: new Bun.CryptoHasher("sha256").update(data).digest("hex"), size: data.length };
  }
  return {
    schema: 1,
    product: "engine",
    version,
    abi: `${define("shvi.h", "SHVI_ABI_MAJOR")}.${define("shvi.h", "SHVI_ABI_MINOR")}`,
    games: builds.filter((b) => b.status !== "dropped").map((b) => ({ id: b.id, platform: b.platform, title_version: b.title_version, fingerprint: b.fingerprint, status: b.status })),
    packages,
  };
}

function main() {
  if (args.includes("--check")) {
    const builds = loadBuilds();
    console.log(`games/gta6/builds.json: ${builds.length} build(s) ok (${builds.map((b) => `${b.id} ${b.status}`).join(", ")})`);
  } else {
    const version = opt("version") ?? readFileSync(join(ROOT, "version.txt"), "utf8").trim();
    const dist = resolve(opt("dist") ?? join(ROOT, "dist"));
    const manifest = buildManifest(version, dist);
    const out = join(dist, "shvi-release.json");
    writeFileSync(out, JSON.stringify(manifest, null, 2) + "\n");
    console.log(`${out}: engine ${manifest.version}, ABI ${manifest.abi}, games ${manifest.games.map((g) => g.id).join(", ")}, ${Object.keys(manifest.packages).length} packages`);
  }
}

if (import.meta.main) {
  try {
    main();
  } catch (e) {
    console.error(`error: ${(e as Error).message}`);
    process.exit(1);
  }
}
