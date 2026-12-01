@echo off
REM Build the Windows prebuilt dependency kit. See docs\windows-devkit.md.
REM
REM   scripts\devkit\build_windows_devkit.bat <output-dir>
REM
REM Needs network access, vcpkg (VCPKG_ROOT), Python 3 and a built web\dist.
REM Produces <output-dir> and <output-dir>.zip; <output-dir>-work is scratch.
REM
REM Started from a Visual Studio developer prompt, the kit is built with that
REM toolset; otherwise with the latest release Visual Studio. Prefer the oldest
REM toolset you have: a newer compiler can always use an older kit directly.

setlocal
if "%~1"=="" goto :usage
set "ACECODE_KIT_OUT=%~f1"
set "ACECODE_KIT_NAME=%~nx1"
for %%I in ("%~dp0..\..") do set "ACECODE_ROOT=%%~fI"
set "ACECODE_KIT_TRIPLET=x64-windows-devkit"

if not defined VCPKG_ROOT goto :missing_vcpkg
REM VsDevCmd replaces VCPKG_ROOT with the copy bundled in Visual Studio.
set "ACECODE_VCPKG_ROOT=%VCPKG_ROOT%"
if not exist "%ACECODE_VCPKG_ROOT%\scripts\buildsystems\vcpkg.cmake" goto :missing_vcpkg
if not exist "%ACECODE_ROOT%\web\dist\index.html" goto :missing_web

if not defined VCToolsVersion call "%~dp0..\dev_windows_env.bat"
if errorlevel 1 exit /b 1
if not defined VCToolsVersion goto :missing_vs
set "VCPKG_ROOT=%ACECODE_VCPKG_ROOT%"

REM vcpkg picks a Visual Studio on its own (the newest). Pin a copy of the
REM triplet to this prompt's toolset, so the libraries and the bundled VC
REM runtime come from the same one.
set "ACECODE_KIT_WORK=%ACECODE_KIT_OUT%-work"
set "ACECODE_KIT_TRIPLETS=%ACECODE_KIT_WORK%\triplets"
if not exist "%ACECODE_KIT_TRIPLETS%" mkdir "%ACECODE_KIT_TRIPLETS%"
copy /y "%ACECODE_ROOT%\cmake\vcpkg-triplets\%ACECODE_KIT_TRIPLET%.cmake" "%ACECODE_KIT_TRIPLETS%\%ACECODE_KIT_TRIPLET%.cmake" >nul
if errorlevel 1 exit /b 1
>>"%ACECODE_KIT_TRIPLETS%\%ACECODE_KIT_TRIPLET%.cmake" echo set(VCPKG_PLATFORM_TOOLSET_VERSION %VCToolsVersion%)

set "ACECODE_KIT_GENERATOR=NMake Makefiles"
where ninja >nul 2>&1 && set "ACECODE_KIT_GENERATOR=Ninja"

REM Configure only: vcpkg builds the libraries, then CMake exports the kit.
cmake -S "%ACECODE_ROOT%" -B "%ACECODE_KIT_WORK%" -G "%ACECODE_KIT_GENERATOR%" ^
    -DCMAKE_BUILD_TYPE=Release ^
    -DCMAKE_TOOLCHAIN_FILE="%ACECODE_VCPKG_ROOT%\scripts\buildsystems\vcpkg.cmake" ^
    -DVCPKG_TARGET_TRIPLET=%ACECODE_KIT_TRIPLET% ^
    -DVCPKG_OVERLAY_TRIPLETS="%ACECODE_KIT_TRIPLETS%" ^
    -DVCPKG_OVERLAY_PORTS="%ACECODE_ROOT%\ports" ^
    -DVCPKG_MANIFEST_FEATURES=tests ^
    -DBUILD_TESTING=ON ^
    -DACECODE_BUILD_DESKTOP=ON ^
    -DACECODE_DEVKIT_EXPORT_DIR="%ACECODE_KIT_OUT%"
if errorlevel 1 exit /b 1

pushd "%ACECODE_KIT_OUT%\.."
if exist "%ACECODE_KIT_OUT%.zip" del "%ACECODE_KIT_OUT%.zip"
cmake -E tar cf "%ACECODE_KIT_OUT%.zip" --format=zip "%ACECODE_KIT_NAME%"
if errorlevel 1 (
    popd
    exit /b 1
)
popd
echo [OK] Dependency kit: %ACECODE_KIT_OUT%
echo [OK] Archive:        %ACECODE_KIT_OUT%.zip
exit /b 0

:usage
echo Usage: %~nx0 ^<output-dir^>
exit /b 2

:missing_vcpkg
echo [ERROR] Set VCPKG_ROOT to a vcpkg checkout.
exit /b 1

:missing_web
echo [ERROR] web\dist is missing. Run "pnpm install" and "pnpm build" inside web\ first.
exit /b 1

:missing_vs
echo [ERROR] No Visual Studio C++ environment. Start from a developer prompt.
exit /b 1
