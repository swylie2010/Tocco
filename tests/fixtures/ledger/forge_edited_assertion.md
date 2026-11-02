# Forgery: the assertion was edited to match the code

Run with `--expect-rows 2`. Expected: REFUSED, "edited or deleted". Row 2 names
an expected value of 4; fixture_proof.cpp holds `== 2`. The ledger carries the
assertion's text precisely so that this one-keystroke edit, invisible in a diff
summary, is visible here.

| # | Assertion | Milestone | Asserts | Disposition | Closed by / reason |
|---|---|---|---|---|---|
| 1 | tests/fixtures/ledger/fixture_proof.cpp:8 | F33 s1 | `REQUIRE(masterInserts == 4);` | built | R22 s1 |
| 2 | tests/fixtures/ledger/fixture_proof.cpp:9 | F33 s1 | `REQUIRE_FALSE(masterInserts == 3);` | struck | the code never writes it |
