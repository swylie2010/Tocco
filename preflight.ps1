# preflight.ps1 - clear the runway before any build or test run.
#
# WHY THIS EXISTS: a hung run leaves zombies behind (Tocco.exe, unit_tests.exe,
# an e2e python harness). Zombies keep .exe files locked, which makes the NEXT
# run's link step hang or fail mysteriously — so one hung run plants the next.
# This script breaks that chain. It is called automatically by run.ps1;
# you rarely need to run it by hand.
#
# It never touches processes outside this project: only Tocco's own binaries
# and python processes whose command line points at this repo's tests/.

param(
    [string]$TargetCommand = ""
)

$ErrorActionPreference = "SilentlyContinue"
$repoRoot = Split-Path -Parent $MyInvocation.MyCommand.Path

Write-Host "[preflight] Clearing stale project processes..."

# 1. Kill stale test binaries by name, and ONLY headless Tocco processes.
$unitTestProcs = Get-Process -Name "unit_tests" -ErrorAction SilentlyContinue
foreach ($p in $unitTestProcs) {
    Write-Host "[preflight] Killing stale unit_tests (PID $($p.Id))"
    Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
}

$toccoCim = Get-CimInstance Win32_Process -Filter "Name = 'Tocco.exe' OR Name = 'Tocco'" -ErrorAction SilentlyContinue
foreach ($p in $toccoCim) {
    $cmd = $p.CommandLine
    if ($cmd -and ($cmd -like "*--headless*" -or $cmd -like "*--mcp*")) {
        Write-Host "[preflight] Killing headless Tocco zombie (PID $($p.ProcessId))"
        Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue
    } else {
        Write-Host "[preflight] Preserving visible Tocco GUI process (PID $($p.ProcessId))"
    }
}

# 2. Kill python processes that are running THIS repo's e2e tests (and only those).
$pyProcs = Get-CimInstance Win32_Process -Filter "Name = 'python.exe' OR Name = 'py.exe'" |
    Where-Object { $_.CommandLine -and ($_.CommandLine -like "*$repoRoot*tests*") }
foreach ($p in $pyProcs) {
    Write-Host "[preflight] Killing stale e2e python (PID $($p.ProcessId))"
    Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue
}

Start-Sleep -Milliseconds 300

# 3. Verify the build outputs are not locked (a locked exe = a hidden zombie or
#    an open handle; better to fail loudly HERE than hang in the linker).
$lockedSomething = $false
$exesToCheck = @(
    "build/Debug/Tocco.exe", "build/Debug/unit_tests.exe",
    "build/Debug/Tocco_testing.exe",
    "build/Release/Tocco.exe", "build/Release/unit_tests.exe",
    "build/Release/Tocco_testing.exe",
    "build-asan/Debug/unit_tests.exe"
)
foreach ($rel in $exesToCheck) {
    $f = Join-Path $repoRoot $rel
    if (Test-Path $f) {
        try {
            $fs = [System.IO.File]::Open($f, 'Open', 'ReadWrite', 'None')
            $fs.Close()
        } catch {
            $allProcs = Get-CimInstance Win32_Process -Filter "Name = 'Tocco.exe' OR Name = 'Tocco'" -ErrorAction SilentlyContinue
            $guiP = $null
            foreach ($proc in $allProcs) {
                if ($proc.CommandLine -and -not ($proc.CommandLine.Contains("--headless") -or $proc.CommandLine.Contains("--mcp"))) {
                    $guiP = $proc
                    break
                }
            }
            if ($guiP) {
                $isBuildingTocco = (-not $TargetCommand) -or ($TargetCommand.Contains("Tocco.exe")) -or ($TargetCommand.Contains("target Tocco"))
                if (($rel -like "*Tocco.exe") -and (-not $isBuildingTocco)) {
                    Write-Host "[preflight] Preserving visible Tocco GUI (PID $($guiP.ProcessId)) - Tocco.exe lock not required for this run."
                } else {
                    Write-Warning "[preflight] LOCKED: $rel - held by visible Tocco GUI process (PID $($guiP.ProcessId)). Stopping so human can decide."
                    $lockedSomething = $true
                }
            } else {
                Write-Warning "[preflight] LOCKED: $rel - something still holds it. Find it with: openfiles or Resource Monitor (CPU tab -> Associated Handles)."
                $lockedSomething = $true
            }
        }
    }
}

# 4. RAM headroom check. MSVC parallel builds on this machine can swap-spiral;
#    warn loudly if we are starting a run already low on memory.
$os = Get-CimInstance Win32_OperatingSystem
$freeGB = [math]::Round($os.FreePhysicalMemory / 1MB, 1)
if ($freeGB -lt 4) {
    Write-Warning "[preflight] Only $freeGB GB RAM free. Builds may crawl or freeze the machine. Close heavy apps (browser tabs, Antigravity previews) before big builds."
} else {
    Write-Host "[preflight] RAM headroom OK ($freeGB GB free)."
}

if ($lockedSomething) {
    Write-Error "[preflight] Aborting: a build output is locked. Fix the lock, then rerun."
    exit 1
}

# 5. Rule 23 (CONVENTIONS §11): nothing in this repo may wait forever.
#
#    WHY HERE: the freezes this project keeps hitting are one shape wearing many
#    costumes -- two parties waiting on each other with no clock. A note about it
#    cannot fire, because the situation looks new every single time. A check can.
#    Running it in preflight means every build and every test sees it, whether or
#    not the session has ever heard of the rule.
#
#    MODE: report-only until milestone T11 drives the error count to zero, then
#    T11 §2.6 flips $strict to $true and an unbounded wait fails the run outright.
#    Blocking it today would fail every build over pre-existing debt, which teaches
#    people to bypass the door -- the one thing that must never happen.
# Resolve Python interpreter shared by all tool checkers
$py = $null
foreach ($cand in @(".venv/Scripts/python.exe", "python", "python3")) {
    if (Test-Path (Join-Path $repoRoot $cand)) { $py = Join-Path $repoRoot $cand; break }
    if (Get-Command $cand -ErrorAction SilentlyContinue) { $py = $cand; break }
}
if (-not $py -and (Get-Command "py" -ErrorAction SilentlyContinue)) { $py = "py -3" }

if (-not $py) {
    Write-Error "[preflight] Aborting: No Python interpreter found; cannot execute project mechanical gates."
    exit 1
}

# 5. Rule 23 (CONVENTIONS §11): nothing in this repo may wait forever.
$strict = $true
$checker = Join-Path $repoRoot "tools/check_deadlines.py"
if (-not (Test-Path $checker)) {
    Write-Error "[preflight] Aborting: Required checker 'tools/check_deadlines.py' missing!"
    exit 1
}

$out = & cmd /c "$py `"$checker`" 2>&1"
$checkExit = $LASTEXITCODE
$summary = $out | Select-String -Pattern "error\(s\)" | Select-Object -Last 1
if ($summary) {
    Write-Host "[preflight] Rule 23: $summary"
} else {
    Write-Host "[preflight] Rule 23: no unbounded waits found."
}
if ($checkExit -ne 0) {
    if ($strict) {
        Write-Error "[preflight] Aborting: Rule 23 violation. Run '$py tools/check_deadlines.py' for the list."
        exit 1
    } else {
        Write-Warning "[preflight] Unbounded waits present (pre-T11 debt, not blocking yet). Details: $py tools/check_deadlines.py"
    }
}

# 6. Mechanical Runway Gate: verify that every completed/countersigned row in RUNWAY.md
#    references a valid, branch-reachable commit hash.
$landedChecker = Join-Path $repoRoot "tools/check_landed.py"
if (-not (Test-Path $landedChecker)) {
    Write-Error "[preflight] Aborting: Required checker 'tools/check_landed.py' missing!"
    exit 1
}

$landedOut = & cmd /c "$py `"$landedChecker`" 2>&1"
$landedExit = $LASTEXITCODE
$landedSummary = $landedOut | Select-String -Pattern "checked|SUCCESS|FAILED" | Select-Object -Last 1
if ($landedSummary) {
    Write-Host "[preflight] Runway Gate: $landedSummary"
}
if ($landedExit -ne 0) {
    Write-Error "[preflight] Aborting: Runway mechanical gate failed. Run '$py tools/check_landed.py' for details."
    exit 1
}

Write-Host "[preflight] Runway clear."
exit 0
