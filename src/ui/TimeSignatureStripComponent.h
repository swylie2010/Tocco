/**
 * TimeSignatureStripComponent -- the thin strip above the tempo lane where the
 * song's time signatures live.
 *
 * F32c sitting 3. The engine has read `project.timeSignatureMap` since F32 (the
 * metronome accents the right beat of the bar from it), and NOTHING in the
 * program could put an event in it: `SetTimeSignatureEventCommand` existed with
 * no caller outside a test, and MCP's `set_time_signature` dispatched the old
 * scalar command instead. A song could therefore be in 4/4 and in 3/4 at the
 * same time -- the metronome one, the ruler the other -- with no way for a
 * person to say which.
 *
 * It shares the arrangement's TimelineTransform with TempoLaneComponent and the
 * ruler, so a signature change sits over the beat it starts on rather than over
 * an approximation of it.
 */
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <ui/TimelineTransform.h>

namespace MusiqueBox {

class TimeSignatureStripComponent : public juce::Component {
public:
    TimeSignatureStripComponent(ProjectState& project, UndoStack& undoStack, AudioEngine& engine,
                                const TimelineTransform& transform)
        : mProject(project), mUndoStack(undoStack), mEngine(engine), mTimelineTransform(transform) {}
    ~TimeSignatureStripComponent() override = default;

    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;

    /** Public for the same reason TempoLaneComponent's is: a native popup menu
        cannot be clicked by a headless test, so the action behind the row is
        what a test drives. */
    enum MenuItemId : int {
        kAddTimeSignatureChange = 1,
        kChangeTimeSignature,
    };

    /** Adds or replaces the signature at `beat`. Returns false when the numbers
        are not a time signature anyone could play. */
    bool applyTimeSignature(double beat, int numerator, int denominator);

    /** The event under an x position, or -1. */
    int eventIndexAtX(int x) const;

    /** Beat <-> this strip's OWN x. Same repair, same reason, as
        TempoLaneComponent::localXForBeat -- read the comment there. This strip
        shares the tempo lane's left edge (MainComponent.cpp:2060), so it carried
        the identical double-counted offset and its signature changes were drawn
        a track-header column right of the bar they start on. */
    float localXForBeat(double beat) const {
        return mTimelineTransform.getXForBeat(beat) - static_cast<float>(getX());
    }
    double beatForLocalX(float localX) const {
        return mTimelineTransform.getBeatForX(localX + static_cast<float>(getX()));
    }

private:
    void showContextMenu(int hitIdx, double beat);
    void promptForSignature(double beat);

    ProjectState& mProject;
    UndoStack& mUndoStack;
    AudioEngine& mEngine;
    const TimelineTransform& mTimelineTransform;
};

} // namespace MusiqueBox
