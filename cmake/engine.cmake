# Portable engine pieces built inside the Windows (win64) tree: the simulator and engine tests.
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

# Engine unit tests (scheduler, host ABI contract).
add_executable(shvi_engine_tests tests/engine/engine_tests.cpp)
_shvi_target_defaults(shvi_engine_tests)
target_link_libraries(shvi_engine_tests PRIVATE shvi_engine)
add_test(NAME engine_unit COMMAND shvi_engine_tests)

# PS5-specific tests have been moved to the separate scripthook-vi-ps5 repository.
