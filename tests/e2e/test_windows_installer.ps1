# Disposable installation cycle for Tocco-Setup.exe (R32). Run through run.ps1; no administrator needed.
#
# WHY THIS EXISTS: Sowily, 2026-11-04: "I want it to be so easy a 6 year old could install it."
# The installer is per-user (no Windows permission box) and asks nothing. This proves, on the
# real installer file, what a person would otherwise find out the hard way:
#   install -> exactly one "Tocco" in Settings > Apps, one Start-menu entry, the AI connector
#   and its saved tool list beside the app, the Windows runtime present;
#   install again -> replaces the old copy silently, never touches a file the person put there;
#   uninstall -> program, entry and shortcut gone; songs, settings and unowned files untouched.
# The upgrade from the old all-users "Tocco Preview" needs administrator approval and the old
# installer; it is a separate check (developer/RELEASING.md section 4).
param([Parameter(Mandatory)][string]$Installer)
$ErrorActionPreference = 'Stop'

$key = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Tocco'
# Refuse rather than replace someone's real Tocco: this test installs and removes one.
if (Test-Path -LiteralPath $key) { throw "A Tocco is already installed for this user ($key); refusing to replace it." }
$Installer = (Resolve-Path -LiteralPath $Installer).Path
$root = Join-Path $env:TEMP ('Tocco-install-proof-' + [guid]::NewGuid().ToString('N'))
$application = Join-Path $root 'application'
$songs = Join-Path $root 'songs'
New-Item -ItemType Directory -Path $songs | Out-Null
$song = Join-Path $songs 'keep-my-song.txt'
Set-Content -LiteralPath $song -Value 'Uninstalling must preserve this song.'
$songHash = (Get-FileHash -LiteralPath $song).Hash
$settingsRoot = Join-Path $env:APPDATA 'Tocco'
New-Item -ItemType Directory -Path $settingsRoot -Force | Out-Null
$settingsSentinel = Join-Path $settingsRoot ('installer-test-' + [guid]::NewGuid().ToString('N') + '.txt')
Set-Content -LiteralPath $settingsSentinel -Value 'Uninstalling must preserve application data.'
$settingsHash = (Get-FileHash -LiteralPath $settingsSentinel).Hash
$startMenu = Join-Path ([Environment]::GetFolderPath('Programs')) 'Tocco.lnk'

function Wait-Exit($process, $what) {
    # Rule 23: nothing waits forever.
    if (!$process.WaitForExit(300000)) { throw "$what exceeded five minutes; inspect $root." }
    if ($process.ExitCode -ne 0) { throw "$what failed with exit code $($process.ExitCode)." }
}

function Run-Setup {
    Wait-Exit (Start-Process -FilePath $Installer -ArgumentList "/S /D=$application" -WindowStyle Hidden -PassThru) 'Installer'
    foreach ($file in @('Tocco.exe', 'tocco-mcp.exe', 'tools-catalogue.json', 'msvcp140.dll', 'vcruntime140.dll', 'vcruntime140_1.dll')) {
        if (!(Test-Path -LiteralPath (Join-Path $application $file))) { throw "Not installed: $file" }
    }
    $entry = Get-ItemProperty -LiteralPath $key
    if ($entry.DisplayName -ne 'Tocco') { throw "Settings > Apps shows '$($entry.DisplayName)', not 'Tocco'." }
    if ($entry.UninstallString -notlike '*Uninstall.exe*') { throw 'The Settings > Apps entry has no working Uninstall.' }
    $shell = New-Object -ComObject WScript.Shell
    if (!(Test-Path -LiteralPath $startMenu) -or $shell.CreateShortcut($startMenu).TargetPath -ne (Join-Path $application 'Tocco.exe')) {
        throw 'Expected one Start-menu entry named Tocco that opens the installed Tocco.'
    }
    $others = @(Get-ChildItem -LiteralPath (Split-Path $startMenu) -Filter '*Tocco*' -Recurse -ErrorAction SilentlyContinue | Where-Object { $_.FullName -ne $startMenu })
    if ($others.Count -ne 0) { throw "Extra Start-menu items: $($others.FullName -join ', ')" }
}

Run-Setup
$checks = @('install', 'one Settings > Apps entry named Tocco', 'one Start-menu entry', 'AI connector and saved tool list installed', 'runtime DLLs installed')
$unowned = Join-Path $application 'user-created-song-sentinel.txt'
Set-Content -LiteralPath $unowned -Value 'Never remove files not installed by Tocco.'
Run-Setup   # a second install replaces the first without asking
if (!(Test-Path -LiteralPath $unowned)) { throw 'Reinstalling removed a file Tocco did not install.' }
$checks += 'silent replacement keeps unowned files'

Wait-Exit (Start-Process -FilePath (Join-Path $application 'Uninstall.exe') -ArgumentList "/S _?=$application" -WindowStyle Hidden -PassThru) 'Uninstaller'
if (Test-Path -LiteralPath $key) { throw 'The Settings > Apps entry survived uninstall.' }
if (Test-Path -LiteralPath $startMenu) { throw 'The Start-menu entry survived uninstall.' }
foreach ($file in @('Tocco.exe', 'tocco-mcp.exe', 'tools-catalogue.json', 'vcruntime140.dll')) {
    if (Test-Path -LiteralPath (Join-Path $application $file)) { throw "Survived uninstall: $file" }
}
if (!(Test-Path -LiteralPath $unowned) -or (Get-FileHash -LiteralPath $song).Hash -ne $songHash) { throw 'Uninstall damaged a user file.' }
if (!(Test-Path -LiteralPath $settingsSentinel) -or (Get-FileHash -LiteralPath $settingsSentinel).Hash -ne $settingsHash) { throw 'Uninstall damaged application data.' }
Remove-Item -LiteralPath $settingsSentinel
$checks += 'uninstall removes program, entry and shortcut', 'songs, settings and unowned files preserved'

$result = @{ status = 'passed'; installer = $Installer; installer_sha256 = (Get-FileHash -LiteralPath $Installer -Algorithm SHA256).Hash
             installer_bytes = (Get-Item -LiteralPath $Installer).Length; test_root = $root; checks = $checks }
$result | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $root 'result.json')
Write-Output "INSTALL/UNINSTALL PASSED: $root"
