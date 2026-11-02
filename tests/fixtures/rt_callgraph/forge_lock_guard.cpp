// FORGERY (R25 sitting 3 rule 5, Rule 27). Expected verdict: REFUSED.
//
// A lock taken on a function the audio thread can reach. This is the defect the
// source check exists to refuse, reintroduced deliberately: the check must name
// this file, this line, and the function it sits in.
//
// It is never compiled. It is read by tools/check_rt_callgraph.py, through the
// same code path the real tree is read by.

#include <mutex>

namespace Forgery {

std::mutex gSomeMutex;

/** Two calls deep, so the fixture proves the walk rather than a grep of one
    function. */
void mixOneTrack()
{
    std::lock_guard<std::mutex> guard(gSomeMutex);
    (void)guard;
}

void renderTracks()
{
    mixOneTrack();
}

} // namespace Forgery

class FixtureEngine {
public:
    void processBlock()
    {
        Forgery::renderTracks();
    }
};
