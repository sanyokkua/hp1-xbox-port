// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
//
// resolution_scale.cpp: see resolution_scale.h.
#include "resolution_scale.h"

namespace ov {

namespace {
struct Tier { int lines; const char *name, *short_name; };
const Tier kTiers[] = {   // highest first; the short name is what players call it ("2K" for 1440p)
  {4320, "8K 4320p", "8K"}, {2160, "4K UHD 2160p", "4K"}, {1440, "2K QHD 1440p", "2K"}, {1080, "Full HD 1080p", "Full HD"},
  {720, "HD 720p", "HD"}, {480, "SD", "SD"},
};
std::string num(int v) { return std::to_string(v); }
}  // namespace

std::string resolution_tier(int lines) {
  for (const Tier &t : kTiers) {
    if (lines * 10 >= t.lines * 9) return lines >= t.lines ? std::string(t.name) : "about " + std::string(t.name);
  }
  return "below SD";
}

std::string resolution_tier_short(int lines) {
  for (const Tier &t : kTiers) {
    if (lines * 10 >= t.lines * 9) return (lines >= t.lines ? "" : "~") + std::string(t.short_name);
  }
  return "";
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

std::string scale_choice_label(int base_w, int base_h, int scale) {
  std::string tier = resolution_tier_short(base_h * scale);
  return num(scale) + "x  " + num(base_w * scale) + "×" + num(base_h * scale) + (tier.empty() ? "" : "  " + tier);
}

int default_scale_choice(int base_h, int max_scale, int fallback, int disp_w, int disp_h, int aspect_w, int aspect_h,
                         int smooth_cap) {
  int best = recommended_scale(base_h, picture_lines(disp_w, disp_h, aspect_w, aspect_h), max_scale);
  int choice = best ? best - 1 : fallback;
  return smooth_cap > 0 && choice > smooth_cap - 1 ? smooth_cap - 1 : choice;
}

std::string scale_help(int base_w, int base_h, int scale, int max_scale, int disp_w, int disp_h, int aspect_w,
                       int aspect_h, int smooth_cap) {
  std::string s = scale_step_text(base_w, base_h, scale) + ".";
  int lines = picture_lines(disp_w, disp_h, aspect_w, aspect_h);
  int best = recommended_scale(base_h, lines, max_scale);
  if (!best) return s + " The display size is unknown, so no step is marked as best.";
  std::string fills = base_h * best >= lines ? "the smallest step that fills its " + num(lines) + " lines."
                                             : "the highest step; the display has more lines.";
  std::string disp = "this display (" + num(disp_w) + "×" + num(disp_h) + " pixels)";
  if (smooth_cap > 0 && best > smooth_cap) {                // the display wants more than the game keeps at 60 fps
    std::string need = disp + " would need " + num(best) + "x to fill its " + num(lines) +
                       " lines, which drops frames in the busiest scenes.";
    if (scale == smooth_cap) return s + " This is the best step for smooth 60 fps: " + need;
    s += " Best for smooth 60 fps: " + num(smooth_cap) + "x; " + need;
    if (scale > smooth_cap) s += " Steps above " + num(smooth_cap) + "x can drop frames there.";
    return s;
  }
  if (scale == best)
    return s + " This is the best step for this display (" + num(disp_w) + "×" + num(disp_h) + " pixels): " + fills;
  s += " Best for this display (" + num(disp_w) + "×" + num(disp_h) + " pixels): " + num(best) + "x, " + fills;
  if (scale > best) s += " Steps above it only smooth edges, at a cost.";
  return s;
}

}  // namespace ov
