cmake_minimum_required(VERSION 3.20)

# ============================================================================
# Xbox games of this repo (games/<id>/) - static recompilation, macOS host (Metal).
#
#   cmake -S engine -B build/<id> -DGAME=<id> -DRECOMP_GEN_DIR=<lifted code>   one game: <id>_recomp
#   cmake -S engine -B build/tests                                             only the shared tests
#
# The shared engine (xboxrecomp, src/apple, src/common, ../overlay) holds no game names or addresses; a game folder
# brings its sources, overlay table and tests in games/<id>/game.cmake.
# ============================================================================

project(xbox_recomp C CXX OBJC OBJCXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

add_compile_definitions(
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

set(REPO_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." CACHE INTERNAL "")
set(XBOXRECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/xboxrecomp" CACHE PATH
    "Path to the xboxrecomp toolkit root directory")
set(GAME "" CACHE STRING "The game folder to build (games/<id>); empty builds only the shared tests")

if(NOT APPLE)
    message(FATAL_ERROR "The Metal renderer is the only one: build on macOS.")
endif()
set(XBOXRECOMP_METAL ON CACHE BOOL "" FORCE)

# macOS: the pads and the keyboard go through the porting kit's input map (overlay/), not through xinput_device.c's SDL code.
if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
    set(XBOXRECOMP_KIT_INPUT ON CACHE BOOL "" FORCE)
endif()
add_subdirectory(${XBOXRECOMP_DIR} ${CMAKE_BINARY_DIR}/xboxrecomp)
enable_testing()

if(GAME)
    set(GAME_DIR "${REPO_DIR}/games/${GAME}")
    if(NOT EXISTS "${GAME_DIR}/game.cmake")
        message(FATAL_ERROR "No game folder ${GAME_DIR} (games/<id>/game.cmake).")
    endif()
    # The lifted code is ~100 MB of C generated from the retail XBE. It is never committed.
    set(RECOMP_GEN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/gen/${GAME}" CACHE PATH
        "Directory holding the tools.recomp output (recomp_*.c, recomp_funcs.h)")
    if(NOT EXISTS "${RECOMP_GEN_DIR}/recomp_funcs.h")
        message(FATAL_ERROR "No generated code in ${RECOMP_GEN_DIR}. Run engine/tools/regen.sh ${GAME}, "
                            "or pass -DRECOMP_GEN_DIR=<dir>.")
    endif()
    # games/<id>/game.cmake sets: GAME_TARGET (<id>_recomp), GAME_PREFIX (env prefix, e.g. FO1), GAME_SOURCES
    # (C files, the hooks file first), GAME_OPTIONS_SRC (overlay table), GAME_PAD_SRC (pad/keyboard), and may add tests
    # in a function game_tests() called below.
    include("${GAME_DIR}/game.cmake")
    if(NOT DEFINED GAME_SCALE_SMOOTH_MAX)
        set(GAME_SCALE_SMOOTH_MAX 0)              # game.cmake may set the measured smooth-60 Resolution Scale cap
    endif()
    set(PROJECT_NAME ${GAME_TARGET})

    file(GLOB RECOMP_GEN_SOURCES CONFIGURE_DEPENDS "${RECOMP_GEN_DIR}/*.c")

    add_executable(${PROJECT_NAME} ${GAME_SOURCES} ${RECOMP_GEN_SOURCES})

    target_link_libraries(${PROJECT_NAME} PRIVATE xboxrecomp)

    # AppKit owns the main thread: window and events there, the title on its own
    # thread (src/apple/mac_main.c, our own Mac host).
    target_sources(${PROJECT_NAME} PRIVATE src/apple/mac_main.c src/apple/mac_perf.m src/apple/host_calc.c
                                           ${GAME_PAD_SRC} src/apple/apple_window.m
                                           src/apple/apple_menu.m src/apple/apple_player.c src/apple/paths_ini.c)
    set_source_files_properties(src/apple/apple_window.m src/apple/apple_menu.m src/apple/mac_perf.m
                                PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    set_source_files_properties(src/apple/mac_main.c src/apple/mac_perf.m
                                PROPERTIES INCLUDE_DIRECTORIES "${XBOXRECOMP_DIR}/src/apu;${XBOXRECOMP_DIR}/src")
    target_link_libraries(${PROJECT_NAME} PRIVATE "-framework Foundation" "-framework CoreGraphics"
                          "-framework CoreText" "-framework AppKit")

    # The settings overlay (../overlay, the porting kit's: Dear ImGui 1.92.9 MIT, Roboto Apache-2.0, our own code MIT)
    # on Metal and SDL2, with this game's table (GAME_OPTIONS_SRC).
    set(PORT_VERSION "dev")
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/../VERSION)
        file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/../VERSION PORT_VERSION LIMIT_COUNT 1)
    endif()
    execute_process(COMMAND git -C ${CMAKE_CURRENT_SOURCE_DIR} rev-parse --short HEAD
                    OUTPUT_VARIABLE PORT_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(NOT PORT_COMMIT)
        set(PORT_COMMIT "local")
    endif()
    set(OVERLAY_BACKEND metal)
    set(OVERLAY_SDL 2)
    set(OVERLAY_TARGET ${PROJECT_NAME})
    set(OVERLAY_OPTIONS_SRC ${GAME_OPTIONS_SRC})
    set(OVERLAY_PORT_VERSION ${PORT_VERSION})
    set(OVERLAY_BUILD_TESTS ON)
    include(${CMAKE_CURRENT_SOURCE_DIR}/../overlay/overlay.cmake)
    target_compile_definitions(${PROJECT_NAME} PRIVATE OVERLAY_PREFIX="${GAME_PREFIX}")
    set_source_files_properties(${GAME_OPTIONS_SRC} PROPERTIES COMPILE_DEFINITIONS
                                "PORT_VERSION=\"${PORT_VERSION}\";PORT_COMMIT=\"${PORT_COMMIT}\";GAME_SCALE_SMOOTH_MAX=${GAME_SCALE_SMOOTH_MAX}")
    if(COMMAND game_tests)
        game_tests()
    endif()

    target_compile_definitions(${PROJECT_NAME} PRIVATE RECOMP_METAL=1)

    target_include_directories(${PROJECT_NAME} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${GAME_DIR}
        ${RECOMP_GEN_DIR}
        ${XBOXRECOMP_DIR}/include
    )

    # The generated chunks are huge straight-line functions; Apple clang on arm64 gets -O2.
    set(RECOMP_GEN_OPT "-O2" CACHE STRING "Optimisation for the lifted code")
    # RECOMP_LTO: link-time optimisation of the lifted code and its manual
    # overrides, so lifted callers inline each other and the native leaves
    # (_ftol2, ...). The runtime and renderers are compiled as usual.
    # RECOMP_LTO_JOBS parallel LTRANS jobs (memory: ~1-2 GB each).
    option(RECOMP_LTO "Link-time optimisation of the lifted code" OFF)
    set(RECOMP_LTO_JOBS "4" CACHE STRING "Parallel LTO link jobs")
    # -ffp-contract=off: x86 rounds every SSE mul and add; GCC on AArch64
    # fuses a*b+c into fmadd by default, so arm64 computed different floats
    # from the same guest code.
    set(RECOMP_GEN_FLAGS "${RECOMP_GEN_OPT};-w;-fno-strict-aliasing;-fwrapv;-ffp-contract=off")
    if(RECOMP_LTO)
        list(APPEND RECOMP_GEN_FLAGS "-flto=auto")
        set_property(SOURCE ${GAME_HOOKS_SRC} APPEND PROPERTY
            COMPILE_OPTIONS "-flto=auto;-fno-strict-aliasing;-fwrapv;-ffp-contract=off")
        target_link_options(${PROJECT_NAME} PRIVATE
            "-flto=${RECOMP_LTO_JOBS}" "-flto-partition=balanced" ${RECOMP_GEN_OPT})
    endif()
    set_source_files_properties(${RECOMP_GEN_SOURCES} PROPERTIES
        COMPILE_OPTIONS "${RECOMP_GEN_FLAGS}")
    target_link_libraries(${PROJECT_NAME} PRIVATE m)
endif()

# Unit tests (ctest): the save-folder path rules of kernel_path.c and the paths.ini parser.
add_executable(test_kernel_path tests/test_kernel_path.c ${XBOXRECOMP_DIR}/src/kernel/kernel_path.c)
target_include_directories(test_kernel_path PRIVATE ${XBOXRECOMP_DIR}/src/kernel ${XBOXRECOMP_DIR}/src)
target_link_libraries(test_kernel_path PRIVATE platform)
add_executable(test_paths_ini tests/test_paths_ini.c src/apple/paths_ini.c)
target_include_directories(test_paths_ini PRIVATE src)
add_executable(test_vblank_sched tests/test_vblank_sched.c)
target_include_directories(test_vblank_sched PRIVATE ${XBOXRECOMP_DIR}/src)
add_executable(test_quit_wait tests/test_quit_wait.c ${XBOXRECOMP_DIR}/src/kernel/kernel_file_activity.c)
target_include_directories(test_quit_wait PRIVATE ${XBOXRECOMP_DIR}/src/kernel)
add_test(NAME quit_wait COMMAND test_quit_wait)
# The Mac host's pure parts and the thread QoS map.
add_executable(test_host_calc tests/test_host_calc.c src/apple/host_calc.c)
target_include_directories(test_host_calc PRIVATE src)
add_test(NAME host_calc COMMAND test_host_calc)
add_executable(test_darwin_qos tests/test_darwin_qos.c)
target_link_libraries(test_darwin_qos PRIVATE platform)
add_test(NAME darwin_qos COMMAND test_darwin_qos)
add_test(NAME vblank_sched COMMAND test_vblank_sched)
add_executable(test_mtl_pace tests/test_mtl_pace.c ${XBOXRECOMP_DIR}/src/nv2a_metal/mtl_pace.c)
target_include_directories(test_mtl_pace PRIVATE ${XBOXRECOMP_DIR}/src)
add_test(NAME mtl_pace COMMAND test_mtl_pace)
add_test(NAME kernel_path COMMAND test_kernel_path)
add_test(NAME paths_ini COMMAND test_paths_ini)
# The USB pad model's pure parts: reports, the pad script, bus addresses, the done queue.
add_executable(test_usb_pad tests/test_usb_pad.c ${XBOXRECOMP_DIR}/src/usb/usb_pad_core.c
               ${XBOXRECOMP_DIR}/src/usb/ohci_core.c)
target_include_directories(test_usb_pad PRIVATE ${XBOXRECOMP_DIR}/src)
add_test(NAME usb_pad COMMAND test_usb_pad)
# win32_compat: handle registry, PulseEvent and waiter count, delete on close, InterlockedOr/And, GetThreadId.
add_executable(test_win32_compat tests/test_win32_compat.c)
target_link_libraries(test_win32_compat PRIVATE platform)
add_test(NAME win32_compat COMMAND test_win32_compat)
# Guest kernel (own code): the guest ticket lock, dispatch lock, kernel depth, thread table, deferred start;
# and the timer table, vblank hold, contiguous arena and device bus.
add_executable(test_guest_sched tests/test_guest_sched.c ${XBOXRECOMP_DIR}/src/kernel/guest_sched.c)
target_include_directories(test_guest_sched PRIVATE ${XBOXRECOMP_DIR}/src/kernel ${XBOXRECOMP_DIR}/src)
target_link_libraries(test_guest_sched PRIVATE platform)
add_test(NAME guest_sched COMMAND test_guest_sched)
add_executable(test_kernel_parts tests/test_kernel_parts.c ${XBOXRECOMP_DIR}/src/kernel/contig_arena.c
    ${XBOXRECOMP_DIR}/src/kernel/xbox_devbus.c ${XBOXRECOMP_DIR}/src/kernel/guest_vmem.c
    ${XBOXRECOMP_DIR}/src/kernel/video_gamma.c)
target_include_directories(test_kernel_parts PRIVATE ${XBOXRECOMP_DIR}/src/kernel ${XBOXRECOMP_DIR}/src)
target_link_libraries(test_kernel_parts PRIVATE platform)
add_test(NAME kernel_parts COMMAND test_kernel_parts)
# The NV2A -> MSL translator, run on the GPU (skips itself without a Metal device).
add_executable(test_mtl_translate tests/test_mtl_translate.m ${XBOXRECOMP_DIR}/src/nv2a_metal/mtl_translate.c)
target_include_directories(test_mtl_translate PRIVATE ${XBOXRECOMP_DIR}/src)
set_source_files_properties(tests/test_mtl_translate.m PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
target_link_libraries(test_mtl_translate PRIVATE "-framework Metal" "-framework Foundation")
add_test(NAME mtl_translate COMMAND test_mtl_translate)
add_executable(test_mtl_cachefile tests/test_mtl_cachefile.c ${XBOXRECOMP_DIR}/src/nv2a_metal/mtl_cachefile.c)
target_include_directories(test_mtl_cachefile PRIVATE ${XBOXRECOMP_DIR}/src)
add_test(NAME mtl_cachefile COMMAND test_mtl_cachefile)
add_executable(test_mtl_util tests/test_mtl_util.c ${XBOXRECOMP_DIR}/src/nv2a_metal/mtl_util.c)
target_include_directories(test_mtl_util PRIVATE ${XBOXRECOMP_DIR}/src)
add_test(NAME mtl_util COMMAND test_mtl_util)
# The pushbuffer executor's pure parts: vertex-program opcodes, the culling slice and bound, attribute
# formats, SET_VERTEX_DATA*, near-plane clipping.
add_executable(test_nv2a_exec tests/test_nv2a_exec.c ${XBOXRECOMP_DIR}/src/kernel/nv2a_vsh.c
                              ${XBOXRECOMP_DIR}/src/kernel/nv2a_vtx.c)
target_include_directories(test_nv2a_exec PRIVATE ${XBOXRECOMP_DIR}/src)
target_link_libraries(test_nv2a_exec PRIVATE m)
add_test(NAME nv2a_exec COMMAND test_nv2a_exec)
# The executor's 2D objects (CopyRects): which subchannel is which, the copy a SIZE write starts.
add_executable(test_nv2a_2d tests/test_nv2a_2d.c ${XBOXRECOMP_DIR}/src/kernel/nv2a_2d.c)
target_include_directories(test_nv2a_2d PRIVATE ${XBOXRECOMP_DIR}/src)
add_test(NAME nv2a_2d COMMAND test_nv2a_2d)

# The APU voice fetch: a looping voice plays its last sample (EBO) on every lap.
add_executable(test_apu_loop_end tests/test_apu_loop_end.c)
target_include_directories(test_apu_loop_end PRIVATE ${XBOXRECOMP_DIR}/src/apu ${XBOXRECOMP_DIR}/src)
target_link_libraries(test_apu_loop_end PRIVATE xbox_apu m)
add_test(NAME apu_loop_end COMMAND test_apu_loop_end)

# The APU mix's limiter and interpolator (apu_mixmath.h).
add_executable(test_apu_mixmath tests/test_apu_mixmath.c)
target_include_directories(test_apu_mixmath PRIVATE ${XBOXRECOMP_DIR}/src/apu)
target_link_libraries(test_apu_mixmath PRIVATE m)
add_test(NAME apu_mixmath COMMAND test_apu_mixmath)

# The step lock's pure arithmetic (engine/src/common/steplock_logic.h).
add_executable(test_steplock_logic tests/test_steplock_logic.c)
target_include_directories(test_steplock_logic PRIVATE src/common)
add_test(NAME steplock_logic COMMAND test_steplock_logic)

# Which 2D elements are one piece in the wide view (engine/src/common/wideview_logic.h).
add_executable(test_wideview_logic tests/test_wideview_logic.c)
target_include_directories(test_wideview_logic PRIVATE src/common)
target_link_libraries(test_wideview_logic PRIVATE m)
add_test(NAME wideview_logic COMMAND test_wideview_logic)

# Which hits of a diagnostic site are reported, and the per-site table (engine/src/common/diag_logic.h).
add_executable(test_diag_logic tests/test_diag_logic.c)
target_include_directories(test_diag_logic PRIVATE src/common)
add_test(NAME diag_logic COMMAND test_diag_logic)

# The shared engine names no game (tests/shared_neutral.sh).
add_test(NAME shared_neutral COMMAND sh ${REPO_DIR}/tests/shared_neutral.sh)

# The game's settings table against the kit's rules (games/common/tests/table_test.cpp, the same rules for every game).
if(GAME)
    add_executable(game_table_test ${REPO_DIR}/games/common/tests/table_test.cpp ${GAME_OPTIONS_SRC} ${OVERLAY_CORE_SOURCES})
    target_include_directories(game_table_test PRIVATE ${OVERLAY_DIR} ${GAME_DIR})
    target_compile_definitions(game_table_test PRIVATE OVERLAY_PREFIX="${GAME_PREFIX}" GAME_SCALE_SMOOTH_MAX=${GAME_SCALE_SMOOTH_MAX})
    target_compile_features(game_table_test PRIVATE cxx_std_17)
    add_test(NAME game_table COMMAND game_table_test)
endif()

# A game's own pure tests: games/<id>/tests/test_*.c with the game folder on the include path.
file(GLOB GAME_UNIT_TESTS "${GAME_DIR}/tests/test_*.c")
foreach(t ${GAME_UNIT_TESTS})
    get_filename_component(n ${t} NAME_WE)
    add_executable(${n} ${t})
    target_include_directories(${n} PRIVATE ${GAME_DIR})
    add_test(NAME ${n} COMMAND ${n})
endforeach()
