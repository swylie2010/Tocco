# R24 fixture: forge_gate_in_title

| # | Milestone / gate | Spec document | Status |
|---|---|---|---|
| 1 | **F99 — The Gate That Cannot Be Forged (fixture)** | `tests/fixtures/gates/manifests/fixture_spec_no_reachability.md` | ✅ **COMPLETED & VERIFIED** |

Expected today (sitting 1): ACCEPTED. The row claims completion and cites no
commit at all, but check_landed.py:276 waives the commit requirement for any row
with the word "Gate" in its title. F30's own spec ordered this exemption deleted
and it survived F30.

Expected after sitting 2: REFUSED -- "specifies no commit hash".
