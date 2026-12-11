// shvi deploy: put a built mod where it runs.
//   pc:  copy <id>.asi into <game>/shvi/plugins/                      (--game <folder>)
// PS5 deployment lives in the separate scripthook-vi-ps5 repository.
import { copyFileSync, existsSync, mkdirSync } from "node:fs";
import { basename, join } from "node:path";
import type { Args } from "./args";
import { PS5_MOVED, findProject } from "./project";
import { artifacts } from "./cmd_build";
import { requireSdk } from "./sdk";
import { CliError, log } from "./ui";

export async function cmdDeploy(a: Args): Promise<void> {
  const target = a.opt("target") ?? a.positional[0] ?? (a.opt("game") ? "pc" : "");
  if (target === "ps5" || a.opt("host")) throw new CliError(PS5_MOVED);
  if (target !== "pc") throw new CliError("shvi deploy pc --game <game folder>");

  const project = findProject(a.opt("project") ?? process.cwd());
  const sdk = await requireSdk({ flag: a.opt("sdk"), projectDir: project.dir, manifestPath: project.manifest.sdk.path, version: project.manifest.sdk.version });
  const ctx = { project, sdk, config: a.flag("debug") ? "Debug" : "Release" };

  const game = a.opt("game");
  if (!game) throw new CliError("shvi deploy pc --game <game folder>");
  const { mod } = artifacts(ctx, "pc");
  if (!existsSync(mod!)) throw new CliError(`${mod} not built (shvi build --target pc)`);
  const dest = join(game, "shvi", "plugins");
  mkdirSync(dest, { recursive: true });
  copyFileSync(mod!, join(dest, basename(mod!)));
  log.ok(`copied ${basename(mod!)} to ${dest}`);
}
