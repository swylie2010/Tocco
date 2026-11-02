# R24 fixture runway — a milestone that has landed in part

`tools/check_doors.py --runway` reads this instead of the real `RUNWAY.md`, so
that the fixture beside it can be a milestone which HAS landed. The bucket under
test only applies to a landed milestone, and a bucket no fixture can reach is a
bucket nobody has ever watched say no.

The status cell below deliberately does not begin with "not started", because that
is the one phrase `claims_completion` reads. It says what F39c row 89 says.

| # | Milestone | Spec | Status |
|---|---|---|---|
| 1 | **Fixture milestone** | `tests/fixtures/gates/sittings/forge_door_owed_by_a_later_sitting.md` | ⚠️ **SITTING 1 OF 3 BUILT.** PARTIAL — sittings 2 and 3 are not started. |
