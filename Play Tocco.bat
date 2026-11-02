@echo off
rem ============================================================
rem  Play Tocco  —  the ONE way to open Tocco.
rem
rem  This does two things, every time, in order:
rem    1. REBUILDS the Release app from the current source code
rem       (through run.ps1, the repo's one-door runner: it closes
rem       any old Tocco, caps memory use, logs, and times out
rem       safely). If the code hasn't changed, this takes seconds.
rem    2. OPENS the freshly built app.
rem
rem  RESULT: what you are testing is ALWAYS the latest fixes on
rem  this machine. A stale copy can no longer reach your ears.
rem
rem  If the build fails, nothing opens — you get the log path
rem  instead. A failed build is a finding: hand it to the next
rem  coding session rather than testing around it.
rem ============================================================
cd /d "%~dp0"

echo.
echo  Bringing Tocco up to date with the latest fixes...
echo  (seconds if nothing changed; a few minutes after new work)
echo.
rem  --target Tocco: build the APP, and only the app.
rem
rem  WHY: this line used to build the default target, ALL_BUILD, which drags in
rem  the 130-file unit_tests binary as well. On 2026-09-06 that took longer than
rem  the 20-minute cap twice in a row, run.ps1 killed it both times, and Tocco
rem  never opened -- Sowily could not start his own app. The test binary is the
rem  coding session's business, not his; he is waiting to sing.
pwsh -NoProfile -ExecutionPolicy Bypass -File run.ps1 -TimeoutMinutes 45 cmake --build build --config Release --target Tocco
if errorlevel 1 (
    echo.
    echo  ============================================================
    echo   BUILD FAILED - Tocco was NOT opened, on purpose.
    echo   The latest code does not compile, so there is nothing
    echo   trustworthy to test. Read the newest file in logs\ or
    echo   hand this to the next coding session:
    echo     "Play Tocco.bat failed to build Release - read the log."
    echo  ============================================================
    echo.
    pause
    exit /b 1
)

set "MY_DIR=%~dp0"
if "%MY_DIR:~-1%"=="\" set "MY_DIR=%MY_DIR:~0,-1%"
pwsh -NoProfile -ExecutionPolicy Bypass -File "%MY_DIR%\tools\open_tocco_gui.ps1" -ProjectRoot "%MY_DIR%"
if errorlevel 1 (
    echo.
    echo  ============================================================
    echo   FAILED TO OPEN TOCCO GUI - Read the error above.
    echo  ============================================================
    echo.
    pause
    exit /b 1
)

