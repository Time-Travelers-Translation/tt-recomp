#!/usr/bin/env bash
# Builds the macOS setup: one universal app ("Time Travelers Recompilation Setup.app") with a payload per architecture,
# as an installer package (tt-recomp-setup.pkg, installs the app into /Applications) and as one self-extracting shell
# file (tt-recomp-setup-macos.run). Opening the app runs the setup in Terminal; the setup uses the payload of the
# architecture it runs as.
#
#   build-macos-setup.sh --setup-arm64 <binary> --setup-x86_64 <binary> --payload-arm64 <payload.tar.br>
#                        --payload-x86_64 <payload.tar.br> --version <x.y.z> --pkg <out.pkg> --run <out.run>
set -euo pipefail

setup_arm64="" setup_x86_64="" payload_arm64="" payload_x86_64="" version="" pkg="" run=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --setup-arm64) setup_arm64=$2; shift 2 ;;
    --setup-x86_64) setup_x86_64=$2; shift 2 ;;
    --payload-arm64) payload_arm64=$2; shift 2 ;;
    --payload-x86_64) payload_x86_64=$2; shift 2 ;;
    --version) version=$2; shift 2 ;;
    --pkg) pkg=$2; shift 2 ;;
    --run) run=$2; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
for required in setup_arm64 setup_x86_64 payload_arm64 payload_x86_64 version pkg run; do
  [[ -n "${!required}" ]] || { echo "error: missing --${required//_/-}" >&2; exit 2; }
done

app_name="Time Travelers Recompilation Setup"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
app="$work/root/Applications/$app_name.app"
contents="$app/Contents"
mkdir -p "$contents/MacOS" "$contents/Resources"

lipo -create "$setup_arm64" "$setup_x86_64" -output "$contents/Resources/tt-recomp-setup"
chmod +x "$contents/Resources/tt-recomp-setup"
codesign --force --sign - "$contents/Resources/tt-recomp-setup"
cp "$payload_arm64" "$contents/Resources/payload-arm64.tar.br"
cp "$payload_x86_64" "$contents/Resources/payload-x86_64.tar.br"

# The app's executable opens Terminal on a small command file that runs the setup.
cat > "$contents/Resources/setup.command" <<'EOF'
#!/bin/bash
here=$(cd "$(dirname "$0")" && pwd)
"$here/tt-recomp-setup" "$@"
status=$?
echo
read -r -p "Press Enter to close this window. " _
exit $status
EOF
chmod +x "$contents/Resources/setup.command"
cat > "$contents/MacOS/tt-recomp-setup-app" <<'EOF'
#!/bin/bash
here=$(cd "$(dirname "$0")/../Resources" && pwd)
exec open -a Terminal "$here/setup.command"
EOF
chmod +x "$contents/MacOS/tt-recomp-setup-app"

cat > "$contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleName</key><string>$app_name</string>
  <key>CFBundleDisplayName</key><string>$app_name</string>
  <key>CFBundleIdentifier</key><string>io.github.tt-recomp.setup</string>
  <key>CFBundleVersion</key><string>$version</string>
  <key>CFBundleShortVersionString</key><string>$version</string>
  <key>CFBundleExecutable</key><string>tt-recomp-setup-app</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>LSMinimumSystemVersion</key><string>11.0</string>
  <key>LSApplicationCategoryType</key><string>public.app-category.games</string>
</dict>
</plist>
EOF

mkdir -p "$(dirname "$pkg")" "$(dirname "$run")"
pkgbuild --root "$work/root" --identifier io.github.tt-recomp.setup --version "$version" --install-location / "$pkg"
ls -l "$pkg"

# The .run: a shell header, then an uncompressed tar of the app's Resources (the payloads are compressed already).
# It unpacks once per version into Application Support and runs the setup there.
tar -C "$contents/Resources" -cf "$work/resources.tar" .
cat > "$run" <<EOF
#!/bin/bash
# Time Travelers: Recompilation setup $version for macOS (arm64 and x86_64).
set -euo pipefail
version="$version"
if [[ "\${1:-}" == --version ]]; then echo "tt-recomp-setup \$version"; exit 0; fi
target="\$HOME/Library/Application Support/Time Travelers Recompilation/Setup/\$version"
if [[ ! -x "\$target/tt-recomp-setup" ]]; then
  mkdir -p "\$target"
  line=\$(awk '/^__TT_SETUP_ARCHIVE__\$/ { print NR + 1; exit 0 }' "\$0")
  tail -n +"\$line" "\$0" | tar -x -C "\$target"
fi
exec "\$target/tt-recomp-setup" "\$@"
__TT_SETUP_ARCHIVE__
EOF
cat "$work/resources.tar" >> "$run"
chmod +x "$run"
ls -l "$run"
