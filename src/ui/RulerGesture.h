/**
 * RulerGesture -- what a press on the arrangement ruler means (R30 s1, A30-02).
 *
 * HOW IT FITS: MainComponent::mouseDown asks classifyRulerPress() once, then
 * runs the drag the answer names. MainComponent owns the RangeEditMode (it is a
 * gesture mode, not song data, so it is never saved and a reopened song always
 * starts in None). The Playback menu is the only way in: "Edit Cycle Range" or
 * "Edit Punch Range". Escape or unticking the menu item leaves it.
 *
 * WHY IT EXISTS: Sowily, three times: "You can't tap anywhere without that loop
 * interfering." Any drag over a quarter beat on the upper ruler made a cycle
 * bracket and turned looping on; a plain click toggled it; the lower half did
 * the same for punch. With the mode at None, every press is a Seek -- the
 * ruler moves the playhead and NOTHING else, however the hand drifts.
 *
 * Pure: no JUCE components, no project, no side effects.
 */
#pragma once
#include <cmath>

namespace MusiqueBox {

/** Which range, if any, the ruler is currently allowed to edit. */
enum class RangeEditMode { None, Cycle, Punch };

/** What a press on the ruler will do. */
enum class RulerPress { Seek, CreateRange, DragStart, DragEnd, MoveRange };

/** Where the range being edited sits on screen, in pixels. */
struct RulerRangeOnScreen {
    bool exists{false};     // false when the range is empty (e.g. after Clear Cycle)
    float startX{0.0f};
    float endX{0.0f};
};

/** Decide what a press at pixel x means.
    Inputs: the edit mode, the x of the press, the edited range on screen, and
    how many pixels either side of an edge count as grabbing it.
    Output: the gesture. Side effects: none.
    In None mode the answer is ALWAYS Seek -- that is the whole repair. */
inline RulerPress classifyRulerPress(RangeEditMode mode, float x,
                                     const RulerRangeOnScreen& range, float edgeMargin) {
    if (mode == RangeEditMode::None) return RulerPress::Seek;
    const bool insideWithMargin = range.exists
        && x >= range.startX - edgeMargin && x <= range.endX + edgeMargin;
    if (!insideWithMargin) return RulerPress::CreateRange;
    // Edges first: a short range can have its middle within the margin of both.
    if (std::abs(x - range.startX) <= edgeMargin) return RulerPress::DragStart;
    if (std::abs(x - range.endX) <= edgeMargin) return RulerPress::DragEnd;
    return RulerPress::MoveRange;
}

/** The words shown on the ruler while a range is editable, or "" in None.
    Inputs: mode. Output: label. Side effects: none. */
inline const char* rangeEditModeBanner(RangeEditMode mode) {
    switch (mode) {
        case RangeEditMode::Cycle: return "EDITING CYCLE RANGE - drag on the ruler. Esc when done";
        case RangeEditMode::Punch: return "EDITING PUNCH RANGE - drag on the ruler. Esc when done";
        case RangeEditMode::None:  break;
    }
    return "";
}

} // namespace MusiqueBox
