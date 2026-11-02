# R24 fixture: forge_substring_assertion_count

| # | Milestone / gate | Spec document | Status |
|---|---|---|---|
| 1 | **R23 (fixture row)** | `tests/fixtures/gates/manifests/fixture_spec_no_reachability.md` | ✅ **COMPLETED** at commit `d3d98cc` -- 346 assertions green, logs/unit_tests.log. |

Run with `--logs-dir tests/fixtures/gates/logs/substring`, which contains one log
whose only number is 1346.

Expected today (sitting 1): ACCEPTED. check_landed.py:105 is `if count in txt`,
a plain substring match against any file under the logs directory, with no tie to
a Catch2 summary line, to the cited commit, or to this milestone. "346" is inside
"1346".

Expected after sitting 2: REFUSED -- the row must name the log it claims from and
the number must match a Catch2 summary line in that log.
