// shvi doctor: what can this machine build, and how to fix what it cannot.
// shvi sdk [path|install [version]]
import type { Args } from "./args";
import { PS5_MOVED, findProject } from "./project";
import { installSdk, locateSdk } from "./sdk";
import { findCmake, findVisualStudio, isWindows, run } from "./toolchain";
import { CliError, c, log } from "./ui";
import { VERSION } from "./version";

type Row = [ok: boolean | null, what: string, detail: string, fix?: string];

export async function cmdDoctor(a: Args): Promise<void> {
  if (a.flag("install-ps5-sdk")) throw new CliError(PS5_MOVED);
  const rows: Row[] = [];
  rows.push([true, "shvi", `${VERSION} on bun ${Bun.version} (${process.platform})`]);

  const cmake = await findCmake();
  const cv = cmake ? (await run(cmake, ["--version"], { quiet: true, allowFail: true })).out.split(/\r?\n/)[0] : "";
  rows.push([!!cmake, "cmake", cmake ? `${cv} (${cmake})` : "not found", "install CMake >= 3.24 (Visual Studio includes one)"]);

  if (isWindows) {
    const vs = await findVisualStudio();
    rows.push([!!vs, "MSVC (target pc)", vs ?? "Visual Studio with C++ not found", "install Visual Studio 2022+ with 'Desktop development with C++'"]);
  } else {
    const cxx = Bun.which("c++") ?? Bun.which("clang++") ?? Bun.which("g++");
    rows.push([!!cxx, "C++ compiler (target sim)", cxx ?? "not found", "install clang or g++"]);
    rows.push([null, "target pc", "builds on Windows only (MSVC); CI does it on windows-latest"]);
  }

  let version = VERSION;
  let projectDir: string | undefined;
  let manifestPath: string | undefined;
  try {
    const p = findProject();
    projectDir = p.dir;
    version = p.manifest.sdk.version;
    manifestPath = p.manifest.sdk.path;
    rows.push([true, "project", `${p.manifest.name} (${p.manifest.id} ${p.manifest.version}), targets ${p.manifest.targets.join(", ")}`]);
  } catch {
    rows.push([null, "project", "none here (shvi new creates one)"]);
  }
  const sdk = locateSdk({ flag: a.opt("sdk"), projectDir, manifestPath, version });
  rows.push([!!sdk, `ScriptHook VI SDK ${version}`, sdk ? `${sdk.dir} (${sdk.how})` : "not installed", `shvi sdk install ${version}`]);

  for (const [ok, what, detail, fix] of rows) {
    const mark = ok === null ? c.dim("·") : ok ? c.green("✓") : c.red("✗");
    log.info(`${mark} ${c.bold(what.padEnd(30))} ${detail}`);
    if (ok === false && fix) log.info(`  ${" ".repeat(30)} ${c.yellow("fix:")} ${fix}`);
  }
}

export async function cmdSdk(a: Args): Promise<void> {
  const sub = a.positional[0] ?? "path";
  if (sub === "install") {
    await installSdk(a.positional[1] ?? VERSION, a.flag("force"));
    return;
  }
  if (sub === "path") {
    let version = a.positional[1] ?? VERSION;
    let projectDir: string | undefined;
    let manifestPath: string | undefined;
    try {
      const p = findProject();
      projectDir = p.dir;
      manifestPath = p.manifest.sdk.path;
      version = a.positional[1] ?? p.manifest.sdk.version;
    } catch {}
    const hit = locateSdk({ flag: a.opt("sdk"), projectDir, manifestPath, version });
    if (!hit) throw new CliError(`SDK ${version} not found (shvi sdk install ${version})`);
    console.log(hit.dir);
    return;
  }
  throw new CliError("shvi sdk path [version] | shvi sdk install [version] [--force]");
}
