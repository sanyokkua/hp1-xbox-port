# Troubleshooting

## Installing

| Problem | What to do |
|---|---|
| macOS says the installer cannot be opened | Allow it once: see [macOS blocks the installer](#macos-blocks-the-installer) |
| macOS says the file is damaged | Delete it and download it again from [Releases](https://github.com/sanyokkua/hp1-xbox-port/releases/latest) |
| Command Line Tools are missing | Open Terminal, type `xcode-select --install`, wait until it finishes, press **Try again** in the installer |
| The installer refuses your disc image | It says why. It must be a supported version, as `.iso`, `.xiso`, `.bin`, `.cue`, or a folder with the unpacked files: see "Supported discs" in the [game notes](games/hp1.md#supported-discs) |
| Not enough disk space | You need about 2.2 GB. Free some space, then try again |
| The installer says the game is running | Quit **Harry Potter Sorcerer's Stone** first, then try again |
| The installation stops with an error | Try once more. If it stops again, click **Show log** there and report it (below) |

### macOS blocks the installer

The installer is not checked by Apple, so macOS blocks it the first time. Do this only with a file from this project's
[Releases](https://github.com/sanyokkua/hp1-xbox-port/releases/latest) page. The picture is an example: your installer has another name. The steps are the same.

1. Open the installer once and close the message with **Done**.
2. Open **System Settings > Privacy & Security** and scroll down to **Security**. Click **Open Anyway** next to the installer's name.

   <img src="screenshots/macos/1-privacy-and-security.webp" width="480" alt="The Security section of Privacy & Security, with Open Anyway next to the blocked installer">

3. macOS asks once more. Click **Open Anyway**.

   <img src="screenshots/macos/2-open-anyway.webp" width="260" alt="macOS asks whether to open the installer, with the buttons Open Anyway and Done">

4. Confirm with Touch ID or your Mac password. The installer opens, and macOS does not ask for this copy again.

   <img src="screenshots/macos/3-touch-id-or-password.webp" width="260" alt="macOS asks for Touch ID or an administrator's password">

You do not need to change **Allow applications from**.

## Playing

| Problem | What to do |
|---|---|
| The game runs slowly | Lower **Resolution Scale** in the settings menu |
| The controller does nothing | Check it in the settings menu: **Controls > Test controller and keys** |
| The settings menu does not open with F1 | On a MacBook press **fn+F1**, or use **Cmd+,** |
| A setting made things worse | **Other > All settings > Reset to default** |

## Known issues

| What you see | When | What to do |
|---|---|---|
| The game gets slow in a busy room | High Resolution Scale, most at 5x and more | Choose 3x or lower |
| The picture stops for a moment | A level loads | Wait. The game goes on |
| The headlight of Hagrid's motorbike is a solid white beam at times | The opening scene | Not known whether the Xbox shows it the same way |
| Speech is cut off, a scene runs very fast | **Skip Cutscenes** is on | Turn it off to see the story |
| The button pictures show Xbox buttons | With any controller | Use the table in the [Player guide](player-guide.md#controls) |
| The game goes on behind the settings menu | In a cutscene, a loading screen or the game's menus | Nothing to do: the port pauses the game only while you walk around |

**Not tested:** Quidditch, the later chapters and the end of the game; the Mirror of Erised with a wide picture; other Macs than an
M1 Pro. Some keys and the uses of LB, RB and the triggers were not tried in later levels.

## Logs and reports

1. Write down what you did, what you expected and what happened.
2. Open the logs: settings menu, **Other > Logs**. If the game does not start, open the `logs` folder in Finder
   ([where it is](player-guide.md#files-and-folders)). The game's last log is `hp1.log`; the names with `.1` to `.5` at the end are the ones before it. The installer's logs are
   files named `install-` with the date and time; its error screen opens them with **Show log**.
3. Open an [issue](https://github.com/sanyokkua/hp1-xbox-port/issues) with the game, the port's version, your Mac, the macOS version, a
   screenshot and the log.

Read the log before you attach it: it can contain folder names of your Mac. Never attach game files.
