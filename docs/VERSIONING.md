# Versioning and releases

ScriptHook VI makes versions automatically. You write [Conventional Commits](https://www.conventionalcommits.org/)
PR titles. A bot (release-please) works out the next version and the changelog from them. A maintainer
releases by merging the bot's release PR. Nobody edits a version number or `CHANGELOG.md` by hand.

## What has a version

| Version | Where | Who changes it |
|---|---|---|
| **Release** `X.Y.Z` | `version.txt`, `project(VERSION)` in `CMakeLists.txt`, `SHVI_SDK_VERSION_*` in `sdk/include/shvi/version.h` | The release PR only. The release workflow refuses to publish when they disagree. |
| **Plugin ABI** `MAJOR.MINOR` | `SHVI_ABI_MAJOR` / `SHVI_ABI_MINOR` in `sdk/include/shvi/shvi.h` | You, in the PR that changes the ABI (see below). |
| **Game build** | `games/gta6/builds.json`, `nativedb/db/<PE timestamp>/`, `crossmap/*.json` | Not a version of ours. A supported game build is a feature (see [Game builds](#game-builds)). |

One release number covers everything we ship together: the core (`ScriptHookVI.dll` / `.elf`), the
player zips and the SDK (`shvi-sdk-X.Y.Z`). The `shvi` CLI lives in modpapi/shvi with its own versions; each CLI
release names the SDK it targets by default (`shvi.sdk` in its `packages/cli/package.json`).

## Which number goes up

We follow [Semantic Versioning](https://semver.org/). Until 1.0.0, a breaking change raises the minor
number, not the major.

| Change | PR title | Before 1.0 | From 1.0 |
|---|---|---|---|
| Something a mod, a player setup or a script can rely on breaks | `feat(scope)!: ...` or a `BREAKING CHANGE:` footer | 0.**Y**.0 | **X**.0.0 |
| New feature, new native wrapper, new supported game build | `feat(scope): ...` | 0.**Y**.0 | X.**Y**.0 |
| Bug fix, crash fix, a corrected native name or signature | `fix(scope): ...` | 0.Y.**Z** | X.Y.**Z** |
| Faster with no behaviour change | `perf(scope): ...` | 0.Y.**Z** | X.Y.**Z** |
| Docs, tests, refactoring, CI, build scripts | `docs:` `test:` `refactor:` `ci:` `build:` `chore:` | no release | no release |

When a PR mixes several kinds of change, its highest kind decides the bump. Commits of the last four
kinds do not appear in the changelog.

### What counts as breaking

Mark it `!` when any of these is true:

- Plugin ABI: `SHVI_ABI_MAJOR` goes up, so the host refuses mods built for the old major.
- C++ SDK: something in `shvi.hpp`, `ui.hpp`, `vi_ui.hpp` or `natives_*.hpp` is removed or renamed, or
  its signature changes so that mod code no longer compiles. A native that only gets a better name keeps
  its old name as a deprecated alias for one minor release. After that, removing the alias is breaking.
- Players: the install layout, a file name or an option file changes, so that players have to install
  again or move files.
- We stop supporting a game build or a host (larp, VIctory, darner).

Adding things is not breaking: a new function at the end of `shvi_api`, new wrappers, new options with
defaults, support for a new game build.

## The plugin ABI

`shvi_api` can only grow at the end (see the rules at the top of `shvi.h`). In the same PR that changes
it:

- If you add a function at the end of the table, raise `SHVI_ABI_MINOR` by one and title the PR
  `feat(sdk): ...`. Existing mods keep loading.
- If you move, remove or change a field, or change what a function means, raise `SHVI_ABI_MAJOR`, set
  `SHVI_ABI_MINOR` to 0 and title the PR `feat(sdk)!: ...`. Do this only when there is no other way.
  Every mod has to be rebuilt.
- Name the new ABI in the PR description, for example "ABI 1.12: adds `foo_bar`". The release notes
  show the ABI next to the SDK version.

The ABI and the release version are independent. A release can keep ABI 1.11, and a fix release can't
change the ABI.

## Game builds

`games/gta6/builds.json` lists every game build the engine knows. A build's `id` is
`<platform>-<title version>`, for example `xbox-1.0.2.1`. Use it in issues, PR descriptions and release notes.
The `fingerprint` (exe name and PE timestamp) is how the engine and the `shvi` CLI recognise the build.

| `status` | Meaning |
|---|---|
| `supported` | Plugins run on this build. We test releases on it. |
| `experimental` | The profile resolves, but not everything is checked. Say so in the release notes. |
| `dropped` | No longer supported. Keep the entry so that old reports stay readable. |

Rules:

- One release supports several builds. Add the signatures of a new build as more candidates for the same
  target, and keep the candidates of the other supported builds. There are no branches per game version.
- A new build gets its own `nativedb/db/<PE timestamp>/` folder. Do not edit another build's folder for it.
- Adding a build is `feat(gta6): ...`. Correcting a signature or a native name is `fix(...)`. Setting a build
  to `dropped` is breaking: `feat(gta6)!: ...`.
- We support the latest build and the one before it.
- A PR that changes a signature or an offset says, for every `supported` build of that platform, what
  `shvi_scan` reported. CI has no game files, so it cannot check this for you.

CI runs `bun tools/release/release-manifest.ts --check`. It fails when a `nativedb/db` folder or a crossmap
has no entry in the registry, or when an entry disagrees with its crossmap.

## The release manifest

Every release has a `shvi-release.json` asset, written by `tools/release/release-manifest.ts`. It names the
version, the plugin ABI, the game builds from the registry that are not `dropped`, and every package with its
SHA-256 and the install layers of the `shvi` CLI that it serves. Tools read it instead of release notes. Its
`schema` number goes up only when a reader of the old format could not ignore the change.

## Writing the PR title

PRs are squash-merged, and the title becomes the commit on `main` that release-please reads. A check
(`.github/workflows/pr-title.yml`) refuses titles that don't follow this format:

```
<type>(<scope>)<!>: <what changes, lowercase, no full stop>

feat(core): plugin hot reload (shvi\hot_reload.on)
fix(sim): --expect matched text logged after the run ended
feat(sdk)!: shvi_api 2.0, script_wait takes milliseconds
docs: install steps for darner
```

- Scopes: `core`, `sdk`, `pc`, `sim`, `lua`, `js`, `dotnet`, `nativedb`, `gta6`, `hosts`, `release`, `deps`. The
  scope is optional. Use the part that players or mod authors notice.
- Write the subject for the changelog reader, a player or a mod author. Say what changes for them, not
  how you did it.
- One subject per PR, as `CONTRIBUTING.md` asks. A PR that fixes one thing and adds another should be
  two PRs. Otherwise the changelog shows only one of them.
- Commits inside your branch can say anything. Only the PR title counts.

To change how a merged PR shows in the next changelog, edit that PR's description and add:

```
BEGIN_COMMIT_OVERRIDE
fix(core): the corrected text
END_COMMIT_OVERRIDE
```

## How a release happens

1. PRs merge into `main`. After every merge, `.github/workflows/release.yml` opens or updates one PR
   called `chore: release vX.Y.Z`. It contains the version bump in all three files and the new
   `## [X.Y.Z]` section of `CHANGELOG.md`.
2. When you want to release, review that PR. Check that the version and the changelog look right. Before
   you merge, test the build from `main` on the hardware we support (PC game build). See
   `CONTRIBUTING.md`.
3. Merge it. The release workflow runs CI, builds the player zips and the SDK, and checks the
   packaged SDK archive. Then it
   tags `vX.Y.Z` and publishes the release, with the changelog section and an "SDK for mod authors"
   section as the notes. If any step fails, nothing is published. Fix the problem in a new PR and merge
   the release PR again when it has been updated.

Merging the release PR is the only way to release. Don't push `v*` tags, and don't edit versions by hand.

### Special cases

- **Choose the version yourself**, for example for 1.0.0. Put `Release-As: 1.0.0` as a footer in the
  description of a PR (it goes into the squashed commit). The next release PR uses that version.
- **Urgent fix.** Merge the `fix(...)` PR, then merge the release PR. It is a patch release. Don't wait
  for other work.
- **Release again** with the same version (assets were missing or a step failed after publishing). Run
  the release workflow by hand on `main`. It uploads the assets again and replaces the notes.
- **Pre-releases** (`1.0.0-beta.1`) are not set up. Ask before you add them.

## Repository setup (maintainers)

- Settings → Actions → General: allow GitHub Actions to create pull requests (release-please opens the
  release PR).
- Settings → General → Pull Requests: allow squash merging, and use the PR title as the default commit
  message.
- After publishing, `release.yml` sends an `engine-release` event to modpapi/scripthook-vi-ps5, whose
  `engine-bump` workflow then opens the "build on engine vX.Y.Z" PR. This needs `RELEASE_PLEASE_TOKEN` to also
  cover that repository with Contents set to write. Without it, the PS5 repository finds the release at its
  next six-hourly run.
- Optional: add a `RELEASE_PLEASE_TOKEN` secret (a fine-grained token with Contents and Pull requests set
  to write). Without it, the release PR is opened with the default token, and GitHub doesn't run
  `ci.yml` on it. The release workflow still runs the complete CI before it publishes.
