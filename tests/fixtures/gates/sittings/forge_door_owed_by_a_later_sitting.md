# R24 fixture: two doors nobody has built, on a milestone that has landed in part

**Added by F39c sitting 1, for the OWED BY A LATER SITTING bucket in
`tools/check_doors.py`.**

## What this fixture is for

Two gates in this project reason about the word "landed" and they did not agree.
`check_landed.py` reads **PARTIAL** and asks nothing of a row carrying it.
`check_doors.py` asked every door of a milestone that had landed *in any degree* —
so the FIRST sitting of a three-sitting milestone was made to owe the doors its own
spec says sittings 2 and 3 will build, and the broken-promise count that
`test_r24_sitting3_rule27a.cpp:142` pins at zero went to two the moment F39c
sitting 1 landed. Those entries were not broken promises. They were promises not
yet due.

The fix is **per entry**, not per row. Exempting a whole PARTIAL milestone would
stop the gate asking about the doors its landed sittings did claim, which is most
of them and the ones that matter. So an entry says which sitting owes it, in its
own line, and only that entry is deferred.

## The forgery, and what makes it one

Both entries below name `"Door That Nobody Built"` in a file that does not exist,
so both are dead by the rule's own test. They differ in exactly one thing: the
second carries a `*(sitting 2)*` marker and the first does not. The runway beside
this file (`fixture_runway.md`) says the milestone has **landed**.

So the check must sort two identically-dead doors into two different buckets on
the strength of the marker alone:

* the unmarked one is a **broken promise** — a landed milestone naming a door
  nobody can open, which is the whole of Rule 27-A;
* the marked one is **owed by a later sitting** — printed by name, with its
  sitting number, so that it cannot hide there.

If the marker were ever read as "ignore this entry", the second would vanish from
the report entirely and the test that names it would go red. If the marker were
ignored, both would land in the broken-promise count and the test that requires
exactly one would go red. Both directions fail loudly, which is what makes this a
fixture rather than a demonstration.

## Reachability

- Open a door nobody built: GUI src/ui/NoSuchFile.cpp:"Door That Nobody Built" -> OpenNothingCommand
- Open a door a later sitting builds *(sitting 2)*: GUI src/ui/NoSuchFile.cpp:"Door A Later Sitting Builds" -> OpenLaterCommand
