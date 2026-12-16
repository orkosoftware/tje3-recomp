# tje3-recomp

An unofficial native Windows and Android version of **ToeJam & Earl III: Mission to Earth** (original Xbox, USA), made by static
recompilation. It runs on Vulkan, not in an emulator.

**You need your own copy of the game.** The downloads work the way most recompilation projects do: they hold the
game's program in translated form, and none of its graphics, sound, levels or other files. They can't do anything
until you give them your own copy. This repository holds the tools and the runtime, and no part of the game.

This project isn't affiliated with or endorsed by the game's developers, publishers or rights holders, or by
Microsoft. It was written with AI assistance (Claude).

**Questions, bug reports and news:** join the Discord at https://discord.gg/2yk88JfcT9

## What you need

- Windows 10 or 11, 64-bit, with a graphics driver that supports Vulkan
- Your own copy of the USA Xbox release, as an uncompressed `.iso` or a folder of its extracted files
  (`default.xbe` SHA-1 `eb00994059d1b7d357810a1d80c8878e8f14d10b`)
- About 3 GB of free disk space

## Install

1. Download the Windows zip from the [Releases](../../releases/latest) page and unpack it into a folder of its own,
   somewhere you can write to (not Program Files).
2. Run `TJE3.exe`. Windows may warn about an unrecognised app: choose **More info**, then **Run anyway**.
3. The first time, a setup window opens. Choose your disc image or extracted folder; it tells you straight away
   whether it's the right copy.
4. Optional: add folders holding the game's original Xbox Live downloadable content that you already have. Setup
   tells you how many packs it found.
5. Press **Install**. The game's files are copied beside `TJE3.exe`, which takes a minute or two, and the game starts.

After that, `TJE3.exe` starts the game straight away, and you can delete your copy from the PC. Nothing needs
installing in Windows, and no admin rights are needed.

**Updating from version 1.1.3 or earlier:** unpack the new zip over your old folder and run `TJE3.exe`. It carries on
with the game files, saves and options already in the `game` folder; you can delete the `setup` folder. If you
installed the game somewhere else, move that folder's `data`, `userdata` and `DLC` folders and `tje3.ini` next to the
new `TJE3.exe` (the options in `tje3.ini` are taken over and that file is no longer used). A desktop shortcut made by an earlier version still starts that earlier version: delete it and make
a new one to `TJE3.exe`.

## Android

For arm64 devices with Android 9 or later and Vulkan 1.1.

1. Copy your disc image (`.iso`) or extracted game folder anywhere on the device's storage or memory card. Do the
   same with any downloadable content folders you have.
2. Install the `.apk` from the [Releases](../../releases/latest) page and open it.
3. Allow access to files when asked. The app needs it only to find your copy of the game.
4. Choose the folder that holds your copy. The app shows the copy and the content packs it found there and copies
   them into itself. It can also search the whole device, which is slow on a large memory card. Keep about 3 GB free
   on internal storage.

After that the game starts straight away, and you can delete your copy from the device. Saved games are in
`Android/data/com.orkosoftware.tje3/files`. Uninstalling the app deletes them, so copy that folder somewhere safe
first.

## Playing

- Xbox-style controllers work. Keyboard: arrows = d-pad, Enter = Start, Esc = Back, Z/Space = A, X = B, A = X, S = Y,
  Q/W = triggers, C/V = white/black.
- Two players: connect a second controller and it becomes player two (up to four controllers are seen). The keyboard
  is always player one. On Android, the device's own controls are player one and a connected controller is player two.
- Controller rumble works, with added rumble for losing health and losing a life. The game's own Vibration
  option in the Options menu switches it.
- Menus wrap around: up from the first entry goes to the last.
- **Settings** is at the bottom of the game's Options menu, and in the pause menu's Options tab while you play. Every
  option is in it. Video: Original 4:3, true Widescreen (a wider view, with menus and HUD kept in shape), Stretch or
  Sharp Pixels, plus render resolution, smoothing, V-Sync and fullscreen. Camera Controls: modern or original turning
  and looking. Volume and Shadows: volume and shadow strength. Gameplay: the most bucks you can carry (999, or the original 99)
  and whether converted boogeymen and ghost cows come back. Changes apply straight away.
- **Cheats** (in Settings, all off unless you turn them on): Infinite Health, Lives, Money, Presents and Funkify
  Notes, Identify Presents, No Randomizing, and No Risky Presents.
- Alt+Enter switches between fullscreen and a window. **Exit Game** is at the bottom of the main menu.
- Saved games and your options are in `userdata`, beside `TJE3.exe`. There is no options file to edit: use Settings.
- A saved game that is replaced or deleted is kept in `userdata/save_backups` (the five most recent). To bring one
  back, move its folder into `userdata/E/UDATA/5345000f`.
- To add downloadable content later, use **Add DLC Content** in the Options menu: choose the folder that holds your
  packs and the game adds them and offers to restart. Once any are installed, that entry shows how many of the five
  you have instead.

## Building from source

You need LLVM-MinGW, CMake, Ninja, Python with `capstone`, and the Vulkan SDK. This translates your own copy's
program and compiles it:

```
python tools/recomp/build_game.py <path to default.xbe>
```

Run `build/game/tje3.exe --data <folder with your game files>`.

Third-party licences are in the `licenses` folder of the release.
