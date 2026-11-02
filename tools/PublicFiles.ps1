# PublicFiles.ps1 - reads tools/public-files.txt and stages exactly those paths
# in a throwaway git index. Dot-sourced by publish.ps1 (send to GitHub) and by
# tools/clean_checkout.ps1 (copy into a fresh folder), so both always agree on
# what "the public copy of Tocco" is.
#
# WHY A THROWAWAY INDEX: the real index holds the developer's staged work. A
# separate GIT_INDEX_FILE lets us stage the public paths, read them back and
# throw the index away without touching anything the developer is doing.

function Get-ToccoPublicPaths([string]$Root) {
    $list = Join-Path $Root 'tools/public-files.txt'
    if (-not (Test-Path -LiteralPath $list)) { throw "tools/public-files.txt is missing; it names what is public." }
    $paths = foreach ($line in Get-Content -LiteralPath $list) {
        $text = ($line -replace '#.*$', '').Trim()
        if ($text) { $text }
    }
    if (-not $paths) { throw "tools/public-files.txt names no paths." }
    return @($paths)
}

# Runs $Body with GIT_INDEX_FILE pointing at an index that holds only the public
# paths, as they are on disk now. $Body receives the list of staged files.
# Missing paths are reported to $Body's caller through $script:ToccoPublicMissing.
function Invoke-WithToccoPublicIndex([string]$Root, [scriptblock]$Body) {
    $paths = Get-ToccoPublicPaths $Root
    $idx = Join-Path ([System.IO.Path]::GetTempPath()) "tocco-public-$PID-$([guid]::NewGuid().ToString('N')).index"
    $previous = $env:GIT_INDEX_FILE
    Push-Location -LiteralPath $Root
    try {
        $script:ToccoPublicMissing = @($paths | Where-Object { -not (Test-Path -LiteralPath $_) })
        $present = @($paths | Where-Object { Test-Path -LiteralPath $_ })
        # TRACKED files only, read from the real index: an untracked scratch file
        # sitting inside src/ or assets/ must never ride along. New public files
        # are committed first, which also gives every copy a commit to name.
        $tracked = @(git -c core.quotepath=false ls-files -- @present)
        if ($LASTEXITCODE -ne 0) { throw 'git ls-files of the public paths failed.' }
        $env:GIT_INDEX_FILE = $idx
        git read-tree --empty
        if ($LASTEXITCODE -ne 0) { throw 'could not initialise a temporary git index.' }
        # core.safecrlf=false: thousands of harmless CRLF warnings on stderr can
        # deadlock PowerShell's redirection, so they are not emitted at all.
        # The list goes through a file with LF endings: a PowerShell pipe into git
        # appends CR to each path, and git then ignores every one of them.
        $listFile = "$idx.paths"
        [System.IO.File]::WriteAllText($listFile, (($tracked -join "`n") + "`n"), [System.Text.UTF8Encoding]::new($false))
        # --force: a few tracked fixtures (sample logs) match .gitignore; tracked files are public by this list.
        git --literal-pathspecs -c core.safecrlf=false -c advice.addIgnoredFile=false add --force --pathspec-from-file="$listFile"
        $addExit = $LASTEXITCODE
        Remove-Item -LiteralPath $listFile -ErrorAction SilentlyContinue
        if ($addExit -ne 0) { throw 'git add of the public paths failed.' }
        $staged = @(git ls-files --cached)
        if ($staged.Count -eq 0) { throw 'the public list matched no files.' }
        & $Body $staged
    }
    finally {
        Pop-Location
        Remove-Item -LiteralPath $idx -ErrorAction SilentlyContinue
        if ($previous) { $env:GIT_INDEX_FILE = $previous } else { Remove-Item Env:\GIT_INDEX_FILE -ErrorAction SilentlyContinue }
    }
}
