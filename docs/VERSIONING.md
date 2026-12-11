# Versioning and releases

ScriptHook VI makes versions automatically. You write [Conventional Commits](https://www.conventionalcommits.org/)
PR titles. A bot (release-please) works out the next version and the changelog from them. A maintainer
releases by merging the bot's release PR. Nobody edits a version number or `CHANGELOG.md` by hand.

## What has a version

| Version | Where | Who changes it |
|---|---|---|
| **Release** `X.Y.Z` | `version.txt`, `project(VERSION)` in `CMakeLists.txt`, `tools/shvi-cli/package.json`, `SHVI_SDK_VERSION_*` in `sdk/include/shvi/version.h` | The release PR only. The release workflow refuses to publish when they disagree. |
| **Plugin ABI** `MAJOR.MINOR` | `SHVI_ABI_MAJOR` / `SHVI_ABI_MINOR` in `sdk/include/shvi/shvi.h` | You, in the PR that changes the ABI (see below). |
| **Game build** | `nativedb/db/<PE timestamp>/`, `crossmap/*.json` | Not a version of ours. A supported game build is a feature (see below). |

One release number covers everything we ship together: the core (`ScriptHookVI.dll` / `.elf`), the
player zips, the SDK (`shvi-sdk-X.Y.Z`) and the `shvi` CLI. Version X.Y.Z of the shvi CLI creates mods
against SDK X.Y.Z.

## Which number goes up

We follow [Semantic Versioning](https://semver.org/). Until 1.0.0, a breaking change raises the minor
number, not the major.

| Change | PR title | Before 1.0 | From 1.0 |
|---|---|---|---|
| Something a mod, a player setup or a script can rely on breaks | `feat(scope)!: ...` or a `BREAKING CHANGE:` footer | 0.**Y**.0 | **X**.0.0 |
| New feature, new native wrapper, new supported game build, new CLI command | `feat(scope): ...` | 0.**Y**.0 | X.**Y**.0 |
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
- `shvi` CLI: a command or flag is removed or renamed, or the `shvi.json` format changes so that existing
  projects stop building.
- Players: the install layout, a file name or an option file changes, so that players have to install
  again or move files.
- We stop supporting a game build or a host (larp, VIctory, darner, PS5 firmware).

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

## Writing the PR title

PRs are squash-merged, and the title becomes the commit on `main` that release-please reads. A check
(`.github/workflows/pr-title.yml`) refuses titles that don't follow this format:

```
<type>(<scope>)<!>: <what changes, lowercase, no full stop>

feat(core): plugin hot reload (shvi\hot_reload.on)
fix(ps5): pad hook lost after the game resumes from rest mode
feat(sdk)!: shvi_api 2.0, script_wait takes milliseconds
docs: install steps for darner
```

- Scopes: `core`, `sdk`, `cli`, `ps5`, `pc`, `sim`, `nativedb`, `gta6`, `hosts`, `release`, `deps`. The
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
   called `chore: release vX.Y.Z`. It contains the version bump in all four files and the new
   `## [X.Y.Z]` section of `CHANGELOG.md`.
2. When you want to release, review that PR. Check that the version and the changelog look right. Before
   you merge, test the build from `main` on the hardware we support (PC game build, PS5). See
   `CONTRIBUTING.md`.
3. Merge it. The release workflow runs CI, builds the player zips, the SDK and the CLI, and tests the
   packaged SDK (it builds, tests and packages a mod from every CLI template against the archive). Then it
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
- Optional: add a `RELEASE_PLEASE_TOKEN` secret (a fine-grained token with Contents and Pull requests set
  to write). Without it, the release PR is opened with the default token, and GitHub doesn't run
  `ci.yml` on it. The release workflow still runs the complete CI before it publishes.
