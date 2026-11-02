# R24 fixtures for check_proof.py — and why there is no green one

`check_proof.py` decides against live state: whether a cited log exists, whether
it ended with a real exit code, whether it carries an *unfiltered* Catch2 summary,
and whether it predates the build of `build/Debug/unit_tests.exe`. Its verdict on
any fixed pair of (notes file, log file) therefore changes every time the binary
is rebuilt.

A green fixture pinned to a specific log would go red on the next build for a
reason having nothing to do with the rule under test — and the honest way to
respond to that would be to freeze a timestamp, which is a forgery of exactly the
kind this milestone exists to stop.

So this check's red fixtures are here and its green case is the project's own
newest notes file after a real unfiltered green run. R24 sitting 4 produces one.
