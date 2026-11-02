# R26 sitting 3 fixtures for `tools/check_proof_files.py`

`before/` holds four proof files **verbatim as they stood in `tests/unit` at
the start of R26 sitting 3** (commit `5d8d3a5`), each breaking one of the three
rules. They are never compiled; they are read by the real check through its
real code path (`--tests before/<file>`):

| File | Rule it breaks | Expected |
|---|---|---|
| `test_f30_gates.cpp` | 1 — invokes no production symbol | REFUSED, naming the file |
| `test_r19_sitting3_residue.cpp` | 2 — `#include <agent/McpServer.cpp>` | REFUSED, `:13` |
| `test_f29_sitting1_ears_that_hear_in_tune.cpp` | 3 — `C:/Users/user/...` | REFUSED, `:73` |
| `test_f29_sitting3_ears_that_hear_in_tune.cpp` | 3 — `C:/Users/user/...` inside `if (dir.isDirectory())` | REFUSED, `:77` (the spec cites `:68`; the file had grown above it) |

`green/accept_touches_the_program.cpp` constructs a production type and
resolves its path from the repository root: ACCEPTED.
