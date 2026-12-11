# Contribute to ScriptHook VI

You can use, change and share this source code under the [GPL-3.0-or-later](LICENSE) license.
To add a change to this repository, send a pull request (PR). Do not push changes directly to `main`.

## Send a pull request

1. Fork the repository.
2. Make a new branch in your fork.
3. Make your changes. Put only one subject in each PR.
4. Build the project. See [Build](README.md#build).
5. Do the tests. Make sure that all tests pass.
6. Open a PR to the `main` branch. Give it a [Conventional Commits](https://www.conventionalcommits.org/)
   title, such as `feat(core): ...` or `fix(ps5): ...`. We squash-merge, so the title picks the next
   version and becomes the changelog entry. See [Versioning](docs/VERSIONING.md).
7. In the PR, tell us what you changed and why.
8. Tell us how you did a test of the change. Give the platform and the game version.

We examine each PR. We can ask for changes before we merge it.

## License of your contribution

When you send a PR, you agree to these conditions:

- Your code has the GPL-3.0-or-later license.
- Your changes to `nativedb/db/` have the CC BY 4.0 license.
- You have the right to give this license.

## Project rules

These rules apply to the contributions that we accept. They do not add conditions to the license.

- The project is for research and education. It is non-commercial.
- Support story mode and offline use only.
- Do not add game files, decompiled game code or encryption keys.
- Do not add code that bypasses anti-cheat or DRM systems.

## Versions and releases

Don't change version numbers or `CHANGELOG.md` in your PR. The full rules are in
[docs/VERSIONING.md](docs/VERSIONING.md). In short:

- Your PR title decides the bump. `fix:` makes a patch release. `feat:` makes a minor release. `!` (a
  breaking change) makes a major release, or a minor release before 1.0.
- If you change the plugin ABI, raise `SHVI_ABI_MINOR` (or `SHVI_ABI_MAJOR`) in
  `sdk/include/shvi/shvi.h` in the same PR.
- After each merge, release-please keeps a `chore: release vX.Y.Z` PR open. It holds the version bump and
  the changelog section.

To release, a maintainer merges that release PR. `.github/workflows/release.yml` then runs CI, builds the
player zips, the SDK and the CLI, and tests the packaged SDK (every CLI template is built, tested and
packaged against the unpacked archive on Windows and Linux). Then it tags `vX.Y.Z` on the merge commit and
publishes the release. No release goes out without a tested SDK.

A push to `main` whose version already has a release publishes nothing, and only refreshes the
release PR. To rebuild the assets of a release, run the release workflow by hand on `main`.
