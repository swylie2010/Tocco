# Production packaging route. Invoke through the governed run door:
# pwsh -File run.ps1 -TimeoutMinutes 90 pwsh -File package.ps1 [-SkipBuild]
# Each run owns a fresh artifact directory; no previous package is overwritten.
[CmdletBinding()]
param([switch]$SkipBuild, [switch]$PortableOnly)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$repo = $PSScriptRoot
Set-Location -LiteralPath $repo
$cmakeCommand = Get-Command cmake -ErrorAction SilentlyContinue
$cmake = if ($cmakeCommand) { $cmakeCommand.Source } else {
    Join-Path $env:USERPROFILE '.platformio/packages/tool-cmake/bin/cmake.exe'
}
$cpack = Join-Path (Split-Path $cmake) 'cpack.exe'
if (!(Test-Path -LiteralPath $cmake) -or !(Test-Path -LiteralPath $cpack)) { throw 'CMake/CPack is unavailable.' }
# R32: nothing shipped may still call Tocco a preview / experimental / MVP.
& python -I (Join-Path $repo 'tools/check_plain_name.py')
if ($LASTEXITCODE -ne 0) { throw 'check_plain_name refused the package (see the places it lists).' }
$installer = if ($PortableOnly) { 'OFF' } else { 'ON' }
& $cmake -S $repo -B (Join-Path $repo 'build') "-DTOCCO_BUILD_INSTALLER=$installer"
if ($LASTEXITCODE -ne 0) { throw "Package configure failed ($LASTEXITCODE)." }
if (!$SkipBuild) {
    & $cmake --build (Join-Path $repo 'build') --config Release --target Tocco
    if ($LASTEXITCODE -ne 0) { throw "Package build failed ($LASTEXITCODE)." }
}
$stamp = (Get-Date -Format 'yyyyMMdd-HHmmss') + '-' + [guid]::NewGuid().ToString('N').Substring(0,8)
$artifactRoot = Join-Path $repo "dist/package-$stamp"
New-Item -ItemType Directory -Path $artifactRoot | Out-Null
& $cpack --config (Join-Path $repo 'build/CPackConfig.cmake') -C Release -B $artifactRoot
if ($LASTEXITCODE -ne 0) { throw "CPack failed ($LASTEXITCODE); partial output retained at $artifactRoot" }
$zips = @(Get-ChildItem -LiteralPath $artifactRoot -Filter 'Tocco-*.zip' -File)
if ($zips.Count -ne 1) { throw "Expected one newly generated ZIP, found $($zips.Count)." }
# R32: the one file a person downloads, named as the README links to it.
$installers = @(Get-ChildItem -LiteralPath $artifactRoot -Filter 'Tocco-Setup.exe' -File)
if ($installers.Count -and $installers[0].Length -ge 2GB) { throw "Tocco-Setup.exe is $([math]::Round($installers[0].Length / 1GB, 2)) GB; a GitHub release asset must be under 2 GB." }
if (!$PortableOnly -and $installers.Count -ne 1) { throw 'Required Windows installer is missing.' }
# Keep executable/cwd ancestry outside the checkout: development fallbacks cannot find it.
$extract = Join-Path ([IO.Path]::GetTempPath()) ('Tocco-F52-runtime-' + $stamp)
Expand-Archive -LiteralPath $zips[0].FullName -DestinationPath $extract
$manifests = @(Get-ChildItem -LiteralPath $extract -Filter 'package-manifest.json' -Recurse -File)
if ($manifests.Count -ne 1) { throw 'Package must contain exactly one install manifest.' }
$installed = $manifests[0].Directory.FullName
$manifest = Get-Content -LiteralPath $manifests[0].FullName -Raw | ConvertFrom-Json
if ($manifest.schema -ne 1 -or $manifest.application -ne 'Tocco') { throw 'Incompatible install manifest.' }
$seen = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
foreach ($row in $manifest.files) {
    $relative = [string]$row.path
    $file = [IO.Path]::GetFullPath((Join-Path $installed $relative))
    if (!$file.StartsWith($installed + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase) -or !$seen.Add($relative)) {
        throw "Unsafe/duplicate manifest path: $relative"
    }
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) { throw "Installed file missing: $relative" }
    if ((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLowerInvariant() -ne $row.sha256) { throw "Installed hash mismatch: $relative" }
    if ((Get-Item -LiteralPath $file).Length -ne $row.bytes) { throw "Installed length mismatch: $relative" }
}
$actual = @(Get-ChildItem -LiteralPath $installed -Recurse -File | Where-Object { $_.Name -ne 'package-manifest.json' })
if ($actual.Count -ne $seen.Count) { throw 'Installed file inventory differs from the manifest.' }
if (@($actual | Where-Object { $_.Name -like '*mock_*' -or $_.Name -eq 'Tocco_testing.exe' -or $_.Name -eq 'ToccoMovieFaultWorker.exe' }).Count) { throw 'Testing content leaked into production package.' }
foreach ($binary in @('Tocco.exe','verovio.dll','ToccoMovieWorker.exe')) {
    if (!$seen.Contains($binary)) { throw "Required binary missing: $binary" }
    if ((Get-FileHash -LiteralPath (Join-Path $installed $binary)).Hash -ne (Get-FileHash -LiteralPath (Join-Path $repo "build/Release/$binary")).Hash) {
        throw "Packaged binary differs from the Release build: $binary"
    }
}
foreach ($required in @('tocco-mcp.exe', 'tools-catalogue.json', 'developer/FIRST-SONG.md', 'msvcp140.dll', 'vcruntime140.dll', 'vcruntime140_1.dll')) {
    if (!$seen.Contains($required)) { throw "Required file missing from the package: $required" }
}
# Compare to source assets too: a self-consistent manifest cannot excuse an omission.
foreach ($source in Get-ChildItem -LiteralPath (Join-Path $repo 'assets') -Recurse -File) {
    if ($source.Extension -eq '.rc' -or $source.Name -like 'mock_*.json') { continue }
    $relative = [IO.Path]::GetRelativePath($repo, $source.FullName).Replace('\','/')
    if ($relative -match '\.versions/') { continue }
    if (!$seen.Contains($relative)) { throw "Source asset omitted: $relative" }
    if ((Get-FileHash -LiteralPath $source.FullName).Hash -ne (Get-FileHash -LiteralPath (Join-Path $installed $relative)).Hash) { throw "Source asset changed in package: $relative" }
}
$identity = [ordered]@{
    artifact = $zips[0].FullName; sha256 = (Get-FileHash -LiteralPath $zips[0].FullName).Hash.ToLowerInvariant()
    installed = $installed; manifest_sha256 = (Get-FileHash -LiteralPath $manifests[0].FullName).Hash.ToLowerInvariant()
    executable_sha256 = (Get-FileHash -LiteralPath (Join-Path $installed 'Tocco.exe')).Hash.ToLowerInvariant()
    verified_files = $seen.Count; status = 'verified'; build_skipped = [bool]$SkipBuild
    portable_only = [bool]$PortableOnly
    installer = if ($installers.Count) { $installers[0].FullName } else { $null }
    installer_sha256 = if ($installers.Count) { (Get-FileHash -LiteralPath $installers[0].FullName -Algorithm SHA256).Hash.ToLowerInvariant() } else { $null }
    installer_validation = if ($installers.Count) { 'built; Windows install/uninstall cycle requires separate qualification' } else { 'not built' }
}
$identity | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $artifactRoot 'identity.json') -Encoding utf8
Write-Host "PACKAGE VERIFIED: $($seen.Count) files; $($zips[0].FullName)"
Write-Host "CLEAN RUNTIME: $installed"
