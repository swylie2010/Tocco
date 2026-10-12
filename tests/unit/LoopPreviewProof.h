/** A bounded wait for the real loop preview to reach the shared output. */
#pragma once
#include <ui/LoopBrowserPanel.h>
#include "MessageDispatchProof.h"
/** Wait for real audible publication, then retain the original assertion. */
inline void requireLoopPreview(MusiqueBox::LoopBrowserPanel& panel) {
    const double deadline = juce::Time::getMillisecondCounterHiRes() + 5000.0;
    while (!panel.isPreviewActive() && juce::Time::getMillisecondCounterHiRes() < deadline)
        pumpProofMessages(10);
    REQUIRE(panel.isPreviewActive());
}
