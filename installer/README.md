# The installer app

The kit's own macOS installer (SwiftUI, MIT). It is the same in every port. A port gives it a config
(`installer.json`) and two programs: a **probe** (reads the disc image or folder) and an **install script** (does the
work). The app shows the screens, keeps the manifest, and rolls back exactly what a run wrote. The spec is
section 2 of the porting kit's `docs/release-and-installer.md`.

## Files

| File | What it is |
|---|---|
| `Package.swift` | Swift package: library `InstallerCore`, app `InstallerApp`, tests `InstallerCoreTests`. No third-party packages. |
| `Sources/InstallerCore/` | Everything except the windows: config, probe result, line protocol, manifest and `paths.ini`, rollback, changelog diff, the screen state machine (`InstallerModel`), `ProcessRunner`, `InstallerSession` (probe, install, remove), `HeadlessRunner`. |
| `Sources/InstallerApp/` | The SwiftUI app: one window, one view per screen. `main.swift` runs the headless runner when `<PREFIX>_NO_UI=1`. |
| `tests/` | Swift Testing tests. `tests/fixtures/` holds a fake probe and fake install scripts (one follows the app swap rule) that only create small files (no game data). |
| `installer.json` | This port's config (schema 2): its game or games, their folders and, if there was an earlier layout, `legacy_install`. The one file here that differs between the Xbox ports. |
| `probe.py` | The probe (Python 3.9 standard library, read-only). Xbox ports: shared. Other ports own it: `new_port.sh` puts a starter here. |
| `install_steps.example.sh` | Example install script with the line protocol and a real Command Line Tools check. |
| `build_installer.sh` | Builds and signs `<installer_name or title> - Installer <version>.app`, with `icon.svg` as its icon. |
| `dmg/` | The papers beside the app (`papers.py`, `read-me.md`, `html_to_pdf.swift`) and the DMG itself (`pack_dmg.sh`). |
| `test.sh` | Runs `swift test` with the flag the Command Line Tools need. |

## One installer, several games (schema 2)

`installer.json` schema 2 keeps the installer-wide fields at the top (`title`, `prefix`, `platform`, `version`,
`bundle_id`, `accepts`, `probe`, `install`, `steps`) and lists the games in `games[]`: `id`, `title`, `prefix`,
`bundle_id`, optional `targets` (default: `/Applications/{title}.app` and `~/Library/Application Support/{title}/game`,
`saves`, `logs`, where `{title}` is the game's title), `space_needed_mb`, optional `legacy_install`. A schema 1 file
(one game, targets at the top) is read as a list of one game, so single-game ports need no change.

- The probe is the installer's. It prints `game_id` (a `games[].id`); the app takes that game's targets, player folder,
  `install.json`, `paths.ini` and legacy marker. Remove and Rebuild act on one game and never touch another's folders.
  A probe answer `not_ready` (a known game whose port is not finished) is refused with its message.
- The install script gets `PORT_GAME=<id>` (not set for a schema 1 config).
- With several games installed, the app starts on a list with Rebuild, Remove and Info per game, and Install another
  game. Headless: `<PREFIX>_GAME=<id>`. An install takes the game from the probe (a `<PREFIX>_GAME` naming another game
  is exit 2); Rebuild and Remove need it unless exactly one game is installed.

## What a port fills in

1. Copy `installer.json` and set `title`, `prefix`, `platform`, `version`, `bundle_id`, `accepts`, the `steps`
   (id, title, weight; the weights set the overall progress bar) and `space_needed_mb`. `{title}` and a leading `~`
   are expanded in the target paths. A target the game cannot move gets `"changeable": false` and a `"why"` line.
   `probe` and `install` are paths inside the app's `Resources/`, normally `kit/bin/probe` and
   `kit/bin/install_steps.sh`.
   `source` (this repo's URL, an addition read by the port's `tools/make_dmg.sh` for the kit's SOURCE.txt) is ignored
   by the app.
2. The probe (Xbox ports: nothing to do, it is shared). Other ports adapt their own `installer/probe.py`: fill every
   `TODO(port)`: expected files, the main executable and its SHA-1, other known editions, reading the disc image.
   `tools/make_dmg.sh` packages it as `kit/bin/probe`. It prints one JSON object (spec 2.3) and never writes.
3. Copy `install_steps.example.sh` to `kit/bin/install_steps.sh` and fill every `TODO(port)`: one function per step,
   calling the port's recompiler, build and assemble scripts. Print `CREATED <path>` for everything it creates, before
   using it. Only paths inside the four targets and `PORT_WORK` are accepted; anything else fails the install.
   Announce a path **before** writing into it (for the app folder: `CREATED "$PORT_APP"` first, then its files):
   anything written but not announced is not rolled back, and a `CREATED` for a path outside the allowed folders
   fails the install at once.
   `ERROR <message>` must be plain words the player can act on.
   **App swap rule:** a rebuild must never leave the player without an app. Build the new app in `$PORT_WORK` (announce
   it with `CREATED`), and as the very last action of the script move the old app aside inside `$PORT_WORK`, rename the
   new one into `$PORT_APP`, then delete the old one. Never delete or write into `$PORT_APP` before that. The example
   script's `swap_app` does it. A failed rebuild rolls back only what it added to the manifest plus what it announced
   inside `PORT_WORK`, so an earlier app (already in the manifest) is never deleted by rollback.
4. **Old installer marker (ports that had the bash installer).** JSON has no comments, so this is a README note:
   `installer.json` may have `"legacy_install": { "marker": "~/Library/Application Support/{title}/game/<main exe>", "sha1": "<hex>", "keep": ["UDATA", "TDATA"] }`.
   Name a file **this** game's disc really has (see spec 2.7); `sha1` is optional and, when given, must
   match. Without an `install.json`, an existing marker file makes the app show "Already installed" (version "earlier
   installer", Rebuild recommended). The first successful Rebuild writes a normal `install.json`; a failed one leaves
   none. Remove deletes only the default app and game data folder (saves only if the player ticks the box; logs and
   everything else stay), and the Remove sheet says so.
   `keep` is optional: paths relative to the data folder where the game keeps its own saves (older Xbox ports:
   `UDATA`, `TDATA`). Remove (legacy or not) and rollback never delete them unless the player ticks "delete saves";
   the data folder stays if one is inside it. Paths that are empty, absolute or have `..` are ignored. The example `installer.json` does not set it.
   The files themselves move in the game's own `games/<id>/installer/migrate.sh` (shipped as `kit/games/<id>/installer/`):
   this repo's `install_steps.sh` runs it after the app swap with the replaced app's version, behind a pending mark
   (`<player folder>/migrate.pending`) written before the swap and removed only after the script exits 0, so a failed
   or cut-short migration is retried by the next install. The mark is read back before the swap; one that cannot be
   written, read or verified stops the install there. An optional `games/<id>/installer/before_swap.sh` runs after the
   mark and before the swap (HP1 copies its legacy `settings.ini` to `settings.ini.v01` there, so a retry is not fooled
   by settings the new app wrote on quit); its failure stops the install before the swap. The shared script holds no
   game's layout. Remove with "delete saves" ticked also deletes the mark.
- Remove (any install) deletes what the record lists, and the player folder's `cache/`. With "delete saves" ticked it
  also deletes the saves folder and `player/` (settings). Both are written by the game after the install, so they are
  never in the record; their names are fixed. Logs and any other file in the player folder stay.
- Remove refuses, with nothing changed, while a program from inside the installed app runs (headless: `failed:` and exit
  code 3). The game writes its saves and settings on quit.
- **A copied install is not touched.** `install.json` holds absolute paths, so in a copy of a player folder (or of a
  whole HOME) they name the original's files. The record notes the player folder it was written in (`player_folder`,
  optional). The game "cannot be used" when that is another folder that still exists (also one with only saves left),
  or, for records without the field, when a target lies in another folder with the player folder's name or with an
  `install.json` of the same game. The window names that folder, headless prints `error:` and exits 3, and Rebuild,
  Remove and install change nothing. To set the copy up on its own the player deletes its `install.json` (and the
  `legacy_install` marker, if there is one) and installs again with places the original does not use. A renamed or
  moved home (the old folder is gone) works as before.
  Known limit: a record without the field whose original was renamed after the copy, with custom folders outside the
  player folder, cannot be told from the original's.
5. Put a `CHANGELOG.md` with `## <version> (<date>)` sections and `- ` items in the app, for the "what changed" list.
   `### ` headings (areas, or the games of a port with several) stand above their items, and the summary under the version
   is shown when headings follow it. Other text is left out, such as the "Fixes:" lines of older sections.

Notes on what the app does:

- **Change...** on the "Where it goes" screen lets the player pick a folder. The app keeps the default leaf name
  (`game`, `saves`, `logs`, the app's name) inside it, so a chosen folder like Documents is never itself a target.
- The folders the targets sit in (for example `~/Applications`) are created by the app before the script runs. They are
  not recorded and not removed, so the script must not announce them with `CREATED`.
- Two targets must not overlap (one inside another): the app refuses it in Change... and before an install.
- Rollback never removes an ancestor of the saves folder as a whole: it removes the other contents and keeps the saves.
- After the script exits, anything still running in its process group is stopped (SIGTERM, then SIGKILL after 5 s)
  before a rollback starts. A script must not leave background jobs behind.
- Headless `install` over an existing install exits 2; use `rebuild` or `remove`.
- The work folder `PORT_WORK` is `<data>/work`.
- The install log is `<logs>/install-<date>-<time>.log`. It is written during the run and stays after a failed or
  stopped run (so Show log works); after a successful run it is part of the manifest and Remove deletes it.
- A rebuild that fails or is stopped removes only what that run created and puts the earlier `install.json` back.

## Tests

```bash
./test.sh                 # all tests
./test.sh --filter Rollback
```

The Command Line Tools have Swift Testing but not XCTest, and plain `swift test` fails with "plugin for module
'TestingMacros' not found". `test.sh` passes the plugin folder the Tools ship:

```bash
swift test -Xswiftc -plugin-path -Xswiftc "$(xcode-select -p)/usr/lib/swift/host/plugins/testing"
```

With full Xcode, plain `swift test` works. The tests use temp folders only (never `~/Library` or `/Applications`) and
include an end-to-end run of the real process runner with the fake scripts: success, failure (exit 3), stop (exit 4),
rebuild and remove.

SwiftUI's `@State` macro needs a plugin that the Command Line Tools do not ship, so the app keeps its state in one
`ObservableObject` (`AppState`) instead.

## Build

```bash
./build_installer.sh <out dir> [--config installer.json] [--changelog CHANGELOG.md] [--kit <kit folder>]
```

Builds the release binary (arm64, minimum macOS 15), assembles `<installer_name or title> - Installer <version>.app` (Info.plist from the config,
`Resources/installer.json`, the changelog and the kit when given) and signs it ad hoc (`codesign -s - --force`, then
`codesign -v`). Titles with spaces or apostrophes work. The app is not notarised: on first open the player uses System
Settings > Privacy & Security > Open Anyway.

## Headless mode (tests)

Set `<PREFIX>_NO_UI=1` (the prefix is the config's `prefix`). The app runs the same model without a window, prints one
line per state change and exits.

| Variable | Meaning |
|---|---|
| `<PREFIX>_IMPORT_ISO` | The source (image or folder). Needed for `install`. |
| `<PREFIX>_INSTALL_DIR` | Folder for the app (default `/Applications`, or `~/Applications` if not writable). |
| `<PREFIX>_DATA_DIR` | The game data target. |
| `<PREFIX>_ACTION` | `install` (default), `rebuild` or `remove`. |
| `<PREFIX>_STOP_AFTER` | A step id: stop when it is done, to test rollback. |
| `<PREFIX>_GAME` | A `games[].id` (several games). Install: must agree with the probe. Rebuild, remove: which game. |
| `<PREFIX>_DELETE_SAVES` | `1` with `remove`: also delete saves and settings (an addition to the spec, needed to test it). |
| `<PREFIX>_RESOURCES` | Folder with `installer.json` when the binary runs outside an app bundle (`swift run`). |

`<PREFIX>_INSTALL_DIR` and `<PREFIX>_DATA_DIR` hold for the window too. With a `HOME` that is not the player's own,
neither the window ("cannot be used") nor headless (`error:`, exit 2) accepts an app in `/Applications`.

Use a throw-away `HOME`: the manifest and `paths.ini` go to `$HOME/Library/Application Support/<game title>/`.

Exit codes: 0 done (or removed); 2 the probe said no, or a missing/unknown setting; 3 the install failed and was
rolled back, or a rebuild/remove found nothing installed; 4 stopped and rolled back.
