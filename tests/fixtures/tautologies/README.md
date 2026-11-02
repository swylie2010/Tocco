# R26 sitting 2 fixtures for `tools/check_tautologies.py`

Seven forgeries under `red/`, one per shape the R26 spec names, each a real
file the real sweep reads through its real code path (`--tests red/<file>
--src src`). None is ever compiled. The expected verdict is the first line of
each file. `green/accept_real_assertions.cpp` is the green case: assertions
that can fail, and the sweep must report nothing about it.

`src/Widget.h` is the fixture's "production" code, so the struct-default shape
has something to look for writers in.
