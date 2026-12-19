# SPDX-License-Identifier: MIT
# Harry Potter and the Sorcerer's Stone (Xbox, USA): what engine/CMakeLists.txt builds for -DGAME=hp1.
# No step lock (the title paces itself on the vblank) and no Hor+ yet, so steplock.c and wideview.c are not linked.
set(GAME_TARGET hp1_recomp)
set(GAME_PREFIX HP1)
set(GAME_HOOKS_SRC ${GAME_DIR}/hooks.c)
set(GAME_SOURCES
    ${GAME_HOOKS_SRC}
    ${GAME_DIR}/game.c
    ${GAME_DIR}/view.c
    ${GAME_DIR}/pause.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/common/boot.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/common/diag.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/xdk/xdk_hooks.c
)
set(GAME_OPTIONS_SRC ${GAME_DIR}/options.cpp)
set(GAME_PAD_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src/common/xbox_pad.cpp)
