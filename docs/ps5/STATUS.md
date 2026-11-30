# Status

## Done

- **Mod runtime RUNNING INSIDE GTA VI, end-to-end on hardware** (2026-11-30): `shvi_mapstart.elf`
  (`-DSHVI_FORCE_MAP_IMAGE`) maps `trainer.elf` into GTA VI, runs its constructors, bootstraps the SDK
  CRT's libc, runs `shvi_ps5_runtime_start`, and the mod's plugin loads — klog from the game process:
  `[pid:129] [shvi] ScriptHook VI PS5 runtime: ABI 1.7, platform ps5` / `[shvi] mod: shvi_plugin_load
  -> 0` / `init 0, runtime_start -> 0, RESIDENT`. Game alive. Three bugs fixed to get here:
  1. **Executable mapping** (`imgmap.c`): `kernel_mprotect` (SDK `kernel_set_vmem_protection`) only
     rewrites one protection byte per *whole vm_map entry* and never splits, so flipping each segment of
     the single-`mmap` image hit the same entry and the last data-RW poke clobbered text's R-X (first
     instruction fetch faulted). Fix, matching ps5-payload-dev elfldr: exec segment → `kernel_mprotect`
     (byte-poke; the real `mprotect` syscall rejects +EXEC on anon under W^X), non-exec segments → the
     real `mprotect` syscall (new `remote_mprotect`, which splits the entry + runs `pmap_protect`). Text
     is the first PT_LOAD, so it ends isolated at R-X and is never re-coalesced. `post-protect exec seg
     0 -> readback 5` persists.
  2. **CRT libc bootstrap** (`shvi_image_crt_init`): imgmap runs init_array + the entry only, never the
     ELF `_start`, so the SDK libc's runtime-resolved `.bss` dispatch pointers (`ptr_syscall`,
     `vsnprintf`, …) stayed null and `klog_printf` null-called. Fix seeds `ptr_syscall` = `getpid + 0xa`
     (the libkernel syscall gate `__crt_syscall_init` uses; sanity-checked `0f 05`) and writes the
     `.bss` dispatch pointers directly with the payload-side `shvi_dlsym_game` resolver (the in-game
     `sys_dynlib_dlsym` syscall that `__klog_init` uses fails for `vsnprintf` inside GTA VI). CRT symbol
     addresses come from `shvi_elf_find_any_symbol` (new `.symtab` section-header parser; they are not in
     `.dynsym`).
  3. **Call stack + cleanup** (`main.c`): the start call runs on a dedicated mmap'd 256 KiB stack (the
     borrowed game thread has no deep headroom); failure-path munmaps run on the thread's scratch stack
     (`stack_top = 0`), not the call stack they free, so a failed run no longer leaks the image (which
     had exhausted the game's ~3-4 MiB mmap budget after ~3 sends). A stack-dump in `remote_call`'s fault
     path (`[rsp]` = caller return address) pinpoints null-call sites.

  Next hardware step: the hooks (tick detour → `runtime_frame`, pad GOT hook, Scaleform draw). To
  re-test the mapping run, restart GTA VI first — re-sending while the image is RESIDENT hits the
  `g_host != 0` guard (`runtime_start` → `SHVI_E_INVALID_ARG`) and leaks a second image.

- **Image analyzer + import preflight + remote mapper** (2026-11-27): the loader can now parse a mod
  ELF and map it into the game.
  - `elfmap.c/.h` (pure, host-tested): parses an ET_DYN x86-64 image into load segments, relocations
    (incl. per-reloc weak flag), exports, undefined imports and the `DT_INIT_ARRAY` constructor list.
  - `dynsym.c/.h`: `shvi_dlsym_game` resolves a symbol across the game's loaded modules.
  - **Import preflight, on hardware**: `shvi_preflight.elf` (read-only) parsed `trainer.elf` and
    resolved every import against GTA VI — **110 imports, 0 blocking unresolved, 1 weak-optional**
    (`shvi_plugin_unload`, correctly classified). This answers the open question: the full
    C++/libc/pthread runtime resolves **dynamically** against the game's modules, so no static-linking
    of the mod image is needed. Game alive before and after.
  - `imgmap.c/.h` + `inject.c` refactor (remote-call engine exposed): `shvi_map_image` remote-`mmap`s
    the span, `kernel_proc_copyin`s the segments, applies relocations at the base, and flips each
    segment to its final protection with `kernel_mprotect`.
  - **Map-image, on hardware**: `shvi_mapstart.elf` mapped the whole trainer image into GTA VI at
    `0x20015c000` with **no crash and no unresolved symbols — game alive**. The mapper (the hard part)
    is proven. Entry point was NOT yet called: `shvi_ps5_runtime_start` was absent from the mod's
    `.dynsym`, so the export lookup returned 0. Fixed in source (not yet re-verified on console):
    `ShviMod.cmake` now links mod images with `-Wl,--export-dynamic`, and `shvi_elf_find_export` bounds
    its scan by `DT_STRSZ` (the GNU layout puts `.gnu.hash` between `.dynsym` and `.dynstr`). Next
    session: rebuild `trainer.elf`, re-send, confirm the `[shvi] ... ABI ...` banner.

- **Task 1** - ps5-payload-sdk v0.50 installed in WSL; hello_world builds; SDK
  header API recorded in `SDK_NOTES.md`.
- **Task 2** - project scaffold; `tools/self2elf.py` converts the eboot fake
  SELF to a plain ELF (`work/game_prospero_master.elf`). Host tests pass.
- **Task 4 (build)** - injector payload builds clean (`payload/build/shvi_inject.elf`,
  `-Wall -Wextra`, no warnings):
  - `proc.c` / `proc_select.c` - find the game process (sysctl KERN_PROC +
    pure selection policy; 6 host unit tests pass).
  - `inject.c` - borrowed-thread remote-call engine; realizes the hello
    milestone by remote-calling the game's `open`/`write`/`close`.
  - `main.c` - entry: find game, mkdir `/data/shvi`, inject, notify.

- **Flip-buffer probe** (2026-11-27, on hardware): `shvi_probe.elf` read GTA VI's two
  3840x2160 R8G8B8A8 flip buffers. They are tiled GFX10 `SW_64K_R_X` (16 pipes,
  pipe/bank xor 0), and the renderer now draws tiled pixels
  (`SHVI_PS5_TILE_GFX10_64K_R_X`, host-tested and checked on the real dump). See
  `platforms/ps5/README.md`, "Drawing".

- **Remote-call pipeline, on hardware** (2026-11-27, via Padpilot stream + klog): the loader
  finds GTA VI, attaches, and remote-calls functions inside it, then detaches with the game still
  running (verified live on the Remote Play stream across several runs). Two findings:
  - `find_game` was ambiguous on real hardware: `SceMediaCoreServer` borrows the game's `eboot.bin`
    main-thread name, so matching comm/tdname equally found two processes and returned "not found".
    Fixed: `shvi_select_game_pid` now tries fields strongest-first (app **title id** → **comm** →
    **tdname**); comm uniquely identifies the game. `proc.c` fills the title id from
    `sceKernelGetAppInfo`. New host tests cover the exact hardware lineup.
  - The hello milestone's in-game `open("/data/shvi/hello.log")` returns -1: the game's sandbox
    filesystem namespace differs from the payload's, so that path is not writable from inside the
    game. The attach/call/restore pipeline is nonetheless proven; code mapping copies bytes with
    `kernel_proc_copyin` and does not need the game's fs access.

- **W^X code-mapping primitive, on hardware** (2026-11-27): `shvi_jit_selftest.elf` mapped an
  anonymous page in GTA VI, wrote a `mov eax,0x5176; ret` stub with `kernel_proc_copyin`, flipped it
  to R-X with `kernel_mprotect` (a kernel page-table write the W^X *syscall* check cannot veto),
  remote-called it and got `0x5176` back, then unmapped and detached — game still running. This is
  the primitive the hooks rely on. Built from `main.c` with `-DSHVI_FORCE_JIT_SELFTEST` (the ELF
  loader passes no argv).

## Blocked on a console run (ask the user first)

- **Task 3** - send `hello_world.elf` to elfldr (optional now; the loader path is proven).
- **Hook install** - with the runtime now resident and running in GTA VI (see Done, 2026-11-30),
  the next hardware step is the flip/tick/pad hooks (tick detour → `runtime_frame`, pad GOT hook,
  Scaleform draw). Do it carefully (it runs our bytes on a game thread).

## Deviations from the plan

- The plan's inject path (remote `mmap` RW + copy a `stub.S` + `mprotect` RX +
  run) assumes RWX anonymous memory. PS5 enforces W^X, so executable allocation
  is a JIT dance deferred to the code-mapping task. Milestone 1 instead
  remote-calls the game's own already-executable `open`/`write`/`close`, which
  exercises the same attach/run/restore pipeline. No `stub.S`.

## Direction (2026-11-29): the in-game model

The PS5 platform now targets running the menu **inside the game**: one self-contained ELF, kernel-direct
memory, three hooks (pad GOT, once-per-frame native call-site, HUD callback), and **drawing through the
game's own Scaleform HUD movie**.

The one build-specific input is the address table `platforms/ps5/runtime/game_profile.h`
(`shvi_ps5_game_profile`), passed to the runtime through a shared control page.

**Profile partly resolved (2026-11-29)** against `analysis/gta6_ps5` (the IDA 9.5 db + ELF): GFx
CreateObject/SetMember/GetMember/Invoke, DISABLE_CONTROL_ACTION, PLAYER_PED_ID (tick anchor), the pad GOT
slot, and the HUD notification methods. SetMember and Invoke are confirmed by an offline RIP-xref sweep of the
member-name strings; entries tagged [derived] in the header still need confirming at runtime. Still TODO
(data globals): `flip_hook_slot` (the draw-hook site), `hud_movie_root` and `txd_store`; these want an
IDA 9.5 session (local IDA is 9.0 and refuses the db). The CPU rasterizer (`runtime/draw.cpp`) stays as the
fallback until the Scaleform backend lands.

## Next (later plans)

- **Step 1 — single ELF**: embed the mod image into the loader so one file does everything; map the
  embedded bytes instead of `/data/shvi/mods/*.elf`. Build-only, testable now.
- **Step 2 — profile seam**: loader allocates + fills the control page; runtime reads it.
- **Steps 3–5 — hooks + Scaleform draw** (need a PS5 dump for the profile): tick-callsite detour →
  `runtime_frame`; pad GOT hook → `runtime_pad` + `DisableControls`; `runtime/draw_scaleform.cpp` + HUD tick.
- Port the signature targets and the native table against `work/game_prospero_master.elf`.
