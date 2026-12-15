# How the engine was rebuilt

## Starting point

The game is a 32-bit Windows program built on Nitroplus's Diesel engine and
the Mware library (Direct3D 11, XAudio2, Media Foundation). When the
project started (search of 29 November 2026), no free and documented
rewrite of this engine was found, and no source of it is public. VNDB lists
unofficial releases of the game for Android (in Chinese, 2014) and for
Android and iOS (in Russian, 2024); how they work was not examined.

There were two ways to bring the game to a phone: run the Windows program
in an emulation layer, or write a new engine. The author chose the new
engine on 8 December 2026: it can be published as source code without any
file of the game, and a working engine could later serve other games built
on the same one.

The approach: **keep the game's own compiled scripts and run them
unchanged**, and write again, in portable C++, everything the executable
provides to them. The game logic, menus and story flow are therefore the
game's own; the engine supplies drawing, text, sound, movies, files, saves
and input.

## Method

1. **Read the archives** (NPK3, see
   [original-engine.md](original-engine.md#npk3-archives)).
2. **Read the scripts**: a Squirrel 2 disassembler written for the project
   lists the bytecode, the constant tables and every call to a native
   function. This gives the interface the engine must provide (about a
   thousand names shared by the scripts and the executable) and how each
   name is used.
3. **Run the scripts early**: `diesel-cli` mounts the archives and runs
   `main.nut` with logged placeholders for every native that is not written
   yet; the log tells which native the game needs next. The window player
   (`diesel`) followed once the title screen could be drawn.
4. **Read the executable when the scripts are not enough**: Ghidra in
   headless mode and `llvm-objdump` on `totono_Steam.exe` and `Mware.dll`,
   for the easing curves, the text typing model, Bézier paths, the sprite
   camera, the Windows save format and a few functions of the application.
   A small x86 emulator evaluated the 61 easing curves of the executable to
   check the rewritten ones. The compiled shaders were disassembled with a
   small DXBC reader to read their formulas, then each effect was written
   again in GLSL.
5. **Check every part against the game** (below), in scripted runs on a
   Mac, then on an Android emulator, then on a phone.

The project's analysis tools (archive reader, script and shader
disassemblers, curve emulator) are not in this repository: they only serve
with the game's files. The test driver is not published: it names story
moments.

## Choices along the way

**The original Squirrel.** Rather than reimplementing the scripting
language, the engine is built around the original Squirrel 2.2.4 source, in
C++17: the compiled scripts then run as they were written, and only the
native side is new. Proposed by the AI assistant, approved by the author.
Squirrel is altered so that script integers stay 32-bit on 64-bit phones
and Macs, as in the original x86 build; every change is marked
`diesel-port` and listed in `third_party/squirrel/DIESEL-PORT.txt`.

**The key comes from the player's copy** (9 December 2026). The player
copies the game's executable next to the archives; the engine takes the key
from it and keeps it only if the archive index then decodes. The code holds
no key, and the player has nothing to look up. The executable is never run.

**A small FFmpeg under the LGPL** (9 December 2026). Movies and sounds need
only the WMV, VC-1, WMA and Vorbis decoders and the ASF and Ogg demuxers.
`android/build-ffmpeg.sh` builds just those from the official FFmpeg 9.1
source and stops if the configuration is anything other than "LGPL version
2.1 or later". The APK went from 27 MB to about 10 MB.

**SDL 3 and OpenGL.** One code path for a computer and a phone: SDL 3 for
the window, input and sound output, and one renderer whose shaders compile
both as GLSL 3.3 and GLSL ES 3.0.

**Windows saves read as they are.** Rather than a converter, the engine
reads the original format directly and writes its own, so a player
continues a Windows playthrough by copying a folder.

**Touch as a mouse.** The game's scripts read the mouse and the touch screen
side by side, so a touch reported both ways would count twice. A tap is a
left click; a long press, a second finger or Back is a right click.

**Orientation left free** (the author's choice, 9 December 2026). A phone
held upright shows the game small, across the width of the screen.

**Web pages only.** When the scripts ask the system to run a command, only
`http://` and `https://` addresses are opened, in the system's browser;
anything else is logged, not run. Test runs never open anything.

**The launcher icon** is made from the game's title logo over a picture of
its title screen; the author chose it and accepted on 9 December 2026 that
it be published. It is the only part of the repository that comes from the
game.

## Steps

The dates are those of the project's notes; the versions are those of the
Android app.

| Date (2026) | Step |
|---|---|
| 8 Dec | Squirrel 2.2.4 with 32-bit script integers on 64-bit systems; NPK3 reader; the whole framework starts in `diesel-cli`. Then the window player: SDL 3, OpenGL, FreeType text, FFmpeg sound. The title screen shows and the first scene plays. |
| 9 Dec | Voices, choices, menus (system, options, backlog, save and load), quick save and load, the engine's own save format; transitions with rule pictures, shakes. |
| 9 Dec | Movies (FFmpeg from memory, then one archive segment at a time); blend modes 6–20; surfaces, masks and stencils; HSV filter; all 61 easing curves; typing speed formula; picture filters (shading, ripple, tones, afterimage). |
| 9 Dec | Android app (0.1): SDL 3 built from source, OpenGL ES 3.0, touch screen; archive key from the player's executable; small LGPL FFmpeg. 0.2: the app asks for file access before the engine starts. 0.3: the Windows saves load directly. |
| 9 Dec | Automatic playthroughs of the whole game (below), and the fixes they led to (0.4): a crash of the save serializer, music loop points, Bézier paths, and the other engine features the playthroughs found missing. |
| 9 Dec | 0.5: 3D camera for sprites, `suf://`, `setUVOffset`, blend mode 0. 0.6: pixels of screen captures kept in saves and read from Windows saves. |
| 10 Dec | 0.7: web pages opened by the game, character fade-in when typing, display settings of the Config menu kept, library licences in the APK. 0.8: every Config setting checked one by one; the typing model rewritten from the executable. |

## How it was checked

There is no capture of the Windows game in this project: every comparison
is against the game's data, the original shaders' and executable's
formulas, or measurements.

- **Scripted runs.** The player accepts clicks, keys, taps, captures
  (`--shot`), a recording of the mixed sound (`--wav`), Squirrel code to run
  at a given frame (`--eval`), a scene to start directly (`--scene`) and a
  hidden window that advances frame by frame. Tests always ran on a copy of
  the saves.
- **Movies**: frames identical (within one frame, 33 ms) to reference frames
  extracted by FFmpeg at 1, 5, 15, 30 and 43 s of the opening movie; its
  sound aligned within ±5 ms at the start and after 36 s (correlation with
  the original track). All 14 movies open.
- **Blend modes 6–20 and filters**: test patterns compared with the
  formulas of the disassembled shaders, within 1/255 for the blend modes.
- **Easing curves**: within 1e-6 of the emulated original code, 201 points
  per curve.
- **Saves**: save and load in one session and across sessions (scene,
  music, ambience, read colour, `0 failures` in the load log). The author's
  four Windows slots load and resume at the saved line, showing the scene
  of their thumbnails, with the music at its position. A screen capture kept
  in a save comes back with 0 pixels different (checked with versions 0.6
  and 0.7).
- **Automatic playthroughs** (9 December, with the code that became 0.4):
  the game plays itself in a hidden window, taking choices from a list.
  Each of the 672 scene files was started on its own; two of them are
  internal entry points that do not start that way. Playthroughs from an
  empty save, some started with a progress flag set, reached 360 scene
  files through normal play. 1,428 of the 1,459 scripts were loaded at
  least once; of the other 31, 24 are menus the playthroughs do not open
  (the main ones were checked by hand) and 7 are never called by the game.
  Each run counted the placeholders and engine features each scene used:
  this is how the missing features were found and ranked.
- **Config menu** (0.8): each setting switched on and off, or moved to both
  ends, and its effect measured (typing time, auto-mode delay, skip, voice
  behaviour, volumes in dBFS, movie skipping, quick save at choices,
  defaults restored). The author had reported that options such as the
  voice sync did not work; the typing speed was found wrong during this
  check. Both came from the typing model, rewritten in 0.8.
- **Android**: each version on an emulator set up like a foldable phone,
  Android 17: first launch, file access granted or refused, title screen,
  touch, menus, quick save and load, Windows saves, movies, the outer-screen
  format, updates without losing saves. Each version was then installed and
  started on the author's phone; there the author loaded a Windows save,
  played and saved.

## Defects worth knowing

- **Hidden window and vertical sync** (macOS): a hidden window never gets a
  refresh signal, so `SDL_GL_SwapWindow` waited forever once the Mac's
  screen went to sleep. Hidden test runs turn vertical sync off and advance
  frame by frame.
- **A reference into a growing vector**: the save serializer kept a
  reference to an element of a vector it was appending to; on reallocation
  the reference pointed to freed memory and saving crashed at random. Found
  through macOS crash reports during the automatic playthroughs.
- **Music loop points** were read as samples instead of milliseconds: every
  looping track looped over one or two seconds, from the first version up to
  0.3.
- **Typing model**: up to 0.7, each line was typed in a fixed 0.34 s,
  whatever its length; the speed slider barely changed anything and voice
  sync made typing faster. Reading how the executable staggers characters
  fixed both in 0.8.
- **First launch on Android**: `SDLActivity` starts the engine as soon as its
  surface exists, so the engine looked for the files before the player had
  granted access. Fixed in 0.2 by a separate start activity.
- **Frame-threaded WMV3 decoding** in FFmpeg returns late frames: movies are
  decoded on one thread.
