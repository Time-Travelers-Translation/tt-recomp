# launcher: setup and launcher

The setup program for **Time Travelers: Recompilation**. A player runs one file; it checks their own Time Travelers
disc image (PSP, Japan, `NPJH50597` v1.04), extracts it, decrypts it, translates and compiles the game on their
machine with a bundled toolchain, installs it, and from then on launches it.

The setup carries no game code and no game data. The release payload is the toolchain, the source tree and the two
decryption helpers only; `self-test` fails the release build if generated game code (`profiles/tt/generated/`) gets
into it.

This setup follows the setups of the One Piece Unlimited Cruise recompilations: one file per platform, a bundled LLVM,
the game compiled on the player's machine, the same three release workflows. Everything specific to that game (its
disc formats, Wii system settings, NAND) is replaced by what the PSP version of Time Travelers needs: a UMD image
reader, the KIRK and PGD decryption, and the `psp_recomp` generator.

## What a player does

**Windows.** Download `tt-recomp-setup.exe` and double-click it. It asks for the disc image (file dialog; ISO, CSO,
ZSO), confirms the install folder (`%LOCALAPPDATA%\Programs\Time Travelers Recompilation`), installs, and offers to
start the game. It adds a desktop and Start menu shortcut to `TTNative.exe`. Running the installed
`setup\tt-recomp-setup.exe` starts the game. Running a newer downloaded setup updates the installation (the disc image
is asked for again; `TTNative.ini` and the saves are kept).

**Linux.** `tt-recomp-setup-x86_64.AppImage` / `-aarch64.AppImage`, same flow in the terminal (opened for you when
started from a file manager). The build needs the system's C/C++ runtime headers (`build-essential`); the compiler is
bundled. The game links against the system's glibc and libstdc++, and the prebuilt Dawn package needs glibc 2.38 and
GCC 13's libstdc++ or newer (Ubuntu 24.04, Debian 13, Fedora 39 or later); on Ubuntu 22.04 linking `TTNative` fails.
**macOS.** `tt-recomp-setup.pkg` installs a setup app that runs the same flow in Terminal; `tt-recomp-setup-macos.run`
is the same as one shell file. The compiler is the Xcode Command Line Tools' clang (`xcode-select --install`).

The steps of an install; a step whose result is already there is skipped, so a failed install can be run again. A
copied disc file is kept only when its bytes equal the image's, and a decrypted file only when its SHA-256 matches, so
running the setup again with another image replaces what an earlier run left:

| Step | What | Tool |
|---|---|---|
| 1 | Check the image: `PARAM.SFO` `DISC_ID` `NPJH50597`, `DISC_VERSION` 1.04, and the SHA-256 of the encrypted `SYSDIR/EBOOT.BIN` (`59b1894b…678bce7`), so a patched image (a translation keeps `PARAM.SFO` and the file sizes) is refused here | setup |
| 2 | Unpack the payload into `<install>/workspace/` | setup (tar + Brotli) |
| 3 | Extract `PSP_GAME/` into `<install>/game/PSP_DATA/` (ISO9660; CSO v1/v2 and ZSO decompressed) | setup |
| 4 | Decrypt `SYSDIR/EBOOT.BIN` to `EBOOT.elf`; check its SHA-256 (`384d0903…af62636`) | `psp_prxdec` (GPL-3.0) |
| 5 | Decrypt the PGD file `INSDIR/TT1MEM.DNS` into `<install>/game/pgd/`; check size and SHA-256 | `tt_pgd_decrypt` (GPL-3.0) |
| 6 | Unpack the CRI CPK archives `USRDIR/TT1_PSP.CPK` and the decrypted `TT1MEM.DNS` into folders of the same name in `PSP_DATA` (the 36 chapter CPKs inside the DNS become folders too); delete the archive files and `pgd/` | setup (`CpkFolder.cs`) |
| 7 | Configure (CMake, Ninja, clang, offline) and translate the EBOOT into `profiles/tt/generated/` | `psp_recomp --auto` |
| 8 | Configure again with the generated code and build `TTNative` | bundled toolchain |
| 9 | Install `TTNative` and its libraries, copy the setup, write `install-state.json`, add shortcuts, remove the build files | setup |

## Command line

```
tt-recomp-setup                                  guided install, or launch when installed
  install --game <image> [--install-dir <dir>] [--keep-build-files] [--no-shortcuts] [--jobs <n>]
          [--launch] [--verbose]
  launch [--install-dir <dir>]
  uninstall [--install-dir <dir>] [--yes]
  check-image <image> [--sha256 <path in the image>]
  unpack-cpk <archive> <folder>
  self-test | test-toolchain <dir>
  pack-payload | append-payload | unpack-payload
  --version | --help
```

Diagnostics go to stderr; the exit code is 1 on an error, 2 for an unknown command, and 3 for `check-image` on
another disc (`RESULT status=wrong-disc`) or a modified image of this one (`RESULT status=modified-image`). `--jobs` defaults to
the smaller of the CPU count and one compiler per 1.5 GiB of memory. `--verbose` shows the build tools' output, which
otherwise goes only to `setup.log`. `unpack-cpk` unpacks one CPK (TT1_PSP.CPK or a decrypted TT1MEM.DNS) into a folder
the way step 6 does, for a development game root. `self-test` checks the host and its payload (no game data needed);
`test-toolchain` unpacks the payload, configures the source and builds `psp_recomp` with it.

## Installed layout

```
<install>/game/TTNative(.exe)         the compiled game, its libraries (Dawn, FFmpeg), TTNative.ini (1x, FPS counter on), COPYING.LGPLv3
<install>/game/PSP_DATA/PSP_GAME/     the extracted disc (the game root), SYSDIR/EBOOT.elf decrypted, and
    USRDIR/TT1_PSP.CPK/               folders in place of the two CPK archives: the game's files under psp/, and
    INSDIR/TT1MEM.DNS/                _cpk.tsv; the DNS's chapter CPKs are folders psp/cpk/separate/<name>.cpk/
<install>/game/SAVEDATA/, ms0/        saves and other memory-stick files (TTNative.log beside them)
<install>/setup/                      the launcher and uninstaller (the setup without its payload), install-state.json
<install>/setup.log                   the log of the last install
<install>/workspace/, build/          toolchain, sources and the CMake build (only if kept)
```

`workspace/` and `build/` are needed only while setup compiles the game. They are removed once the game is installed
(`--keep-build-files` keeps them, and `install-state.json` records `KeptBuildFiles`). `TTNative` started with no
arguments finds `PSP_DATA/PSP_GAME/SYSDIR/EBOOT.elf` beside itself (`host/tt_bootstrap_paths.cpp`).

### Modding the game's files

`TT1_PSP.CPK` (movies, sound, fonts, `fix.xr`; 117 files) and `TT1MEM.DNS` (scripts, text, models, maps and the
chapter CPKs; 10,863 files in all) are folders after the install. A file in them can be replaced by one of another
size, and files can be added or removed: when the game opens an archive, `TTNative` builds the CPK header and TOC
from the folder as it is then and reads every file from disk (`host/tt_cpk_folder.cpp`). CRILAYLA-compressed files
are stored decompressed. Each folder's `_cpk.tsv` keeps the archive's file IDs and order; files it does not list get
new IDs. Changes are picked up at the next start of the game. Running the setup again keeps a folder that was unpacked
from the same disc file (its `_cpk.tsv` records the file's SHA-256) and so keeps the changes in it; a different disc
image replaces it.

## Building the installers

Every download is pinned in `toolchain.lock` (`fetch-pinned.sh`, `Fetch-Pinned.ps1`), each checked against a SHA-256;
an entry pinned as `-` is not pinned yet and the workflow prints its digest so it can be. The payload has the same
layout on every platform (`TtRecomp.Setup/Layout.cs`):

```
source/      the source tree (tracked and unignored files; no profiles/tt/launcher, no generated/)
toolchain/   llvm-mingw (Windows) or the slim LLVM (Linux); absent on macOS
tools/       cmake/, ninja/
deps/        dawn/; sdl3/ (source on Windows, a prebuilt static prefix on Linux and macOS); ffmpeg/ (Linux, macOS;
             on Windows in source/profiles/tt/third_party/ffmpeg)
gpl-tools/   bin/psp_prxdec, bin/tt_pgd_decrypt, source/ (with the pspdecrypt source), LICENSE
```

Windows (needs the .NET 11 SDK and the pinned archives; the release workflow downloads them):

```powershell
dotnet publish profiles/tt/launcher/TtRecomp.Setup -c Release -r win-x64 -o out/setup-win
./profiles/tt/launcher/build-windows-setup.ps1 -LlvmMingw <llvm-mingw.zip> -CMake <cmake.zip> -Ninja <ninja-win.zip> `
    -Dawn <dawn-windows-amd64.tar.gz> -Sdl3 <SDL3-3.4.10.tar.gz> -FFmpeg <ffmpeg win64 zip or folder> `
    -GplToolsBin out/gpl-tools -PspdecryptSource <pspdecrypt checkout> -Setup out/setup-win/tt-recomp-setup.exe `
    -Output out/dist/tt-recomp-setup.exe
```

The script stages the payload, leaves out the parts of llvm-mingw the build never uses (the other targets, lldb,
clangd, Python) and checks that the pruned compiler still builds and runs a C++ program. The setup host is a Native
AOT executable and packs the payload itself (`pack-payload`) as one Brotli-compressed tar, appends it to the setup
(trailer `TTPAYLD1` + offset + length) and runs the result's `self-test`. .NET decodes Brotli and tar on its own, so
players need nothing installed. Linux: `build-unix-deps.sh` (prebuilt SDL3), `stage-unix-payload.sh` and
`build-appimage.sh` (also needs `clang` and `zlib1g-dev` for Native AOT). The AppImage holds only the setup binary and
`payload.tar.br`. macOS: `build-unix-deps.sh` (SDL3, and FFmpeg 7.1 as shared libraries with `@rpath` install names)
and `stage-unix-payload.sh` per architecture, then `macos/build-macos-setup.sh`: one app with a universal setup binary
and `payload-arm64.tar.br` / `payload-x86_64.tar.br`, packed as `tt-recomp-setup.pkg` and as
`tt-recomp-setup-macos.run`, which unpacks once into `~/Library/Application Support/Time Travelers
Recompilation/Setup/<version>`.

`.github/workflows/package.yml` runs all of this on every tag except `toolchain-*` and on dispatch, and checks `--version`, `self-test` and
`test-toolchain` for every installer; a `v*` tag must match `<Version>` in `TtRecomp.Setup.csproj` and publishes the
five installers and `SHA256SUMS` (`package-version.sh`, `publish-release.sh`). `.github/workflows/build.yml` builds the
framework, the host and its tests, the decryption helpers and the setup on pushes to `main` / `master`, on pull
requests and on manual dispatch.

### The slim LLVM (Linux)

The setups compile the game with clang on the player's machine, and the compiler is most of their size. The
AppImages bundle this project's own LLVM 22.1.8 (`llvmorg-22.1.8`, the commit llvm-mingw 20260616 is built from):
`build-slim-llvm.sh` builds it with only the host architecture's back end, clang, lld and llvm-ar/ranlib as one
multicall binary, ThinLTO and PGO (`train-slim-llvm-profile.sh` trains an instrumented x86_64 build on the framework,
`psp_recomp` and the TT host, no game code; aarch64 reuses that profile). `fetch-llvm-source.sh` fetches the sources
at the pinned commit. `.github/workflows/toolchain.yml` builds both archives and publishes them as a `toolchain-*`
prerelease of this repository when such a tag is pushed; `toolchain.lock` pins each by URL and SHA-256.

Windows keeps llvm-mingw's own compiler, pruned to x86_64. macOS uses the Xcode Command Line Tools.

## The decryption helpers (GPL-3.0)

`EBOOT.BIN` is KIRK-encrypted and `TT1MEM.DNS` is a PGD (DNAS) file; both need the PSP's keys. The setup runs two
separate programs for this, built against [pspdecrypt](https://github.com/John-K/pspdecrypt) (commit `c156627`) and
shipped in the payload under GPL-3.0 with their source and the pspdecrypt source
([`gpl-tools/README.md`](gpl-tools/README.md)). The MIT setup only starts them as processes.

- `psp_prxdec`: `EBOOT.BIN` → ELF.
- `tt_pgd_decrypt`: PGD → plaintext. The version key is recovered from the PGD header's MAC, so no key is stored;
  `--vkey` passes one explicitly.

## Source layout

| Path | What |
|---|---|
| `TtRecomp.Setup/` | the setup host (C#, .NET Native AOT): guided and command-line install, UMD image reading (ISO9660, CSO, ZSO, LZ4), payload, CMake build, shortcuts, launch, uninstall, self-tests |
| `gpl-tools/` | `psp_prxdec`, `tt_pgd_decrypt` and their CMake project (GPL-3.0) |
| `build-windows-setup.ps1`, `build-unix-deps.sh`, `stage-unix-payload.sh`, `build-appimage.sh`, `macos/` | release packaging |
| `toolchain.lock`, `fetch-pinned.sh`, `Fetch-Pinned.ps1` | pinned downloads |
| `package-version.sh`, `publish-release.sh` | the package version and the GitHub release |
| `fetch-llvm-source.sh`, `build-slim-llvm.sh`, `train-slim-llvm-profile.sh` | the single-architecture LLVM the AppImages bundle (`toolchain.yml`) |

## Credits

Modelled on the setups of the One Piece Unlimited Cruise recompilations (One Piece: Unlimited Recompilation), which
are based on the `Launcher/` of [WiiCompiled](https://github.com/patchzyy/wiicompiled). The decryption helpers use
[pspdecrypt](https://github.com/John-K/pspdecrypt) (GPL-3.0).
