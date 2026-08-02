/**
 * TimelineTransform manages coordinates and conversions between beats
 * and screen pixels, supporting horizontal zoom, scrolling, and hit testing.
 */
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>

namespace MusiqueBox {

class TimelineTransform {
public:
    TimelineTransform() = default;
    
    // Zoom scale (pixels per beat)
    float pixelsPerBeat{15.0f};
    
    // Left boundary offset of the timeline track columns (pixels)
    float timelineStartX{280.0f};
    
    // Horizontal scroll offset (pixels)
    float scrollX{0.0f};
    
    // Conversions
    inline float getXForBeat(double beat) const {
        return timelineStartX + (static_cast<float>(beat) * pixelsPerBeat) - scrollX;
    }
    
    inline double getBeatForX(float x) const {
        return static_cast<double>((x - timelineStartX + scrollX) / pixelsPerBeat);
    }
    
    inline float getWidthForBeats(double beats) const {
        return static_cast<float>(beats) * pixelsPerBeat;
    }
    
    inline double getBeatsForWidth(float width) const {
        return static_cast<double>(width / pixelsPerBeat);
    }
};

} // namespace MusiqueBox
