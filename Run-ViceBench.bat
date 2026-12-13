@echo off
rem SPDX-License-Identifier: GPL-3.0-or-later
rem ViceBench one-click benchmark: launches the game, measures DURATION_SEC seconds of gameplay, closes the game and
rem writes frametimes.csv, summary.json, report.txt and screenshot.png to OUT_DIR. Edit the block below, then run.
setlocal EnableExtensions

rem ---- configuration ------------------------------------------------------------------------------------------------
set "BUILD_LABEL=vodka-default"
set "GAME_EXE=%USERPROFILE%\Desktop\Vodka\vodka.exe"
set "GAME_ARGS=run "%USERPROFILE%\Desktop\GTA6\game\game_scarlett_master.exe" --execute --console series-s"
set "SETTINGS_FILE=%USERPROFILE%\Desktop\Vodka\data\7952987A\settings.ini"
set "SETTINGS_PROFILE="
set "DURATION_SEC=60"
set "WARMUP_SEC=5"
set "SCREENSHOT_AT=30"
set "TIMEOUT_SEC=300"
set "OUT_DIR=%USERPROFILE%\Desktop\ViceBench-Results\%BUILD_LABEL%"
set "VICEBENCH_EXE=%USERPROFILE%\Desktop\ViceBench\build\Release\ViceBench.exe"
rem --------------------------------------------------------------------------------------------------------------------

if not exist "%VICEBENCH_EXE%" if exist "%~dp0ViceBench.exe" set "VICEBENCH_EXE=%~dp0ViceBench.exe"
if not exist "%VICEBENCH_EXE%" (
    echo ViceBench.exe not found: %VICEBENCH_EXE%
    exit /b 3
)

rem ETW present timing needs administrator rights: ask once through UAC. If that is declined, run anyway and take
rem frame times from window capture instead (summary.json then says frame_source wgc_frame_arrival).
if /i "%~1"=="--elevated" goto run
if "%VICEBENCH_NO_ELEVATE%"=="1" goto run
net session >nul 2>&1 && goto run
set "VB_SELF=%~f0"
powershell -NoProfile -ExecutionPolicy Bypass -Command "try { $p = Start-Process -FilePath $env:VB_SELF -ArgumentList '--elevated' -Verb RunAs -WindowStyle Minimized -PassThru -Wait; exit $p.ExitCode } catch { exit 1223 }"
set "VB_RC=%ERRORLEVEL%"
if not "%VB_RC%"=="1223" exit /b %VB_RC%
echo Administrator rights declined: running without ETW.

:run
"%VICEBENCH_EXE%" --label "%BUILD_LABEL%" --game-exe "%GAME_EXE%" --game-args-env GAME_ARGS --settings-file "%SETTINGS_FILE%" --settings-profile "%SETTINGS_PROFILE%" --duration %DURATION_SEC% --warmup %WARMUP_SEC% --screenshot-at %SCREENSHOT_AT% --timeout %TIMEOUT_SEC% --out "%OUT_DIR%"
exit /b %ERRORLEVEL%
