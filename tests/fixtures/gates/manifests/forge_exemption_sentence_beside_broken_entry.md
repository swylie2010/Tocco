# R24 fixture: forge_exemption_sentence_beside_broken_entry

## Reachability

This milestone adds no user-facing capability.

- Broken door: GUI src/ui/AppMenuBarModel.cpp:"A String That Is Not In That File R24FIXTURE" -> LoadProjectCommand

Expected today (sitting 1): ACCEPTED -- "Explicit exemption stated." returned at
check_landed.py:184 before a single entry is parsed, so the broken entry beside
it is never looked at.

Expected after sitting 2: REFUSED, and the message must name the broken entry --
proving the exemption was deleted rather than narrowed.
