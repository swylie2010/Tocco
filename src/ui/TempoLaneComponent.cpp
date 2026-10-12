#include <ui/TempoLaneComponent.h>
#include <cmath>

namespace MusiqueBox {

float TempoLaneComponent::bpmToY(double bpm) const {
    float h = static_cast<float>(getHeight());
    double clampedBpm = std::clamp(bpm, minBpm(), maxBpm());
    double norm = (clampedBpm - minBpm()) / (maxBpm() - minBpm());
    return h - 4.0f - static_cast<float>(norm) * (h - 8.0f);
}

double TempoLaneComponent::yToBpm(float y) const {
    float h = static_cast<float>(getHeight());
    float norm = (h - 4.0f - y) / (h - 8.0f);
    double normClamped = std::clamp(static_cast<double>(norm), 0.0, 1.0);
    return minBpm() + normClamped * (maxBpm() - minBpm());
}

int TempoLaneComponent::findNodeAt(int x, int y) const {
    const auto& events = mProject.tempoMap.events;
    for (size_t i = 0; i < events.size(); ++i) {
        float nx = localXForBeat(events[i].startBeat);
        float ny = bpmToY(events[i].bpm);
        float dx = static_cast<float>(x) - nx;
        float dy = static_cast<float>(y) - ny;
        if ((dx * dx + dy * dy) <= 64.0f) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int TempoLaneComponent::findAnalysisDownbeatAt(int x, int y) const {
    const auto& events = mProject.songAnalysis.detectedTempoEvents;
    const float markerY = static_cast<float>(getHeight() - 10);
    for (size_t i = 0; i < events.size(); ++i) {
        const float dx = static_cast<float>(x) - localXForBeat(events[i].startBeat);
        const float dy = static_cast<float>(y) - markerY;
        if (dx * dx + dy * dy <= 81.0f) return static_cast<int>(i);
    }
    return -1;
}

void TempoLaneComponent::paint(juce::Graphics& g) {
    g.fillAll(juce::Colour(0xff22252a));
    g.setColour(juce::Colour(0xff333840));
    g.drawRect(getLocalBounds());

    if (mProject.songAnalysis.hasAnalysis) {
        g.setFont(10.0f);
        g.setColour(juce::Colour(0xfffbbf24));
        g.drawText("Heard: " + juce::String(mProject.songAnalysis.detectedKeyRoot) + " " +
                       juce::String(mProject.songAnalysis.detectedKeyMode),
                   6, 2, 150, 14, juce::Justification::left);
        for (const auto& section : mProject.songAnalysis.sectionMarkers) {
            const float x = localXForBeat(section.beat);
            g.drawVerticalLine(static_cast<int>(x), 0.0f, static_cast<float>(getHeight()));
            g.drawText(section.name, static_cast<int>(x + 3.0f), 2, 90, 14, juce::Justification::left);
        }
        for (const auto& chord : mProject.songAnalysis.detectedChords) {
            if (chord.chord.empty()) continue;
            const float x = localXForBeat(chord.beat);
            g.drawText(chord.chord, static_cast<int>(x + 2.0f), 16, 45, 13, juce::Justification::left);
        }
        for (size_t i = 0; i < mProject.songAnalysis.detectedTempoEvents.size(); ++i) {
            const auto& downbeat = mProject.songAnalysis.detectedTempoEvents[i];
            const float x = localXForBeat(downbeat.startBeat);
            g.setColour(static_cast<int>(i) == mSelectedAnalysisIndex
                            ? juce::Colour(0xffff7849) : juce::Colour(0xfffbbf24));
            g.fillEllipse(x - 4.0f, static_cast<float>(getHeight() - 14), 8.0f, 8.0f);
            g.drawText("Downbeat", static_cast<int>(x + 5.0f), getHeight() - 19, 58, 12,
                       juce::Justification::left);
        }
    }

    const auto& events = mProject.tempoMap.events;
    if (events.empty()) return;

    g.setColour(juce::Colour(0xff38bdf8));
    for (size_t i = 0; i < events.size(); ++i) {
        float x1 = localXForBeat(events[i].startBeat);
        float y1 = bpmToY(events[i].bpm);
        float x2 = (i + 1 < events.size()) ? localXForBeat(events[i + 1].startBeat) : static_cast<float>(getWidth());
        float y2 = (events[i].curveType == TempoCurveType::LinearRamp && i + 1 < events.size()) ? bpmToY(events[i + 1].bpm) : y1;

        g.drawLine(x1, y1, x2, y2, 2.0f);

        juce::Colour nodeCol = (static_cast<int>(i) == mSelectedNodeIndex) ? juce::Colour(0xfff59e0b) : juce::Colour(0xff38bdf8);
        g.setColour(nodeCol);
        g.fillEllipse(x1 - 4.0f, y1 - 4.0f, 8.0f, 8.0f);

        g.setColour(juce::Colours::white);
        g.setFont(10.0f);
        juce::String label = juce::String(events[i].bpm, 1) + (events[i].curveType == TempoCurveType::LinearRamp ? " (Ramp)" : "");
        g.drawText(label, static_cast<int>(x1 + 6.0f), static_cast<int>(y1 - 12.0f), 80, 14, juce::Justification::left);
    }
}

bool TempoLaneComponent::performMenuAction(int itemId, int nodeIndex, double beat, double bpm) {
    auto& events = mProject.tempoMap.events;
    bool haveNode = (nodeIndex >= 0 && nodeIndex < static_cast<int>(events.size()));

    if (itemId == kAddTempoChange) {
        mUndoStack.executeCommand(std::make_unique<AddTempoEventCommand>(std::max(0.0, beat), bpm), mProject);
    } else if (itemId == kDeleteTempoChange && haveNode) {
        mUndoStack.executeCommand(std::make_unique<DeleteTempoEventCommand>(
            events[static_cast<size_t>(nodeIndex)].id), mProject);
        mSelectedNodeIndex = -1;
    } else if ((itemId == kMakeRamp || itemId == kMakeStep) && haveNode) {
        auto ev = events[static_cast<size_t>(nodeIndex)];
        auto curve = (itemId == kMakeRamp) ? TempoCurveType::LinearRamp : TempoCurveType::Step;
        mUndoStack.executeCommand(std::make_unique<EditTempoEventCommand>(ev.id, ev.startBeat, ev.bpm, curve), mProject);
    } else if (itemId == kSetTempo && haveNode) {
        promptSetTempo(nodeIndex);
        return true;   // the command lands when the dialog closes
    } else {
        return false;
    }

    mEngine.syncProjectGlobalState(mProject);
    repaint();
    return true;
}

void TempoLaneComponent::promptSetTempo(int nodeIndex) {
    auto& events = mProject.tempoMap.events;
    if (nodeIndex < 0 || nodeIndex >= static_cast<int>(events.size())) return;
    auto ev = events[static_cast<size_t>(nodeIndex)];

    auto* aw = new juce::AlertWindow("Set Tempo",
                                     "Beats per minute at bar " + juce::String(ev.startBeat / 4.0 + 1.0, 2) + ":",
                                     juce::AlertWindow::QuestionIcon);
    aw->addTextEditor("bpm", juce::String(ev.bpm, 1), "BPM");
    aw->addButton("OK", 1, juce::KeyPress(juce::KeyPress::returnKey, 0, 0));
    aw->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey, 0, 0));
    aw->enterModalState(true, juce::ModalCallbackFunction::create([this, aw, ev](int res) {
        if (res == 1) {
            double typed = aw->getTextEditorContents("bpm").getDoubleValue();
            // A typo that reads as zero would be a song that never advances, so an
            // unreadable answer leaves the tempo where it was rather than guessing.
            if (typed >= minBpm() && typed <= maxBpm()) {
                mUndoStack.executeCommand(std::make_unique<EditTempoEventCommand>(
                    ev.id, ev.startBeat, typed, ev.curveType), mProject);
                mEngine.syncProjectGlobalState(mProject);
                repaint();
            }
        }
        delete aw;
    }));
}

void TempoLaneComponent::showContextMenu(int hitIdx, double beat, double bpm) {
    const auto& events = mProject.tempoMap.events;
    bool haveNode = (hitIdx >= 0 && hitIdx < static_cast<int>(events.size()));

    juce::PopupMenu menu;
    menu.addItem(kAddTempoChange, "Add Tempo Change", !haveNode);
    menu.addItem(kSetTempo, "Set Tempo...", haveNode);
    menu.addItem(kDeleteTempoChange, "Delete Tempo Change", haveNode);
    menu.addSeparator();
    if (haveNode && events[static_cast<size_t>(hitIdx)].curveType == TempoCurveType::Step) {
        menu.addItem(kMakeRamp, "Slide To Next Tempo", true);
    } else {
        menu.addItem(kMakeStep, "Change Tempo Instantly", haveNode);
    }

    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this),
                       [this, hitIdx, beat, bpm](int result) {
                           if (result > 0) performMenuAction(result, hitIdx, beat, bpm);
                       });
}

void TempoLaneComponent::mouseDown(const juce::MouseEvent& e) {
    int hitIdx = findNodeAt(e.x, e.y);
    if (e.mods.isPopupMenu()) {
        // F32c s2 rule 3: a menu with words in it. This used to delete the node
        // under the cursor outright, with nothing on screen saying it would.
        showContextMenu(hitIdx, beatForLocalX(static_cast<float>(e.x)),
                        yToBpm(static_cast<float>(e.y)));
        return;
    }

    if (e.getNumberOfClicks() == 2) {
        if (hitIdx >= 0 && hitIdx < static_cast<int>(mProject.tempoMap.events.size())) {
            auto ev = mProject.tempoMap.events[static_cast<size_t>(hitIdx)];
            TempoCurveType newCurve = (ev.curveType == TempoCurveType::Step) ? TempoCurveType::LinearRamp : TempoCurveType::Step;
            mUndoStack.executeCommand(std::make_unique<EditTempoEventCommand>(ev.id, ev.startBeat, ev.bpm, newCurve), mProject);
        } else {
            double beat = std::max(0.0, beatForLocalX(static_cast<float>(e.x)));
            double bpm = yToBpm(static_cast<float>(e.y));
            mUndoStack.executeCommand(std::make_unique<AddTempoEventCommand>(beat, bpm), mProject);
        }
        mEngine.syncProjectGlobalState(mProject);
        repaint();
        return;
    }

    mSelectedAnalysisIndex = findAnalysisDownbeatAt(e.x, e.y);
    mIsDraggingAnalysisDownbeat = mSelectedAnalysisIndex >= 0;
    mSelectedNodeIndex = mIsDraggingAnalysisDownbeat ? -1 : hitIdx;
    mIsDraggingNode = !mIsDraggingAnalysisDownbeat && hitIdx >= 0;
    repaint();
}

void TempoLaneComponent::mouseDrag(const juce::MouseEvent& e) {
    if (mIsDraggingAnalysisDownbeat && mSelectedAnalysisIndex >= 0) {
        const auto index = static_cast<size_t>(mSelectedAnalysisIndex);
        const auto& events = mProject.songAnalysis.detectedTempoEvents;
        if (index >= events.size()) return;
        const double newBeat = std::max(0.0, beatForLocalX(static_cast<float>(e.x)));
        mUndoStack.executeCommand(std::make_unique<UpdateDetectedDownbeatCommand>(
            index, newBeat, events[index].bpm), mProject);
        mEngine.syncProjectGlobalState(mProject);
        repaint();
        return;
    }
    if (!mIsDraggingNode || mSelectedNodeIndex < 0 || mSelectedNodeIndex >= static_cast<int>(mProject.tempoMap.events.size())) return;
    auto ev = mProject.tempoMap.events[static_cast<size_t>(mSelectedNodeIndex)];
    double newBeat = std::max(0.0, beatForLocalX(static_cast<float>(e.x)));
    double newBpm = std::round(yToBpm(static_cast<float>(e.y)) * 10.0) / 10.0;
    mUndoStack.executeCommand(std::make_unique<EditTempoEventCommand>(ev.id, newBeat, newBpm, ev.curveType), mProject);
    mEngine.syncProjectGlobalState(mProject);
    repaint();
}

void TempoLaneComponent::mouseUp(const juce::MouseEvent&) {
    mIsDraggingNode = false;
    mIsDraggingAnalysisDownbeat = false;
}

} // namespace MusiqueBox
