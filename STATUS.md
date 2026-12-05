# Time Travelers: Recompilation: status

The hand-off between sessions. Read this first; update it last. [README.md](README.md) says what the project is;
[`profiles/tt/README.md`](profiles/tt/README.md) has the build, run and diagnostic details.

**Baseline (2026-12-04; first release 0.9.0, 2026-12-05).** The recompilation targets Time Travelers (PSP, Japan, `NPJH50597` v1.04,
profile `profiles/tt/`). The host started from the generic PSP host of upstream PSPRecomp's Vice City Stories profile;
comments in the host that mention VCS describe what was measured on VCS and are leads only until checked on Time
Travelers.

## Milestones

| # | Milestone | Proof | State |
|---|---|---|---|
| M0 | Whole EBOOT translates to C++ | `tt_generate` (`psp_recomp --auto`) exit 0 | done 2026-12-04: 189 units, 160,540 functions |
| M1 | Native build links `TTNative` | `cmake --build --target TTNative` exit 0 | done 2026-12-04 (MSVC); 2026-12-05 (llvm-mingw clang) |
| M2 | Every import implemented | `config/hle_missing.csv` empty | done 2026-12-04: 205 functions, 23 libraries |
| M3 | Boots to the title menu without input | run log + GPU frame dumps | done 2026-12-04: WARNING / CAUTION notices, LEVEL5 logo movie, CRIWARE logo, data-install dialog, title |
| M4 | Disc reads: `TT1_PSP.CPK`, decrypted `TT1MEM.DNS` (PGD); both as unpacked folders | `[io] PGD ... decrypted copy` / `[io] CPK folder ...` log lines | done 2026-12-04; folders 2026-12-05 |
| M5 | New Game: save written, opening movie with sound | `SAVEDATA/NPJH50597EVENT00/EVENT.BIN`, WAV vs PPSSPP dump | done 2026-12-04 (save write), 2026-12-05 (movie audio matches PPSSPP) |
| M6 | First story scenes in 3D look like PPSSPP's | frame dumps vs PPSSPP and the software GE | done by 2026-12-05 (depth-clear fix, below) |
| M7 | Renderer on Dawn (D3D12, Vulkan), SDL3 window / input / audio, F10 settings bar | 31-frame scripted reference run | done 2026-12-05 on Windows: D3D12 31/31 byte-identical, Vulkan 26/31 |
| M8 | Setup: install from the disc image, local build, the installed game boots | `tt-recomp-setup install`, reference run of the installed `TTNative` | done 2026-12-05 on Windows (31/31 frames) |
| M9 | Linux and macOS builds, AppImage, pkg | CI `build.yml` / `package.yml` | open: written, never run (no machine; CI only) |
| M10 | Gamepad input | a pad in hand | open: written, untested |
| M11 | Play-through past the first story scenes; parity with PPSSPP | scenario comparisons | open |

## Current blocker

None on the way to the first story scenes. A scripted run (○ every 150 vblanks from vblank 600, movies skipped with
`PSPRECOMP_SKIP_MOVIES=1`) reaches the first story card (神谷壮馬の場合 14:00:00) at vblank ~3,000 and the 3D Shibuya
scenes after it; the reference frames of that run are the renderer's regression test.

## Next steps (in order)

1. Push the tree and run the workflows: `build.yml` on Linux and macOS (first builds there), a `toolchain-22.1.8` tag
   for the slim LLVM, then pin the `-` entries of `profiles/tt/launcher/toolchain.lock` from the printed digests.
2. Play further into the story and compare with PPSSPP at the same moments (`programs/PpssppHarness` in the workspace).
3. The known gaps below: the YCbCr movie path, the utility dialogs' UI, the hang at shutdown.
4. Try a gamepad.

## Known gaps

- The YCbCr movie path returns no picture; the PSP utility dialogs (message, save, install) have no UI and answer OK.
- `shutdown` hangs after `Runtime stopped` with the window open (close the window).
- The frame rate stops at 60: the virtual display stays at the PSP's 60 Hz, because the game counts its frame time
  and its movie clock in vblanks. `Timing.FrameRate` = 60 (default) runs the story at one frame per vblank, 30 keeps
  the game's own pacing; the logo, title, save / load, TT-Phone and Time Travel Chart screens keep their own rate.
- Dawn on Vulkan differs from D3D12 in 5 of 31 reference frames by 1 to 89 bytes (see "Graphics and platforms" in
  the profile README).
- CSO v2 (maxcso) images have not been tried with the setup.

## Setup and releases (2026-12-05)

- `tt-recomp-setup.exe` (114.6 MiB) installed from the ISO in about 4 minutes for configure, translate, compile, link
  and install; extraction and decryption took under half a minute. The installed `TTNative.exe`, started without
  arguments, rendered the scripted boot → New Game → story run with 31 of 31 frames byte-identical to the MSVC D3D12
  reference, reading `TT1MEM.DNS` from `game/pgd/`.
- Rebuilt 2026-12-05 evening with the savedata fix (FILES / GETSIZE): `out/dist/tt-recomp-setup.exe` 0.9.0
  (114.6 MiB; setup host from the current launcher source, payload source restaged, the rest of the payload unchanged)
  passed `self-test`, installed from the ISO in 3:58, and the installed `TTNative` (no arguments) went through
  New Game → START menu → タイトルに戻る → つづきから → load of slot 01 with the story resuming.
- Rebuilt 2026-12-05 late with the 60 FPS story: `out/dist/tt-recomp-setup.exe` 0.9.0 (114.7 MiB; setup host
  unchanged, payload source restaged from the work tree, the rest of the payload unchanged) passed `self-test` and
  installed from the ISO in 4:12 (`out/install-60fps`). The installed `TTNative` (no arguments, its `TTNative.ini` has
  `FrameRate=60`) ran New Game with ○ every 150 vblanks and movies skipped: 29.97 game FPS on the title and save
  screens, 59.94 from the story loop's start (vblank 2,494) at 100 % speed, the New Game event clock (`0x08C23778`)
  advancing 1.0 s per 60 vblanks, and the story card, narration and 3D running scene on screen by vblank 4,200.
- CSO v1 and ZSO copies of the ISO give the same `EBOOT.BIN`, `PARAM.SFO` and `TT1MEM.DNS` hashes as the ISO.
- The workflows have not run on GitHub yet; the Linux and macOS packaging and the slim LLVM exist only as scripts.

- CPK archives as folders (2026-12-05): the setup has a step 6 that unpacks `USRDIR/TT1_PSP.CPK` and the decrypted
  `TT1MEM.DNS` (its 36 chapter CPKs as folders too) into folders of the same name in `PSP_DATA` and deletes the archive
  files and `pgd/`; `host/tt_cpk_folder.cpp` serves such a folder to the game as the CPK, built from the files present
  (profile README "Run"). Install from the ISO: 4:42; unpacking 117 + 10,863 files took under 30 s. The installed
  `TTNative` (no arguments) boots from the folders. Scripted boot → New Game → story run on folders vs archives (same
  pad input): 30 of 31 frames byte-identical; the title's fade-in starts one game frame later from the folders
  (deterministic; vault `entities/formats/cri-cpk`). A replaced loose file of another size is loaded (WARNING screen
  test). Running the setup again keeps the folders when the disc file is the same. `tt_cpk_folder_tests` covers the
  image layout; `tt-recomp-setup unpack-cpk` makes the folders for a development root.

## 60 FPS story (2026-12-05)

- The lxp engine picks its rate per loop through `tt1CEnv::FPS_Setup` (`0x089DEBC8`): env+0x1C18 = vblanks per game
  frame (LXP_FPS_60 = 1, LXP_FPS_30 = 2), and the update measures the frame time in 60 Hz ticks from the vblank
  counter, so movers, motions, the event clock, the event Lua / QTE / choice timers and the text waits keep their speed
  at any rate. The game asks for 30 everywhere. The host replaces `FPS_Setup` (`tt_fps_setup` in
  `host/tt_profile.cpp`) and, with `Timing.FrameRate=60`, answers LXP_FPS_60 to the story loop's init (`0x088A2328`),
  the event state machine (`0x08901D80`) and Lua menus opened over the story (`0x08950FA8`, main menu, beginner's
  guide). The logo loop counts frames (its WARNING notice took ~240 instead of ~456 vblanks at 60), so it and the
  other menu loops keep their own rate.
- Measured on the scripted run (continue from a save, ○ every 150 vblanks, movies skipped, `fast` build):
  story 59.94 game FPS (flips and GE lists per second) against 29.97; the event clock advances 1.0 s per 60 vblanks
  at both rates, and the dumped frames at every 150th vblank from 600 to 4,500 show the same moment at 30 and 60. The
  main menu opened with START slides in over 36 vblanks at 60 and 40 at 30. With the frame limiter off the 3D story
  runs at 136-145 % of real time at 60 FPS (about 12 ms per 16.7 ms frame).
- The 31-frame reference run of M7 / M8 was recorded at the game's own pacing: compare it with `Timing.FrameRate=30`.
- Diagnostics: `PSPRECOMP_FPS_DIAG=1` prints every `FPS_Setup` request and its answer, `PSPRECOMP_EVENT_CLOCK_DIAG=1`
  the event clock, `PSPRECOMP_REALTIME_SPEED_DIAG=1` now adds `game_fps` / `ge_lists_per_s`, and
  `PSPRECOMP_WATCH=<addr>[:f|:c],...` prints guest words (`PSPRECOMP_FPS_SCOPE=all` applies 60 FPS to every loop,
  for tests).

## Known facts and decisions

- Framework: builds with Visual Studio 2026; `psprecomp_tests` passes. Game-neutral fixes made while bringing up this
  profile: `SceModuleInfo` is found through `phdr[0].p_paddr` when section names are stripped (this EBOOT has none,
  so the analyzer saw 0 imports before); `psp_recomp --auto` no longer loops forever on a `jal` straight to an import
  stub (a `continue` restarted the block at the same PC); its GPR / FPR lowering passes are linear instead of
  quadratic; it prints per-unit stage timings. The analyzer's LUI window, which seeds functions from code pointers
  built in registers, now follows `j` and branch targets (a `lui` in a branch delay slot with the `addiu` at the target)
  and continues past calls with the O32 callee-saved registers (`lui s5` / `jal` / `addiu a1, s5, ...`): 20,157 seeds
  instead of 19,916, and the CRI thread entries and callbacks the boot jumps to are now entry points.
- Profile host: builds; `tt_profile_tests`, `tt_config_tests`, `tt_bootstrap_paths_tests`, `audio_resampler_tests` pass.
- Corpus: 189 units, all compile (Visual Studio 2026, /O2); `TTNative.exe` links and loads 160,540 generated functions.
- Boot (2026-12-04): `TTNative` reaches the title screen (TIME TRAVELERS, はじめから / データインストール) without input:
  WARNING notice, CAUTION (autosave) notice, the LEVEL5 logo movie (`psp/mov/lv5logo.pmf`, 260 frames), the CRIWARE
  logo, the title illustration, the data-install message dialog (answered OK), title menu. About 36 s of guest time
  (vblank ~2,150).
- HLE: every one of the 205 imports has an implementation (`config/hle_missing.csv` is empty). The ones added for this
  game are in `host/tt_boot_hle.inc`: lightweight mutexes, module ids, stdio, `sceIoWrite` / `Mkdir` / `Rename` /
  `Ioctl` (with `ms0:` mapped to `ms0\` beside `TTNative.exe`), thread / event-flag status, libc time, message dialog /
  screenshot / game-data install (no UI; OK / success), `sceUtilityLoadModule`, Sas grain / output mode / PCM voices, Atrac
  low-level decode, MPEG decode mode / detail and the YCbCr calls (no picture).
- Fixes to the inherited host that the boot needed: the vblank interrupt runs the game's handler (interrupt 30, sub 0;
  VCS used sub 15), which drives the game's vblank counter at `0x08AEA67C` and with it the Sofdec movie clock; movie
  output honours `sceMpegAvcDecodeMode` (Time Travelers asks for 16-bit 5650; 32-bit output overran the player object
  behind the picture buffers); the MPEG ring buffer's `+0xC` is packets free, not used; a PSMF with no loose file is
  found in the opened archives (TT1_PSP.CPK) and its slice cached in `cache\media\`; a `\0PGD` file
  (`PSP_GAME/INSDIR/TT1MEM.DNS`) is served from a decrypted copy after `sceIoIoctl(0x04100001)`: set
  `PSPRECOMP_PGD_DIR` (play.bat uses `..\game_files\retail\patch_work\original_dec` when it exists) or put the copy in
  `pgd\` beside `TTNative.exe`.
- DX12 presentation: the backend presented only when a draw in the current vblank interval hit the displayed buffer
  (VCS draws into it). Time Travelers double-buffers (`0x04000000` / `0x04044000`, flipped each frame), so every frame
  fell back to the software blit of an empty guest framebuffer (black window). A target drawn since its last present is
  now presented when it is displayed: 2,779 of 2,800 vblanks reach the swapchain, and the title renders at 960x544.
  `PSPRECOMP_GE_PRESENT_DIAG=1` prints the first 400 present decisions.
- New Game (2026-12-04): ○ on はじめから opens the save-slot screen, ○ on slot 01 writes the save
  (`SAVEDATA\NPJH50597EVENT00\EVENT.BIN` beside `TTNative.exe`, 33,315 bytes) and shows "セーブが完了しました。", then
  the beginner's-guide prompt, the vertical prologue text and the 8.3-minute opening movie (`TT1_PSP.CPK` offset
  `0x02F9D000`, 63,952,896 bytes), which Start does not skip. Code-generation gaps it hit, now lowered in the framework:
  `vbfy1` (with the rest of VFPU4 group 2: `vsrt1`-`vsrt4`, `vbfy2`, `vsgn`) and the unaligned quad halves `lvl.q`,
  `lvr.q`, `svl.q`, `svr.q`. After the movie (about vblank 33,100 with ○ tapped every 150 vblanks) the story starts:
  narration in the text window, the beginner's-guide popups, the 刑事 神谷壮馬 introduction and full-screen story
  pictures. To vblank 40,000 (667 s of guest time, about 12 minutes on this machine with DX12) the game loop runs at
  30 fps with no stop and no retry loop.
- VBlank: one display vblank per 16.68 ms of virtual time. Two Time Travelers threads wait on each vblank, and the host
  used to count every wait as a vblank (presents, the game's VBLANK handler and its vblank counter ran at 120 Hz). A
  second waiter for the same boundary now just sleeps until it: 2,600 vblanks = 43.4 s of virtual time, title at vblank
  ~1,200.
- Diagnostics: `PSPRECOMP_CTRL_PULSE[2-64]_BUTTONS` / `_START_VBLANK` / `_END_VBLANK` script pad input (○ `0x2000`,
  × `0x4000`, Start `0x0008`); with `PSPRECOMP_GPU_READBACK=1` (old name `PSPRECOMP_DX12_GE_READBACK`), `PSPRECOMP_GE_GPU_DUMP_VBLANK`
  plus `PSPRECOMP_GE_GPU_DUMP_INTERVAL` / `PSPRECOMP_GE_GPU_DUMP_DIR` write the GPU frame every N vblanks; `PSPRECOMP_STOP_VBLANK`
  ends a run.
- Music: CRI Atom decodes the title / menu music as ATRAC3 (codec `0x1001`, stereo, 192-byte frames) through
  `sceAtracLowLevelDecode` and plays it through four 512-sample looping Sas PCM voices (0/1 and 6/7). The low-level
  decoder is FFmpeg's `atrac3` (14-byte WAV codec header; joint stereo for 192-byte stereo frames) or `atrac3p`; PCM
  voices read their samples live from guest memory. The captured mix (`PSPRECOMP_AUDIO_WAV=<file>`) matches PPSSPP's
  audio dump second by second: title music from ~28 s, the menu passages with the same gaps, the silent prologue text,
  then the opening movie's soundtrack.
- Movie audio demux (2026-12-05): `PmfAudioDecoder` collected the ATRAC3+ track by searching the file for
  `00 00 01 BD`. The opening movie (`avant_title.pmf`) has that byte sequence inside a video payload at file offset
  `0x34C1015`, so 34,747 bytes of video went into the audio and the 2,007 blocks from block 8,803 on were misaligned (1,750
  FFmpeg `atrac3plus` errors at movie open). `tt::extract_pmf_private_stream` now walks pack → PES by length, and
  `tt_profile_tests` covers the case. Both movies now decode without errors: 10,720 frames (497.84 s; PSMF header
  497.70 s) and 189 frames for the logo. The opening's PCM equals PPSSPP's audio dump of it to within rounding
  (correlation 1.0000, residual 103-108 dB down in every window up to 497 s). The pre-fix stream turned to noise at 408 s.
- Movie flicker (LEVEL5 logo, every second / third frame dark): two causes, both fixed. (1) The frame limiter moved
  the guest clock forward by the host's deficit whenever a frame ran late (a VCS behaviour). The Sofdec clock counts
  the 128-sample blocks its sound thread outputs, so after any jump it fell permanently behind the vblank-driven movie
  renderer, which then had no picture due and drew its empty background. The catch-up is now opt-in
  (`PSPRECOMP_FRAME_CATCHUP=1`); a host that cannot keep up runs the game slower instead. (2) The texture signature
  returned 0 for a texture whose declared size runs past the end of VRAM, which turned off DX12 cache revalidation.
  Sofdec's third movie slot (512x512 declared at `0x04194200`) ends past 2 MiB, so it kept its first, empty decode.
  The signature now covers the bytes that exist. Every DX12 frame of the logo movie now has a picture, also with a
  frame readback on every vblank.
  (3) Remaining flicker on near-static movie frames (the end of the LEVEL5 logo, the opening's text cards): the texture
  signature sampled only 16 x 64 bytes of a texture over 4 KiB, so when a new picture differed from the slot's previous
  one only in a few pixels, the DX12 cache kept the older picture and every third frame stepped back. Textures up to
  1 MiB are now hashed whole (four lanes, about 0.1 ms per 512 KiB slot); larger ones are still sampled.
- Transparency (DX12): the pixel shader reduced its output alpha to the target framebuffer format before blending
  (0/1 for 5551, 1 for 5650), and the blend stage uses that alpha as its source factor. Time Travelers renders to 5551
  framebuffers, so fades never faded, antialiased text and picture edges were hard, and translucent elements were
  either opaque or gone; whole screens drawn with alpha (the CRIWARE logo, the title illustration before the menu)
  never appeared. The shader now keeps the fragment's alpha (colour is still reduced to the framebuffer's bits).
  Verified against the software renderer (the WARNING fade-out) and PPSSPP (CRIWARE logo, title illustration, the
  menu buttons' glow, the story text window). A blend mode without a DX12 variant is drawn opaque, now counted
  (`unsupported_blend`) and logged once per mode (`[dx12 ge] blend mode drawn opaque ...`); none occur up to the first
  story scene.
- Saves not recognized (fixed 2026-12-05): the game writes its saves, but finds out whether one exists only through
  savedata mode 12 (FILES): it reads a save only when FILES lists exactly one secure entry, and takes the read size
  from that entry's `st_size` (`lxpCUtilitySavedata`, EBOOT `0x0883ABF8`; the vault's save-data page has the request
  table). The HLE answered FILES with success and an empty list, so `SYSTEM.BIN` and `EVENT.BIN` were never read back:
  the title offered no つづきから, slot 01 showed NO DATA, and a New Game overwrote the old save. FILES now lists the
  folder's data files (secure entries when the request carries a key, which every Time Travelers request does) and
  answers a missing folder with `0x80110327` (RW_NO_DATA). GETSIZE (mode 22) fills sizeInfo with
  neededKB / overwriteKB as the space still *missing* (0 = fits); reporting the save's size there made
  `tt1CEnv::WriteSaveData` show its "not enough space" message and the mode-7 delete dialog before every save. Now:
  boot reads `SYSTEM.BIN`, the title shows はじめから / つづきから / データインストール, つづきから loads `EVENT00`, and
  New Game / autosave run FILES → GETSIZE → MAKEDATASECURE (13) or WRITEDATASECURE (17) with no dialog.
  `PSPRECOMP_SAVEDATA_DIAG=1` prints every request and its result; `tt_profile_tests` covers the sequence.
- Movie skip for tests (`PSPRECOMP_SKIP_MOVIES=1`): every movie stops after its 15th video frame (the AU calls report
  no more data and the ring buffer is drained, so Sofdec reaches play end on its own). The opening's event script
  does not wait on the movie but on its own clock (float seconds at `+0x1C` of the event-script controller that
  `FUN_088f6c54` updates each frame; `0x08C23794` after New Game), whose next command is at about 495 s. The skip
  therefore also moves that clock forward by the movie's remaining length: `sceKernelPowerTick`, which the same update
  calls through `FUN_08824d48` just before advancing the clock, finds the controller in `s7` when the wrapper's saved
  return address is `0x088F7120`. With ○ every 150 vblanks from 600, New Game reaches the first story card
  (神谷壮馬の場合 14:00:00) at vblank ~3,000 instead of ~33,100. The LEVEL5 logo is skipped the same way (title at
  ~1,050). PPSSPP reference: `scenarios/storyref.mjs` in the harness.
- 3D (DX12): the story scenes are real-time 3D (Kamiya running through Shibuya, the phone, the character card's
  portrait, the Shibuya crossing), and DX12 drew none of it while the software renderer did. Each frame starts with a
  through-mode clear rectangle (`clear` flags colour + depth) and the 3D follows with depth test LEQUAL (`ztest`
  function 5) and depth writes. The DX12 backend took the depth-test register (off during the clear) at face value,
  so the clear never wrote depth, the buffer kept its per-frame 0.0 reset, and every 3D fragment failed LEQUAL. Clear
  mode now writes depth exactly when its depth flag (0x400) is set (test ALWAYS) and colour / alpha only when their
  flags (0x100 / 0x200) are set, as the GE does. DX12 frames now match the software renderer at the same vblank and
  PPSSPP's scenes (models, textures, lighting, buildings). `PSPRECOMP_GE_DRAW_TRACE_VBLANK=<n>` prints every draw of
  vblanks n and n+1 (vertex type, framebuffer, texture, depth / blend / clear state, viewport).
