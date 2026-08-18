# MusiqueBox packaging script (Phase 6 polish, P6.6).
#
# Builds a Release binary and zips it with the runtime assets it actually
# reads at startup (assets/presets - see CommandVocabulary.h /
# MainComponent.cpp, which fall back to a directory next to the exe when the
# working directory doesn't have one), so the result runs on a machine that
# isn't this dev box, not just from this repo checkout.

$ErrorActionPreference = "Stop"

# Dynamically locate CMake path, falling back to PlatformIO's CMake if not in PATH
$CMakePath = Get-Command cmake -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source
if (-not $CMakePath) {
    $CMakePath = "C:\Users\user\.platformio\packages\tool-cmake\bin\cmake.exe"
}

function Get-MusiqueBoxVersion {
    $versionLine = Select-String -Path "src/common/Version.h" -Pattern 'return "([^"]+)"'
    return $versionLine.Matches[0].Groups[1].Value
}

Write-Host "Configuring and building Release..."
& $CMakePath -B build
if ($LASTEXITCODE -ne 0) { Write-Error "CMake configuration failed!"; exit $LASTEXITCODE }
& $CMakePath --build build --config Release
if ($LASTEXITCODE -ne 0) { Write-Error "Release build failed!"; exit $LASTEXITCODE }

$version = Get-MusiqueBoxVersion
$stageName = "Tocco-$version-win64"
$stageDir = "dist/$stageName"

Write-Host "Staging package at $stageDir..."
if (Test-Path $stageDir) { Remove-Item -Recurse -Force $stageDir }
New-Item -ItemType Directory -Force -Path $stageDir | Out-Null

$requiredFiles = @(
    "build/Release/Tocco.exe",
    "build/Release/verovio.dll",
    "thirdparty/verovio/data",
    "THIRD-PARTY-NOTICES.txt"
)
$requiredSounds = @("acoustic_piano", "electric_piano", "bass", "strings", "drum_kit")
foreach ($snd in $requiredSounds) {
    $sndDir = "assets/sounds/$snd"
    if (-not (Test-Path $sndDir)) {
        Write-Error "Error: Required sound library directory missing: $sndDir"
        exit 1
    }
}
foreach ($file in $requiredFiles) {
    if (-not (Test-Path $file)) {
        Write-Error "Error: Required file or folder missing: $file"
        exit 1
    }
}

Copy-Item "build/Release/Tocco.exe" -Destination $stageDir
Copy-Item "build/Release/verovio.dll" -Destination $stageDir
Copy-Item "thirdparty/verovio/data" -Destination "$stageDir/data" -Recurse
Copy-Item "assets" -Destination "$stageDir/assets" -Recurse -Exclude "*.rc", "mock_*.json"
Copy-Item "guest" -Destination "$stageDir/guest" -Recurse
Copy-Item "GUIDE.md" -Destination $stageDir -ErrorAction SilentlyContinue
Copy-Item "README.md" -Destination $stageDir -ErrorAction SilentlyContinue
Copy-Item "THIRD-PARTY-NOTICES.txt" -Destination $stageDir

# Post-copy recursive scrub of mock_*.json to make sure they are deleted from staging directory
Get-ChildItem -Path "$stageDir" -Filter "mock_*.json" -Recurse | Remove-Item -Force

@"
Tocco $version

Requirements:
- Windows 10/11 64-bit
- Microsoft Visual C++ Redistributable (x64), if not already installed:
  https://aka.ms/vs/17/release/vc_redist.x64.exe

Run Tocco.exe from this folder. 

IMPORTANT:
- The assets/ folder must stay next to the exe (it holds the built-in instrument presets).
- The data/ folder must stay next to the exe (it holds the Verovio SMuFL music notation fonts).
- The verovio.dll library must stay next to the exe.
"@ | Out-File -FilePath "$stageDir/README_DISTRIBUTION.txt" -Encoding utf8

$zipPath = "dist/$stageName.zip"
if (Test-Path $zipPath) { Remove-Item -Force $zipPath }
Compress-Archive -Path $stageDir -DestinationPath $zipPath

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

Write-Host "Packaged: $zipPath"
