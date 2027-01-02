# The engine for Android: the portable core, FluidLite as its source, Oboe as its output,
# and no plugin hosting. Built by the android target of build.gradle.kts; the desktop
# library is native/Makefile's.
cmake_minimum_required(VERSION 3.22.1)
project(tonewire VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)

# Low-latency output. Pinned to the version the apps' catalogs name.
FetchContent_Declare(oboe GIT_REPOSITORY https://github.com/google/oboe.git GIT_TAG 1.10.0)
FetchContent_MakeAvailable(oboe)

# FluidLite: FluidSynth without GLib, which builds for a phone. Pinned to the commit the
# iOS build compiles too, so both phones run the same synthesizer.
set(ENABLE_SF3 ON CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(fluidlite
    GIT_REPOSITORY https://github.com/divideconcept/FluidLite.git
    GIT_TAG        4a01cf1c67419e71da971d209f2855bbf4f3bab8)
FetchContent_MakeAvailable(fluidlite)

add_library(tonewire SHARED
    tonewire_audio.c
    tonewire_effects.c
    tonewire_chain.c
    tonewire_tracks.c
    tonewire_limiter.c
    tonewire_plugins_none.c
    tonewire_synth_fluidsynth.c
    tonewire_synth_fluidlite.c
    tonewire_device_oboe.cpp
    tonewire_jni.c)

target_include_directories(tonewire PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${fluidlite_SOURCE_DIR}/include
    ${fluidlite_BINARY_DIR})

target_link_libraries(tonewire oboe fluidlite-static android log OpenSLES m)

target_compile_options(tonewire PRIVATE
    -Wall -Wextra
    $<$<COMPILE_LANGUAGE:C>:-Werror>
    $<$<CONFIG:Release>:-O3>)

set_property(TARGET tonewire PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
