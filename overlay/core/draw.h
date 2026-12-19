// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
//
// draw.h: the small drawing API the menu is laid out with. draw_imgui.cpp implements it on Dear ImGui's draw list;
// the tests implement it by recording. Coordinates are pixels of the drawable, y down. No ImGui types here.
#ifndef OVERLAY_DRAW_H
#define OVERLAY_DRAW_H

#include <cstdint>

namespace ov {

struct Color {
  uint8_t r, g, b, a;
};
constexpr Color rgba(int r, int g, int b, int a = 255) { return Color{(uint8_t)r, (uint8_t)g, (uint8_t)b, (uint8_t)a}; }
constexpr Color with_alpha(Color c, int a) { return Color{c.r, c.g, c.b, (uint8_t)a}; }

inline float line_height(float size) { return size * 1.17f; }   // the height of one line of text of this size

class Draw {
 public:
  virtual ~Draw() {}
  virtual void rect(float x, float y, float w, float h, Color c) = 0;
  virtual void round_rect(float x, float y, float w, float h, float radius, Color c) = 0;
  virtual void round_rect_outline(float x, float y, float w, float h, float radius, float thickness, Color c) = 0;
  virtual void line(float x0, float y0, float x1, float y1, float thickness, Color c) = 0;
  virtual void circle(float cx, float cy, float radius, Color c) = 0;
  virtual void circle_outline(float cx, float cy, float radius, float thickness, Color c) = 0;
  virtual void triangle(float x0, float y0, float x1, float y1, float x2, float y2, Color c) = 0;
  virtual void text(float x, float y, float size, Color c, const char *utf8) = 0;   // y: top of the line
  virtual float measure_text(float size, const char *utf8) = 0;                     // width
  virtual void push_clip(float x, float y, float w, float h) = 0;
  virtual void pop_clip() = 0;
};

// draw_imgui.cpp: the one place that knows Dear ImGui's drawing calls. The backend calls begin() after its own
// NewFrame, lays the menu out through the returned Draw, then end() and renders the returned ImDrawData.
bool imgui_draw_init();                      // context and the compiled-in font; false if it failed
Draw &imgui_draw_begin(float width, float height);
void *imgui_draw_end();                      // ImGui::Render(); returns the ImDrawData *
void imgui_draw_shutdown();

}  // namespace ov

#endif
