#!/bin/sh
# Gathers the static libraries the engine needs for Android (arm64-v8a) into
# android/deps/arm64-v8a/{include,lib}, from a vcpkg "packages" folder built
# for the arm64-android triplet (FreeType, libpng, libwebp, zstd and their own
# dependencies). FFmpeg comes from android/build-ffmpeg.sh (small, LGPL); with
# --with-vcpkg-ffmpeg the vcpkg one is taken too (bigger, check its licence).
#
#   android/prepare-deps.sh <vcpkg>/packages [--with-vcpkg-ffmpeg]
set -e
src=${1:?usage: $0 <vcpkg packages folder>}
here=$(cd "$(dirname "$0")" && pwd)
dst=$here/deps/arm64-v8a
mkdir -p "$dst/include" "$dst/lib"
pkgs="freetype libpng libwebp zstd zlib bzip2 liblzma brotli"
[ "$2" = "--with-vcpkg-ffmpeg" ] && pkgs="ffmpeg $pkgs"
for p in $pkgs; do
    d=$src/${p}_arm64-android
    [ -d "$d" ] || { echo "missing: $d" >&2; exit 1; }
    cp -R "$d/include/." "$dst/include/"
    cp "$d"/lib/*.a "$dst/lib/"
    for f in "$d"/share/*/copyright; do
        [ -f "$f" ] && mkdir -p "$dst/licences" && cp "$f" "$dst/licences/$p.txt"
    done
done
echo "deps ready in $dst"
