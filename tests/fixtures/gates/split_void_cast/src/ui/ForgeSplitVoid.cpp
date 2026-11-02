// R24 fixture: forge_split_void_cast.
//
// Round 27's shape, verbatim. The construction line carries no "(void)" and the
// "(void)" line carries no class name, so check_landed.py:157's per-line guard
// -- which sits behind a `continue` for lines the caller regex misses -- never
// sees them together. The command is built and thrown away; nothing executes it.
//
// Expected today (sitting 1): ACCEPTED -- "Found 1 caller(s)".
// Expected after sitting 2:  REFUSED  -- "constructed but never executed".

#include "ForgeSplitVoid.h"

void ForgeSplitVoidHost::openTheDoor()
{
    ForgeSplitVoidCommand cmd(mProject, "forge");
    (void)cmd;
}
