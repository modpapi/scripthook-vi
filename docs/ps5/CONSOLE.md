# Console runs

This document tells you how to send ELFs to the jailbroken PS5 (firmware 7.01,
kstuff-lite). It also records what was seen. **Ask the user before every send.**
Each send is a console action.

> This is a research and education project that uses reverse engineering. It shares no
> proprietary files. See [Purpose and rules](../../README.md#purpose-and-rules).

## Setup

- `PS5_HOST` = the console's IP on the LAN. Set it per run. Do not commit it.
- ELF loader: elfldr listens on TCP **9021** (from the user's kstuff-lite
  setup). Send with:

      nc -q0 $PS5_HOST 9021 < <file>.elf

  or `make -C payload test PS5_HOST=<ip>` (uses the SDK's prospero-deploy).

- Use story mode and offline only. Keep the console off PSN while modded.

## Task 3 - hello_world smoke test

- [ ] Build the SDK sample `hello_world.elf` and send it. It must print its
      output on klog or a notification. This confirms the loader path before our
      payload.

Result: _pending user console run._

## Task 4 - injector payload

Payload: `payload/build/shvi_inject.elf` (built; `make -C payload`).

- [ ] **No-game run** (game closed): send the payload. Expected notification:
      `shvi: game process not found`, and nothing else.
- [ ] **Injection run** (game in story mode, offline): send the payload.
      Expected: the notification `shvi: injected into pid <pid>, wrote
      /data/shvi/hello.log (fd <fd>)`. The file contains
      `hello from inside GTA VI pid=<pid>`. The game still runs 60 s later.
- [ ] **Re-send**: a second line in the log and a second fd. The game still runs.

Result: _pending user console run._

### First-run unknowns to confirm on hardware

These items follow known-good homebrew patterns, but we did not run them here
yet:

1. **Process name match.** `find_game` matches `ki_comm` / `ki_tdname` against
   `eboot.bin` (override with argv[1]). Confirm the game's actual comm with the
   SDK `ps` payload. Adjust the default if it differs.
2. **libkernel symbol resolution.** `resolve()` tries the module basenames
   `libkernel.sprx`, `libkernel_sys.sprx`, ... for `open`/`write`/`close`. If
   it logs `resolve ... failed`, read the real module name and symbols from the
   `ps`/dynlib output and update the list.
3. **Borrowed-thread return trampoline.** The int3 sits at the ELF entry
   (`kernel_dynlib_entry_addr`). If the game crashes on the call, check that
   the entry page is executable and that the code catches the SIGTRAP cleanly.

Read `/data/shvi/hello.log` after a run through the console's FTP (port 1337 on
most setups) or a small `cat` payload.
