# Changelog

## 0.2.2 (2026-12-27)

This update adds settings for the picture and the sound. It also fixes a stop on a black screen during movies. The game plays as in 0.2.1.

### Game

- Fixed: the game could stop on a black screen in a movie.

### Settings

- New: **Sharpening**, **Saturation**, **Warmth** and **Mute**. The picture and the sound stay as they were until you change them.
- New: **HDR**, for screens that can show it. It is experimental and off.
- Improved: long button names and descriptions in the table of keys fit their column.
- Changed: two settings have new names. **Picture** is now **Aspect Ratio**, **Effects** is **Bloom**. What you chose stays.

### Installer

- Fixed: if the new app cannot be copied completely, for example because the disk is full, the old app comes back.

### Technical

- Changed: parts of the engine are written again, and the port uses the newest shared code of the porting kit.
- Changed: the project is now under the MIT license, except xemu's sound chip files (LGPL-2.1-or-later).

## 0.2.1 (2026-12-24)

### Fixes

- Movies no longer slow down and lose their sound after the Mac was busy.
- Enter is only the A button now; it also pressed Start and could open the pause menu. Start is P. Keys you changed stay.
- Changing Picture no longer shows a stretched frame.
- The delay between a press and the picture no longer grows during long play.
- The game keeps its speed when its window is covered.
- A sound can no longer be left out because another one is waiting.
- A settings change that could not be saved is tried again when you quit.
- Exit Game waits for a save that a slow disk holds up.

### Improvements

- Less work for the graphics chip where smoke, fire or menus cover the screen, most of all at a high Resolution Scale.
- Installer: Remove does nothing while the game runs.
- Installer: Rebuild and Remove in a copied install no longer touch the files of the original.
- macOS lists the game under adventure games.

### Technical changes

- The engine, settings menu, installer and tools now come from one shared code base (porting-kit), the same in all Xbox ports.
- The game's code is translated by the newer translator, which follows the Xbox processor more exactly.
- The game's memory is laid out the same way at every start.

Already installed? Open the new installer and choose **Rebuild**: it does not ask for the disc again. Your saves and settings stay.

## 0.2.0 (2026-12-21)

- New installer: it shows each step with its time and can be stopped. Later it offers Rebuild, Remove and Show info.
- New settings menu. The settings you had changed in 0.1.x are carried over once; settings that no longer exist are left out.
- New **Picture** setting: 4:3, 16:9 or Screen (the default). The wide views show more of the world at the sides. Menus, hint boxes and movies stay 4:3 in the middle. It changes at once and replaces the old Fit and Fill.
- Resolution Scale starts at the best step for your display, but not above 3x, until you choose a step. Each choice shows its size.
- The lake now looks as on the Xbox: smooth and dark, with soft reflections, instead of grey noise.
- Fixed: the game could hang after a few minutes of controller vibration.
- Fixed: long stutters while the controller vibrates.
- Fixed: a black screen after the Defence Against the Dark Arts class with Skip Cutscenes on.
- Loading is quicker, and the half-second pause at the start is gone.
- The mouse pointer is hidden over the game and shows only while the settings menu is open.
- The installer waits for a running game to end, or refuses, before it changes anything.
- Many small fixes in the engine; the game plays as before.
- Installed 0.1.x? Open the new installer and choose **Rebuild**: it does not ask for the disc again. Your saves move to the new `saves` folder.

## 0.1.6 (2026-11-29)

- Fixed a crash right after the cutscene in Ollivanders (wand shop) in Diagon Alley.
- Installed an earlier version? Open the new installer and choose **Rebuild**: it does not ask for the disc again, and your
  saves and settings stay.

## 0.1.5 (2026-11-28)

- Fixed the picture being stretched wider than the game draws it: with Picture set to Fit you now see the game's 4:3
  picture with bars at the sides.
- Removed the Frame Rate setting from the settings menu: the game already runs at 60 fps, so it changed nothing.
- Installed an earlier version? Open the new installer and choose **Rebuild**: it does not ask for the disc again, and your
  saves and settings stay.

## 0.1.4 (2026-11-26)

- Movies: every new movie frame is now shown. Before, the picture jumped back for a moment a few times a minute.
- Full screen: the first frames fill the whole screen instead of only its top-left part.
- Installed an earlier version? Open the new installer and choose **Rebuild**: it does not ask for the disc again, and your saves and settings stay.

## 0.1.3 (2026-11-25)

- Less stutter when a new effect is seen for the first time.
- Decals, wall paint and surfaces close to the camera are drawn at the right depth, and cut-out edges shimmer less.
- Reflections and some lights are drawn as on the Xbox.
- Installed an earlier version? Open the new installer and choose **Rebuild**: it does not ask for the disc again, and your saves and settings stay.

## 0.1.2 (2026-11-24)

- Controller: LB is White and RB is Black; they were swapped. Very short presses are no longer missed.
- Fixed: the app closed when a controller disconnected.
- Fixed: rare hangs and crashes, and some wrong colors at the edges of textures.

## 0.1.1 (2026-11-23)

- Fixed: some calculations of the game lost their precision.

## 0.1.0 (2026-11-22)

First release, for the Xbox USA disc of *Harry Potter and the Sorcerer's Stone*. Played from the logos through Diagon Alley and the arrival at Hogwarts to the first missions.

- Saving and loading, a controller with vibration, and the keyboard.
- A settings menu over the game: picture, sound, controls, and tweaks to skip logo movies, cutscenes and save messages.
- An installer that builds the game from your own disc image.
