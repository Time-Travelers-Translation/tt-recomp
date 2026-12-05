#!/usr/bin/env bash
# Builds tt-recomp-setup-<arch>.AppImage: the Native AOT setup and its payload (stage-unix-payload.sh) in one AppImage.
# Started without a terminal it opens one (the setup asks for the disc image there).
#
#   build-appimage.sh --setup <tt-recomp-setup> --payload <payload.tar.br> --arch x86_64|aarch64 --output <file>
#                     [--appimagetool <path>] [--runtime <type2 runtime>]
set -euo pipefail

setup="" payload="" arch="" output="" appimagetool="" runtime=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --setup) setup=$2; shift 2 ;;
    --payload) payload=$2; shift 2 ;;
    --arch) arch=$2; shift 2 ;;
    --output) output=$2; shift 2 ;;
    --appimagetool) appimagetool=$2; shift 2 ;;
    --runtime) runtime=$2; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
[[ -n "$setup" && -n "$payload" && -n "$arch" && -n "$output" ]] || { echo "usage: see $0" >&2; exit 2; }

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
appdir="$work/TtRecompSetup.AppDir"
mkdir -p "$appdir/usr/bin"
cp "$setup" "$appdir/usr/bin/tt-recomp-setup"
chmod +x "$appdir/usr/bin/tt-recomp-setup"
cp "$payload" "$appdir/usr/bin/payload.tar.br"

cat > "$appdir/AppRun" <<'EOF'
#!/bin/sh
# Runs the setup; without a terminal (started from a file manager) it opens one first.
here=$(dirname "$(readlink -f "$0")")
setup="$here/usr/bin/tt-recomp-setup"
if [ $# -eq 0 ] && [ ! -t 0 ] && [ -z "${TT_SETUP_IN_TERMINAL:-}" ]; then
  export TT_SETUP_IN_TERMINAL=1
  self=${APPIMAGE:-$0}
  for terminal in x-terminal-emulator gnome-terminal konsole xfce4-terminal mate-terminal tilix kitty alacritty xterm; do
    command -v "$terminal" >/dev/null 2>&1 || continue
    case "$terminal" in
      gnome-terminal|mate-terminal|tilix) exec "$terminal" -- "$self" ;;
      *) exec "$terminal" -e "$self" ;;
    esac
  done
fi
exec "$setup" "$@"
EOF
chmod +x "$appdir/AppRun"

cat > "$appdir/tt-recomp-setup.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Name=Time Travelers: Recompilation Setup
Exec=tt-recomp-setup
Icon=tt-recomp-setup
Terminal=true
Categories=Game;
EOF

# appimagetool needs an icon; the setup carries no game artwork, so this is a plain generated square.
python3 - "$appdir/tt-recomp-setup.png" <<'EOF'
import struct, sys, zlib
size = 256
row = b"\x00" + bytes((0x24, 0x3b, 0x6b)) * size
data = zlib.compress(row * size, 9)
def chunk(kind, body):
    return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body) & 0xffffffff)
png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 2, 0, 0, 0)) + chunk(b"IDAT", data) + chunk(b"IEND", b"")
open(sys.argv[1], "wb").write(png)
EOF
cp "$appdir/tt-recomp-setup.png" "$appdir/.DirIcon"

fetch() {
  curl -fsSL --retry 5 --retry-all-errors --retry-delay 5 "$1" -o "$2.part"
  [[ "$(head -c 4 "$2.part" | od -An -tx1 | tr -d ' \n')" == 7f454c46 ]] || { echo "error: $1 is not an ELF file" >&2; exit 1; }
  mv "$2.part" "$2"
  chmod +x "$2"
}
if [[ -z "$appimagetool" ]]; then
  appimagetool="$work/appimagetool"
  fetch "https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-$arch.AppImage" "$appimagetool"
fi
if [[ -z "$runtime" ]]; then
  runtime="$work/runtime"
  fetch "https://github.com/AppImage/type2-runtime/releases/download/continuous/runtime-$arch" "$runtime"
fi

mkdir -p "$(dirname "$output")"
ARCH="$arch" APPIMAGE_EXTRACT_AND_RUN=1 "$appimagetool" --no-appstream --runtime-file "$runtime" "$appdir" "$output"
ls -l "$output"
