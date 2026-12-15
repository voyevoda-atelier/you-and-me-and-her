cmake_minimum_required(VERSION 3.22)
project(diesel_port CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Squirrel 2.2.4 (zlib licence), 32-bit script integers on 64-bit hosts.
file(GLOB SQ_SRC third_party/squirrel/squirrel/*.cpp third_party/squirrel/sqstdlib/*.cpp)
add_library(squirrel STATIC ${SQ_SRC})
target_include_directories(squirrel PUBLIC third_party/squirrel/include)
target_compile_options(squirrel PRIVATE -w)

# tiny-AES-c (public domain), AES-256 CBC only.
add_library(tinyaes STATIC third_party/tiny-aes/aes.c)
target_include_directories(tinyaes PUBLIC third_party/tiny-aes)
target_compile_definitions(tinyaes PUBLIC AES256=1 CBC=1 ECB=0 CTR=0)

add_library(diesel_core STATIC src/npk.cpp src/script.cpp src/bind.cpp src/action.cpp
            src/natives_core.cpp src/natives_sprite.cpp src/natives_camera.cpp src/natives_text.cpp src/sprite.cpp
            src/input.cpp src/touch_mouse.cpp src/font.cpp src/natives_sound.cpp src/audio.cpp src/natives_save.cpp src/video.cpp)
target_include_directories(diesel_core PUBLIC src)
# The save serializer works on Squirrel internals (VM, closures, classes).
target_include_directories(diesel_core PRIVATE third_party/squirrel/squirrel)

if(ANDROID)
  # Android (arm64-v8a): static libraries gathered by android/prepare-deps.sh,
  # SDL3 built from source (DIESEL_SDL3_SOURCE), GLES 3.0. The player is
  # libmain.so, loaded by SDLActivity next to libSDL3.so.
  set(DIESEL_DEPS "${CMAKE_CURRENT_SOURCE_DIR}/android/deps/${ANDROID_ABI}" CACHE PATH
      "include/ and lib/ with FFmpeg, FreeType, libpng, libwebp, zstd and their dependencies")
  set(DIESEL_SDL3_SOURCE "" CACHE PATH "SDL 3 source tree")
  if(NOT EXISTS "${DIESEL_DEPS}/lib/libavcodec.a")
    message(FATAL_ERROR "no libraries in ${DIESEL_DEPS}: run android/prepare-deps.sh")
  endif()
  if(NOT EXISTS "${DIESEL_SDL3_SOURCE}/CMakeLists.txt")
    message(FATAL_ERROR "DIESEL_SDL3_SOURCE (${DIESEL_SDL3_SOURCE}) is not an SDL 3 source tree")
  endif()
  # Order matters for static linking: users before what they use.
  set(DEP_LIBS avformat avcodec swscale swresample avutil freetype png16 brotlidec brotlicommon
      webp sharpyuv zstd lzma bz2 z)
  set(DEP_PATHS)
  foreach(l ${DEP_LIBS})
    list(APPEND DEP_PATHS "${DIESEL_DEPS}/lib/lib${l}.a")
  endforeach()
  target_include_directories(diesel_core PUBLIC "${DIESEL_DEPS}/include")
  target_link_libraries(diesel_core PUBLIC squirrel tinyaes ${DEP_PATHS} log android m dl)

  set(SDL_SHARED ON CACHE BOOL "" FORCE)
  set(SDL_STATIC OFF CACHE BOOL "" FORCE)
  set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
  set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
  add_subdirectory("${DIESEL_SDL3_SOURCE}" sdl3 EXCLUDE_FROM_ALL)

  add_library(main SHARED src/main_sdl.cpp src/render_gl.cpp)
  target_link_libraries(main PRIVATE diesel_core SDL3::SDL3-shared GLESv3 EGL)
  target_link_options(main PRIVATE "-Wl,--exclude-libs,ALL")
  return()
endif()

find_package(PkgConfig REQUIRED)
# FFmpeg: the small LGPL build of android/build-ffmpeg.sh (macos-arm64) when it
# is there, else whatever pkg-config finds (Homebrew's is GPL: fine for tests,
# not for a published build).
set(DIESEL_FFMPEG_PREFIX "${CMAKE_CURRENT_SOURCE_DIR}/build-ffmpeg-macos" CACHE PATH
    "FFmpeg built by android/build-ffmpeg.sh for this machine")
if(EXISTS "${DIESEL_FFMPEG_PREFIX}/lib/pkgconfig/libavcodec.pc")
  set(ENV{PKG_CONFIG_PATH} "${DIESEL_FFMPEG_PREFIX}/lib/pkgconfig:$ENV{PKG_CONFIG_PATH}")
  message(STATUS "FFmpeg from ${DIESEL_FFMPEG_PREFIX}")
endif()
pkg_check_modules(ZSTD REQUIRED IMPORTED_TARGET libzstd)

pkg_check_modules(PNG REQUIRED IMPORTED_TARGET libpng)
pkg_check_modules(WEBP REQUIRED IMPORTED_TARGET libwebp)
pkg_check_modules(FREETYPE REQUIRED IMPORTED_TARGET freetype2)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libswresample libswscale libavutil)
message(STATUS "FFmpeg ${FFMPEG_libavcodec_VERSION} (libavcodec), ${FFMPEG_LINK_LIBRARIES}")
target_link_libraries(diesel_core PUBLIC squirrel tinyaes PkgConfig::ZSTD PkgConfig::PNG
                      PkgConfig::WEBP PkgConfig::FREETYPE PkgConfig::FFMPEG)

add_executable(diesel-cli src/main_cli.cpp src/render_stub.cpp)
target_link_libraries(diesel-cli PRIVATE diesel_core)

# Desktop player: SDL3 window, OpenGL 3.3 core.
pkg_check_modules(SDL3 IMPORTED_TARGET sdl3)
if(SDL3_FOUND)
  find_package(OpenGL REQUIRED)
  add_executable(diesel src/main_sdl.cpp src/render_gl.cpp)
  target_link_libraries(diesel PRIVATE diesel_core PkgConfig::SDL3 OpenGL::GL)
endif()
