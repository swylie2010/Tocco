# R24 fixture: a feature ID is not an assertion count

| # | Milestone / gate | Spec document | Status |
|---|---|---|---|
| 1 | **R23 (fixture row)** | `tests/fixtures/gates/manifests/fixture_spec_no_reachability.md` | ✅ **COMPLETED** at commit `d3d98cc` -- 1346 assertions green, logs/unit_tests.log; the same two F47 assertions did not reproduce. |

Run with `--logs-dir tests/fixtures/gates/logs/substring`.

Expected: ACCEPTED. `1346 assertions` is the backed count. `F47 assertions`
names a feature's assertions and must not be parsed as a claim of 47 assertions.
