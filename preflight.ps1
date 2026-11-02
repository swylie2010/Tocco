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

$ErrorActionPreference = "Continue"
$repoRoot = Split-Path -Parent $MyInvocation.MyCommand.Path

Write-Host "[preflight] Run lease owns this repository/configuration; no process-name cleanup is permitted."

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
            # Debug unit_tests builds may link Debug Tocco.exe as a dependency,
            # but neither that build nor a Debug unit test run can write the
            # running Release Tocco.exe. Keep that exact output locked.
            if (($rel -eq "build/Release/Tocco.exe") -and
                ((($TargetCommand -match '(?i)--config\s+Debug(?:\s|$)') -and
                  ($TargetCommand -match '(?i)--target\s+unit_tests(?:\s|$)')) -or
                 ($TargetCommand -match '(?i)build[/\\]Debug[/\\]unit_tests\.exe(?:\s|$)'))) {
                Write-Host "[preflight] $rel is locked; Debug unit tests do not write it."
                continue
            }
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
$os = Get-CimInstance Win32_OperatingSystem -ErrorAction SilentlyContinue
$freeGB = if ($os -and $null -ne $os.FreePhysicalMemory) { [math]::Round($os.FreePhysicalMemory / 1MB, 1) } else { $null }
if ($null -eq $freeGB) {
    Write-Host "[preflight] RAM headroom unavailable (CIM did not return memory data)."
} elseif ($freeGB -lt 4) {
    Write-Warning "[preflight] Only $freeGB GB RAM free. Builds may crawl or freeze the machine. Close heavy apps (browser tabs, Antigravity previews) before big builds."
} else {
    Write-Host "[preflight] RAM headroom OK ($freeGB GB free)."
}

if ($lockedSomething) {
    Write-Error "[preflight] Aborting: a build output is locked. Fix the lock, then rerun."
    exit 1
}

# 4b. Whose records are these? (F76) RUNWAY.md and docs/superpowers/ are the
#     maintainer's milestone records. They are never published, so a public copy
#     of Tocco has neither. The gates that READ those records (Runway, doors,
#     ledger, proof notes) have nothing to check there and are skipped, by name.
#     Every gate that checks the CODE still runs. Fails closed: if either record
#     is present this is the maintainer's tree and every gate runs as before.
$hasRecords = (Test-Path (Join-Path $repoRoot 'RUNWAY.md')) -or (Test-Path (Join-Path $repoRoot 'docs/superpowers'))
if (-not $hasRecords) {
    Write-Host "[preflight] No development records here (RUNWAY.md, docs/superpowers): a public copy. Skipping the Runway, door, ledger and proof-notes gates; they check the maintainer's milestone records, not the code."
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
    Write-Error "[preflight] Aborting: No Python interpreter found; cannot execute project mechanical gates. Install Python (3.14 is what Tocco is tested with; developer/BUILDING.md)."
    exit 1
}

# 4c. F76: the asset gate measures audio with numpy (tools/loop_analysis.py). Without it the
#     gate used to die in a traceback; now the missing package is named, with the fix.
$numpyOut = & cmd /c "$py -c `"import numpy`" 2>&1"
if ($LASTEXITCODE -ne 0) {
    Write-Error "[preflight] Aborting: the Python package 'numpy' is missing; the asset gate measures audio with it. Run: $py -m pip install -r requirements.txt (developer/BUILDING.md)."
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

if ($hasRecords) {
# 6. Mechanical Runway Gate: verify that every completed/countersigned row in RUNWAY.md
#    references a valid, branch-reachable commit hash and satisfies reachability.
$landedChecker = Join-Path $repoRoot "tools/check_landed.py"
if (-not (Test-Path $landedChecker)) {
    Write-Error "[preflight] Aborting: Required checker 'tools/check_landed.py' missing!"
    exit 1
}

$selfTestOut = & cmd /c "$py `"$landedChecker`" --self-test 2>&1"
if ($LASTEXITCODE -ne 0) {
    Write-Error "[preflight] Aborting: Runway mechanical gate self-test failed! $selfTestOut"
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
}

# 7. Mechanical Asset Gate: verify shipped audio assets match metadata
$assetChecker = Join-Path $repoRoot "tools/check_assets.py"
if (Test-Path $assetChecker) {
    $selfTestAssetOut = & cmd /c "$py `"$assetChecker`" --self-test 2>&1"
    if ($LASTEXITCODE -ne 0) {
        Write-Error "[preflight] Aborting: Asset gate self-test failed! $selfTestAssetOut"
        exit 1
    }
    $assetOut = & cmd /c "$py `"$assetChecker`" 2>&1"
    if ($LASTEXITCODE -ne 0) {
        Write-Error "[preflight] Aborting: Asset gate failed. Details: $assetOut"
        exit 1
    }
    Write-Host "[preflight] Asset Gate: SUCCESS"
}

# 7b. F76: a required asset that is missing fails the build BY NAME. The gate above checks
#     what the provenance says and how the audio measures; it passed with a shipped sample
#     deleted. This one checks that every file PROVENANCE.json lists, and every sample an
#     .sfz instrument names, is actually there. Self-test first: it must refuse its forgeries.
$requiredChecker = Join-Path $repoRoot "tools/check_required_assets.py"
if (-not (Test-Path $requiredChecker)) {
    Write-Error "[preflight] Aborting: Required checker 'tools/check_required_assets.py' missing!"
    exit 1
}
$requiredSelf = & cmd /c "$py `"$requiredChecker`" --self-test 2>&1"
if ($LASTEXITCODE -ne 0) {
    Write-Error "[preflight] Aborting: required-asset gate self-test failed! $requiredSelf"
    exit 1
}
$requiredOut = & cmd /c "$py `"$requiredChecker`" 2>&1"
$requiredExit = $LASTEXITCODE
$requiredSummary = $requiredOut | Select-String -Pattern "ACCEPTED|REFUSED" | Select-Object -Last 1
if ($requiredSummary) { Write-Host "[preflight] Required assets: $requiredSummary" }
if ($requiredExit -ne 0) {
    Write-Error "[preflight] Aborting: a required asset is missing or damaged. $(($requiredOut | Select-Object -First 3) -join ' | ') Run '$py tools/check_required_assets.py' for the full list."
    exit 1
}

# 8. Rule 27-A (R24 sitting 3): a manifest entry names a door a person can open.
#
#    Runs at --sample 0, which is the free half: it reads every ## Reachability
#    section in the project -- specs and notes, whatever the runway row says -- and
#    fails if a milestone that has landed names a door that is in no line of the
#    file it names. Seventeen entries failed this the first time it ran.
#
#    The other half removes a door, rebuilds and requires the test to notice. One
#    cycle is minutes, almost all of it relinking; preflight runs before every
#    build and every test, so it cannot carry that. It is run deliberately --
#    `python tools/check_doors.py --sample N` -- and the measurement that forced
#    the default is written into the script's own docstring rather than asserted
#    here.
if ($hasRecords) {
$doorsChecker = Join-Path $repoRoot "tools/check_doors.py"
if (Test-Path $doorsChecker) {
    $doorsOut = & cmd /c "$py `"$doorsChecker`" --strict 2>&1"
    $doorsExit = $LASTEXITCODE
    $doorsSummary = $doorsOut | Select-String -Pattern "CLAIMED BY A MILESTONE THAT HAS LANDED" | Select-Object -Last 1
    if ($doorsSummary) { Write-Host "[preflight] Rule 27-A: $doorsSummary" }
    if ($doorsExit -ne 0) {
        Write-Error "[preflight] Aborting: Rule 27-A. A landed milestone names a door that does not exist. Run '$py tools/check_doors.py' for the list."
        exit 1
    }
}
}

# 8b. R26 sitting 1, rule 6: the round-28 ledger is read by a machine.
#     Thirty-eight rows, each `built` or `struck`, a built row naming a milestone
#     the runway marks complete, and every assertion still in its proof file
#     VERBATIM -- because editing an assertion to match the code is the one move
#     that milestone forbids, and it is invisible in a diff summary.
if ($hasRecords) {
$ledgerChecker = Join-Path $repoRoot "tools/check_ledger.py"
if (-not (Test-Path $ledgerChecker)) {
    Write-Error "[preflight] Aborting: Required checker 'tools/check_ledger.py' missing!"
    exit 1
}
$ledgerOut = & cmd /c "$py `"$ledgerChecker`" 2>&1"
$ledgerExit = $LASTEXITCODE
$ledgerSummary = $ledgerOut | Select-String -Pattern "ACCEPTED|REFUSED" | Select-Object -Last 1
if ($ledgerSummary) { Write-Host "[preflight] Round-28 ledger: $ledgerSummary" }
if ($ledgerExit -ne 0) {
    Write-Error "[preflight] Aborting: R26 rule 6. The round-28 ledger has an open row, a third disposition, or an assertion that was edited or deleted. Run '$py tools/check_ledger.py' for the list."
    exit 1
}
}

# 8c. R26 sitting 3: tests that touch the program. Every proof file under
#     tests/unit calls or constructs something declared in src/, includes no
#     .cpp translation unit, and hardcodes no absolute path. A test that breaks
#     any of the three cannot prove anything about Tocco on a machine that is
#     not this one.
$proofFilesChecker = Join-Path $repoRoot "tools/check_proof_files.py"
if (-not (Test-Path $proofFilesChecker)) {
    Write-Error "[preflight] Aborting: Required checker 'tools/check_proof_files.py' missing!"
    exit 1
}
$proofFilesOut = & cmd /c "$py `"$proofFilesChecker`" 2>&1"
$proofFilesExit = $LASTEXITCODE
$proofFilesSummary = $proofFilesOut | Select-String -Pattern "ACCEPTED|REFUSED" | Select-Object -Last 1
if ($proofFilesSummary) { Write-Host "[preflight] Proof files: $proofFilesSummary" }
if ($proofFilesExit -ne 0) {
    Write-Error "[preflight] Aborting: R26 sitting 3. A test file calls nothing in src/, includes a .cpp, or hardcodes an absolute path. Run '$py tools/check_proof_files.py' for the list."
    exit 1
}

# 8b. Rule 28 (CONVENTIONS §15): nothing large lives on the stack.
#
#     One AudioEngine is ~560 KB of a 1,048,576-byte main-thread stack. A
#     TEST_CASE with one in each of two SECTIONs needs 1,136,096 bytes in a
#     single frame and dies on its first instruction -- taking every case
#     registered behind it with it, silently. That cost 309 of 595 cases on
#     2026-09-02. The engine grows every milestone, so the margin is spent by
#     edits that never touch the test; the check is what keeps the objects on
#     the heap, where the program itself has always put them.
$stackChecker = Join-Path $repoRoot "tools/check_stack_objects.py"
if (-not (Test-Path $stackChecker)) {
    Write-Error "[preflight] Aborting: Required checker 'tools/check_stack_objects.py' missing!"
    exit 1
}
$stackOut = & cmd /c "$py `"$stackChecker`" 2>&1"
$stackExit = $LASTEXITCODE
$stackSummary = $stackOut | Select-String -Pattern "ACCEPTED|REFUSED" | Select-Object -Last 1
if ($stackSummary) { Write-Host "[preflight] Stack objects: $stackSummary" }
if ($stackExit -ne 0) {
    Write-Error "[preflight] Aborting: Rule 28. A test declares an AudioEngine or a MainComponent at block scope. Run '$py tools/check_stack_objects.py' for the list."
    exit 1
}

# 8d. F32c sitting 1: one authority owns the conversion between beats and seconds.
#
#     `beats * 60 / bpm` is only right for a song with one tempo. F32 built a real
#     tempo map and left fourteen of those scalars behind, so half the program
#     asked the map and half did its own arithmetic, and the two disagreed about
#     where beat 8 was by two whole seconds. Every site outside TempoMap.h,
#     TempoTable.h and TimeConverter.h is either fixed or on the allowlist with a
#     written reason, and the allowlist itself is checked: an entry that matches
#     nothing is refused, so a site that moved gets looked at again.
$bpmChecker = Join-Path $repoRoot "tools/check_bpm_arithmetic.py"
if (-not (Test-Path $bpmChecker)) {
    Write-Error "[preflight] Aborting: Required checker 'tools/check_bpm_arithmetic.py' missing!"
    exit 1
}
$bpmOut = & cmd /c "$py `"$bpmChecker`" 2>&1"
$bpmExit = $LASTEXITCODE
$bpmSummary = $bpmOut | Select-String -Pattern "ACCEPTED|REFUSED" | Select-Object -Last 1
if ($bpmSummary) { Write-Host "[preflight] BPM arithmetic: $bpmSummary" }
if ($bpmExit -ne 0) {
    Write-Error "[preflight] Aborting: F32c s1. A beats-to-seconds conversion outside the tempo map, or an allowlist entry that no longer matches. Run '$py tools/check_bpm_arithmetic.py' for the list."
    exit 1
}

# 9. Rule 20 (CONVENTIONS §7): nobody signs their own work.
#
#    Preflight cannot ask "is HEAD countersigned?" -- a countersignature is a
#    property of a TAGGED commit, and demanding one on every build would mean no
#    work could happen between milestones. What it asks instead, on every build, is
#    that the gate still refuses: --self-check runs the forgery and the green
#    document beside it and requires two different answers.
#
#    The authorisation question is asked where it means something, by tools/tag.ps1,
#    which will not create a tag unless check_countersign.py exits 0. Before R24
#    this script was invoked from a dormant CI file and from a unit test that runs
#    AFTER preflight has already passed -- which is to say, from nowhere that could
#    stop anything.
$countersignChecker = Join-Path $repoRoot "tools/check_countersign.py"
if (Test-Path $countersignChecker) {
    $csOut = & cmd /c "$py `"$countersignChecker`" --self-check 2>&1"
    if ($LASTEXITCODE -ne 0) {
        Write-Error "[preflight] Aborting: Rule 20 gate self-check failed! $csOut"
        exit 1
    }
    Write-Host "[preflight] Rule 20 gate: SELF-CHECK PASSED"
}

# 10. Rule 19: a claim that cannot be checked from the repository is not a proof.
#
#     Checks the newest milestone notes file: every number it states must cite a log
#     that is in the repository, that ended with a real exit code, and that carries
#     an unfiltered Catch2 summary -- or must declare the absence by name
#     ("NO GREEN UNIT PROOF: <reason>").
#
#     MODE: report-only here, HARD in tools/tag.ps1. This is a deliberate choice and
#     it cost a wasted run to learn.
#
#     Wired as a hard failure, this gate is self-defeating. Every command in this
#     project goes through run.ps1, which runs preflight; a milestone's notes file
#     exists before its proof run does, because the proof run is what produces the
#     log the notes must cite. So a blocking Rule 19 refuses to let a milestone
#     perform the very run that would satisfy it. R24 sitting 4 wired it as
#     blocking, watched it refuse its own suite, and rewired it.
#
#     The moment Rule 19 means something is when a milestone is CLOSED, and that is
#     where the hard version lives: tools/tag.ps1 will not create a tag while the
#     newest notes file states something it cannot back. Same shape as Rule 20 two
#     blocks up -- proved to still work on every build, enforced at the tag.
#
#     preflight.ps1 5 already carries this project's reasoning for report-only
#     modes: failing every build over something that cannot be fixed by the build
#     teaches people to bypass the door, which is the one thing that must never
#     happen.
if ($hasRecords) {
$proofChecker = Join-Path $repoRoot "tools/check_proof.py"
if (Test-Path $proofChecker) {
    $proofOut = & cmd /c "$py `"$proofChecker`" 2>&1"
    $proofExit = $LASTEXITCODE
    $proofSummary = $proofOut | Select-String -Pattern "Checking proof citations in" | Select-Object -Last 1
    if ($proofSummary) { Write-Host "[preflight] Rule 19: $proofSummary" }
    if ($proofExit -ne 0) {
        Write-Warning "[preflight] Rule 19: the newest milestone notes file states something it cannot back yet. Not blocking here; tools/tag.ps1 will refuse the tag. Details: $py tools/check_proof.py"
    } else {
        Write-Host "[preflight] Rule 19 gate: SUCCESS"
    }
}
}

# 10. Disk stewardship (2026-10-18): finished test runs leave folders behind and nothing removed
#     them -- the second time tests quietly filled Sowily's disk. Trim every finished run (untouched
#     for an hour) down to its small report files. Report-only: a failure here never blocks a build.
$pruner = Join-Path $repoRoot "tools/prune_test_leftovers.py"
if (Test-Path $pruner) {
    $pruneOut = & cmd /c "$py `"$pruner`" 2>&1"
    $pruneSummary = $pruneOut | Select-String -Pattern "prune_test_leftovers" | Select-Object -Last 1
    if ($pruneSummary) { Write-Host "[preflight] $pruneSummary" }
    if ($LASTEXITCODE -ne 0) { Write-Warning "[preflight] Test leftovers were not pruned. Details: $py tools/prune_test_leftovers.py --dry-run" }
}

Write-Host "[preflight] Runway clear."
exit 0
