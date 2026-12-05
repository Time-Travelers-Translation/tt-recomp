# Time Travelers: Recompilation

<p align="center">
  <img alt="Windows 10 / 11, x64" src="https://img.shields.io/badge/Windows-10%20%2F%2011%20%C2%B7%20x64-0078D4">
  <img alt="Allegrex static recompilation" src="https://img.shields.io/badge/Allegrex-static%20recompilation-FF9F0A">
  <img alt="Status: work in progress" src="https://img.shields.io/badge/status-work%20in%20progress-E3B341">
  <a href="LICENSE"><img alt="License: MIT" src="https://img.shields.io/badge/license-MIT-2EA44F"></a>
</p>

A native PC build of **Time Travelers** (PSP, Japan, `NPJH50597` v1.04, Level-5), made with static recompilation:
the game's `EBOOT.BIN` is translated to C++ ahead of time and compiled into a normal Windows executable.

There is no emulator in the loop, no interpreter, no JIT and no Allegrex code at run time.

> [!IMPORTANT]
> There is no game code, no assets and no game data anywhere in this repository.
> You need your own dump of the Japanese UMD. The decryption and the translation run on your machine against your
> dump, and nothing in this project uploads anything.

---

## What it does

> [!WARNING]
> Early porting stage (0.9.0). This project started from [PSPRecomp](https://github.com/jessicanataliagta/PSPRecomp)
> and the generic PSP host of its GTA: Vice City Stories profile, which serve as its basis. The game boots through
> the notices and logos to the title menu, starts a new game, saves, plays the opening movie and runs the first story
> scenes in 3D. [STATUS.md](STATUS.md) has the milestone table, the known gaps and what was measured.

**Translates `EBOOT.BIN` ahead of time.** The game's Allegrex code becomes C++ (189 translation units), and the build
runs the game's own startup natively. The 205 firmware functions the game imports (23 libraries: threads, file I/O,
GE, display, audio, Sas, ATRAC, MPEG, utility dialogs) are implemented in the host.

**Renders on your GPU.** The GE display lists are drawn through Dawn (WebGPU) on Direct3D 12 or Vulkan, at 1x to 8x the
PSP's 480x272, with optional 4x MSAA. Linux (Vulkan) and macOS (Metal) builds use the same code but have not been run
yet.

**Saves to a host folder.** The memory stick is a directory on disk: saves go to `SAVEDATA/` beside `TTNative.exe`,
other memory-stick files to `ms0/`. Config (`TTNative.ini`) and the log (`TTNative.log`) are in the same folder.

**Keyboard and gamepad.** The PSP buttons are driven from the keyboard, or from the first SDL gamepad. The layout is
fixed (PPSSPP's default keys):

| Action | Keys |
|---|---|
| D-pad | Arrow keys |
| Analog stick | I J K L |
| ○ (confirm) | X |
| × (back) | Y or Z |
| □ / △ | A / S |
| L / R | Q / W |
| Start / Select | Space / V |

Gamepad: left stick = analog stick, South = ×, East = ○, West = □, North = △, shoulders or triggers = L / R,
Start = Start, Back = Select, D-pad = D-pad.

**An in-game settings bar.** Press **F10** in the game window for the runtime settings bar: internal resolution
(applied live), graphics API (next start), FPS counter, upscale filter, aspect ratio, integer scaling, volume and quit.
Changes go to `TTNative.ini`. A banner at start names the game and the F10 shortcut.

**Offline only.** The game has no online features, so the runtime has no network stack: the EBOOT imports no network
library, and the build never connects to the internet.

## Requirements

- Windows 10 or 11, 64-bit
- A GPU with Direct3D 12 or Vulkan support
- About 3 GB of free disk space for the translated sources and the build (1.9 GB once installed)
- A clean, unmodified image (ISO, CSO or ZSO) of **Time Travelers, Japan, `NPJH50597` v1.04**, dumped by you.
  The decrypted `EBOOT.BIN` is checked by SHA-256 (`384d0903…af62636`); any other version or a modified executable is
  rejected.

> [!NOTE]
> Nobody here will tell you where to get the game. Dumping your own UMD is on you, and links to game files won't be
> provided or tolerated.

## Installing with the setup

The setup in [`profiles/tt/launcher/`](profiles/tt/launcher/README.md) is the player-facing way in: one file per
platform (`tt-recomp-setup.exe`, an AppImage, a macOS .pkg) that carries the generator, a portable compiler toolchain
and two decryption helpers but no game code. Run it, pick your `NPJH50597` disc image, and it checks the image,
extracts it, decrypts `EBOOT.BIN` and the media-install archive `TT1MEM.DNS`, unpacks the game's CPK archives into
folders (so the game's files can be modded), translates and compiles the game on your machine (a one-time wait of a few minutes), installs it with shortcuts, and starts it. Started again (from
`setup\tt-recomp-setup.exe` in the install folder) it launches the game, and a newer setup installs over the old one
and keeps `TTNative.ini` and the saves.

Build the Windows setup with `profiles/tt/launcher/build-windows-setup.ps1`; see
[`profiles/tt/launcher/README.md`](profiles/tt/launcher/README.md) for the command line and the other platforms.

## Building from source

Owning the game is still required even if you compile everything yourself.

You'll need: CMake 3.20+, Ninja and LLVM-MinGW clang (`winget install MartinStorsjo.LLVM-MinGW.UCRT`), or Visual
Studio 2022 / 2026 with the C++ workload. CMake downloads Dawn and SDL3, and FFmpeg when
`profiles/tt/third_party/ffmpeg` holds only its headers.

1. Decrypt your disc's `PSP_GAME/SYSDIR/EBOOT.BIN` with `psp_prxdec` (`profiles/tt/launcher/gpl-tools`) to
   `../../data/extract/PSP_GAME/SYSDIR/EBOOT.elf`, relative to the repository root (the default of `TT_EBOOT`; pass
   `-DTT_EBOOT=<file>` for another place). `data/` is not part of the repository.
2. Decrypt `PSP_GAME/INSDIR/TT1MEM.DNS` with `tt_pgd_decrypt` into `pgd/PSP_GAME/INSDIR/` beside `TTNative.exe`, or
   point `PSPRECOMP_PGD_DIR` at the folder that holds it. Or, as the setup does, unpack it and `USRDIR/TT1_PSP.CPK`
   into folders of the same name with `tt-recomp-setup unpack-cpk <archive> <folder>`; `TTNative` serves such a folder
   to the game as the archive.
3. Translate and compile:

```powershell
cmake -S . -B out/tt -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DPSPRECOMP_PROFILE=tt
cmake --build out/tt --target tt_generate
cmake -S . -B out/tt
cmake --build out/tt --target TTNative
```

4. Run it (`TTNative.ini`, saves and the log go beside the executable):

```powershell
out/tt/bin/Release/TTNative.exe <EBOOT.elf> <folder that holds PSP_GAME>
```

The full pipeline is `tt_generate` (EBOOT → `profiles/tt/generated/`, `psp_recomp --auto`) → configure → `TTNative`.
With Visual Studio, `profiles\tt\scripts\build.bat` builds once `generated/` is filled and `play.bat` runs the game;
[`profiles/tt/README.md`](profiles/tt/README.md) has the build options, the generator, the diagnostics and the
renderer details.

The framework builds and tests on its own, with no game data:

```powershell
cmake -S . -B out/framework -DPSPRECOMP_PROFILE=""
cmake --build out/framework --config Release
ctest --test-dir out/framework -C Release --output-on-failure
```

### Layout

| Path | What |
|---|---|
| `src/`, `include/psprecomp/` | PSPRecomp framework: ELF/PRX loading, Allegrex decoder, guest memory, runtime |
| `tools/` | `psp_analyze`, `psp_recomp` (EBOOT → one C++ function per guest function), `dump_function` |
| `profiles/tt/host/` | HLE of the PSP firmware, GE renderer and Dawn backend, SDL3 window / input / audio, overlay, media |
| `profiles/tt/config/` | `TTNative.ini`, `tt_symbols.tsv` (3,652 named guest functions), `hle_missing.csv` |
| `profiles/tt/launcher/` | the player setup and launcher: disc check, decryption, local build with a bundled toolchain, install, launch |
| `profiles/tt/tests/`, `tests/` | profile and framework tests |
| `docs/` | framework architecture, profile guide, source provenance |
| `profiles/tt/generated/`, `out/` | outputs, never committed: they contain translated game code |

## FAQ

**Is this an emulator?**
No. Everything is compiled to native code before you press play. At run time nothing emulates a PSP CPU; the GE
display lists are drawn by a native renderer.

**Do you provide the game or a prebuilt executable?**
No. The translated code is derived from the game, so it is never committed or released. You build it from your own dump.

**Which game version works?**
Only the Japanese release `NPJH50597` v1.04. Translating another executable would give a subtly broken game.

**The game crashed or stopped with an error.**
Open an issue with `TTNative.log` (beside the executable) or the setup's `setup.log` attached.

**Will you fix original bugs?**
No. Behaviour identical to the original game on real hardware is the goal. Report only things where this build differs
from the game.

**Is it done?**
No. See [STATUS.md](STATUS.md).

## AI usage

AI coding tools were used during development of this project. Game behaviour is checked against the original game
running in PPSSPP.

## Credits

- **[PSPRecomp](https://github.com/jessicanataliagta/PSPRecomp)** - the basis of this project: its framework,
  generator and the generic PSP host of its Vice City Stories profile were taken as the starting point and adjusted
  for this game. MIT.
- **[aurora](https://github.com/encounter/aurora)** - the model for the window and renderer setup (the same Dawn and
  SDL3 builds, the same graphics-API choice). MIT.
- **[Dawn](https://dawn.googlesource.com/dawn)** - Google's WebGPU implementation behind the Direct3D 12, Vulkan and
  Metal backends.
- **[pspdecrypt](https://github.com/John-K/pspdecrypt)** - the KIRK and PGD code of the setup's decryption helpers.
  GPL-3.0.
- **[PPSSPP](https://github.com/hrydgard/ppsspp)** - the reference for PSP hardware behaviour and for what the game
  does at a given moment.
- **One Piece: Unlimited Recompilation** - the setup, settings bar, release workflows and these documents follow the
  One Piece Unlimited Cruise recompilations.

Bundled third-party components and their licenses are listed in [`THIRD-PARTY-NOTICES.md`](THIRD-PARTY-NOTICES.md).

## License

Time Travelers: Recompilation is released under the [MIT License](LICENSE). The setup's two decryption helpers
(`profiles/tt/launcher/gpl-tools/`) are separate programs under the GNU General Public License, version 3.

It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the license for more details.

Not affiliated with, endorsed by, or associated with Level-5 or Sony Interactive Entertainment. Time Travelers is a
trademark of its respective owners. No game code, assets or other intellectual property of those companies is
contained in, distributed with, or obtainable through this project.
