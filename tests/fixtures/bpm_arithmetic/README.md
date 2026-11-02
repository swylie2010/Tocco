# tests/fixtures/bpm_arithmetic

Fixtures for `tools/check_bpm_arithmetic.py` (F32c sitting 1, CONVENTIONS.md §14 /
Rule 27: every gate ships with its forgery).

Nothing here is compiled. These are files on disk that the real checker reads
through its real code path, so the test can assert **which** rule refused and
**where** rather than only that an exit code was non-zero.

| file | what it proves |
|---|---|
| `forge_scalar_conversion.cpp` | the plain shape — `beats * 60.0 / project.bpm` — is refused |
| `forge_split_over_lines.cpp` | the same expression spread over three lines is still refused; the check reads statements, not lines |
| `forge_brace_initialiser.cpp` | a conversion inside a brace initialiser is refused; the first version of the check lost the subject at the brace and could not see the one MIDI-import site in the tree |
| `accept_file_tempo.cpp` | a site whose expression is on the allowlist with a reason is accepted, and the acceptance says how many it accepted |
| `accept_not_a_conversion.cpp` | a BPM beside a 60 that is a clamp bound or a comparison is **not** a conversion and is not flagged — with no allowlist entry at all |
| `allowlist_with_reason.txt` | the exemption `accept_file_tempo.cpp` needs |
| `allowlist_without_reason.txt` | an entry with a four-word reason is refused: an exemption with no argument behind it is a name on a list |
| `allowlist_stale.txt` | an entry that matches nothing is refused, so a site that moved gets looked at again instead of carrying its exemption forward |

Run one by hand:

    python tools/check_bpm_arithmetic.py --src tests/fixtures/bpm_arithmetic/forge_scalar_conversion.cpp --allowlist tests/fixtures/bpm_arithmetic/allowlist_with_reason.txt
