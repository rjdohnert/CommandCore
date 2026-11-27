@echo off
REM CommandCore (cmdc) Build Script for Windows
REM Usage:
REM   build.bat                 - Builds amalgamation and verifies modules (default)
REM   build.bat modular         - Builds directly from src\modules\*.c
REM   build.bat amalgamation    - Builds directly from src\cmdc.c
REM   build.bat clean           - Cleans bin\ output directory
REM   build.bat debug           - Builds Debug binary

setlocal EnableDelayedExpansion

set TARGET=all
set CONFIG=Release

if /I "%1"=="clean" (
    powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build.ps1" -Target clean
    exit /b %ERRORLEVEL%
)

if /I "%1"=="modular" (
    set TARGET=modular
)
if /I "%1"=="amalgamation" (
    set TARGET=amalgamation
)
if /I "%1"=="debug" (
    set CONFIG=Debug
)
if /I "%2"=="debug" (
    set CONFIG=Debug
)

powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build.ps1" -Target %TARGET% -Config %CONFIG%
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] CommandCore build failed with code %ERRORLEVEL%.
    exit /b %ERRORLEVEL%
)

exit /b 0
