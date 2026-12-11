@echo off
chcp 65001 >nul
title Uninstall FrameFX
echo Remove FrameFX from the Steam Frame
echo ===================================
echo Removes FrameFX and every file it created, settings included.
echo.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0packaging\deploy.ps1" -Uninstall %*
echo.
if errorlevel 1 (echo Uninstall FAILED, see the messages above.) else (echo Done.)
pause
