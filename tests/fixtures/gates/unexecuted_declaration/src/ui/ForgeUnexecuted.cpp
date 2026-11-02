// R24 fixture: forge_unexecuted_declaration.
//
// check_landed.py:128-134 accepts `X name(` with no execution requirement of any
// kind. A declaration that goes out of scope untouched satisfies the reachability
// gate, so a milestone can claim a door it never wired.
//
// Expected today (sitting 1): ACCEPTED -- "Found 1 caller(s)".
// Expected after sitting 2:  REFUSED  -- "constructed but never executed".

#include "ForgeUnexecuted.h"

void ForgeUnexecutedHost::openTheDoor()
{
    ForgeUnexecutedCommand dummy(1, 2);
}
