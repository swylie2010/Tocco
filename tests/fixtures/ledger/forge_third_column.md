# Forgery: the third column

Run with `--expect-rows 2`. Expected: REFUSED, "'adjusted' is not a disposition".
"Rewritten", "adjusted", "clarified" and "superseded" are the move this
milestone forbids, wearing a word.

| # | Assertion | Milestone | Asserts | Disposition | Closed by / reason |
|---|---|---|---|---|---|
| 1 | tests/fixtures/ledger/fixture_proof.cpp:8 | F33 s1 | `REQUIRE(masterInserts == 2);` | built | R22 s1 |
| 2 | tests/fixtures/ledger/fixture_proof.cpp:9 | F33 s1 | `REQUIRE_FALSE(masterInserts == 3);` | adjusted | expected value changed to what the code returns |
