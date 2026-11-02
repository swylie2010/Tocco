# F43 sitting 5 notes (R24 fixture: forge_manifest_in_notes_file)

## Reachability

- Broken door: GUI src/ui/AppMenuBarModel.cpp:"A String That Is Not In That File R24FIXTURE" -> LoadProjectCommand

Expected today (sitting 1): ACCEPTED, because no notes file is resolved at all.
check_landed.py:297 selects a notes file when `spec_file.stem in p.stem` or
`milestone_name.lower().split()[0] in p.stem`. For the row `**F43 - Tocco Hears A
Song**` the first whitespace token is `**f43`, which is in no stem, and the spec
stem `2026-08-25-tocco-f43-tocco-hears-a-song-spec` is in no stem either. So
notes_file resolves to None and this broken manifest is never examined.

Expected after sitting 2: the milestone ID F43 is derived with its markdown
decoration stripped, this file resolves, and the broken entry is REFUSED.
