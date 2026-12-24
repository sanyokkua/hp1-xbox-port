#!/usr/bin/python3 -IB
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Moves the settings of HP1 0.1.x (player/settings.ini, lower-case keys) to the settings menu of 0.2.0, once.

    /usr/bin/python3 -IB games/hp1/installer/migrate_settings.py <player folder>/player
    /usr/bin/python3 -IB games/hp1/installer/migrate_settings.py --snapshot <player folder>/player

games/hp1/installer/migrate.sh runs it at the end of every install and rebuild; it prints LOG lines (the installer's protocol)
and exits 1 when a file could not be read or written.
It does nothing when there is no settings.ini or when the file already has 0.2 keys (it ran before). Otherwise it
copies the old file to settings-0.1.ini (an existing one is never replaced) and writes settings.ini with the 0.2 keys.
--snapshot (games/hp1/installer/before_swap.sh, before the app swap) copies settings.ini to settings.ini.v01 unless a
copy is there; the move reads that copy when there is one (the new app may have written settings.ini on quit since a
failed move) and deletes it once the move has succeeded. Keys it does not know, and values it cannot read, are left out: the game then uses its default.

0.1.x keys (as the 0.1.5 game logged them): fullscreen, scale (percent), picture (fit/fill), fxaa, aniso, effects,
gamma, volume, vibration (percent), keyboard, skip_logos, skip_cutscenes, fast_saves, fps_counter.
Python 3.9 standard library only.
"""
import os
import sys

TITLE = "Harry Potter Sorcerer's Stone"
OLD_FILE = "settings.ini"
SNAPSHOT = "settings.ini.v01"
BACKUP = "settings-0.1.ini"
NEW_PREFIXES = ("HP1_", "RECOMP_", "key.")


def read_ini(text):
    """key=value lines; ';' and '#' start a comment line (the overlay's own reader)."""
    kv = {}
    for line in text.splitlines():
        line = line.strip()
        if not line or line[0] in ";#" or "=" not in line:
            continue
        key, value = line.split("=", 1)
        kv[key.strip()] = value.strip()
    return kv


def number(value):
    try:
        return float(value)
    except ValueError:
        return None


def switch(value):
    """0/1 (also off/on); None for anything else."""
    v = value.lower()
    return {"0": "0", "1": "1", "off": "0", "on": "1"}.get(v)


def scale(value):
    """Percent of the 480-line base (0.1.x: 100, 150, 200, 300, 400) to the nearest 0.2 step (100..800, by 100):
    the 0.2 base, 1280x480, has the same 480 lines. Halves go up (150 -> 2x)."""
    n = number(value)
    if n is None or n <= 0:
        return None
    step = int(n / 100 + 0.5)
    return str(100 * min(8, max(1, step)))


def picture(value):
    """Fit was the 4:3 picture with bars, Fill stretched it over the window: the nearest 0.2 shapes are 4:3 and Screen
    (the display's shape up to 16:9, drawn wider instead of stretched)."""
    return {"fit": "4:3", "fill": "screen"}.get(value.lower())


def aniso(value):
    n = number(value)
    if n is None:
        return None
    if n <= 1:
        return "1"                       # Off
    return str(min((2, 4, 8, 16), key=lambda s: abs(s - n)))


def effects(value):
    """Bloom stays; 0.2 has no ambient occlusion, so a Bloom + AO choice keeps its Bloom."""
    v = value.lower()
    if v in ("off", "0", "none"):
        return "off"
    if v.startswith("bloom") or v == "ssao":     # 0.1.x wrote "ssao" for Bloom + Ambient Occlusion
        return "bloom"
    return None


def gamma(value):
    v = value.lower()
    return v if v in ("original", "modern", "warm") else None


def volume(value):
    n = number(value)
    if n is None:
        return None
    return str(int(min(100, max(0, n)) / 10 + 0.5) * 10)


def vibration(value):
    """0.1.x had 0-100 %; 0.2 has Off and On (the game's own strength)."""
    n = number(value)
    if n is None:
        return None
    return "1" if n > 0 else "0"


def keyboard(value):
    return value if value in ("0", "1", "2") else None


# old key -> (new key, value mapping)
MAP = {
    "fullscreen": ("RECOMP_FULLSCREEN", switch),
    "scale": ("HP1_SCALE", scale),
    "picture": ("RECOMP_SCREEN", picture),
    "fxaa": ("HP1_FXAA", switch),
    "aniso": ("HP1_ANISO", aniso),
    "effects": ("RECOMP_EFFECTS", effects),
    "gamma": ("RECOMP_GAMMA", gamma),
    "volume": ("RECOMP_VOLUME", volume),
    "vibration": ("RECOMP_VIBRATION", vibration),
    "keyboard": ("RECOMP_KEYBOARD", keyboard),
    "skip_logos": ("HP1_SKIP_LOGOS", switch),
    "skip_cutscenes": ("HP1_SKIP_CUTSCENES", switch),
    "fast_saves": ("HP1_SKIP_SAVE_MESSAGES", switch),
    "fps_counter": ("RECOMP_FPS_COUNTER", switch),
}


# 0.1.x defaults (a real 0.1.5 run's "[overlay] settings:" line). A value still at its 0.1 default is not carried
# over, so the player gets the 0.2 default (Picture Screen, Effects Off, the display's best scale step): only what the
# player chose moves.
OLD_DEFAULTS = {"fullscreen": "1", "scale": "300", "picture": "fit", "fxaa": "1", "aniso": "16", "effects": "bloom",
                "gamma": "original", "volume": "100", "vibration": "100", "keyboard": "1", "skip_logos": "0",
                "skip_cutscenes": "0", "fast_saves": "0", "fps_counter": "0"}


def norm(value):
    """One spelling per value: lower case, on/off as 1/0, numbers as floats ("100.0" == "100")."""
    v = value.strip().lower()
    v = {"on": "1", "off": "0"}.get(v, v)
    n = number(v)
    return v if n is None else n


def convert(old):
    """(new key/value pairs in MAP order, the old keys left out). Values at their 0.1 default are dropped silently."""
    new, left = [], []
    for key, value in old.items():
        if key not in MAP:
            left.append(key)
    for key, (new_key, fn) in MAP.items():
        if key in old and norm(old[key]) == norm(OLD_DEFAULTS[key]):
            continue
        if key in old:
            v = fn(old[key])
            if v is None:
                left.append(key)
            else:
                new.append((new_key, v))
    return new, sorted(left)


def _write_new(path, text):
    """`text` at `path`, whole or not at all, never over a file already there (OSError then)."""
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        f.write(text)
    try:
        os.link(tmp, path)
    finally:
        os.unlink(tmp)


def snapshot(player):
    """settings.ini to settings.ini.v01, unless a copy is there (an earlier run's, taken before the app was swapped)."""
    path, copy = os.path.join(player, OLD_FILE), os.path.join(player, SNAPSHOT)
    if not os.path.isfile(path) or os.path.lexists(copy):
        return
    with open(path, encoding="utf-8", errors="replace") as f:
        _write_new(copy, f.read())


def migrate(player):
    """Returns the LOG lines. Raises OSError when a file cannot be read or written. The copy taken before the swap
    goes only once the settings are in their 0.2 form."""
    lines = _migrate(player)
    copy = os.path.join(player, SNAPSHOT)
    if os.path.lexists(copy):
        os.remove(copy)
    return lines


def _migrate(player):
    path, backup = os.path.join(player, OLD_FILE), os.path.join(player, BACKUP)
    source = os.path.join(player, SNAPSHOT)
    if not os.path.isfile(source):
        source = path
    if not os.path.isfile(source):
        return []
    with open(source, encoding="utf-8", errors="replace") as f:
        text = f.read()
    old = read_ini(text)
    if any(k.startswith(NEW_PREFIXES) for k in old) or not any(k in MAP for k in old):
        return []
    new, left = convert(old)
    if not new and not left:
        return []                                     # every value at its 0.1 default: the 0.2 defaults apply
    # The backup first, whole or not at all; one already there (a run stopped before the new file) is never replaced,
    # and the file is still in 0.1 form, so this run tries again.
    if not os.path.lexists(backup):
        _write_new(backup, text)                      # fails if a backup appeared meanwhile: never over one
    tmp = path + ".migrate.tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        f.write("; %s\n" % TITLE)
        for k, v in new:
            f.write("%s=%s\n" % (k, v))
    os.replace(tmp, path)
    lines = ["LOG Settings of the earlier version moved to the new settings menu: %d kept%s. The old file is %s." %
             (len(new), ", left out: " + ", ".join(left) if left else "", backup)]
    return lines


def main(argv):
    if len(argv) == 3 and argv[1] == "--snapshot":
        try:
            snapshot(argv[2])
        except OSError as e:
            print("LOG The earlier settings could not be copied before the update (%s)." % e.strerror)
            return 1
        return 0
    if len(argv) != 2:
        sys.exit(__doc__)
    try:
        for line in migrate(argv[1]):
            print(line)
    except OSError as e:
        print("LOG The settings of the earlier version could not be moved (%s); the game starts with its defaults." %
              e.strerror)
        return 1                                      # the install keeps its pending mark and tries again
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
