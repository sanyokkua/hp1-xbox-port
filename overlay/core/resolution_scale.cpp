// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
//
// resolution_scale.cpp: see resolution_scale.h.
#include "resolution_scale.h"

namespace ov {

namespace {
struct Tier { int lines; const char *name; };
const Tier kTiers[] = {   // highest first
  {4320, "8K 4320p"}, {2160, "4K UHD 2160p"}, {1440, "QHD 1440p"}, {1080, "Full HD 1080p"}, {720, "HD 720p"}, {480, "SD"},
};
std::string num(int v) { return std::to_string(v); }
}  // namespace

std::string resolution_tier(int lines) {
  for (const Tier &t : kTiers) {
    if (lines * 10 >= t.lines * 9) return lines >= t.lines ? std::string(t.name) : "about " + std::string(t.name);
  }
  return "below SD";
}

int picture_lines(int disp_w, int disp_h, int aspect_w, int aspect_h) {
  if (disp_w <= 0 || disp_h <= 0 || aspect_w <= 0 || aspect_h <= 0) return 0;
  long long fit = (long long)disp_w * aspect_h / aspect_w;   // the height a full-width picture would have
  return fit < disp_h ? (int)fit : disp_h;
}

int recommended_scale(int base_h, int lines, int max_scale) {
  if (base_h <= 0 || lines <= 0 || max_scale < 1) return 0;
  for (int s = 1; s <= max_scale; s++) {
    if (base_h * s >= lines) return s;
  }
  return max_scale;
}

std::string scale_step_text(int base_w, int base_h, int scale) {
  int h = base_h * scale;
  return num(scale) + "x = " + num(base_w * scale) + "×" + num(h) + " (" + resolution_tier(h) + ")";
}

std::string scale_help(int base_w, int base_h, int scale, int max_scale, int disp_w, int disp_h, int aspect_w,
                       int aspect_h) {
  std::string s = scale_step_text(base_w, base_h, scale) + ".";
  int lines = picture_lines(disp_w, disp_h, aspect_w, aspect_h);
  int best = recommended_scale(base_h, lines, max_scale);
  if (!best) return s + " The display size is unknown, so no step is marked as best.";
  s += " Best for this display (" + num(disp_w) + "×" + num(disp_h) + " pixels): " + num(best) + "x";
  if (base_h * best >= lines) s += ", the smallest step that fills its " + num(lines) + " lines.";
  else s += ", the highest step; the display has more lines.";
  if (scale > best) s += " Steps above it only smooth edges, at a cost.";
  return s;
}

}  // namespace ov
