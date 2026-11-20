@echo off
chcp 65001 >nul
title Install FrameFX
echo Install FrameFX on the Steam Frame
echo ==================================
echo The headset must be on, with Developer Mode and SSH enabled.
echo.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0packaging\deploy.ps1" %*
echo.
if errorlevel 1 (echo Installation FAILED, see the messages above.) else (echo Done. Restart SteamVR on the headset.)
pause
