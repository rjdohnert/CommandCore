@echo off
REM CommandCore Amalgamation Script (.bat wrapper)
setlocal
cd /d "%~dp0.."
powershell -NoProfile -ExecutionPolicy Bypass -File "tools\amalgamate.ps1"
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] Amalgamation failed with code %ERRORLEVEL%.
    exit /b %ERRORLEVEL%
)
echo [CommandCore] Amalgamation complete.
exit /b 0
