#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <state/CommandVocabulary.h>
#include <ui/TimelineTransform.h>
#include <engine/AudioEngine.h>

namespace MusiqueBox {

/**
 * TempoLaneComponent renders draggable tempo nodes, step/ramp curve segments,
 * and handles user gestures (add, drag, edit curve, delete) on the arrangement timeline.
 */
class TempoLaneComponent : public juce::Component {
public:
    TempoLaneComponent(ProjectState& project, UndoStack& undoStack, AudioEngine& engine, const TimelineTransform& transform)
        : mProject(project), mUndoStack(undoStack), mEngine(engine), mTimelineTransform(transform) {}
    ~TempoLaneComponent() override = default;

    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;

    int getSelectedNodeIndex() const { return mSelectedNodeIndex; }

    /** The right-click menu, as a menu rather than as a set of gestures nobody
        can see. F32c s2 rule 3: before this, a right-click DELETED a tempo change
        with no menu and no confirmation, and a double-click on empty space added
        one -- the whole lane held exactly one piece of text, " (Ramp)".

        Public so a headless test can open the menu's actions without a native
        popup: juce::PopupMenu is asynchronous and there is no way to fabricate a
        click on one of its rows. Same reasoning as AppMenuBarModel's item ids. */
    enum MenuItemId : int {
        kAddTempoChange = 1,
        kDeleteTempoChange,
        kSetTempo,
        kMakeRamp,
        kMakeStep,
    };

    /** Runs one menu action. `beat` and `bpm` are where the click was, used only
        by Add; the others act on `nodeIndex`. Returns false when the action could
        not be performed (no such node), so a test can tell "did nothing" from
        "did something". */
    bool performMenuAction(int itemId, int nodeIndex, double beat, double bpm);

    /** Beat <-> this component's OWN x, which is not the arrangement's x.

        F32c sitting 4 repair, found by Sowily on 2026-09-04: "the tempo changes
        seem placed out of time with where they actually begin in the song."
        TimelineTransform speaks the ARRANGEMENT's coordinates -- getXForBeat()
        adds timelineStartX, which MainComponent.cpp:2022 sets to arrangeLeftX() --
        while this component paints and receives mouse events in its own, and
        MainComponent.cpp:2063 has already placed its left edge AT arrangeLeftX().
        Using the transform's x directly therefore counted that offset twice.

        Two symptoms, one cause. Beat 0 was drawn a whole track-header column to
        the right of bar 1. And a node dragged under the mouse LOOKED correct --
        draw and hit-test made the same error, so the dot followed the pointer --
        while the beat recorded was arrangeLeftX()/pixelsPerBeat too small, about
        fifteen beats in Sowily's window. The picture was self-consistent and
        disagreed with the ruler, which is the only thing a person reads it
        against.

        Subtracting getX() rather than timelineStartX is deliberate: it stays
        correct if this lane is ever placed anywhere but the arrangement's left
        edge, and it does not silently depend on two numbers in another file
        being equal. Public so a test can assert the round trip without paying
        for a MainComponent. */
    float localXForBeat(double beat) const {
        return mTimelineTransform.getXForBeat(beat) - static_cast<float>(getX());
    }
    double beatForLocalX(float localX) const {
        return mTimelineTransform.getBeatForX(localX + static_cast<float>(getX()));
    }

    /** The node under a point in THIS component's coordinates, or -1. Public so
        a test can assert that the dot a person sees is the dot the mouse grabs. */
    int findNodeAt(int x, int y) const;

    /** Finds a detected-analysis downbeat marker. These are separate from the
        adopted tempo-map nodes so Sowily can correct what Tocco heard before he
        chooses "Use This Tempo & Key". */
    int findAnalysisDownbeatAt(int x, int y) const;

    /** Exposed with findNodeAt: a hit-test assertion needs the y the node is
        drawn at, and computing it in the test would be a second copy of the
        formula under test. */
    float bpmToY(double bpm) const;

private:
    void showContextMenu(int hitIdx, double beat, double bpm);
    void promptSetTempo(int nodeIndex);

    ProjectState& mProject;
    UndoStack& mUndoStack;
    AudioEngine& mEngine;
    const TimelineTransform& mTimelineTransform;

    int mSelectedNodeIndex{-1};
    bool mIsDraggingNode{false};
    int mSelectedAnalysisIndex{-1};
    bool mIsDraggingAnalysisDownbeat{false};

    double minBpm() const { return 30.0; }
    double maxBpm() const { return 240.0; }

    double yToBpm(float y) const;
};

} // namespace MusiqueBox
