#!/usr/bin/env bash
# Builds the compiler the Linux setups bundle: clang, lld, llvm-ar and llvm-ranlib for one architecture only, linked as
# ONE multicall binary (bin/llvm; LLVM_TOOL_LLVM_DRIVER_BUILD) that the tool names are symlinks to, with the clang
# resource headers. An official LLVM release carries every back end and links each tool on its own, several times the
# size; the setup is mostly compiler, so this is what keeps it small.
#
#   build-slim-llvm.sh --source <llvm-project> --arch x86_64|aarch64 --output <archive.tar.xz>
#                      [--build-dir <dir>] [--instrumented --profile-dir <dir>] [--profile <file.profdata>]
#
#   --instrumented   IR-instrumented compiler that writes .profraw files into --profile-dir (train-slim-llvm-profile.sh)
#   --profile        build with that merged PGO profile and ThinLTO (the release build)
#
# Host requirements: clang, lld, llvm (llvm-profdata), cmake, ninja, xz.
set -euo pipefail

source_dir="" arch="" output="" build_dir="" instrumented=0 profile_dir="" profile=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --source) source_dir=$2; shift 2 ;;
    --arch) arch=$2; shift 2 ;;
    --output) output=$2; shift 2 ;;
    --build-dir) build_dir=$2; shift 2 ;;
    --instrumented) instrumented=1; shift ;;
    --profile-dir) profile_dir=$2; shift 2 ;;
    --profile) profile=$2; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
[[ -n "$source_dir" && -n "$arch" && -n "$output" ]] || { echo "usage: see the header of $0" >&2; exit 2; }
case "$arch" in
  x86_64) target=X86 ;;
  aarch64) target=AArch64 ;;
  *) echo "unsupported --arch $arch (x86_64 or aarch64)" >&2; exit 2 ;;
esac
if [[ "$instrumented" == 1 && -z "$profile_dir" ]]; then echo "--instrumented needs --profile-dir" >&2; exit 2; fi
source_dir=$(cd "$source_dir" && pwd)
build_dir=${build_dir:-"$PWD/build-slim-llvm-$arch"}
prefix="$build_dir/install"
mkdir -p "$build_dir" "$(dirname "$output")"

options=(
  -G Ninja -S "$source_dir/llvm" -B "$build_dir/obj"
  -DCMAKE_BUILD_TYPE=Release
  -DCMAKE_INSTALL_PREFIX="$prefix"
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DLLVM_USE_LINKER=lld
  -DLLVM_ENABLE_PROJECTS="clang;lld"
  -DLLVM_TARGETS_TO_BUILD="$target"
  -DLLVM_TOOL_LLVM_DRIVER_BUILD=ON
  -DLLVM_DISTRIBUTION_COMPONENTS="llvm-driver;clang;clang-resource-headers;lld;llvm-ar;llvm-ranlib"
  -DLLVM_ENABLE_ASSERTIONS=OFF
  -DLLVM_INCLUDE_TESTS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF -DLLVM_INCLUDE_BENCHMARKS=OFF -DLLVM_INCLUDE_DOCS=OFF
  -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_ZSTD=OFF -DLLVM_ENABLE_LIBXML2=OFF -DLLVM_ENABLE_LIBEDIT=OFF
  -DLLVM_ENABLE_TERMINFO=OFF -DLLVM_ENABLE_BINDINGS=OFF -DLLVM_ENABLE_PLUGINS=OFF
  -DLLVM_STATIC_LINK_CXX_STDLIB=ON
  -DCLANG_DEFAULT_LINKER=lld -DCLANG_PLUGIN_SUPPORT=OFF -DCLANG_ENABLE_ARCMT=OFF -DCLANG_ENABLE_STATIC_ANALYZER=OFF
)
if [[ "$instrumented" == 1 ]]; then
  mkdir -p "$profile_dir"
  options+=(-DLLVM_BUILD_INSTRUMENTED=IR -DLLVM_PROFILE_DATA_DIR="$(cd "$profile_dir" && pwd)")
elif [[ -n "$profile" ]]; then
  options+=(-DLLVM_PROFDATA_FILE="$(cd "$(dirname "$profile")" && pwd)/$(basename "$profile")" -DLLVM_ENABLE_LTO=Thin)
fi

cmake "${options[@]}"
cmake --build "$build_dir/obj" --target install-distribution-stripped

# One archive with a top folder, like the official releases.
name=$(basename "$output" .tar.xz)
stage="$build_dir/$name"
rm -rf "$stage"
cp -a "$prefix" "$stage"
tar -C "$build_dir" -cJf "$output" "$name"
echo "Wrote $output ($(du -h "$output" | cut -f1))"
