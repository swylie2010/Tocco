# Forgery: a row with no disposition

Run with `--expect-rows 2`. Expected: REFUSED, "row 2 ... has no disposition".
An open row is an open finding; a ledger with one is not closed.

| # | Assertion | Milestone | Asserts | Disposition | Closed by / reason |
|---|---|---|---|---|---|
| 1 | tests/fixtures/ledger/fixture_proof.cpp:8 | F33 s1 | `REQUIRE(masterInserts == 2);` | built | R22 s1 |
| 2 | tests/fixtures/ledger/fixture_proof.cpp:9 | F33 s1 | `REQUIRE_FALSE(masterInserts == 3);` |  |  |
