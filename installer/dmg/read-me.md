# {title} for Mac

This is the installer of an unofficial fan project. It builds the game as a Mac app from **your own copy of the game**. No game files are included.

## In short

1. Open **{installer}** in this window. You do not have to copy it.
2. macOS blocks it the first time: see **macOS blocks the installer** on the next page.
3. Drop your {disc} on the window, click **Continue**, then **Install**.
4. When it is done, the game is in your Applications folder. {time}

## What you need

{need}

To get the Command Line Tools, open **Terminal**, type `xcode-select --install` and wait until it has finished.

<!-- page -->
## macOS blocks the installer

The installer is not checked by Apple, so macOS stops it once. Only continue if you downloaded it from this project's GitHub page.

**In System Settings (recommended)**

1. Open the installer and close the message with **Done**.
2. Open **System Settings > Privacy & Security** and scroll down. Click **Open Anyway** next to the installer's name.
3. Click **Open Anyway** again and confirm with Touch ID or your password.

{picture macos/2-open-anyway}

The picture is an example: your installer has another name.

**In Terminal (if the button does not appear)**

1. Copy the installer from this window to your **Applications** folder. This way does not work inside this window, because it is read-only.
2. Open **Terminal** and paste this command. Do not press Return yet:

```
xattr -dr com.apple.quarantine
```

3. Type a space. Then drag the installer from your Applications folder onto the Terminal window and press **Return**.
4. If it says "Permission denied", do steps 2 and 3 again with this command. It asks for your Mac password and shows nothing while you type:

```
sudo xattr -dr com.apple.quarantine
```

<!-- page -->
## Install the game

{picture installer}

1. **Choose your game.** Drop your {disc} on the window. The installer checks that it is the right version. It only reads your files.
2. **Check the folders.** Where you see **Change…**, you can choose another place.
3. **Click Install and wait.** The installer copies the game's files, translates the game's program for your Mac and builds the app.
4. **Play.** Open the game in Applications. The game runs without the installer. {first_start}

## Files and folders

{folders}

<!-- page -->
## Controls and settings

{controls}

{picture settings}

{quit}

## Known issues

{issues}

## Update and remove

{update}

## Help and links

- [New versions]({source}/releases/latest)
- [Problems and solutions]({docs}/troubleshooting.md)
- [All settings and controls]({docs}/player-guide.md)
- [Project page and source code]({source})
