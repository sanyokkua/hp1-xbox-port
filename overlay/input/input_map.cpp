// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
#include "input_map.h"

#include <algorithm>
#include <cmath>

namespace ov {
namespace {

const float kButtonDown = 0.5f;     // a pad button or a direction counts as pressed from here
const float kTriggerDown = 0.25f;   // a trigger counts as "down" from here (its value is always reported)
const float kSwingIn = 0.40f;       // input_pad_learn: a push this far is a swing, its largest value is noted
const float kSwingOut = 0.20f;      // back inside this the swing is over: its largest value counts as the travel

uint8_t byte_of(float x) { return (uint8_t)std::lround(std::min(1.0f, std::max(0.0f, x)) * 255.0f); }

int sector_of(float x, float y) {   // 0 = right, 2 = down (SDL's y), 4 = left, 6 = up
  int s = (int)std::lround(std::atan2(y, x) / (3.14159265358979323846 / 4.0));
  return (s + 8) % 8;
}

// One stick through the shaping. With no zone and no range the values are untouched.
void stick(const InputMap &m, const InputPad &p, int which, float *ox, float *oy) {
  float x = p.v[POS_LX + which * 2], y = p.v[POS_LY + which * 2];
  if (m.dead_zone <= 0.0f && !m.stick_range) { *ox = x; *oy = y; return; }
  float mag = std::sqrt(x * x + y * y), dead = std::max(0.0f, m.dead_zone), reach = 1.0f;
  if (mag <= dead || mag <= 0.0f) { *ox = *oy = 0; return; }
  if (m.stick_range) {
    float r = p.reach[which][sector_of(x, y)];
    if (r > 0.0f) reach = std::min(1.0f, std::max(kReachFloor, r));
  }
  float span = std::max(reach - dead, 0.01f);
  float k = std::min(1.0f, (mag - dead) / span) / mag;
  *ox = x * k;
  *oy = y * k;
}

int count_down(const InputMap &m, const std::vector<std::string> &keys) {
  int n = 0;
  for (const std::string &k : keys)
    if (input_map_key_is_down(m, k.c_str())) n++;
  return n;
}
bool any_down(const InputMap &m, const std::vector<std::string> &keys) { return count_down(m, keys) > 0; }

std::vector<std::string> split_keys(const char *text) {
  std::vector<std::string> v;
  if (!text) return v;
  std::string s = text, cur;
  auto flush = [&]() {
    size_t a = cur.find_first_not_of(" \t"), b = cur.find_last_not_of(" \t");
    if (a != std::string::npos) {
      std::string k = cur.substr(a, b - a + 1);
      if (std::find(v.begin(), v.end(), k) == v.end()) v.push_back(k);
    }
    cur.clear();
  };
  for (char ch : s) { if (ch == '|') flush(); else cur += ch; }
  flush();
  return v;
}

// A key on a control's list: the first is the one the table shows and a rebind replaces.
void bind_in(InputMap &m, std::vector<std::vector<std::string>> &lists, int control, const char *key) {
  std::vector<std::string> &mine = lists[control];
  std::string old = mine.empty() ? "" : mine[0];
  if (old == key) return;
  for (auto *set : {&m.key, &m.key_neg})                     // the other controls that hold this key take the old one
    for (size_t i = 0; i < set->size(); i++) {
      if (set == &lists && (int)i == control) continue;
      std::vector<std::string> &l = (*set)[i];
      auto it = std::find(l.begin(), l.end(), key);
      if (it == l.end()) continue;
      if (old.empty() || std::find(l.begin(), l.end(), old) != l.end()) l.erase(it);
      else *it = old;
    }
  mine.erase(std::remove(mine.begin(), mine.end(), std::string(key)), mine.end());
  if (mine.empty()) mine.push_back(key);
  else mine[0] = key;
}

}  // namespace

void input_pad_learn(InputPad &p) {
  for (int s = 0; s < 2; s++) {
    float x = p.v[POS_LX + s * 2], y = p.v[POS_LY + s * 2], mag = std::sqrt(x * x + y * y);
    if (mag >= kSwingIn) {
      float &pk = p.peak[s][sector_of(x, y)];
      pk = std::max(pk, std::min(1.0f, mag));
    } else if (mag < kSwingOut) {
      for (int d = 0; d < 8; d++) {
        if (p.peak[s][d] <= 0.0f) continue;
        p.reach[s][d] = std::max(p.reach[s][d], std::max(kReachFloor, p.peak[s][d]));
        p.peak[s][d] = 0.0f;
      }
    }
  }
}

void input_map_init(InputMap &m, int console) {
  m.console = console;
  m.key.assign(console_def(console).count, {});
  m.key_neg = m.default_key = m.default_key_neg = m.key;
  m.keys_down.clear();
}

void input_map_set_default(InputMap &m, int control, const char *keys, const char *keys_neg) {
  if (control < 0 || control >= (int)m.key.size()) return;
  m.default_key[control] = m.key[control] = split_keys(keys);
  m.default_key_neg[control] = m.key_neg[control] = split_keys(keys_neg);
}

void input_map_bind(InputMap &m, int control, const char *key) {
  if (control < 0 || control >= (int)m.key.size() || !key || !*key) return;
  bind_in(m, m.key, control, key);
}

void input_map_bind_axis(InputMap &m, int control, bool positive, const char *key) {
  if (control < 0 || control >= (int)m.key.size() || !key || !*key) return;
  bind_in(m, positive ? m.key : m.key_neg, control, key);
}

void input_map_reset_keys(InputMap &m) {
  m.key = m.default_key;
  m.key_neg = m.default_key_neg;
}

void input_map_set_keys(InputMap &m, int control, const std::string *keys, const std::string *keys_neg) {
  if (control < 0 || control >= (int)m.key.size()) return;
  if (keys) m.key[control] = split_keys(keys->c_str());
  if (keys_neg) m.key_neg[control] = split_keys(keys_neg->c_str());
}

std::string input_map_keys_text(const std::vector<std::string> &keys) {
  std::string s;
  for (const std::string &k : keys) s += (s.empty() ? "" : "|") + k;
  return s;
}

std::string input_map_first_key(const InputMap &m, int control, bool negative) {
  if (control < 0 || control >= (int)m.key.size()) return "";
  const std::vector<std::string> &l = negative ? m.key_neg[control] : m.key[control];
  return l.empty() ? "" : l[0];
}

void input_map_key_event(InputMap &m, const char *key, bool down) {
  auto it = std::find(m.keys_down.begin(), m.keys_down.end(), key);
  if (down && it == m.keys_down.end()) m.keys_down.push_back(key);
  if (!down && it != m.keys_down.end()) m.keys_down.erase(it);
}

bool input_map_key_is_down(const InputMap &m, const char *key) {
  return std::find(m.keys_down.begin(), m.keys_down.end(), key) != m.keys_down.end();
}

bool input_map_key_is_bound(const InputMap &m, const char *key) {
  for (const auto *set : {&m.key, &m.key_neg})
    for (const auto &l : *set)
      if (std::find(l.begin(), l.end(), key) != l.end()) return true;
  return false;
}

void input_map_read(const InputMap &m, const InputPad &pad, ConsoleValue *out, bool use_keys) {
  const ConsoleDef &d = console_def(m.console);
  float sx[2], sy[2];
  stick(m, pad, 0, &sx[0], &sy[0]);
  stick(m, pad, 1, &sx[1], &sy[1]);
  // a console without sticks: the left stick may also press the D-pad, only when the port asked for it
  bool dpad[4] = {};                                           // up, down, left, right
  bool has_sticks = false;
  for (int i = 0; i < d.count; i++) has_sticks = has_sticks || d.controls[i].pos >= POS_LX;
  if (m.stick_as_dpad && !has_sticks) {
    dpad[0] = sy[0] < -kButtonDown; dpad[1] = sy[0] > kButtonDown;
    dpad[2] = sx[0] < -kButtonDown; dpad[3] = sx[0] > kButtonDown;
  }
  for (int i = 0; i < d.count; i++) {
    int pos = d.controls[i].pos;
    ConsoleValue r;
    if (pos >= POS_LX) {                                       // a stick axis, in the console's direction
      bool is_y = pos == POS_LY || pos == POS_RY;
      float c = pos == POS_LX ? sx[0] : pos == POS_RX ? sx[1] : pos == POS_LY ? sy[0] : sy[1];   // SDL's direction
      int pos_keys = use_keys ? count_down(m, m.key[i]) : 0, neg_keys = use_keys ? count_down(m, m.key_neg[i]) : 0;
      if (pos_keys || neg_keys) {                              // a key is full travel, whatever the zone says
        float push = pos_keys > neg_keys ? 1.0f : pos_keys < neg_keys ? -1.0f : 0.0f;   // the more keys win; equal: none
        c = is_y && d.y_up ? -push : push;
      }
      long raw = std::lround((double)c * 32767.0);             // the pad's own value: -32768..32767
      c = std::min(1.0f, std::max(-1.0f, c));
      float cc = is_y && d.y_up ? -c : c;                      // the console's direction
      r.value = (uint8_t)std::lround(std::min(255.0f, std::max(0.0f, 127.5f + cc * 127.5f)));
      if (d.exact) r.axis = (int16_t)(is_y && d.y_up ? -1 - raw : raw);
      else r.axis = (int16_t)std::lround(cc * 32767.0f);
      r.down = c != 0.0f;
    } else {
      bool key = use_keys && any_down(m, m.key[i]);
      if (pos >= POS_LT && d.digital_triggers) {               // a trigger that is a button: 0 or 255
        r.down = key || pad.v[pos] > kTriggerDown;
        r.value = r.down ? 255 : 0;
      } else if (pos >= POS_LT) {                              // a trigger: its level, or full when its key is down
        float t = std::min(1.0f, std::max(0.0f, pad.v[pos]));
        if (m.trigger_zone > 0) t = std::max(0.0f, (t - m.trigger_zone) / (1 - m.trigger_zone));
        r.value = key ? 255 : d.exact ? (uint8_t)(std::lround((double)t * 32767.0) >> 7) : byte_of(t);
        r.down = key || t > kTriggerDown;
      } else {                                                 // a digital button; a pressure control reads full
        r.down = key || pad.v[pos] >= kButtonDown;
        if (pos >= POS_DPAD_UP && pos <= POS_DPAD_RIGHT && dpad[pos - POS_DPAD_UP]) r.down = true;
        r.value = r.down ? 255 : 0;
      }
    }
    out[i] = r;
  }
}

void latch_set(PressLatch &l, int control) {
  if (control >= 0 && control < 32) l.pending |= 1u << control;
}

void latch_clear(PressLatch &l) { l = PressLatch(); }

void latch_apply(PressLatch &l, int console, ConsoleValue *out, int min_reads) {
  const ConsoleDef &d = console_def(console);
  min_reads = std::min(5, std::max(1, min_reads));
  uint32_t fresh = l.pending, bits = fresh;
  l.pending = 0;
  for (int k = 0; k < min_reads - 1; k++) bits |= l.hold[k];
  for (int k = min_reads - 2; k > 0; k--) l.hold[k] = l.hold[k - 1];
  if (min_reads > 1) l.hold[0] = fresh;
  for (int i = 0; bits && i < d.count; i++) {
    if (!(bits & (1u << i)) || control_is_axis(console, i)) continue;
    if (control_is_trigger(console, i)) {
      if (out[i].value < 128) { out[i].value = 255; out[i].down = 1; }
    } else {
      out[i].down = 1;
      out[i].value = 255;
    }
  }
}

}  // namespace ov
