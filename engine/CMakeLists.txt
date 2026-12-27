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
        "Directory containing the generated C sources and declarations")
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

    # The guest fibers' C stacks: linked in every game, since xdk_hooks.c refers to them; used only by a game that hooks
    # XAPI's SwitchToFiber and DeleteFiber (src/xdk/xdk_hooks.h).
    target_sources(${PROJECT_NAME} PRIVATE src/xdk/host_fiber.c)

    target_link_libraries(${PROJECT_NAME} PRIVATE xboxrecomp)

    # The Mac host. Run lifted game code on a worker so the macOS main thread can service SDL.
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
    option(RECOMP_LTO "Link-time optimisation of the lifted code" OFF)
    set(RECOMP_LTO_JOBS "4" CACHE STRING "Parallel LTO link jobs")   # LTRANS jobs at the game's link; ~1-2 GB each
    # Per-source flags of the lifted chunks (RECOMP_GEN_SOURCES, set below). -ffp-contract=off keeps a*b+c as two
    # rounded operations, as the guest's SSE code computed it.
    set(RECOMP_GEN_FLAGS "${RECOMP_GEN_OPT};-w;-fno-strict-aliasing;-fwrapv;-ffp-contract=off")
    if(RECOMP_LTO)
        list(APPEND RECOMP_GEN_FLAGS "-flto=auto")                     # the lifted chunks
        set_property(SOURCE ${GAME_HOOKS_SRC} APPEND PROPERTY          # the game's hook sources, same flags
            COMPILE_OPTIONS "-flto=auto;-fno-strict-aliasing;-fwrapv;-ffp-contract=off")
        target_link_options(${PROJECT_NAME} PRIVATE                    # the game executable's link step only;
            "-flto=${RECOMP_LTO_JOBS}" "-flto-partition=balanced" ${RECOMP_GEN_OPT})   # runtime libraries get no LTO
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
# XAPI's device list for a title that ignores XGetDevices's result (src/xdk/xapi_devices.h).
add_executable(test_xapi_devices tests/test_xapi_devices.c)
target_include_directories(test_xapi_devices PRIVATE src)
add_test(NAME xapi_devices COMMAND test_xapi_devices)
# win32_compat: waitable timers, handle registry, PulseEvent and waiter count, delete on close, InterlockedOr/And, GetThreadId.
add_executable(test_win32_compat tests/test_win32_compat.c)
target_link_libraries(test_win32_compat PRIVATE platform)
add_test(NAME win32_compat COMMAND test_win32_compat)
# host_fiber: each guest fiber on its own C stack (XAPI SwitchToFiber).
add_executable(test_host_fiber tests/test_host_fiber.c src/xdk/host_fiber.c)
target_include_directories(test_host_fiber PRIVATE src)
add_test(NAME host_fiber COMMAND test_host_fiber)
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
# The Nt timer exports through the kernel bridge (NtCreateTimer, NtSetTimerEx, NtCancelTimer, a wait on the timer).
add_executable(test_kernel_timer tests/test_kernel_timer.c)
target_include_directories(test_kernel_timer PRIVATE ${XBOXRECOMP_DIR}/src/kernel ${XBOXRECOMP_DIR}/src)
target_link_libraries(test_kernel_timer PRIVATE xboxrecomp)
add_test(NAME kernel_timer COMMAND test_kernel_timer)
# Threads that run guest code (USB controller, timer DPC, workers): their guest heap blocks come and go in a fixed order.
add_executable(test_runtime_threads tests/test_runtime_threads.c)
target_include_directories(test_runtime_threads PRIVATE ${XBOXRECOMP_DIR}/src/kernel ${XBOXRECOMP_DIR}/src)
target_link_libraries(test_runtime_threads PRIVATE xboxrecomp)
add_test(NAME runtime_threads COMMAND test_runtime_threads)
# RtlUnwind through the kernel bridge: handlers run, and one without lifted code is named in the log.
add_executable(test_rtl_unwind tests/test_rtl_unwind.c)
target_include_directories(test_rtl_unwind PRIVATE ${XBOXRECOMP_DIR}/src/kernel ${XBOXRECOMP_DIR}/src)
target_link_libraries(test_rtl_unwind PRIVATE xboxrecomp)
add_test(NAME rtl_unwind COMMAND test_rtl_unwind)
# A directory entry's length as NtQueryDirectoryFile reports it (kernel_file.c).
add_executable(test_kernel_dir tests/test_kernel_dir.c)
target_include_directories(test_kernel_dir PRIVATE ${XBOXRECOMP_DIR}/src/kernel ${XBOXRECOMP_DIR}/src)
target_link_libraries(test_kernel_dir PRIVATE xboxrecomp)
add_test(NAME kernel_dir COMMAND test_kernel_dir)
# The NV2A -> MSL translator, run on the GPU (skips itself without a Metal device).
add_executable(test_mtl_translate tests/test_mtl_translate.m ${XBOXRECOMP_DIR}/src/nv2a_metal/mtl_translate.c)
target_include_directories(test_mtl_translate PRIVATE ${XBOXRECOMP_DIR}/src)
set_source_files_properties(tests/test_mtl_translate.m PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
target_link_libraries(test_mtl_translate PRIVATE "-framework Metal" "-framework Foundation")
add_test(NAME mtl_translate COMMAND test_mtl_translate)
# the picture effects against plain C, on a test card
add_test(NAME post_effects COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/../tests/post/run.sh)
# Shader programs and pipelines: what a draw starts and waits for, failures, the record file (skips itself likewise).
add_executable(test_mtl_pipes tests/test_mtl_pipes.m ${XBOXRECOMP_DIR}/src/nv2a_metal/mtl_pipes.m
               ${XBOXRECOMP_DIR}/src/nv2a_metal/mtl_translate.c ${XBOXRECOMP_DIR}/src/nv2a_metal/mtl_cachefile.c)
target_include_directories(test_mtl_pipes PRIVATE ${XBOXRECOMP_DIR}/src)
set_source_files_properties(tests/test_mtl_pipes.m ${XBOXRECOMP_DIR}/src/nv2a_metal/mtl_pipes.m
    PROPERTIES COMPILE_OPTIONS "-fobjc-arc;-Wno-unguarded-availability-new;-Wno-unguarded-availability")
target_link_libraries(test_mtl_pipes PRIVATE "-framework Metal" "-framework Foundation")
add_test(NAME mtl_pipes COMMAND test_mtl_pipes)
add_executable(test_mtl_cachefile tests/test_mtl_cachefile.c ${XBOXRECOMP_DIR}/src/nv2a_metal/mtl_cachefile.c)
target_include_directories(test_mtl_cachefile PRIVATE ${XBOXRECOMP_DIR}/src)
add_test(NAME mtl_cachefile COMMAND test_mtl_cachefile)
add_executable(test_mtl_util tests/test_mtl_util.c ${XBOXRECOMP_DIR}/src/nv2a_metal/mtl_util.c)
target_include_directories(test_mtl_util PRIVATE ${XBOXRECOMP_DIR}/src)
add_test(NAME mtl_util COMMAND test_mtl_util)
# Which flip a proof picture is taken from (mtl_shot.c), and the fence the executor gives each flip.
add_executable(test_mtl_shot tests/test_mtl_shot.c ${XBOXRECOMP_DIR}/src/nv2a_metal/mtl_shot.c)
target_include_directories(test_mtl_shot PRIVATE ${XBOXRECOMP_DIR}/src)
add_test(NAME mtl_shot COMMAND test_mtl_shot)
add_executable(test_nv2a_flip_fence tests/test_nv2a_flip_fence.c)
target_include_directories(test_nv2a_flip_fence PRIVATE ${XBOXRECOMP_DIR}/src)
target_link_libraries(test_nv2a_flip_fence PRIVATE xboxrecomp)
add_test(NAME nv2a_flip_fence COMMAND test_nv2a_flip_fence)
# The picture's shape travels with its frame: a change of the Picture row shows no frame at the wrong shape.
add_executable(test_frame_shape tests/test_frame_shape.c)
target_include_directories(test_frame_shape PRIVATE ${XBOXRECOMP_DIR}/src)
target_link_libraries(test_frame_shape PRIVATE xboxrecomp)
add_test(NAME frame_shape COMMAND test_frame_shape)
# The repeated-layer matcher (mtl_repeat.c) on hand-built register states.
add_executable(test_mtl_repeat tests/test_mtl_repeat.c ${XBOXRECOMP_DIR}/src/nv2a_metal/mtl_repeat.c
               ${XBOXRECOMP_DIR}/src/nv2a_metal/mtl_util.c
               ${XBOXRECOMP_DIR}/src/nv2a_metal/mtl_translate.c)
target_include_directories(test_mtl_repeat PRIVATE ${XBOXRECOMP_DIR}/src)
add_test(NAME mtl_repeat COMMAND test_mtl_repeat)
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
# The pushbuffer walk: jumps, call/return and method runs up to PUT; the stop reason and where the scan resumes.
add_executable(test_nv2a_pb_scan tests/test_nv2a_pb_scan.c)
target_include_directories(test_nv2a_pb_scan PRIVATE ${XBOXRECOMP_DIR}/src)
add_test(NAME nv2a_pb_scan COMMAND test_nv2a_pb_scan)
set_tests_properties(nv2a_pb_scan PROPERTIES SKIP_RETURN_CODE 77)

# The APU voice fetch: a looping voice plays its last sample (EBO) on every lap.
add_executable(test_apu_loop_end tests/test_apu_loop_end.c)
target_include_directories(test_apu_loop_end PRIVATE ${XBOXRECOMP_DIR}/src/apu ${XBOXRECOMP_DIR}/src)
target_link_libraries(test_apu_loop_end PRIVATE xbox_apu m)
add_test(NAME apu_loop_end COMMAND test_apu_loop_end)

# The same fetch: a stream voice that waits on an empty packet list does not report it as done.
add_executable(test_apu_stream_wait tests/test_apu_stream_wait.c)
target_include_directories(test_apu_stream_wait PRIVATE ${XBOXRECOMP_DIR}/src/apu ${XBOXRECOMP_DIR}/src)
target_link_libraries(test_apu_stream_wait PRIVATE xbox_apu m)
add_test(NAME apu_stream_wait COMMAND test_apu_stream_wait)

# The voice list: a voice that is on is never reported to the title as finished.
add_executable(test_apu_idle_report tests/test_apu_idle_report.c)
target_include_directories(test_apu_idle_report PRIVATE ${XBOXRECOMP_DIR}/src/apu ${XBOXRECOMP_DIR}/src)
target_link_libraries(test_apu_idle_report PRIVATE xbox_apu m)
add_test(NAME apu_idle_report COMMAND test_apu_idle_report)

# The APU mix's limiter and interpolator (apu_mixmath.h).
add_executable(test_apu_mixmath tests/test_apu_mixmath.c)
target_include_directories(test_apu_mixmath PRIVATE ${XBOXRECOMP_DIR}/src/apu)
target_link_libraries(test_apu_mixmath PRIVATE m)
add_test(NAME apu_mixmath COMMAND test_apu_mixmath)
# The end of a title's fast-forward: whose clock the APU's deadline is on (apu_ff.h).
add_executable(test_apu_ff tests/test_apu_ff.c)
target_include_directories(test_apu_ff PRIVATE ${XBOXRECOMP_DIR}/src/apu)
add_test(NAME apu_ff COMMAND test_apu_ff)

# Host audio output: volume + limiter, and on the SDL path the queue limit, counters and RECOMP_AUDIO_DUMP
# (SDL's dummy driver; exit 77 = skipped when SDL cannot open it).
add_executable(test_apu_output tests/test_apu_output.c)
target_include_directories(test_apu_output PRIVATE ${XBOXRECOMP_DIR}/src/apu)
target_link_libraries(test_apu_output PRIVATE xbox_apu m)
if(NOT WIN32)
    find_package(SDL2 REQUIRED)
    target_link_libraries(test_apu_output PRIVATE SDL2::SDL2)   # it includes apu_xaudio2.c, which includes SDL.h
endif()
add_test(NAME apu_output COMMAND test_apu_output ${CMAKE_CURRENT_BINARY_DIR}/apu_output_dump.raw)
set_tests_properties(apu_output PROPERTIES SKIP_RETURN_CODE 77)

# The APU stereo downmix of the 32 mix bins (apu_dsp.c).
add_executable(test_apu_downmix tests/test_apu_downmix.c)
target_include_directories(test_apu_downmix PRIVATE ${XBOXRECOMP_DIR}/src/apu ${XBOXRECOMP_DIR}/src)
target_link_libraries(test_apu_downmix PRIVATE xbox_apu m)
add_test(NAME apu_downmix COMMAND test_apu_downmix)

# The voice processor: guest memory access, the Hermite resampler at other pitches and on a seek, the per-route
# gain ramp, voice locks, the ring-staleness counters and the per-frame vitals (apu_vp.c, apu_shim.h).
add_executable(test_apu_voice tests/test_apu_voice.c)
target_include_directories(test_apu_voice PRIVATE ${XBOXRECOMP_DIR}/src/apu ${XBOXRECOMP_DIR}/src)
target_link_libraries(test_apu_voice PRIVATE xbox_apu m)
add_test(NAME apu_voice COMMAND test_apu_voice)

# A fixed voice scene through the VP, the stereo fold and the output stage, hashed: pins the normal-path PCM.
add_executable(test_apu_pcm_hash tests/test_apu_pcm_hash.c)
target_include_directories(test_apu_pcm_hash PRIVATE ${XBOXRECOMP_DIR}/src/apu ${XBOXRECOMP_DIR}/src)
target_link_libraries(test_apu_pcm_hash PRIVATE xbox_apu m)
add_test(NAME apu_pcm_hash COMMAND test_apu_pcm_hash)

# The APU frame thread's pacing against the wall clock, its counters and their [perf] line, the interrupt line and
# the guest-side lock taker (apu_core.c).
add_executable(test_apu_pacing tests/test_apu_pacing.c)
target_include_directories(test_apu_pacing PRIVATE ${XBOXRECOMP_DIR}/src/apu ${XBOXRECOMP_DIR}/src)
target_link_libraries(test_apu_pacing PRIVATE xbox_apu m)
add_test(NAME apu_pacing COMMAND test_apu_pacing)

# The front end's idle-voice trap as DirectSound's ISR sees it: one FETINTSTS per trap, and a second idle voice in a
# frame waits for the trap to end (apu_core.c, apu_vp.c).
add_executable(test_apu_fe_trap tests/test_apu_fe_trap.c)
target_include_directories(test_apu_fe_trap PRIVATE ${XBOXRECOMP_DIR}/src/apu ${XBOXRECOMP_DIR}/src)
target_link_libraries(test_apu_fe_trap PRIVATE xbox_apu m)
add_test(NAME apu_fe_trap COMMAND test_apu_fe_trap)

# The step lock's pure arithmetic (engine/src/common/steplock_logic.h).
add_executable(test_steplock_logic tests/test_steplock_logic.c)
target_include_directories(test_steplock_logic PRIVATE src/common)
add_test(NAME steplock_logic COMMAND test_steplock_logic)

# The step lock itself (steplock.c) on a table with a frame site of 0: none.
add_executable(test_steplock_site tests/test_steplock_site.c)
target_include_directories(test_steplock_site PRIVATE src src/common tests/lifted_stub ${XBOXRECOMP_DIR}/src
                           ${XBOXRECOMP_DIR}/templates/runtime)
add_test(NAME steplock_site COMMAND test_steplock_site)

# The XDK hooks' memmove (xdk/xdk_hooks.c): the linker drops the rest of the file.
add_executable(test_xdk_memmove tests/test_xdk_memmove.c)
target_include_directories(test_xdk_memmove PRIVATE src tests/lifted_stub ${XBOXRECOMP_DIR}/src
                           ${XBOXRECOMP_DIR}/templates/runtime)
target_compile_options(test_xdk_memmove PRIVATE -fno-strict-aliasing -fwrapv)
target_link_options(test_xdk_memmove PRIVATE -Wl,-dead_strip)
add_test(NAME xdk_memmove COMMAND test_xdk_memmove)

# Which 2D elements are one piece in the wide view (engine/src/common/wideview_logic.h).
add_executable(test_wideview_logic tests/test_wideview_logic.c)
target_include_directories(test_wideview_logic PRIVATE src/common)
target_link_libraries(test_wideview_logic PRIVATE m)
add_test(NAME wideview_logic COMMAND test_wideview_logic)

# The movie library's vblank count and field in normal play (games/common/movie_clock.h).
add_executable(test_movie_clock tests/test_movie_clock.c)
target_include_directories(test_movie_clock PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../games/common)
add_test(NAME movie_clock COMMAND test_movie_clock)

# Which hits of a diagnostic site are reported, and the per-site table (engine/src/common/diag_logic.h).
add_executable(test_diag_logic tests/test_diag_logic.c)
target_include_directories(test_diag_logic PRIVATE src/common)
add_test(NAME diag_logic COMMAND test_diag_logic)

# The lifted code's runtime header (xboxrecomp/templates/runtime/recomp_types.h): x87 accessors, lock-prefixed
# read-modify-writes, spin hint, device-aware accesses, leaf register accessors, indirect-call failure sync, SSE_CVT_F2I.
# Built with the lifted code's own flags.
add_executable(test_recomp_types tests/test_recomp_types.c)
target_include_directories(test_recomp_types PRIVATE ${XBOXRECOMP_DIR}/templates/runtime)
target_compile_options(test_recomp_types PRIVATE -O2 -fno-strict-aliasing -fwrapv -ffp-contract=off)
if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    # The MMIO write test relies on the macros sequencing address before value; Clang reports a violation.
    target_compile_options(test_recomp_types PRIVATE -Werror=unsequenced)
endif()
target_link_libraries(test_recomp_types PRIVATE m)
add_test(NAME recomp_types COMMAND test_recomp_types)
# The same tests with the measuring override -DRECOMP_MEM_VOLATILE= (plain guest RAM accesses).
add_executable(test_recomp_types_plain tests/test_recomp_types.c)
target_include_directories(test_recomp_types_plain PRIVATE ${XBOXRECOMP_DIR}/templates/runtime)
target_compile_options(test_recomp_types_plain PRIVATE -O2 -fno-strict-aliasing -fwrapv -ffp-contract=off)
target_compile_definitions(test_recomp_types_plain PRIVATE RECOMP_MEM_VOLATILE= EXPECT_PLAIN_MEM=1)
target_link_libraries(test_recomp_types_plain PRIVATE m)
add_test(NAME recomp_types_plain COMMAND test_recomp_types_plain)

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
