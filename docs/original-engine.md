# The original engine

What this project learned about Nitroplus's engine while rewriting it. It
covers what YOU and ME and HER uses, as far as the rewrite needed it. Unless
a point says "assumed", it was read in the game's compiled scripts or in
its executable and then checked by running the rewritten engine. Addresses
are those of the Steam edition's `totono_Steam.exe`.

No file of the game is reproduced here, and no key.

## Overview

- **Diesel** is Nitroplus's engine; the English edition's executable names
  it `NitroPlus.Diesel.TokyoNecro` in its manifest. It sits on
  **Mware** (`Mware.dll`), a library for Direct3D 11, XAudio2, XInput,
  Media Foundation (movies) and Ogg Vorbis.
- Both executables of the English edition are 32-bit x86 Windows programs.
- The game runs at **1024 × 576** (`setting.ini`). Text is UTF-8.
- The game itself is written in **Squirrel 2** scripts, compiled; the
  executable provides about a thousand native functions and classes to them
  (pictures, text, sound, movies, files, and also 3D, physics and
  particles, which this game does not use).

## NPK3 archives

Where the description of this format comes from is in
[credits.md](credits.md#prior-work). This engine's reader was checked on all
eight archives of the game.

- Header: `"NPK3"`, u32 version, 16-byte IV, u32 entry count, u32 index
  size, then the index, encrypted with **AES-256-CBC**.
- Each index entry gives the file's name, its size, the **SHA-256** of the
  original file, and its segments. A file is cut into segments of at most
  128 KB (the pictures of `cg.npk` are stored in one segment, up to 9 MB).
  Each segment is encrypted on its own (same IV for all, PKCS#7 padding per
  segment) and compressed with **zstd** when that makes it smaller.
- Segments can therefore be read one at a time: the engine plays a 200 MB
  movie keeping only one decrypted segment in memory.
- Most `.png` entries are in fact **lossless WebP** (`RIFF…WEBPVP8L`). The
  SHA-256 in the index is the one of the original PNG, so it does not match
  the stored file. The engine decodes by signature (libwebp or libpng).
- `setting.ini` is at the root of `system.npk`. Its `[Font]` section maps
  font families to files of `font.npk`; its keys are Shift-JIS (the engine
  compares only their ASCII characters).
- **Key.** One key per edition. This repository does not contain it; the
  engine gets it from the player's own copy.

## Scripts

- Compiled **Squirrel 2** (the stream starts with `FAFA RIQS` then `TRAP`,
  Squirrel 2's format), with **32-bit integers**, bound to C++ with SqPlus.
- A `.nut` file of `script.npk` is a 16-byte header `"SCRP"…`, the usual
  output of Squirrel 2.2's `sq_writeclosure`, then a **table of compile-time
  constants**: u32 count, then for each one a u16 length (counting a final
  NUL), the name and a serialized value. Six files have one; the scripts
  read these constants as globals, so the engine puts them in the root
  table when it loads the file.
- Opcode `0x3D` is **TOSTRING**, which Squirrel 2.2.4 does not have; it was
  added to this engine's copy of Squirrel.
- Folders: `framework/` (classes `CNutSprite`, `CNutText`, `CNutSound`… that
  wrap the native classes `SQSprite`, `SQText`, `SQSound`…, and a
  `CCommand` layer that the scenes call), `system/` (menus, saves),
  `function/`, `lang/en/` (the English scenes) and `main.nut`.
- **Start-up**: `main.nut` imports the framework, then calls
  `N2Framework.run("media/script/system/boot.nut")` and `suspend()`s once
  per frame: the whole game runs in a Squirrel thread that the engine
  resumes every frame.
- `framework/command/bindfunction.nut` declares empty functions
  (`CountTextLength`, `ConvertToUTF16`, `RandomI`, `RandomF`,
  `GetSavePathRoot`) that the engine replaces once the file has run.
  `GetSavePathRoot()` returns `<APPDATA>/Nitroplus/totono/1.00`, without a
  final slash.
- The game has a developer entry point: if `g_DroppedFileName` is set when
  the boot script runs, it starts that scene file directly. The rewritten
  engine's `--scene` option uses it.

### Conventions of the native functions

- Actions return a status like a Windows HRESULT (0 success, negative
  failure); queries `is*` return the integers 0 or 1, never booleans (the
  scripts compare them with 0).
- Vectors are returned through the globals `SQMATH_RET_1`…`16`; math inputs
  go through `SQMATH_V3_*` and `SQMATH_Q_*`, which the engine creates.
  `Vector3D` is a script class the engine must provide.
- Times are in milliseconds. Animated setters take a duration and a
  **tempo**, the index of one of 61 easing curves (below).
- Colours, fades and scales go from 0 to 1; the command layer divides the
  scripts' thousandths. `setColor(n, r, g, b, time, tempo)` sets one corner
  (0–3), or all four when `n < 0`.
- Sprites: position is the top-left corner in the parent's space; a higher
  priority is drawn on top; `setErase(true)` hides a sprite (not drawn, not
  clickable), which the buttons use for their states; `isOver` is true for
  **every** clickable sprite under the cursor, not only the top one (the
  scripts sort it out themselves; deduced from the scripts' behaviour).
- `createScreen(x, y, w, h)` captures the screen; `w` or `h` ≤ 0 means "to
  the edge". The size must be known at once, because the framework centres
  the sprite from `getSize()` before the capture is taken.
- `transition(src, dst, rate, file, time, tempo)`: 0 visible, 1 hidden;
  `file` is a grey "rule" picture and `rate` the width of the soft edge.
  Which side of the rule shows first is assumed.
- Sound: `setLoop(n, start, end)` loops when `n < 0`, and **start and end
  are in milliseconds** (deduced from the values in the scripts, which all
  fall inside the tracks). Types: BGM 0, VOICE 1, SE 2, SYSTEM 3, MOVIE 4,
  BGV 5, all 99. `setLoop` applies to a sound already playing.
- A sound faded to volume 0 counts as stopped (assumed: some scenes fade a
  looping track to 0 and then wait for it to stop).

## Saves

- Container **MWCF**: `"MWCF"` and 5 bytes, then blocks `"BLCK"`, one byte,
  u32 compressed size, u32 original size, zstd data. A slot is a folder with
  `frames.npf`, `info.npf`, `val.npf` and `thum.npf` (a 140 × 80 PNG,
  without container). `common/val.npf` holds settings and global data,
  `common/cqst.npf` the read marks.
- The game saves its **whole Squirrel virtual machine**. The scripts first
  take a snapshot of the reachable objects (leaving out persistent tables
  such as read marks, which must keep their current value on load), write a
  header, then call `SerializeRootTable` with two callbacks: one writes the
  type of each script instance, the other the state of engine objects. On
  load, `DeserializeRootTable` **merges** the saved root into the live one,
  the scripts replay each object's last actions (create, move, fade,
  colour, sound…) and restore the timers.
- Absolute paths are saved inside the state (the save folder,
  `<APPDATA>/Nitroplus/totono/1.00/…`); an engine that keeps saves
  elsewhere must rewrite them on load.

**The Windows format ("ROOT")**, read by this engine (`WinLoader` in
`src/natives_save.cpp`), was decoded from Mware's Squirrel serializer
(writer `0x4795f0`, reader `0x479ac0`). Little-endian records: a 4-letter
tag, a zero byte, the stream position of the record's end, then the body.
Sections `ROOT` (object and instance counts), `INSC` (initialisation of each
object: strings, tables, function prototypes, natives, classes, closures,
weak references, threads), `REFT` (contents) and `INSR`/`INRE` (instance
callbacks, then the engine's own `serialize` data). Function prototypes are
stored with their bytecode and its SHA-256; suspended threads with their
whole stack and call frames, but not their `try` traps. Screen captures
keep their RGBA pixels in the engine part. The reader follows the original
rules: absent values are not set, the root is merged and never receives a
class, an instance the scripts do not recreate becomes absent. Prototypes
are not rebuilt: each is matched with one of the compiled script of the same
source name, by identical bytecode, name and line information (on four
saves of about 4,000 prototypes each: none missing, none ambiguous;
bytecode alone is not enough).

**This engine's format ("DPSV", version 3)** goes in the same file after
the scripts' header: objects by id (tables, arrays, closures named by their
prototype's path, natives, classes, instances, threads, weak references),
then contents, then the reset phase, then `"END!"`. Strings that start with
the old save folder are rewritten on load. Version 3 adds the pixels of
screen captures, predicted as in LOCO-I (median of left, top, top-left;
red and blue taken relative to green) and compressed with zstd, which keeps
a capture at 0.6–0.8 MB instead of about 1.5 MB with zstd alone.

## Rendering

- The original shaders are precompiled Direct3D bytecode (`shader/*.cso` in
  `system.npk`, model 4.0), chosen by the engine from the sprite's blend mode
  and options, never named by the scripts. This project disassembled them to
  read their formulas and **rewrote** each effect in GLSL; no shader is
  copied.
- **Blend modes**: 0 DISABLE (blending off: used only to draw character
  stencils into their mask), 1 NORMAL, 2 ADD, 3 SUB, 4 MULTIPLE, 5 SCREEN,
  and 6–20 the usual layer modes (OVERLAY, COLOR_DODGE, LINEAR_DODGE,
  COLOR_BURN, LINEAR_BURN, SOFT_LIGHT, HARD_LIGHT, VIVID_LIGHT,
  LINEAR_LIGHT, PIN_LIGHT, HARD_MIX, DARKEN, LIGHTEN, DIFFERENCE, EXCLUSION),
  which read a copy of the screen. Two differ from the textbook formulas:
  soft light uses powers (`d^(2(1−s))` or `d^(1/(2s))`) and hard mix is
  0 or 1 on `d + s < 1`.
- **Surfaces** (`SQSpriteRenderTarget`): sprites attached to a surface are
  drawn into it instead of the screen; the surface is then drawn with its
  own fade, colour and blend mode, so a group fades as one. Every character
  on screen goes through surfaces.
- **Masks** (`SQSpriteMask`) multiply a sprite's RGBA by a picture at the
  same screen position; **stencils** take only the mask's alpha and keep
  the sprite's colour; **colour masks** are plain rectangles. `suf://name`
  reuses the texture of a named surface or capture; `setUVOffset` shifts a
  texture (how it repeats at the edges was not read: this engine clamps).
- **Picture filters** apply to a sprite's own picture before it is drawn:
  shading (`setShadingPower`, a Gaussian blur with four levels), ripple,
  negative / monochrome / sepia tones, afterimage (`setBlur`: copies of the
  sprite at its past positions) and an HSV filter (hue in turns, saturation
  clamped, brightness added, glow). Lens, screen-door, radial and
  directional blurs, levels and colour balance exist but no script of this
  game reaches them.
- **3D camera for sprites** (`SQCamera`, `SQSprite.setCamera`): sprites live
  in a frame centred on the screen, y up, in pixels. The scripts' camera sits
  at z = −1000 with a 32.13° field of view, so a layer of priority p is
  enlarged by 1000 / (1000 − p) around the screen's centre: the effect is a
  parallax between layers.

## Animation curves ("tempo")

A table of 61 functions in the executable, all `src + (dst − src) × g(t)`
with `t` = elapsed / duration: 0 linear; 1–12 powers; then four families of
twelve in the same order as 1–12 (in, out, in-out…, where "out" is
`1 − g(1 − t)`): 13–24 "back" (`t^k((s + 1)t − s)` with s = 0.8633249,
1.7015402, 2.5544622), 25–36 elastic, 37–48 bounce, 49–60 sine. The
rewritten curves match an emulation of the original code to within 1e-6.

## Text

- Typing speed `s` from 0 (instant) to 1 (slowest); the scripts pass the
  setting (0–1000, 550 by default) × 0.001. The shortest and longest times
  are in **seconds**, stored as a rate `r = 255 / (60 t)`; the rate used is
  `r_slow + (r_fast − r_slow)(1 − s)⁴`.
- Each character k of a printed line starts at `−48 k` and rises with the
  line's timer, so about five characters fade in at once and a line takes
  `16 × (255 + 48 (n − 1)) / r` ms. With a "typing threshold" (some text
  boxes, the backlog) a character appears at once instead of fading.
- With "sync text to voice", the scripts set the longest time from the
  voice's remaining time and the text's length, so the typing ends with the
  voice.

## Sound and movies

- Music, voices and effects are Ogg Vorbis; voices are given by `<voice>`
  tags in the text of each line.
- Movies are WMV in ASF: video WMV2, WMV3 or VC-1 at 1024 × 576, sound WMA v2
  or WMA Pro, some without sound. FFmpeg decodes all of them with LGPL
  decoders only. With FFmpeg's frame-threaded decoding, WMV3 frames come out
  stamped up to about 0.4 s late: decode on one thread.

## Not used by this game

The 3D scene classes (`SQScene`, models, lights, bones), physics, particles,
3D sound, per-character text effects, sound echo and reverb, and the
"tips" and "preview" screens of the framework are present in the
executable or the scripts but never reached by the game. A dynamic count of
the effects used, during automatic playthroughs, and a static count over all
scene scripts back this up ([reconstruction.md](reconstruction.md)).
