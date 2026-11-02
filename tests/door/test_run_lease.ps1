$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
. (Join-Path $repoRoot 'tools/RunLease.ps1')
$fixture = Join-Path ([IO.Path]::GetTempPath()) ("ToccoRunLease-" + [guid]::NewGuid())
New-Item -ItemType Directory -Path $fixture | Out-Null
try {
    $first = Enter-ToccoRunLease $fixture 'cmake --build build --config Debug' 20
    if (-not $first.Acquired) { throw 'first Debug lease was refused' }
    $probe = Join-Path $fixture 'probe.txt'
    $probeScript = Join-Path $PSScriptRoot 'run_lease_probe.ps1'
    $child = Start-Process pwsh -ArgumentList @('-NoProfile', '-File', $probeScript,
        '-RepositoryRoot', $fixture, '-CommandLine', 'build/Debug/unit_tests.exe', '-OutputPath', $probe) -Wait -PassThru
    if ($child.ExitCode -ne 0 -or (Get-Content -Raw $probe).Trim() -ne 'refused') {
        throw 'second Debug lease was incorrectly granted'
    }
    $release = Enter-ToccoRunLease $fixture 'cmake --build build --config Release' 20
    if (-not $release.Acquired) { throw 'independent Release lease was refused' }
    $otherCheckout = Join-Path ([IO.Path]::GetTempPath()) ("ToccoRunLeaseOther-" + [guid]::NewGuid())
    New-Item -ItemType Directory -Path $otherCheckout | Out-Null
    $other = Enter-ToccoRunLease $otherCheckout 'cmake --build build --config Debug' 20
    if (-not $other.Acquired) { throw 'another checkout was incorrectly blocked' }
    Exit-ToccoRunLease $other
    Remove-Item -LiteralPath $otherCheckout -Recurse -Force
    Exit-ToccoRunLease $release
    Exit-ToccoRunLease $first

    # A dead owner's JSON is evidence only. With no live mutex it cannot block.
    $stale = Join-Path $fixture '.run/lease-debug.json'
    '{"owner_pid": 999999, "owner_start_utc": "old", "owner_path": "elsewhere"}' |
        Set-Content -LiteralPath $stale -Encoding utf8
    $afterDeath = Enter-ToccoRunLease $fixture 'build/Debug/unit_tests.exe' 20
    if (-not $afterDeath.Acquired) { throw 'stale owner metadata blocked a live lease' }
    Exit-ToccoRunLease $afterDeath
    Write-Host 'RUN LEASE: 5 of 5 ownership cases passed'
} finally {
    Remove-Item -LiteralPath $fixture -Recurse -Force -ErrorAction SilentlyContinue
}
