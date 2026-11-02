// GREEN FIXTURE (R25 sitting 3 rule 5). Expected verdict: ACCEPTED.
//
// The same lock as forge_lock_guard.cpp, in a function nothing on the audio path
// calls. A check that refuses this one is a grep wearing a call graph's name, and
// would make every message-thread mutex in the engine a violation.
//
// It is never compiled; the check reads it.

#include <mutex>

namespace Forgery {

std::mutex gAnotherMutex;

/** Message-thread work. Nothing below reaches it. */
void saveTheProject()
{
    std::lock_guard<std::mutex> guard(gAnotherMutex);
    (void)guard;
}

void mixOneTrackCleanly()
{
    float sum = 0.0f;
    for (int i = 0; i < 8; ++i) {
        sum += static_cast<float>(i);
    }
    (void)sum;
}

} // namespace Forgery

class FixtureEngine {
public:
    void processBlock()
    {
        Forgery::mixOneTrackCleanly();
    }
};
