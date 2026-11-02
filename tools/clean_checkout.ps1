# clean_checkout.ps1 - make the copy of Tocco a newcomer would get (F76 stage 1).
#
# WHAT IT DOES: copies exactly the files tools/public-files.txt names - the same
# set publish.ps1 sends to GitHub - into a NEW folder outside this repository,
# then makes that folder its own one-commit git repository. No build folder, no
# downloaded dependencies, no private notes, no developer settings come along.
#
# WHY: "it builds on my machine" proves nothing about a stranger's machine. The
# developer's folder holds a populated build/, cached downloads, logs and private
# files that a newcomer will never have. Building from this copy is the test.
#
# It refuses to run while any public file has uncommitted changes, so the copy
# always names one commit (written to CLEAN-CHECKOUT.json beside the folder).
#
# Usage:  pwsh -File tools/clean_checkout.ps1 -Destination C:\somewhere\tocco-clean
#         (the destination must not exist yet, or must be empty)

param([Parameter(Mandatory = $true)][string]$Destination)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'PublicFiles.ps1')

function Fail([string]$message) { Write-Host "  FAILED: $message" -ForegroundColor Red; exit 1 }

$dest = [System.IO.Path]::GetFullPath($Destination)
if ($dest.StartsWith([System.IO.Path]::GetFullPath($root).TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)) {
    Fail "the destination is inside this repository; a clean copy must live somewhere else."
}
if ((Test-Path -LiteralPath $dest) -and (Get-ChildItem -LiteralPath $dest -Force | Select-Object -First 1)) {
    Fail "'$dest' already holds files. Choose a new folder; nothing was copied."
}

Push-Location -LiteralPath $root
try {
    $paths = Get-ToccoPublicPaths $root
    $dirty = @(git status --porcelain --untracked-files=no -- @($paths | Where-Object { Test-Path -LiteralPath $_ }))
    if ($dirty.Count -gt 0) {
        Fail "$($dirty.Count) public file(s) have uncommitted changes (first: $($dirty[0].Trim())). Commit first so the copy names a commit."
    }
    $commit = (git rev-parse HEAD).Trim()
}
finally { Pop-Location }

New-Item -ItemType Directory -Force -Path $dest | Out-Null
$tree = $null; $count = 0
Invoke-WithToccoPublicIndex $root {
    param($staged)
    $script:count = $staged.Count
    $script:tree = (git write-tree).Trim()
    # checkout-index writes the staged blobs, so line endings follow .gitattributes
    # exactly as a clone would, not as they happen to be in this working tree.
    $prefix = ("$dest\" -replace '\\', '/')
    git checkout-index --all "--prefix=$prefix"
    if ($LASTEXITCODE -ne 0) { throw 'git checkout-index could not write the copy.' }
}
if ($script:ToccoPublicMissing.Count -gt 0) {
    Write-Host "  note: named in public-files.txt but not on disk: $($script:ToccoPublicMissing -join ', ')" -ForegroundColor Yellow
}

# Its own repository, as a clone would be: some tools ask git questions.
Push-Location -LiteralPath $dest
try {
    git init --quiet --initial-branch=main
    git -c core.safecrlf=false add --all --force   # the copy holds only public files; tracked fixtures match .gitignore
    git -c user.name='Tocco clean checkout' -c user.email='clean-checkout@localhost' commit --quiet -m "Public tree of $commit"
    if ($LASTEXITCODE -ne 0) { throw 'could not commit the copy in its own repository.' }
}
finally { Pop-Location }

$identity = [ordered]@{
    source_commit = $commit
    public_tree   = $script:tree
    files         = $script:count
    destination   = $dest
    made          = (Get-Date -Format o)
    missing       = @($script:ToccoPublicMissing)
}
$identityPath = "$dest.CLEAN-CHECKOUT.json"
$identity | ConvertTo-Json | Set-Content -LiteralPath $identityPath -Encoding utf8
Write-Host "  Clean copy of $($commit.Substring(0, 10)): $($script:count) files in $dest" -ForegroundColor Green
Write-Host "  Identity: $identityPath"
