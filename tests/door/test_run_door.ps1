# test_run_door.ps1 - proof that run.ps1 runs the command you actually wrote.
#
#   pwsh -File tests\door\test_run_door.ps1
#   pwsh -File tests\door\test_run_door.ps1 -Door run.ps1.old   # point it at another door
#
# WHY THIS EXISTS: run.ps1 is the instrument every other proof in this repo is
# read through, and it has now been wrong three separate times in ways that made
# it LIE rather than fail - a run that never happened exiting 0, four Catch2
# filters where one was written, and refusals returning 1 instead of the exit
# code the header promised. A broken instrument does not report that it is
# broken; it reports whatever you hoped for. So the door gets its own fixture.
#
# -Door exists so this can be pointed at the PREVIOUS run.ps1 and watched to
# fail. A gate you have only ever seen say yes is indistinguishable from
# exit(0) (RUNWAY, question fourteen). To see it red:
#
#   git show HEAD:run.ps1 > run.ps1.old
#   pwsh -File tests\door\test_run_door.ps1 -Door run.ps1.old
#   Remove-Item run.ps1.old
#
# SKIP is not PASS. Cases needing build\Debug\unit_tests.exe skip when it is
# absent and are counted in their own column.
[CmdletBinding()]
param(
    [string]$Door = "run.ps1",
    [switch]$SkipSlow   # omit the 60-second timeout case
)

$ErrorActionPreference = "Stop"
$repoRoot = Resolve-Path (Join-Path $PSScriptRoot "..\..")
$doorPath = Join-Path $repoRoot $Door
if (-not (Test-Path -LiteralPath $doorPath)) { throw "no door at $doorPath" }

$unitTests = Join-Path $repoRoot "build\Debug\unit_tests.exe"
$haveUnitTests = Test-Path -LiteralPath $unitTests

$script:pass = 0
$script:fail = 0
$script:skip = 0

# Run the door and hand back everything a case might want to judge.
function Invoke-Door {
    param([string[]]$DoorArgs)

    $stdout = [System.IO.Path]::GetTempFileName()
    $stderr = [System.IO.Path]::GetTempFileName()
    $all = @("-NoProfile", "-File", $doorPath) + $DoorArgs
    $p = Start-Process -FilePath "pwsh" -ArgumentList (($all | ForEach-Object {
                if ($_ -match '[\s"]') { '"' + ($_ -replace '"', '\"') + '"' } else { $_ }
            }) -join " ") -NoNewWindow -PassThru -WorkingDirectory $repoRoot `
        -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    $p.WaitForExit() | Out-Null

    $text = (Get-Content $stdout -Raw -ErrorAction SilentlyContinue) +
            (Get-Content $stderr -Raw -ErrorAction SilentlyContinue)
    Remove-Item $stdout, $stderr -Force -ErrorAction SilentlyContinue

    $logPath = $null
    if ($text -match '\[run\] log: (\S+)') { $logPath = $Matches[1] }

    return [pscustomobject]@{
        ExitCode = $p.ExitCode
        Console  = [string]$text
        LogPath  = $logPath
        LogText  = if ($logPath -and (Test-Path -LiteralPath $logPath)) { Get-Content $logPath -Raw } else { "" }
    }
}

function Test-Case {
    param([string]$Name, [scriptblock]$Body, [switch]$RequiresUnitTests)

    if ($RequiresUnitTests -and -not $haveUnitTests) {
        Write-Host "SKIP  $Name  (build\Debug\unit_tests.exe not built)" -ForegroundColor DarkYellow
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

Write-Host "door under test: $doorPath"
Write-Host ""

# 1. The program path is a path, whichever slash you spell it with. Under cmd /c
#    a forward slash produced "'build' is not recognized" and exit 1.
Test-Case "forward-slash program path runs" -RequiresUnitTests {
    $r = Invoke-Door @("build/Debug/unit_tests.exe", "--help")
    if ($r.ExitCode -ne 0) { return "expected exit 0, got $($r.ExitCode)" }
    if (-not $r.LogPath) { return "no '[run] log:' line - the run did not happen" }
    if ($r.LogText -notmatch "EXIT: 0") { return "log does not end EXIT: 0" }
    ""
}

# 2. THE defect: one argument with spaces must arrive as ONE argument. Catch2
#    echoes its filters, so it will say so itself. cmd /c made this four.
Test-Case "an argument with spaces stays one argument" -RequiresUnitTests {
    $r = Invoke-Door @("build\Debug\unit_tests.exe", "a name with spaces")
    if ($r.LogText -notmatch 'Filters:\s+"a name with spaces"') {
        return "Catch2 did not receive one filter. Log said: " +
               (($r.LogText -split "`n" | Where-Object { $_ -match 'Filters:' }) -join " | ")
    }
    ""
}

# 3. And the point of it: every Catch2 test NAME contains spaces, so before the
#    fix no test could be selected by name through the door at all.
Test-Case "a real test name with spaces selects that test" -RequiresUnitTests {
    $r = Invoke-Door @("build\Debug\unit_tests.exe", "R23 s1: true peak is not sample peak")
    if ($r.ExitCode -ne 0) { return "expected exit 0, got $($r.ExitCode)" }
    if ($r.LogText -notmatch "All tests passed .* 1 test case") {
        return "expected exactly 1 test case to run"
    }
    ""
}

# 4. package.ps1 and the older specs pass one pre-flattened string. That form
#    only ever worked because cmd re-parsed it, so it has to keep working here.
Test-Case "the legacy -Command single string still runs" {
    $r = Invoke-Door @("-Command", "cmake --version")
    if ($r.ExitCode -ne 0) { return "expected exit 0, got $($r.ExitCode)" }
    if ($r.LogText -notmatch "cmake version") { return "no cmake version in the log" }
    ""
}

# 5. A refusal must carry the exit code the header promises AND write no log,
#    because "no log" is how a caller tells a refusal from a result.
Test-Case "a missing program is refused with exit 3 and no log" {
    $r = Invoke-Door @("build/Debug/no_such_program.exe")
    if ($r.ExitCode -ne 3) { return "expected exit 3, got $($r.ExitCode)" }
    if ($r.LogPath) { return "a log was written for a run that never happened: $($r.LogPath)" }
    if ($r.Console -notmatch "REJECTED") { return "no REJECTED message" }
    ""
}

# 6. The GUI guard, same standard.
Test-Case "launching the GUI is refused with exit 2" {
    $r = Invoke-Door @("build\Debug\Tocco.exe")
    if ($r.ExitCode -ne 2) { return "expected exit 2, got $($r.ExitCode)" }
    if ($r.LogPath) { return "a log was written: $($r.LogPath)" }
    ""
}

# 7. The default timeout must outlast the build it guards. A full Debug build of
#    unit_tests measured 23 minutes on 2026-08-31; a 20-minute default killed a
#    healthy build and reported it as a hang.
Test-Case "the default timeout outlasts a full Debug build (23 min measured)" {
    $r = Invoke-Door @("cmake", "--version")
    if ($r.Console -notmatch "timeout (\d+)m") { return "the door did not print its timeout" }
    $minutes = [int]$Matches[1]
    if ($minutes -lt 30) {
        return "default timeout is ${minutes}m, shorter than the 23-minute build plus any headroom"
    }
    ""
}

# 8. And it still actually kills: a timeout that never fires is not a timeout.
if (-not $SkipSlow) {
    Test-Case "a run past its timeout is killed and reports 124" {
        $sleeper = Join-Path $repoRoot "tests\door\_sleep_probe.ps1"
        Set-Content -LiteralPath $sleeper -Value "Start-Sleep -Seconds 300" -Encoding utf8
        try {
            $r = Invoke-Door @("-TimeoutMinutes", "1", "powershell", "-File", $sleeper)
            if ($r.ExitCode -ne 124) { return "expected exit 124, got $($r.ExitCode)" }
            if ($r.LogText -notmatch "EXIT: 124") { return "log does not end EXIT: 124" }
        }
        finally { Remove-Item -LiteralPath $sleeper -Force -ErrorAction SilentlyContinue }
        ""
    }
}
else {
    Write-Host "SKIP  a run past its timeout is killed and reports 124  (-SkipSlow)" -ForegroundColor DarkYellow
    $script:skip++
}

Write-Host ""
Write-Host "$script:pass passed, $script:fail failed, $script:skip skipped"
if ($script:fail -gt 0) { exit 1 }
exit 0
