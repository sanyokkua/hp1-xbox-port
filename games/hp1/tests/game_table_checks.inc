// SPDX-License-Identifier: MIT
// Copyright (c) 2026 sanyokkua and contributors
//
// Harry Potter and the Sorcerer's Stone: its part of games/common/tests/table_test.cpp.

// Picture defaults to Screen: this game's Hor+ is proven to leave the game as at 4:3 (docs/PORTING-hp1.md).
static const char *const kPictureDefault = "screen";

static void game_table_checks(const OverlayRow *) {
  CHECK(find("Bloom"));
  // No key on two buttons: Enter on A and Start would select and open the pause menu at once. The sticks are left
  // out: the arrows are both D-pad and stick.
  {
    int nc = 0;
    const OverlayControl *controls = overlay_game_controls(&nc);
    std::set<std::string> keys;
    for (int i = 0; i < nc; i++) {
      const OverlayControl &c = controls[i];
      if (c.console_control == XB_LSTICK_X || c.console_control == XB_LSTICK_Y) continue;
      std::string all = c.default_key;
      for (size_t at = 0, end; at <= all.size(); at = end + 1) {
        end = all.find('|', at);
        if (end == std::string::npos) end = all.size();
        CHECK(keys.insert(all.substr(at, end - at)).second);
      }
    }
  }
  // Resolution Scale starts at the best step for the display the game opens on (HP1: 480 lines, MacBook Pro 16"
  // 3456x2234: 5x; a 1440p monitor: 3x), no higher than the game's smooth-60 cap (game.cmake GAME_SCALE_SMOOTH_MAX,
  // HP1: 3x), at 2x when the display is unknown, and a saved choice is kept.
  {
    CHECK(GAME_SCALE_SMOOTH_MAX == 3);
    const OverlayRow *rs = find("Resolution Scale");
    CHECK(rs && std::string(rs->values[rs->def]) == "300");   // the display wants 5x, the cap is 3x
    g_disp_w = 2560; g_disp_h = 1440;
    rs = find("Resolution Scale");
    CHECK(rs && std::string(rs->values[rs->def]) == "300");
    g_disp_w = g_disp_h = 0;
    rs = find("Resolution Scale");
    CHECK(rs && std::string(rs->values[rs->def]) == "200");
    CHECK(rs && std::string(rs->choices[2]).find("2K") != std::string::npos);   // the label names the tier
    // the labels and the help show the size drawn for the Picture shape now: HP1 keeps Square Pixels off, so 1280
    // columns at 16:9; were it on, the square grid of 16:9 (853 at 1x)
    setenv("RECOMP_SCREEN", "fit", 1);
    nv2a_vk_scale_pct = 300;
    nv2a_vk_square = 0;                                      // as view.c sets it at start
    rs->visible();
    CHECK(std::string(rs->choices[2]) == "3x  3840×1440  2K" && std::string(rs->see).rfind("3x = 3840×1440", 0) == 0);
    nv2a_vk_square = 1;
    rs->visible();
    CHECK(std::string(rs->choices[2]) == "3x  2560×1440  2K" && std::string(rs->see).rfind("3x = 2560×1440", 0) == 0);
    nv2a_vk_square = 0;
    unsetenv("RECOMP_SCREEN");
    // a saved choice wins over the display's best step; with none saved the game starts at the best step
    g_disp_w = 3456; g_disp_h = 2234;
    std::string ini = settings_path();
    std::system(("mkdir -p \"" + ini.substr(0, ini.rfind('/')) + "\"").c_str());
    unsetenv("HP1_SCALE");
    std::remove(ini.c_str());
    core_load();
    CHECK(row_value(find("Resolution Scale")) == 2);
    CHECK(nv2a_vk_scale_pct == 300);
    if (FILE *f = std::fopen(ini.c_str(), "w")) { std::fputs("HP1_SCALE=200\n", f); std::fclose(f); }
    unsetenv("HP1_SCALE");
    core_load();
    CHECK(row_value(find("Resolution Scale")) == 1);
    CHECK(nv2a_vk_scale_pct == 200);
    // an untouched step is not stored by a quit (game_settings_flush), so it follows the next display
    std::remove(ini.c_str());
    unsetenv("HP1_SCALE");
    core_load();
    game_settings_flush();
    std::string text;
    if (FILE *f = std::fopen(ini.c_str(), "r")) { char b[4096]; size_t n = std::fread(b, 1, sizeof b, f); text.assign(b, n); std::fclose(f); }
    CHECK(text.find("HP1_SCALE=") == std::string::npos);
    g_disp_w = 1280; g_disp_h = 720;                         // a 720p display: 2x
    unsetenv("HP1_SCALE");
    core_load();
    CHECK(row_value(find("Resolution Scale")) == 1 && nv2a_vk_scale_pct == 200);
    // the first step follows the saved Picture: a 1600x1200 display gives Screen 4:3 (1200 lines, 3x), 16:9 900 lines (2x)
    g_disp_w = 1600; g_disp_h = 1200;
    unsetenv("HP1_SCALE"); unsetenv("RECOMP_SCREEN");
    std::remove(ini.c_str());
    core_load();
    CHECK(row_value(find("Resolution Scale")) == 2 && nv2a_vk_scale_pct == 300);
    if (FILE *f = std::fopen(ini.c_str(), "w")) { std::fputs("RECOMP_SCREEN=fit\n", f); std::fclose(f); }
    unsetenv("HP1_SCALE"); unsetenv("RECOMP_SCREEN");
    core_load();
    CHECK(row_value(find("Resolution Scale")) == 1 && nv2a_vk_scale_pct == 200 && std::string(getenv("HP1_SCALE")) == "200");
    unsetenv("HP1_SCALE"); unsetenv("RECOMP_SCREEN");
    g_disp_w = 3456; g_disp_h = 2234;
  }
}
