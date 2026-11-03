# Building Tocco from a clean checkout

This guide takes a fresh copy of Tocco (a `git clone`, or a downloaded ZIP of the
repository) to a built, tested and packaged app. It is **executed, not just written**:
every command below sits under a `proof-step` marker, and
`tools/prove_clean_checkout.ps1` runs exactly those blocks, in order, in a fresh copy.
If a step here stops working, that proof fails at that step. The last recorded run
is listed at the end.

What you do **not** need: any account, API key, AI provider, paid software, private
sample library or anything from the original developer's machine. Everything the
core app and its tests use is in the repository or downloaded by CMake from a pinned
commit.

## 1. What to install

Tocco is built and tested on **Windows 10/11, 64-bit, only**. JUCE itself is
cross-platform, but Tocco's build and test scripts are PowerShell and nothing has been
tried on macOS or Linux. Treat any other platform as unexplored, not unsupported-by-design.

| Component | Tested version | Older versions | Needed for |
|---|---|---|---|
| Visual Studio 2019 **Build Tools**, workload *Desktop development with C++* | 16.11 (MSVC 14.29.30133) | not tried | compiling. VS 2022 is untested: use generator `"Visual Studio 17 2022"` and report what happens |
| CMake | 4.0.3 | 3.20 is what `CMakeLists.txt` declares; not tried | configure, build, package (CPack) |
| NSIS (`makensis` on PATH) | 3.11 | not tried | Windows setup executable with uninstall support; `package.ps1 -PortableOnly` deliberately produces only a ZIP |
| Git | 2.47.1 | not tried | CMake downloads JUCE and Catch2 with it |
| PowerShell 7 (`pwsh`) | 7.6.9 | 7.x expected; not tried | every script. `run.ps1` refuses Windows PowerShell 5.1 by name |
| Python | 3.14.2 | not tried; the pinned numpy may need a recent Python | preflight checkers, the CMake catalogue check, end-to-end tests |
| Python packages | numpy 2.5.1, psutil 7.2.2, pypdf 6.13.2, pytest 9.0.3 | | `python -m pip install -r requirements.txt`. **numpy is needed to build** (preflight measures shipped audio with it); the others only for end-to-end tests |

CMake must be on `PATH` (the Visual Studio *C++ CMake tools* component, or cmake.org).
`run.ps1` also looks in `%USERPROFILE%\.platformio\packages\tool-cmake\bin` and in the
Visual Studio 2019 Build Tools folder, because that is where the original machine keeps it.
If CMake or Python cannot be found, `run.ps1` stops and names the missing program, with
where to get it. Nothing runs and no log claims a result.

**Network:** the first configure downloads two pinned dependencies from GitHub:
JUCE at commit `f8f8864172464b9adf9eba6101e1f784838d1597` and Catch2 at
`f90e8f50a6e76e3492ee9aadfe1014677c4807d2` (see `CMakeLists.txt`). Verovio and
signalsmith-stretch are already vendored in `thirdparty/`. After that first configure,
building and testing need no network.

**Memory and disk (measured on the developer machine, 15.7 GB RAM):** a full Release
build wants roughly 5 GB of free RAM at two parallel compiles. With 2 GB free the same
build crawled for an hour; with 7.5 GB free it took under a minute incrementally.
`preflight.ps1` prints the free RAM before every run and warns under 4 GB. Disk for a
clean Release build: see *Last recorded run* below.

## 2. The steps

Run these from the folder that holds `CMakeLists.txt`. Every command goes through
`run.ps1`, the project's one door: it runs preflight, takes a lock so two runs cannot
fight over the same build folder, logs to `logs\<time>-run.log`, and stops a run that
exceeds its timeout instead of hanging.

**Preflight** clears stuck Tocco processes and runs the code checks: no wait without a
deadline, tests that really call the program, no tempo arithmetic outside the tempo map,
shipped audio that matches its provenance, every listed asset actually present, and more. In a public copy it also says, by
name, that it skips the four checks that read the maintainer's private milestone records
(`RUNWAY.md`, `docs/superpowers/`), because those records are not published.

<!-- proof-step: preflight -->
```powershell
pwsh -NoProfile -File preflight.ps1 -TargetCommand clean-checkout-proof
```

**Configure.** Downloads JUCE and Catch2 on the first run (about a minute), then writes
the Visual Studio solution into `build\`.

<!-- proof-step: configure -->
```powershell
pwsh -NoProfile -File run.ps1 -TimeoutMinutes 30 cmake -S . -B build -G "Visual Studio 16 2019" -A x64
```

**Build** the app (`Tocco.exe`), the test build of the app (`Tocco_testing.exe`, which the
end-to-end tests drive) and the unit tests (`unit_tests.exe`). This is the long step.
Set `CMAKE_BUILD_PARALLEL_LEVEL` lower (`2`) on a machine with less than 8 GB free.

<!-- proof-step: build -->
```powershell
$env:CMAKE_BUILD_PARALLEL_LEVEL = "2"; pwsh -NoProfile -File run.ps1 -TimeoutMinutes 300 cmake --build build --config Release
```

**Unit tests.** Always through `tools/run_suite.ps1`, never `unit_tests.exe` directly: the
runner splits the suite into shards so one crashing case costs only its shard, and it
ends with a line comparing the number of cases *registered* with the number *executed*.
A run that executed fewer than it registered is red whatever else it says.

The guest-service tests also need a local Python runtime beside the test binary.
This step creates it using the Python and packages installed above; it is test
setup, not a requirement for someone installing Tocco to make music.

<!-- proof-step: test-runtime -->
```powershell
pwsh -NoProfile -File run.ps1 python tools/prepare_test_runtime.py build/Release
```

<!-- proof-step: unit-tests -->
```powershell
pwsh -NoProfile -File run.ps1 -TimeoutMinutes 240 pwsh -NoProfile -File tools/run_suite.ps1 -Config Release
```

**End-to-end tests** start `Tocco_testing.exe` and drive it the way an agent does, over
MCP. There are about forty (`tests/e2e/test_*.py`); this one is the broad smoke test. Several default to the Debug build; `TOCCO_TEST_EXE` (an absolute path) points them at the Release build this guide made.
Each runs alone the same way, `python tests/e2e/<file>.py`, except two pytest tests (`test_guest_footprint.py`, `test_open_when_ready.py`): `python -m pytest tests/e2e/<file>.py`.

<!-- proof-step: e2e -->
```powershell
$env:TOCCO_TEST_EXE = (Resolve-Path build/Release/Tocco_testing.exe).Path; pwsh -NoProfile -File run.ps1 -TimeoutMinutes 30 python tests/e2e/test_mcp_e2e.py
```

**Package.** Builds the production ZIP with CPack, extracts it outside the checkout, checks
every installed file against the ZIP's `package-manifest.json`, and leaves the result in
`dist\package-<time>\` with an `identity.json` of hashes.

<!-- proof-step: package -->
```powershell
pwsh -NoProfile -File run.ps1 -TimeoutMinutes 90 pwsh -NoProfile -File package.ps1 -SkipBuild
```

## 3. When something fails

Every refusal in this project tries to say what is missing and where to get it. Some you
may meet on a new machine:

| You see | It means |
|---|---|
| `[run] REJECTED: 'cmake' was not found on PATH` | Install CMake (section 1) or put it on `PATH`. |
| `run.ps1 must be executed under PowerShell 7+ (pwsh)` | You started it from Windows PowerShell 5.1. Use `pwsh`. |
| `Aborting: No Python interpreter found` | Install Python (3.14 tested) and tick *Add to PATH*. |
| `the Python package 'numpy' is missing` | `python -m pip install -r requirements.txt` |
| `Cannot find source file: <path>` (CMake) | A file the build needs is not in your copy. If you cloned the public repository, report it: it means `tools/public-files.txt` is missing a path. |
| `check_control_harness_catalogue: REFUSED: ... geometry key '<key>' is not published` | A GUI control that a feature promises is reachable no longer exists under that name. |
| `[preflight] Aborting: Required checker 'tools/<name>.py' missing!` | Your copy is incomplete; the checkers are part of the source. |
| `SUITE ... EXECUTED < REGISTERED` | Some test cases never ran (a crash took their shard). Red, whatever the pass count says. |
| `[preflight] Only N GB RAM free` | Close other programs before a long build. |
| `[check_required_assets] MISSING: assets/... : missing; named by ...` | A shipped sound or loop is not in your copy (an interrupted download or clone). Restore that file; the line says which list named it. |

A failure you cannot place: the newest `logs\*-run.log` holds the full output, and
`developer/ISSUES.md` says what a useful report contains.

## 4. Proving a copy yourself

The maintainer makes the copy a newcomer would get with

```text
pwsh -File tools/clean_checkout.ps1 -Destination C:\somewhere\tocco-clean
```

which copies exactly the files `tools/public-files.txt` names (the same list the public
repository is published from), from one commit, into a new folder outside the
repository, and records that commit beside it. Then, inside that copy:

```text
pwsh -File tools/prove_clean_checkout.ps1
```

You can do the same in your own fork: clone it, then run `prove_clean_checkout.ps1`.

## Last recorded run

2026-10-29 (F76), Windows 11, Visual Studio 2019 Build Tools 16.11, CMake 4.0.3, Python 3.14.2,
15.7 GB RAM: a clean copy of the public tree of commit `2dd8e615` (7,348 files), steps run by
`tools/prove_clean_checkout.ps1`:

| Step | Result | Time |
|---|---|---|
| preflight | passed (four record gates skipped by name) | 29 s |
| configure | passed (JUCE and Catch2 downloaded) | 67 s |
| build | passed (Tocco, Tocco_testing, unit_tests) | 57 min, parallel level 2 |
| unit-tests | `SUITE: executed 1598 of 1598 registered; 0 did not run`, 0 failures | 9 min |
| e2e | **failed first**: `test_mcp_e2e.py` looked for a Debug build this guide never makes. The step now sets `TOCCO_TEST_EXE`; rerun from that step after syncing the four changed files: passed | 1 min |
| package | passed, every installed file checked against `package-manifest.json` | 3 min |

The clean Release build folder came to 2.4 GB.
