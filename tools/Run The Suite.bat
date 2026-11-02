@echo off
cd /d "%~dp0.."
echo Running the whole unit-test suite in Release, as 16 shards. About six minutes.
echo The LAST line is the one that matters: if the two numbers differ, the run is red.
echo.
pwsh -NoProfile -File tools\run_suite.ps1 -Config Release
echo.
echo Read the SUITE line above. "executed N of N" means the whole suite ran.
pause
