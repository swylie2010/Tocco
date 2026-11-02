# Disposable installation cycle. Run from an elevated PowerShell through run.ps1.
param([Parameter(Mandatory)][string]$Installer)
$ErrorActionPreference = 'Stop'
$admin = [Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
if (!$admin.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'Windows administrator approval is required for this install/uninstall test.' }
$keys = @('HKLM:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Tocco Preview', 'HKLM:\Software\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\Tocco Preview', 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Tocco Preview')
foreach ($key in $keys) { if (Test-Path -LiteralPath $key) { throw "An existing installation is registered; refusing to replace it: $key" } }
$Installer = (Resolve-Path -LiteralPath $Installer).Path
$root = Join-Path $env:TEMP ('Tocco-uninstall-proof-' + [guid]::NewGuid().ToString('N'))
$application = Join-Path $root 'application'
$songs = Join-Path $root 'songs'
New-Item -ItemType Directory -Path $songs | Out-Null
$song = Join-Path $songs 'keep-my-song.txt'
Set-Content -LiteralPath $song -Value 'Uninstaller must preserve this independent song sentinel.'
$songHash = (Get-FileHash -LiteralPath $song).Hash
function Run-Setup {
    $process = Start-Process -FilePath $Installer -ArgumentList "/S /D=$application" -WindowStyle Hidden -PassThru
    if (!$process.WaitForExit(300000)) { throw 'Installer exceeded five minutes; inspect the retained test folder.' }
    if ($process.ExitCode -ne 0) { throw "Installer failed: $($process.ExitCode)" }
    if (!(Test-Path -LiteralPath (Join-Path $application 'Tocco.exe'))) { throw 'Application was not installed.' }
    $script:registered = @($keys | Where-Object { Test-Path -LiteralPath $_ })
    if ($script:registered.Count -ne 1) { throw 'Expected exactly one Installed apps entry.' }
    $entry = Get-ItemProperty -LiteralPath $script:registered[0]
    if ($entry.DisplayName -ne 'Tocco Preview (experimental)' -or $entry.UninstallString -notlike '*Uninstall.exe*') { throw 'Incorrect Installed apps entry.' }
}
Run-Setup
$unowned = Join-Path $application 'user-created-song-sentinel.txt'
Set-Content -LiteralPath $unowned -Value 'Never remove files not installed by the application.'
Run-Setup # Same-version replacement exercises the previous-install uninstall route.
if (!(Test-Path -LiteralPath $unowned)) { throw 'Upgrade removed an unowned file.' }
$uninstaller = Join-Path $application 'Uninstall.exe'
$process = Start-Process -FilePath $uninstaller -ArgumentList "/S _?=$application" -WindowStyle Hidden -PassThru
if (!$process.WaitForExit(300000)) { throw 'Uninstall exceeded five minutes; inspect the retained test folder.' }
if ($process.ExitCode -ne 0) { throw "Uninstaller failed: $($process.ExitCode)" }
foreach ($key in $keys) { if (Test-Path -LiteralPath $key) { throw 'Installed apps entry survived uninstall.' } }
if (Test-Path -LiteralPath (Join-Path $application 'Tocco.exe')) { throw 'Application survived uninstall.' }
if (!(Test-Path -LiteralPath $unowned) -or (Get-FileHash -LiteralPath $song).Hash -ne $songHash) { throw 'Uninstall damaged a user file.' }
$result = @{ status = 'passed'; installer = $Installer; installer_sha256 = (Get-FileHash -LiteralPath $Installer -Algorithm SHA256).Hash; test_root = $root; checks = @('install', 'Installed apps registration', 'same-version replacement', 'uninstall', 'registration removal', 'unowned file and separate song preservation') }
$result | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $root 'result.json')
Write-Output "INSTALL/UNINSTALL PASSED: $root"
