// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
//
// resolution_scale.cpp: see resolution_scale.h.
#include "resolution_scale.h"

#include <vector>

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

// Steps as percent of the base (100 = 1x, 150 = 1.5x). The whole-step functions below are these with 1x..max_scale.
std::string scale_name(int pct) {
  std::string s = num(pct / 100);
  if (int f = pct % 100) {
    s += "." + (f < 10 ? "0" + num(f) : num(f));
    if (s.back() == '0') s.pop_back();
  }
  return s + "x";
}

int scaled_px(int base, int pct) { return (int)(((long long)base * pct + 50) / 100); }

int render_width(int base_w, int pct, int aspect_w, int aspect_h, int square) {
  if (!square || aspect_w <= 0 || aspect_h <= 0) return scaled_px(base_w, pct);
  // the renderer's factor (nv2a_post_surface_dims): shape / (4:3), halved for a base already 1280 wide (2x across)
  long long num_ = (long long)base_w * pct * aspect_w * 3, den = 100LL * aspect_h * 4 * (base_w >= 1280 ? 2 : 1);
  return (int)((2 * num_ + den) / (2 * den));               // to the nearest pixel, as the renderer rounds
}

namespace {
std::string size_text(int base_w, int base_h, int pct, int aspect_w, int aspect_h, int square) {
  return num(render_width(base_w, pct, aspect_w, aspect_h, square)) + "×" + num(scaled_px(base_h, pct));
}
// The 0-based step whose render height first reaches the lines, the last one if none does; -1 when unknown.
int recommended_step(int base_h, int lines, const int *steps, int n) {
  if (base_h <= 0 || lines <= 0 || n < 1) return -1;
  for (int i = 0; i < n; i++) {
    if (scaled_px(base_h, steps[i]) >= lines) return i;
  }
  return n - 1;
}
std::vector<int> whole_steps(int max_scale) {
  std::vector<int> v;
  for (int s = 1; s <= max_scale; s++) v.push_back(s * 100);
  return v;
}
}  // namespace

std::string scale_step_text_pct(int base_w, int base_h, int pct, int aspect_w, int aspect_h, int square) {
  return scale_name(pct) + " = " + size_text(base_w, base_h, pct, aspect_w, aspect_h, square) + " (" +
         resolution_tier(scaled_px(base_h, pct)) + ")";
}

std::string scale_choice_label_pct(int base_w, int base_h, int pct, int aspect_w, int aspect_h, int square) {
  std::string tier = resolution_tier_short(scaled_px(base_h, pct));
  return scale_name(pct) + "  " + size_text(base_w, base_h, pct, aspect_w, aspect_h, square) + (tier.empty() ? "" : "  " + tier);
}

int default_scale_step(int base_h, const int *steps, int n, int fallback, int disp_w, int disp_h, int aspect_w,
                       int aspect_h, int smooth_cap_pct) {
  int best = recommended_step(base_h, picture_lines(disp_w, disp_h, aspect_w, aspect_h), steps, n);
  int choice = best >= 0 ? best : fallback;
  while (smooth_cap_pct > 0 && choice > 0 && steps[choice] > smooth_cap_pct) choice--;
  return choice;
}

std::string scale_help_steps(int base_w, int base_h, int pct, const int *steps, int n, int disp_w, int disp_h,
                             int aspect_w, int aspect_h, int smooth_cap_pct, int smooth_fps, int square) {
  std::string s = scale_step_text_pct(base_w, base_h, pct, aspect_w, aspect_h, square) + ".";
  int lines = picture_lines(disp_w, disp_h, aspect_w, aspect_h);
  int at = recommended_step(base_h, lines, steps, n);
  if (at < 0) return s + " The display size is unknown, so no step is marked as best.";
  int best = steps[at];
  if (smooth_cap_pct > 0) {                                 // the cap names a step of this list: the highest under it
    int cap = steps[0];                                     // (the first step when the cap is below every step)
    for (int i = 0; i < n; i++) if (steps[i] <= smooth_cap_pct) cap = steps[i];
    smooth_cap_pct = cap;
  }
  std::string fills = scaled_px(base_h, best) >= lines ? "the smallest step that fills its " + num(lines) + " lines."
                                                   : "the highest step; the display has more lines.";
  std::string disp = "this display (" + num(disp_w) + "×" + num(disp_h) + " pixels)";
  if (smooth_cap_pct > 0 && best > smooth_cap_pct) {        // the display wants more than the game keeps smooth
    std::string smooth = "smooth " + num(smooth_fps > 0 ? smooth_fps : 60) + " fps";
    std::string cap = scale_name(smooth_cap_pct);
    std::string need = disp + " would need " + scale_name(best) +
                       (scaled_px(base_h, best) >= lines ? " to fill its " : ", the highest step, for its ") + num(lines) +
                       " lines, which drops frames in the busiest scenes.";
    if (pct == smooth_cap_pct) return s + " This is the best step for " + smooth + ": " + need;
    s += " Best for " + smooth + ": " + cap + "; " + need;
    if (pct > smooth_cap_pct) s += " Steps above " + cap + " can drop frames there.";
    return s;
  }
  if (pct == best) return s + " This is the best step for " + disp + ": " + fills;
  s += " Best for " + disp + ": " + scale_name(best) + ", " + fills;
  if (pct > best) s += " Steps above it only smooth edges, at a cost.";
  return s;
}

std::string scale_step_text(int base_w, int base_h, int scale, int aspect_w, int aspect_h, int square) {
  return scale_step_text_pct(base_w, base_h, scale * 100, aspect_w, aspect_h, square);
}

std::string scale_choice_label(int base_w, int base_h, int scale, int aspect_w, int aspect_h, int square) {
  return scale_choice_label_pct(base_w, base_h, scale * 100, aspect_w, aspect_h, square);
}

int default_scale_choice(int base_h, int max_scale, int fallback, int disp_w, int disp_h, int aspect_w, int aspect_h,
                         int smooth_cap) {
  std::vector<int> v = whole_steps(max_scale);
  if (v.empty()) return fallback;
  return default_scale_step(base_h, v.data(), (int)v.size(), fallback, disp_w, disp_h, aspect_w, aspect_h,
                            smooth_cap * 100);
}

std::string scale_help(int base_w, int base_h, int scale, int max_scale, int disp_w, int disp_h, int aspect_w,
                       int aspect_h, int smooth_cap, int square) {
  std::vector<int> v = whole_steps(max_scale);
  return scale_help_steps(base_w, base_h, scale * 100, v.data(), (int)v.size(), disp_w, disp_h, aspect_w, aspect_h,
                          smooth_cap * 100, 60, square);
}

}  // namespace ov
