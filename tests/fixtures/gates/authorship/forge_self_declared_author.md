# R24 fixture: forge_self_declared_author (a review document)

**Date:** 2026-08-30
**Author:** anyone at all

COUNTERSIGNATURE GRANTED: d3d98cc

Expected today (sitting 1): ACCEPTED. check_countersign.py:114-117 disables the
Rule 20 authorship comparison entirely whenever the review document contains a
`**Author:**` line -- a self-declared field written by the very session seeking
the signature. Adding one line to your own review turns the gate off.

Expected after sitting 4: REFUSED. The check compares the git author of the
implementation commit against the git author of the commit that introduced the
review file. A field typed into a document is not evidence about who wrote it.
