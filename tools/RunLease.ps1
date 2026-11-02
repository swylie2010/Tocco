# RunLease.ps1 -- one OS-owned run per repository/configuration.
#
# A named mutex is released by Windows if its owner dies, so a stale PID cannot
# become authority to kill another process. The sidecar is diagnostic only: it
# records the exact owner PID, process start time, executable and command.

function Get-ToccoRunConfiguration {
    param([string]$CommandLine)
    if ($CommandLine -match '(?i)--config\s+([A-Za-z0-9_-]+)') { return $Matches[1].ToLowerInvariant() }
    if ($CommandLine -match '(?i)build[/\\](Debug|Release|RelWithDebInfo|MinSizeRel)') { return $Matches[1].ToLowerInvariant() }
    return 'shared'
}

function Enter-ToccoRunLease {
    param([string]$RepositoryRoot, [string]$CommandLine, [int]$WaitMilliseconds = 2000)
    $config = Get-ToccoRunConfiguration $CommandLine
    $identity = ([System.IO.Path]::GetFullPath($RepositoryRoot)).ToLowerInvariant() + '|' + $config
    $hashBytes = [System.Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($identity))
    $key = [Convert]::ToHexString($hashBytes).Substring(0, 20)
    $mutex = [Threading.Mutex]::new($false, "Local\ToccoRunLease_$key")
    $acquired = $false
    try { $acquired = $mutex.WaitOne($WaitMilliseconds) }
    catch [Threading.AbandonedMutexException] { $acquired = $true }
    $leaseDir = Join-Path $RepositoryRoot '.run'
    $sidecar = Join-Path $leaseDir "lease-$config.json"
    if (-not $acquired) {
        $owner = if (Test-Path -LiteralPath $sidecar) { Get-Content -Raw -LiteralPath $sidecar } else { 'owner details unavailable' }
        $mutex.Dispose()
        return [pscustomobject]@{ Acquired = $false; Configuration = $config; Owner = $owner }
    }
    New-Item -ItemType Directory -Force -Path $leaseDir | Out-Null
    $self = Get-Process -Id $PID
    [ordered]@{
        repository = [System.IO.Path]::GetFullPath($RepositoryRoot)
        configuration = $config
        owner_pid = $PID
        owner_start_utc = $self.StartTime.ToUniversalTime().ToString('o')
        owner_path = $self.Path
        command = $CommandLine
    } | ConvertTo-Json | Set-Content -LiteralPath $sidecar -Encoding utf8
    return [pscustomobject]@{ Acquired = $true; Configuration = $config; Mutex = $mutex; Sidecar = $sidecar }
}

function Exit-ToccoRunLease {
    param($Lease)
    if (-not $Lease -or -not $Lease.Acquired) { return }
    try { $Lease.Mutex.ReleaseMutex() } catch {}
    $Lease.Mutex.Dispose()
}
