# Forgery: built by a milestone RUNWAY.md has struck

Run with `--expect-rows 2`. Expected: REFUSED, "built by F38, which RUNWAY.md
does not mark complete". F38's runway row begins "STRUCK (round 28)". A row
that says F38 built it is the round-28 finding restated as its own closure.

| # | Assertion | Milestone | Asserts | Disposition | Closed by / reason |
|---|---|---|---|---|---|
| 1 | tests/fixtures/ledger/fixture_proof.cpp:8 | F38 s2 | `REQUIRE(masterInserts == 2);` | built | F38 s2 |
| 2 | tests/fixtures/ledger/fixture_proof.cpp:9 | F33 s1 | `REQUIRE_FALSE(masterInserts == 3);` | struck | the code never writes it |
