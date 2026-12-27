# SPDX-License-Identifier: MIT
# Harry Potter and the Sorcerer's Stone (Xbox, USA): what engine/CMakeLists.txt builds for -DGAME=hp1.
# The step lock (steplock.c, addresses in clock.c) and Hor+ (wideview.c, addresses in view.c).
set(GAME_TARGET hp1_recomp)
set(GAME_PREFIX HP1)
set(GAME_HOOKS_SRC ${GAME_DIR}/hooks.c)
set(GAME_SOURCES
    ${GAME_HOOKS_SRC}
    ${GAME_DIR}/game.c
    ${GAME_DIR}/clock.c
    ${GAME_DIR}/tweaks.c
    ${GAME_DIR}/devtools.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/common/steplock.c
    ${GAME_DIR}/view.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/common/wideview.c
    ${GAME_DIR}/pause.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/common/boot.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/common/diag.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/xdk/xdk_hooks.c
)
set(GAME_OPTIONS_SRC ${GAME_DIR}/options.cpp)
# The highest Resolution Scale step that held 60 fps in the heaviest room of the play-test session (M1 Pro, the play5
# replay, docs/settings-audit-hp1.md section 4): the first-run step is the display's best one, never above this. 0 = no cap.
set(GAME_SCALE_SMOOTH_MAX 3)
set(GAME_PAD_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src/common/xbox_pad.cpp)
