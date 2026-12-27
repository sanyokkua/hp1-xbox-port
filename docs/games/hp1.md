# Game notes: Harry Potter and the Sorcerer's Stone (Xbox)

Facts about this game for developers and AI agents. How each was found: [the log](../PORTING-hp1.md).

## The game

| | |
|---|---|
| Developer, publisher | Warthog, Electronic Arts ([reference](https://en.wikipedia.org/wiki/Harry_Potter_and_the_Philosopher%27s_Stone_(2003_video_game))) |
| Year | 2003 (same reference) |
| Engine | Warthog's own (porting kit: `docs/engines/warthog-hp1.md`) |
| Original picture and speed | 1280×480 drawn, shown as 4:3; 59.94 pictures and 25 world steps a second |
| Files on the disc | `default.xbe` (the program), `.hog` archives in `cut` and `resource`, movies in `movies`, `disk.txt`; 1.8 GB |

## Supported discs

| Version | Works | Program | SHA-1 or SHA-256 of the program |
|---|---|---|---|
| Xbox, USA, title id `0x45410037` | yes | `default.xbe`, 3,264,512 bytes | SHA-1 `f6cb092f31d93a36ec4bb984b88edc8a18432a66` |
| Xbox, Europe | no | another program | |

How the installer recognises the disc: the title id and the size and digest of 13 sections of the program
([`games/hp1/game.json`](../../games/hp1/game.json), `mac/xbe_check.py`). The digest of the whole file can differ, because tools that
make disc images change a few bytes of `.text`.

## What is special in this game

- **Clock.** The world runs in fixed steps of 0.04 s. Each frame reads a stopwatch once and runs the steps that are due. The port
  moves that stopwatch by one Xbox picture time per frame, so no setting changes the steps. A Mac that is too slow
  makes the game slow.
- **60 pictures a second** are the game's own speed. There is no frame rate setting.
- **Picture shape.** The game draws 4:3 only. The port widens the camera while the scene is drawn and gives the game's own logic
  the 4:3 values. No Square Pixels setting: the game draws 1280 columns already.
- **Cutscenes** come in two kinds: separate cuts (`cut/hpmNN.hog`) with a skip of their own, and scenes inside a level, which have
  none. Skip Cutscenes answers the first kind's question and runs the second kind 8 times faster.
- **Saves:** `saves/xboxrecomp/UDATA/45410037`. In an update from 0.1.x, Rebuild moves the saves from `game/`, never over a save that
  is already there.

## Traps

| What happens | Why | What to do |
|---|---|---|
| A function stops half way, or a jump table is too short | A seed (extra function start) lies inside a function | Check that every seed is a real function start; run `.venv/bin/python tools/switchaudit.py hp1` |
| A later scene breaks after a time change | The change was made for the whole frame | Change only the code that a test reaches |
| A room looks different between two runs | Loading time decides in which step objects appear | Use `HP1_SEED`: loading screens then take no game time |
| Shell scripts fail on the game's folder | The name has an apostrophe | Quote the path with double quotes |

## Addresses and hooks

Valid only for the program above. How we know: read in the code, seen in a run, or concluded. The full list is in the comments of
`games/hp1/*.c`.

| What | Address | How we know |
|---|---|---|
| World step length, 0.04 s | `0x21B7DC` | read in the code |
| World step counter; game mode (2 play, 3 pause, 9 cut) | `0x3565B0`; `0x3566E0` | seen in a run |
| Level number | `0x356CE4` | seen in a run |
| Frame in play; in cuts | `0x141770`; `0x140F50` | read in the code |
| Game tick | `0x140CE0` | read in the code |
| Stopwatch read | `0x162BE0` | read in the code |
| Level loader | `0x145B30` | seen in a run |
| Movie player | `0x164460` | seen in a run |
| Question "skip this cut?" | `0xD1550` | seen in a run |
| Script runner; its command table | `0x14D790`; `0x356FB0` | read in the code |
| Scene render; its sorted list | `0x178440`; `0x177C60` | read in the code |
| Spell target test, uses the 4:3 view | `0x153080` | read in the code |
| Rumble | `0x167A00` | read in the code |
| Screen fade: state (-1 out, 1 in); start and end; its clock | `0x342D58`; `0x342D50`, `0x342D60`; `0x36EABC` | read in the code |
| Screen fade: value; draw the quad; start a fade | `0xDC710`; `0xDC960`; `0xDC870` | read in the code |
| Stream sound: submit a packet; service | `0x1AAA6F`; `0x1AAFE2` | read in the code |
| Views that stay 4:3: Mirror of Erised; Fat Lady; one more | `0xF012D`, `0xF0B45`; `0xE6C2E`; `0xDE9BB` | read in the code |

Addresses published for the European program: after `.text` the USA address is 0x20 higher; inside `.text` it moves by -0x5E0 to
+0x8E0, so find it by its bytes.

## Fixes

| Problem | Cause | Fix | Log |
|---|---|---|---|
| Crash after the wand shop | seeds cut a switch in two | the seeds were removed | [3h](../PORTING-hp1.md#3h-crash-after-the-ollivanders-cutscene) |
| Hangs and memory damage after many rumbles | a table of kernel objects was too small | one slot for every handle | [3k](../PORTING-hp1.md#3k-wild-calls-and-stack-damage-after-many-rumbles) |
| Black world after the Dark Arts class with Skip Cutscenes | the fast run went on inside a cut | it stops when play ends | [3l](../PORTING-hp1.md#3l-black-world-after-the-dark-arts-class-with-skip-cutscenes) |
| Grey, noisy lake | a texture coordinate was not divided | the renderer divides as the Xbox does | [3q](../PORTING-hp1.md#3q-the-lake-project3d-without-the-divide-by-q) |
| Long stutters while the controller shakes | each rumble answer came a frame late | the answer comes at once | [3s](../PORTING-hp1.md#3s-stutters-rumble-waits-the-event-hand-off-lock-overhead) |
| Half a second pause at the start | slow access to processor registers | one lookup per function | [3t](../PORTING-hp1.md#3t-guest-registers-in-one-thread-local-block) |
| Smoke, fire and menus cost much graphics power | one shader did all work for every draw | the shader is chosen per draw | [3z](../PORTING-hp1.md#3z-pixel-shaders-chosen-per-draw) |
| Movies slow and silent after a slowdown | two clocks drifted apart | in normal play both follow real time | [3ab](../PORTING-hp1.md#3ab-a-movie-after-a-slowdown) |
| A movie stops on a black screen | the sound chip reported a packet as played that never was | a waiting voice reports nothing | [3ad](../PORTING-hp1.md#3ad-a-movie-could-stop-on-a-black-screen) |
