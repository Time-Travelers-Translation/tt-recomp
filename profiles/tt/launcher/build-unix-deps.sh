#!/usr/bin/env bash
# Builds the prebuilt dependencies a Linux or macOS payload carries, so the player's machine needs no development
# packages for them:
#   SDL3 3.4.10 as a static library + CMake package (X11, Wayland, ALSA, PulseAudio, PipeWire are loaded at run time,
#     so only this build machine needs their headers)
#   FFmpeg 7.1 as shared libraries (macOS only; install names @rpath/..., LGPL v3, no programs, no network). Linux
#     payloads use the BtbN LGPL shared build instead.
#
#   build-unix-deps.sh --sdl3 <SDL3-3.4.10.tar.gz> --prefix <dir for SDL3>
#                      [--ffmpeg-source <ffmpeg 7.1 source archive> --ffmpeg-prefix <dir for FFmpeg>]
#                      [--arch x86_64|arm64|aarch64] [--build-dir <dir>]
set -euo pipefail

sdl3="" prefix="" ffmpeg_source="" ffmpeg_prefix="" arch="" build_dir=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --sdl3) sdl3=$2; shift 2 ;;
    --prefix) prefix=$2; shift 2 ;;
    --ffmpeg-source) ffmpeg_source=$2; shift 2 ;;
    --ffmpeg-prefix) ffmpeg_prefix=$2; shift 2 ;;
    --arch) arch=$2; shift 2 ;;
    --build-dir) build_dir=$2; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
[[ -n "$sdl3" && -n "$prefix" ]] || { echo "usage: see $0" >&2; exit 2; }
mkdir -p "$prefix"
prefix=$(cd "$prefix" && pwd)
build_dir=${build_dir:-$(mktemp -d)}
mkdir -p "$build_dir"
jobs=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)

osx_args=()
if [[ "$(uname -s)" == Darwin ]]; then
  arch=${arch:-$(uname -m)}
  export MACOSX_DEPLOYMENT_TARGET=${MACOSX_DEPLOYMENT_TARGET:-11.0}
  osx_args=(-DCMAKE_OSX_ARCHITECTURES="$arch" -DCMAKE_OSX_DEPLOYMENT_TARGET="$MACOSX_DEPLOYMENT_TARGET")
fi

# ---- SDL3 ------------------------------------------------------------------------------------------------------------
rm -rf "$build_dir/sdl3-src" "$build_dir/sdl3-build"
mkdir -p "$build_dir/sdl3-src"
tar -xzf "$sdl3" -C "$build_dir/sdl3-src" --strip-components=1
cmake -G Ninja -S "$build_dir/sdl3-src" -B "$build_dir/sdl3-build" \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
  -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST_LIBRARY=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF \
  -DSDL_CAMERA=OFF -DSDL_GPU=OFF ${osx_args[@]+"${osx_args[@]}"}
cmake --build "$build_dir/sdl3-build" --parallel "$jobs"
cmake --install "$build_dir/sdl3-build"
test -f "$prefix/lib/cmake/SDL3/SDL3Config.cmake" || { echo "error: SDL3 installed no CMake package" >&2; exit 1; }

# ---- FFmpeg (macOS) --------------------------------------------------------------------------------------------------
if [[ -n "$ffmpeg_source" ]]; then
  [[ -n "$ffmpeg_prefix" ]] || { echo "error: --ffmpeg-source needs --ffmpeg-prefix" >&2; exit 2; }
  mkdir -p "$ffmpeg_prefix"
  ffmpeg_prefix=$(cd "$ffmpeg_prefix" && pwd)
  rm -rf "$build_dir/ffmpeg-src"
  mkdir -p "$build_dir/ffmpeg-src"
  tar -xf "$ffmpeg_source" -C "$build_dir/ffmpeg-src" --strip-components=1
  cross=()
  cc="cc"
  if [[ "$(uname -s)" == Darwin ]]; then
    cc="clang -arch $arch"
    [[ "$arch" != "$(uname -m)" ]] && cross=(--enable-cross-compile --target-os=darwin --arch="$arch")
  fi
  asm=()
  if [[ "$arch" == x86_64 ]] && ! command -v nasm >/dev/null; then asm=(--disable-x86asm); fi
  (
    cd "$build_dir/ffmpeg-src"
    ./configure --prefix="$ffmpeg_prefix" --cc="$cc" ${cross[@]+"${cross[@]}"} ${asm[@]+"${asm[@]}"} \
      --enable-shared --disable-static --enable-version3 --install-name-dir='@rpath' \
      --disable-programs --disable-doc --disable-network --disable-autodetect --disable-avdevice --disable-avfilter \
      --disable-debug
    make -j"$jobs"
    make install
  )
  test -f "$ffmpeg_prefix/include/libavcodec/avcodec.h" || { echo "error: FFmpeg installed no headers" >&2; exit 1; }
  cp "$build_dir/ffmpeg-src/COPYING.LGPLv3" "$ffmpeg_prefix/COPYING.LGPLv3"
  rm -rf "$ffmpeg_prefix/share" "$ffmpeg_prefix/lib/pkgconfig"
fi

rm -rf "$prefix/share/doc" "$prefix/share/man" "$prefix/lib/pkgconfig"
echo "Prebuilt dependencies in $prefix${ffmpeg_prefix:+ and $ffmpeg_prefix}"
