# Wrap a built Windows installer in an obvious installation/removal front folder.
param([Parameter(Mandatory)][string]$Installer, [Parameter(Mandatory)][string]$OutputDirectory)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$installerFile = Get-Item -LiteralPath $Installer
$output = [IO.Path]::GetFullPath($OutputDirectory)
if (Test-Path -LiteralPath $output) { throw 'Use a fresh output directory; existing downloads are never overwritten.' }
$front = Join-Path $output 'Tocco/INSTALL'
New-Item -ItemType Directory -Path $front -Force | Out-Null
Copy-Item -LiteralPath (Join-Path $repo 'INSTALL/START HERE.cmd'), (Join-Path $repo 'INSTALL/Setup.ps1'), (Join-Path $repo 'INSTALL/README.txt') -Destination $front
$release = Get-Content -LiteralPath (Join-Path $repo 'INSTALL/release.json') -Raw | ConvertFrom-Json
$release.sha256 = (Get-FileHash -LiteralPath $installerFile.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
Copy-Item -LiteralPath $installerFile.FullName -Destination (Join-Path $front $release.filename)
$release | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $front 'release.json') -Encoding utf8
Set-Content -LiteralPath (Join-Path $output 'Tocco/START HERE.txt') -Value 'Open the INSTALL folder. Open START HERE. Press Push to begin installation. To remove Tocco later, open the same window and press Uninstall Tocco.'
$zip = Join-Path $output 'Tocco-Windows-Install.zip'
Compress-Archive -LiteralPath (Join-Path $output 'Tocco') -DestinationPath $zip -CompressionLevel NoCompression
Write-Output "Installation bundle: $zip"
