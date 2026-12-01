@echo off
REM ACECode offline launcher: build against the prebuilt dependency kit, then run.
REM See docs\windows-devkit.md.
REM
REM   scripts\devkit\ace.cmd                    menu (also what a double click gives)
REM   scripts\devkit\ace.cmd desktop [debug]    build and start the desktop app
REM   scripts\devkit\ace.cmd tui [debug]        build and start the terminal UI
REM   scripts\devkit\ace.cmd build [debug]      build both, start nothing
REM   scripts\devkit\ace.cmd test [debug]       build the unit tests
REM   scripts\devkit\ace.cmd clean              delete this script's build directories
REM
REM Keep this file pure ASCII. cmd reads batch files in blocks and corrupts
REM UTF-8 text that straddles one, most visibly after a goto, where half a
REM sentence ends up executed as a command. The interface text lives in
REM ace.zh.txt and is loaded into ACE_T_* variables. There are no parenthesized
REM blocks on purpose: paths and the loaded text may contain parentheses.

setlocal EnableExtensions
for %%I in ("%~dp0..\..") do set "ACE_ROOT=%%~fI"
set "ACE_TEXT=%~dp0ace.zh.txt"
set "ACE_ACTION=%~1"
set "ACE_CONFIG=RelWithDebInfo"
if /i "%~2"=="debug" set "ACE_CONFIG=Debug"
set "ACE_MENU="
if not defined ACE_ACTION set "ACE_MENU=1"
set "ACE_EXIT=0"
set "ACE_READY="
set "ACE_KIT="
set "ACE_NINJA="
if not exist "%ACE_TEXT%" goto :no_text

REM Console queries first: they are parsed in the console's own code page.
set "ACE_OLD_CP="
for /f "tokens=2 delims=:" %%C in ('chcp') do set "ACE_OLD_CP=%%C"
if defined ACE_OLD_CP set "ACE_OLD_CP=%ACE_OLD_CP: =%"
if defined ACE_OLD_CP set "ACE_OLD_CP=%ACE_OLD_CP:.=%"
set "ACE_WINDOWS="
for /f "tokens=4 delims=. " %%V in ('ver') do set "ACE_WINDOWS=%%V"
set "ACE_ESC="
if "%ACE_WINDOWS%"=="10" for /f %%E in ('echo prompt $E ^| cmd') do set "ACE_ESC=%%E"
chcp 65001 >nul
for /f "usebackq eol=; tokens=1,* delims==" %%A in ("%ACE_TEXT%") do set "ACE_T_%%A=%%B"

REM Colors only where the console understands escape sequences.
set "ACE_0="
set "ACE_G="
set "ACE_R="
set "ACE_Y="
set "ACE_C="
set "ACE_D="
set "ACE_W="
set "ACE_B1="
set "ACE_B2="
set "ACE_B3="
set "ACE_B4="
set "ACE_B5="
set "ACE_B6="
if not defined ACE_ESC goto :colors_ready
set "ACE_0=%ACE_ESC%[0m"
set "ACE_G=%ACE_ESC%[92m"
set "ACE_R=%ACE_ESC%[91m"
set "ACE_Y=%ACE_ESC%[93m"
set "ACE_C=%ACE_ESC%[96m"
set "ACE_D=%ACE_ESC%[90m"
set "ACE_W=%ACE_ESC%[97m"
set "ACE_B1=%ACE_ESC%[38;5;51m"
set "ACE_B2=%ACE_ESC%[38;5;45m"
set "ACE_B3=%ACE_ESC%[38;5;39m"
set "ACE_B4=%ACE_ESC%[38;5;33m"
set "ACE_B5=%ACE_ESC%[38;5;63m"
set "ACE_B6=%ACE_ESC%[38;5;99m"
:colors_ready

title ACECode
echo.
echo   %ACE_B1% %ACE_T_banner1%%ACE_0%
echo   %ACE_B2%%ACE_T_banner2%%ACE_0%
echo   %ACE_B3%%ACE_T_banner3%%ACE_0%
echo   %ACE_B4%%ACE_T_banner4%%ACE_0%
echo   %ACE_B5%%ACE_T_banner5%%ACE_0%
echo   %ACE_B6%%ACE_T_banner6%%ACE_0%
echo   %ACE_W%ACECode%ACE_0% %ACE_D%%ACE_T_subtitle%  %ACE_T_source% %ACE_ROOT%%ACE_0%

if defined ACE_MENU goto :menu
goto :dispatch

REM ---------------------------------------------------------------- menu
:menu
echo.
echo   %ACE_W%[1]%ACE_0% %ACE_T_menu1%
echo   %ACE_W%[2]%ACE_0% %ACE_T_menu2%
echo   %ACE_W%[3]%ACE_0% %ACE_T_menu3%
echo   %ACE_W%[4]%ACE_0% %ACE_T_menu4%
echo   %ACE_W%[5]%ACE_0% %ACE_T_menu5%
echo   %ACE_W%[D]%ACE_0% %ACE_T_menud% %ACE_C%%ACE_CONFIG%%ACE_0%
echo   %ACE_W%[0]%ACE_0% %ACE_T_menu0%
echo.
choice /c 12345D0 /n /m "  %ACE_T_choose% > "
if errorlevel 255 goto :end
if errorlevel 7 goto :end
if errorlevel 6 goto :toggle_config
if errorlevel 5 goto :confirm_clean
set "ACE_ACTION=test"
if errorlevel 4 goto :dispatch
set "ACE_ACTION=build"
if errorlevel 3 goto :dispatch
set "ACE_ACTION=tui"
if errorlevel 2 goto :dispatch
set "ACE_ACTION=desktop"
if errorlevel 1 goto :dispatch
goto :end

:toggle_config
if "%ACE_CONFIG%"=="Debug" goto :toggle_to_release
set "ACE_CONFIG=Debug"
goto :menu
:toggle_to_release
set "ACE_CONFIG=RelWithDebInfo"
goto :menu

:confirm_clean
choice /c YN /n /m "  %ACE_T_confirm_clean% [Y/N] "
if errorlevel 2 goto :menu
set "ACE_ACTION=clean"
goto :dispatch

REM ------------------------------------------------------------- actions
:dispatch
if /i "%ACE_ACTION%"=="desktop" goto :act_desktop
if /i "%ACE_ACTION%"=="tui" goto :act_tui
if /i "%ACE_ACTION%"=="build" goto :act_build
if /i "%ACE_ACTION%"=="test" goto :act_test
if /i "%ACE_ACTION%"=="clean" goto :act_clean
echo.
echo   %ACE_R%%ACE_T_unknown% %ACE_ACTION%%ACE_0%
echo   %ACE_T_usage%
set "ACE_EXIT=2"
goto :end

:act_desktop
call :prepare
if errorlevel 1 goto :action_failed
call :build acecode-desktop
if errorlevel 1 goto :action_failed
call :step 5 "%ACE_T_step5_desktop%"
call :launch start "%ACE_BIN%\acecode-desktop.exe"
echo      %ACE_G%%ACE_T_ok%%ACE_0% %ACE_T_started% %ACE_BIN%\acecode-desktop.exe
goto :action_done

:act_tui
call :prepare
if errorlevel 1 goto :action_failed
call :build acecode
if errorlevel 1 goto :action_failed
call :step 5 "%ACE_T_step5_tui%"
echo      %ACE_D%%ACE_T_tui_note%%ACE_0%
pushd "%ACE_ROOT%"
call :launch wait "%ACE_BIN%\acecode.exe"
popd
goto :action_done

:act_build
call :prepare
if errorlevel 1 goto :action_failed
call :build acecode acecode-desktop
if errorlevel 1 goto :action_failed
echo.
echo      %ACE_G%%ACE_T_ok%%ACE_0% %ACE_T_built% %ACE_BIN%
goto :action_done

:act_test
call :prepare
if errorlevel 1 goto :action_failed
call :build acecode_unit_tests
if errorlevel 1 goto :action_failed
echo.
echo      %ACE_G%%ACE_T_ok%%ACE_0% %ACE_T_test_bin% %ACE_TEST_BIN%\acecode_unit_tests.exe
echo      %ACE_D%%ACE_T_test_note%%ACE_0%
goto :action_done

:act_clean
for /d %%D in ("%ACE_ROOT%\build\devkit-*") do rmdir /s /q "%%~fD"
echo.
echo      %ACE_G%%ACE_T_ok%%ACE_0% %ACE_T_cleaned% %ACE_ROOT%\build\devkit-*
goto :action_done

:action_failed
set "ACE_EXIT=1"
if not defined ACE_MENU goto :end
echo.
pause
set "ACE_EXIT=0"
goto :menu

:action_done
if defined ACE_MENU goto :menu
goto :end

:no_text
echo [ERROR] %ACE_TEXT% is missing; it holds this script's interface text.
exit /b 1

:end
if defined ACE_OLD_CP chcp %ACE_OLD_CP% >nul
exit /b %ACE_EXIT%

REM ------------------------------------------------- environment and kit
:prepare
if defined ACE_READY exit /b 0
call :step 1 "%ACE_T_step1%"
REM English compiler output keeps Ninja's header dependency parsing reliable.
set "VSLANG=1033"
if defined VCToolsVersion goto :msvc_ready
REM The Visual Studio environment script calls vswhere and PowerShell by name.
if exist "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
where powershell >nul 2>&1
if errorlevel 1 set "PATH=%PATH%;%SystemRoot%\System32\WindowsPowerShell\v1.0"
call "%ACE_ROOT%\scripts\dev_windows_env.bat"
if errorlevel 1 goto :no_msvc
if not defined VCToolsVersion goto :no_msvc
:msvc_ready
echo      %ACE_G%%ACE_T_ok%%ACE_0% %ACE_T_msvc% %VCToolsVersion%
where cmake >nul 2>&1
if errorlevel 1 goto :no_cmake
set "ACE_CMAKE_VERSION="
for /f "tokens=3" %%V in ('cmake --version') do if not defined ACE_CMAKE_VERSION set "ACE_CMAKE_VERSION=%%V"
echo      %ACE_G%%ACE_T_ok%%ACE_0% CMake %ACE_CMAKE_VERSION%

call :step 2 "%ACE_T_step2%"
set "ACE_KIT_FILE=%ACE_ROOT%\build\devkit-path.txt"
if defined ACECODE_DEVKIT_DIR call :try_kit "%ACECODE_DEVKIT_DIR%"
if not defined ACE_KIT if exist "%ACE_KIT_FILE%" for /f "usebackq delims=" %%K in ("%ACE_KIT_FILE%") do call :try_kit "%%K"
if not defined ACE_KIT for /d %%D in ("%ACE_ROOT%\*devkit*") do call :try_kit "%%~fD"
if not defined ACE_KIT for /d %%D in ("%ACE_ROOT%\..\*devkit*") do call :try_kit "%%~fD"
if defined ACE_KIT goto :kit_ready
echo      %ACE_Y%%ACE_T_kit_missing%%ACE_0%
echo      %ACE_T_kit_how%
set "ACE_TRIES=0"
:ask_kit
set /a ACE_TRIES+=1
if %ACE_TRIES% GTR 3 goto :no_kit
set "ACE_INPUT="
set /p "ACE_INPUT=     %ACE_T_kit_prompt% > "
if not defined ACE_INPUT goto :ask_kit
set "ACE_INPUT=%ACE_INPUT:"=%"
call :try_kit "%ACE_INPUT%"
if defined ACE_KIT goto :kit_ready
echo      %ACE_R%%ACE_T_bad%%ACE_0% %ACE_T_kit_wrong%
goto :ask_kit
:kit_ready
if not exist "%ACE_ROOT%\build" mkdir "%ACE_ROOT%\build"
>"%ACE_KIT_FILE%" echo %ACE_KIT%
echo      %ACE_G%%ACE_T_ok%%ACE_0% %ACE_T_kit% %ACE_KIT%

REM Ninja from the kit first: with it CMake needs nothing but a compiler on PATH.
if exist "%ACE_KIT%\tools\ninja.exe" set "ACE_NINJA=%ACE_KIT%\tools\ninja.exe"
if not defined ACE_NINJA for /f "delims=" %%N in ('where ninja 2^>nul') do if not defined ACE_NINJA set "ACE_NINJA=%%N"
set "ACE_READY=1"
exit /b 0

:try_kit
if defined ACE_KIT exit /b 0
if exist "%~f1\devkit.cmake" set "ACE_KIT=%~f1"
if defined ACE_KIT exit /b 0
REM Unzip tools often wrap the kit in one more folder.
for /d %%S in ("%~f1\*") do if not defined ACE_KIT if exist "%%~fS\devkit.cmake" set "ACE_KIT=%%~fS"
exit /b 0

:no_msvc
echo      %ACE_R%%ACE_T_bad%%ACE_0% %ACE_T_msvc_missing%
echo        %ACE_T_msvc_how%
exit /b 1

:no_cmake
echo      %ACE_R%%ACE_T_bad%%ACE_0% %ACE_T_cmake_missing%
echo        %ACE_T_cmake_how1%
echo        %ACE_T_cmake_how2%
exit /b 1

:no_kit
echo      %ACE_R%%ACE_T_bad%%ACE_0% %ACE_T_kit_none%
echo        %ACE_T_kit_env%
exit /b 1

REM ------------------------------------------------- configure and build
REM call :build <target>...   Sets ACE_BIN and ACE_TEST_BIN on success.
:build
set "ACE_BUILD=%ACE_ROOT%\build\devkit-%ACE_CONFIG%"
set "ACE_BIN=%ACE_BUILD%"
set "ACE_TEST_BIN=%ACE_BUILD%\tests"
if defined ACE_NINJA goto :layout_ready
REM No Ninja: CMake's default generator, one tree for every configuration.
set "ACE_BUILD=%ACE_ROOT%\build\devkit-msbuild"
set "ACE_BIN=%ACE_BUILD%\%ACE_CONFIG%"
set "ACE_TEST_BIN=%ACE_BUILD%\tests\%ACE_CONFIG%"
:layout_ready
set "ACE_STAMP=%ACE_BUILD%\ace-configured.txt"
if not exist "%ACE_STAMP%" goto :configure
set "ACE_STAMP_KIT="
set /p ACE_STAMP_KIT=<"%ACE_STAMP%"
if /i "%ACE_STAMP_KIT%"=="%ACE_KIT%" goto :compile
echo.
echo   %ACE_R%%ACE_T_kit_moved%%ACE_0% %ACE_STAMP_KIT%
echo   %ACE_T_kit_moved_how%
exit /b 1

:configure
call :step 3 "%ACE_T_step3% %ACE_CONFIG%"
if defined ACE_NINJA goto :configure_ninja
cmake -S "%ACE_ROOT%" -B "%ACE_BUILD%" "-DACECODE_DEVKIT_DIR:PATH=%ACE_KIT%" -DACECODE_BUILD_DESKTOP=ON
goto :configure_check
:configure_ninja
cmake -S "%ACE_ROOT%" -B "%ACE_BUILD%" -G Ninja "-DCMAKE_MAKE_PROGRAM:FILEPATH=%ACE_NINJA%" -DCMAKE_BUILD_TYPE=%ACE_CONFIG% "-DACECODE_DEVKIT_DIR:PATH=%ACE_KIT%" -DACECODE_BUILD_DESKTOP=ON
:configure_check
if errorlevel 1 goto :configure_failed
>"%ACE_STAMP%" echo %ACE_KIT%

:compile
call :step 4 "%ACE_T_step4% %*"
cmake --build "%ACE_BUILD%" --config %ACE_CONFIG% --parallel --target %*
if errorlevel 1 goto :build_failed
exit /b 0

:configure_failed
echo.
echo   %ACE_R%%ACE_T_configure_failed%%ACE_0% %ACE_T_configure_why%
echo     - dependency kit was made for other third-party versions
echo       %ACE_T_configure_stale%
echo     - configured without this dependency kit
echo       %ACE_T_configure_dirty%
exit /b 1

:build_failed
echo.
echo   %ACE_R%%ACE_T_build_failed%%ACE_0% %ACE_T_build_why%
exit /b 1

REM call :launch start^|wait <exe>   The app must not inherit this script's variables.
:launch
setlocal
set "VSLANG="
for /f "delims==" %%V in ('set ACE_') do set "%%V="
if "%~1"=="start" start "" "%~2"
if "%~1"=="wait" "%~2"
endlocal
exit /b 0

:step
echo.
echo   %ACE_C%[%~1/5]%ACE_0% %ACE_W%%~2%ACE_0%
exit /b 0
