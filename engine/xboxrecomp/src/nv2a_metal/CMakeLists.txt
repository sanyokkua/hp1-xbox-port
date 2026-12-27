cmake_minimum_required(VERSION 3.20)
project(nv2a_metal C OBJC)

# The NV2A on Metal: the draw path (mtl_render, mtl_pipes), the NV2A program -> MSL translator, the on-disk
# pipeline cache, shared helpers, the opt-in repeated-layer rewrite (mtl_repeat), the proof pictures' queue (mtl_shot),
# frame pacing, the post pass and frame-time stats. Needs macOS 14 (dynamic vertex strides).
add_library(xbox_nv2a_metal STATIC
    mtl_render.m
    mtl_pipes.m
    mtl_translate.c
    mtl_cachefile.c
    mtl_util.c
    mtl_repeat.c
    mtl_shot.c
    mtl_pace.c
    nv2a_post.m
    nv2a_frametime.c
)
target_include_directories(xbox_nv2a_metal PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xbox_nv2a_metal PUBLIC
    "-framework Metal" "-framework QuartzCore" "-framework Foundation" "-framework AppKit")
# The .m files call newer Metal API without a check at each call: the host checks the macOS version once, at start.
target_compile_options(xbox_nv2a_metal PRIVATE
    -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -O2
    "$<$<COMPILE_LANGUAGE:OBJC>:-fobjc-arc;-Wno-unguarded-availability;-Wno-unguarded-availability-new>")
