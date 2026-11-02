# tools/tag.ps1 -- the only door a tag comes through.
#
# WHY THIS EXISTS
# ---------------
# F30's sitting-3 notes claim a hook was installed at .git/hooks/pre-tag that runs
# check_countersign.py before a tag is created.
#
# Git has no pre-tag hook point. There is no such thing. `git tag` consults no hook
# of that name, so whatever was written into that file has never run and never
# could have. tools/pre-tag does not exist either. Round 28 verified both.
#
# R24 sitting 4 rule 2 replaces the claim with a mechanism that actually is one: a
# wrapper. `git tag` is a convention violation (CONVENTIONS.md §7); tags are created
# through this script, which refuses unless check_countersign.py says the commit is
# authorised -- meaning a dated review document, written by somebody other than the
# session that did the work, carries the line
#
#     COUNTERSIGNATURE GRANTED: <commit-hash>
#
# naming that exact commit.
#
# A wrapper is weaker than a hook, and it is worth being honest about how: nothing
# stops a session typing `git tag` directly. What it is not is a fiction. The
# convention names the door, this script is the door, and a tag created any other
# way is visible as one -- it exists with no line in any notes file saying this
# script authorised it.
#
# USAGE
#     pwsh -File tools/tag.ps1 -Name v0.66-r24
#     pwsh -File tools/tag.ps1 -Name v0.66-r24 -Commit 1a2b3c4 -Message "R24"
#     pwsh -File tools/tag.ps1 -Name v0.66-r24 -WhatIf     # ask, do not tag

param(
    [Parameter(Mandatory = $true)][string]$Name,
    [string]$Commit = "HEAD",
    [string]$Message = "",
    [switch]$WhatIf
)

$ErrorActionPreference = "Continue"
$repoRoot = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)

$py = $null
foreach ($cand in @(".venv/Scripts/python.exe", "python", "python3")) {
    if (Test-Path (Join-Path $repoRoot $cand)) { $py = Join-Path $repoRoot $cand; break }
    if (Get-Command $cand -ErrorAction SilentlyContinue) { $py = $cand; break }
}
if (-not $py -and (Get-Command "py" -ErrorAction SilentlyContinue)) { $py = "py -3" }
if (-not $py) {
    Write-Error "[tag] No Python interpreter found; cannot run the Rule 20 gate. Refusing to tag."
    exit 1
}

$checker = Join-Path $repoRoot "tools/check_countersign.py"
if (-not (Test-Path $checker)) {
    Write-Error "[tag] tools/check_countersign.py is missing. A tag with no gate behind it is what this script exists to prevent. Refusing to tag."
    exit 1
}

Write-Host "[tag] Rule 20 gate: $py tools/check_countersign.py $Commit"
$gateOut = & cmd /c "$py `"$checker`" $Commit 2>&1"
$gateExit = $LASTEXITCODE
$gateOut | ForEach-Object { Write-Host "    $_" }

if ($gateExit -ne 0) {
    Write-Error "[tag] NOT AUTHORISED. No tag was created. The gate's reason is printed above."
    exit 1
}

# Rule 19, hard, here rather than in preflight. A milestone's notes file exists
# before its proof run does -- the run is what produces the log the notes cite --
# so blocking every build on it would refuse the very run that satisfies it.
# Closing the milestone is the moment the rule means something, and this is it.
$proofChecker = Join-Path $repoRoot "tools/check_proof.py"
if (Test-Path $proofChecker) {
    Write-Host "[tag] Rule 19 gate: $py tools/check_proof.py"
    $proofOut = & cmd /c "$py `"$proofChecker`" 2>&1"
    $proofExit = $LASTEXITCODE
    $proofOut | ForEach-Object { Write-Host "    $_" }
    if ($proofExit -ne 0) {
        Write-Error "[tag] NOT AUTHORISED. The newest milestone notes file states something it cannot back. No tag was created."
        exit 1
    }
}

if ($WhatIf) {
    Write-Host "[tag] AUTHORISED. -WhatIf given, so no tag was created."
    exit 0
}

if ([string]::IsNullOrWhiteSpace($Message)) { $Message = $Name }

Write-Host "[tag] AUTHORISED. Creating annotated tag '$Name' on $Commit."
& git -C $repoRoot tag -a $Name $Commit -m $Message
if ($LASTEXITCODE -ne 0) {
    Write-Error "[tag] git tag failed with exit $LASTEXITCODE."
    exit $LASTEXITCODE
}

Write-Host "[tag] Created '$Name'. Paste the AUTHORISED lines above into the milestone notes beside this tag."
exit 0
