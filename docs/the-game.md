# The game

**YOU and ME and HER: A Love Story** (*Kimi to Kanojo to Kanojo no Koi.*,
often shortened to "Totono") is a visual novel by Nitroplus.

- VNDB: [v7738](https://vndb.org/v7738).
- First released in Japan on 28 June 2013, for Windows, rated 18+.
- English edition by **JAST USA**, released in May 2020 (VNDB lists an 18+
  edition on 5 May and the Steam edition on 25 May 2020, then updated
  releases of both on 11 November 2021 with English and Simplified Chinese).
  On VNDB the Steam edition is all-ages; an official "Director's Cut" DLC
  restores the adult content to it.
- Length: about 15 hours, according to VNDB's user votes.

This project says nothing about the story: the game is best played without
knowing anything about it.

## Buying the game

- Steam: <https://store.steampowered.com/app/1293820/>
- JAST USA store: <https://jaststore.com/games/np005/you-and-me-and-her-a-love-story>

The engine was developed and tested with the **Steam edition** only. The
JAST USA edition has its own executable; it should work, but it has never
been tried.

## The files the engine reads

From the folder where Steam installed the game (on Windows, usually
`C:\Program Files (x86)\Steam\steamapps\common\YOU and ME and HER - A Love Story`):

| File | What it holds |
|---|---|
| `system.npk` | `setting.ini` (screen size, fonts) and compiled shaders |
| `script.npk` | about 1,460 compiled Squirrel scripts: framework, menus, scenes |
| `font.npk` | the game's fonts |
| `cg.npk` | about 4,800 pictures (1.9 GB) |
| `sound.npk` | music and sound effects (Ogg Vorbis) |
| `voice.npk` | voices (Ogg Vorbis) |
| `dx.npk` | 14 movies (WMV/ASF) |
| `patch/_base.npk` | pictures and sounds that replace or add to the others |
| `totono_Steam.exe` | never run; the engine takes what it needs from it at start-up |

That is about 3.2 GB in all. The game is never modified: the engine only
reads these files. The DLLs, the manual and `steam_api.dll` are not needed.

If you have the JAST USA edition, its executable is `totono_en.exe`. The
Steam installation tested here contained both executables; the engine tries
every `.exe` it finds next to the archives.

The archives are encrypted. Copy the game's executable next to them: the
engine takes what it needs from it at start-up. This repository contains no
key.

## Saves

On Windows the game keeps its saves in `%APPDATA%\Nitroplus\totono\1.00\`:
one folder per slot (`0001`, `0002`…, quick saves from `0061`), a `common`
folder (settings, read marks, global data) and `system.dat`.

The engine reads these saves as they are: copy the whole `1.00` folder to
the engine's save folder and the slots load from the Load menu, with your
settings and read marks. New saves are written in the engine's own format
(described in [original-engine.md](original-engine.md#saves)); they do not
load in the Windows game. The engine updates the copied folder as the game
does (settings, read marks, slots), so always copy your saves and keep the
originals aside.

Where the saves go: on a Mac, the folder given by `--save` (by default
`saves/1.00` in the current folder); on Android, the app's private folder
(see [getting-started.md](getting-started.md#saves-on-android)).
