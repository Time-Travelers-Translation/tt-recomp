#!/usr/bin/env bash
# Prints PACKAGE_VERSION=<x.y.z> for $GITHUB_ENV: the dispatched version (PACKAGE_VERSION_INPUT), else a v<x.y.z> tag
# (TAG_NAME), else the setup project's <Version>.
set -euo pipefail
project="$(cd "$(dirname "$0")" && pwd)/TtRecomp.Setup/TtRecomp.Setup.csproj"
version=${PACKAGE_VERSION_INPUT:-}
if [[ -z "$version" && "${TAG_NAME:-}" =~ ^v[0-9] ]]; then version=${TAG_NAME#v}; fi
if [[ -z "$version" ]]; then version=$(sed -nE 's/.*<Version>([^<]+)<\/Version>.*/\1/p' "$project" | head -n 1); fi
version=${version#v}
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo "error: package version must be x.y.z, got '$version'" >&2; exit 1; }
echo "PACKAGE_VERSION=$version"
