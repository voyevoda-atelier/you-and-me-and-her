#!/bin/sh
# Builds the small FFmpeg the engine needs, under the LGPL (no GPL or
# non-free part), as static libraries:
#   video  WMV2, WMV3, VC-1 (dx.npk)     audio  WMA v1/v2, WMA Pro, Vorbis
#   formats  ASF, Ogg                    plus libswscale and libswresample
# Nothing is read from disk or the network by FFmpeg itself: the engine feeds
# it through its own I/O (no protocol, no device, no filter).
#
#   build-ffmpeg.sh <ffmpeg source folder> android-arm64 [prefix]
#   build-ffmpeg.sh <ffmpeg source folder> macos-arm64   [prefix]
#
# android-arm64 needs ANDROID_NDK (NDK r28) and writes into
# android/deps/arm64-v8a by default (where CMake looks); macos-arm64 writes
# into build-ffmpeg-macos/, which the desktop CMake build picks up by itself
# (DIESEL_FFMPEG_PREFIX). If you build into another prefix and move it, fix
# the prefix= line of its lib/pkgconfig/*.pc files.
#
# Tested with FFmpeg 9.1 (current, used for builds) and 3.3.9 (oldest the
# engine still compiles with, see src/ffcompat.h). The configure line is the
# same for both; the h263 decoder comes in by itself (WMV1/2 need it).
#
# Licence: the result is LGPL 2.1 or later (configure checks it with
# --enable-version3 off, --enable-gpl off, --enable-nonfree off). The engine is
# published with its full source, which lets anyone relink it against another
# FFmpeg, as LGPL 2.1 section 6 asks for static linking; keep FFmpeg's
# COPYING.LGPLv2.1 and the exact source used next to any binary release.
set -e
src=${1:?usage: $0 <ffmpeg source> android-arm64|macos-arm64 [prefix]}
target=${2:?usage: $0 <ffmpeg source> android-arm64|macos-arm64 [prefix]}
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$src" && pwd)

common="--disable-everything --disable-programs --disable-doc
  --disable-network --disable-avdevice --disable-avfilter
  --enable-avcodec --enable-avformat --enable-avutil --enable-swscale --enable-swresample
  --enable-decoder=wmv1,wmv2,wmv3,vc1,wmav1,wmav2,wmapro,vorbis
  --enable-demuxer=asf,ogg --enable-parser=vc1,vorbis
  --enable-static --disable-shared --enable-pic --disable-debug"

case $target in
android-arm64)
    : "${ANDROID_NDK:?set ANDROID_NDK (NDK r28)}"
    prefix=${3:-$here/deps/arm64-v8a}
    tc=$(ls -d "$ANDROID_NDK"/toolchains/llvm/prebuilt/*/bin | head -1)
    api=29
    extra="--target-os=android --arch=aarch64 --enable-cross-compile
      --cc=$tc/aarch64-linux-android$api-clang --cxx=$tc/aarch64-linux-android$api-clang++
      --ar=$tc/llvm-ar --ranlib=$tc/llvm-ranlib --nm=$tc/llvm-nm --strip=$tc/llvm-strip"
    ;;
macos-arm64)
    prefix=${3:-$here/../build-ffmpeg-macos}
    extra="--arch=arm64 --cc=clang"
    ;;
*)
    echo "unknown target $target" >&2
    exit 2
    ;;
esac

build=$(mktemp -d "${TMPDIR:-/tmp}/ffmpeg-build.XXXXXX")
cd "$build"
# Older releases (before 3.4) have no --disable-autodetect. (Asked from the
# build folder: even --help leaves an ffbuild/ folder where it runs.)
"$src/configure" --help | grep -q -- --disable-autodetect && common="$common --disable-autodetect"
# shellcheck disable=SC2086
"$src/configure" --prefix="$prefix" $common $extra
grep -q 'FFMPEG_LICENSE "LGPL version 2.1 or later"' config.h || {
    echo "not an LGPL 2.1 configuration:" >&2
    grep FFMPEG_LICENSE config.h >&2
    exit 1
}
make -j"$(sysctl -n hw.ncpu 2>/dev/null || nproc)"
make install
cp "$src/COPYING.LGPLv2.1" "$prefix/FFMPEG-COPYING.LGPLv2.1"
echo "FFmpeg ($target) installed in $prefix"
grep FFMPEG_LICENSE config.h
