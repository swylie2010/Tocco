# Green fixture: a well-formed two-row ledger

Run with `--expect-rows 2`. Expected: ACCEPTED, "2 rows". One row built by a
milestone RUNWAY.md marks complete (R22, "BUILT, all three sittings" at a
named commit), one struck with a reason, both assertions present verbatim in
fixture_proof.cpp. A check that refuses everything is as useless as one that
accepts everything, and harder to notice.

| # | Assertion | Milestone | Asserts | Disposition | Closed by / reason |
|---|---|---|---|---|---|
| 1 | tests/fixtures/ledger/fixture_proof.cpp:8 | F33 s1 | `REQUIRE(masterInserts == 2);` | built | R22 s1 |
| 2 | tests/fixtures/ledger/fixture_proof.cpp:9 | F33 s1 | `REQUIRE_FALSE(masterInserts == 3);` | struck | the code never writes it |
