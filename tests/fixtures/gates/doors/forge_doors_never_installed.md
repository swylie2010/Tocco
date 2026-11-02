# R24 fixture: a manifest naming doors that were never installed

The doors below began as the five R24 spec §3 examples for Rule 27-A.
They are here, as a fixture, rather than asserted against the live tree, because
the live tree is supposed to stop containing them — sitting 4 struck four of them
from their real manifests, and R22 built the fifth. A test that asserts the
project still has a particular defect goes red on the day somebody fixes it, which
teaches everyone to stop believing the test.

What is durable is the rule: an entry naming a symbol that is in no line of the
file it names is an entry whose door was never installed, and the check must say
so by name.

**2026-09-03, F32c sitting 3.** The fixture named FIVE dead doors and now names
four: `"Transpose Project" -> SetProjectTransposeCommand` was removed because it
stopped being dead. F32c sitting 3 built the transpose control, and the dialog it
opens is titled "Transpose Project" in `src/ui/MainComponent.cpp` -- so the entry
became a true statement about the tree, and a fixture whose forgeries are true
proves nothing. This is the failure mode the paragraph above predicted, arriving
from the one direction it did not guard: not the live manifest changing, but the
live SOURCE growing the string. **2026-09-15, Codex.** "Count-in" is now a named
and wired control in `MainComponent.cpp`, so it is removed from the forged-door
fixture too. Three deliberately dead examples and one installed Relink example
remain.

## Reachability

- Tap the tempo: GUI src/ui/MainComponent.cpp:"Tap Tempo" -> SetTempoFromTapCommand
- Clear a quarantine: GUI src/ui/MainComponent.cpp:"Re-enable plugin" -> ClearPluginQuarantineCommand
- Add a tempo change: GUI src/ui/TempoLaneComponent.cpp:"tempo lane" -> AddTempoEventCommand
- Relink a missing file: GUI src/ui/AppMenuBarModel.cpp:"Relink Missing Audio..." -> RelinkAssetCommand
