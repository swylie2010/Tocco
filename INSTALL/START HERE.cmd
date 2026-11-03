@echo off
setlocal
powershell.exe -NoLogo -NoProfile -STA -WindowStyle Hidden -ExecutionPolicy Bypass -File "%~dp0Setup.ps1"
if errorlevel 1 (
  echo Tocco setup could not open. Please read README.txt in this folder.
  pause
)
