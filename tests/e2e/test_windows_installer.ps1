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
$settingsRoot = Join-Path $env:APPDATA 'Tocco'
New-Item -ItemType Directory -Path $settingsRoot -Force | Out-Null
$settingsSentinel = Join-Path $settingsRoot ('installer-test-' + [guid]::NewGuid().ToString('N') + '.txt')
Set-Content -LiteralPath $settingsSentinel -Value 'Uninstall must preserve application data.'
$settingsHash = (Get-FileHash -LiteralPath $settingsSentinel).Hash
function Run-Setup {
    $process = Start-Process -FilePath $Installer -ArgumentList "/S /D=$application" -WindowStyle Hidden -PassThru
    if (!$process.WaitForExit(300000)) { throw 'Installer exceeded five minutes; inspect the retained test folder.' }
    if ($process.ExitCode -ne 0) { throw "Installer failed: $($process.ExitCode)" }
    if (!(Test-Path -LiteralPath (Join-Path $application 'Tocco.exe'))) { throw 'Application was not installed.' }
    foreach ($runtimeDll in @('msvcp140.dll', 'vcruntime140.dll', 'vcruntime140_1.dll')) {
        if (!(Test-Path -LiteralPath (Join-Path $application $runtimeDll))) { throw "Required runtime was not installed: $runtimeDll" }
    }
    $script:registered = @($keys | Where-Object { Test-Path -LiteralPath $_ })
    if ($script:registered.Count -ne 1) { throw 'Expected exactly one Installed apps entry.' }
    $entry = Get-ItemProperty -LiteralPath $script:registered[0]
    if ($entry.DisplayName -ne 'Tocco Preview (experimental)' -or $entry.UninstallString -notlike '*Uninstall.exe*') { throw 'Incorrect Installed apps entry.' }
}
Run-Setup
. "$PSScriptRoot/../../INSTALL/Setup.ps1" -CheckOnly
if ((Get-ToccoUninstaller) -ne (Join-Path $application 'Uninstall.exe')) { throw 'The setup window cannot find the installed uninstaller.' }
$shell = New-Object -ComObject WScript.Shell
$programs = [Environment]::GetFolderPath('CommonPrograms')
$shortcuts = @(Get-ChildItem -LiteralPath $programs -Filter Tocco.lnk -Recurse -ErrorAction SilentlyContinue | Where-Object { $shell.CreateShortcut($_.FullName).TargetPath -eq (Join-Path $application 'Tocco.exe') })
if ($shortcuts.Count -ne 1) { throw 'Expected one working Start menu shortcut.' }
$removalShortcuts = @(Get-ChildItem -LiteralPath $programs -Filter 'Uninstall Tocco.lnk' -Recurse -ErrorAction SilentlyContinue | Where-Object { $shell.CreateShortcut($_.FullName).TargetPath -eq (Join-Path $application 'Uninstall.exe') })
if ($removalShortcuts.Count -ne 1) { throw 'Expected one clearly named Uninstall Tocco shortcut.' }
$shortcuts += $removalShortcuts
$unowned = Join-Path $application 'user-created-song-sentinel.txt'
Set-Content -LiteralPath $unowned -Value 'Never remove files not installed by the application.'
Run-Setup # Same-version replacement exercises the previous-install uninstall route.
if (!(Test-Path -LiteralPath $unowned)) { throw 'Upgrade removed an unowned file.' }
$uninstaller = Join-Path $application 'Uninstall.exe'
$process = Start-Process -FilePath $uninstaller -ArgumentList "/S _?=$application" -WindowStyle Hidden -PassThru
if (!$process.WaitForExit(300000)) { throw 'Uninstall exceeded five minutes; inspect the retained test folder.' }
if ($process.ExitCode -ne 0) { throw "Uninstaller failed: $($process.ExitCode)" }
foreach ($key in $keys) { if (Test-Path -LiteralPath $key) { throw 'Installed apps entry survived uninstall.' } }
if (Get-ToccoUninstaller) { throw 'The setup window still reports an uninstaller after removal.' }
if (Test-Path -LiteralPath (Join-Path $application 'Tocco.exe')) { throw 'Application survived uninstall.' }
foreach ($runtimeDll in @('msvcp140.dll', 'vcruntime140.dll', 'vcruntime140_1.dll')) {
    if (Test-Path -LiteralPath (Join-Path $application $runtimeDll)) { throw "Application runtime survived uninstall: $runtimeDll" }
}
if (!(Test-Path -LiteralPath $unowned) -or (Get-FileHash -LiteralPath $song).Hash -ne $songHash) { throw 'Uninstall damaged a user file.' }
if (!(Test-Path -LiteralPath $settingsSentinel) -or (Get-FileHash -LiteralPath $settingsSentinel).Hash -ne $settingsHash) { throw 'Uninstall damaged application data.' }
foreach ($shortcut in $shortcuts) { if (Test-Path -LiteralPath $shortcut.FullName) { throw 'Start menu shortcut survived uninstall.' } }
Remove-Item -LiteralPath $settingsSentinel
$result = @{ status = 'passed'; installer = $Installer; installer_sha256 = (Get-FileHash -LiteralPath $Installer -Algorithm SHA256).Hash; test_root = $root; checks = @('install', 'Installed apps registration', 'Start menu shortcut', 'same-version replacement', 'uninstall', 'registration and shortcut removal', 'unowned file and separate song preservation', 'application data preservation') }
$result | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $root 'result.json')
Write-Output "INSTALL/UNINSTALL PASSED: $root"
