#!/usr/bin/env bash
# Publishes files as the GitHub release of a tag (used by toolchain.yml and package.yml). A tag that already has a
# release gets its assets replaced, so a re-run of the workflow repairs a half-finished release.
#
#   publish-release.sh <tag> [--prerelease] [--notes-file <file>] <file>...
# Needs GH_TOKEN and GITHUB_REPOSITORY. Without --notes-file GitHub writes the notes from the commits.
set -euo pipefail

tag=${1:?tag}
shift
extra=()
notes=(--generate-notes)
while [[ $# -gt 0 && "$1" == --* ]]; do
  case "$1" in
    --prerelease) extra+=(--prerelease); shift ;;
    --notes-file) notes=(--notes-file "$2"); shift 2 ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done
[[ $# -gt 0 ]] || { echo "error: no files to publish" >&2; exit 2; }
for file in "$@"; do [[ -s "$file" ]] || { echo "error: $file is missing or empty" >&2; exit 1; }; done

# Decide by the exit status: on a 404 gh api still prints the error body to stdout, so a non-empty result does not mean
# the release exists (run 47564685063 took that body for an id and failed in gh release upload).
if existing=$(gh api "repos/$GITHUB_REPOSITORY/releases/tags/$tag" --jq .id 2>/dev/null); then
  echo "Release $tag exists (id $existing): replacing its assets"
  gh release upload "$tag" "$@" --repo "$GITHUB_REPOSITORY" --clobber
else
  echo "Creating release $tag with $# files"
  gh release create "$tag" "$@" --repo "$GITHUB_REPOSITORY" --title "$tag" --verify-tag "${notes[@]}" ${extra[@]+"${extra[@]}"}
fi
