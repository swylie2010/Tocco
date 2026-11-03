# Exercise file verification without installing or removing the user's application.
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/../../INSTALL/Setup.ps1" -CheckOnly
$fake = Join-Path $env:TEMP ('tocco-invalid-setup-' + [guid]::NewGuid().ToString('N') + '.exe')
try {
    Set-Content -LiteralPath $fake -Value 'This is not an installer.'
    $refused = $false
    try { Test-ToccoInstaller $fake } catch { $refused = $_.Exception.Message -like '*does not match*' }
    if (!$refused) { throw 'An incorrect installer was accepted.' }
    $refused = $false
    try { Test-ToccoInstaller ($fake + '.missing') } catch { $refused = $_.Exception.Message -like '*missing*' }
    if (!$refused) { throw 'A missing installer was accepted.' }
    Write-Output 'PASS: wrong and missing installers refused before execution.'
} finally { Remove-Item -LiteralPath $fake -ErrorAction SilentlyContinue }
