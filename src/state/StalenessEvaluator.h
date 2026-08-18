#pragma once

#include "StateModels.h"
#include <string>

namespace state {

struct StalenessResult {
    enum class Cause { Fresh, SourceGone, PayloadDiffers, NeverGenerated };

    bool isStale{false};
    std::string reason; // The ONE honest sentence (Rule 21). Empty when fresh.
    Cause cause{Cause::Fresh};
};

StalenessResult evaluateStaleness(const MusiqueBox::ProjectState& project, const MusiqueBox::Region& generatedRegion);

} // namespace state
