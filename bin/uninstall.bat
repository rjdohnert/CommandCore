@echo off
setlocal
cd /d "%~dp0"
echo [CommandCore] Running system-wide uninstaller...
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" -Uninstall %*
set "EXITCODE=%ERRORLEVEL%"
if "%EXITCODE%" NEQ "0" (
    echo [CommandCore] Uninstallation process ended with code %EXITCODE%.
)
echo %cmdcmdline% | findstr /i /c:"%~nx0" >nul 2>&1
if "%ERRORLEVEL%"=="0" (
    pause
)
exit /b %EXITCODE%
