# test_run_suite.ps1 - proof that tools\run_suite.ps1 NOTICES when the suite did not
# run to the end.
#
#   pwsh -File tests\door\test_run_suite.ps1
#   pwsh -File tests\door\test_run_suite.ps1 -Config Debug
#   pwsh -File tests\door\test_run_suite.ps1 -Suite tools\run_suite_old.ps1   # watch it fail
#
# WHY THIS EXISTS. RUNWAY's fourteenth question is "show me the gate FAILING", and Rule 27
# makes a red fixture a condition of merging a gate. The count line
# ("SUITE: executed N of M registered") is the whole product of R27 sitting 3: it is the
# sentence that would have said, on 2026-09-02, that 309 of 595 registered cases never ran
# behind a stack overflow while Catch2 printed a summary that looked fine. A counter that
# has only ever been seen printing "0 did not run" is indistinguishable from `echo`.
#
# So this fixture selects two cases that break on purpose
# (tests\unit\test_r27_sitting3_door_fixtures.cpp - one dies with an access violation, one
# never returns) and asserts that the count line reports them, BY NAME:
#
#   - "did not run" is non-zero,
#   - the exit code is 2 (Rule 28's red, distinct from an ordinary test failure),
#   - the shard is named,
#   - the case that did not run is named,
#   - and for the crash, a dump file exists on disk.
#
# It also asserts the green direction on the same instrument, because a counter that says
# "did not run" about a healthy run is just as useless.
#
# -Suite exists so this can be pointed at an older run_suite.ps1 and watched to fail:
#
#   git show HEAD:tools/run_suite.ps1 > tools\run_suite_old.ps1
#   pwsh -File tests\door\test_run_suite.ps1 -Suite tools\run_suite_old.ps1
#   Remove-Item tools\run_suite_old.ps1
#
# SKIP is not PASS. Every case here needs the test binary; without it they skip and are
# counted in their own column.
[CmdletBinding()]
param(
    [string]$Suite = "tools\run_suite.ps1",
    [ValidateSet('Release','Debug')] [string]$Config = 'Release'
)

$ErrorActionPreference = "Stop"
$repoRoot  = Resolve-Path (Join-Path $PSScriptRoot "..\..")
$suitePath = Join-Path $repoRoot $Suite
if (-not (Test-Path -LiteralPath $suitePath)) { throw "no suite runner at $suitePath" }

$unitTests    = Join-Path $repoRoot "build\$Config\unit_tests.exe"
$haveUnitTests = Test-Path -LiteralPath $unitTests

$script:pass = 0
$script:fail = 0
$script:skip = 0

# Run the suite runner and hand back everything a case might want to judge.
function Invoke-Suite {
    param([string[]]$SuiteArgs)

    $stdout = [System.IO.Path]::GetTempFileName()
    $stderr = [System.IO.Path]::GetTempFileName()
    $all = @("-NoProfile", "-File", $suitePath) + $SuiteArgs
    $p = Start-Process -FilePath "pwsh" -ArgumentList (($all | ForEach-Object {
                if ($_ -match '[\s"]') { '"' + ($_ -replace '"', '\"') + '"' } else { $_ }
            }) -join " ") -NoNewWindow -PassThru -WorkingDirectory $repoRoot `
        -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    $p.WaitForExit() | Out-Null

    $text = (Get-Content $stdout -Raw -ErrorAction SilentlyContinue) +
            (Get-Content $stderr -Raw -ErrorAction SilentlyContinue)
    Remove-Item $stdout, $stderr -Force -ErrorAction SilentlyContinue

    $countLine = ""
    foreach ($l in ($text -split "`r?`n")) { if ($l -match '^SUITE: ') { $countLine = $l } }

    return [pscustomobject]@{
        ExitCode  = $p.ExitCode
        Console   = [string]$text
        CountLine = $countLine
    }
}

function Test-Case {
    param([string]$Name, [scriptblock]$Body, [switch]$RequiresUnitTests)

    if ($RequiresUnitTests -and -not $haveUnitTests) {
        Write-Host "SKIP  $Name  (build\$Config\unit_tests.exe not built)" -ForegroundColor DarkYellow
        $script:skip++
        return
    }
    try {
        $why = & $Body
        if ([string]::IsNullOrEmpty($why)) {
            Write-Host "PASS  $Name" -ForegroundColor Green
            $script:pass++
        }
        else {
            Write-Host "FAIL  $Name" -ForegroundColor Red
            Write-Host "      $why" -ForegroundColor Red
            $script:fail++
        }
    }
    catch {
        Write-Host "FAIL  $Name" -ForegroundColor Red
        Write-Host "      threw: $($_.Exception.Message)" -ForegroundColor Red
        $script:fail++
    }
}

Write-Host "suite runner under test: $suitePath  ($Config)"
Write-Host ""

# Cache the three runs. Each starts a real process (the crash one starts two - the plain
# shard and the catcher's second pass), so they are done once and asserted many times.
$script:crashRun = $null
$script:hangRun  = $null
$script:greenRun = $null

if ($haveUnitTests) {
    Write-Host "[door] running the hidden crash fixture..." -ForegroundColor DarkGray
    $script:crashRun = Invoke-Suite @("-Config", $Config, "-TestSpec", "[r27_door_crash]", "-ShardCount", "1", "-ShardTimeoutSeconds", "120")
    Write-Host "[door] running the hidden hang fixture..." -ForegroundColor DarkGray
    $script:hangRun  = Invoke-Suite @("-Config", $Config, "-TestSpec", "[r27_door_hang]", "-ShardCount", "1", "-ShardTimeoutSeconds", "5", "-NoCatcher")
    Write-Host "[door] running a healthy subset..." -ForegroundColor DarkGray
    $script:greenRun = Invoke-Suite @("-Config", $Config, "-TestSpec", "[r27_sitting1]", "-ShardCount", "2", "-ShardTimeoutSeconds", "300")
    Write-Host ""
}

# --- the crash: the case that killed its process is counted as not run ---

# 1. THE proof of this milestone. A process that dies prints no Catch2 summary, so a
#    counter reading the summary would report nothing at all and say nothing was wrong.
Test-Case "a case that kills its process is reported as not run" -RequiresUnitTests {
    $r = $script:crashRun
    if (-not $r.CountLine) { return "no 'SUITE:' line at all. Console: $($r.Console)" }
    if ($r.CountLine -notmatch 'executed (\d+) of (\d+) registered; (\d+) did not run') {
        return "count line is not in the required shape: $($r.CountLine)"
    }
    $executed = [int]$Matches[1]; $registered = [int]$Matches[2]; $notRun = [int]$Matches[3]
    if ($registered -lt 1)  { return "the hidden crash case was not registered at all: $($r.CountLine)" }
    if ($notRun -lt 1)      { return "expected at least one case not run, got $notRun : $($r.CountLine)" }
    if ($executed + $notRun -ne $registered) { return "the three numbers do not add up: $($r.CountLine)" }
    ""
}

# 2. Rule 28: executed < registered is red WHATEVER the pass/fail figures say. Exit 2 is
#    that red specifically, so it can never be confused with an ordinary failing test (1).
Test-Case "executed < registered exits 2, not 0 and not 1" -RequiresUnitTests {
    $r = $script:crashRun
    if ($r.ExitCode -ne 2) { return "expected exit 2, got $($r.ExitCode). Count line: $($r.CountLine)" }
    ""
}

# 3. "one bad case costs its own shard, never the 309 behind it" only means anything if
#    the report says WHICH shard.
Test-Case "the count line names the shard that died" -RequiresUnitTests {
    $r = $script:crashRun
    if ($r.CountLine -notmatch 'shard \d+ died') {
        return "count line does not name a dead shard: $($r.CountLine)"
    }
    ""
}

# 4. And WHICH case. "309 did not run" without a name sends the next session hunting.
Test-Case "the count line names the first case that did not run" -RequiresUnitTests {
    $r = $script:crashRun
    if ($r.CountLine -notmatch 'first not run "([^"]*)"') {
        return "count line does not name the first case that did not run: $($r.CountLine)"
    }
    if ($Matches[1] -notmatch 'DOOR FIXTURE') {
        return "named the wrong case: '$($Matches[1])'"
    }
    ""
}

# 5. §3.3's real requirement, kept while its method was changed: a crash writes a dump.
#    The catcher is a SECOND pass here, over a shard that already died, because running
#    every shard under it hides exactly the faults it is meant to catch (see run_suite.ps1's
#    header, and the 2026-09-03 measurement: 0 of 2 crashed under it, 2 of 3 without).
#    This fixture's crash is deterministic, so unlike an intermittent one it lands on the
#    second pass every time.
Test-Case "a crash leaves a readable dump on disk" -RequiresUnitTests {
    $r = $script:crashRun
    if ($r.Console -notmatch 'CATCHER: dump|\[run_suite\] dump: ') {
        if ($r.Console -match 'no dump') {
            return "the catcher ran and got no dump. For a deterministic crash it should. Console tail: " +
                   (($r.Console -split "`r?`n" | Select-Object -Last 6) -join " | ")
        }
        return "the second pass did not happen at all. Console: $($r.Console)"
    }
    if ($r.CountLine -notmatch 'dump (\S+)') { return "the count line does not carry the dump path: $($r.CountLine)" }
    $dump = $Matches[1]
    if (-not (Test-Path -LiteralPath $dump)) { return "count line names a dump that is not on disk: $dump" }
    if ((Get-Item -LiteralPath $dump).Length -lt 1024) { return "dump is suspiciously small: $dump" }
    ""
}

# --- the hang: a case that never returns is not a case that passed ---

# 6. The 45-minute and 12-minute hangs of R24 were the other half of this defect. A shard
#    that never returns must be counted as not run, not waited on forever.
Test-Case "a case that never returns is reported as not run" -RequiresUnitTests {
    $r = $script:hangRun
    if (-not $r.CountLine) { return "no 'SUITE:' line at all. Console: $($r.Console)" }
    if ($r.CountLine -notmatch 'did not run') { return "count line does not report a case not run: $($r.CountLine)" }
    if ($r.CountLine -notmatch 'timed out') { return "count line does not say the shard timed out: $($r.CountLine)" }
    if ($r.ExitCode -ne 2) { return "expected exit 2, got $($r.ExitCode)" }
    ""
}

# --- the green direction, on the same instrument ---

# 7. A counter that cries wolf on a healthy run is as useless as one that never cries.
Test-Case "a healthy subset reports 0 did not run" -RequiresUnitTests {
    $r = $script:greenRun
    if (-not $r.CountLine) { return "no 'SUITE:' line at all. Console: $($r.Console)" }
    if ($r.CountLine -notmatch 'executed (\d+) of (\d+) registered; 0 did not run') {
        return "healthy subset did not report a clean count: $($r.CountLine)"
    }
    if ([int]$Matches[1] -ne [int]$Matches[2]) { return "executed and registered differ on a clean run: $($r.CountLine)" }
    if ([int]$Matches[2] -lt 5) { return "the subset matched only $($Matches[2]) case(s) - too few to prove anything" }
    ""
}

# 8. The hidden fixtures must stay hidden. If the "." ever falls off a tag, they run in
#    every suite and the suite stops being able to finish - the exact defect R27 repairs.
Test-Case "the door fixtures are hidden from an ordinary run" -RequiresUnitTests {
    $listed = & $unitTests --list-tests 2>$null | Out-String
    if ($listed -match 'DOOR FIXTURE') {
        return "a door fixture is visible to a plain --list-tests; its tag has lost its '.' prefix"
    }
    $selected = & $unitTests --list-tests "[r27_door_crash]" 2>$null | Out-String
    if ($selected -notmatch 'DOOR FIXTURE') {
        return "the crash fixture cannot be selected by [r27_door_crash] either - it is unreachable, not hidden"
    }
    ""
}

# 9. THE REGRESSION GUARD, and it must run the way it broke. On 2026-09-03 Sowily
#    double-clicked Run The Suite.bat and got "executed 589 of 608 registered; 19 did not
#    run" over a suite in which all 608 had run. Every one of the 19 had a section sign or
#    an em dash in its name: run_suite.ps1 read the case LIST back through the console
#    pipe, which decodes with [Console]::OutputEncoding -- UTF-8 in the shell the author
#    tested in, the OEM code page in a real console window -- while reading the shard LOGS
#    as UTF-8 files. "F3b §2.1" never equals "F3b Âº2.1".
#
#    So this case launches through cmd.exe with code page 437 ON PURPOSE. Run from pwsh
#    it passes against the broken script too, which would make it worse than no test.
#    It asserts the rule, not a census: no case is reported as not run. And it pre-names
#    the correct-but-empty result -- if the [f3b] names are ever made ASCII, the case
#    stops proving anything, so it fails rather than passing vacuously.
Test-Case "a test whose name is not ASCII is counted, in a legacy console code page" -RequiresUnitTests {
    $listing = & $unitTests --list-tests "[f3b]" 2>$null | Out-String
    if ($listing -notmatch '[^\x00-\x7F]') {
        return "no [f3b] case name contains a non-ASCII character any more, so this case " +
               "cannot detect the encoding fault it exists for. Point it at a tag whose " +
               "names do, or the guard is gone."
    }

    $stdout = [System.IO.Path]::GetTempFileName()
    $inner  = "chcp 437 >nul & pwsh -NoProfile -File `"$Suite`" -Config $Config -TestSpec ""[f3b]"" -ShardCount 1 -ShardTimeoutSeconds 600"
    $p = Start-Process -FilePath "cmd.exe" -ArgumentList "/c", "`"$inner`"" -NoNewWindow -PassThru `
            -WorkingDirectory $repoRoot -RedirectStandardOutput $stdout -RedirectStandardError ([System.IO.Path]::GetTempFileName())
    $p.WaitForExit() | Out-Null
    $text = Get-Content $stdout -Raw -ErrorAction SilentlyContinue
    Remove-Item $stdout -Force -ErrorAction SilentlyContinue

    $count = ""
    foreach ($l in (($text -split "`r?`n"))) { if ($l -match '^SUITE: ') { $count = $l } }
    if (-not $count) { return "no 'SUITE:' line from the cmd/437 run. Output: $text" }
    if ($count -notmatch 'executed (\d+) of (\d+) registered; (\d+) did not run') {
        return "count line not in the required shape under cmd/437: $count"
    }
    if ([int]$Matches[3] -ne 0) {
        return "under code page 437 the runner reported $($Matches[3]) case(s) as not run " +
               "that did run -- the name-encoding fault is back: $count"
    }
    if ([int]$Matches[1] -ne [int]$Matches[2]) { return "executed and registered differ: $count" }
    ""
}

Write-Host ""
Write-Host "run_suite door: $($script:pass) passed, $($script:fail) failed, $($script:skip) skipped"
if ($script:fail -gt 0) { exit 1 }
if ($script:pass -eq 0) { Write-Host "nothing was proved (everything skipped)" -ForegroundColor DarkYellow; exit 3 }
exit 0
