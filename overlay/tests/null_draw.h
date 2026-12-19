// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
//
// A draw backend that only records what it was asked to draw, so the layout runs headless.
#ifndef OVERLAY_NULL_DRAW_H
#define OVERLAY_NULL_DRAW_H

#include <array>
#include <cstring>
#include <string>
#include <vector>

#include "../core/draw.h"

struct RecordingDraw : ov::Draw {
  std::vector<std::string> texts;
  int shapes = 0, clips = 0;
  float max_x = 0, max_y = 0;                       // the farthest a shape reaches inside its clip
  std::vector<std::array<float, 4>> clip;

  float em = 0.55f;                                 // average glyph width per size; raise it to test a wide font
  std::vector<bool> text_cut;                       // per text: did it reach past the right edge of its clip?
  void clear() { texts.clear(); text_cut.clear(); clip.clear(); shapes = clips = 0; max_x = max_y = 0; }
  // true when a text containing `s` was cut off by its clip (or when there is none)
  bool text_clipped(const char *s) const {
    bool found = false;
    for (size_t i = 0; i < texts.size(); i++)
      if (texts[i].find(s) != std::string::npos) { found = true; if (text_cut[i]) return true; }
    return !found;
  }
  bool has_text(const char *s) const {
    for (const std::string &t : texts)
      if (t == s) return true;
    return false;
  }
  bool has_text_containing(const char *s) const {
    for (const std::string &t : texts)
      if (t.find(s) != std::string::npos) return true;
    return false;
  }
  void shape(float x, float y, float w, float h) {
    shapes++;
    float x1 = x + w, y1 = y + h;
    if (!clip.empty()) {
      const std::array<float, 4> &c = clip.back();
      x1 = x1 < c[2] ? x1 : c[2];
      y1 = y1 < c[3] ? y1 : c[3];
    }
    if (x1 > max_x) max_x = x1;
    if (y1 > max_y) max_y = y1;
  }

  void rect(float x, float y, float w, float h, ov::Color) override { shape(x, y, w, h); }
  void round_rect(float x, float y, float w, float h, float, ov::Color) override { shape(x, y, w, h); }
  void round_rect_outline(float x, float y, float w, float h, float, float, ov::Color) override { shape(x, y, w, h); }
  void line(float, float, float, float, float, ov::Color) override { shapes++; }
  void circle(float, float, float, ov::Color) override { shapes++; }
  void circle_outline(float, float, float, float, ov::Color) override { shapes++; }
  void triangle(float, float, float, float, float, float, ov::Color) override { shapes++; }
  void text(float x, float, float size, ov::Color, const char *s) override {
    texts.push_back(s);
    text_cut.push_back(!clip.empty() && x + measure_text(size, s) > clip.back()[2] + 0.5f);
  }
  float measure_text(float size, const char *s) override { return em * size * (float)std::strlen(s); }
  void push_clip(float x, float y, float w, float h) override { clips++; clip.push_back({x, y, x + w, y + h}); }
  void pop_clip() override { clips--; clip.pop_back(); }
};

#endif
