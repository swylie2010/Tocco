# R27 sitting 1 fixtures for `tools/check_stack_objects.py`

`before/` holds two proof files **verbatim as they stood in `tests/unit` at the
start of R27 sitting 1** (commit `b9fea86`), before the migration to
`tests/unit/TestFixtures.h`. They are never compiled; they are read by the real
check through its real code path (`--tests before/<file>`):

| File | What it does | Expected |
|---|---|---|
| `test_stretch_f3b.cpp` | Three stack `AudioEngine`s — two of them in two `SECTION`s of the TEST_CASE at `:41`, which MSVC gave one frame of 1,136,096 bytes on a 1,048,576-byte stack. This is the function that stopped the suite at 286 of 595 on 2026-09-02. | REFUSED, `AudioEngine on the stack at …:56` |
| `test_layout_geometry.cpp` | Twenty-five stack `MainComponent`s, each on top of a stack `AudioEngine` in the same frame. | REFUSED, `MainComponent on the stack at …:61` |
| `test_level_meters.cpp` | The **namespace-qualified** spelling, `MusiqueBox::AudioEngine engine;`. The first version of the check matched only the bare name and missed 28 sites written this way — this file's 1,147,008-byte frame, the largest in the binary, survived the whole migration until the sweep found it still there. | REFUSED, `AudioEngine on the stack at …:10` |

`green/accept_heaped_engine.cpp` is the same two objects in the form the rule
asks for — owned by a `unique_ptr` from the fixture, with a reference of the
same name bound to it — beside a pointer and an empty `unique_ptr` that must
**not** be mistaken for declarations: ACCEPTED.

The assertions are in `tests/unit/test_r27_sitting1_the_frame.cpp`, one per
fixture, each naming the refusal (Rule 27).
