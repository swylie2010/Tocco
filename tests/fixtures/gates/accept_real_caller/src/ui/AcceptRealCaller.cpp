// R24 fixture: the GREEN case. A pass fixture is required beside every red one,
// because a check that rejects everything is as useless as one that accepts
// everything -- and strictly harder to notice.
//
// Expected today and after sitting 2: ACCEPTED.

#include "AcceptRealCaller.h"

void AcceptRealCallerHost::openTheDoor()
{
    AcceptRealCallerCommand cmd(mProject, "real");
    cmd.execute(mProject);
}
