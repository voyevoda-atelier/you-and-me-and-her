# Getting started

From "I have this repository and I bought the game" to "the game runs".
There is **no ready-made APK**: you build it once (see
[building.md](building.md)).

## What you need

- The game, bought on Steam (the edition this engine was tested with) or
  from JAST USA (untested), installed on a Windows PC. See
  [the-game.md](the-game.md).
- For Android: a phone or tablet with a 64-bit ARM processor (`arm64-v8a`),
  Android 10 or later (the app's minimum; only Android 17 was tried),
  OpenGL ES 3.0, and about 3.3 GB free.
- A computer to build the app and copy the files (a USB cable and `adb`
  make the copy easier).

## 1. Collect the game files

From the game's installation folder, copy these files, keeping the `patch`
folder as it is:

```text
system.npk  script.npk  font.npk  cg.npk  sound.npk  voice.npk  dx.npk
patch/_base.npk
totono_Steam.exe        (Steam edition; totono_en.exe for the JAST USA edition)
```

The executable is needed, though it is never run: the engine takes what it
needs from it to open the archives. Nothing else from the folder is used.

## 2. On a Mac

Build the engine ([building.md](building.md#macos)), then:

```sh
./build/diesel "/path/to/the game folder" --save "/path/to/saves/1.00"
```

The window shows the game at 1024 × 576 and can be resized; the Config
menu has full screen. Mouse and keyboard work as in the Windows game (right
click opens the game's menu).

To continue from your Windows saves, copy `%APPDATA%\Nitroplus\totono\1.00`
from the Windows PC and pass the copy with `--save`.

## 3. On Android

1. Build the APK ([building.md](building.md#android)):
   `android/app/build/outputs/apk/debug/app-debug.apk`.
2. On the phone, create the folder `Totono` at the top of the internal
   storage (`/sdcard/Totono/`) and copy the files of step 1 into it, with
   `patch/_base.npk` in `Totono/patch/`. With `adb`:

   ```sh
   adb shell mkdir -p /sdcard/Totono/patch
   adb push system.npk script.npk font.npk cg.npk sound.npk voice.npk dx.npk totono_Steam.exe /sdcard/Totono/
   adb push patch/_base.npk /sdcard/Totono/patch/
   ```

3. Install the APK (`adb install app-debug.apk`, or open it on the phone).
4. Open **YOU and ME and HER**. The first time, Android's "All files
   access" page opens: allow the app, then go back. The game starts. If you
   refuse, the app shows a message with **Open settings** and **Quit**.

The app reads the files where they are and never changes them.

### Controls

| Touch | Does |
|---|---|
| Tap | left click (advances the text, presses buttons) |
| Drag | left button held while the finger moves |
| Long press (0.6 s), two fingers, or the Back key | right click: opens the game's menu, closes it again |

The picture keeps the game's 16:9 shape with black bars. Every orientation
is allowed: holding a folded phone upright shows the game small, across the
width of the screen; turn the phone sideways for a bigger picture. Folding
or unfolding the phone does not restart the game. In the Config menu, "Use
Hardware Settings" stretches the picture to the whole screen.

### Saves on Android

Saves are in the app's private folder (`files/saves/1.00`). **Uninstalling
the app deletes them**; updating it with an APK signed by the same key keeps
them.

To bring your Windows saves over, the app must not be running. With a debug
build (the only kind this repository makes), `run-as` gives access to the
private folder. During testing, the Windows `system.dat`, `common` folder
and slot folders were copied this way; the commands below are one way to do
it and were not re-run exactly as written:

```sh
adb push 1.00 /data/local/tmp/totono-saves
adb shell run-as org.github.diesel.totono mkdir -p files/saves
adb shell run-as org.github.diesel.totono cp -R /data/local/tmp/totono-saves/. files/saves/1.00/
adb shell rm -r /data/local/tmp/totono-saves
```

To keep a copy of the phone's saves:

```sh
adb exec-out run-as org.github.diesel.totono tar -c files/saves > totono-saves.tar
```

### Another data folder

The first line of `Android/data/org.github.diesel.totono/files/data-path.txt`
(on the shared storage), if that file exists, replaces `/sdcard/Totono`.

## Troubleshooting

| What you see | Why, and what to do |
|---|---|
| "The game's files were not found in /sdcard/Totono" | The archives are not there, or are in a subfolder. Copy them (step 3.2): the app looks for them again every half second and starts the game once they are there. |
| `no archive key` in the log | Copy `totono_Steam.exe` (or `totono_en.exe`) next to the archives. |
| `index does not decrypt (wrong key…)` in the log | The executable is from another edition than the archives: copy the one from the same installation. |
| The "All files access" page opens at every start | The permission was not granted: allow the app on that page. |
| The game is small, with wide black bars | The phone is upright: turn it sideways. |
| The app closed by itself | Open it again from its icon. This can be normal: see [spoilers.md](spoilers.md) after playing. |
| A slot from Windows does not load | Check that `system.dat`, `common` and the slot folders were copied together into `files/saves/1.00`. |

The engine's log goes to `logcat` with the tag `diesel`
(`adb logcat -s diesel`).
