cmake_minimum_required(VERSION 3.20)

# Xbox Kernel Replacement Layer
# Replaces 147 Xbox kernel imports with Win32 equivalents.
# Memory layout, file I/O, threading, synchronization, crypto, HAL.

set(KERNEL_SOURCES
    kernel_path.c
    kernel_pool.c
    kernel_rtl.c
    kernel_memory.c
    kernel_file.c
    kernel_file_activity.c
    kernel_thread.c
    kernel_sync.c
    kernel_hal.c
    kernel_xbox.c
    video_gamma.c
    frame_shape.c
    kernel_ob.c
    kernel_io.c
    kernel_crypto.c
    kernel_thunks.c
    kernel_bridge.c
    guest_sched.c
    contig_arena.c
    guest_vmem.c
    xbox_memory_layout.c
    icall_feedback.c
    recomp_trace.c
    nv2a_pb_scan.c
    nv2a_pb_exec.c
    nv2a_2d.c
    nv2a_vsh.c
    nv2a_vtx.c
)

add_library(xbox_kernel STATIC ${KERNEL_SOURCES})

# xbox_devbus: provide shared IRQ and DMA services through a library that device tests can link directly
# (used by the APU, USB and kernel libraries).
add_library(xbox_devbus STATIC xbox_devbus.c)

# See src/platform/CMakeLists.txt: resolve src/ relative to this file, not via
# CMAKE_SOURCE_DIR, which is the consuming project's root under add_subdirectory().
get_filename_component(XBOXRECOMP_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

target_include_directories(xbox_kernel PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${XBOXRECOMP_SRC_DIR}
)
target_include_directories(xbox_devbus PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${XBOXRECOMP_SRC_DIR}
)
target_link_libraries(xbox_devbus PUBLIC platform)
target_link_libraries(xbox_kernel PUBLIC xbox_devbus)

if(WIN32)
    # platform is an INTERFACE target on Windows: it contributes the src/
    # include path that "platform/xbox_winnt.h" resolves against.
    target_link_libraries(xbox_kernel PUBLIC platform kernel32 bcrypt)
else()
    # POSIX host primitives (platform), and on Linux OpenSSL for crypto. The
    # crypto (kernel_crypto.c) is portable C and nothing calls OpenSSL; Apple
    # builds leave it out so the binary needs no Homebrew library at run time.
    if(APPLE)
        target_link_libraries(xbox_kernel PUBLIC platform)
    else()
        find_package(OpenSSL REQUIRED)
        target_link_libraries(xbox_kernel PUBLIC platform OpenSSL::Crypto)
    endif()
endif()

if(MSVC)
    target_compile_options(xbox_kernel PRIVATE /W4 /WX- /O2 /GS- /Gy)
    target_compile_definitions(xbox_kernel PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(xbox_kernel PRIVATE -Wall -Wextra -Wno-unused-parameter -O2)
endif()

target_compile_definitions(xbox_kernel PRIVATE $<$<CONFIG:Debug>:_DEBUG>)
