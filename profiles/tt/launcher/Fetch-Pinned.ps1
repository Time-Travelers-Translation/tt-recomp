<#
.SYNOPSIS
  Downloads one entry of toolchain.lock and checks its SHA-256 (the Windows counterpart of fetch-pinned.sh).
.EXAMPLE
  ./Fetch-Pinned.ps1 llvm-mingw downloads/llvm-mingw.zip
#>
param(
    [Parameter(Mandatory, Position = 0)] [string] $Name,
    [Parameter(Mandatory, Position = 1)] [string] $Output
)
$ErrorActionPreference = 'Stop'
$line = Get-Content (Join-Path $PSScriptRoot 'toolchain.lock') |
    Where-Object { $_ -notmatch '^\s*#' -and ($_ -split '\s+')[0] -eq $Name } | Select-Object -First 1
if (-not $line) { throw "$Name is not in toolchain.lock" }
$fields = $line -split '\s+'
$url = $fields[1].Replace('{repository}', [string]$env:GITHUB_REPOSITORY)
$pin = $fields[2]
$directory = Split-Path -Parent ([IO.Path]::GetFullPath($Output))
New-Item -ItemType Directory -Force -Path $directory | Out-Null
$part = "$Output.part"
for ($attempt = 1; ; $attempt++) {
    try { Invoke-WebRequest -Uri $url -OutFile $part -UseBasicParsing; break }
    catch { if ($attempt -ge 5) { throw }; Start-Sleep -Seconds (5 * $attempt) }
}
$digest = (Get-FileHash -Algorithm SHA256 -LiteralPath $part).Hash.ToLowerInvariant()
if ($pin -ne '-') {
    if ($digest -ne $pin) { Remove-Item -LiteralPath $part -Force; throw "${Name}: SHA-256 $digest, pinned $pin" }
} else {
    Write-Host "::notice title=Unpinned download::$Name $digest (pin it in profiles/tt/launcher/toolchain.lock)"
}
Move-Item -LiteralPath $part -Destination $Output -Force
Write-Host "$Name -> $Output ($digest)"
