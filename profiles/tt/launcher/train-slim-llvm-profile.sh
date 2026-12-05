#!/usr/bin/env bash
# Trains the PGO profile of the slim LLVM: compiles what a player's machine compiles besides the game code (the
# PSPRecomp framework, the psp_recomp generator, the TT host and SDL3) with the instrumented compiler, then merges the
# .profraw files. No game code is involved: profiles/tt/generated/ stays empty here.
#
# Like the One Piece Unlimited Cruise training (archives only), it links no executable against the prebuilt Dawn
# package: that package needs glibc 2.38 and GCC 13's libstdc++ to link (__isoc23_strtol,
# std::string::_M_replace_cold), and the training runs on Ubuntu 22.04 (glibc 2.35, GCC 12) so that the release
# builds' clang 14 can merge and read the profile. The TT host is compiled in full: every object of tt_profile_tests
# (all host sources) and tt_gpu_probe is built, and only their final Dawn link is skipped.
#
#   train-slim-llvm-profile.sh --archive <slim-llvm-instrumented.tar.xz> --profile-dir <dir> --arch x86_64|aarch64
#                              --profdata <llvm-profdata> --output <file.profdata>
set -euo pipefail

archive="" profile_dir="" arch="" profdata="llvm-profdata" output=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --archive) archive=$2; shift 2 ;;
    --profile-dir) profile_dir=$2; shift 2 ;;
    --arch) arch=$2; shift 2 ;;
    --profdata) profdata=$2; shift 2 ;;
    --output) output=$2; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
[[ -n "$archive" && -n "$profile_dir" && -n "$arch" && -n "$output" ]] || { echo "usage: see $0" >&2; exit 2; }

repo=$(cd "$(dirname "$0")/../../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
tar -C "$work" -xJf "$archive"
toolchain=$(find "$work" -mindepth 1 -maxdepth 1 -type d | head -n 1)
mkdir -p "$profile_dir" "$(dirname "$output")"
export LLVM_PROFILE_FILE="$(cd "$profile_dir" && pwd)/train-%m-%p.profraw"

# The build a player's setup runs, minus the generated units (TT_HAVE_CORPUS is off without them).
cmake -G Ninja -S "$repo" -B "$work/tt" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER="$toolchain/bin/clang" -DCMAKE_CXX_COMPILER="$toolchain/bin/clang++" \
  -DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld -DCMAKE_SHARED_LINKER_FLAGS=-fuse-ld=lld \
  -DPSPRECOMP_PROFILE=tt -DPSPRECOMP_BUILD_TESTS=ON -DPSPRECOMP_BUILD_PROFILE_TESTS=ON
# Executables and archives that do not link Dawn (the archives go through llvm-ar, not the linker).
cmake --build "$work/tt" --parallel "$(nproc)" --target psp_recomp psprecomp_tests tt_imgui SDL3-static
# The objects of the two executables that link Dawn, without the link.
mapfile -t dawn_objects < <(ninja -C "$work/tt" -t targets all |
  sed -n -E 's#^(([^:]*/)?CMakeFiles/(tt_profile_tests|tt_gpu_probe)\.dir/[^:]*\.o(bj)?): .*#\1#p')
[[ ${#dawn_objects[@]} -gt 0 ]] || { echo "error: no objects of tt_profile_tests or tt_gpu_probe in the build" >&2; exit 1; }
ninja -C "$work/tt" -j "$(nproc)" "${dawn_objects[@]}"

count=$(find "$profile_dir" -name '*.profraw' | wc -l)
[[ "$count" -gt 0 ]] || { echo "error: training wrote no .profraw files" >&2; exit 1; }
"$profdata" merge -output="$output" "$profile_dir"/*.profraw
echo "Merged $count profiles into $output ($(du -h "$output" | cut -f1)) for $arch"
