# Musical conversation history

Tocco saves a concern with its song. It does not become a global musical default.
The person's wording is separate from the explicitly selected notes, regions or
tracks that must remain unchanged. Remembering wording does not interpret it into
additional hard constraints. Archive ends a concern; Clear also removes its wording
and protection from that concern. Existing decisions still record what happened.

Schema 1 lives in `project_metadata.collaboration_history` in the project document.
It uses the existing transactional save, project identity and content-bound commit
marker, including Save As. There is no separate conversation database. Unsaved
conversation changes need a normal song save. History queries do not save, dirty the
song, invoke a model or access a provider.

Older songs without this field remain readable. Their existing accepted attribution
is exposed as legacy history; missing timestamps, operations and previews remain
explicitly unavailable. A later conversation mutation writes schema 1. Unknown
schemas and malformed or oversized collections refuse to load rather than silently
discarding history. Older application versions do not understand this field: use a
backup before editing a song with an older version.

There may be 16 active concerns and 64 concerns including archived/cleared records.
Archive a concern to free active capacity. Old inactive concerns expire first when
the 64-record boundary is reached. Candidate history retains up to 256 records and
4 MiB; the oldest completed decisions expire first. Prepared records are not silently
evicted. If they fill the bound, reject or defer pending work before inviting more.
The existing 64 accepted-attribution entries are a recent window, not a lifetime
limit on Keep. Export before records expire when a longer archive is needed.
Each candidate record is limited to 160 KiB; a larger request needs a smaller passage.

The Collaboration pane offers History / next and Copy history. Copy history exports
the retained JSON to the clipboard; paste it into a file to keep an archive. The
agent's `read_musical_history` offers eight-record pages, revision-bound continuation,
`since_generation` deltas, an expiry indicator and an explicit full export. Ordinary
pages and focused context stay within 8 KiB; explicit exports can be larger. Expired
records cannot be reconstructed from a delta. Prune removes archived/cleared concerns.

Keep, Reject and Defer are durable outcomes. Undo leaves the decision visible as
undone; Redo restores its accepted attribution. Reopening never restores an approval:
prepared options appear unavailable, with instructions to request a fresh option.
Candidate song copies and preview audio are disposable, not embedded in the history.
Undo snapshots retain only a small decision-ID/status map alongside musical state,
so the full conversation is not copied for every edit. The map distinguishes a
musical Undo from normal eviction out of the 64-entry attribution window.

The focused handoff reports audio as not measured for the current revision. It does
not reuse historical measurements as current evidence. Invited render and Keep jobs
hash referenced source files and comparison WAV bytes. Missing/changed source files,
changed tuning/processing, changed or removed packs, and damaged previews refuse
reuse. Fingerprinting is bounded to 4096 files and 2 GiB. Plugin bundle directories
currently refuse comparison fingerprinting with a named reason; this is a limitation,
not a claim that their audio was verified.

Linked concerns currently accept passage-scoped changes. Whole-track expanded-scope
proposals refuse with a named scope error; request a bounded passage instead.

Native musical operations work offline. Proposal records carry supplied author,
service and cost estimates; unknown external-provider quality, availability and cost
are not inferred. Automated fixtures are not evidence of a person's listening verdict.

## Questions, answers and clarifications (F75)

A comparison records what a person was asked about the options they heard, and what
they said. It lives in the same saved history as concerns and decisions, in an optional
`comparisons` collection (schema 1 is unchanged; songs without questions have none).

- **Ask** stores the exact question, an optional use case ("singing over it today"),
  the linked concern, the passage, what may change and what must stay, and the exact
  rendered file identity (SHA-256) of the Original and each Option. Tocco reads those
  identities from its own render jobs; a caller cannot supply them. "Playback started"
  only means playback was requested, not that anyone listened to the whole passage.
- **Respond** stores one of five answers — Original, This option, Neither, No
  preference, Not now — with the person's own words. A later answer is a change of
  mind: it is added, and the earlier answer stays. With no answer, nothing is labelled.
- **Observations** are optional and kept apart: suitability, defects, taste and
  usefulness, each only in the person's own stated words. Nothing is inferred.
- **Clarify** adds a clarification or correction beside the question or answer. It
  never edits what was said before.

Keep, Reject and Defer remain the only application actions. An answer does not keep,
reject or defer anything, and a Reject does not mean the option was judged poor. The
focused handoff shows the two most recent comparisons with a one-sentence meaning:
the answer applies only to its own question and is not an overall quality verdict, a
judgement of the collaboration or a lasting taste rule. Rejected options in the
handoff point to the comparisons that offered them.

In the Review Musical Options window: write or keep the question, press one of the
five answers, optionally type your words; "Add clarification" adds the words box to
your last answer. The window also says, in plain words, what the option may change,
what stays exactly as it was and which files you heard.

Agents use `record_musical_comparison` (actions ask, respond, clarify) and
`read_musical_history` with `collection: "comparisons"`. Bounds: 64 comparisons (the
oldest answered ones expire first, counted in `expired_comparisons`), 16 answers and
16 clarifications per comparison, 8 options per question.
