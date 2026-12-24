# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The porting kit authors
#
# overlay.cmake: the settings overlay's part of a port's build. include() it from the runtime's CMakeLists.txt.
#
#   set(OVERLAY_BACKEND vulkan)                       # metal or vulkan (default: vulkan)
#   set(OVERLAY_SDL 3)                                # 2 or 3 (default: 3)
#   set(OVERLAY_TARGET my_game)                       # the executable that gets the overlay
#   set(OVERLAY_OPTIONS_SRC src/my_game_options.cpp)  # the port's table (default: the sample table)
#   set(OVERLAY_PORT_VERSION "1.2.3")                 # optional; default: the first line of <project root>/VERSION, else dev
#   include(overlay/overlay.cmake)
#
# It sets OVERLAY_SOURCES, OVERLAY_INCLUDE_DIRS and OVERLAY_DEFINITIONS (one list that the installer's build list
# can use too) and, when OVERLAY_TARGET is set, adds them to that target. Link SDL and, for Vulkan, put the Vulkan
# headers on the include path yourself: the renderer owns both. Set OVERLAY_BUILD_TESTS ON for the headless tests.

set(OVERLAY_DIR ${CMAKE_CURRENT_LIST_DIR})
set(IMGUI_DIR ${OVERLAY_DIR}/third_party/imgui)
if(NOT OVERLAY_BACKEND)
  set(OVERLAY_BACKEND vulkan)
endif()
if(NOT OVERLAY_SDL)
  set(OVERLAY_SDL 3)
endif()
if(NOT OVERLAY_OPTIONS_SRC)
  set(OVERLAY_OPTIONS_SRC ${OVERLAY_DIR}/example_options.cpp)
endif()
if(NOT OVERLAY_BACKEND STREQUAL "metal" AND NOT OVERLAY_BACKEND STREQUAL "vulkan")
  message(FATAL_ERROR "OVERLAY_BACKEND must be metal or vulkan")
endif()
if(NOT OVERLAY_SDL STREQUAL "2" AND NOT OVERLAY_SDL STREQUAL "3")
  message(FATAL_ERROR "OVERLAY_SDL must be 2 or 3")
endif()

# The font (Roboto Medium, Apache-2.0) is compiled in: overlay_font.inc is the .ttf's bytes as "0x..," text.
set(OVERLAY_GENERATED ${CMAKE_CURRENT_BINARY_DIR}/overlay_generated)
file(READ ${OVERLAY_DIR}/fonts/Roboto-Medium.ttf OVERLAY_FONT_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," OVERLAY_FONT_BYTES "${OVERLAY_FONT_HEX}")
# file(CONFIGURE) rewrites the file only when its text changes, so a configure (tools/build_release.sh runs one each
# time) does not make the files that include it build again.
file(CONFIGURE OUTPUT ${OVERLAY_GENERATED}/overlay_font.inc CONTENT "${OVERLAY_FONT_BYTES}\n" @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${OVERLAY_DIR}/fonts/Roboto-Medium.ttf)

# The port version About shows when paths.ini has none. A value set before include() wins; else the project root's
# VERSION (the engine may live in a subfolder); else "dev".
if(NOT OVERLAY_PORT_VERSION)
  set(OVERLAY_PORT_VERSION "dev")
  if(EXISTS ${PROJECT_SOURCE_DIR}/VERSION)
    file(STRINGS ${PROJECT_SOURCE_DIR}/VERSION OVERLAY_PORT_VERSION LIMIT_COUNT 1)
  endif()
endif()

# What the core needs, whatever the backend
set(OVERLAY_CORE_SOURCES
    ${OVERLAY_DIR}/core/overlay_core.cpp ${OVERLAY_DIR}/core/overlay_draw.cpp ${OVERLAY_DIR}/core/resolution_scale.cpp
    ${OVERLAY_DIR}/input/input_map.cpp ${OVERLAY_DIR}/input/consoles.cpp)
set(OVERLAY_IMGUI_SOURCES
    ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp ${IMGUI_DIR}/imgui_widgets.cpp)

set(OVERLAY_SOURCES ${OVERLAY_CORE_SOURCES} ${OVERLAY_DIR}/core/draw_imgui.cpp ${OVERLAY_IMGUI_SOURCES}
                    ${OVERLAY_DIR}/sdl/overlay_sdl${OVERLAY_SDL}.cpp ${OVERLAY_OPTIONS_SRC})
set(OVERLAY_INCLUDE_DIRS ${OVERLAY_DIR} ${IMGUI_DIR} ${IMGUI_DIR}/backends ${OVERLAY_GENERATED})
set(OVERLAY_DEFINITIONS OVERLAY_PORT_VERSION="${OVERLAY_PORT_VERSION}")
if(OVERLAY_BACKEND STREQUAL "metal")
  list(APPEND OVERLAY_SOURCES ${OVERLAY_DIR}/metal/overlay_metal.mm ${IMGUI_DIR}/backends/imgui_impl_metal.mm)
  set_source_files_properties(${OVERLAY_DIR}/metal/overlay_metal.mm ${IMGUI_DIR}/backends/imgui_impl_metal.mm
                              PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  set(OVERLAY_LIBRARIES "-framework Metal" "-framework QuartzCore" "-framework Foundation")
else()
  # Vulkan is loaded by hand in the renderer: the ImGui backend gets its functions from vkGetInstanceProcAddr.
  list(APPEND OVERLAY_SOURCES ${OVERLAY_DIR}/vulkan/overlay_vulkan.cpp ${IMGUI_DIR}/backends/imgui_impl_vulkan.cpp)
  list(APPEND OVERLAY_DEFINITIONS IMGUI_IMPL_VULKAN_NO_PROTOTYPES)
  set(OVERLAY_LIBRARIES "")
endif()
set_source_files_properties(${OVERLAY_OPTIONS_SRC} PROPERTIES LANGUAGE CXX)

if(OVERLAY_TARGET)
  target_sources(${OVERLAY_TARGET} PRIVATE ${OVERLAY_SOURCES})
  target_include_directories(${OVERLAY_TARGET} PRIVATE ${OVERLAY_INCLUDE_DIRS})
  target_compile_definitions(${OVERLAY_TARGET} PRIVATE ${OVERLAY_DEFINITIONS})
  target_link_libraries(${OVERLAY_TARGET} PRIVATE ${OVERLAY_LIBRARIES})
  target_compile_features(${OVERLAY_TARGET} PRIVATE cxx_std_17)
endif()

# The headless tests: the core, the layout and the input map with a recording draw backend, and the Resolution
# Scale help. No SDL, no GPU.
if(OVERLAY_BUILD_TESTS)
  enable_testing()
  set(OVERLAY_INPUT_SOURCES ${OVERLAY_DIR}/input/input_map.cpp ${OVERLAY_DIR}/input/consoles.cpp)
  add_executable(input_map_test ${OVERLAY_DIR}/tests/input_map_test.cpp ${OVERLAY_INPUT_SOURCES})
  add_executable(overlay_core_test ${OVERLAY_DIR}/tests/overlay_core_test.cpp ${OVERLAY_CORE_SOURCES})
  add_executable(example_table_test ${OVERLAY_DIR}/tests/example_table_test.cpp ${OVERLAY_CORE_SOURCES}
                                    ${OVERLAY_DIR}/example_options.cpp)
  add_executable(resolution_scale_test ${OVERLAY_DIR}/tests/resolution_scale_test.cpp ${OVERLAY_DIR}/core/resolution_scale.cpp)
  foreach(t input_map_test overlay_core_test example_table_test resolution_scale_test)
    target_include_directories(${t} PRIVATE ${OVERLAY_DIR})
    target_compile_definitions(${t} PRIVATE OVERLAY_PREFIX="TEST")
    target_compile_features(${t} PRIVATE cxx_std_17)
    add_test(NAME ${t} COMMAND ${t})
  endforeach()
  # Keys and the mouse pointer through the SDL2 adapter, where the port builds with SDL2.
  if(OVERLAY_SDL STREQUAL "2")
    find_package(SDL2 QUIET)
    if(TARGET SDL2::SDL2)
      add_executable(sdl2_key_test ${OVERLAY_DIR}/tests/sdl2_key_test.cpp ${OVERLAY_DIR}/sdl/overlay_sdl2.cpp
                                   ${OVERLAY_CORE_SOURCES})
      target_include_directories(sdl2_key_test PRIVATE ${OVERLAY_DIR})
      target_compile_definitions(sdl2_key_test PRIVATE OVERLAY_PREFIX="TEST")
      target_compile_features(sdl2_key_test PRIVATE cxx_std_17)
      target_link_libraries(sdl2_key_test PRIVATE SDL2::SDL2)
      add_test(NAME sdl2_key_test COMMAND sdl2_key_test)
    endif()
  endif()
endif()
