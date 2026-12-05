# profiles/tt: the Time Travelers profile

The developer side of **Time Travelers: Recompilation** ([README](../../README.md)): everything PSPRecomp needs for
*Time Travelers* (PSP, Japan, `NPJH50597` v1.04, Level-5). It builds `TTNative`, the game's translated EBOOT on a
native PSP host: HLE of the firmware libraries, scheduler, UMD file system, GE display-list renderer with a GPU backend
on Dawn (WebGPU: D3D12 / Vulkan / Metal), SDL3 window, input and audio, FFmpeg movies and ATRAC3, the F10 settings bar.

Game facts (disc layout, formats, boot flow, addresses) live in the Time Travelers vault of the reverse-engineering
workspace this repository sits in; PPSSPP (`programs/PpssppHarness` there) is the reference for what the game does at a
given moment. What works and what was measured is in [STATUS.md](../../STATUS.md).

## Where the host came from

The host started as the generic PSP part of the VCS (GTA: Vice City Stories) profile, the framework's first profile.
Carried over: HLE for the PSP firmware libraries, scheduler and callbacks, UMD / ISO file system, GE display-list
renderer, DX12 GE backend, display window, audio output and resampler, PSMF / ATRAC decoding through FFmpeg, frame
capture, runtime log, configuration. Not carried over (VCS-only): Project2DFX lights, CloudWorks volumetric clouds,
SimulateHDR, the widescreen fix, draw distance, camera / vehicle input, native fast paths and their measured hot units,
the address-aware `vcs_recomp` generator and its post-generation passes. Every VCS guest address was removed or turned
into a neutral default (the I/O handoff release table, the frame-limiter patch, guest-function replacements, collision /
physics probe defaults). The VCS profile itself is gone from the tree; it stays in Git history (upstream commit
`f6e7d41`, `profiles/vcs`) for reference. Its DX12 GE backend, Win32 window and waveOut audio were replaced on 2026-12-05
by Dawn and SDL3 (see "Graphics and platforms").

Comments that mention VCS in the host describe what was measured on VCS. They are leads, not facts about this game:
re-measure on Time Travelers before relying on one.

## Supported executable

| | |
|--|--|
| Disc | `NPJH50597` v1.04 (`data/time_travelers.iso` in the workspace) |
| Executable | decrypted `PSP_GAME/SYSDIR/EBOOT.BIN` = PRX `smp_rom`, 3,977,689 bytes |
| SHA-256 | `384d090309e3d58fcd1e56c1333ff19e27d0c02f0d8a990b303b596d0af62636` |
| Load base / entry | `0x08804000` / `0x08804068` |
| Imports | 205 functions from 23 libraries (all implemented; `config/hle_missing.csv` lists none) |

No EBOOT or game asset is in the repository. Decrypt your own `EBOOT.BIN` with `launcher/gpl-tools` (`psp_prxdec`)
or let the setup do it. The defaults below expect the decrypted EBOOT at `data/extract/PSP_GAME/SYSDIR/EBOOT.elf` of the
workspace this repository sits in (`programs/Recomp`), and `TTNative` runs on that folder directly.

## Build

```text
profiles\tt\scripts\build.bat            fast build   -> out\tt-fast    (generated /O2, no LTCG)
profiles\tt\scripts\build.bat release    release      -> out\tt-release (generated /Ox + AVX2, host LTCG)
```

Visual Studio 2022 or 2026 with the C++ workload; `build.bat` picks the generator of the newest installed Visual
Studio and runs `ctest` after the build. By hand:

```bash
cmake -S . -B out/tt -G "Visual Studio 18 2026" -A x64 -DPSPRECOMP_PROFILE=tt
cmake --build out/tt --config Release --target TTNative
ctest --test-dir out/tt -C Release --output-on-failure
```

Without a corpus in `generated/`, configuring prints a warning and skips `TTNative`; the host tests and `tt_gpu_probe`
still build.

Dependencies (`cmake/TtDependencies.cmake`) come through CMake FetchContent: Dawn from the prebuilt
`encounter/dawn` release `v20260807.225922` (the build Aurora uses; package `dawn-<windows|linux|darwin>-<arch>`)
and SDL 3.4.10 built from source (or an installed SDL3 with `-DTT_SDL3_PROVIDER=system`). Without network access,
point them at copies on disk: `-DFETCHCONTENT_SOURCE_DIR_TT_DAWN=<extracted Dawn package>` and
`-DFETCHCONTENT_SOURCE_DIR_TT_SDL3=<SDL source tree>` (the setup does exactly this with the copies in its payload).
On Linux and macOS, configure with Ninja or Makefiles
and FFmpeg 7.1: Linux fetches the BtbN LGPL build for its architecture, macOS uses an installed FFmpeg 7 (Homebrew
`ffmpeg@7`); `-DTT_FFMPEG_DIR=<dir>` picks another one. The Dawn and FFmpeg runtime files are copied next to the
executables.

With LLVM instead of MSVC (the setup's build): the llvm-mingw clang configures the same tree with Ninja
(`-G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++`); its TTNative renders the same frames.
On Windows, a clean checkout has only the FFmpeg headers in `third_party/ffmpeg`; the build then fetches the pinned
BtbN package itself.

## Setup and releases

Players install with the setup in [`launcher/`](launcher/README.md), which runs the steps of this README on their
machine with a bundled toolchain. The workflows that build it and the framework are listed there.

## Generate the AOT corpus

```bash
cmake --build out/tt --config Release --target tt_generate
# = psp_recomp <workspace>/data/extract/PSP_GAME/SYSDIR/EBOOT.elf --auto profiles/tt/generated 0x08804000 0x4000 \
#       profiles/tt/config/tt_symbols.tsv
```

`config/tt_symbols.tsv` (address, name, confidence, evidence; tab-separated) names 3,652 guest functions. The
generator writes each name as a `// <name>` comment above the function's `L_<address>:` label (`(inferred)` marks a
name concluded from call shape rather than read from the binary); the generated code itself does not change. Sources:
the EBOOT's RTTI (`type_info` +0xC destructor, vtable slots → `Class::vfunc_NN`, vtable stores → constructors), the
tolua++ registrations (`tolua_<module>_<method>NN` wrappers and the C++ method each wraps), and the Lua 5.1 `luaL_Reg`
tables.

`TT_EBOOT` (CMake cache) points at the decrypted EBOOT. The generator is the game-neutral root `psp_recomp --auto`
with 0x4000-byte units: 189 translation units, 80 MB, the largest about 436 KB, generated in about 3 s (the default
0x20000 span would give about 24 units of several MB each, which MSVC compiles badly). A profile-specific generator
(`tt_recomp`, like VCS's `vcs_recomp`) is only worth adding once a lowering needs game knowledge. `psp_recomp` prints
one line per unit with the time of each stage. The framework analyzer reports for this
EBOOT: module `smp_rom`, 205 imports, 109,081 relocations, 19,916 automatic functions, 626,902 code labels.
`psp_analyze` output goes to `analysis/` (ignored by Git):

```bash
out/tt/Release/psp_analyze.exe <EBOOT.elf> profiles/tt/analysis/NPJH50597_report.json 0x08804000
```

## Run

```text
profiles\tt\scripts\play.bat [game_root] [decrypted_elf]
```

Defaults: `game_root` = `<workspace>\data\extract`, ELF = `<game_root>\PSP_GAME\SYSDIR\EBOOT.elf`, configuration
`config\TTNative.ini` (960x544 window, 2x internal resolution, Dawn with graphics API Auto). The installed game gets
the players' defaults instead: the setup configures with `TT_PLAYER_CONFIG=ON`, which ships a copy with native internal
resolution (`InternalScale=1`) and the FPS counter shown (`ShowFPS=true`).
`TTNative <elf> [root]` works directly too; with
only the ELF, the root is the folder that holds `PSP_GAME`. `tools\prepare_game.ps1` copies a game root (for example to
`PSP_DATA` beside `TTNative.exe`) and checks the EBOOT's SHA-256.

The game reads its data from two CRI CPK archives, `PSP_GAME/USRDIR/TT1_PSP.CPK` and the PGD-encrypted
`PSP_GAME/INSDIR/TT1MEM.DNS` (vault `entities/formats/cri-cpk`). Either can be the archive file or a folder of the same
name holding its unpacked files, which is what the setup installs (`tt-recomp-setup unpack-cpk <archive> <folder>`
makes one for a development root). For a folder, `host/tt_cpk_folder.cpp` builds a CPK image when the game opens the
archive: header, TOC and (for the chapter CPKs) ETOC tables generated from the files present, in the order and with
the file IDs of the folder's `_cpk.tsv`, each file 2048-aligned, a read of a file's region a plain read of the loose
file, and a `<name>.cpk` folder inside served as a nested image. The PGD key ioctl on such a handle just succeeds, and
`sceIoGetstat` / `sceIoDread` report the folder as a file the size of its image. Movies in a folder are decoded straight
from the loose `.pmf`. Built for the unchanged folders, the images match the archives: `TT1_PSP.CPK`'s is the
archive's size and differs only in `fix.xr` (stored decompressed), the header's sums and the 4 unexplained bytes after
the header packet (written as zero); every one of the 22,887 TOC rows of `TT1MEM.DNS` and its 36 chapter CPKs reads
back the archive's (decompressed) bytes. A modified file moves the files after it. Each image is built once per run
(the TOC the game has read must stay valid), so changes apply from the next start.
`PSPRECOMP_IO_DIAG=1` logs each open of a folder; the first build of an image is logged once
(`[io] CPK folder ... -> archive image of N bytes`).

The window is titled "Time Travelers: Recompilation". Its icon (and `TTNative.exe`'s on Windows) is the game's own PSP
icon, `PSP_GAME/ICON0.PNG`, cropped to the logo and squared on white (`host/tt_icon.cpp`). Game artwork is not stored
in the repository: the build makes `ttnative_game.ico` from `TT_ICON0` (default `<workspace>/data/extract/PSP_GAME/ICON0.PNG`)
with `tt_make_icon`; without that file the exe gets no icon resource (the Windows default). The window loads the
same file from the game root at start. (The icon this profile inherited from VCS, a Vice City Stories character
portrait, was removed.)

Keys (same as PPSSPP's defaults on this machine): arrows D-pad, I/J/K/L analog stick, X ○ (confirm), Y or Z ×, A □,
S △, Q L, W R, Space Start, V Select. Gamepads (SDL3) use the positional layout: south ×, east ○, west □, north △, shoulders
or triggers L / R, Start, Back = Select, left stick = analog.

Overlay (`host/tt_overlay.cpp`, Dear ImGui with its WebGPU renderer over the swapchain image; the same features as the One
Piece Unlimited Cruise recompilations offer, written independently because their runtime is GPL-3.0): a startup banner names the game and the F10 shortcut for the first 8 s;
**F10** opens the settings bar (game input is idle while it is open, Esc or F10 closes it): Render (internal
resolution 1x-8x, applied live by rebuilding the GPU framebuffer targets), Graphics (Show FPS, upscale filter, aspect
ratio, integer scaling, the graphics API for the next start), Sound (volume), Close, Quit (asks first). Choices are written back to the INI the run loaded
(`PSPRECOMP_CONFIG`; `play.bat` points it at `config\TTNative.ini`). The FPS counter (Display.ShowFPS) counts frames
presented to the window per second; Time Travelers' game loop runs at 30. The overlay redraws with the game's
presents, so it stands still while the game shows no new frame.

## Graphics and platforms

The GE renders on the GPU through Dawn (`host/ge_gpu_backend_dawn.cpp`), Google's WebGPU implementation, which runs
on the platform's native API. `Rendering.GraphicsApi` picks it the way Aurora's `graphics_api` does in the One Piece
Unlimited Cruise recompilations:

| Platform | GraphicsApi | Auto uses |
|---|---|---|
| Windows | Auto, D3D12, Vulkan | D3D12 |
| Linux | Auto, Vulkan | Vulkan |
| macOS | Auto, Metal | Metal |

An API the machine cannot provide falls back to Auto, and the log says so. The F10 bar's Graphics menu shows the
active API and adapter and saves a new choice for the next start. `Rendering.Backend` is `GPU` (default) or
`Software`; the software GE is then presented through the same GPU swapchain, or through SDL's own renderer when no
WebGPU adapter exists. An old `Backend=DirectX12` INI means `GPU` with `GraphicsApi=D3D12`.

The backend replaced the native Direct3D 12 GE backend this profile had until 2026-12-05 and keeps its logic (batch
accumulation and merging, persistent framebuffer targets at the internal resolution, GPU->GPU framebuffer feedback with
an on-GPU snapshot for self-sampling, the GE texture cache, direct swapchain present). API differences: WGSL shaders;
per-draw constants in a dynamic-offset uniform slot; the 10-byte 0x0115 world vertex is read from a storage buffer in
the vertex shader (WebGPU vertex strides must be multiples of 4); the GE's MIP LOD bias is applied with
`textureSampleBias` (WebGPU samplers have no bias); MSAA is 4x or off. Verified on Windows 11 / RTX 5070 against
frame dumps of the native D3D12 backend taken just before the switch (scripted boot, New Game, first 3D story scenes:
31 frames, vblank 226-4726): Dawn on D3D12 is byte-identical on all 31; Dawn on Vulkan on 26, and the 5 3D
story frames (vblank 3976-4726) differ in 1 to 89 bytes (largest channel difference 53), the same on every run:
most likely rasterization or rounding differences in the Vulkan driver path (not investigated further). Both report the same frame, draw and triangle counts. `tt_gpu_probe` (built with the tests) runs the GE self-test scene on every API of the platform.

The window, keyboard, gamepads and audio are SDL3 (`host/display_window.cpp`, `host/audio_output.cpp`): the main
thread runs the SDL event loop (macOS requires it) and the game runs on a second thread with a 64 MiB stack. The
audio mix is unchanged (the captured WAV is byte-identical to the old waveOut sink's); only the device behind it is
SDL's. Linux and macOS builds follow the same code paths (X11 / Wayland surfaces, a Metal layer from
`SDL_Metal_CreateView`) but have not been built or run yet: this workspace has no Linux or macOS machine.

## Status

What works, the known gaps and every measurement so far are in [`STATUS.md`](../../STATUS.md) at the repository root.

## Parallel work for workers

Batches the `tt-recomp` agent takes (one per agent; the main session merges results and runs the build):

1. **HLE batch** — one library whose HLE is a stub (see "Known gaps" in `STATUS.md`; `config/hle_missing.csv` lists imports with no HLE
   at all): implement the functions in `host/tt_boot_hle.inc` with
   `runtime.register_hle("<library>", <nid>, …)`, from the PSP SDK documentation and behaviour observed in PPSSPP
   (logging breakpoints on the stub, `programs/PpssppHarness`), never from PPSSPP source (GPL; `docs/SOURCE_PROVENANCE.md`).
   Add a self-test in `run_profile_self_tests` when the function has state.
2. **Guest-function binding batch** — find the Time Travelers counterpart of a host replacement the VCS profile bound
   (`tt_sprintf`, `tt_path_hash`, `tt_load_codec_modules`, `tt_raw_deflate_fast`) or of a function that needs one, in
   Ghidra (`time_travelers_psp` / `EBOOT.elf`), confirm it in PPSSPP, and return the address with evidence. The main
   session registers it in `install_profile`.
3. **Boot-progress batch** — run `TTNative` to the first stop, compare with the same point in PPSSPP (screenshot, log,
   thread list, RAM), and return the cause (missing HLE, wrong HLE behaviour, codegen gap) with the guest PC and the
   PPSSPP evidence.
4. **Naming batch** — name SDK / CRI middleware functions in one address range of the Ghidra project from strings,
   call structure, PPSSPP symbols and import usage; return `ADDR<TAB>Name<TAB>evidence` rows for the vault.

## Source layout

```text
config/       TTNative.ini, hle_missing.csv
generated/    AOT C++ generated from the supported executable (psp_recomp --auto)
cmake/        TtDependencies.cmake (Dawn, SDL3, Dear ImGui)
host/         HLE, scheduler, bootstrap, GE renderer, Dawn GPU backend, SDL3 window / input / audio, overlay, media
scripts/      build.bat, play.bat, find_cmake.bat, pick_jobs.bat
tests/        profile regression tests
launcher/     the setup (C# Native AOT), its packaging scripts, the GPL-3.0 decryption helpers, the slim LLVM build
tools/        prepare_game.ps1, gpu_probe_main.cpp (tt_gpu_probe: the GE self-test on every graphics API),
              make_icon_main.cpp (tt_make_icon: the application icon from ICON0.PNG)
third_party/  FFmpeg 7.1 (LGPL v3, see third_party/ffmpeg/COPYING.LGPLv3), Dear ImGui 1.91.9b (MIT, core + WebGPU backend)
analysis/     psp_analyze output (ignored by Git)
progress/     local handoffs / run notes (ignored by Git)
```
