#!/usr/bin/env bash
# Fetches the LLVM sources the Linux setups' compiler is built from: llvmorg-22.1.8, the commit llvm-mingw 20260616 (the
# Windows compiler) is built from, so every platform compiles the game with the same clang.
#
#   fetch-llvm-source.sh <dir>
set -euo pipefail

readonly LLVM_TAG=llvmorg-22.1.8
readonly LLVM_COMMIT=ca7933e47d3a3451d81e72ac174dcb5aa28b59d1

dir=${1:?usage: fetch-llvm-source.sh <dir>}
if [[ -d "$dir/.git" ]]; then
  echo "Reusing $dir"
else
  git clone --depth 1 --branch "$LLVM_TAG" --single-branch https://github.com/llvm/llvm-project.git "$dir"
fi
actual=$(git -C "$dir" rev-parse HEAD)
if [[ "$actual" != "$LLVM_COMMIT" ]]; then
  echo "error: $dir is at $actual, expected $LLVM_TAG = $LLVM_COMMIT" >&2
  exit 1
fi
echo "LLVM source: $dir ($LLVM_TAG $LLVM_COMMIT)"
