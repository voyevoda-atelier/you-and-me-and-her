# The Android app

The app is a thin layer around the same engine as the desktop player
(`src/main_sdl.cpp`), compiled into `libmain.so` and run by SDL 3's
`SDLActivity`. Player instructions are in
[getting-started.md](getting-started.md#3-on-android); this page is about
how the app works.

## Two activities

- **`StartActivity`** (plain Java, no SDL) is the launcher entry. If the app
  already has "All files access", it starts the game at once and finishes.
  Otherwise it opens the system page for that permission; when the player
  comes back it starts the game if access was granted, or shows a message
  with "Open settings" and "Quit". On Android 10 it asks for the classic
  storage permission instead (`requestLegacyExternalStorage`; not tried).
  It exists because `SDLActivity` starts the engine as soon as its surface
  is ready: asking for the permission from inside the game's activity let
  the engine look for the files before access was granted.
- **`TotonoActivity`** (`SDLActivity`) builds the engine's command line:
  the game folder, `--save <app files>/saves/1.00`, then the options from
  the launching intent. It is not exported and runs as `singleTask` in the
  same task, so tapping the icon during a game brings the game back. When
  the engine exits, the process ends, so that the next launch starts afresh
  (SDL does not run `main()` twice in one process).

## Files

- Game data: `/sdcard/Totono` by default; the intent extra `data`, or the
  first line of `Android/data/org.github.diesel.totono/files/data-path.txt`,
  gives another folder. While the archives or the executable are missing,
  the engine shows a message and looks again every 500 ms.
- Saves and the engine's display settings (`diesel-system.ini`): the app's
  private folder, `files/saves/`.
- Captures and files read by test options: the app's external files folder.

## Screen and input

- The 1024 × 576 picture is scaled to fit, with black bars, in any
  orientation. Folding and unfolding change the screen size without
  restarting the activity (`configChanges`).
- Touch (`src/touch_mouse.*`): a tap is a left click sent when the finger
  lifts; moving the finger holds the left button; a long press (600 ms) or a
  second finger is a right click; the Back key is a right click too.
- The game's scripts read the mouse **and** the touch screen side by side, so
  a touch reported both ways would count twice. The app therefore hides the
  fingers from the scripts and turns them into mouse events. The option
  `--touch-native` does the opposite (the scripts see the fingers through
  `SQApp.getTouch*`); it was never tried.
- Web pages the game opens (from its options) go to the phone's browser.

## Log and test options

The engine's output goes to `logcat` with the tag `diesel`. The intent
extra `args` adds options (separated by spaces), the same as the desktop
player's, for example:

```sh
adb shell am start -n org.github.diesel.totono/.StartActivity \
  --es args "'--log-audio --shot 2800 title.png'"
```

`--eval N @file` reads Squirrel code from a file in the app's external
files folder; `--shot` writes there. The full list of options is at the top
of `src/main_sdl.cpp`.
