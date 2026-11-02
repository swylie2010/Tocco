param (
    [switch]$Asan
)

# MusiqueBox/Tocco test automation script for Windows
#
# Runs unit tests and e2e integration tests for both Debug and Release configs.
# Excludes manual/slow tests by default to serve as a fast and reliable CI gate.

$PSScriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$preflight = Join-Path $PSScriptRoot "preflight.ps1"
if (Test-Path $preflight) {
    & powershell -NoProfile -ExecutionPolicy Bypass -File $preflight -TargetCommand "run_tests"
    if ($LASTEXITCODE -ne 0) {
        Write-Error "[run_tests] Preflight checks failed! Aborting test run."
        exit $LASTEXITCODE
    }
}

$CMakePath = Get-Command cmake -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source
if (-not $CMakePath) {
    $CMakePath = Join-Path $env:USERPROFILE ".platformio\packages\tool-cmake\bin\cmake.exe"
    if (-not (Test-Path $CMakePath)) { Write-Error "[run_tests] CMake 3.20 or newer was not found on PATH. See developer/BUILDING.md."; exit 1 }
}

Write-Host "Using CMake at: $CMakePath"

if ($Asan) {
    Write-Host "Configuring ASan build directory..."
    & $CMakePath -B build-asan -DENABLE_ASAN=ON
    if ($LASTEXITCODE -ne 0) {
        Write-Error "ASan CMake configuration failed!"
        exit $LASTEXITCODE
    }
    Write-Host "Building project targets in ASan (Debug)..."
    & $CMakePath --build build-asan --config Debug -- /p:CL_AdditionalOptions="/FS"
    if ($LASTEXITCODE -ne 0) {
        Write-Error "ASan build failed!"
        exit $LASTEXITCODE
    }
    
    # Locate and copy MSVC ASan runtime DLL so Windows can load it (classic MSVC AddressSanitizer requirement)
    $VSDllPath = Get-ChildItem -Path "C:\Program Files (x86)\Microsoft Visual Studio" -Filter "clang_rt.asan_dynamic-x86_64.dll" -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty FullName
    if ($VSDllPath) {
        Write-Host "Found ASan DLL at: $VSDllPath. Copying to build-asan/Debug/..."
        Copy-Item -Path $VSDllPath -Destination "build-asan/Debug/" -Force
    } else {
        Write-Warning "Could not find MSVC ASan DLL clang_rt.asan_dynamic-x86_64.dll! Running tests might fail if it's not in PATH."
    }

    Write-Host "Running ASan concurrency tests (20 iterations)..."
    for ($i = 1; $i -le 20; $i++) {
        Write-Host "Iteration $i/20..."
        & build-asan/Debug/unit_tests.exe "[concurrency]" -w NoAssertions --rng-seed time
        if ($LASTEXITCODE -ne 0) {
            Write-Error "ASan concurrency test failed on iteration $i!"
            exit $LASTEXITCODE
        }
    }
    Write-Host "ASan tests completed successfully!"
    exit 0
}

Write-Host "Configuring build directory..."
& $CMakePath -B build

if ($LASTEXITCODE -ne 0) {
    Write-Error "CMake configuration failed!"
    exit $LASTEXITCODE
}

# --- DEBUG BUILDING & TESTING ---
Write-Host "Building project targets in Debug..."
& $CMakePath --build build --config Debug -- /p:CL_AdditionalOptions="/FS"

if ($LASTEXITCODE -ne 0) {
    Write-Error "CMake Debug build failed!"
    exit $LASTEXITCODE
}

# Through tools/run_suite.ps1, never the binary directly (R27, Rule 28). A bare run
# reports the cases it REACHED: on 2026-09-02 it printed an ordinary summary over 286
# of 595 registered cases and nothing said the other 309 had never run. The runner
# shards the suite so one bad case costs its own shard, and ends with the count line.
Write-Host "Running Debug unit tests..."
& pwsh -NoProfile -File "$PSScriptRoot/tools/run_suite.ps1" -Config Debug
$suiteExit = $LASTEXITCODE
if ($suiteExit -eq 2) {
    Write-Error "Debug suite: EXECUTED < REGISTERED. Part of the suite never ran - read the SUITE line above. This is red whatever the pass/fail figures say (Rule 28)."
    exit $suiteExit
}
if ($suiteExit -ne 0) {
    Write-Error "Debug unit tests failed!"
    exit $suiteExit
}

# --- E2E INTEGRATION TESTING ---
$PythonExe = ".venv/Scripts/python.exe"
if (-not (Test-Path $PythonExe)) {
    $PythonExe = "python"
}
Write-Host "Using Python at: $PythonExe"

Write-Host "Running E2E MCP tests..."
& $PythonExe tests/e2e/test_mcp_e2e.py
if ($LASTEXITCODE -ne 0) {
    Write-Error "E2E MCP tests failed!"
    exit $LASTEXITCODE
}

Write-Host "Running E2E VST3 tests..."
& $PythonExe tests/e2e/test_vst3_e2e.py
if ($LASTEXITCODE -ne 0) {
    Write-Error "E2E VST3 tests failed!"
    exit $LASTEXITCODE
}

Write-Host "Running E2E Guest Protocol tests..."
& $PythonExe tests/e2e/test_guest_protocol.py
if ($LASTEXITCODE -ne 0) {
    Write-Error "E2E Guest Protocol tests failed!"
    exit $LASTEXITCODE
}

Write-Host "Running E2E Abuse/Robustness tests..."
& $PythonExe tests/e2e/test_abuse.py
if ($LASTEXITCODE -ne 0) {
    Write-Error "E2E Abuse tests failed!"
    exit $LASTEXITCODE
}

Write-Host "Running E2E GUI IPC tests..."
& $PythonExe tests/e2e/test_gui_ipc.py
if ($LASTEXITCODE -ne 0) {
    Write-Error "E2E GUI IPC tests failed!"
    exit $LASTEXITCODE
}

# --- RELEASE BUILDING & TESTING ---
Write-Host "Building project targets in Release..."
& $CMakePath --build build --config Release -- /p:CL_AdditionalOptions="/FS"

if ($LASTEXITCODE -ne 0) {
    Write-Error "CMake Release build failed!"
    exit $LASTEXITCODE
}

Write-Host "Running Release unit tests..."
& pwsh -NoProfile -File "$PSScriptRoot/tools/run_suite.ps1" -Config Release
$suiteExit = $LASTEXITCODE
if ($suiteExit -eq 2) {
    Write-Error "Release suite: EXECUTED < REGISTERED. Part of the suite never ran - read the SUITE line above. This is red whatever the pass/fail figures say (Rule 28)."
    exit $suiteExit
}
if ($suiteExit -ne 0) {
    Write-Error "Release unit tests failed!"
    exit $suiteExit
}

# Rule 27: watch the counter fail, not just pass.
Write-Host "Running the run_suite door fixture..."
& pwsh -NoProfile -File "$PSScriptRoot/tests/door/test_run_suite.ps1" -Config Release
if ($LASTEXITCODE -ne 0) {
    Write-Error "The suite counter's own door fixture failed - the instrument every other proof is read through is not trustworthy."
    exit $LASTEXITCODE
}

Write-Host "Build and all test gates completed successfully!"
