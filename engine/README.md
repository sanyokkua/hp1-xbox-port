# engine/

The shared runtime of the kit's Xbox ports for macOS. It names no game: what belongs to a game is in
`../games/<id>/`. Where the code came from and who is credited: [`../NOTICE`](../NOTICE) and
[`../THIRD_PARTY_NOTICES.md`](../THIRD_PARTY_NOTICES.md).

| Path | What |
|---|---|
| `src/apple/` | the macOS host: window, menu, event loop, quit, present pacing, player folder |
| `src/common/` | boot, step lock (`steplock.c`), pad, diagnostics, the calls a game provides (`game_api.h`) |
| `src/xdk/` | hand-written bodies for XDK library functions; a game gives the addresses |
| `xboxrecomp/` | the lifter (`tools/`) and the runtime (`src/`): kernel, NV2A push buffer, Metal renderer, APU, USB pad |
| `tools/regen.sh` | XBE to lifted C (never committed) |
| `tests/` | unit tests without game data (`ctest`) |

Build: `../tools/build_release.sh <game id>`.
