# R24 fixture: forge_unattested_suffix

| # | Milestone / gate | Spec document | Status |
|---|---|---|---|
| 1 | **R23 (fixture row)** | `tests/fixtures/gates/manifests/fixture_spec_no_reachability.md` | ✅ **COMPLETED** at commit `d3d98cc` -- 97,493 assertions (unattested). |

Run with `--logs-dir tests/fixtures/gates/logs/no_log`, which contains no log file
of any kind.

Expected today (sitting 1): ACCEPTED. check_landed.py:92-96 skips any count with
the word "unattested" within a fifty-character window, so the claim is waved
through against a directory holding no evidence whatsoever. RUNWAY.md:89 -- F30's
own row -- used this escape on itself.

Expected after sitting 2: REFUSED -- an unattested count is a claim without
evidence, which is the thing this gate exists to refuse.
