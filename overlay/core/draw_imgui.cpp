// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
//
// Our draw API (draw.h) on Dear ImGui's ImDrawList and font atlas. The only file that draws through ImGui.
// No ImGui widgets, windows or navigation are used: the menu is laid out by overlay_draw.cpp.
#include <cfloat>

#include "draw.h"
#include "imgui.h"

namespace ov {
namespace {

// Roboto Medium (Apache-2.0), compiled in. overlay_font.inc is made by overlay.cmake from fonts/Roboto-Medium.ttf.
const unsigned char kFont[] = {
#include "overlay_font.inc"
};

ImFont *g_font = nullptr;
ImDrawList *g_list = nullptr;

ImU32 col(Color c) { return IM_COL32(c.r, c.g, c.b, c.a); }

class ImGuiDraw : public Draw {
 public:
  void rect(float x, float y, float w, float h, Color c) override { g_list->AddRectFilled({x, y}, {x + w, y + h}, col(c)); }
  void round_rect(float x, float y, float w, float h, float r, Color c) override {
    g_list->AddRectFilled({x, y}, {x + w, y + h}, col(c), r);
  }
  void round_rect_outline(float x, float y, float w, float h, float r, float t, Color c) override {
    g_list->AddRect({x, y}, {x + w, y + h}, col(c), r, 0, t);
  }
  void line(float x0, float y0, float x1, float y1, float t, Color c) override { g_list->AddLine({x0, y0}, {x1, y1}, col(c), t); }
  void circle(float cx, float cy, float r, Color c) override { g_list->AddCircleFilled({cx, cy}, r, col(c)); }
  void circle_outline(float cx, float cy, float r, float t, Color c) override { g_list->AddCircle({cx, cy}, r, col(c), 0, t); }
  void triangle(float x0, float y0, float x1, float y1, float x2, float y2, Color c) override {
    g_list->AddTriangleFilled({x0, y0}, {x1, y1}, {x2, y2}, col(c));
  }
  void text(float x, float y, float size, Color c, const char *s) override { g_list->AddText(g_font, size, {x, y}, col(c), s); }
  float measure_text(float size, const char *s) override { return g_font->CalcTextSizeA(size, FLT_MAX, 0.0f, s).x; }
  void push_clip(float x, float y, float w, float h) override { g_list->PushClipRect({x, y}, {x + w, y + h}, true); }
  void pop_clip() override { g_list->PopClipRect(); }
};

ImGuiDraw g_draw;

}  // namespace

bool imgui_draw_init() {
  if (g_font) return true;
  ImGui::CreateContext();
  ImGuiIO &io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.LogFilename = nullptr;
  ImFontConfig cfg;
  cfg.FontDataOwnedByAtlas = false;                        // the bytes are ours, in the program
  g_font = io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char *>(kFont), (int)sizeof kFont, 0.0f, &cfg);
  if (!g_font) { ImGui::DestroyContext(); return false; }
  return true;
}

Draw &imgui_draw_begin(float width, float height) {
  ImGuiIO &io = ImGui::GetIO();
  io.DisplaySize = ImVec2(width, height);
  io.DeltaTime = 1.0f / 60.0f;                             // nothing here animates
  ImGui::NewFrame();
  g_list = ImGui::GetForegroundDrawList();
  return g_draw;
}

void *imgui_draw_end() {
  g_list = nullptr;
  ImGui::Render();
  return ImGui::GetDrawData();
}

void imgui_draw_shutdown() {
  if (!g_font) return;
  ImGui::DestroyContext();
  g_font = nullptr;
}

}  // namespace ov
