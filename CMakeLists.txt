cmake_minimum_required(VERSION 3.16)
project(GoodBoy LANGUAGES CXX)

# Use any compatible installed SDL3 first. Otherwise, build the exact
# release tested with GoodBoy, as part of this same CMake build.
find_package(SDL3 3.2 CONFIG QUIET)
if(NOT TARGET SDL3::SDL3)
    message(STATUS "Compatible SDL3 not found; fetching SDL3 3.4.0")
    include(FetchContent)
    if(POLICY CMP0135)
        cmake_policy(SET CMP0135 NEW)
    endif()
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "Build SDL's test library")
    set(SDL_TESTS OFF CACHE BOOL "Build SDL's tests")
    set(SDL_EXAMPLES OFF CACHE BOOL "Build SDL's examples")
    FetchContent_Declare(SDL3
        URL https://www.libsdl.org/release/SDL3-3.4.0.tar.gz
        URL_HASH SHA256=082cbf5f429e0d80820f68dc2b507a94d4cc1b4e70817b119bbb8ec6a69584b8
        TLS_VERIFY TRUE
    )
    FetchContent_MakeAvailable(SDL3)
else()
    message(STATUS "Using installed SDL3 ${SDL3_VERSION}")
endif()
find_package(Threads REQUIRED)

add_executable(GoodBoy
    src/apu.cpp src/cart.cpp src/cpu.cpp src/cpu_instructions.cpp
    src/debug_log.cpp src/dma.cpp src/emulator_core.cpp src/gfx.cpp
    src/interrupts.cpp src/joypad.cpp src/link_bgb.cpp src/main.cpp
    src/memory_bus.cpp src/options.cpp src/ppu.cpp src/rtc.cpp
    src/serial.cpp src/timer.cpp src/timing_debug.cpp
)
target_compile_features(GoodBoy PRIVATE cxx_std_20)
set_target_properties(GoodBoy PROPERTIES CXX_EXTENSIONS OFF)
target_link_libraries(GoodBoy PRIVATE SDL3::SDL3 Threads::Threads)
if(WIN32)
    target_link_libraries(GoodBoy PRIVATE ws2_32)
    target_compile_definitions(GoodBoy PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# Copy the actual shared-library runtime (installed or fetched) to the
# executable's output directory, including multi-configuration builds.
if(WIN32)
    get_target_property(SDL3_TYPE SDL3::SDL3 TYPE)
    if(SDL3_TYPE STREQUAL "SHARED_LIBRARY")
        add_custom_command(TARGET GoodBoy POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:SDL3::SDL3>" "$<TARGET_FILE_DIR:GoodBoy>")
    endif()
endif()
