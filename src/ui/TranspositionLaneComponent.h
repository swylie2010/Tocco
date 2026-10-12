/** An arrangement-aligned lane for absolute song pitch offsets and track opt-out.
 * Edits use the same commands as MCP. Modal callbacks retain neither a component
 * nor a previous song; changing songs invalidates the pending edit.
 */
#pragma once
#include <state/CommandVocabulary.h>
#include <agent/SongSwitch.h>
#include <ui/TimelineTransform.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

namespace MusiqueBox {
class TranspositionLaneComponent : public juce::Component, public juce::SettableTooltipClient {
public:
    TranspositionLaneComponent(ProjectState& project, UndoStack& undo, const TimelineTransform& transform,
                                std::function<double(double)> snap = {})
        : mProject(project), mUndo(undo), mTransform(transform), mSnap(std::move(snap)) {
        setName("Song transposition");
        setTooltip(transpositionDescription());
    }

    /** Mutation entry point is public for the production control harness. */
    bool applyEvent(double beat, int amount, bool remove = false) {
        const bool ok = mUndo.executeCommand(std::make_unique<SetTranspositionEventCommand>(beat, amount, remove), mProject);
        setTooltip(ok ? transpositionDescription() : mUndo.getLastErrorMsg());
        repaint();
        return ok;
    }
    bool setTrackFollow(const std::string& id, bool follow) {
        const bool ok = mUndo.executeCommand(std::make_unique<SetTrackTransposeFollowCommand>(id, follow), mProject);
        setTooltip(ok ? transpositionDescription() : mUndo.getLastErrorMsg());
        return ok;
    }
    void paint(juce::Graphics& g) override {
        g.fillAll(juce::Colour(0xff22262b));
        g.setFont(11.0f);
        g.setColour(juce::Colours::lightgrey);
        if (mProject.transpositionMap.events.empty()) {
            g.drawText("Transpose " + juce::String(mProject.projectTranspose) + " st", getLocalBounds().reduced(6, 0), juce::Justification::centredLeft);
            return;
        }
        for (size_t i = 0; i < mProject.transpositionMap.events.size(); ++i) paintEvent(g, i);
    }
    void mouseDown(const juce::MouseEvent& event) override {
        const double raw = mTransform.getBeatForX(static_cast<float>(event.x + getX()));
        double beat = std::max(0.0, mSnap ? mSnap(raw) : std::round(raw));
        float nearest = 8;
        for (const auto& item : mProject.transpositionMap.events) {
            const float x = mTransform.getXForBeat(item.startBeat) - getX();
            const float distance = std::abs(event.x - x);
            if (distance <= nearest) { beat = item.startBeat; nearest = distance; }
        }
        showMenu(beat);
    }
private:
    /** Nearby nodes remain visible, while labels never cover the next node. */
    void paintEvent(juce::Graphics& g, size_t i) {
        const auto& events = mProject.transpositionMap.events;
        const auto& event = events[i];
        const int x = static_cast<int>(mTransform.getXForBeat(event.startBeat)) - getX();
        if (x < -45 || x > getWidth()) return;
        g.setColour(juce::Colour(0xff7ac9a7));
        g.drawVerticalLine(x, 0, static_cast<float>(getHeight()));
        const int nextX = i + 1 < events.size()
            ? static_cast<int>(mTransform.getXForBeat(events[i + 1].startBeat)) - getX() : getWidth();
        const int width = std::min(44, nextX - x - 6);
        if (width < 30) return;
        g.drawText((event.semitones >= 0 ? "+" : "") + juce::String(event.semitones) + " st",
            x + 3, 0, width, getHeight(), juce::Justification::centredLeft);
    }
    void showMenu(double beat) {
        juce::PopupMenu menu;
        menu.addItem(1, "Set Transposition...");
        menu.addItem(2, "Delete Transposition", std::any_of(mProject.transpositionMap.events.begin(),
            mProject.transpositionMap.events.end(), [beat](const auto& item) { return item.startBeat == beat; }));
        int index = 100;
        std::vector<std::pair<std::string, bool>> tracks;
        for (const auto& track : mProject.tracks) {
            if (track.type == TrackType::Drummer || track.type == TrackType::Bus) continue;
            menu.addItem(index++, juce::String(track.name) + ": follow transposition", true, track.followProjectTranspose);
            tracks.emplace_back(track.id, !track.followProjectTranspose);
        }
        juce::Component::SafePointer<TranspositionLaneComponent> self(this);
        const auto session = currentSongSession();
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this), [self, session, beat, tracks](int result) {
            if (!self || currentSongSession() != session) return;
            if (result == 1) self->prompt(beat);
            else if (result == 2) self->applyEvent(beat, 0, true);
            else if (result >= 100 && result - 100 < static_cast<int>(tracks.size()))
                self->setTrackFollow(tracks[result - 100].first, tracks[result - 100].second);
        });
    }
    void prompt(double beat) {
        auto* dialog = new juce::AlertWindow("Song Transposition", transpositionDescription(), juce::AlertWindow::NoIcon);
        auto* amount = new juce::Slider();
        amount->setName("Semitones");
        amount->setSliderStyle(juce::Slider::IncDecButtons);
        amount->setTextBoxStyle(juce::Slider::TextBoxLeft, false, 70, 24);
        amount->setRange(-24, 24, 1);
        amount->setValue(mProject.transpositionMap.valueAtBeat(beat, mProject.projectTranspose));
        amount->setSize(180, 28);
        dialog->addCustomComponent(amount);
        dialog->addButton("Apply", 1, juce::KeyPress(juce::KeyPress::returnKey));
        dialog->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
        juce::Component::SafePointer<TranspositionLaneComponent> self(this);
        const auto session = currentSongSession();
        dialog->enterModalState(true, juce::ModalCallbackFunction::create([self, session, beat, dialog, amount](int result) {
            if (result == 1 && self && currentSongSession() == session)
                self->applyEvent(beat, static_cast<int>(amount->getValue()));
            delete dialog;
            delete amount;
        }));
    }
    ProjectState& mProject;
    UndoStack& mUndo;
    const TimelineTransform& mTransform;
    std::function<double(double)> mSnap;
};
} // namespace MusiqueBox
