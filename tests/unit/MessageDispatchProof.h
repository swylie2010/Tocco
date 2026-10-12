/** Bounded message delivery for GUI proofs. Implemented in TestFixtures.cpp,
 * keeping Windows headers/macros out of all including test translation units. */
#pragma once
#include <juce_events/juce_events.h>
#include <catch2/catch_test_macros.hpp>
/** Deliver this process's queued messages for the requested bounded interval. */
void pumpProofMessages(int milliseconds);
