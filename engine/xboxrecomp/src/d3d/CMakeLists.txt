# Xbox D3D8 interface: the types and constants (d3d8_xbox.h) and d3d8_null.c.
# There is no HLE D3D8 renderer: the title draws through the NV2A pushbuffer
# executor (kernel/nv2a_pb_exec.c) and the Metal renderer (src/nv2a_metal).
# d3d8_swizzle.h is the texture unswizzler the executor includes.
add_library(xbox_d3d8 STATIC d3d8_null.c)
target_link_libraries(xbox_d3d8 PUBLIC platform)

target_include_directories(xbox_d3d8 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

if(MSVC)
    target_compile_options(xbox_d3d8 PRIVATE /W4 /O2)
else()
    target_compile_options(xbox_d3d8 PRIVATE -Wall -Wextra -Wno-unused-parameter -O2)
endif()
