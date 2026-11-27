@echo off
setlocal
cd /d "%~dp0"
echo [CommandCore] Running system-wide installer...
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" %*
set "EXITCODE=%ERRORLEVEL%"
if "%EXITCODE%" NEQ "0" (
    echo [CommandCore] Installation process ended with code %EXITCODE%.
)
echo %cmdcmdline% | findstr /i /c:"%~nx0" >nul 2>&1
if "%ERRORLEVEL%"=="0" (
    pause
)
exit /b %EXITCODE%
