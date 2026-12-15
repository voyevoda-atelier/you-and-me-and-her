# What is verified, what is not

Version 0.8 (10 December 2026). How each check was made is in
[reconstruction.md](reconstruction.md#how-it-was-checked).

## Verified

- **On a Mac**, in scripted runs on copies of the saves: title screen and
  movie, text, voices, music, choices, the menus, quick save and load, auto
  mode and skip; the 14 movies; blend modes, masks and filters on test
  patterns; saves in both formats, including the four Windows slots
  available; every Config setting, measured (0.8); the Library menus.
- **Each scene file started on its own** (two internal entry points do
  not start that way), and 360 of 672 reached through normal play, in
  automatic playthroughs run on 9 December with the code that became 0.4.
- **On an Android emulator** set up like a foldable phone (Android 17):
  first launch with and without file access, title screen and movie, touch,
  menus by long press and Back, quick save and load, Windows slots, movies,
  the outer-screen format, updates without losing saves.
- **On the author's phone** (Android 17): every version from 0.1 to 0.8
  installed and started; the author loaded a Windows save, played and
  saved. At rest on a line of text (0.1): about 21% of one CPU core, 237 MB
  of memory.

## Not verified

- **No comparison with the Windows game on screen.** The look of the
  filters, the sprite camera, the direction of rule transitions, the shape
  of shakes and the look of the typing come from the code and the formulas.
- **Sound by ear** on Android, and whether sound and movies stay in sync on
  a real device's output.
- **The JAST USA edition**: never tried.
- Android versions other than 17; Android 10's storage permission;
  `--touch-native`; Linux and Windows builds; a fresh vcpkg build of the
  Android libraries.
- A few interactive moments were passed in the automatic playthroughs by
  setting the game's variables, not by touch.
- 312 of the 672 scene files were run only when started directly.
- Battery use and heat over a long session.

## Known limits

- Engine features the game never reaches are not written: 3D scenes,
  physics, particles, per-character text effects, sound echo and reverb,
  some filters (see
  [original-engine.md](original-engine.md#not-used-by-this-game)).
- `setUVOffset` clamps the texture at its edges (the original's repeat mode
  was not read).
- Picture filters are applied after the sprite's vertex colour, the
  original applies them before; the result is the same while that colour
  is white.
- A text box never told to start typing is shown anyway (the original's
  default is "not typing"); a deliberate difference.
- Two pictures the scripts ask for do not exist in the archives; probably
  the same on Windows, not checked.
- Steam is not involved: no achievements, no cloud saves.
- The app: package `org.github.diesel.totono`, debug signature,
  `arm64-v8a` only.

Engine features that belong to the game's surprises, and what was checked
about them: [spoilers.md](spoilers.md), after playing.
