/**
 * DragAutoscroll -- F59 stage 3. While a drag is held near the left or right
 * edge of the arrangement, the view scrolls so the drag can reach beats that
 * are off screen; the moment the gesture ends (release or Escape) it stops.
 *
 * HOW IT FITS: MainComponent::mouseDrag remembers the last drag point;
 * timerCallback asks autoscrollStepPixels() for that point and, when it is not
 * zero, scrolls and replays the drag at the same point so the region follows.
 * endArrangeGestureFlags() clears the remembered point, which is what stops it.
 * Pure: no components, no song.
 */
#pragma once

#include <algorithm>

namespace MusiqueBox {

/** How close to an edge (pixels) a drag must be before the view starts to scroll. */
inline constexpr float kAutoscrollEdgePixels = 30.0f;
/** The fastest scroll, in pixels per timer tick, reached with the pointer at or past the edge. */
inline constexpr float kAutoscrollMaxStepPixels = 24.0f;

/**
 * Pixels to scroll this tick for a drag at `mouseX`: negative = towards the
 * song start, positive = later, 0 = not near an edge. Deeper into the edge zone
 * scrolls faster. Inputs: pointer x, and the visible timeline's left and right x.
 */
inline float autoscrollStepPixels(float mouseX, float timelineLeft, float timelineRight) {
    if (timelineRight - timelineLeft < 3.0f * kAutoscrollEdgePixels) return 0.0f; // too narrow to tell intent
    const float intoLeft = timelineLeft + kAutoscrollEdgePixels - mouseX;
    const float intoRight = mouseX - (timelineRight - kAutoscrollEdgePixels);
    const auto speed = [](float depth) {
        return std::min(1.0f, depth / kAutoscrollEdgePixels) * kAutoscrollMaxStepPixels;
    };
    if (intoLeft > 0.0f) return -speed(intoLeft);
    if (intoRight > 0.0f) return speed(intoRight);
    return 0.0f;
}

} // namespace MusiqueBox
