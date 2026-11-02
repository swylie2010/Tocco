@echo off
cd /d "%~dp0.."
echo Running the whole unit-test suite in DEBUG, as 16 shards. About ten minutes.
echo Debug is the slower, stricter build. It could not finish at all before 2026-09-03.
echo The LAST line is the one that matters: if the two numbers differ, the run is red.
echo.
pwsh -NoProfile -File tools\run_suite.ps1 -Config Debug
echo.
echo Read the SUITE line above. "executed N of N" means the whole suite ran.
pause
