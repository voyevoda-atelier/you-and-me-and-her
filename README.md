# YOU and ME and HER

Play **YOU and ME and HER: A Love Story** (Nitroplus, 2013; English edition
by JAST USA, 2020) on an Android phone or a Mac, using **your own copy of
the game**.

The game is a set of compiled Squirrel scripts running on a Windows engine.
This project runs those scripts unchanged and rewrites everything around
them in portable C++: about 460 native functions and methods for drawing,
text, sound, movies, files and saves, on SDL 3 and OpenGL. It even loads
saves made by the Windows game.

> **Adult title.** The game is rated 18+ in Japan and in JAST USA's 18+
> edition, and deals with mature themes; it is not meant for minors.

> **Unofficial fan project, not affiliated with Nitroplus or JAST USA.** No
> game file, APK or key is provided, except the launcher icon, made from the
> game's title logo and title screen (Nitroplus's).

**Platforms:** Android (arm64, Android 10 or later; tried on Android 17)
and macOS (Apple silicon). Linux and Windows builds were not tried. iOS: not
done.

The game on VNDB: [v7738](https://vndb.org/v7738). Buy it on
[Steam](https://store.steampowered.com/app/1293820/) (the edition this
engine was tested with) or from the
[JAST USA store](https://jaststore.com/games/np005/you-and-me-and-her-a-love-story)
(untested).

The game is best played knowing nothing about it. These pages do not
discuss the story; the few engine features that belong to its surprises are
kept in [docs/spoilers.md](docs/spoilers.md), to read after playing.

## How it works

The English edition's executable names its engine
`NitroPlus.Diesel.TokyoNecro`; it sits on a Nitroplus library called Mware
(Direct3D 11, XAudio2, Media Foundation). Everything the player sees and
does is decided by about 1,460 compiled scripts in the game's archives,
written in Squirrel 2. This engine:

- reads the game's encrypted NPK3 archives as they are, taking what it
  needs to open them from the game's executable, which it never runs;
- runs the compiled scripts on the original Squirrel 2.2.4, adapted to keep
  32-bit integers on 64-bit machines;
- provides, under the same names, what the executable gave the scripts:
  sprites, surfaces, masks, the blend modes and filters of the original
  shaders rewritten in GLSL, the 61 animation curves, typed text with the
  game's own fonts, music, voices and effects, WMV movies through a small
  LGPL FFmpeg, files, and the game's save format;
- reads Windows saves (the whole Squirrel machine, serialized) and writes
  its own format.

How each part was worked out and checked is told in
[docs/reconstruction.md](docs/reconstruction.md); what was learned about the
original engine is in [docs/original-engine.md](docs/original-engine.md).

## Getting started

There is no ready-made APK: you build the app once, then copy your game
files to the phone.

1. Install the game with Steam on a Windows PC.
2. Build the engine for the Mac, or the APK for Android
   ([docs/building.md](docs/building.md)).
3. Copy these files from the game's folder:

   ```text
   system.npk  script.npk  font.npk  cg.npk  sound.npk  voice.npk  dx.npk
   patch/_base.npk
   totono_Steam.exe   (or totono_en.exe for the JAST USA edition)
   ```

4. **Mac:** `./build/diesel "<game folder>" --save "<a copy of your saves>/1.00"`.
   **Android:** put the files in `/sdcard/Totono/` (with `patch/_base.npk`
   in `Totono/patch/`), install the APK, open it and allow "All files
   access".

Saves from the Windows game (`%APPDATA%\Nitroplus\totono\1.00`) can be
copied over and load as they are; always work on a copy. The full guide,
with controls and troubleshooting, is
[docs/getting-started.md](docs/getting-started.md).

## State

Version 0.8 (10 December 2026). On a Mac, the game was checked in scripted
runs: each scene file started on its own, the menus, the Config settings
one by one, movies, saves of both formats. On Android, the main paths were checked
on an emulator set up like a foldable phone (first launch, touch, menus,
saves, movies); the rest only on the Mac. On the author's phone each version
was installed and started; the author loaded a Windows save there, played
and saved.

Nothing was compared on screen with the Windows game, and only the Steam
edition was tried. Steam is not involved: no achievements, no cloud saves.
Details: [docs/status.md](docs/status.md).

## Documentation

- [Getting started](docs/getting-started.md) and [building](docs/building.md)
- [The game](docs/the-game.md): editions, the files the engine reads, saves
- [The Android app](docs/android.md)
- [The original engine](docs/original-engine.md): archives, scripts, saves,
  rendering, text
- [How the engine was rebuilt](docs/reconstruction.md): method, choices,
  checks, defects found
- [What is verified, what is not](docs/status.md)
- [Credits and licences](docs/credits.md)
- [Spoilers](docs/spoilers.md), after playing

## Requests and feedback

A hobby project, with no promise of support.

- **Something does not work**: open an issue with your edition (Steam or
  JAST USA), your system or phone and Android version, and what you see;
  the log (`adb logcat -s diesel` on Android) helps.
- **Another platform or another game**: open an issue. The engine is
  portable C++; whether another Nitroplus game can run depends on what it
  uses that this one does not.
- **Rights holders**: to have something removed, open an issue saying what
  and why.

Please do not post game files, links to them or keys in issues.

## Licence

This project's code and documentation are under the [MIT licence](LICENSE),
which does not cover the game or anything built from its files. It is
published as source only. Third-party code (Squirrel 2.2.4, altered and
marked; tiny-AES-c; the Gradle wrapper) keeps its licence, and the
libraries a build links are listed with theirs in
[docs/credits.md](docs/credits.md) and [`licences/`](licences/README.txt).

## How the work was done

A personal hobby project. Its author chose the game and the approach (a new
engine rather than emulation), provided the game files and the Windows
saves, made the choices credited to the author in
[docs/reconstruction.md](docs/reconstruction.md), and has played the port on
a phone, reporting what was wrong. An AI assistant did most of the reverse
engineering and wrote the engine, the app and the documentation, under the
author's direction.
