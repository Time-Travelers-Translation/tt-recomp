param(
    # Folder that holds PSP_GAME (an extracted UMD, e.g. <workspace>\data\extract).
    [Parameter(Mandatory=$true)][string]$ExtractedUmdRoot,
    # Decrypted EBOOT (default: <root>\PSP_GAME\SYSDIR\EBOOT.elf, written by the workspace's tools\decrypt-eboot.ps1).
    [string]$DecryptedElf = "",
    # Default: profiles\tt\game (ignored by Git). PSP_DATA beside TTNative.exe is found without arguments.
    [string]$Destination = "$PSScriptRoot\..\game",
    [switch]$AllowUnverifiedElf
)
# Copies a Time Travelers (NPJH50597 v1.04) game root for TTNative: PSP_GAME (with USRDIR\TT1_PSP.CPK) and the
# decrypted EBOOT as PSP_GAME\SYSDIR\EBOOT.elf. Not needed when TTNative runs straight on data\extract (scripts\play.bat).
# PSPRecomp includes no decryption code.
$ErrorActionPreference = "Stop"

$root = (Resolve-Path $ExtractedUmdRoot).Path
$pspGame = Join-Path $root "PSP_GAME"
if (!(Test-Path (Join-Path $pspGame "PARAM.SFO"))) { throw "PARAM.SFO not found. Provide the folder that holds PSP_GAME." }
if (!(Test-Path (Join-Path $pspGame "USRDIR\TT1_PSP.CPK"))) { throw "USRDIR\TT1_PSP.CPK not found: this is not a complete Time Travelers disc." }

if ($DecryptedElf -eq "") { $DecryptedElf = Join-Path $pspGame "SYSDIR\EBOOT.elf" }
if (!(Test-Path $DecryptedElf)) {
    throw "Decrypted EBOOT not found at $DecryptedElf. Decrypt PSP_GAME\SYSDIR\EBOOT.BIN with the workspace's tools\decrypt-eboot.ps1."
}
$sourceElf = (Resolve-Path $DecryptedElf).Path
$head = [System.IO.File]::ReadAllBytes($sourceElf)[0..3]
if ($head[0] -ne 0x7F -or $head[1] -ne 0x45 -or $head[2] -ne 0x4C -or $head[3] -ne 0x46) { throw "$sourceElf is not an ELF file." }

# Decrypted NPJH50597 v1.04 EBOOT (PRX smp_rom, 3,977,689 bytes): the executable the generated corpus was made from.
$expectedSha256 = "384d090309e3d58fcd1e56c1333ff19e27d0c02f0d8a990b303b596d0af62636"
$actualSha256 = (Get-FileHash -Algorithm SHA256 $sourceElf).Hash.ToLowerInvariant()
if (!$AllowUnverifiedElf -and $actualSha256 -ne $expectedSha256) {
    throw "EBOOT SHA-256 does not match the TT profile. Expected $expectedSha256, got $actualSha256. Use -AllowUnverifiedElf only for development."
}

New-Item -ItemType Directory -Force $Destination | Out-Null
Copy-Item -Recurse -Force $pspGame $Destination
$umdData = Join-Path $root "UMD_DATA.BIN"
if (Test-Path $umdData) { Copy-Item -Force $umdData $Destination }
$destinationElf = Join-Path $Destination "PSP_GAME\SYSDIR\EBOOT.elf"
Copy-Item -Force $sourceElf $destinationElf

Write-Host "Prepared Time Travelers game root: $Destination"
Write-Host "Executable: $destinationElf"
Write-Host "SHA-256: $actualSha256"
