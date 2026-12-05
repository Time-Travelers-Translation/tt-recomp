#!/usr/bin/env bash
# Downloads one entry of toolchain.lock and checks its SHA-256.
#   fetch-pinned.sh <name> <output file>
# An entry pinned as "-" is not pinned yet: its digest is printed (as a ::notice:: in GitHub Actions), and a slim LLVM
# archive is checked against the SHA256SUMS of its release.
set -euo pipefail

name=${1:?name}
output=${2:?output file}
lock="$(cd "$(dirname "$0")" && pwd)/toolchain.lock"
read -r _ url pin < <(awk -v n="$name" '$1 == n { print; exit }' "$lock") || { echo "error: $name is not in toolchain.lock" >&2; exit 2; }
url=${url//\{repository\}/${GITHUB_REPOSITORY:-}}
mkdir -p "$(dirname "$output")"
curl -fsSL --retry 5 --retry-all-errors --retry-delay 5 "$url" -o "$output.part"
if command -v sha256sum >/dev/null; then digest=$(sha256sum "$output.part" | cut -d' ' -f1); else digest=$(shasum -a 256 "$output.part" | cut -d' ' -f1); fi
if [[ "$pin" != "-" ]]; then
  [[ "$digest" == "$pin" ]] || { echo "error: $name: SHA-256 $digest, pinned $pin" >&2; rm -f "$output.part"; exit 1; }
else
  if [[ "$name" == slim-llvm-* ]]; then
    sums=$(curl -fsSL --retry 5 --retry-all-errors "$(dirname "$url")/SHA256SUMS")
    grep -q "^$digest  $(basename "$url")\$" <<<"$sums" || { echo "error: $name does not match its release's SHA256SUMS" >&2; exit 1; }
  fi
  echo "::notice title=Unpinned download::$name $digest (pin it in profiles/tt/launcher/toolchain.lock)"
fi
mv "$output.part" "$output"
echo "$name -> $output ($digest)"
