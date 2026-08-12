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

$ErrorActionPreference = "SilentlyContinue"
$repoRoot = Split-Path -Parent $MyInvocation.MyCommand.Path

Write-Host "[preflight] Clearing stale project processes..."

# 1. Kill stale app/test binaries by name (project-specific names only).
foreach ($name in @("Tocco", "unit_tests")) {
    $procs = Get-Process -Name $name -ErrorAction SilentlyContinue
    foreach ($p in $procs) {
        Write-Host "[preflight] Killing stale $($p.ProcessName) (PID $($p.Id))"
        Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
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
            Write-Warning "[preflight] LOCKED: $rel - something still holds it. Find it with: openfiles or Resource Monitor (CPU tab -> Associated Handles), or reboot-level fix: sign out/in."
            $lockedSomething = $true
        }
    }
}

# 4. RAM headroom check. MSVC parallel builds on this machine can swap-spiral;
#    warn loudly if we are starting a run already low on memory.
$os = Get-CimInstance Win32_OperatingSystem
$freeGB = [math]::Round($os.FreePhysicalMemory / 1MB, 1)
if ($freeGB -lt 4) {
    Write-Warning "[preflight] Only ${freeGB}GB RAM free. Builds may crawl or freeze the machine. Close heavy apps (browser tabs, Antigravity previews) before big builds."
} else {
    Write-Host "[preflight] RAM headroom OK (${freeGB}GB free)."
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
$strict = $false
$checker = Join-Path $repoRoot "tools/check_deadlines.py"
if (Test-Path $checker) {
    $py = $null
    foreach ($cand in @("python", "python3")) {
        if (Get-Command $cand -ErrorAction SilentlyContinue) { $py = $cand; break }
    }
    if (-not $py -and (Get-Command "py" -ErrorAction SilentlyContinue)) { $py = "py -3" }

    if ($py) {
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
    } else {
        Write-Warning "[preflight] No Python interpreter found; skipped the Rule 23 deadline check."
    }
}

Write-Host "[preflight] Runway clear."
exit 0
