@echo off
rem Builds the Time Travelers profile: TTNative.exe, the framework and profile tests, the GPU probe (tt_gpu_probe); then runs ctest.
rem   build.bat [fast|release]      (default fast)
rem fast:    generated AOT at /O2, no LTCG              -> out\tt-fast
rem release: generated AOT at /Ox + AVX2, host LTCG     -> out\tt-release
rem Needs Visual Studio 2022 or 2026 with the C++ workload. CMake comes from PATH or Visual Studio (find_cmake.bat).
setlocal EnableExtensions EnableDelayedExpansion
for %%I in ("%~dp0..\..\..") do set "REPO=%%~fI"
set "MODE=%~1"
if "%MODE%"=="" set "MODE=fast"
if /i "%MODE%"=="fast" (
  set "BUILD=%REPO%\out\tt-fast"
  set "MODE_ARGS=-DPSPRECOMP_GENERATED_OPT_LEVEL=2 -DPSPRECOMP_LTO=OFF"
) else if /i "%MODE%"=="release" (
  set "BUILD=%REPO%\out\tt-release"
  set "MODE_ARGS=-DPSPRECOMP_GENERATED_OPT_LEVEL=3 -DPSPRECOMP_LTO=ON -DPSPRECOMP_NATIVE_AVX2=ON -DPSPRECOMP_AOT_ASSUME_NO_WRITE_WATCH=ON -DPSPRECOMP_AOT_PRODUCTION_FASTPATHS=ON"
) else (
  echo usage: build.bat [fast^|release]
  exit /b 2
)

call "%~dp0find_cmake.bat"
if errorlevel 1 (
  echo ERROR: CMake not found in PATH, Visual Studio or a standard CMake install.
  exit /b 2
)
call "%~dp0pick_jobs.bat"

rem Visual Studio generator matching the newest installed Visual Studio.
set "GENERATOR=Visual Studio 17 2022"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
  for /f "usebackq delims=" %%V in (`"%VSWHERE%" -latest -products * -property catalog_productLineVersion`) do (
    if "%%V"=="2026" set "GENERATOR=Visual Studio 18 2026"
    if "%%V"=="18" set "GENERATOR=Visual Studio 18 2026"
  )
)

rem MSBuild /m and cl.exe /MP multiply: keep MSBuild serial and let /MP%JOBS% be the only compile parallelism.
set "CMAKE_BUILD_PARALLEL_LEVEL=1"
echo ================================================================
echo TT - %MODE% build ^| %GENERATOR% ^| workers %JOBS% ^| %BUILD%
echo ================================================================
"%PSPRECOMP_CMAKE%" -S "%REPO%" -B "%BUILD%" -G "%GENERATOR%" -A x64 -DPSPRECOMP_PROFILE=tt %MODE_ARGS% ^
  -DPSPRECOMP_MSVC_MP_JOBS=%JOBS% -DPSPRECOMP_BUILD_TESTS=ON -DPSPRECOMP_BUILD_PROFILE_TESTS=ON
if errorlevel 1 goto :FAIL
"%PSPRECOMP_CMAKE%" --build "%BUILD%" --config Release --parallel 1 --target ^
  TTNative psprecomp_tests tt_profile_tests tt_config_tests audio_resampler_tests tt_bootstrap_paths_tests ^
  tt_gpu_probe -- /m:1
if errorlevel 1 goto :FAIL
"%PSPRECOMP_CTEST%" --test-dir "%BUILD%" -C Release --output-on-failure
if errorlevel 1 (
  echo ERROR: regression tests failed.
  exit /b 8
)
echo BUILD OK: %BUILD%\bin\Release\TTNative.exe
exit /b 0

:FAIL
echo ERROR: TT %MODE% build failed. Send the FIRST real compiler error above.
exit /b 5
