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

- [ ] The main download is `Tocco-Windows-Install.zip`, with `Tocco/INSTALL/START HERE`
      and the actual setup executable. Run `tests/e2e/test_install_bundle.py <zip>`.
      The source ZIP must also contain `INSTALL`; its download button must reach
      the matching installer. Update `INSTALL/release.json` to the tested installer hash.
- [ ] Sowily can start at the GitHub repository, download, install, open and uninstall
      without agent assistance. Record his actual verdict; automated tests do not
      stand in for this acceptance. Do not make the repository public before it passes.
- [ ] All GitHub checks pass on the exact source being offered. Before public launch,
      replace private draft URLs with published release URLs in the README, preview
      guide and `INSTALL/release.json`, rebuild the front-folder bundle, and verify
      both download buttons while signed out. A draft release is not publicly accessible.
- [ ] Install NSIS and put `makensis` on PATH. Run `pwsh -File run.ps1 -TimeoutMinutes 90 pwsh -File package.ps1`. It requires a Windows setup executable and builds the ZIP,
      extracts it outside the checkout and checks every installed file against
      `package-manifest.json`. Keep the `identity.json` it writes.
- [ ] Install the setup on a disposable Windows profile, verify its Installed apps entry,
      launch it, then uninstall. Verify shortcuts and application files are removed and
      a test song and settings remain. Repeat with an upgrade. Do not publish an untested installer.
      From an elevated PowerShell, `pwsh -File run.ps1 -TimeoutMinutes 20 pwsh -File tests/e2e/test_windows_installer.ps1 -Installer <setup-exe>` checks registration, replacement, removal and preservation of disposable user files. It refuses to replace an already registered Tocco Preview installation. A separate visual launch/settings check is still required.
- [ ] Use `-PortableOnly` only for an explicitly labelled portable ZIP; it has no Windows uninstaller.
- [ ] Mark the GitHub release **pre-release**, use an **experimental preview** title,
      and put the crash/data-loss/backup warning from `developer/PREVIEW.md` above the downloads.
- [ ] Open the extracted `Tocco.exe` once on a profile with no Tocco settings and press F1.
- [ ] Bump `CPACK_PACKAGE_VERSION` in `CMakeLists.txt` (currently `0.1.0-preview.1`) for a
      release that leaves the machine.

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
