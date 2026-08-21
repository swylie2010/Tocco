param (
    [switch]$Asan
)

# MusiqueBox/Tocco test automation script for Windows
#
# Runs unit tests and e2e integration tests for both Debug and Release configs.
# Excludes manual/slow tests by default to serve as a fast and reliable CI gate.

$CMakePath = Get-Command cmake -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source
if (-not $CMakePath) {
    $CMakePath = "C:\Users\user\.platformio\packages\tool-cmake\bin\cmake.exe"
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

Write-Host "Running Debug unit tests..."
$env:TOCCO_NO_STDOUT_REDIRECT = "1"
& build/Debug/unit_tests.exe -w NoAssertions
$env:TOCCO_NO_STDOUT_REDIRECT = $null

if ($LASTEXITCODE -ne 0) {
    Write-Error "Debug unit tests failed!"
    exit $LASTEXITCODE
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
& build/Release/unit_tests.exe -w NoAssertions

if ($LASTEXITCODE -ne 0) {
    Write-Error "Release unit tests failed!"
    exit $LASTEXITCODE
}

Write-Host "Build and all test gates completed successfully!"
