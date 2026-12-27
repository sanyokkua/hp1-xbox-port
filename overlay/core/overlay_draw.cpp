// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
//
// The layout of the menu and its drawing, through our own small draw API (draw.h). All sizes scale with s = H / 720.
// Every shape and every hit rectangle is made here, so a click can be turned into an action by the core.
#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "overlay_core.h"

namespace ov {
namespace {

// ---------- colours ----------
const Color kInk = rgba(233, 237, 241), kDim = rgba(152, 162, 173), kAccent = rgba(77, 163, 255);
const Color kPanel = rgba(14, 17, 22, 191);            // about 75% opaque
const Color kStrip = rgba(10, 12, 16, 230);            // the help strip and the modal: about 90%
const Color kLine = rgba(255, 255, 255, 26);
const Color kWarn = rgba(255, 207, 122), kRed = rgba(255, 138, 128), kGreen = rgba(111, 220, 111);
const Color kBody = rgba(28, 34, 43), kBodyLine = rgba(58, 67, 80), kPart = rgba(38, 45, 55), kPartLine = rgba(89, 99, 111);

struct Frame {
  Draw &d;
  Core &c;
  float W, H, s;
  float px, py, pw, ph;                                  // the panel
  float rx, ry, rw, rh;                                  // the rows area
  std::vector<ConsoleValue> vals;                        // what the game receives now (for the test and the highlight)
  InputPad pad;
  bool have_vals = false;
};

float fs(const Frame &f, float k) { return k * f.s; }

void hit(Frame &f, float x, float y, float w, float h, int kind, int a = 0, int b = 0) {
  f.c.hits.push_back({x, y, w, h, kind, a, b});
}

// A hit rectangle inside the scrolled rows area: only the part that shows can be clicked.
void row_hit(Frame &f, float x, float y, float w, float h, int kind, int a = 0, int b = 0) {
  float y0 = std::max(y, f.ry), y1 = std::min(y + h, f.ry + f.rh);
  if (y1 > y0) hit(f, x, y0, w, y1 - y0, kind, a, b);
}

float text_w(Frame &f, float size, const std::string &s) { return f.d.measure_text(size, s.c_str()); }

// Text vertically centred on cy.
void text_c(Frame &f, float x, float cy, float size, Color c, const std::string &s) {
  f.d.text(x, cy - line_height(size) * 0.5f, size, c, s.c_str());
}
void text_mid(Frame &f, float cx, float cy, float size, Color c, const std::string &s) {
  text_c(f, cx - text_w(f, size, s) * 0.5f, cy, size, c, s);
}

std::vector<std::string> wrap(Frame &f, float size, float width, const std::string &s) {
  return wrap_text(s, width, [&](const std::string &t) { return text_w(f, size, t); });
}

// ---------- small shapes ----------
void arrow_head(Frame &f, float cx, float cy, float r, int dir, Color c) {   // dir -1 left, +1 right
  f.d.triangle(cx + dir * r, cy, cx - dir * r * 0.7f, cy - r, cx - dir * r * 0.7f, cy + r, c);
}

// One of the four PlayStation face symbols, drawn with lines: 0 cross, 1 circle, 2 square, 3 triangle.
void ps_symbol(Frame &f, int which, float cx, float cy, float r, Color c) {
  float th = std::max(1.5f, r * 0.2f), a = r * 0.55f;
  Draw &d = f.d;
  if (which == 0) { d.line(cx - a, cy - a, cx + a, cy + a, th, c); d.line(cx - a, cy + a, cx + a, cy - a, th, c); }
  else if (which == 1) d.circle_outline(cx, cy, r * 0.6f, th, c);
  else if (which == 2) d.round_rect_outline(cx - a, cy - a, 2 * a, 2 * a, 0, th, c);
  else {
    float t = r * 0.62f;
    d.line(cx, cy - t, cx + t, cy + t * 0.7f, th, c);
    d.line(cx + t, cy + t * 0.7f, cx - t, cy + t * 0.7f, th, c);
    d.line(cx - t, cy + t * 0.7f, cx, cy - t, th, c);
  }
}

// A face button as the player's own pad prints it, for the hints: south or east.
void pad_face(Frame &f, int layout, int pos, float cx, float cy, float r) {
  f.d.circle_outline(cx, cy, r, std::max(1.2f, r * 0.12f), kDim);
  if (layout == LAYOUT_PLAYSTATION) ps_symbol(f, pos == POS_SOUTH ? 0 : 1, cx, cy, r, kInk);
  else {
    bool south = pos == POS_SOUTH;
    const char *label = layout == LAYOUT_NINTENDO ? (south ? "B" : "A") : (south ? "A" : "B");
    text_mid(f, cx, cy, r * 1.25f, kInk, label);
  }
}

// ---------- the controller diagram (design space 360 x 230) ----------
struct Pen { Frame &f; float ox, oy, k; };

Color lit_fill(bool lit) { return lit ? kAccent : kPart; }

void pill(Pen &p, int control, float x, float y, float w, bool lit, float fill, const char *label) {
  Draw &d = p.f.d;
  d.round_rect(p.ox + x * p.k, p.oy + y * p.k, w * p.k, 20 * p.k, 8 * p.k, lit_fill(lit));
  if (fill > 0 && !lit) d.round_rect(p.ox + x * p.k, p.oy + y * p.k, std::max(8.0f * p.k, w * p.k * fill), 20 * p.k, 8 * p.k, with_alpha(kAccent, 150));
  d.round_rect_outline(p.ox + x * p.k, p.oy + y * p.k, w * p.k, 20 * p.k, 8 * p.k, 1.2f, kPartLine);
  text_mid(p.f, p.ox + (x + w / 2) * p.k, p.oy + 10 * p.k + y * p.k, 11 * p.k, lit ? rgba(6, 18, 31) : rgba(201, 208, 215), label);
  (void)control;
}

void controller(Frame &f, int console, float ox, float oy, float k, int hi) {
  Draw &d = f.d;
  const ConsoleDef &def = console_def(console);
  Pen p{f, ox, oy, k};
  auto lit = [&](int ctl) { return ctl >= 0 && (ctl == hi || (f.have_vals && f.vals[ctl].down)); };
  auto level = [&](int ctl) { return f.have_vals && ctl >= 0 ? f.vals[ctl].value / 255.0f : 0.0f; };
  auto ctl = [&](int pos) { return control_for_pos(console, pos); };
  auto name = [&](int c) { return c >= 0 ? def.controls[c].name : ""; };
  // the pills name the player's own pad too: "Black (RB)", "Black (R1)"
  std::string label[4];
  auto host = [&](int pos, int slot) -> const char * { label[slot] = control_label(console, ctl(pos), f.pad.family); return label[slot].c_str(); };
  bool ps = console == CONSOLE_PS || console == CONSOLE_PS1;

  d.round_rect(ox + 8 * k, oy + 52 * k, 344 * k, 160 * k, 64 * k, kBody);
  d.round_rect_outline(ox + 8 * k, oy + 52 * k, 344 * k, 160 * k, 64 * k, 1.5f, kBodyLine);
  int lt = ctl(POS_LT), rt = ctl(POS_RT), l1 = ctl(POS_L1), r1 = ctl(POS_R1);
  pill(p, lt, 52, 4, 70, lit(lt), level(lt), host(POS_LT, 0));
  pill(p, rt, 238, 4, 70, lit(rt), level(rt), host(POS_RT, 1));
  pill(p, l1, 52, 28, 70, lit(l1), 0, host(POS_L1, 2));
  pill(p, r1, 238, 28, 70, lit(r1), 0, host(POS_R1, 3));
  pill(p, ctl(POS_BACK), 140, 100, 40, lit(ctl(POS_BACK)), 0, name(ctl(POS_BACK)));
  pill(p, ctl(POS_START), 184, 100, 40, lit(ctl(POS_START)), 0, name(ctl(POS_START)));

  // face buttons: north, west, east, south
  const struct { int pos; float x, y; Color ps_c, xb_c; } faces[] = {
    {POS_NORTH, 285, 82, rgba(111, 224, 176), rgba(255, 210, 77)}, {POS_WEST, 258, 108, rgba(255, 154, 213), rgba(111, 168, 255)},
    {POS_EAST, 312, 108, rgba(255, 127, 138), rgba(255, 107, 107)}, {POS_SOUTH, 285, 134, rgba(127, 178, 255), rgba(111, 220, 111)}};
  for (const auto &fc : faces) {
    int c = ctl(fc.pos);
    Color col = ps ? fc.ps_c : fc.xb_c;
    float cx = ox + fc.x * k, cy = oy + fc.y * k, r = 15 * k;
    d.circle(cx, cy, r, lit_fill(lit(c)));
    d.circle_outline(cx, cy, r, 2, col);
    Color ink = lit(c) ? rgba(6, 18, 31) : col;
    if (ps) ps_symbol(f, fc.pos == POS_SOUTH ? 0 : fc.pos == POS_EAST ? 1 : fc.pos == POS_WEST ? 2 : 3, cx, cy, r, ink);
    else text_mid(f, cx, cy, 15 * k, ink, name(c));
  }

  // the D-pad
  float dx = ps ? 80 : 118, dy = ps ? 110 : 160;
  const struct { int pos; float x, y, w, h; } arms[] = {
    {POS_DPAD_UP, -10, -31, 20, 22}, {POS_DPAD_DOWN, -10, 9, 20, 22}, {POS_DPAD_LEFT, -31, -10, 22, 20}, {POS_DPAD_RIGHT, 9, -10, 22, 20}};
  d.rect(ox + (dx - 9) * k, oy + (dy - 9) * k, 18 * k, 18 * k, kPart);
  for (const auto &a : arms)
    d.round_rect(ox + (dx + a.x) * k, oy + (dy + a.y) * k, a.w * k, a.h * k, 3 * k, lit_fill(lit(ctl(a.pos))));

  // the sticks: the base lights when clicked, the dot follows what the game receives
  const struct { int click, ax, ay; float x, y; } sticks[] = {
    {POS_LSTICK, POS_LX, POS_LY, ps ? 130.0f : 80.0f, ps ? 165.0f : 110.0f}, {POS_RSTICK, POS_RX, POS_RY, 230.0f, 165.0f}};
  for (const auto &st : sticks) {
    if (ctl(st.ax) < 0) continue;                          // a pad without sticks (PS1 digital) draws none
    float cx = ox + st.x * k, cy = oy + st.y * k;
    d.circle(cx, cy, 20 * k, lit_fill(lit(ctl(st.click))));
    d.circle_outline(cx, cy, 20 * k, 1.5f, kPartLine);
    float vx = 0, vy = 0;
    int cx_ctl = ctl(st.ax), cy_ctl = ctl(st.ay);
    if (f.have_vals && cx_ctl >= 0 && cy_ctl >= 0) {
      vx = (f.vals[cx_ctl].value - 127.5f) / 127.5f;
      vy = (f.vals[cy_ctl].value - 127.5f) / 127.5f;
      if (def.y_up) vy = -vy;                              // back to screen direction: down is positive
    }
    d.circle(cx + vx * 11 * k, cy + vy * 11 * k, 9 * k, rgba(154, 165, 177));
  }
}

void keyboard(Frame &f, float ox, float oy, float k, int hi) {
  Draw &d = f.d;
  Core &c = f.c;
  d.round_rect(ox + 4 * k, oy + 8 * k, 352 * k, 168 * k, 12 * k, kBody);
  d.round_rect_outline(ox + 4 * k, oy + 8 * k, 352 * k, 168 * k, 12 * k, 1.5f, kBodyLine);
  struct Key { const char *name, *label; float x, y, w; };
  std::vector<Key> keys;
  static const char *const rows[3] = {"QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM"};
  static char letters[26][2];
  for (int r = 0; r < 3; r++)
    for (int i = 0; rows[r][i]; i++) {
      char *l = letters[rows[r][i] - 'A'];
      l[0] = rows[r][i]; l[1] = 0;
      keys.push_back({l, l, 16.0f + r * 14 + i * 33, 22.0f + r * 36, 30});
    }
  keys.push_back({"Tab", "Tab", 16, 138, 52});
  keys.push_back({"Left Shift", "Shift", 72, 138, 70});
  keys.push_back({"Space", "Space", 146, 138, 130});
  keys.push_back({"Return", "Return", 280, 138, 64});
  for (const Key &key : keys) {
    bool down = false, used = false;
    std::lock_guard<std::mutex> g(c.lock);
    down = input_map_key_is_down(c.map, key.name);
    used = input_map_key_is_bound(c.map, key.name);
    (void)hi;
    float x = ox + key.x * k, y = oy + key.y * k;
    d.round_rect(x, y, key.w * k, 30 * k, 5 * k, down ? kAccent : used ? rgba(40, 66, 95) : kPart);
    d.round_rect_outline(x, y, key.w * k, 30 * k, 5 * k, 1.2f, used ? kAccent : kBodyLine);
    text_mid(f, x + key.w * k / 2, y + 15 * k, 12 * k, down ? rgba(6, 18, 31) : kInk, key.label);
  }
}

// ---------- a flow of text and arrows, wrapped at a width ----------
struct Flow {
  Frame &f; float x0, x, y, w, size, lh; Color col;
  void put(const std::string &s, Color c) {
    float tw = text_w(f, size, s);
    if (x > x0 && x + tw > x0 + w) { x = x0; y += lh; }
    text_c(f, x, y + lh * 0.5f, size, c, s);
    x += tw;
  }
  void arrow() {
    float a = size * 0.9f;
    if (x > x0 && x + a + size > x0 + w) { x = x0; y += lh; }
    float cy = y + lh * 0.5f;
    f.d.line(x + size * 0.15f, cy, x + a - size * 0.1f, cy, 1.6f, kDim);
    arrow_head(f, x + a, cy, size * 0.28f, 1, kDim);
    x += a + size * 0.4f;
  }
};

// ---------- the three parts of the help ----------
struct Help { std::string what, see, risk; const char *t1, *t2, *t3; };

std::string safe(const char *s) { return s ? s : ""; }

Help help_for(Frame &f, const std::vector<Item> &it) {
  Core &c = f.c;
  Help h{"", "", "", "What it does", "What you will see", "Watch out"};
  if (c.zone == ZONE_BAR) {
    h.t1 = c.bar ? "Close Menu" : "Exit Game";
    if (c.bar) { h.what = "Hides this menu. The game goes on where it was."; h.see = "The game, right where you left it."; h.risk = "None."; }
    else { h.what = "Quits the game safely. Your settings are saved."; h.see = "A question first, then the game closes."; h.risk = "Progress since your last save in the game is lost."; }
    return h;
  }
  if (c.test) {
    h.what = "Shows what the game receives from your controller and keyboard.";
    h.see = "Buttons light up, the sticks move, and the table shows the game action.";
    h.risk = std::string("The game ignores input while the test runs. To end it: hold ") + pad_glyph(f.pad.family, GLYPH_CLOSE) +
             " for one second, or press Esc, or click.";
    return h;
  }
  if (c.zone == ZONE_SECTIONS) {
    h.t1 = "Sections";
    h.what = "Pick a group of settings with Up and Down. Accept opens it; Back closes the menu.";
    h.see = "The settings of that group appear on the right. RB (E) jumps to Exit Game and Close Menu, LB (Q) back here.";
    h.risk = "None.";
    return h;
  }
  if (c.item < (int)it.size() && it[c.item].pad) {
    const OverlayControl *ct = control_at(c.mapi);
    std::string fn = ct ? safe(ct->function) : "";
    h.what = c.wait_key ? "Press the new key for \"" + fn + "\". Esc cancels." : "Press Accept, then the new key for \"" + fn + "\".";
    h.see = "The key changes in the table and on the picture.";
    h.risk = "A key that is used twice swaps places with the old one.";
    return h;
  }
  if (c.item < (int)it.size()) {
    const OverlayRow *r = it[c.item].row;
    h.what = safe(r->what); h.see = safe(r->see); h.risk = safe(r->risk);
  }
  return h;
}

// ---------- the pieces of the menu ----------
void sections_column(Frame &f, float x, float y, float w, const std::vector<int> &secs) {
  static const char *const names[OV_SECTION_COUNT] = {"Graphics", "Sound", "Controls", "Tweaks", "Other"};
  Core &c = f.c;
  float rh = fs(f, 42), gap = fs(f, 4);
  for (size_t i = 0; i < secs.size(); i++) {
    float ry = y + i * (rh + gap);
    bool sel = secs[i] == c.sec, foc = sel && c.zone == ZONE_SECTIONS;
    if (sel) {
      f.d.round_rect(x, ry, w, rh, fs(f, 9), rgba(255, 255, 255, 22));
      f.d.round_rect(x, ry + fs(f, 8), fs(f, 4), rh - fs(f, 16), fs(f, 2), kAccent);
    }
    if (foc) f.d.round_rect_outline(x, ry, w, rh, fs(f, 9), 2, kAccent);
    text_c(f, x + fs(f, 16), ry + rh / 2, fs(f, 21), sel ? kInk : rgba(201, 208, 215), names[secs[i]]);
    hit(f, x, ry, w, rh, HIT_SECTION, secs[i]);
  }
}

void value_cell(Frame &f, const OverlayRow *r, int idx, float x, float y, float w, float h, bool dim) {
  Draw &d = f.d;
  Core &c = f.c;
  if (r->action) {
    float bw = std::min(w, text_w(f, fs(f, 17), safe(r->action_label)) + fs(f, 40));
    float bx = x + w - bw;
    d.round_rect_outline(bx, y + fs(f, 6), bw, h - fs(f, 12), fs(f, 8), 1.5f, rgba(255, 255, 255, 70));
    text_mid(f, bx + bw / 2, y + h / 2, fs(f, 17), kInk, safe(r->action_label));
    return;
  }
  int n = row_n(r);
  if (n <= 0) {                                            // an info row: its text, right aligned
    std::string t = safe(r->action_label);
    text_c(f, x + w - text_w(f, fs(f, 18), t), y + h / 2, fs(f, 18), kDim, t);
    return;
  }
  int v = row_value(r);
  float aw = fs(f, 34);
  Color la = with_alpha(kDim, v > 0 ? 255 : 60), ra = with_alpha(kDim, v < n - 1 ? 255 : 60);
  arrow_head(f, x + aw / 2, y + h / 2, fs(f, 7), -1, la);
  arrow_head(f, x + w - aw / 2, y + h / 2, fs(f, 7), 1, ra);
  d.push_clip(x + aw, y, w - 2 * aw, h);
  std::string t = safe(r->choices[v]);
  float size = fs(f, 21), room = w - 2 * aw, tw = text_w(f, size, t);
  if (tw > room && tw > 0) { size *= room / tw * 0.98f; tw = text_w(f, size, t); }   // a long choice is drawn smaller, not cut
  text_c(f, tw < room ? x + (room - tw) / 2 + aw : x + aw, y + h / 2, size, dim ? kDim : rgba(255, 255, 255), t);
  d.pop_clip();
  row_hit(f, x, y, aw, h, HIT_ARROW, idx, 0);
  row_hit(f, x + w - aw, y, aw, h, HIT_ARROW, idx, 1);
  (void)c;
}

void tag(Frame &f, float &x, float cy, const char *label, Color bg, Color ink) {
  float size = fs(f, 14), w = text_w(f, size, label) + fs(f, 16);
  f.d.round_rect(x, cy - fs(f, 11), w, fs(f, 22), fs(f, 11), bg);
  text_mid(f, x + w / 2, cy, size, ink, label);
  x += w + fs(f, 8);
}

// The controller picture, the status line and the mapping table.
float pad_item_height(Frame &f, float avail) {
  float dw = std::min(avail * 0.46f, fs(f, 360));
  float left = dw * 230.0f / 360.0f + fs(f, 12) + fs(f, 78);
  float right = fs(f, 30) + std::max(1, f.c.ncontrols) * fs(f, 28);
  return std::max(left, right) + fs(f, 12);
}

void status_lines(Frame &f, float x, float y, float w) {
  Core &c = f.c;
  float size = fs(f, 15.5f), lh = fs(f, 20);
  const ConsoleDef &def = console_def(c.map.console);
  if (!c.test) {
    for (const std::string &l : wrap(f, size, w, "Input test: choose \"Test controller and keys\" below, then press anything."))
      { text_c(f, x, y + lh * 0.5f, size, kDim, l); y += lh; }
    return;
  }
  Flow fl{f, x, x, y, w, size, lh, kInk};
  if (f.pad.connected) {
    const char *lay = f.pad.layout == LAYOUT_PLAYSTATION ? "PlayStation" : f.pad.layout == LAYOUT_NINTENDO ? "Nintendo" : "Xbox";
    fl.put(std::string("Connected: ") + (f.pad.name[0] ? f.pad.name : "controller") + " (" + lay + " layout). ", kDim);
  } else {
    fl.put("No controller seen yet: press a button on it. ", kDim);
  }
  fl.x = x; fl.y += lh;
  bool any = false;
  fl.put("The game receives: ", kInk);
  for (int i = 0; i < c.ncontrols; i++) {
    int ctl = c.controls[i].console_control;
    if (ctl < 0 || ctl >= def.count || control_is_axis(c.map.console, ctl) || !f.vals[ctl].down) continue;
    if (any) fl.put(", ", kDim);
    fl.put(def.controls[ctl].name, kGreen);
    fl.arrow();
    fl.put(safe(c.controls[i].function), kInk);
    any = true;
  }
  if (!any) fl.put("nothing pressed", kDim);
  fl.x = x; fl.y += lh;
  char buf[160];
  int lt = control_for_pos(c.map.console, POS_LT), rt = control_for_pos(c.map.console, POS_RT);
  int lx = control_for_pos(c.map.console, POS_LX), ly = control_for_pos(c.map.console, POS_LY);
  int rx = control_for_pos(c.map.console, POS_RX), ry = control_for_pos(c.map.console, POS_RY);
  if (lt >= 0 && rt >= 0 && (f.vals[lt].value || f.vals[rt].value)) {
    std::snprintf(buf, sizeof buf, "Triggers %d / %d of 255. ", f.vals[lt].value, f.vals[rt].value);
    fl.put(buf, kInk);
  }
  if (lx >= 0 && (f.vals[lx].axis || f.vals[ly].axis || f.vals[rx].axis || f.vals[ry].axis)) {
    std::snprintf(buf, sizeof buf, "Sticks: left %.2f %.2f, right %.2f %.2f. ", f.vals[lx].axis / 32767.0, f.vals[ly].axis / 32767.0,
                  f.vals[rx].axis / 32767.0, f.vals[ry].axis / 32767.0);
    fl.put(buf, kInk);
  }
  fl.put(std::string("To end the test: hold ") + pad_glyph(f.pad.family, GLYPH_CLOSE) + " for 1 s, or press Esc.", kDim);
  if (c.test_hold_t0 >= 0) {                              // the hold so far, as a bar under the text
    float frac = std::min(1.0f, (float)((c.now - c.test_hold_t0) / TEST_EXIT_HOLD_MS));
    float by = fl.y + lh + fs(f, 4), bw = std::min(w, fs(f, 200));
    f.d.round_rect(x, by, bw, fs(f, 8), fs(f, 4), rgba(255, 255, 255, 40));
    f.d.round_rect(x, by, std::max(fs(f, 8), bw * frac), fs(f, 8), fs(f, 4), kAccent);
  }
}

void pad_item(Frame &f, float x, float y, float w, float h, int idx, bool focused) {
  Core &c = f.c;
  Draw &d = f.d;
  float dw = std::min(w * 0.46f, fs(f, 360));
  float k = dw / 360.0f;
  int hi = -1;
  if (focused && c.mapi < c.ncontrols && !c.test) hi = c.controls[c.mapi].console_control;
  d.push_clip(x, std::max(y, f.ry), w, std::min(y + h, f.ry + f.rh) - std::max(y, f.ry));
  if (c.info->pad == OV_PAD_KEYBOARD) keyboard(f, x, y, k, hi);
  else controller(f, c.map.console, x, y, k, hi);
  status_lines(f, x, y + dw * 230.0f / 360.0f + fs(f, 10), dw);

  // the mapping table
  float tx = x + dw + fs(f, 20), tw = w - dw - fs(f, 20), rowh = fs(f, 28), size = fs(f, 16);
  float c1 = tx, c2 = tx + tw * 0.25f, c3 = tx + tw * 0.60f;
  float key_w = c3 - c2 - fs(f, 12) - fs(f, 8);          // the room for the key names: the chip's padding and a gap
  const ConsoleDef &def = console_def(c.map.console);
  text_c(f, c1, y + rowh / 2, fs(f, 13.5f), kDim, c.info->pad == OV_PAD_KEYBOARD ? "Pad button" : "Button");
  text_c(f, c2, y + rowh / 2, fs(f, 13.5f), kDim, "Key");
  text_c(f, c3, y + rowh / 2, fs(f, 13.5f), kDim, "In this game");
  float ty = y + fs(f, 30);
  for (int i = 0; i < c.ncontrols; i++) {
    float ry = ty + i * rowh;
    int ctl = c.controls[i].console_control;
    bool foc = focused && c.mapi == i && !c.test, wait = foc && c.wait_key;
    bool got = c.test && ctl >= 0 && ctl < def.count && f.vals[ctl].down;
    if (foc) d.round_rect(tx - fs(f, 6), ry, tw + fs(f, 6), rowh, fs(f, 6), with_alpha(kAccent, 41));
    if (got) d.round_rect(tx - fs(f, 6), ry, tw + fs(f, 6), rowh, fs(f, 6), with_alpha(kGreen, 56));
    d.line(tx - fs(f, 6), ry + rowh, tx + tw, ry + rowh, 1, kLine);
    // The column is a share of the window: where the console's name and the pad's do not fit, the console's name alone.
    std::string label = ctl >= 0 && ctl < def.count ? control_label(c.map.console, ctl, f.pad.family) : "?";
    if (label != "?" && text_w(f, size, label) > c2 - c1) label = def.controls[ctl].name;
    text_c(f, c1, ry + rowh / 2, size, kInk, label);
    std::string key = "";
    {
      std::lock_guard<std::mutex> g(c.lock);
      key = key_text(c.map, ctl, key_w, [&](const std::string &t) { return text_w(f, size * 0.9f, t); });
    }
    if (wait) key = control_is_axis(c.map.console, ctl) ? (c.wait_half ? "press the + key..." : "press the - key...") : "press a key...";
    float kw = text_w(f, size * 0.9f, key) + fs(f, 12);
    d.round_rect(c2, ry + fs(f, 4), kw, rowh - fs(f, 8), fs(f, 4), wait ? kAccent : rgba(255, 255, 255, 26));
    text_mid(f, c2 + kw / 2, ry + rowh / 2, size * 0.9f, wait ? rgba(6, 18, 31) : kInk, key);
    d.push_clip(c3, ry, tx + tw - c3, rowh);
    const std::string function = safe(c.controls[i].function);
    float room = tx + tw - c3, wide = text_w(f, size, function);
    text_c(f, c3, ry + rowh / 2, wide > room ? size * std::max(0.7f, room / wide) : size, kInk, function);   // smaller, not cut off
    d.pop_clip();
    row_hit(f, tx - fs(f, 6), ry, tw + fs(f, 6), rowh, HIT_MAP, i, idx);
  }
  d.pop_clip();
}

void rows_area(Frame &f, const std::vector<Item> &it) {
  Core &c = f.c;
  Draw &d = f.d;
  float pad = fs(f, 8), rowh = fs(f, 44), grph = fs(f, 30), inner = f.rw - fs(f, 16);

  // pass 1: where everything goes
  struct Slot { float y, h, group_h; };
  std::vector<Slot> slots;
  float y = pad, fy0 = 0, fy1 = 0;
  const char *last_group = nullptr;
  for (size_t i = 0; i < it.size(); i++) {
    Slot s{y, it[i].pad ? pad_item_height(f, inner - fs(f, 16)) : rowh, 0};
    const char *g = it[i].row ? it[i].row->group : nullptr;
    if (g && (!last_group || std::strcmp(g, last_group) != 0)) s.group_h = grph;
    if (g) last_group = g;
    s.y += s.group_h;
    slots.push_back(s);
    y = s.y + s.h;
    if ((int)i == c.item && c.zone == ZONE_ROWS) {
      fy0 = s.y; fy1 = s.y + s.h;
      if (it[i].pad && c.mapi < c.ncontrols) { fy0 = s.y + fs(f, 4) + fs(f, 30) + c.mapi * fs(f, 28); fy1 = fy0 + fs(f, 28); }
    }
  }
  float total = y + pad;
  c.focus_valid = c.zone == ZONE_ROWS && fy1 > fy0;
  if (c.follow && c.focus_valid) {
    c.scroll = scroll_to_show(c.scroll, fy0, fy1, pad, f.rh, total);
    if (c.item == 0 && (!it[0].pad || c.mapi == 0)) c.scroll = 0;   // the first row: show its group title too
  }
  c.follow = false;
  c.scroll = std::max(0.0f, std::min(c.scroll, total - f.rh));
  c.focus_top = f.ry + fy0 - c.scroll;
  c.focus_bottom = f.ry + fy1 - c.scroll;

  // pass 2: draw
  d.push_clip(f.rx, f.ry, f.rw, f.rh);
  for (size_t i = 0; i < it.size(); i++) {
    const Slot &s = slots[i];
    float top = f.ry + s.y - c.scroll;
    if (top + s.h < f.ry || top - s.group_h > f.ry + f.rh) continue;   // out of view
    const OverlayRow *r = it[i].row;
    if (s.group_h > 0) text_c(f, f.rx + fs(f, 28), top - s.group_h / 2 + fs(f, 3), fs(f, 14), kDim, safe(r->group));
    bool foc = c.zone == ZONE_ROWS && (int)i == c.item;
    float x = f.rx + fs(f, 8), w = inner;
    if (it[i].pad) { pad_item(f, x + fs(f, 8), top + fs(f, 4), w - fs(f, 16), s.h, (int)i, foc); continue; }
    if (foc) {
      d.round_rect(x, top, w, s.h, fs(f, 8), with_alpha(kAccent, 41));
      d.round_rect_outline(x, top, w, s.h, fs(f, 8), 1.5f, with_alpha(kAccent, 128));
    }
    float lx = x + fs(f, 14), cy = top + s.h / 2;
    std::string label = safe(r->label);
    text_c(f, lx, cy, fs(f, 21), kInk, label);
    float tx = lx + text_w(f, fs(f, 21), label) + fs(f, 10);
    if (r->tweak) tag(f, tx, cy, "changes game", rgba(90, 58, 7), kWarn);
    if (row_restart_tag(r)) tag(f, tx, cy, "restart", rgba(29, 53, 80), rgba(159, 208, 255));
    row_hit(f, x, top, w, s.h, HIT_ROW, (int)i);            // before the arrows: the later hit wins
    value_cell(f, r, (int)i, x + w - fs(f, 300) - fs(f, 14), top, fs(f, 300), s.h, false);
  }
  d.pop_clip();
}

// The width of one of the help strip's three text columns, for a strip w wide.
static float help_col_w(Frame &f, float w) { return (w - fs(f, 52)) / 3.0f - fs(f, 18); }

// The most lines any help text of this section (and the help shown now) needs at width w: the strip is made that
// tall, so no help is ever cut off.
static int help_lines_needed(Frame &f, const std::vector<Item> &it, float w) {
  float colw = help_col_w(f, w), size = fs(f, 16.5f);
  const char *home_env = std::getenv("HOME");
  std::string home = home_env ? home_env : "";
  size_t most = 0;
  auto need = [&](const std::string &s) { most = std::max(most, wrap(f, size, colw, home_to_tilde(s, home)).size()); };
  Help now = help_for(f, it);
  need(now.what); need(now.see); need(now.risk);
  for (const Item &i : it)
    if (i.row && !i.pad) { need(safe(i.row->what)); need(safe(i.row->see)); need(safe(i.row->risk)); }
  return (int)most;
}

void help_strip(Frame &f, const std::vector<Item> &it, float x, float y, float w, float h) {
  Draw &d = f.d;
  d.rect(x, y, w, h, kStrip);
  d.line(x, y, x + w, y, 1, kLine);
  Help hp = help_for(f, it);
  const std::string *texts[3] = {&hp.what, &hp.see, &hp.risk};
  const char *titles[3] = {hp.t1, hp.t2, hp.t3};
  float cw = (w - fs(f, 52)) / 3.0f, size = fs(f, 16.5f), lh = fs(f, 21);
  const char *home_env = std::getenv("HOME");
  std::string home = home_env ? home_env : "";
  for (int i = 0; i < 3; i++) {
    float cx = x + fs(f, 26) + i * (cw + fs(f, 0));
    float colw = help_col_w(f, w);
    d.push_clip(cx, y, colw + fs(f, 6), h);
    text_c(f, cx, y + fs(f, 20), fs(f, 14), i == 2 ? kWarn : kInk, titles[i]);
    float ty = y + fs(f, 36);
    for (const std::string &l : wrap(f, size, colw, home_to_tilde(*texts[i], home))) {
      if (ty + lh > y + h) break;
      text_c(f, cx, ty + lh / 2, size, rgba(201, 208, 215), l);
      ty += lh;
    }
    d.pop_clip();
  }
}

void button(Frame &f, float x, float y, float w, float h, const char *label, bool primary, bool focus, int kind, int a) {
  Draw &d = f.d;
  float r = fs(f, 8);
  if (primary) d.round_rect(x, y, w, h, r, kAccent);
  else d.round_rect_outline(x, y, w, h, r, 1.5f, with_alpha(kRed, 110));
  if (focus) d.round_rect_outline(x - fs(f, 3), y - fs(f, 3), w + fs(f, 6), h + fs(f, 6), r + fs(f, 3), 3, rgba(255, 255, 255));
  text_mid(f, x + w / 2, y + h / 2, fs(f, 18), primary ? rgba(6, 18, 31) : kRed, label);
  hit(f, x, y, w, h, kind, a);
}

void footer(Frame &f, float x, float y, float w, float h) {
  Core &c = f.c;
  Draw &d = f.d;
  d.line(x, y, x + w, y, 1, kLine);
  float bh = fs(f, 40), by = y + (h - bh) / 2, bw1 = fs(f, 130), bw2 = fs(f, 140), gap = fs(f, 10);
  float close_x = x + w - fs(f, 16) - bw2, exit_x = close_x - gap - bw1;
  button(f, exit_x, by, bw1, bh, "Exit Game", false, c.zone == ZONE_BAR && c.bar == 0, HIT_BAR, 0);
  button(f, close_x, by, bw2, bh, "Close Menu", true, c.zone == ZONE_BAR && c.bar == 1, HIT_BAR, 1);

  float size = fs(f, 15), cy = y + h / 2, hx = x + fs(f, 20), limit = exit_x - fs(f, 16);
  d.push_clip(x, y, limit - x, h);
  if (!c.notice.empty() && c.now < c.notice_until) {
    text_c(f, hx, cy, size, kGreen, c.notice);
  } else if (c.test) {
    text_c(f, hx, cy, size, kDim, std::string("End the test: hold ") + pad_glyph(f.pad.family, GLYPH_CLOSE) +
           " for 1 s, press Esc, or press " + pad_glyph(f.pad.family, GLYPH_CHORD) + ".");
  } else {
    if (f.pad.connected && !c.wait_key) {                  // prompts in the player's own pad's letters or symbols
      pad_face(f, f.pad.layout, POS_SOUTH, hx + fs(f, 10), cy, fs(f, 10));
      text_c(f, hx + fs(f, 26), cy, size, kDim, "Accept");
      float ex = hx + fs(f, 26) + text_w(f, size, "Accept") + fs(f, 28);
      pad_face(f, f.pad.layout, POS_EAST, ex, cy, fs(f, 10));
      text_c(f, ex + fs(f, 16), cy, size, kDim, "Back");
      hx = ex + fs(f, 16) + text_w(f, size, "Back") + fs(f, 16);
      std::string sec = std::string(pad_glyph(f.pad.family, GLYPH_SECTION_PREV)) + " Sections  " + pad_glyph(f.pad.family, GLYPH_SECTION_NEXT) + " Exit / Close";
      text_c(f, hx, cy, size, kDim, sec);
      hx += text_w(f, size, sec) + fs(f, 24);
    }
    // the longest wording that fits in the room left; the shortest still names the keys
    static const char *const kHints[] = {"Up/Down choose, Left/Right change, Enter accept, Esc back, Q sections, E exit/close",
                                         "Arrows choose, Enter accept, Esc back, Q sections, E exit/close",
                                         "Enter accept, Esc back, Q sections, E exit", "Enter, Esc, Q, E"};
    const char *hint = "Press the new key. Esc cancels.";
    if (!c.wait_key) {
      hint = kHints[3];
      for (const char *h : kHints)
        if (text_w(f, size, h) <= limit - hx) { hint = h; break; }
    }
    text_c(f, hx, cy, size, kDim, hint);
  }
  d.pop_clip();
}

void exit_box(Frame &f) {
  Core &c = f.c;
  Draw &d = f.d;
  d.rect(0, 0, f.W, f.H, rgba(0, 0, 0, 128));
  float bw = fs(f, 460), bh = fs(f, 200), bx = (f.W - bw) / 2, by = (f.H - bh) / 2;
  d.round_rect(bx, by, bw, bh, fs(f, 12), rgba(20, 24, 30, 230));
  d.round_rect_outline(bx, by, bw, bh, fs(f, 12), 1.5f, rgba(255, 255, 255, 38));
  hit(f, bx, by, bw, bh, HIT_PANEL);
  text_c(f, bx + fs(f, 24), by + fs(f, 36), fs(f, 22), kInk, std::string("Exit ") + c.info->title + "?");
  float ty = by + fs(f, 66);
  for (const std::string &l : wrap(f, fs(f, 16.5f), bw - fs(f, 48), "Progress since your last save in the game is lost. Your settings are saved.")) {
    text_c(f, bx + fs(f, 24), ty + fs(f, 10), fs(f, 16.5f), rgba(174, 183, 192), l);
    ty += fs(f, 22);
  }
  float bhh = fs(f, 40), byy = by + bh - fs(f, 20) - bhh, w2 = fs(f, 130);
  float exit_x = bx + bw - fs(f, 24) - w2, cancel_x = exit_x - fs(f, 10) - w2;
  button(f, cancel_x, byy, w2, bhh, "Cancel", true, c.modal_btn == 0, HIT_MODAL, 0);
  button(f, exit_x, byy, w2, bhh, "Exit Game", false, c.modal_btn == 1, HIT_MODAL, 1);
}

}  // namespace

bool draw_note(Draw &d, float W, float H, double now_ms) {
  std::string text;
  if (!note_shown(now_ms, text)) return false;
  const float s = H / 720.0f, size = 20 * s, h = 40 * s, w = d.measure_text(size, text.c_str()) + 40 * s, y = H - 70 * s;
  d.round_rect((W - w) / 2, y, w, h, 8 * s, kPanel);
  d.text((W - w) / 2 + 20 * s, y + (h - line_height(size)) / 2, size, kInk, text.c_str());
  return true;
}

void draw_menu(Draw &d, float W, float H) {
  Core &c = core();
  c.width = W;
  c.height = H;
  c.hits.clear();
  if (!c.open || !c.loaded) return;

  std::vector<int> secs = visible_sections();
  if (std::find(secs.begin(), secs.end(), c.sec) == secs.end()) { c.sec = secs[0]; c.item = 0; }
  std::vector<Item> it = items(c.sec);
  c.item = std::max(0, std::min((int)it.size() - 1, c.item));
  c.mapi = std::max(0, std::min(std::max(0, c.ncontrols - 1), c.mapi));

  Frame f{d, c, W, H, H / 720.0f, 0, 0, 0, 0, 0, 0, 0, 0, {}, InputPad(), false};
  {
    std::lock_guard<std::mutex> g(c.lock);
    f.pad = c.pad_eff;
    if (c.test) {
      f.vals.assign(c.map.key.size(), ConsoleValue());
      input_map_read(c.map, c.pad_eff, f.vals.data());
      f.have_vals = true;
    }
  }
  float s = f.s;
  Layout L = menu_layout(W, H, help_lines_needed(f, it, menu_layout(W, H).hw));
  f.px = L.px; f.py = L.py; f.pw = L.pw; f.ph = L.ph;
  float hh = L.header_h, fh = L.footer_h, sw = L.sections_w;
  f.rx = L.rx; f.ry = L.ry; f.rw = L.rw; f.rh = L.rh;
  c.view_top = L.ry; c.view_bottom = L.ry + L.rh; c.help_top = L.hy;
  if (H != c.laid_h) { c.laid_h = H; c.follow = true; }      // a resize: the focused row must still show

  d.rect(0, 0, W, H, rgba(0, 0, 0, 31));                     // the game is dimmed lightly
  d.round_rect(f.px, f.py, f.pw, f.ph, 14 * s, kPanel);
  d.round_rect_outline(f.px, f.py, f.pw, f.ph, 14 * s, 1.2f, rgba(255, 255, 255, 31));
  hit(f, f.px, f.py, f.pw, f.ph, HIT_PANEL);

  // header: the game, the platform, the versions, the keys that open the menu
  float title_w = text_w(f, 25 * s, c.info->title);
  text_c(f, f.px + 22 * s, f.py + hh / 2, 25 * s, rgba(255, 255, 255), c.info->title);
  std::string sub = std::string(c.info->platform) + " port \xC2\xB7 v" + c.port_version;
  if (!c.installer_version.empty()) sub += " \xC2\xB7 installer " + c.installer_version;
  const std::string keys = std::string("F1 \xC2\xB7 Cmd+, \xC2\xB7 ") + pad_glyph(f.pad.family, GLYPH_CHORD);
  float kx = f.px + f.pw - 22 * s - text_w(f, 15 * s, keys);
  text_c(f, kx, f.py + hh / 2, 15 * s, kDim, keys);
  d.push_clip(f.px, f.py, kx - f.px - 10 * s, hh);
  text_c(f, f.px + 22 * s + title_w + 14 * s, f.py + hh / 2 + 2 * s, 16 * s, kDim, sub);
  d.pop_clip();
  d.line(f.px, f.py + hh, f.px + f.pw, f.py + hh, 1, kLine);

  d.line(f.px + sw, f.py + hh, f.px + sw, f.py + f.ph - fh, 1, kLine);
  sections_column(f, f.px + 10 * s, f.py + hh + 10 * s, sw - 20 * s, secs);
  rows_area(f, it);
  help_strip(f, it, L.hx, L.hy, L.hw, L.hh);
  footer(f, f.px, f.py + f.ph - fh, f.pw, fh);
  // The active zone (sections, the section's rows, the Exit Game / Close Menu bar) gets an accent frame, so the player
  // sees where Up/Down, Accept and Back act; LB and RB jump between them.
  if (!c.test && !c.modal) {
    float zx = f.px + 4 * s, zy = f.py + hh + 4 * s, zw = sw - 8 * s, zh = f.ph - hh - fh - 8 * s;   // the sections
    if (c.zone == ZONE_ROWS) { zx = f.px + sw + 4 * s; zw = f.pw - sw - 8 * s; zh = L.hy - zy - 2 * s; }
    if (c.zone == ZONE_BAR) { zx = f.px + 4 * s; zy = f.py + f.ph - fh + 4 * s; zw = f.pw - 8 * s; zh = fh - 8 * s; }
    if (zw > 0 && zh > 0) d.round_rect_outline(zx, zy, zw, zh, 10 * s, 2, with_alpha(kAccent, 150));
  }
  if (c.modal) exit_box(f);
}

// ---------- layout (pure) ----------
Layout menu_layout(float W, float H, int help_lines) {
  float s = H / 720.0f;
  int lines = std::max(4, std::min(16, help_lines));
  Layout L;
  L.px = W * 0.05f; L.py = H * 0.06f; L.pw = W * 0.90f; L.ph = H * 0.88f;
  L.header_h = 56 * s; L.footer_h = 60 * s; L.sections_w = 200 * s; L.help_h = (38 + 21 * lines) * s;
  L.rx = L.px + L.sections_w; L.ry = L.py + L.header_h; L.rw = L.pw - L.sections_w;
  L.rh = std::max(0.0f, L.ph - L.header_h - L.footer_h - L.help_h);
  L.hx = L.rx; L.hy = L.ry + L.rh; L.hw = L.rw; L.hh = L.help_h;
  L.fx = L.px; L.fy = L.py + L.ph - L.footer_h; L.fw = L.pw; L.fh = L.footer_h;
  return L;
}

float scroll_to_show(float scroll, float top, float bottom, float pad, float view, float total) {
  if (bottom + pad > scroll + view) scroll = bottom + pad - view;
  if (top - pad < scroll) scroll = top - pad;               // last: a line taller than the view shows its top
  return std::max(0.0f, std::min(scroll, std::max(0.0f, total - view)));
}

// ---------- text helpers (pure) ----------
std::string key_names(const std::vector<std::string> &keys, float width, const Measure &measure) {
  if (keys.empty()) return "-";
  for (size_t k = keys.size(); k >= 1; k--) {
    std::string t;
    for (size_t i = 0; i < k; i++) t += (i ? ", " : "") + keys[i];
    if (k < keys.size()) t += " +" + std::to_string(keys.size() - k);
    if (k == 1 || measure(t) <= width) return t;
  }
  return keys[0];
}

std::string key_text(const InputMap &m, int ctl, float width, const Measure &measure) {
  if (ctl < 0 || ctl >= (int)m.key.size()) return "";
  if (control_is_axis(m.console, ctl)) {
    float half = (width - measure(" / ")) / 2;
    return key_names(m.key_neg[ctl], half, measure) + " / " + key_names(m.key[ctl], half, measure);
  }
  return m.key[ctl].empty() ? "" : key_names(m.key[ctl], width, measure);
}

std::vector<std::string> wrap_text(const std::string &s, float width, const Measure &measure) {
  std::vector<std::string> lines;
  std::string line;
  auto add_word = [&](const std::string &word) {
    std::string t = line.empty() ? word : line + " " + word;
    if (line.empty() || measure(t) <= width) { line = t; return; }
    lines.push_back(line);
    line = word;
  };
  // a word wider than the width: pieces that end at '/', and any piece still too wide, character by character
  auto add_long = [&](const std::string &word) {
    if (!line.empty()) { lines.push_back(line); line.clear(); }
    std::vector<std::string> tokens;
    std::string tok;
    for (char ch : word) { tok += ch; if (ch == '/') { tokens.push_back(tok); tok.clear(); } }
    if (!tok.empty()) tokens.push_back(tok);
    for (const std::string &t : tokens) {
      if (!line.empty() && measure(line + t) <= width) { line += t; continue; }
      if (!line.empty()) { lines.push_back(line); line.clear(); }
      for (char ch : t) {
        if (!line.empty() && measure(line + ch) > width) { lines.push_back(line); line.clear(); }
        line += ch;
      }
    }
  };
  std::string word;
  auto flush_word = [&]() {
    if (word.empty()) return;
    if (measure(word) > width) add_long(word); else add_word(word);
    word.clear();
  };
  for (char ch : s) {
    if (ch == ' ') flush_word(); else word += ch;
  }
  flush_word();
  if (!line.empty()) lines.push_back(line);
  return lines;
}

std::string home_to_tilde(const std::string &s, const std::string &home) {
  if (home.size() < 2) return s;
  std::string out;
  for (size_t i = 0; i < s.size();) {
    size_t e = i + home.size();
    bool at = s.compare(i, home.size(), home) == 0 && (i == 0 || s[i - 1] != '/' ) &&
              (e >= s.size() || s[e] == '/' || !std::isalnum((unsigned char)s[e]));
    if (at) { out += '~'; i = e; } else out += s[i++];
  }
  return out;
}

}  // namespace ov
