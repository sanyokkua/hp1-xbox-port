# Architecture

How the port works. Building it: [Development](development.md). Facts about one game: [game notes](games/hp1.md).

## In short

The game's program, `default.xbe`, is x86 code written for the Xbox. The installer translates it once into C and compiles it
for your Mac. The download holds none of the game. A runtime answers what the program asks of the console: files, threads,
timers, graphics, sound and controllers. The memory layout is the Xbox's own, so the game's pointers work unchanged.
Hand-written code in `games/hp1/` replaces or wraps some of the game's functions: for the clock, the wide picture, the pause, and the
logo and cutscene skips.

## From your disc to the app

Once, when the player installs:

```mermaid
flowchart LR
    ISO["disc image<br/>(Xbox, USA)"] -->|"check, copy"| GAME["the disc's files"]
    GAME -->|"default.xbe"| RC["translator<br/>(Python, Capstone)"]
    RC --> SRC["the program as C"]
    SRC --> CLANG["clang<br/>(Command Line Tools)"]
    KIT["from the installer: runtime,<br/>game hooks, settings menu, SDL"] --> CLANG
    CLANG --> APP["the app"]
    GAME -->|"title picture"| APP
```

## While you play

```mermaid
flowchart TB
    INPUT["main thread: window,<br/>keyboard, controllers (SDL)"] --> MENU["settings menu"]
    INPUT --> PAD["controller (USB pad)"]
    PAD --> CODE["game thread: the game's program<br/>and hand-written parts"]
    CODE --> SYS["system: files, threads, time, saves"]
    CODE --> GFX["graphics command lists"]
    CODE --> SND["audio chip, then SDL"]
    GFX --> MTL["Metal renderer and picture effects"]
    MTL --> SCREEN["screen"]
    MENU -->|"drawn over the frame"| MTL
```

The main thread owns the window, the keyboard and the controllers. The game runs on a thread of its own and starts its own
further threads, as on the Xbox.

## Parts

| Part | Where | What it does |
|---|---|---|
| Translator | `engine/xboxrecomp/tools/` | finds the program's functions and writes each as C |
| System | `engine/xboxrecomp/src/kernel/`, `engine/src/apple/` | the Xbox kernel on macOS; the window and the player folder |
| Graphics | `engine/xboxrecomp/src/nv2a_metal/` | draws the Xbox graphics chip's command lists with Metal |
| Sound | `engine/xboxrecomp/src/apu/` | the Xbox audio chip (code from xemu), played through SDL |
| Controllers | `engine/xboxrecomp/src/usb/`, `engine/src/common/xbox_pad.cpp` | the Xbox USB controller, fed by SDL |
| Clock | `engine/src/common/steplock.c`, `games/hp1/clock.c` | gives the game the Xbox's own time per frame |
| Game code | `games/hp1/` | hooks, picture shape, pause, tweaks, settings table |
| Settings menu | `overlay/`, `games/hp1/options.cpp` | the menu over the game |
| Installer | `installer/`, `mac/` | the installer app and the steps it runs |

The files listed in `kit.lock` are the porting kit's and are the same in every port.

## Different from the console

- **Speed:** the same. The game shows 59.94 pictures a second and runs 25 steps of its world a second. If the Mac is
  too slow, the game slows down.
- **Picture:** higher resolution, a wider view and optional effects. The game's own tests, such as the spell target, still use the
  4:3 view.
- **Added:** the settings menu, three skips, keyboard play.
- **Mirrors:** the Mirror of Erised and the Fat Lady's effect are not widened.
- **Not exact:** room echo in the sound is not computed.
