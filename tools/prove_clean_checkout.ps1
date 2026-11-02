# prove_clean_checkout.ps1 - run developer/BUILDING.md's own steps, in order, in a
# clean copy of Tocco, and keep what each one did (F76 stage 1).
#
# WHY THE GUIDE IS EXECUTED, NOT JUST WRITTEN: a build guide drifts the day after it
# is written, and nobody notices until a stranger follows it. Here every command a
# newcomer is told to type sits in BUILDING.md under a marker line
#     <!-- proof-step: <name> -->
# followed by one ```powershell block. This script reads those blocks out of the
# guide in the copy being proved and runs them exactly as written. If the guide
# and the build disagree, this fails, at the step that is wrong.
#
# Usage (from the clean copy's own folder):
#   pwsh -File tools/prove_clean_checkout.ps1                 # every step
#   pwsh -File tools/prove_clean_checkout.ps1 -From build     # resume at a step
#   pwsh -File tools/prove_clean_checkout.ps1 -List           # show the steps only
# Writes logs/clean-proof-<stamp>.json: each step's command, exit code, duration.

param([string]$From = '', [switch]$List)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$guide = Join-Path $root 'developer/BUILDING.md'
if (-not (Test-Path -LiteralPath $guide)) { Write-Host "  FAILED: developer/BUILDING.md is missing." -ForegroundColor Red; exit 1 }

# One step = the marker's name + the first ```powershell block after it.
function Read-ProofSteps([string]$path) {
    $steps = @(); $name = $null; $inBlock = $false; $lines = @()
    foreach ($line in Get-Content -LiteralPath $path) {
        if (-not $inBlock -and $line -match '^<!--\s*proof-step:\s*([a-z0-9-]+)\s*-->') { $name = $Matches[1]; continue }
        if ($name -and -not $inBlock -and $line -match '^```powershell\s*$') { $inBlock = $true; $lines = @(); continue }
        if ($inBlock -and $line -match '^```\s*$') {
            $steps += [pscustomobject]@{ name = $name; command = ($lines -join "`n") }
            $inBlock = $false; $name = $null; continue
        }
        if ($inBlock) { $lines += $line }
    }
    return $steps
}

$steps = @(Read-ProofSteps $guide)
if ($steps.Count -eq 0) { Write-Host "  FAILED: BUILDING.md has no proof-step markers." -ForegroundColor Red; exit 1 }
if ($List) { $steps | ForEach-Object { "{0,-14} {1}" -f $_.name, ($_.command -replace "`n", ' ; ') }; exit 0 }
if ($From -and -not ($steps.name -contains $From)) { Write-Host "  FAILED: no step named '$From'. Steps: $($steps.name -join ', ')" -ForegroundColor Red; exit 1 }

$identityFile = "$root.CLEAN-CHECKOUT.json"
$record = [ordered]@{
    guide      = 'developer/BUILDING.md'
    copy       = $root
    identity   = if (Test-Path -LiteralPath $identityFile) { Get-Content -LiteralPath $identityFile -Raw | ConvertFrom-Json } else { $null }
    started    = (Get-Date -Format o)
    steps      = @()
}
New-Item -ItemType Directory -Force -Path (Join-Path $root 'logs') | Out-Null
$out = Join-Path $root ("logs/clean-proof-{0}.json" -f (Get-Date -Format 'yyyyMMdd-HHmmss'))
$started = -not $From
$failed = $false
foreach ($step in $steps) {
    if (-not $started -and $step.name -eq $From) { $started = $true }
    if (-not $started) { continue }
    Write-Host "`n=== proof-step $($step.name) ===`n$($step.command)" -ForegroundColor Cyan
    $clock = [System.Diagnostics.Stopwatch]::StartNew()
    Push-Location -LiteralPath $root
    try { & pwsh -NoProfile -Command $step.command; $code = $LASTEXITCODE } finally { Pop-Location }
    $record.steps += [ordered]@{ name = $step.name; command = $step.command; exit = $code; seconds = [math]::Round($clock.Elapsed.TotalSeconds, 1) }
    $record | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $out -Encoding utf8
    if ($code -ne 0) { Write-Host "  STEP FAILED: $($step.name) exited $code. Record: $out" -ForegroundColor Red; $failed = $true; break }
}
$record.finished = (Get-Date -Format o)
$record.result = if ($failed) { 'FAILED' } else { 'PASSED' }
$record | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $out -Encoding utf8
Write-Host "`n  Clean-checkout proof $($record.result). Record: $out" -ForegroundColor ($(if ($failed) { 'Red' } else { 'Green' }))
exit ($(if ($failed) { 1 } else { 0 }))
