/** Shared offline pitch resolution for take edits and song transposition.
 * A 240 ms analysis window resolves the sustained-tone acceptance fixture;
 * the previous 120 ms window produced 494.78 Hz instead of 493.88 Hz at +2 st.
 */
#pragma once
#include <signalsmith-stretch.h>
namespace MusiqueBox {
inline void configurePitchStretch(signalsmith::stretch::SignalsmithStretch<float>& stretch, int channels, double rate) {
    stretch.configure(channels, static_cast<int>(rate * 0.24), static_cast<int>(rate * 0.03));
}
}
