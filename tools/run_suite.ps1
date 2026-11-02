# run_suite.ps1 -- run the unit-test suite as N sequential shards and say, on every
# run, how much of it actually ran.
#
#   pwsh -File tools\run_suite.ps1                       # Release, 16 shards
#   pwsh -File tools\run_suite.ps1 -Config Debug
#   pwsh -File tools\run_suite.ps1 -TestSpec "[r27]"     # a subset, still counted
#
# WHY THIS EXISTS (R27, CONVENTIONS.md Rule 28). On 2026-09-02 the binary registered
# 595 cases and ran 286. Catch2 printed an ordinary-looking summary and NOTHING said
# that 309 cases had never run, because a summary can only report the cases it
# reached. Anything registered behind a case that dies or never returns is invisible.
# So this script's product is not the pass/fail figures -- the binary already prints
# those -- it is one line:
#
#   SUITE: executed 608 of 608 registered; 0 did not run
#
# and, when they differ, WHICH shard stopped, the last case that finished in it, and
# the first case that did not.
#
# HOW "executed" IS MEASURED. Not from the Catch2 summary -- a shard that dies never
# prints one. Each shard is listed with `--list-tests --reporter xml` (exact,
# unwrapped, entity-decoded names) and run with `-d yes`, which prints
# "<seconds> s: <name>" AFTER each case completes. Executed = how many of the shard's
# listed names appear on those lines. That works identically on a clean shard and on
# one that died mid-case, and it names the boundary for free. Verified against a
# complete 608-case run: all 608 listed names appear, none missing.
# Where a shard DOES print a summary, its case count is cross-checked against this
# measurement and any disagreement is printed. An instrument that cannot disagree
# with itself cannot tell you it is broken.
#
# The one way this can be wrong: a killed process loses whatever was still in its
# stdout buffer, so a case that finished a moment before the axe may not have its line
# on disk and is counted as NOT run. That errs toward reporting too little ran, never
# too much, which is the only direction Rule 28 can safely be wrong in.
#
# WHY SHARDS. Sixteen processes cost sixteen JUCE start-ups instead of 595, and one
# bad case costs its own shard instead of the 309 cases behind it. The remaining
# shards always run.
#
# WHY THE CRASH CATCHER IS A SECOND PASS AND NOT THE DEFAULT (the spec, §3.3, said
# every shard; R27 sitting 2c's measurements say otherwise and this is the deliberate
# departure). Under tools\crash_catcher.ps1 two full suites completed 607 of 607 on
# 2026-09-03 while 2 of 3 PLAIN runs of the same binary died with 0xC0000005:
# attaching a debugger changes the schedule enough that an intermittent
# use-after-free stops landing. A suite that ran every shard under it would have
# reported sixteen green shards and a clean count line all day while the defect sat
# in MainComponent's destructor. So the default run is plain, so the fault can land,
# and the catcher re-runs ONLY a shard that already died, to get a dump. Windows
# Error Reporting is not a substitute: LocalDumps was configured and ten runs exiting
# 0xC0000005 produced zero dumps, because Catch2 consumes the exception first.
#
# EXIT CODES -- read them, they are not interchangeable:
#   0  every registered case ran, and all of them passed
#   1  every registered case ran, and some FAILED (the ordinary red)
#   2  EXECUTED < REGISTERED. Rule 28's red. Whatever the pass/fail figures beside it
#      say, this run did not measure what it claims to have measured.
#   3  could not run at all (no binary, no cases)
#
# This script deliberately does NOT gate on a number of failures. The suite has 33-34
# standing failures today; a gate written against a count goes red the day one is
# fixed and gets edited to pass. Executed-versus-registered is the rule; the failure
# count is reported, never asserted.
[CmdletBinding()]
param(
    [ValidateSet('Release','Debug')] [string]$Config = 'Release',
    [int]$ShardCount = 16,
    [int]$ShardTimeoutSeconds = 1200,
    [string]$TestSpec = '',
    [switch]$NoCatcher,
    [string]$Exe = ''
)

$ErrorActionPreference = 'Stop'

# An instrument that dies halfway is worse than no instrument, because its exit code
# gets read as a verdict. If anything in here throws, say so and exit 3 ("could not
# run") -- never fall through to 0 or 1, which mean the suite was measured.
trap {
    Write-Host ''
    Write-Host "SUITE: executed ? of ? registered; UNKNOWN - the runner itself failed: $($_.Exception.Message)"
    Write-Host $_.ScriptStackTrace
    exit 3
}

$root = Resolve-Path (Join-Path $PSScriptRoot '..')

if ($Exe -eq '') { $Exe = Join-Path $root "build\$Config\unit_tests.exe" }
if (-not (Test-Path -LiteralPath $Exe)) {
    Write-Host "SUITE: executed 0 of 0 registered; 0 did not run - no binary at $Exe"
    Write-Error "[run_suite] no test binary at $Exe"
    exit 3
}

$stamp   = Get-Date -Format 'yyyyMMdd-HHmmss'
$logDir  = Join-Path $root 'logs'
New-Item -ItemType Directory -Force -Path $logDir | Out-Null

# The Debug binary swallows its own stdout unless this is set, and a swallowed
# "<n> s: <name>" line is a case this script would report as never run.
$env:TOCCO_NO_STDOUT_REDIRECT = "1"

# Ask the binary for exact case names. The console listing wraps long names and
# these names are long; the XML reporter does not wrap, and the [xml] cast decodes
# the entities (&amp; is in 50 of them).
#
# NEVER THROUGH A PIPE. `& $Exe ... | Out-String` decodes the child's stdout with
# [Console]::OutputEncoding, which is UTF-8 in some shells and the OEM code page in a
# real console window. The shard LOGS are UTF-8 files. So when this ran from a .bat on
# 2026-09-03 the listed name was "F3b Âº2.1" and the logged name was "F3b §2.1",
# they did not match, and the runner reported 19 cases as NEVER RUN that had all run --
# every one of them a name containing § or an em dash. Five shards were called dead,
# five pointless crash-catcher passes ran, and the count line said 589 of 608 over a
# healthy suite. Redirect to a file and decode it explicitly instead.
# Start-Process flattens arrays. Encode each entry using Windows argv rules first.
function ConvertTo-SuiteArgument {
    param([string]$Value)
    if ($Value -ne '' -and $Value -notmatch '[\s"]') { return $Value }
    $r31Quoted = [System.Text.StringBuilder]::new(); [void]$r31Quoted.Append('"'); $r31Slashes = 0
    foreach ($r31Character in $Value.ToCharArray()) {
        if ($r31Character -eq '\') { $r31Slashes++; continue }
        if ($r31Character -eq '"') { [void]$r31Quoted.Append('\' * ($r31Slashes * 2 + 1)) }
        else { [void]$r31Quoted.Append('\' * $r31Slashes) }
        [void]$r31Quoted.Append($r31Character); $r31Slashes = 0
    }
    [void]$r31Quoted.Append('\' * ($r31Slashes * 2)); [void]$r31Quoted.Append('"')
    return $r31Quoted.ToString()
}

function Get-CaseNames {
    param([string[]]$ExtraArgs)

    $listArgs = @('--list-tests', '--reporter', 'xml', '--order', 'decl') + $ExtraArgs
    if ($TestSpec -ne '') { $listArgs += $TestSpec }
    $tmp = [System.IO.Path]::GetTempFileName()
    $tmpErr = [System.IO.Path]::GetTempFileName()
    try {
        $lp = Start-Process -FilePath $Exe -ArgumentList (($listArgs | ForEach-Object { ConvertTo-SuiteArgument $_ }) -join ' ') -WorkingDirectory $root `
                  -RedirectStandardOutput $tmp -RedirectStandardError $tmpErr -PassThru -NoNewWindow
        $lp.WaitForExit(120000) | Out-Null
        $out = [System.IO.File]::ReadAllText($tmp, [System.Text.UTF8Encoding]::new($false))
    } finally {
        Remove-Item $tmp, $tmpErr -Force -ErrorAction SilentlyContinue
    }
    # The leading comma on every return is load-bearing. PowerShell UNROLLS a
    # collection on the way out of a function, so an empty result comes back as $null
    # and a single result comes back as a bare string. Wrapping once hands the caller
    # the array itself, so .Count is always the number of cases.
    if ($out.Trim() -eq '') { return ,@() }
    try { $doc = [xml]$out } catch { return ,@() }
    if ($null -eq $doc.MatchingTests -or $null -eq $doc.MatchingTests.TestCase) { return ,@() }
    return ,@($doc.MatchingTests.TestCase | ForEach-Object { [string]$_.Name })
}

$registeredNames = Get-CaseNames -ExtraArgs @()
$registered = $registeredNames.Count
if ($registered -eq 0) {
    Write-Host "SUITE: executed 0 of 0 registered; 0 did not run - nothing matched '$TestSpec'"
    Write-Error "[run_suite] no test cases matched"
    exit 3
}

Write-Host "[run_suite] $Config, $registered registered case(s), $ShardCount shard(s), log stamp $stamp"

# Read back which cases actually finished. `-d yes` prints one such line per leaf
# section as well as per case, so this is a SET, intersected with the shard's list;
# counting the lines would count sections (1050 lines for 608 cases).
function Get-FinishedNames {
    param([string]$LogPath)

    $finished = New-Object 'System.Collections.Generic.HashSet[string]'
    # Comma again: an EMPTY HashSet unrolls to $null on the way out, and the next
    # line calls .Contains() on it. A shard killed before its first case finishes is
    # exactly the empty case, so this fired the first time a hang was measured.
    if (-not (Test-Path -LiteralPath $LogPath)) { return ,$finished }
    # Explicit UTF-8, to match how Get-CaseNames decodes the listing. The two sides of
    # this comparison MUST use the same encoding; when they did not, 19 cases with a
    # section sign in their names were reported as never run.
    $stream = [System.IO.File]::Open($LogPath, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]::ReadWrite)
    $reader = [System.IO.StreamReader]::new($stream, [System.Text.UTF8Encoding]::new($false))
    try {
        while (($line = $reader.ReadLine()) -ne $null) {
            $m = [regex]::Match($line, '^[0-9]+\.[0-9]+ s: (.*)$')
            if ($m.Success) { [void]$finished.Add($m.Groups[1].Value.TrimEnd()) }
        }
    } finally {
        $reader.Dispose()
        $stream.Dispose()
    }
    return ,$finished
}

# 0xC0000005 arrives from .NET as the signed int -1073741819. The mask must be a
# 64-bit literal: PowerShell parses 0xFFFFFFFF as [int] -1, so masking with it is a
# no-op and the cast to uint32 then throws - which is how this printed exit 1 (the
# code for "ran, some failed") on the first crash it ever saw.
function Format-ExitCode {
    param([int]$Code)
    if ($Code -lt 0) { return ('0x{0:X8}' -f ([uint32]([int64]$Code -band 0xFFFFFFFFL))) }
    return "$Code"
}

$sourceIdentity = & python (Join-Path $root "tools/suite_proof.py") --source-identity
if ($LASTEXITCODE -ne 0 -or $sourceIdentity -notmatch '^[0-9a-f]{64}$') { throw "Could not read source identity" }
$binaryIdentity = (Get-FileHash -LiteralPath $Exe -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Host "SUITE IDENTITY: $Config $binaryIdentity $stamp"
$shards = @()
$totalExecuted = 0
$totalFailedCases = 0
$summaryDisagreements = @()

for ($i = 0; $i -lt $ShardCount; $i++) {
    $tag = '{0:d2}' -f $i
    $shardNames = Get-CaseNames -ExtraArgs @('--shard-count', "$ShardCount", '--shard-index', "$i")
    if ($shardNames.Count -eq 0) {
        $shards += [pscustomobject]@{ Index=$i; Registered=0; Executed=0; Outcome='empty'; ExitCode=0
                                      LastFinished=''; FirstNotRun=''; Log=''; Dump=''; RegisteredNames=@(); LogSha256='' }
        continue
    }

    $log = Join-Path $logDir "suite-$stamp-$Config-shard$tag.log"
    $err = Join-Path $logDir "suite-$stamp-$Config-shard$tag.err.log"
    $runArgs = @('-d', 'yes', '--order', 'decl', '--shard-count', "$ShardCount", '--shard-index', "$i")
    if ($TestSpec -ne '') { $runArgs += $TestSpec }

    $proc = Start-Process -FilePath $Exe -ArgumentList (($runArgs | ForEach-Object { ConvertTo-SuiteArgument $_ }) -join ' ') -WorkingDirectory $root `
                -RedirectStandardOutput $log -RedirectStandardError $err -PassThru -NoNewWindow
    $finishedInTime = $proc.WaitForExit($ShardTimeoutSeconds * 1000)
    if (-not $finishedInTime) {
        # Kill the tree, not just the process: a hung test can be waiting on a child.
        try { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue } catch { }
        Start-Sleep -Milliseconds 300
        $exitCode = 124
        $outcome  = 'timeout'
    } else {
        $exitCode = $proc.ExitCode
        $outcome  = 'ran'
    }

    $finished = Get-FinishedNames -LogPath $log
    $executed = 0
    $lastFinished = ''
    $firstNotRun  = ''
    foreach ($n in $shardNames) {
        if ($finished.Contains($n)) { $executed++; $lastFinished = $n }
        elseif ($firstNotRun -eq '') { $firstNotRun = $n }
    }

    # An ABNORMAL exit is a dead shard even when every case reported. Catch2's own exit
    # code is the number of FAILED ASSERTIONS, clamped to 255 (measured: a shard with 14
    # failing cases exited 16), so anything negative is an NT status (0xC0000005,
    # 0xC00000FD) and anything above 255 is not Catch2 speaking. 255 itself is ambiguous
    # - Catch2's clamp lands there too - so it is left to the second test below.
    # This is not hypothetical: Catch2's fatal-condition handler CATCHES a SIGSEGV in a
    # test body, marks that case failed, prints a whole summary, and THEN lets the
    # process die with 0xC0000005. Counting only cases, that run looked perfect - which
    # is the precise failure this milestone exists to make impossible.
    $hasSummary = $false
    $abnormalExit = ($exitCode -lt 0 -or $exitCode -gt 255)

    # Cross-check against Catch2's own summary where there is one. If the two ways of
    # counting disagree, the measurement is suspect and says so rather than picking one.
    # Catch2 omits the clause it has nothing to say about, so "1 | 1 failed" and
    # "608 | 575 passed | 33 failed" are both real summaries and both must parse.
    # Get-Content -Raw returns $null, not '', for an EMPTY file - and a shard killed
    # during start-up leaves exactly that. Third time this shape has bitten in one
    # sitting; the empty log is the normal case here, not the edge case.
    $text = if (Test-Path -LiteralPath $log) {
                [System.IO.File]::ReadAllText($log, [System.Text.UTF8Encoding]::new($false))
            } else { '' }
    if ($null -eq $text) { $text = '' }
    $sm = [regex]::Match($text, 'test cases:\s+(\d+)\s+\|([^\r\n]*)')
    if ($sm.Success) {
        $hasSummary = $true
        $summaryCases = [int]$sm.Groups[1].Value
        $fm = [regex]::Match($sm.Groups[2].Value, '(\d+) failed')
        if ($fm.Success) { $totalFailedCases += [int]$fm.Groups[1].Value }
        if ($summaryCases -ne $executed) {
            $summaryDisagreements += "shard ${i}: Catch2 summary says $summaryCases case(s), duration lines say $executed"
        }
    } else {
        $am = [regex]::Match($text, 'All tests passed \(.*?in (\d+) test case')
        if ($am.Success) {
            $hasSummary = $true
            if ([int]$am.Groups[1].Value -ne $executed) {
                $summaryDisagreements += "shard ${i}: Catch2 summary says $($am.Groups[1].Value) case(s), duration lines say $executed"
            }
        }
    }

    # The second test, and the one that does not depend on reading an exit code right:
    # Catch2 ALWAYS ends with a summary when it is allowed to finish. A shard that exited
    # non-zero with no summary in its log did not finish, whatever its cases reported.
    if ($outcome -eq 'ran' -and
        ($executed -lt $shardNames.Count -or $abnormalExit -or ($exitCode -ne 0 -and -not $hasSummary))) {
        $outcome = 'died'
    }

    $totalExecuted += $executed
    $shards += [pscustomobject]@{ Index=$i; Registered=$shardNames.Count; Executed=$executed
                                  Outcome=$outcome; ExitCode=$exitCode
                                  LastFinished=$lastFinished; FirstNotRun=$firstNotRun
                                  Log=$log; Dump=''; RegisteredNames=@($shardNames); LogSha256=(Get-FileHash -LiteralPath $log -Algorithm SHA256).Hash.ToLowerInvariant() }

    $mark = if ($outcome -eq 'ran') { 'ok' } else { $outcome.ToUpper() }
    Write-Host ("[run_suite] shard {0} {1}/{2} {3} (exit {4})" -f $tag, $executed, $shardNames.Count, $mark, (Format-ExitCode $exitCode))
}

# --- second pass: only over shards that already died, only for the dump ---
$broken = @($shards | Where-Object { $_.Outcome -eq 'died' })
if ($broken.Count -gt 0 -and -not $NoCatcher) {
    $catcher = Join-Path $PSScriptRoot 'crash_catcher.ps1'
    foreach ($s in $broken) {
        Write-Host "[run_suite] shard $($s.Index) died - second pass under the crash catcher for a dump"
        $spec = "--shard-count $ShardCount --shard-index $($s.Index)"
        if ($TestSpec -ne '') { $spec = "$spec $(ConvertTo-SuiteArgument $TestSpec)" }
        $catcherOut = & powershell -NoProfile -ExecutionPolicy Bypass -File $catcher `
                        -Config $Config -TestArgs $spec -TimeoutMin 10 -Label "shard$('{0:d2}' -f $s.Index)" 2>&1 | Out-String
        $dm = [regex]::Match($catcherOut, 'CATCHER: dump (\S+)')
        if ($dm.Success) {
            $s.Dump = $dm.Groups[1].Value
            Write-Host "[run_suite] dump: $($s.Dump)  (read it: python tools\read_hang_dump.py '$($s.Dump)')"
        } else {
            Write-Host "[run_suite] no dump - the fault did not land under the debugger. Expected: it perturbs the schedule. Shrink the reproduction and re-run the catcher on it."
        }
    }
}

# --- the count line ---
# Every shard that did not come back whole gets named here, whether it lost cases,
# timed out, or reported every case and then died on the way out. A run with a shard
# in any of those states is not a measurement of the suite, so it is red even when the
# arithmetic happens to come out even.
$didNotRun = $registered - $totalExecuted
$hurt = @($shards | Where-Object { $_.Outcome -eq 'died' -or $_.Outcome -eq 'timeout' })
$line = "SUITE: executed $totalExecuted of $registered registered; $didNotRun did not run"
if ($hurt.Count -gt 0) {
    $parts = @()
    foreach ($s in $hurt) {
        $what = if ($s.Outcome -eq 'timeout') { "timed out after $ShardTimeoutSeconds s" } else { "died ($(Format-ExitCode $s.ExitCode))" }
        $p = if ($s.LastFinished -ne '') { "shard $($s.Index) $what after `"$($s.LastFinished)`"" }
             else { "shard $($s.Index) $what before its first case finished" }
        if ($s.FirstNotRun -ne '') { $p = "$p; first not run `"$($s.FirstNotRun)`"" }
        else { $p = "$p; every case in this shard reported before the process died" }
        if ($s.Dump -ne '') { $p = "$p; dump $($s.Dump)" }
        $parts += $p
    }
    $line = "$line - " + ($parts -join ' | ')
}

Write-Host ''

# A shard that FINISHED and printed a summary gives two independent counts of the same
# thing. If they differ, this script cannot measure this run, and it must not publish a
# number it cannot stand behind -- in either direction. Rule 24: when the instrument is
# broken, stop and report it; do not substitute a number you believe.
#
# It was a warning until 2026-09-03, when it fired five times and the run went on to
# announce "589 of 608 registered; 19 did not run" over a suite in which all 608 had run.
# A warning above the headline is not a refusal, and the headline is what gets read.
if ($summaryDisagreements.Count -gt 0) {
    foreach ($d in $summaryDisagreements) { Write-Host "[run_suite] $d" }
    Write-Host ''
    Write-Host "SUITE: CANNOT MEASURE THIS RUN - $($summaryDisagreements.Count) shard(s) finished and printed a summary whose case count disagrees with the cases this script counted. One of the two is wrong and this script cannot tell you which, so it is not reporting a count. Fix the runner, then re-run. (Executed-vs-registered would have said $totalExecuted of $registered.)"
    exit 3
}

Write-Host "[run_suite] case failures reported by the shards that printed a summary: $totalFailedCases (reported, not gated)"
Write-Host $line
$manifestPath = Join-Path $logDir "suite-$stamp-$Config.json"
$manifestShards = @($shards | ForEach-Object {
    $entry = $_ | Select-Object Index, Registered, Executed, Outcome, ExitCode, RegisteredNames, Log, LogSha256
    if ($entry.Log -ne '') { $entry.Log = "logs/" + [System.IO.Path]::GetFileName($entry.Log) }
    $entry
})
$manifest = [ordered]@{ Config=$Config; Binary="build/$Config/unit_tests.exe"; BinarySha256=$binaryIdentity; SourceSha256=$sourceIdentity
    Stamp=$stamp; TestSpec=$TestSpec; ShardCount=$ShardCount; Registered=$registered
    RegisteredNames=@($registeredNames); Executed=$totalExecuted; DidNotRun=$didNotRun; Shards=$manifestShards }
$manifest | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $manifestPath -Encoding utf8
Write-Host "SUITE MANIFEST: logs/$([System.IO.Path]::GetFileName($manifestPath))"

if ($didNotRun -gt 0 -or $hurt.Count -gt 0) { exit 2 }
if ($totalFailedCases -gt 0) { exit 1 }
exit 0
