# run.ps1 - the ONE DOOR for running commands in the Tocco repo.
#
#   .\run.ps1 <program> <arg> <arg> ...
#   .\run.ps1 -TimeoutMinutes 90 <program> <arg> <arg> ...
#
# Examples:
#   pwsh -File run.ps1 cmake --build build --config Debug
#   pwsh -File run.ps1 build\Debug\unit_tests.exe "[r23]"
#   pwsh -File run.ps1 build/Debug/unit_tests.exe -s "Loudness that is measured"
#   pwsh -File run.ps1 -TimeoutMinutes 90 powershell -File run_tests.ps1 -Asan
#
# WHY THIS EXISTS (the four ways runs used to hang, all closed here):
#   1. PIPE DEADLOCK: a process printing more than the pipe buffer while the
#      caller isn't reading freezes both sides, silently. Here, output goes to a
#      LOG FILE, never a pipe — deadlock becomes impossible. Read the log after.
#   2. SWAP-DEATH: MSVC spawns enough parallel compilers to eat all RAM and the
#      whole machine "fails with no notification." Here, CMAKE_BUILD_PARALLEL_LEVEL
#      caps build parallelism to leave headroom.
#   3. WAITING FOREVER: every run gets a hard timeout. On expiry the whole
#      process tree is killed and the log tells you where it died. A dead run
#      that names its killer beats a live run nobody can see.
#   4. ZOMBIES: preflight.ps1 runs first and kills last run's leftovers, so one
#      hung run can't plant the next.
#
# RULES OF THE DOOR:
#   - MUST be run under PowerShell 7+ (pwsh). Windows PowerShell 5.1 omits $proc.ExitCode.
#   - NEVER launch the GUI (Tocco.exe) through this or any agent shell and wait
#     on it. GUI apps do not "finish." Agent-driven app runs use headless/MCP.
#   - Logs land in logs\<timestamp>-run.log. The tail is printed on completion;
#     the log is the record, and its last line is always "EXIT: <n>".
#   - HOW TO TELL A RUN HAPPENED: it prints "[run] log: <path>" and the log's last
#     line reads "EXIT: <n>". No log line means the door refused before running,
#     and whatever exit code you saw is not a result.
#
# THE DOOR'S OWN EXIT CODES (anything else is the child program's):
#     1  refused - not running under pwsh 7+
#     2  refused - you asked it to launch the GUI
#     3  refused - no command, or no program at the path you named
#   124  the run was killed on timeout
#
# ONE TRAP, AND IT CANNOT BE CLOSED: this script has a parameter named -Command,
# so `run.ps1 powershell -Command "..."` hands YOUR -Command to run.ps1 and dies
# with "a positional parameter cannot be found". PowerShell binds parameter names
# before the script runs and `--` does not escape it (both verified 2026-08-31).
# Write it either of these ways instead:
#     pwsh -File run.ps1 powershell -File some_script.ps1
#     pwsh -File run.ps1 -Command "powershell -Command exit 0"
#
# ---------------------------------------------------------------------------
# THREE CONTRACTS THIS DOOR KEEPS. Each one is here because it was broken, and
# each break made the door lie rather than fail.
#
# (1) THE ARGUMENTS YOU WROTE ARE THE ARGUMENTS THAT RUN.
#
#     This used to be false. The command was flattened with `-join " "` and
#     handed to `cmd /c`, which parsed the string a second time. Two failures,
#     both measured 2026-08-31:
#
#       pwsh -File run.ps1 build/Debug/unit_tests.exe --help
#         -> "'build' is not recognized as an internal or external command"
#            (cmd will not take a forward-slash program path; only the
#            backslash spelling worked, and nothing said why)
#
#       pwsh -File run.ps1 build\Debug\unit_tests.exe "a name with spaces"
#         -> Filters: "a" "name" "with" "spaces"   <- four filters, not one
#            Every Catch2 test NAME contains spaces, so before this fix only
#            tag filters could be used through the door. A repo path with a
#            space in it would have broken builds outright.
#
#     `cmd` is gone. The program is resolved here (relative paths against the
#     repo root, either slash), and the remaining arguments are quoted with the
#     Windows CommandLineToArgvW rules and passed straight to the process.
#     Start-Process is NOT given an array: PowerShell joins an -ArgumentList
#     array with spaces and quotes nothing, which is the same bug wearing a
#     different hat. Verified by probe before this was written.
#
#     LEGACY FORM: `run.ps1 -Command "cmake --build build --config Debug"` —
#     one pre-flattened string — is still accepted, because package.ps1 and the
#     older spec documents are written that way. It is split here on quote
#     boundaries and the door says out loud that it did so. Prefer the plain
#     form; the flattening is the disease, not the cure.
#
# (2) THE DEFAULT TIMEOUT IS LONGER THAN THE BUILD IT GUARDS.
#
#     The default was 20 minutes. A full Debug build of unit_tests was measured
#     at 23 minutes on this machine (17:19:07 -> 17:42:16, 2026-08-31), so the
#     default killed a HEALTHY build and reported it as a hang — the timeout
#     meant to expose stalls was manufacturing them. The default is now 45
#     minutes, about twice the measured full build. Raise it per-run with
#     -TimeoutMinutes for ASan or the E2E suites.
#
# (3) PositionalBinding=$false is load-bearing, not style.
#
#     Without it PowerShell gives -TimeoutMinutes position 0, so the documented
#     form
#
#         pwsh -File run.ps1 cmake --build build --config Debug
#
#     tried to bind "cmake" to an [int] and failed. Parameter binding happens
#     BEFORE the script body, so no log was written, nothing ran — and
#     pwsh -File still exited 0. The door reported success for a run that never
#     happened, which is the exact failure Rule 24 exists to make impossible.
# ---------------------------------------------------------------------------
[CmdletBinding(PositionalBinding = $false)]
param(
    [ValidateRange(1, 600)]
    [int]$TimeoutMinutes = 45,
    [Parameter(Mandatory = $true, Position = 0, ValueFromRemainingArguments = $true)]
    [string[]]$Command
)

# Refuse with the exit code the header promises. Write-Error cannot do this job:
# once $ErrorActionPreference is "Stop" it raises a terminating error, so the
# script dies on the Write-Error line and `pwsh -File` reports 1 — the `exit 2`
# and `exit 3` documented below were unreachable, and the operator saw a
# stack-trace box instead of a sentence. Found while proving this file, 2026-08-31.
function Stop-Run {
    param([string]$Message, [int]$ExitCode)
    [Console]::Error.WriteLine("[run] REJECTED: $Message")
    exit $ExitCode
}

if ($PSVersionTable.PSVersion.Major -lt 7) {
    Stop-Run "run.ps1 must be executed under PowerShell 7+ (pwsh). Windows PowerShell 5.1 does not populate `$proc.ExitCode; every log written this way ends in a blank EXIT and proves nothing. Run via pwsh." 1
}

$ErrorActionPreference = "Stop"
$repoRoot = Split-Path -Parent $MyInvocation.MyCommand.Path

# Quote one argument the way CreateProcess/CommandLineToArgvW will read it back:
# quote it if it is empty or holds whitespace or a quote; double the backslashes
# that run into a quote (or into the closing quote); escape a literal quote.
# Anything looser and an argument silently arrives as two.
function ConvertTo-NativeArgument {
    param([string]$Value)

    if ($Value -ne "" -and $Value -notmatch '[\s"]') { return $Value }

    $sb = [System.Text.StringBuilder]::new()
    [void]$sb.Append('"')
    $slashes = 0
    foreach ($ch in $Value.ToCharArray()) {
        if ($ch -eq '\') { $slashes++; continue }
        if ($ch -eq '"') {
            [void]$sb.Append('\' * ($slashes * 2 + 1))
            [void]$sb.Append('"')
            $slashes = 0
            continue
        }
        if ($slashes -gt 0) { [void]$sb.Append('\' * $slashes); $slashes = 0 }
        [void]$sb.Append($ch)
    }
    if ($slashes -gt 0) { [void]$sb.Append('\' * ($slashes * 2)) }
    [void]$sb.Append('"')
    return $sb.ToString()
}

# Append a child's output file into the log byte for byte. Never re-encode: the
# compiler writes in the console codepage and reading it back as UTF-8 would
# invent mojibake that no tool actually produced.
function Add-FileToLog {
    param([string]$Source, [string]$LogPath)

    if (-not (Test-Path -LiteralPath $Source)) { return 0 }
    $bytes = (Get-Item -LiteralPath $Source).Length
    if ($bytes -eq 0) { return 0 }

    $dst = [System.IO.File]::Open($LogPath, [System.IO.FileMode]::Append, [System.IO.FileAccess]::Write, [System.IO.FileShare]::Read)
    try {
        $src = [System.IO.File]::Open($Source, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]::ReadWrite)
        try { $src.CopyTo($dst) } finally { $src.Dispose() }
    } finally { $dst.Dispose() }
    return $bytes
}

# --- Refuse the classic mistake: launching the GUI and waiting on it. ---
if (($Command -join " ") -match "Tocco\.exe") {
    Stop-Run "run.ps1 will not launch Tocco.exe: a GUI app never 'finishes', so the run would hang by design. To open the Tocco GUI, use tools/open_tocco_gui.ps1 instead." 2
}

# --- The legacy one-string form, unflattened. ---
# `-Command "cmake --build build"` arrives as a single element with spaces in it.
# A real single argument that happens to contain spaces (a program under
# "C:\Program Files\...") is a FILE, so ask the disk before splitting anything.
$tokens = @($Command)
$wasFlattened = $false
if ($tokens.Count -eq 1 -and $tokens[0] -match '\s') {
    $asPath = $tokens[0]
    $looksLikeFile = (Test-Path -LiteralPath $asPath) -or (Test-Path -LiteralPath (Join-Path $repoRoot $asPath))
    if (-not $looksLikeFile) {
        $tokens = @([regex]::Matches($asPath, '(?:[^\s"]+|"[^"]*")+') |
            ForEach-Object { $_.Value -replace '"', '' })
        $wasFlattened = $true
    }
}

if ($tokens.Count -eq 0 -or [string]::IsNullOrWhiteSpace($tokens[0])) {
    Stop-Run "no command given. Usage: pwsh -File run.ps1 <program> <args...>" 3
}

# --- Resolve the program itself, so a forward slash is just a slash. ---
$exeSpec = $tokens[0]
$exe = $exeSpec
if ($exeSpec -match '[\\/]') {
    $candidate = if ([System.IO.Path]::IsPathRooted($exeSpec)) { $exeSpec } else { Join-Path $repoRoot $exeSpec }
    $resolved = Resolve-Path -LiteralPath $candidate -ErrorAction SilentlyContinue
    if (-not $resolved) {
        Stop-Run "no program at '$exeSpec'. Looked for: $candidate. Nothing ran and no log was written, so any exit code you see is not a result." 3
    }
    $exe = $resolved.ProviderPath
}

$rest = @()
if ($tokens.Count -gt 1) { $rest = $tokens[1..($tokens.Count - 1)] }
$argLine = ($rest | ForEach-Object { ConvertTo-NativeArgument $_ }) -join " "

# What the log and the console show is the argv that will actually run, quoted
# the way you would have to type it. If this line is not what you meant, the run
# is already wrong and you can see it before it starts.
$displayLine = (@($exeSpec) + $rest | ForEach-Object { ConvertTo-NativeArgument $_ }) -join " "

# --- Run ownership: exact repository/configuration, owned by this process. ---
. (Join-Path $repoRoot "tools/RunLease.ps1")
$runLease = Enter-ToccoRunLease -RepositoryRoot $repoRoot -CommandLine $displayLine -WaitMilliseconds 2000
if (-not $runLease.Acquired) {
    Stop-Run "another '$($runLease.Configuration)' run owns this repository lease. Owner: $($runLease.Owner)" 1
}

# --- Preflight: clear zombies and locks. ---
& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repoRoot "preflight.ps1") -TargetCommand $displayLine
if ($LASTEXITCODE -ne 0) { $preflightCode = $LASTEXITCODE; Exit-ToccoRunLease $runLease; exit $preflightCode }

# --- Ensure CMake and build tools are on PATH if available ---
# The developer machine keeps CMake in PlatformIO; elsewhere CMake is simply on PATH.
$pioCmakePath = Join-Path $env:USERPROFILE ".platformio\packages\tool-cmake\bin"
$vsCmakePath = "C:\Program Files (x86)\Microsoft Visual Studio\2019\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin"
if (Test-Path $pioCmakePath) {
    $env:PATH = "$pioCmakePath;$env:PATH"
} elseif (Test-Path $vsCmakePath) {
    $env:PATH = "$vsCmakePath;$env:PATH"
}

# --- A bare program name must exist before a log claims anything ran (F76). ---
#     A newcomer without CMake or Python used to get an opaque launch error; now the
#     missing component is named, with where to get it.
if ($exeSpec -notmatch '[\\/]' -and -not (Get-Command $exeSpec -ErrorAction SilentlyContinue)) {
    $hint = switch -Regex ($exeSpec) {
        '^cmake(\.exe)?$' { ' Install CMake 3.20 or newer (cmake.org, or the C++ CMake tools of Visual Studio Build Tools) and put it on PATH. See developer/BUILDING.md.' }
        '^(py|python|python3)(\.exe)?$' { ' Install Python (3.14 is what Tocco is tested with) from python.org and tick Add to PATH. See developer/BUILDING.md.' }
        default { '' }
    }
    Exit-ToccoRunLease $runLease
    Stop-Run "'$exeSpec' was not found on PATH. Nothing ran.$hint" 3
}

# --- Cap build parallelism (cmake --build respects this env var). ---
if (-not $env:CMAKE_BUILD_PARALLEL_LEVEL) { $env:CMAKE_BUILD_PARALLEL_LEVEL = "4" }

# --- Disable file IPC for agent-driven headless/test runs ---
$env:TOCCO_DISABLE_FILE_IPC = "1"

# --- Log file. ---
$logDir = Join-Path $repoRoot "logs"
New-Item -ItemType Directory -Force -Path $logDir | Out-Null
$stamp = Get-Date -Format "yyyyMMdd-HHmmss"
$log = Join-Path $logDir "$stamp-run.log"
$outFile = "$log.out"
$errFile = "$log.err"

"COMMAND: $displayLine`r`nSTART:   $(Get-Date -Format o)`r`nTIMEOUT: $TimeoutMinutes min`r`n$('-' * 60)" |
    Out-File -FilePath $log -Encoding utf8

Write-Host "[run] $displayLine"
if ($wasFlattened) {
    Write-Warning "[run] one pre-flattened string was split into $($tokens.Count) arguments (shown above). The plain form 'run.ps1 <program> <args...>' needs no splitting."
}
Write-Host "[run] log: $log  (timeout ${TimeoutMinutes}m)"
# The child writes to $outFile and it is folded into the log when the run ENDS, so
# until then the log holds only this header. That is a real difference from the old
# `cmd /c >> log` behaviour, where output streamed in live - and it matters most
# exactly when you care most: a long build you want to watch, or one that was killed
# from outside, where run.ps1 never reached its own fold step. So the live file is
# named here. Tail it, not the log, while a run is still going.
Write-Host "[run] live: $outFile  (tail this while it runs; folded into the log at the end)"

# --- Execute. Both streams go to files, never a pipe (reason 1 in the header). ---
$startArgs = @{
    FilePath               = $exe
    WorkingDirectory       = $repoRoot
    PassThru               = $true
    NoNewWindow            = $true
    RedirectStandardOutput = $outFile
    RedirectStandardError  = $errFile
}
if ($argLine) { $startArgs.ArgumentList = $argLine }
$proc = Start-Process @startArgs

$finished = $proc.WaitForExit($TimeoutMinutes * 60 * 1000)

if (-not $finished) {
    & taskkill /PID $proc.Id /T /F 2>$null | Out-Null
    Start-Sleep -Milliseconds 200
}

# --- Fold the child's output into the log, stdout first, stderr under a marker. ---
try {
    [void](Add-FileToLog -Source $outFile -LogPath $log)
    $errBytes = (Test-Path -LiteralPath $errFile) ? (Get-Item -LiteralPath $errFile).Length : 0
    if ($errBytes -gt 0) {
        "`r`n--- stderr ---" | Out-File -FilePath $log -Append -Encoding utf8
        [void](Add-FileToLog -Source $errFile -LogPath $log)
    }
} catch {
    "`r`n[run] could not fold child output into this log: $($_.Exception.Message)" |
        Out-File -FilePath $log -Append -Encoding utf8 -ErrorAction SilentlyContinue
}
Remove-Item -LiteralPath $outFile, $errFile -Force -ErrorAction SilentlyContinue

if (-not $finished) {
    try {
        "`r`n$('-' * 60)`r`nTIMEOUT after $TimeoutMinutes minutes - killing process tree.`r`nEND:  $(Get-Date -Format o)`r`nEXIT: 124" |
            Out-File -FilePath $log -Append -Encoding utf8 -ErrorAction SilentlyContinue
    } catch {}
    Write-Host ""
    Write-Warning "[run] TIMED OUT after ${TimeoutMinutes}m. Process tree killed. Last 40 log lines:"
    Get-Content $log -Tail 40
    Write-Host "[run] full log: $log"
    Exit-ToccoRunLease $runLease
    exit 124
}

$code = $proc.ExitCode
try {
    "`r`n$('-' * 60)`r`nEND:  $(Get-Date -Format o)`r`nEXIT: $code" |
        Out-File -FilePath $log -Append -Encoding utf8
} catch {}

Write-Host ""
if ($code -eq 0) {
    Write-Host "[run] OK (exit 0). Last 15 log lines:"
    Get-Content $log -Tail 15
} else {
    Write-Warning "[run] FAILED (exit $code). Last 40 log lines:"
    Get-Content $log -Tail 40
}
Write-Host "[run] full log: $log"
Exit-ToccoRunLease $runLease
exit $code
