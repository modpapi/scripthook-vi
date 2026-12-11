# Top-level build for SHVI_PLATFORM=sim (Linux/macOS desktop simulator).
# The Windows game core (src/core) is win64 only; everything here is the portable engine,
# the samples built as mods for this platform.
# PS5 builds are in the separate scripthook-vi-ps5 repository.
enable_testing()

shvi_add_mod(hello_engine SOURCES samples/hello_engine/hello_engine.c)
shvi_add_mod(menu_demo SOURCES samples/menu_demo/menu_demo.cpp)
shvi_add_mod(trainer SOURCES samples/trainer/trainer_main.cpp)

# sim: build simulator and mods (tests are defined in cmake/engine.cmake when building with CMakeLists.txt)
install(TARGETS shvi_sim RUNTIME DESTINATION tools)

# PS5-specific tests have been moved to the separate scripthook-vi-ps5 repository.
