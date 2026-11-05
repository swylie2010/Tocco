# Release checklist

What this project does before it calls something released or tags a milestone. Each step
is here because skipping it once cost something real; the reason is beside it. Forks are
welcome to use it as it is.

**A release is a specific commit.** Every hash written into a document is read back
from `git` after committing, never typed from memory. Four bad hashes once got into the
records exactly that way.

## 1. Before building

- [ ] Work is committed on a branch; `git status` shows nothing uncommitted in the
      public paths (`tools/public-files.txt`).
- [ ] New third-party code: an entry in `THIRD-PARTY-NOTICES.txt` and a row in
      `developer/MANIFEST.md`, with version and licence.
- [ ] New or changed audio: a record in `assets/PROVENANCE.json` (source, licence,
      creator, SHA-256). The asset gate refuses audio whose record misdescribes it.
- [ ] Nobody's private recordings, no secret keys, no absolute paths from your machine.
      `check_proof_files.py` refuses an absolute path in a test; the rest is on you.

## 2. Build and test, through the door

- [ ] Build **Debug, then Release**, both through `run.ps1`. (The proof checker treats any
      unit log older than the newest `unit_tests.exe` as stale, so build first, then run.)
- [ ] Complete unit suites in both configurations through `tools/run_suite.ps1`. Record
      the `SUITE: executed N of M registered` line. N must equal M: a crashed shard once
      hid 309 cases behind an ordinary-looking summary.
- [ ] The end-to-end tests affected by the change (all of them for a release); keep each
      log.
- [ ] Every new check or gate has a fixture that makes it fail, and that failure was
      seen. A gate only ever seen saying yes is indistinguishable from `exit 0`.
- [ ] Every new feature's route was disabled once and its test went red for the right
      reason ("reachability plant"). A compile failure does not count.

## 3. Prove a stranger can build it

- [ ] `pwsh -File tools/clean_checkout.ps1 -Destination <new folder>`, then in that folder
      `pwsh -File tools/prove_clean_checkout.ps1`. Keep its `logs/clean-proof-*.json`.
      Building only in the developer's own folder hides missing files: F76's first clean
      copy failed three times on files the developer's folder had and the public list did not.

## 4. Package

The person downloads ONE file, `Tocco-Setup.exe`, from the GitHub Releases page; there is no
ZIP to extract and no second download (R32, Sowily 2026-11-04: *"if I downloaded it, I should
just be able to install it"*). The installer asks nothing: Welcome, Install, Finish.

- [ ] `python -I tools/check_plain_name.py` (and `--self-test`): nothing shipped still uses
      the old product name or its labels (the script lists exactly what it refuses).
- [ ] Install NSIS and put `makensis` on PATH. Configure with `-DTOCCO_BUILD_INSTALLER=ON`, then
      `pwsh -File run.ps1 -TimeoutMinutes 90 pwsh -File package.ps1`. It builds `Tocco-Setup.exe`
      and the portable ZIP, extracts the ZIP outside the checkout and checks every installed file
      against `package-manifest.json`, including `tocco-mcp.exe` and `tools-catalogue.json`. Keep
      the `identity.json` it writes. The release asset stays under GitHub's 2 GB limit.
- [ ] `pwsh -File run.ps1 -TimeoutMinutes 20 pwsh -File tests/e2e/test_windows_installer.ps1 -Installer <Tocco-Setup.exe>`
      on a disposable profile: silent install, one Settings > Apps entry named Tocco, one Start-menu
      entry, the connector beside the app, uninstall, shortcuts and program files gone, a test song
      and settings still there. Then the upgrade case: install the old 2026-11-03 test installer,
      then the new one -- exactly one Tocco remains and songs open.
- [ ] `python tests/e2e/test_r32_connector.py`: the connector answers at once with Tocco closed,
      relays reads and writes, and serves two AI connections at once.
- [ ] Use `-PortableOnly` only for an explicitly labelled portable ZIP; it has no Windows uninstaller.
- [ ] Publish a real tagged release (`v0.1.0`), never an untagged draft, with `Tocco-Setup.exe` as
      its asset, so `https://github.com/swylie2010/Tocco/releases/latest/download/Tocco-Setup.exe`
      (the README's one link) works signed out. The release text carries the one ordinary caution
      sentence, not a warning banner. The installer is unsigned: SmartScreen's "More info > Run
      anyway" is expected and the README says so once.
- [ ] Sowily's witness, done for him: on a second computer, the agent installs from the release
      page, opens Tocco, uses Options > Connect an AI..., and has an AI add a short part while he
      watches; then says in plain words what it did. Anything needing more than Install/Finish is
      a finding. Do not make the repository public before this passes.
- [ ] Open the installed Tocco once on a profile with no Tocco settings and press F1.
- [ ] Bump `CPACK_PACKAGE_VERSION` in `CMakeLists.txt` (currently `0.1.1`) and `src/common/Version.h`
      together for a release that leaves the machine.

## 5. Independent review, then the tag

- [ ] A reviewer who did not do the work reads the repository, not the author's summary,
      and runs the checkers (`docs/superpowers/specs/REVIEWER-PROMPT.md` in the
      maintainer's tree; `CONVENTIONS.md` §7, Rule 20). The author never signs their own work.
- [ ] Only after a review document carries `COUNTERSIGNATURE GRANTED: <commit>`:
      `pwsh -File tools/tag.ps1 -Name <tag> -Commit <commit>`. The script refuses
      otherwise. A tag on unreviewed work, or on a commit made just to carry a tag,
      points at nothing that was reviewed.

## 6. Say what is not proven

- [ ] List every requirement whose human listening, hardware or musician observation is
      still pending, by name. Technical review cannot stand in for it, and "pending" is
      not a pass. `developer/CAPABILITIES.md` is updated to match.

## 7. Publishing (the owner only)

- [ ] `powershell -File publish.ps1 -Message "..." -DryRun`, then without `-DryRun`.
      It builds a fresh commit containing exactly `tools/public-files.txt` and refuses if
      anything private matched. **Never `git push` a working branch to the public remote**:
      the maintainer's history contains private files in every commit.
- [ ] The local pre-push hook independently blocks private paths. If a newly public path
      lives under a folder it forbids, move the file; do not weaken the hook to let it
      through.
