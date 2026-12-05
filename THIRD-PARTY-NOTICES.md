# Third-Party Notices

Time Travelers: Recompilation (based on PSPRecomp) is licensed under the MIT License (see [`LICENSE`](LICENSE)).
It incorporates, links against, or redistributes the third-party components listed below. Each remains under its own
license and copyright.

Nothing listed here is Level-5 or Sony intellectual property. This project ships no game code, assets,
or data of any kind - see the [README](README.md).

---

## Bundled in this repository

### PSPRecomp - MIT

Copyright (c) 2026 PSPRecomp contributors.
Source: <https://github.com/jessicanataliagta/PSPRecomp> - this repository is a fork of it: the framework (`src/`,
`include/`, `tools/`, `tests/`) and the generic PSP host the Time Travelers profile started from. License text at
[`LICENSE`](LICENSE).

### Dear ImGui 1.91.9b - MIT

Copyright (c) 2014-2025 Omar Cornut.
The core (`imgui*.cpp`, `imgui*.h`, `imstb_*.h`) and the WebGPU backend (`backends/imgui_impl_wgpu.*`), unmodified,
vendored in `profiles/tt/third_party/imgui` for the settings bar (`profiles/tt/host/tt_overlay.cpp`).
Source: <https://github.com/ocornut/imgui>. Full license text: `profiles/tt/third_party/imgui/LICENSE.txt`.

### FFmpeg 7.1 headers - LGPL-3.0

The headers of the FFmpeg build listed below, vendored in `profiles/tt/third_party/ffmpeg/include`, with the license
notice `profiles/tt/third_party/ffmpeg/COPYING.LGPLv3`. The import libraries and DLLs are not committed; the build
fetches them.

### Setup decryption helpers - GPL-3.0

`profiles/tt/launcher/gpl-tools/` (`psp_prxdec`, `tt_pgd_decrypt`) is built against
[pspdecrypt](https://github.com/John-K/pspdecrypt) (GPL-3.0, commit `c156627db7634d395c380c0a9589130f603307fc`,
fetched at build time) and is GPL-3.0 itself (license text in that folder). It is a separate CMake project; the setup
runs the two programs as separate processes and ships them with their source and the pspdecrypt source.

---

## Fetched at build time and redistributed in release builds

These are pinned in `profiles/tt/cmake/TtDependencies.cmake` and `profiles/tt/launcher/toolchain.lock`. They are not
stored in this repository; the build downloads them - each fetch is pinned to an exact version, and the setup
packaging checks a SHA-256 for every entry `toolchain.lock` pins - and links or redistributes the resulting binaries.

| Component | Version | License | Upstream |
| --- | --- | --- | --- |
| Dawn (WebGPU) | `v20260807.225922` prebuilt (encounter/dawn) | BSD-3-Clause | <https://dawn.googlesource.com/dawn> |
| Tint (part of Dawn) | with Dawn | BSD-3-Clause | <https://dawn.googlesource.com/dawn> |
| DirectXShaderCompiler (`dxcompiler.dll`, `dxil.dll`; Windows) | with Dawn | NCSA / University of Illinois Open Source; `dxil.dll` Microsoft redistributable | <https://github.com/microsoft/DirectXShaderCompiler> |
| SDL | 3.4.10 | zlib | <https://github.com/libsdl-org/SDL> |
| FFmpeg (BtbN LGPL shared build; Windows, Linux) | `n7.1.5-12-g1fdbca85aa` (`autobuild-2026-07-31-14-10`) | LGPL-3.0 | <https://github.com/BtbN/FFmpeg-Builds> |
| FFmpeg (built from source; macOS setups) | `n7.1.5` | LGPL-3.0 | <https://ffmpeg.org/> |
| pspdecrypt (setup decryption helpers only) | `c156627` | GPL-3.0 | <https://github.com/John-K/pspdecrypt> |

FFmpeg is built with `--enable-version3`, so it is LGPL v3; its notice is installed next to `TTNative`
(`COPYING.LGPLv3` or `FFMPEG-LICENSE.txt`). The Windows package is pinned at SHA-256
`0f376f96fb38554ccefb1b2ae9c7c6a7b351f0e60a372b38262c320e8392c5d0`; it replaced an earlier minimal build (h264 and
atrac3p only) because Time Travelers' music is ATRAC3.

### Bundled in the setup installers (`profiles/tt/launcher/`)

The setup payload ships a portable build toolchain so a player's machine can compile the game. Pinned in
`profiles/tt/launcher/toolchain.lock` (`build-windows-setup.ps1`, `stage-unix-payload.sh` and the `macos/` packaging
take the downloaded archives); each pinned download is checked against a SHA-256.

| Component | License | Upstream |
| --- | --- | --- |
| LLVM-MinGW 20260616 (Clang/LLD 22.1.8, mingw-w64 runtime, UCRT; Windows, pruned to x86_64) | Apache-2.0 WITH LLVM-exception; mingw-w64 under ZPL / public domain / MIT-style | <https://github.com/mstorsjo/llvm-mingw> |
| LLVM / Clang / LLD 22.1.8 (Linux AppImages; built by this project from `llvmorg-22.1.8` with one back end, `.github/workflows/toolchain.yml`) | Apache-2.0 WITH LLVM-exception | <https://github.com/llvm/llvm-project> |
| CMake 4.3.3 (Windows, Linux) / 4.4.3 (macOS) | BSD-3-Clause | <https://cmake.org/> |
| Ninja 1.13.2 | Apache-2.0 | <https://github.com/ninja-build/ninja> |
| SDL 3.4.10 (prebuilt static library; Linux, macOS) | zlib | <https://github.com/libsdl-org/SDL> |
| .NET runtime (compiled into the Native AOT setup host) | MIT | <https://github.com/dotnet/runtime> |

The setup itself follows the setups of the One Piece Unlimited Cruise recompilations.

## Development-only dependencies

Not redistributed in any release artifact.

| Component | License |
| --- | --- |
| .NET 11 SDK | MIT |
| Visual Studio / MSVC (the `build.bat` path) | Microsoft license terms |

---

## Reference material

Not code, but the documentation and tools this project depends on:

- [PPSSPP](https://github.com/hrydgard/ppsspp) - behavioural reference for PSP hardware, the firmware and this game,
  observed running; its source is not used ([`docs/SOURCE_PROVENANCE.md`](docs/SOURCE_PROVENANCE.md)).
- [aurora](https://github.com/encounter/aurora) (MIT, Copyright (c) 2022 Luke Street) - TTNative uses the same Dawn and
  SDL builds and the same per-platform graphics-API list, and turns its SDL window into a WebGPU surface (Win32 HWND,
  X11, Wayland, Metal layer) the way aurora's `lib/dawn/BackendBinding.cpp` does
  (`profiles/tt/host/display_window.cpp`, `profiles/tt/host/ge_gpu_backend_dawn.cpp`).
- The One Piece Unlimited Cruise recompilations - the setup, the settings bar, the release workflows and this
  project's documents are modelled on theirs.

The upstream PSPRecomp VCS profile's third-party material (SMAA shaders, SimulateHDR shaders, Project2DFX data,
CloudWorks) was not carried over.

---

If you believe a component is missing or misattributed here, please open an issue.
