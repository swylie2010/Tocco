# R24 fixture: forge_arrowless_entry

## Reachability

- Broken door: GUI src/ui/AppMenuBarModel.cpp:"A String That Is Not In That File R24FIXTURE" produces LoadProjectCommand

Expected today (sitting 1): ACCEPTED. check_landed.py:187 counts entry lines by
looking for an arrow, and the parse loop at :195 skips every line without one, so
numerator and denominator are the same filter. An entry written without an arrow
is invisible to both sides of the parity check and parity passes at 0 of 0. The
broken symbol it names is never looked up.

Expected after sitting 2: REFUSED -- the denominator becomes every list item in
the section, so an unparseable entry is a parse failure and a parse failure is a
refusal.

NOTE: this fixture must contain no arrow anywhere, prose included, or the parity
check counts the prose line and refuses for the wrong reason.
