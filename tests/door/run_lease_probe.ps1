param([string]$RepositoryRoot, [string]$CommandLine, [string]$OutputPath)
$repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
. (Join-Path $repoRoot 'tools/RunLease.ps1')
$lease = Enter-ToccoRunLease $RepositoryRoot $CommandLine 100
($lease.Acquired ? 'acquired' : 'refused') | Set-Content -LiteralPath $OutputPath -Encoding ascii
if ($lease.Acquired) { Exit-ToccoRunLease $lease }
