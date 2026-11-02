# tools/open_tocco_gui.ps1 — The sanctioned door for opening the Tocco GUI
#
# Spec: R12 Sitting 2 (docs/superpowers/specs/2026-08-17-tocco-r12-the-visible-door-spec.md)
#
# WHAT THIS SCRIPT DOES:
# 1. Checks if a visible Tocco GUI is already running (via mcp_ipc/gui_alive.json sentinel).
#    If visible and alive, prints PID and bounds and exits 0 (idempotent).
# 2. Kills only headless zombies (discriminated by command line containing --headless or --mcp).
# 3. Launches Tocco.exe via WMI (Invoke-CimMethod Win32_Process.Create) outside the agent's
#    job object, with CurrentDirectory pinned to repo root.
# 4. Waits up to 15 s (hard deadline) for mcp_ipc/gui_alive.json to report visible: true.
# 5. Exits 0 with the sentinel JSON printed on success, or non-zero on failure.

param(
    [string]$ProjectRoot
)

$ErrorActionPreference = "Stop"

if (-not $ProjectRoot) {
    $scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
    $ProjectRoot = Split-Path -Parent $scriptDir
}
$ProjectRoot = (Get-Item $ProjectRoot).FullName

$appDataSentinel = Join-Path $env:APPDATA "Tocco\ipc\gui_alive.json"
$repoSentinel = Join-Path (Join-Path $ProjectRoot "mcp_ipc") "gui_alive.json"

# Function to read and validate the sentinel
function Get-ValidSentinel {
    param([string]$Path)
    if (-not (Test-Path $Path)) { return $null }
    try {
        $raw = Get-Content $Path -Raw -ErrorAction SilentlyContinue
        if (-not $raw) { return $null }
        $data = ConvertFrom-Json $raw -ErrorAction SilentlyContinue
        if (-not $data) { return $null }
        
        # Check process is actually alive
        $proc = Get-Process -Id $data.pid -ErrorAction SilentlyContinue
        if (-not $proc) { return $null }

        # Check timestamp freshness (must be within 10 seconds)
        if ($data.timestamp_unix) {
            $nowUnix = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds() / 1000.0
            if (($nowUnix - $data.timestamp_unix) -gt 10.0) {
                return $null
            }
        }
        return $data
    } catch {
        return $null
    }
}

function Get-ActiveSentinel {
    $s1 = Get-ValidSentinel -Path $appDataSentinel
    if ($s1) { return $s1 }
    return Get-ValidSentinel -Path $repoSentinel
}

# 1. Check if a visible Tocco GUI is already running
$existingSentinel = Get-ActiveSentinel
if ($existingSentinel -and $existingSentinel.visible -eq $true) {
    $pidStr = $existingSentinel.pid
    $boundsStr = ($existingSentinel.bounds | ConvertTo-Json -Compress)
    Write-Host "[open_tocco_gui] Tocco GUI is already running and visible (PID $pidStr, bounds $boundsStr)."
    Write-Host ($existingSentinel | ConvertTo-Json -Compress)
    exit 0
}

# 2. Kill only HEADLESS zombies (discriminated by command line containing --headless or --mcp)
$toccoProcs = Get-CimInstance Win32_Process -Filter "Name = 'Tocco.exe' OR Name = 'Tocco'" -ErrorAction SilentlyContinue
foreach ($p in $toccoProcs) {
    $cmd = $p.CommandLine
    if ($cmd -and ($cmd -like "*--headless*" -or $cmd -like "*--mcp*")) {
        Write-Host "[open_tocco_gui] Killing headless Tocco zombie (PID $($p.ProcessId))"
        Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue
    } else {
        Write-Host "[open_tocco_gui] Preserving non-headless Tocco process (PID $($p.ProcessId))"
    }
}

# 3. Locate binary (Release preferred, fallback to Debug)
$exePath = Join-Path $ProjectRoot "build\Release\Tocco.exe"
if (-not (Test-Path $exePath)) {
    $exePath = Join-Path $ProjectRoot "build\Debug\Tocco.exe"
}
if (-not (Test-Path $exePath)) {
    Write-Error "[open_tocco_gui] Cannot find Tocco.exe in build\Release or build\Debug. Build Tocco before launching."
    exit 1
}

# 4. Launch via WMI Win32_Process.Create outside agent job object
Write-Host "[open_tocco_gui] Launching $exePath via WMI..."
$launchCmd = "`"$exePath`" --project-root `"$ProjectRoot`""
$startupInfo = New-CimInstance -ClassName Win32_ProcessStartup -Property @{
    ShowWindow = [uint16]1
} -ClientOnly

$res = Invoke-CimMethod -ClassName Win32_Process -MethodName Create -Arguments @{
    CommandLine = $launchCmd
    CurrentDirectory = $ProjectRoot
    ProcessStartupInformation = $startupInfo
}

if ($res.ReturnValue -ne 0) {
    Write-Error "[open_tocco_gui] WMI Win32_Process.Create failed with return code $($res.ReturnValue)."
    exit 1
}

$launchedPid = $res.ProcessId

# 5. Wait for gui_alive.json to report visible: true.
#
# THE DEADLINE WAS 15 SECONDS, AND A NORMAL COLD START IS SLOWER THAN THAT.
# On 2026-09-01 Sowily ran Play Tocco.bat, got
#     FAILED TO OPEN TOCCO GUI - Read the error above.
# and then watched Tocco open by itself and play a song perfectly well. The app
# was never in trouble; the launcher had already given up on it. A front door that
# cries failure on a healthy start is worse than no check at all, because it
# teaches you to ignore the one message that would matter when something IS wrong.
#
# 15 s was never measured -- a Release build that has just been relinked has to be
# paged in and virus-scanned before it draws anything. The bound below is
# deliberately generous rather than tight, and the script now PRINTS the time it
# actually took on every successful launch, so the real distribution gets written
# down instead of guessed at. Tighten it when there is a measurement to tighten to.
$timeoutSeconds = 90
Write-Host "[open_tocco_gui] WMI process created successfully (PID $launchedPid). Waiting up to ${timeoutSeconds}s for the GUI to report itself visible..."

$startedAt = [DateTime]::UtcNow
$deadline = $startedAt.AddSeconds($timeoutSeconds)
$guiAlive = $false
$sentinel = $null
$lastNotice = 0

while ([DateTime]::UtcNow -lt $deadline) {
    Start-Sleep -Milliseconds 250
    $sentinel = Get-ActiveSentinel
    if ($sentinel -and $sentinel.pid -eq $launchedPid -and $sentinel.visible -eq $true) {
        $guiAlive = $true
        break
    }

    # Check if process died prematurely
    $pCheck = Get-Process -Id $launchedPid -ErrorAction SilentlyContinue
    if (-not $pCheck) {
        Write-Error "[open_tocco_gui] Process PID $launchedPid exited prematurely during GUI startup."
        exit 1
    }

    # Say something every 5 s. A silent wait and a hung wait look identical, and
    # the whole complaint here was not knowing which one you were watching.
    $elapsed = [int]([DateTime]::UtcNow - $startedAt).TotalSeconds
    if ($elapsed -ge $lastNotice + 5) {
        $lastNotice = $elapsed
        $what = if ($sentinel) { "sentinel says visible: $($sentinel.visible)" } else { "no sentinel written yet" }
        Write-Host "[open_tocco_gui]   ${elapsed}s - process alive, $what"
    }
}

if (-not $guiAlive) {
    # Say what was actually seen. "Timed out" alone sent Sowily looking for a fault
    # in the app when the app was fine.
    Write-Warning "[open_tocco_gui] Gave up after ${timeoutSeconds}s waiting for the GUI to report itself visible."
    if ($sentinel) {
        Write-Warning "[open_tocco_gui] Last sentinel: $($sentinel | ConvertTo-Json -Compress)"
        if ($sentinel.pid -ne $launchedPid) {
            Write-Warning "[open_tocco_gui] That sentinel belongs to PID $($sentinel.pid), not the process just launched ($launchedPid) -- another Tocco is running and owns the IPC folder."
        }
    } else {
        Write-Warning "[open_tocco_gui] No sentinel file was ever written, so the app did not reach its MCP startup."
    }
    Write-Warning "[open_tocco_gui] PID $launchedPid is still running. If a Tocco window is on screen, it is working and this check is wrong -- say so, because that is a bug in this script, not in the app."
    exit 1
}

$tookSeconds = [math]::Round(([DateTime]::UtcNow - $startedAt).TotalSeconds, 1)
Write-Host "[open_tocco_gui] SUCCESS: Tocco GUI is live and visible after ${tookSeconds}s (deadline ${timeoutSeconds}s)."
Write-Host ($sentinel | ConvertTo-Json -Compress)
exit 0
