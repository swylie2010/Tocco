# run.ps1 - the ONE DOOR for running commands in the Tocco repo.
#
#   .\run.ps1 <command and args>
#   .\run.ps1 -TimeoutMinutes 45 <command and args>
#
# Examples:
#   .\run.ps1 cmake --build build --config Debug
#   .\run.ps1 build\Debug\unit_tests.exe -w NoAssertions
#   .\run.ps1 -TimeoutMinutes 60 powershell -File run_tests.ps1
#   .\run.ps1 -TimeoutMinutes 90 powershell -File run_tests.ps1 -Asan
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
param(
    [int]$TimeoutMinutes = 20,
    [Parameter(Mandatory = $true, ValueFromRemainingArguments = $true)]
    [string[]]$Command
)

if ($PSVersionTable.PSVersion.Major -lt 7) {
    Write-Error "[run] REJECTED: run.ps1 must be executed under PowerShell 7+ (pwsh). Windows PowerShell 5.1 does not populate `$proc.ExitCode; every log written this way ends in a blank EXIT and proves nothing. Run via pwsh."
    exit 1
}

$ErrorActionPreference = "Stop"
$repoRoot = Split-Path -Parent $MyInvocation.MyCommand.Path

# --- Refuse the classic mistake: launching the GUI and waiting on it. ---
if (($Command -join " ") -match "Tocco\.exe") {
    Write-Error "run.ps1 will not launch Tocco.exe: a GUI app never 'finishes', so the run would hang by design. To open the Tocco GUI, use tools/open_tocco_gui.ps1 instead."
    exit 2
}

# --- Preflight: clear zombies and locks. ---
& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repoRoot "preflight.ps1") -TargetCommand ($Command -join " ")
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

# --- Ensure CMake and build tools are on PATH if available ---
$pioCmakePath = "C:\Users\user\.platformio\packages\tool-cmake\bin"
$vsCmakePath = "C:\Program Files (x86)\Microsoft Visual Studio\2019\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin"
if (Test-Path $pioCmakePath) {
    $env:PATH = "$pioCmakePath;$env:PATH"
} elseif (Test-Path $vsCmakePath) {
    $env:PATH = "$vsCmakePath;$env:PATH"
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

$cmdLine = $Command -join " "
"COMMAND: $cmdLine`r`nSTART:   $(Get-Date -Format o)`r`nTIMEOUT: $TimeoutMinutes min`r`n$('-' * 60)" |
    Out-File -FilePath $log -Encoding utf8

Write-Host "[run] $cmdLine"
Write-Host "[run] log: $log  (timeout ${TimeoutMinutes}m)"

# --- Execute via cmd /c with BOTH streams redirected into the log file. ---
$proc = Start-Process -FilePath "cmd.exe" `
    -ArgumentList "/c", "$cmdLine >> `"$log`" 2>&1" `
    -WorkingDirectory $repoRoot -PassThru -NoNewWindow

$finished = $proc.WaitForExit($TimeoutMinutes * 60 * 1000)

if (-not $finished) {
    & taskkill /PID $proc.Id /T /F 2>$null | Out-Null
    Start-Sleep -Milliseconds 200
    "`r`n$('-' * 60)`r`nTIMEOUT after $TimeoutMinutes minutes - killing process tree.`r`nEND:  $(Get-Date -Format o)`r`nEXIT: 124" |
        Out-File -FilePath $log -Append -Encoding utf8
    Write-Host ""
    Write-Warning "[run] TIMED OUT after ${TimeoutMinutes}m. Process tree killed. Last 40 log lines:"
    Get-Content $log -Tail 40
    Write-Host "[run] full log: $log"
    exit 124
}

$code = $proc.ExitCode
"`r`n$('-' * 60)`r`nEND:  $(Get-Date -Format o)`r`nEXIT: $code" |
    Out-File -FilePath $log -Append -Encoding utf8

Write-Host ""
if ($code -eq 0) {
    Write-Host "[run] OK (exit 0). Last 15 log lines:"
    Get-Content $log -Tail 15
} else {
    Write-Warning "[run] FAILED (exit $code). Last 40 log lines:"
    Get-Content $log -Tail 40
}
Write-Host "[run] full log: $log"
exit $code
