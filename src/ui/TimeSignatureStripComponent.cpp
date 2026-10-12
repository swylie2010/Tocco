#include <ui/TimeSignatureStripComponent.h>
#include <cmath>

namespace MusiqueBox {

int TimeSignatureStripComponent::eventIndexAtX(int x) const {
    const auto& events = mProject.timeSignatureMap.events;
    for (size_t i = 0; i < events.size(); ++i) {
        float ex = localXForBeat(events[i].startBeat);
        // The label is drawn to the right of its line, so the hit area is too.
        if (static_cast<float>(x) >= ex - 4.0f && static_cast<float>(x) <= ex + 34.0f) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void TimeSignatureStripComponent::paint(juce::Graphics& g) {
    g.fillAll(juce::Colour(0xff1c1f24));
    g.setColour(juce::Colour(0xff333840));
    g.drawRect(getLocalBounds());

    const auto& events = mProject.timeSignatureMap.events;

    // An empty map is not a song with no time signature -- it is a song in the
    // project's own signature all the way through, and saying so is the
    // difference between an empty strip and a broken one.
    if (events.empty()) {
        g.setColour(juce::Colours::white.withAlpha(0.55f));
        g.setFont(11.0f);
        g.drawText(juce::String(mProject.timeSignatureNumerator) + "/"
                       + juce::String(mProject.timeSignatureDenominator) + " throughout",
                   getLocalBounds().reduced(6, 0), juce::Justification::centredLeft);
        return;
    }

    for (const auto& ev : events) {
        float x = localXForBeat(ev.startBeat);
        if (x < -40.0f || x > static_cast<float>(getWidth())) continue;
        g.setColour(juce::Colour(0xfff59e0b));
        g.drawVerticalLine(static_cast<int>(x), 0.0f, static_cast<float>(getHeight()));
        g.setColour(juce::Colours::white);
        g.setFont(juce::Font(juce::Font::getDefaultMonospacedFontName(), 11.0f, juce::Font::bold));
        g.drawText(juce::String(ev.numerator) + "/" + juce::String(ev.denominator),
                   static_cast<int>(x) + 3, 0, 34, getHeight(), juce::Justification::centredLeft);
    }
}

bool TimeSignatureStripComponent::applyTimeSignature(double beat, int numerator, int denominator) {
    // 2, 4, 8 and 16 are the denominators a musician writes; anything else is a
    // typo, and a bar of 1/7 would draw a grid nobody could play to.
    bool okDen = (denominator == 2 || denominator == 4 || denominator == 8 || denominator == 16);
    if (numerator < 1 || numerator > 32 || !okDen || beat < 0.0) return false;

    if (!mUndoStack.executeCommand(
            std::make_unique<SetTimeSignatureEventCommand>(beat, numerator, denominator), mProject)) {
        return false;
    }
    // Without this the metronome keeps accenting the old bar: the map the engine
    // plays from is a copy, and this is the call that replaces it.
    mEngine.syncProjectGlobalState(mProject);
    repaint();
    return true;
}

void TimeSignatureStripComponent::promptForSignature(double beat) {
    const auto value = mProject.timeSignatureMap.valueAtBeat(
        beat, mProject.timeSignatureNumerator, mProject.timeSignatureDenominator);

    auto* aw = new juce::AlertWindow("Time Signature",
                                     "Beats per bar, and which note gets the beat, from bar "
                                         + juce::String(mProject.timeSignatureMap.barAtBeat(
                                               beat, mProject.timeSignatureNumerator,
                                               mProject.timeSignatureDenominator).bar) + " on:",
                                     juce::AlertWindow::QuestionIcon);
    aw->addTextEditor("num", juce::String(value.numerator), "Beats per bar:");
    aw->addTextEditor("den", juce::String(value.denominator), "Beat note (2, 4, 8, 16):");
    aw->addButton("OK", 1, juce::KeyPress(juce::KeyPress::returnKey, 0, 0));
    aw->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey, 0, 0));
    aw->enterModalState(true, juce::ModalCallbackFunction::create([this, aw, beat](int res) {
        if (res == 1) {
            applyTimeSignature(beat, aw->getTextEditorContents("num").getIntValue(),
                               aw->getTextEditorContents("den").getIntValue());
        }
        delete aw;
    }));
}

void TimeSignatureStripComponent::showContextMenu(int hitIdx, double beat) {
    bool onEvent = (hitIdx >= 0);
    juce::PopupMenu menu;
    menu.addItem(kAddTimeSignatureChange, "Add Time Signature Change", !onEvent);
    menu.addItem(kChangeTimeSignature, "Change Time Signature...", onEvent);

    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this),
                       [this, hitIdx, beat](int result) {
                           if (result == kAddTimeSignatureChange) {
                               promptForSignature(beat);
                           } else if (result == kChangeTimeSignature && hitIdx >= 0
                                      && hitIdx < static_cast<int>(mProject.timeSignatureMap.events.size())) {
                               promptForSignature(mProject.timeSignatureMap.events[static_cast<size_t>(hitIdx)].startBeat);
                           }
                       });
}

void TimeSignatureStripComponent::mouseDown(const juce::MouseEvent& e) {
    // A signature change belongs on a bar line, so the click snaps to the bar it
    // landed in rather than to the pixel: a signature that starts three tenths of
    // a beat into bar 5 is not something anybody meant to ask for.
    double rawBeat = std::max(0.0, beatForLocalX(static_cast<float>(e.x)));
    auto pos = mProject.timeSignatureMap.barAtBeat(rawBeat, mProject.timeSignatureNumerator,
                                                   mProject.timeSignatureDenominator);
    double snapped = mProject.timeSignatureMap.beatForBar(pos.bar, mProject.timeSignatureNumerator,
                                                          mProject.timeSignatureDenominator);
    showContextMenu(eventIndexAtX(e.x), snapped);
}

} // namespace MusiqueBox
