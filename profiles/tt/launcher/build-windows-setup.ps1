<#
.SYNOPSIS
  Builds tt-recomp-setup.exe: the Native AOT setup with the Windows payload appended.

.DESCRIPTION
  Stages the payload (layout in TtRecomp.Setup/Layout.cs), packs it as tar + Brotli with the setup itself, appends it,
  and runs the result's self-test. Every input is a local file or folder; the release workflow downloads them with
  pinned SHA-256 digests first.

    source/             the PSPRecomp tree (tracked and unignored files, without profiles/tt/launcher and generated/)
    source/profiles/tt/third_party/ffmpeg/   FFmpeg 7.1 win64 LGPL shared (-FFmpeg)
    toolchain/          llvm-mingw, pruned to the x86_64 target
    tools/cmake/, tools/ninja/
    deps/dawn/          the prebuilt Dawn package
    deps/sdl3/          the SDL3 source tree (built with TTNative)
    gpl-tools/bin/      psp_prxdec.exe, tt_pgd_decrypt.exe (GPL-3.0)
    gpl-tools/source/   their source and the pspdecrypt sources they are built from

.EXAMPLE
  ./build-windows-setup.ps1 -LlvmMingw llvm-mingw.zip -CMake cmake.zip -Ninja ninja-win.zip -Dawn dawn.tar.gz `
      -Sdl3 SDL3-3.4.10.tar.gz -FFmpeg ffmpeg-win64.zip -GplToolsBin out/gpl-tools-install/bin `
      -PspdecryptSource pspdecrypt -Setup out/setup-win/tt-recomp-setup.exe -Output dist/tt-recomp-setup.exe
#>
param(
    [Parameter(Mandatory)] [string] $LlvmMingw,
    [Parameter(Mandatory)] [string] $CMake,
    [Parameter(Mandatory)] [string] $Ninja,
    [Parameter(Mandatory)] [string] $Dawn,
    [Parameter(Mandatory)] [string] $Sdl3,
    [Parameter(Mandatory)] [string] $FFmpeg,
    [Parameter(Mandatory)] [string] $GplToolsBin,
    [Parameter(Mandatory)] [string] $PspdecryptSource,
    [Parameter(Mandatory)] [string] $Setup,
    [Parameter(Mandatory)] [string] $Output,
    [string] $Work = (Join-Path ([IO.Path]::GetTempPath()) 'tt-setup-stage'),
    [int] $Quality = 9
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$launcher = $PSScriptRoot
$repo = (Resolve-Path (Join-Path $launcher '../../..')).Path
$stage = Join-Path $Work 'payload'

function Reset-Directory([string] $Path) {
    if (Test-Path -LiteralPath $Path) { Remove-Item -LiteralPath $Path -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $Path | Out-Null
}

# A folder as is, or an archive (.zip, .tar.gz, .tar.xz) unpacked; with -Strip, its single top folder is the result.
function Expand-Input([string] $Source, [string] $Destination, [switch] $Strip) {
    if (Test-Path -LiteralPath $Source -PathType Container) {
        New-Item -ItemType Directory -Force -Path (Split-Path $Destination) | Out-Null
        Copy-Item -LiteralPath $Source -Destination $Destination -Recurse
        return
    }
    $scratch = Join-Path $Work ('x-' + [IO.Path]::GetFileName($Destination))
    Reset-Directory $scratch
    tar -xf $Source -C $scratch
    if ($LASTEXITCODE -ne 0) { throw "tar could not unpack $Source" }
    $from = $scratch
    $children = @(Get-ChildItem -LiteralPath $scratch)
    if ($Strip -and $children.Count -eq 1 -and $children[0].PSIsContainer) { $from = $children[0].FullName }
    New-Item -ItemType Directory -Force -Path (Split-Path $Destination) | Out-Null
    Move-Item -LiteralPath $from -Destination $Destination
    if (Test-Path -LiteralPath $scratch) { Remove-Item -LiteralPath $scratch -Recurse -Force }
}

function Remove-IfPresent([string] $Path) {
    if (Test-Path -LiteralPath $Path) { Remove-Item -LiteralPath $Path -Recurse -Force }
}

Reset-Directory $Work
Reset-Directory $stage

# ---- source -------------------------------------------------------------------------------------------------------
Write-Host 'Staging the source tree'
$files = git -C $repo ls-files -co --exclude-standard
if ($LASTEXITCODE -ne 0) { throw 'git ls-files failed' }
$skip = '^(\.github/|profiles/tt/launcher/|profiles/tt/generated/|out/|build/)'
$count = 0
foreach ($relative in $files) {
    if ($relative -match $skip) { continue }
    $from = Join-Path $repo $relative
    if (-not (Test-Path -LiteralPath $from -PathType Leaf)) { continue }   # deleted in the work tree
    $to = Join-Path $stage "source/$relative"
    New-Item -ItemType Directory -Force -Path (Split-Path $to) | Out-Null
    Copy-Item -LiteralPath $from -Destination $to
    $count++
}
Write-Host "  $count files"
$ffmpegStage = Join-Path $stage 'source/profiles/tt/third_party/ffmpeg'
Remove-IfPresent $ffmpegStage
Expand-Input $FFmpeg $ffmpegStage -Strip
foreach ($unused in @('doc', 'lib/pkgconfig')) { Remove-IfPresent (Join-Path $ffmpegStage $unused) }
Get-ChildItem -LiteralPath (Join-Path $ffmpegStage 'bin') -Filter '*.exe' -ErrorAction SilentlyContinue | Remove-Item -Force
if (-not (Test-Path (Join-Path $ffmpegStage 'lib/avcodec.lib'))) { throw "$FFmpeg has no lib/avcodec.lib" }

# ---- toolchain ----------------------------------------------------------------------------------------------------
Write-Host 'Staging llvm-mingw'
$toolchain = Join-Path $stage 'toolchain'
Expand-Input $LlvmMingw $toolchain -Strip
# Only the x86_64 target, the compiler, the linker and the binutils replacements stay.
foreach ($relative in @('python', 'busybox', 'share', 'i686-w64-mingw32', 'armv7-w64-mingw32', 'aarch64-w64-mingw32',
                         'arm64ec-w64-mingw32', 'lib/libear', 'lib/libscanbuild')) {
    Remove-IfPresent (Join-Path $toolchain $relative)
}
foreach ($version in @(Get-ChildItem -LiteralPath (Join-Path $toolchain 'lib/clang') -Directory)) {
    $runtimes = Join-Path $version.FullName 'lib'
    if (-not (Test-Path -LiteralPath $runtimes)) { continue }
    foreach ($os in @(Get-ChildItem -LiteralPath $runtimes -Directory)) {
        if ($os.Name -notin @('windows', 'x86_64-w64-windows-gnu')) { Remove-Item -LiteralPath $os.FullName -Recurse -Force }
    }
}
Get-ChildItem -File (Join-Path $toolchain 'bin') | Where-Object {
    $_.Name -match '^(i686|armv7|aarch64|arm64ec)-' -or $_.Name -match 'mingw32uwp-' -or
    $_.Name -match '^(lldb|liblldb|libpython|clangd|clang-tidy|clang-doc|clang-query|clang-include|clang-move|clang-change|clang-reorder|clang-apply|find-all-symbols|modularize|pp-trace|run-clang-tidy|analyze-build|intercept-build|scan-build|scan-view|hmaptool|git-clang-format)'
} | Remove-Item -Force
if (-not (Test-Path (Join-Path $toolchain 'bin/clang++.exe'))) { throw "$LlvmMingw has no bin/clang++.exe" }
# The pruned toolchain must still compile and link a C++ program.
$probe = Join-Path $Work 'probe'
New-Item -ItemType Directory -Force -Path $probe | Out-Null
Set-Content -LiteralPath (Join-Path $probe 'probe.cpp') -Value '#include <vector>
#include <cstdio>
int main() { std::vector<int> v{1, 2}; std::printf("%d\n", v[1]); }'
& (Join-Path $toolchain 'bin/clang++.exe') -std=c++20 -O2 -static (Join-Path $probe 'probe.cpp') -o (Join-Path $probe 'probe.exe')
if ($LASTEXITCODE -ne 0) { throw 'the pruned toolchain cannot build a C++ program' }
if ((& (Join-Path $probe 'probe.exe')) -ne '2') { throw 'the pruned toolchain built a wrong program' }
Remove-Item -LiteralPath $probe -Recurse -Force

# ---- CMake and Ninja ----------------------------------------------------------------------------------------------
Write-Host 'Staging CMake and Ninja'
$cmakeDir = Join-Path $stage 'tools/cmake'
Expand-Input $CMake $cmakeDir -Strip
foreach ($relative in @('bin/cmake-gui.exe', 'bin/ctest.exe', 'bin/cpack.exe', 'bin/cmcldeps.exe', 'doc', 'man')) {
    Remove-IfPresent (Join-Path $cmakeDir $relative)
}
$ninjaDir = Join-Path $stage 'tools/ninja'
if ($Ninja.EndsWith('.exe')) {
    New-Item -ItemType Directory -Force -Path $ninjaDir | Out-Null
    Copy-Item -LiteralPath $Ninja -Destination (Join-Path $ninjaDir 'ninja.exe')
} else {
    Expand-Input $Ninja $ninjaDir
}
if (-not (Test-Path (Join-Path $ninjaDir 'ninja.exe'))) { throw "$Ninja has no ninja.exe" }

# ---- Dawn and SDL3 ------------------------------------------------------------------------------------------------
Write-Host 'Staging Dawn and SDL3'
Expand-Input $Dawn (Join-Path $stage 'deps/dawn')
$sdl = Join-Path $stage 'deps/sdl3'
Expand-Input $Sdl3 $sdl -Strip
foreach ($relative in @('test', 'examples', 'docs', 'android-project', 'Xcode', 'VisualC', 'VisualC-GDK', '.github')) {
    Remove-IfPresent (Join-Path $sdl $relative)
}

# ---- GPL tools ----------------------------------------------------------------------------------------------------
Write-Host 'Staging the GPL decryption helpers'
$gpl = Join-Path $stage 'gpl-tools'
New-Item -ItemType Directory -Force -Path (Join-Path $gpl 'bin'), (Join-Path $gpl 'source') | Out-Null
foreach ($tool in @('psp_prxdec.exe', 'tt_pgd_decrypt.exe')) {
    Copy-Item -LiteralPath (Join-Path $GplToolsBin $tool) -Destination (Join-Path $gpl "bin/$tool")
}
Copy-Item -Path (Join-Path $launcher 'gpl-tools/*') -Destination (Join-Path $gpl 'source') -Recurse
$pspdecrypt = Join-Path $gpl 'source/pspdecrypt'
Copy-Item -LiteralPath $PspdecryptSource -Destination $pspdecrypt -Recurse
Remove-IfPresent (Join-Path $pspdecrypt '.git')
Copy-Item -LiteralPath (Join-Path $launcher 'gpl-tools/LICENSE') -Destination (Join-Path $gpl 'LICENSE')

# ---- pack ---------------------------------------------------------------------------------------------------------
$payload = Join-Path $Work 'payload.tar.br'
Write-Host "Packing the payload (Brotli quality $Quality)"
& $Setup pack-payload $stage $payload --platform windows --arch x86_64 --quality $Quality
if ($LASTEXITCODE -ne 0) { throw 'pack-payload failed' }
New-Item -ItemType Directory -Force -Path (Split-Path ([IO.Path]::GetFullPath($Output))) | Out-Null
& $Setup append-payload $Setup $payload $Output
if ($LASTEXITCODE -ne 0) { throw 'append-payload failed' }
& $Output self-test
if ($LASTEXITCODE -ne 0) { throw 'self-test of the setup failed' }
$size = (Get-Item -LiteralPath $Output).Length
Write-Host ("{0}: {1:N1} MiB" -f $Output, ($size / 1MB))
