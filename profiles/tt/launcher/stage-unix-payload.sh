#!/usr/bin/env bash
# Stages and packs the payload of a Linux or macOS setup (layout: TtRecomp.Setup/Layout.cs, the same as Windows):
#   source/        the PSPRecomp tree (tracked and unignored files, without profiles/tt/launcher and generated/)
#   toolchain/     the slim LLVM (Linux; macOS uses the Command Line Tools' clang)
#   tools/cmake/, tools/ninja/
#   deps/dawn/     the prebuilt Dawn package
#   deps/sdl3/     the prebuilt SDL3 prefix (build-unix-deps.sh)
#   deps/ffmpeg/   FFmpeg 7.1 LGPL shared (Linux: BtbN; macOS: build-unix-deps.sh)
#   gpl-tools/     psp_prxdec, tt_pgd_decrypt (GPL-3.0) and their source
#
#   stage-unix-payload.sh --packer <tt-recomp-setup runnable here> --output <payload.tar.br> --platform linux|macos
#     --arch <arch> --cmake <dir|archive> --ninja <binary|zip> --dawn <dir|archive> --sdl3-prefix <dir>
#     --ffmpeg <dir|archive> --gpl-tools-bin <dir> --pspdecrypt-source <dir> [--toolchain <archive>]
#     [--work <dir>] [--quality 0-11]
set -euo pipefail

packer="" output="" platform="" arch="" cmake_in="" ninja_in="" dawn_in="" sdl3_prefix="" ffmpeg_in=""
gpl_bin="" pspdecrypt="" toolchain_in="" work="" quality=9
while [[ $# -gt 0 ]]; do
  case "$1" in
    --packer) packer=$2; shift 2 ;;
    --output) output=$2; shift 2 ;;
    --platform) platform=$2; shift 2 ;;
    --arch) arch=$2; shift 2 ;;
    --cmake) cmake_in=$2; shift 2 ;;
    --ninja) ninja_in=$2; shift 2 ;;
    --dawn) dawn_in=$2; shift 2 ;;
    --sdl3-prefix) sdl3_prefix=$2; shift 2 ;;
    --ffmpeg) ffmpeg_in=$2; shift 2 ;;
    --gpl-tools-bin) gpl_bin=$2; shift 2 ;;
    --pspdecrypt-source) pspdecrypt=$2; shift 2 ;;
    --toolchain) toolchain_in=$2; shift 2 ;;
    --work) work=$2; shift 2 ;;
    --quality) quality=$2; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
for required in packer output platform arch cmake_in ninja_in dawn_in sdl3_prefix ffmpeg_in gpl_bin pspdecrypt; do
  [[ -n "${!required}" ]] || { echo "error: missing --${required//_in/}" >&2; exit 2; }
done

launcher=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$launcher/../../.." && pwd)
work=${work:-$(mktemp -d)}
stage="$work/payload"
rm -rf "$stage"
mkdir -p "$stage"

# A folder as is, or an archive unpacked; a single top folder is stripped.
expand() {
  local from=$1 to=$2 scratch
  mkdir -p "$(dirname "$to")"
  if [[ -d "$from" ]]; then cp -a "$from" "$to"; return; fi
  scratch=$(mktemp -d "$work/x.XXXXXX")
  case "$from" in
    *.zip) unzip -q "$from" -d "$scratch" ;;
    *) tar -xf "$from" -C "$scratch" ;;
  esac
  local entries=("$scratch"/*)
  if [[ ${#entries[@]} -eq 1 && -d "${entries[0]}" ]]; then mv "${entries[0]}" "$to"; else mv "$scratch" "$to"; fi
  rm -rf "$scratch"
}

echo "Staging the source tree"
count=0
while IFS= read -r relative; do
  [[ "$relative" =~ ^(\.github/|profiles/tt/launcher/|profiles/tt/generated/|out/|build/) ]] && continue
  [[ -f "$repo/$relative" ]] || continue
  mkdir -p "$stage/source/$(dirname "$relative")"
  cp -p "$repo/$relative" "$stage/source/$relative"
  count=$((count + 1))
done < <(git -C "$repo" ls-files -co --exclude-standard)
echo "  $count files"
# The Windows FFmpeg headers in third_party/ are not used here (deps/ffmpeg has its own).
rm -rf "$stage/source/profiles/tt/third_party/ffmpeg"

if [[ -n "$toolchain_in" ]]; then
  echo "Staging the LLVM toolchain"
  expand "$toolchain_in" "$stage/toolchain"
  test -x "$stage/toolchain/bin/clang++" || { echo "error: $toolchain_in has no bin/clang++" >&2; exit 1; }
fi

echo "Staging CMake and Ninja"
expand "$cmake_in" "$stage/tools/cmake"
rm -rf "$stage/tools/cmake/doc" "$stage/tools/cmake/man" "$stage/tools/cmake/share/doc"
for unused in cmake-gui ctest cpack ccmake; do
  rm -f "$stage/tools/cmake/bin/$unused" "$stage/tools/cmake/CMake.app/Contents/bin/$unused"
done
rm -rf "$stage/tools/cmake/CMake.app/Contents/MacOS" "$stage/tools/cmake/CMake.app/Contents/Frameworks" \
  "$stage/tools/cmake/CMake.app/Contents/PlugIns" "$stage/tools/cmake/CMake.app/Contents/doc" \
  "$stage/tools/cmake/CMake.app/Contents/man"
mkdir -p "$stage/tools/ninja"
case "$ninja_in" in
  *.zip) unzip -q "$ninja_in" -d "$stage/tools/ninja" ;;
  *) cp "$ninja_in" "$stage/tools/ninja/ninja" ;;
esac
chmod +x "$stage/tools/ninja/ninja"

echo "Staging Dawn, SDL3 and FFmpeg"
expand "$dawn_in" "$stage/deps/dawn"
cp -a "$sdl3_prefix" "$stage/deps/sdl3"
expand "$ffmpeg_in" "$stage/deps/ffmpeg"
rm -rf "$stage/deps/ffmpeg/bin" "$stage/deps/ffmpeg/doc" "$stage/deps/ffmpeg/share" "$stage/deps/ffmpeg/lib/pkgconfig"
ls "$stage/deps/ffmpeg/lib/"libavcodec.* >/dev/null || { echo "error: $ffmpeg_in has no libavcodec" >&2; exit 1; }

echo "Staging the GPL decryption helpers"
mkdir -p "$stage/gpl-tools/bin" "$stage/gpl-tools/source"
for tool in psp_prxdec tt_pgd_decrypt; do
  cp "$gpl_bin/$tool" "$stage/gpl-tools/bin/$tool"
  chmod +x "$stage/gpl-tools/bin/$tool"
done
cp -a "$launcher/gpl-tools/." "$stage/gpl-tools/source/"
cp -a "$pspdecrypt" "$stage/gpl-tools/source/pspdecrypt"
rm -rf "$stage/gpl-tools/source/pspdecrypt/.git"
cp "$launcher/gpl-tools/LICENSE" "$stage/gpl-tools/LICENSE"

echo "Packing the payload (Brotli quality $quality)"
mkdir -p "$(dirname "$output")"
"$packer" pack-payload "$stage" "$output" --platform "$platform" --arch "$arch" --quality "$quality"
ls -l "$output"
