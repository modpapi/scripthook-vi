# Top-level build for SHVI_PLATFORM=sim (Linux/macOS desktop).
# The Windows game core (src/core) is win64 only; everything here is the portable engine and the
# samples built as mods for this platform. PS5 builds live in the scripthook-vi-ps5 repository.
enable_testing()

shvi_add_mod(hello_engine SOURCES samples/hello_engine/hello_engine.c)
shvi_add_mod(menu_demo SOURCES samples/menu_demo/menu_demo.cpp)
shvi_add_mod(trainer SOURCES samples/trainer/trainer_main.cpp)

# Lua / JavaScript / .NET script runtimes (docs/SCRIPTING.md).
shvi_sim_runner()
include(${CMAKE_CURRENT_LIST_DIR}/script.cmake)

# The same engine checks as the Windows tree runs (cmake/engine.cmake), minus the Windows core.
install(TARGETS shvi_sim RUNTIME DESTINATION tools)
add_test(NAME sim_hello_engine_hash COMMAND shvi_sim $<TARGET_FILE:hello_engine> --frames 400
         --expect "SDK = 0x" --expect "hello_engine: running on GTA VI (simulated)")
add_test(NAME sim_trainer_menu COMMAND shvi_sim $<TARGET_FILE:trainer> --frames 240 --bind-all --draw
         --key 30:F4 --key 60:Down --expect "trainer: started")
add_test(NAME sim_guard_latch COMMAND shvi_sim $<TARGET_FILE:menu_demo> --frames 120 --block-at 60
         --expect "online guard latched")

# Engine unit tests (scheduler, host ABI contract).
add_executable(shvi_engine_tests tests/engine/engine_tests.cpp)
_shvi_target_defaults(shvi_engine_tests)
target_link_libraries(shvi_engine_tests PRIVATE shvi_engine)
add_test(NAME engine_unit COMMAND shvi_engine_tests)
