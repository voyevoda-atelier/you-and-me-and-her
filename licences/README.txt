Third-party software in the Diesel engine (YOU and ME and HER port)
====================================================================

The Android app (libmain.so and libSDL3.so) contains the libraries below.
The same texts are in the APK, under assets/licences/. The desktop build
links the same libraries (FFmpeg built the same way, the others from the
system or Homebrew).

Library        Version  Licence                       File
-------------  -------  ----------------------------  ---------------------
FFmpeg         9.1      LGPL 2.1 or later             ffmpeg-LGPL-2.1.txt
SDL            3.4.10   zlib                          sdl3.txt
FreeType       2.14.3   FreeType Licence (FTL)        freetype.txt
libpng         1.6.58   libpng / PNG Reference        libpng.txt
libwebp        1.6.0    BSD 3-clause                  libwebp.txt
zstd           1.5.7    BSD 3-clause                  zstd.txt
brotli         1.2.0    MIT                           brotli.txt
zlib           1.3.2    zlib                          zlib.txt
bzip2          1.0.8    bzip2 (BSD-style)             bzip2.txt
liblzma (xz)   5.8.3    0BSD / public domain          liblzma.txt
Squirrel       2.2.4    zlib-style                    squirrel.txt
tiny-AES-c     -        The Unlicense                 tiny-aes.txt

Squirrel 2.2.4 stable is altered for this engine: every change is marked
"diesel-port" in third_party/squirrel/ (32-bit script integers on 64-bit
systems, SQ_OBJECT_RAWINIT, recent clang, root table fallback, errors of
script threads reported).

FreeType and zstd are dual-licensed; they are used here under the FreeType
Licence and the BSD licence respectively.

FFmpeg
------
FFmpeg is linked statically. It is the official FFmpeg 9.1 release
(https://ffmpeg.org/releases/ffmpeg-9.1.tar.xz, with its signature
ffmpeg-9.1.tar.xz.asc), unmodified, built by android/build-ffmpeg.sh with:

  --disable-everything --disable-programs --disable-doc
  --disable-network --disable-avdevice --disable-avfilter
  --enable-avcodec --enable-avformat --enable-avutil --enable-swscale
  --enable-swresample
  --enable-decoder=wmv1,wmv2,wmv3,vc1,wmav1,wmav2,wmapro,vorbis
  --enable-demuxer=asf,ogg --enable-parser=vc1,vorbis
  --enable-static --disable-shared --enable-pic --disable-debug
  --disable-autodetect
  (Android: --target-os=android --arch=aarch64 --enable-cross-compile,
   NDK r28 clang for API 29; macOS: --arch=arm64 --cc=clang)

The resulting configuration is "LGPL version 2.1 or later" (no GPL, no
version3, no nonfree part; the script checks it). The engine's full source
is published with the app, so anyone can rebuild it against another FFmpeg
(LGPL 2.1, section 6).
