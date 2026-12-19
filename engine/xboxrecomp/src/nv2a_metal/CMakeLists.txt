cmake_minimum_required(VERSION 3.20)
project(nv2a_metal C OBJC)

# Metal renderer for the pushbuffer executor (XBOXRECOMP_METAL=ON, Apple only):
# the back end (mtl_render.m), its programs and pipelines (mtl_pipes.m), the NV2A
# vertex program and register combiner translator to MSL (mtl_translate.c),
# plain helpers (mtl_util.c), picture effects (nv2a_post.m) and frame timing.
add_library(xbox_nv2a_metal STATIC
    mtl_render.m
    mtl_pipes.m
    mtl_translate.c
    mtl_cachefile.c
    mtl_util.c
    mtl_pace.c
    nv2a_post.m
    nv2a_frametime.c
)
target_include_directories(xbox_nv2a_metal PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xbox_nv2a_metal PUBLIC
    "-framework Metal" "-framework QuartzCore" "-framework Foundation" "-framework AppKit")
# The back end needs macOS 14 (dynamic vertex strides); the host checks that once
# before installing it, so the per-call availability warnings are noise.
set_source_files_properties(mtl_render.m mtl_pipes.m nv2a_post.m PROPERTIES COMPILE_OPTIONS
    "-fobjc-arc;-Wno-unguarded-availability-new;-Wno-unguarded-availability")
target_compile_options(xbox_nv2a_metal PRIVATE -Wall -Wextra -Wno-unused-parameter
                       -Wno-missing-field-initializers -O2)
