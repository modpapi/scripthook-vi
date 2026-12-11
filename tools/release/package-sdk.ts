#!/usr/bin/env bun
// Assembles the ScriptHook VI SDK release archive: dist/shvi-sdk-<version>.tar.gz.
//
//   bun tools/release/package-sdk.ts [--version 0.2.0] [--out dist]
//
// The SDK is the subset of this repository a mod build needs: headers, CMake, the portable engine, the
// simulator and the samples. It carries no game runtime: the engine DLL is a separate release asset, and the
// shvi CLI (modpapi/shvi) downloads and installs both.
import { cpSync, existsSync, mkdirSync, readdirSync, readFileSync, rmSync, statSync, writeFileSync } from "node:fs";
import { join, relative, resolve } from "node:path";

const ROOT = resolve(import.meta.dir, "..", "..");
const args = process.argv.slice(2);
const opt = (k: string) => {
  const i = args.indexOf(`--${k}`);
  return i >= 0 ? args[i + 1] : undefined;
};
const version = opt("version") ?? readFileSync(join(ROOT, "version.txt"), "utf8").trim();
const outDir = resolve(opt("out") ?? join(ROOT, "dist"));
const name = `shvi-sdk-${version}`;

// The headers carry the SDK version (sdk/include/shvi/version.h): an archive whose headers name another
// release would tell mod authors the wrong thing, so refuse it.
const hdr = (file: string, macro: string) => {
  const m = readFileSync(join(ROOT, "sdk/include/shvi", file), "utf8").match(new RegExp(`#define ${macro} "?([^"\\s]+)"?`));
  if (!m) throw new Error(`${macro} not found in sdk/include/shvi/${file}`);
  return m[1];
};
const headerVersion = hdr("version.h", "SHVI_SDK_VERSION_STRING");
if (headerVersion !== version) throw new Error(`sdk/include/shvi/version.h says ${headerVersion}, packaging ${version}: bump it`);
const abi = `${hdr("shvi.h", "SHVI_ABI_MAJOR")}.${hdr("shvi.h", "SHVI_ABI_MINOR")}`;
const stage = join(outDir, name);

// What goes in, relative to the repository root.
const INCLUDE = ["sdk", "src/engine", "tools/sim", "samples", "docs/SDK.md", "README.md", "LICENSE"];
const SKIP = /(^|[\\/])(build|__pycache__|\.DS_Store)([\\/]|$)/;

rmSync(stage, { recursive: true, force: true });
mkdirSync(stage, { recursive: true });
for (const rel of INCLUDE) {
  const from = join(ROOT, rel);
  if (!existsSync(from)) throw new Error(`missing ${rel}`);
  cpSync(from, join(stage, rel), { recursive: true, filter: (src) => !SKIP.test(relative(ROOT, src)) });
}
writeFileSync(join(stage, "VERSION"), version + "\n");
writeFileSync(join(stage, "ABI"), abi + "\n");

const count = (dir: string): number =>
  readdirSync(dir).reduce((n, e) => n + (statSync(join(dir, e)).isDirectory() ? count(join(dir, e)) : 1), 0);
const tar = Bun.spawnSync(["tar", "-czf", `${name}.tar.gz`, name], { cwd: outDir, stdout: "inherit", stderr: "inherit" });
if (tar.exitCode !== 0) throw new Error("tar failed");
console.log(`${name} (plugin ABI ${abi}): ${count(stage)} files`);
console.log(`  ${join(outDir, name + ".tar.gz")}`);
