# Building

Everything was built on a Mac with Apple silicon. Linux should work for the
desktop player (nothing in the code is specific to macOS) but was not tried;
Windows was not tried either.

The engine is C++17 with CMake. It needs:

| Library | Used for | Desktop build | Android build |
|---|---|---|---|
| Squirrel 2.2.4 (patched) | the game's scripts | in `third_party/squirrel` | same |
| tiny-AES-c | archive decryption | in `third_party/tiny-aes` | same |
| zstd | archive and save compression | system (pkg-config) | static, from vcpkg |
| libpng, libwebp | pictures | system | static, from vcpkg |
| FreeType | text | system | static, from vcpkg |
| FFmpeg (avformat, avcodec, swscale, swresample, avutil) | sound and movies | small LGPL build (`android/build-ffmpeg.sh`), or the system's | small LGPL build, static |
| SDL 3 | window, input, sound output | system | built from source, `libSDL3.so` |
| OpenGL 3.3 / OpenGL ES 3.0 | drawing | system | system |

## macOS

Tools used: Apple clang 21, CMake 4.5, pkgconf 3.0 and Homebrew's `sdl3`
(3.4.22 at the last build), `freetype`, `libpng`, `webp`, `zstd`.

```sh
brew install cmake pkgconf sdl3 freetype libpng webp zstd
```

**FFmpeg.** For a build you keep for yourself, Homebrew's `ffmpeg` works
(`brew install ffmpeg`), but it is a GPL build. The build meant for this
project is the small LGPL one made by `android/build-ffmpeg.sh` from the
official source (FFmpeg 9.1, <https://ffmpeg.org/releases/ffmpeg-9.1.tar.xz>,
SHA-256 `1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433`):

```sh
tar -xf ffmpeg-9.1.tar.xz -C /some/work/folder
android/build-ffmpeg.sh /some/work/folder/ffmpeg-9.1 macos-arm64
```

It writes into `build-ffmpeg-macos/`, which CMake then picks up by itself
in place of the system's FFmpeg. The script stops if FFmpeg's `configure`
reports anything other than "LGPL version 2.1 or later". If CMake already
found another FFmpeg in an existing build folder, start from a fresh build
folder (pkg-config results are cached).

**Build:**

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

This makes `build/diesel` (the player) and `build/diesel-cli` (the same
engine without a window: it runs the scripts and logs the engine functions
that are still missing). Running the player: [getting-started.md](getting-started.md#2-on-a-mac).

There is no automated test suite: the engine cannot do anything without the
game's files, which this repository does not have. How the engine was
checked against the game is in [reconstruction.md](reconstruction.md#how-it-was-checked).

## Android

Tools used, all from Google's Android command-line tools except the JDK:

| Tool | Version |
|---|---|
| JDK | 17 (`JAVA_HOME` must point to it) |
| Android SDK platform | 35 (`compileSdk`), `targetSdk` 34, `minSdk` 29 |
| NDK | 28.0.13004108 |
| CMake (from the SDK) | 3.31.1 |
| Gradle (wrapper) / Android Gradle Plugin | 8.10 / 8.7.3 |
| vcpkg | commit `7cc5ff8668babd02224d51af40d32f5e0b07868c` |

`android/local.properties` must contain `sdk.dir=<path of the Android SDK>`
(Gradle writes nothing there by itself), and `ANDROID_NDK` must point to the
NDK for the FFmpeg script.

### 1. SDL 3 source

Download `SDL3-3.4.10.tar.gz` from the official release
<https://github.com/libsdl-org/SDL/releases/tag/release-3.4.10>
(SHA-256 `12b34280415ec8418c864408b93d008a20a6530687ee613d60bfbd20411f2785`)
and extract it so that `third_party/sdl3-src/SDL3-3.4.10/CMakeLists.txt`
exists. Another folder can be given with `-Pdiesel.sdl3=<folder>`. SDL's C
code becomes `libSDL3.so`; its Java part (`SDLActivity`) is compiled into
the app as it is.

### 2. Static libraries

FFmpeg, the small LGPL build:

```sh
export ANDROID_NDK=<path>/ndk/28.0.13004108
android/build-ffmpeg.sh /some/work/folder/ffmpeg-9.1 android-arm64
```

The others (FreeType, libpng, libwebp, zstd and what they use: zlib, bzip2,
liblzma, brotli) come from a vcpkg `packages` folder built for the
`arm64-android` triplet, gathered by:

```sh
android/prepare-deps.sh <vcpkg>/packages
```

Both write into `android/deps/arm64-v8a/{include,lib}`, where CMake looks
(`-Pdiesel.deps=<folder>` to use another one). The vcpkg packages used here
had been built for another project with the same vcpkg commit; a fresh
`vcpkg install freetype libpng libwebp zstd liblzma --triplet arm64-android`
should give the same set but **was not tried from scratch**. The versions
that ended up in the app are listed in [`licences/README.txt`](../licences/README.txt).

### 3. The APK

```sh
cd android
./gradlew --console=plain assembleDebug
```

The APK is `android/app/build/outputs/apk/debug/app-debug.apk` (about
9 MB). It is a debug build with optimised native code, signed with your own
debug key: keep that key (`~/.android/debug.keystore`) if you want to update
the app later without losing its saves. Gradle also copies `licences/` into
the APK, under `assets/licences/`.

Package name: `org.github.diesel.totono`. Only `arm64-v8a` is built.
