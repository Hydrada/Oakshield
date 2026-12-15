@echo off
setlocal
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0LaunchOakshield.ps1" %*
if errorlevel 1 (
    echo.
    pause
)
