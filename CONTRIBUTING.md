# Contribute to ScriptHook VI

You can use, change and share this source code under the [GPL-3.0-or-later](LICENSE) license.
To add a change to this repository, send a pull request (PR). Do not push changes directly to `main`.

## Send a pull request

1. Fork the repository.
2. Make a new branch in your fork.
3. Make your changes. Put only one subject in each PR.
4. Build the project. See [Build](README.md#build).
5. Do the tests. Make sure that all tests pass.
6. Open a PR to the `main` branch.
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

## Release a version

Releases are made by CI when a version bump reaches `main`:

1. In a pull request, set the new version in `project(scripthook_vi VERSION x.y.z)` in `CMakeLists.txt`,
   `"version"` in `tools/shvi-cli/package.json` and the `SHVI_SDK_VERSION_*` macros in
   `sdk/include/shvi/version.h`. All three must match. If the plugin ABI changed, bump `SHVI_ABI_MINOR`
   (or `MAJOR`) in `sdk/include/shvi/shvi.h` too, and say so in the changelog.
2. Add a `## [x.y.z] - <date>` section at the top of `CHANGELOG.md`. It becomes the release notes.
3. Merge. `.github/workflows/release.yml` runs CI, builds the player zips, the SDK and the CLI, tests the
   packaged SDK (every CLI template built, tested and packaged against the unpacked archive on Windows and
   Linux), then tags `vx.y.z` on the merge commit and publishes the release. No release goes out without a
   tested SDK.

A push to `main` whose version already has a release publishes nothing. To rebuild the assets of a
release, run the release workflow by hand on `main`.
