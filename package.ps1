# MusiqueBox packaging script (Phase 6 polish, P6.6 / Milestone F12).
#
# Builds a Release binary and packages it with CPack into portable ZIP
# and NSIS installer installers.

$ErrorActionPreference = "Stop"

# Dynamically locate CMake path, falling back to PlatformIO's CMake if not in PATH
$CMakePath = Get-Command cmake -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source
if (-not $CMakePath) {
    $CMakePath = "C:\Users\user\.platformio\packages\tool-cmake\bin\cmake.exe"
}
$CPackPath = Get-Command cpack -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source
if (-not $CPackPath) {
    $CPackPath = Join-Path (Split-Path $CMakePath) "cpack.exe"
}

function Get-MusiqueBoxVersion {
    $versionLine = Select-String -Path "src/common/Version.h" -Pattern 'return "([^"]+)"'
    return $versionLine.Matches[0].Groups[1].Value
}

Write-Host "Configuring and building Release via run.ps1 wrapper..."
pwsh -File run.ps1 -Command "$CMakePath -B build"
if ($LASTEXITCODE -ne 0) { Write-Error "CMake configuration failed!"; exit $LASTEXITCODE }

pwsh -File run.ps1 -Command "$CMakePath --build build --config Release"
if ($LASTEXITCODE -ne 0) { Write-Error "Release build failed!"; exit $LASTEXITCODE }

$version = Get-MusiqueBoxVersion
$distDir = "dist"
if (-not (Test-Path $distDir)) { New-Item -ItemType Directory -Force -Path $distDir | Out-Null }

Write-Host "Running CPack to generate ZIP and NSIS installer..."
Set-Location build
& $CPackPath -C Release
$cpackExit = $LASTEXITCODE
Set-Location ..

if ($cpackExit -ne 0) {
    Write-Error "CPack failed with exit code $cpackExit!"
    exit $cpackExit
}

# Move generated artifacts to dist/ if CPack dropped them in build/ or repo root
Get-ChildItem -Path "build" -Filter "Tocco-*.zip" | Move-Item -Destination $distDir -Force -ErrorAction SilentlyContinue
Get-ChildItem -Path "build" -Filter "Tocco-*.exe" | Move-Item -Destination $distDir -Force -ErrorAction SilentlyContinue
Get-ChildItem -Path "." -Filter "Tocco-*.zip" | Move-Item -Destination $distDir -Force -ErrorAction SilentlyContinue
Get-ChildItem -Path "." -Filter "Tocco-*.exe" | Move-Item -Destination $distDir -Force -ErrorAction SilentlyContinue

$zipPath = Get-ChildItem -Path $distDir -Filter "Tocco-*.zip" | Select-Object -First 1 -ExpandProperty FullName
$nsisPath = Get-ChildItem -Path $distDir -Filter "Tocco-*.exe" | Select-Object -First 1 -ExpandProperty FullName

# Unzip and inspect assertion that fails the packaging step if any mock_* file is inside
Write-Host "Verifying zip package does not contain mock files..."
$tempUnzipDir = "dist/temp_unzip"
if (Test-Path $tempUnzipDir) { Remove-Item -Recurse -Force $tempUnzipDir }
Expand-Archive -Path $zipPath -DestinationPath $tempUnzipDir
$mockFiles = Get-ChildItem -Path $tempUnzipDir -Filter "*mock_*" -Recurse
if ($mockFiles.Count -gt 0) {
    Write-Error "Package validation failed: mock files were found inside the zip package! Found: $($mockFiles | Select-Object -ExpandProperty FullName)"
    Remove-Item -Recurse -Force $tempUnzipDir
    exit 1
}
Remove-Item -Recurse -Force $tempUnzipDir
Write-Host "Package validation passed! No mock files inside."

Write-Host "`nPackaging completed successfully!"
if ($zipPath) { Write-Host "ZIP Artifact: $zipPath" }
if ($nsisPath) { Write-Host "NSIS Installer Artifact: $nsisPath" }

