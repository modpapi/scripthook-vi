# ScriptHook VI SDK - build a mod for any platform from one source tree.
#
#   cmake_minimum_required(VERSION 3.24)
#   project(my_mod LANGUAGES C CXX)
#   include(<sdk>/sdk/cmake/ShviMod.cmake)       # <sdk> = this repo, or an unpacked shvi-sdk release
#   shvi_add_mod(my_mod SOURCES src/main.cpp)
#
# The platform comes from SHVI_PLATFORM (cache variable):
#   win64  MSVC x64 on Windows (default there)  -> my_mod.asi       install: game/shvi/plugins/
#   sim    any other desktop compiler            -> my_mod.so        install: sim/shvi/plugins/
#
# On win64 and sim the SDK also builds shvi_sim (the offline simulator) and, when the project calls
# enable_testing(), adds a test "<mod>_sim" that loads the mod and runs 300 simulated frames.
# PS5 builds use the separate scripthook-vi-ps5 repository: its SDK add-on (shvi-sdk-ps5-<v>, unpacked
# over this SDK) adds sdk/cmake/ShviModPs5.cmake, sdk/cmake/toolchains/ps5.cmake and the ps5 platform.
include_guard(GLOBAL)

if(SHVI_PLATFORM STREQUAL "ps5")
  if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/ShviModPs5.cmake")
    include("${CMAKE_CURRENT_LIST_DIR}/ShviModPs5.cmake")
    return()
  endif()
  message(FATAL_ERROR "SHVI_PLATFORM=ps5 needs the PS5 SDK add-on: unpack shvi-sdk-ps5-<version> from "
                      "https://github.com/modpapi/scripthook-vi-ps5/releases over this SDK")
endif()

get_filename_component(SHVI_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(SHVI_SDK_INCLUDE "${SHVI_ROOT}/sdk/include")

if(NOT SHVI_PLATFORM)
  if(CMAKE_SYSTEM_NAME STREQUAL "Windows" AND MSVC)
    set(_shvi_default win64)
  else()
    set(_shvi_default sim)
  endif()
  set(SHVI_PLATFORM ${_shvi_default} CACHE STRING "ScriptHook VI target platform: win64 or sim")
endif()
set_property(CACHE SHVI_PLATFORM PROPERTY STRINGS win64 sim)
if(NOT SHVI_PLATFORM MATCHES "^(win64|sim)$")
  message(FATAL_ERROR "SHVI_PLATFORM must be win64 or sim (got '${SHVI_PLATFORM}'. PS5 builds use the separate scripthook-vi-ps5 repository)")
endif()
if(SHVI_PLATFORM STREQUAL "win64" AND NOT MSVC)
  message(FATAL_ERROR "SHVI_PLATFORM=win64 needs MSVC (Visual Studio 2022 or newer, x64)")
endif()
string(TOUPPER ${SHVI_PLATFORM} _SHVI_PLATFORM_UP)

option(SHVI_BUILD_SIM "Build shvi_sim and a <mod>_sim test for every mod (win64, sim)" ON)

set(SHVI_ENGINE_SOURCES
  ${SHVI_ROOT}/src/engine/host.cpp
  ${SHVI_ROOT}/src/engine/scheduler.cpp
  ${SHVI_ROOT}/src/engine/draw.cpp)

# Common compile settings for anything the SDK builds.
function(_shvi_target_defaults tgt)
  set_target_properties(${tgt} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON C_STANDARD 11)
  target_include_directories(${tgt} PRIVATE ${SHVI_SDK_INCLUDE} ${SHVI_ROOT}/src)
  target_compile_definitions(${tgt} PRIVATE SHVI_PLATFORM_${_SHVI_PLATFORM_UP}=1)
  if(MSVC)
    set_target_properties(${tgt} PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_definitions(${tgt} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
    target_compile_options(${tgt} PRIVATE /utf-8 /bigobj $<$<COMPILE_LANGUAGE:CXX>:/permissive->)
  else()
    target_compile_options(${tgt} PRIVATE -fPIC)
  endif()
endfunction()

# The portable engine as a static library (sim runner).
function(shvi_engine_library)
  if(TARGET shvi_engine)
    return()
  endif()
  add_library(shvi_engine STATIC ${SHVI_ENGINE_SOURCES} ${SHVI_ROOT}/src/engine/plugin_loader.cpp)
  _shvi_target_defaults(shvi_engine)
  target_include_directories(shvi_engine PUBLIC ${SHVI_SDK_INCLUDE} ${SHVI_ROOT}/src)
  if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(shvi_engine PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
  endif()
endfunction()

# shvi_sim: the offline simulator (tools/sim/main.cpp).
function(shvi_sim_runner)
  if(TARGET shvi_sim)
    return()
  endif()
  shvi_engine_library()
  add_executable(shvi_sim ${SHVI_ROOT}/tools/sim/main.cpp)
  _shvi_target_defaults(shvi_sim)
  target_link_libraries(shvi_sim PRIVATE shvi_engine)
  if(NOT WIN32)
    set_target_properties(shvi_sim PROPERTIES ENABLE_EXPORTS ON)
  endif()
endfunction()

# shvi_add_mod(<name> SOURCES <files...> [INCLUDES <dirs...>] [DEFINES <defs...>] [LIBS <libs...>]
#              [SIM_ARGS <shvi_sim args...>] [NO_INSTALL])
function(shvi_add_mod name)
  cmake_parse_arguments(M "NO_INSTALL" "" "SOURCES;INCLUDES;DEFINES;LIBS;SIM_ARGS" ${ARGN})
  if(NOT M_SOURCES)
    message(FATAL_ERROR "shvi_add_mod(${name}): SOURCES is required")
  endif()

  if(SHVI_PLATFORM STREQUAL "win64")
    add_library(${name} SHARED ${M_SOURCES})
    set_target_properties(${name} PROPERTIES PREFIX "" SUFFIX ".asi")
    set(_dest game/shvi/plugins)
  else()
    add_library(${name} MODULE ${M_SOURCES})
    set_target_properties(${name} PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden)
    if(WIN32)
      set_target_properties(${name} PROPERTIES SUFFIX ".dll")
    else()
      set_target_properties(${name} PROPERTIES SUFFIX ".so")
    endif()
    set(_dest sim/shvi/plugins)
  endif()
  # Mods built to <build>/shvi/plugins/, the layout shvi_sim and the game expect.
  set_target_properties(${name} PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/shvi/plugins
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/shvi/plugins)
  foreach(cfg Debug Release RelWithDebInfo MinSizeRel)
    string(TOUPPER ${cfg} CFG)
    set_target_properties(${name} PROPERTIES
      LIBRARY_OUTPUT_DIRECTORY_${CFG} ${CMAKE_BINARY_DIR}/shvi/plugins
      RUNTIME_OUTPUT_DIRECTORY_${CFG} ${CMAKE_BINARY_DIR}/shvi/plugins)
  endforeach()

  _shvi_target_defaults(${name})
  if(M_INCLUDES)
    target_include_directories(${name} PRIVATE ${M_INCLUDES})
  endif()
  if(M_DEFINES)
    target_compile_definitions(${name} PRIVATE ${M_DEFINES})
  endif()
  if(M_LIBS)
    target_link_libraries(${name} PRIVATE ${M_LIBS})
  endif()
  if(SHVI_PLATFORM STREQUAL "win64")
    # Every config writes <mod>.pdb next to <mod>.asi, so crash dumps resolve to source lines.
    target_compile_options(${name} PRIVATE /Zi)
    target_link_options(${name} PRIVATE /DEBUG:FULL /OPT:REF /OPT:ICF)
  endif()
  if(NOT M_NO_INSTALL)
    install(TARGETS ${name} RUNTIME DESTINATION ${_dest} LIBRARY DESTINATION ${_dest})
    if(SHVI_PLATFORM STREQUAL "win64")
      install(FILES $<TARGET_PDB_FILE:${name}> DESTINATION ${_dest})
    endif()
  endif()

  if(SHVI_BUILD_SIM)
    shvi_sim_runner()
    if(NOT M_SIM_ARGS)
      set(M_SIM_ARGS --frames 300 --key 30:F4 --key 40:Down --key 50:Return --key 60:Back --key 70:F4)
    endif()
    add_test(NAME ${name}_sim COMMAND shvi_sim $<TARGET_FILE:${name}> ${M_SIM_ARGS})
  endif()
endfunction()

# shvi_add_ps5_loader(): builds the PS5 loader payload. Only the PS5 add-on (ShviModPs5.cmake) defines a
# real one; here it does nothing, so one project file configures on every platform (the shvi CLI's
# templates call it unconditionally).
function(shvi_add_ps5_loader)
endfunction()
