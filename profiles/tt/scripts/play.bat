@echo off
rem Runs TTNative on the workspace's extracted disc.
rem   play.bat [game_root] [decrypted_elf]
rem game_root     folder that holds PSP_GAME (default: <workspace>\data\extract)
rem decrypted_elf default: <game_root>\PSP_GAME\SYSDIR\EBOOT.elf (tools\decrypt-eboot.ps1)
setlocal EnableExtensions
for %%I in ("%~dp0..\..\..") do set "REPO=%%~fI"
for %%I in ("%~dp0..") do set "PROFILE=%%~fI"
for %%I in ("%REPO%\..\..") do set "WORKSPACE=%%~fI"

set "BIN=%REPO%\out\tt-release\bin\Release\TTNative.exe"
if not exist "%BIN%" set "BIN=%REPO%\out\tt-fast\bin\Release\TTNative.exe"
if not exist "%BIN%" set "BIN=%REPO%\out\tt\bin\Release\TTNative.exe"
if not exist "%BIN%" (
  echo TTNative.exe not found. Run profiles\tt\scripts\build.bat first.
  exit /b 3
)

set "GAME=%~1"
if "%GAME%"=="" set "GAME=%WORKSPACE%\data\extract"
set "ELF=%~2"
if "%ELF%"=="" set "ELF=%GAME%\PSP_GAME\SYSDIR\EBOOT.elf"
if not exist "%ELF%" (
  echo Missing decrypted EBOOT: %ELF%
  echo Decrypt it with tools\decrypt-eboot.ps1 in the workspace.
  exit /b 5
)
if not exist "%GAME%\PSP_GAME\USRDIR\TT1_PSP.CPK" (
  echo The game root is incomplete: %GAME%\PSP_GAME\USRDIR\TT1_PSP.CPK is missing.
  exit /b 6
)

rem PSP_GAME/INSDIR/TT1MEM.DNS is PGD-encrypted; TTNative serves a decrypted copy from PSPRECOMP_PGD_DIR (same
rem relative path, PSP_GAME\INSDIR\TT1MEM.DNS) or from pgd\ beside TTNative.exe. The earlier patch work holds one.
if not defined PSPRECOMP_PGD_DIR if exist "%WORKSPACE%\..\game_files\retail\patch_work\original_dec\PSP_GAME\INSDIR\TT1MEM.DNS" (
  for %%I in ("%WORKSPACE%\..\game_files\retail\patch_work\original_dec") do set "PSPRECOMP_PGD_DIR=%%~fI"
)

set "PSPRECOMP_CONFIG=%PROFILE%\config\TTNative.ini"
if not defined PSPRECOMP_WINDOW set "PSPRECOMP_WINDOW=1"
"%BIN%" "%ELF%" "%GAME%"
exit /b %ERRORLEVEL%
