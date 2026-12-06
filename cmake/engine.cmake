# Portable engine pieces built inside the Windows (win64) tree: the simulator and desktop builds of the
# PS5 runtime, so both are compiled and tested on every PC build too.
shvi_engine_library()
shvi_sim_runner()
install(TARGETS shvi_sim RUNTIME DESTINATION tools)

# hello_engine in the simulator: the sim answers STRING_HASH exactly, so the mod's own check must agree.
add_test(NAME sim_hello_engine_hash COMMAND shvi_sim $<TARGET_FILE:hello_engine> --frames 400 --frame-ms 16
         --expect "SDK = 0x" --expect "hello_engine: running on GTA VI (simulated)")
# The trainer's menu, driven by keys, drawn as text by the sim (UI_DRAW_TEXT).
add_test(NAME sim_trainer_menu COMMAND shvi_sim $<TARGET_FILE:trainer> --frames 240 --bind-all --draw
         --key 30:F4 --key 60:Down --expect "trainer: started")
# Online guard: latching stops every script; the run must still end cleanly.
add_test(NAME sim_guard_latch COMMAND shvi_sim $<TARGET_FILE:menu_demo> --frames 120 --block-at 60
         --expect "online guard latched")

# Engine unit tests (scheduler, host ABI contract, PS5 pad mapping).
add_executable(shvi_engine_tests tests/engine/engine_tests.cpp ${SHVI_ROOT}/platforms/ps5/runtime/pad_map.c)
_shvi_target_defaults(shvi_engine_tests)
target_include_directories(shvi_engine_tests PRIVATE ${SHVI_ROOT}/platforms/ps5/runtime)
target_link_libraries(shvi_engine_tests PRIVATE shvi_engine)
add_test(NAME engine_unit COMMAND shvi_engine_tests)

# The PS5 menu renderer (UI_* capture, draw list, CPU rasterizer): platforms/ps5/runtime/draw.h.
add_executable(shvi_ps5_draw_tests tests/ps5/draw_tests.cpp ${SHVI_ROOT}/platforms/ps5/runtime/draw.cpp)
_shvi_target_defaults(shvi_ps5_draw_tests)
target_include_directories(shvi_ps5_draw_tests PRIVATE ${SHVI_ROOT}/platforms/ps5/runtime)
target_link_libraries(shvi_ps5_draw_tests PRIVATE shvi_engine)
add_test(NAME ps5_draw COMMAND shvi_ps5_draw_tests)

# The GPU overlay (the menu through the game's script-graphics list, our own texture): runtime/gpu_overlay.h.
add_executable(shvi_ps5_gpu_overlay_tests tests/ps5/gpu_overlay_tests.cpp ${SHVI_ROOT}/platforms/ps5/runtime/gpu_overlay.cpp
               ${SHVI_ROOT}/platforms/ps5/runtime/draw.cpp)
_shvi_target_defaults(shvi_ps5_gpu_overlay_tests)
target_include_directories(shvi_ps5_gpu_overlay_tests PRIVATE ${SHVI_ROOT}/platforms/ps5/runtime)
target_link_libraries(shvi_ps5_gpu_overlay_tests PRIVATE shvi_engine)
add_test(NAME ps5_gpu_overlay COMMAND shvi_ps5_gpu_overlay_tests)

# The x86-64 detour engine the PS5 hooks share (platforms/ps5/payload/detour.h): pure C, no console.
add_executable(shvi_ps5_detour_tests tests/ps5/detour_tests.c ${SHVI_ROOT}/platforms/ps5/payload/detour.c)
target_include_directories(shvi_ps5_detour_tests PRIVATE ${SHVI_ROOT}/platforms/ps5/payload)
add_test(NAME ps5_detour COMMAND shvi_ps5_detour_tests)

# The pure ELF image analyzer the loader maps mod images with (platforms/ps5/payload/elfmap.h).
add_executable(shvi_ps5_elfmap_tests tests/ps5/elfmap_tests.c ${SHVI_ROOT}/platforms/ps5/payload/elfmap.c)
target_include_directories(shvi_ps5_elfmap_tests PRIVATE ${SHVI_ROOT}/platforms/ps5/payload)
add_test(NAME ps5_elfmap COMMAND shvi_ps5_elfmap_tests)

# The game-profile resolver (signatures, RVA fill, tick call-site walk, control page).
add_executable(shvi_ps5_profile_tests tests/ps5/profile_tests.c ${SHVI_ROOT}/platforms/ps5/payload/profile.c)
target_include_directories(shvi_ps5_profile_tests PRIVATE ${SHVI_ROOT}/platforms/ps5/payload)
add_test(NAME ps5_profile COMMAND shvi_ps5_profile_tests)

# The native-handler call layout the per-frame control block + sound paths use, and the handler sweep
# (driven by the loader's one pass over text, payload/scan.h).
add_executable(shvi_ps5_native_call_tests tests/ps5/native_call_tests.c ${SHVI_ROOT}/platforms/ps5/runtime/native_call.c
                                          ${SHVI_ROOT}/platforms/ps5/payload/scan.c
                                          ${SHVI_ROOT}/platforms/ps5/payload/profile.c)
target_include_directories(shvi_ps5_native_call_tests PRIVATE ${SHVI_ROOT}/platforms/ps5/runtime
                                                              ${SHVI_ROOT}/platforms/ps5/payload)
add_test(NAME ps5_native_call COMMAND shvi_ps5_native_call_tests)

# The loader's signature engine (the C port of src/core/pattern.h): payload/scan.h.
add_executable(shvi_ps5_scan_tests tests/ps5/scan_tests.c ${SHVI_ROOT}/platforms/ps5/payload/scan.c
                                   ${SHVI_ROOT}/platforms/ps5/payload/profile.c)
target_include_directories(shvi_ps5_scan_tests PRIVATE ${SHVI_ROOT}/platforms/ps5/payload)
add_test(NAME ps5_scan COMMAND shvi_ps5_scan_tests)

# Resolving a game build (natives by id + the PS5 signature set, at most one pass): payload/resolve.h.
# Set SHVI_PS5_GAME_ELF=<game_prospero_master.elf> to run it against the real image, hints on and off.
add_executable(shvi_ps5_resolve_tests tests/ps5/resolve_tests.cpp ${SHVI_ROOT}/platforms/ps5/payload/resolve.c
               ${SHVI_ROOT}/platforms/ps5/payload/scan.c ${SHVI_ROOT}/platforms/ps5/payload/profile.c
               ${SHVI_ROOT}/platforms/ps5/payload/targets_ps5.c ${SHVI_ROOT}/platforms/ps5/runtime/natives_ps5.cpp
               ${SHVI_ROOT}/platforms/ps5/runtime/native_call.c)
_shvi_target_defaults(shvi_ps5_resolve_tests)
target_include_directories(shvi_ps5_resolve_tests PRIVATE ${SHVI_ROOT}/platforms/ps5/runtime
                                                          ${SHVI_ROOT}/platforms/ps5/payload)
target_link_libraries(shvi_ps5_resolve_tests PRIVATE shvi_engine)
add_test(NAME ps5_resolve COMMAND shvi_ps5_resolve_tests)

# The PS5 native backend (generated table, loader verdicts, game-thread gate): platforms/ps5/runtime/natives_ps5.h.
add_executable(shvi_ps5_natives_tests tests/ps5/natives_tests.cpp ${SHVI_ROOT}/platforms/ps5/runtime/natives_ps5.cpp
                                      ${SHVI_ROOT}/platforms/ps5/runtime/native_call.c)
_shvi_target_defaults(shvi_ps5_natives_tests)
target_include_directories(shvi_ps5_natives_tests PRIVATE ${SHVI_ROOT}/platforms/ps5/runtime)
target_link_libraries(shvi_ps5_natives_tests PRIVATE shvi_engine)
add_test(NAME ps5_natives COMMAND shvi_ps5_natives_tests)

add_executable(shvi_ps5_flip_tests tests/ps5/flip_tests.c ${SHVI_ROOT}/platforms/ps5/runtime/flip.c)
target_include_directories(shvi_ps5_flip_tests PRIVATE ${SHVI_ROOT}/platforms/ps5/runtime)
add_test(NAME ps5_flip COMMAND shvi_ps5_flip_tests)

# The Scaleform/GFx scene builder (draw::Frame -> AS3 display-object ops); the game backend is PS5-only
# and compiled out, so only the portable translation is linked.
add_executable(shvi_ps5_scaleform_tests tests/ps5/scaleform_tests.cpp ${SHVI_ROOT}/platforms/ps5/runtime/draw_scaleform.cpp)
_shvi_target_defaults(shvi_ps5_scaleform_tests)
target_include_directories(shvi_ps5_scaleform_tests PRIVATE ${SHVI_ROOT}/platforms/ps5/runtime)
target_link_libraries(shvi_ps5_scaleform_tests PRIVATE shvi_engine)
add_test(NAME ps5_scaleform COMMAND shvi_ps5_scaleform_tests)

# The PS5 runtime + a mod as one image, built for the desktop: the same "dry run" a console runs.
function(shvi_ps5_dryrun_test name mod_source)
  add_executable(${name} ${mod_source} ${SHVI_ENGINE_SOURCES} ${SHVI_PS5_RUNTIME_SOURCES})
  _shvi_target_defaults(${name})
  target_include_directories(${name} PRIVATE ${SHVI_ROOT}/platforms/ps5/runtime)
  add_test(NAME ${name} COMMAND ${name} ${ARGN})
endfunction()
shvi_ps5_dryrun_test(ps5_dryrun_hello samples/hello_engine/hello_engine.c 2)
shvi_ps5_dryrun_test(ps5_dryrun_trainer samples/trainer/trainer_main.cpp 3 menu)
set_tests_properties(ps5_dryrun_hello PROPERTIES PASS_REGULAR_EXPRESSION "mod: shvi_plugin_load -> 0.*dry run done")
set_tests_properties(ps5_dryrun_trainer PROPERTIES PASS_REGULAR_EXPRESSION "trainer: key open -> menu open.*menu frame: [1-9][0-9]* item.*dry run done, 180 frames, 1 script")
