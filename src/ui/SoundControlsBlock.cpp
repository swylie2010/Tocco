/**
 * SoundControlsBlock.cpp -- see SoundControlsBlock.h. F67.
 */
#include <ui/SoundControlsBlock.h>

namespace MusiqueBox {

namespace {

constexpr float kText = 14.0f;          // never smaller (Sowily reads with astigmatism)
constexpr int kKnobW = 84, kKnobH = 62, kNameH = 18, kStatusH = 34, kPadH = 132, kRowH = 26;

const juce::Colour kAccent(0xff8b5cf6);

/** Arpeggiator choices, in menu order: item id = index + 1. */
const std::vector<std::pair<ArpMode, const char*>>& modeChoices() {
    static const std::vector<std::pair<ArpMode, const char*>> c{
        {ArpMode::Up, "Up"}, {ArpMode::Down, "Down"}, {ArpMode::UpDown, "Up and down"}, {ArpMode::Order, "As played"}};
    return c;
}
const std::vector<std::pair<ArpRate, const char*>>& rateChoices() {
    static const std::vector<std::pair<ArpRate, const char*>> c{
        {ArpRate::Quarter, "1/4 notes"}, {ArpRate::Eighth, "1/8 notes"}, {ArpRate::Sixteenth, "1/16 notes"},
        {ArpRate::ThirtySecond, "1/32 notes"}, {ArpRate::EighthTriplet, "1/8 triplets"}, {ArpRate::SixteenthTriplet, "1/16 triplets"}};
    return c;
}
const std::vector<std::pair<float, const char*>>& gateChoices() {
    static const std::vector<std::pair<float, const char*>> c{
        {0.25f, "Short (25%)"}, {0.5f, "Half (50%)"}, {0.75f, "Long (75%)"}, {1.0f, "Legato (100%)"}};
    return c;
}

void styleLabel(juce::Label& l, juce::Justification j = juce::Justification::centredLeft) {
    l.setFont(juce::Font(kText));
    l.setJustificationType(j);
    l.setMinimumHorizontalScale(1.0f);   // never squeezed narrower to fit
}

} // namespace

// ----------------------------------------------------------------------------- ControlPad

void ControlPad::paint(juce::Graphics& g) {
    auto r = getLocalBounds().toFloat().reduced(1.0f);
    g.setColour(juce::Colour(0xff1f212a));
    g.fillRoundedRectangle(r, 6.0f);
    g.setColour(juce::Colours::white.withAlpha(0.25f));
    g.drawRoundedRectangle(r, 6.0f, 1.0f);
    g.setFont(juce::Font(kText));
    g.setColour(juce::Colours::white.withAlpha(0.75f));
    g.drawText(mXName + juce::String::fromUTF8(" \xe2\x86\x92"), r.reduced(6.0f), juce::Justification::bottomRight);
    g.drawText(mYName + juce::String::fromUTF8(" \xe2\x86\x91"), r.reduced(6.0f), juce::Justification::topLeft);
    const float px = r.getX() + mX * r.getWidth(), py = r.getBottom() - mY * r.getHeight();
    g.setColour(mHeld ? juce::Colours::white : kAccent.brighter(0.4f));
    g.fillEllipse(px - 8.0f, py - 8.0f, 16.0f, 16.0f);
}

void ControlPad::follow(const juce::MouseEvent& e) {
    const auto r = getLocalBounds().toFloat().reduced(1.0f);
    mX = juce::jlimit(0.0f, 1.0f, (e.position.x - r.getX()) / r.getWidth());
    mY = juce::jlimit(0.0f, 1.0f, (r.getBottom() - e.position.y) / r.getHeight());
    repaint();
}

void ControlPad::mouseDown(const juce::MouseEvent& e) {
    mHeld = true;
    if (onGrab) onGrab();
    follow(e);
    if (onMove) onMove(mX, mY);
}

void ControlPad::mouseDrag(const juce::MouseEvent& e) {
    follow(e);
    if (onMove) onMove(mX, mY);
}

void ControlPad::mouseUp(const juce::MouseEvent& e) {
    follow(e);
    mHeld = false;
    if (onLetGo) onLetGo(mX, mY);
}

// ----------------------------------------------------------------------------- the block

SoundControlsBlock::SoundControlsBlock() {
    styleLabel(mHeading);
    styleLabel(mArpHeading);
    mArpHeading.setText("Arpeggiator: plays a held chord as a pattern", juce::dontSendNotification);
    styleLabel(mNoControls);
    mNoControls.setText("This instrument has no sound controls. Patches marked with controls in the instrument list have some.",
                        juce::dontSendNotification);
    styleLabel(mCaptureNote);
    for (auto* c : std::initializer_list<juce::Component*>{&mHeading, &mArpHeading, &mNoControls, &mArpOn, &mLatch, &mMode, &mRate,
                                                           &mOctaves, &mGate, &mModeLabel, &mRateLabel, &mOctavesLabel, &mGateLabel,
                                                           &mCapture, &mCaptureNote})
        addAndMakeVisible(*c);
    for (auto* l : {&mModeLabel, &mRateLabel, &mOctavesLabel, &mGateLabel}) styleLabel(*l);
    buildArpeggiatorChoices();
    mCapture.setTooltip("Turn this region's arpeggio into ordinary notes you can edit. The chords are kept as the take before it.");
    mCapture.onClick = [this] { if (onCapture) onCapture(); };
}

void SoundControlsBlock::buildArpeggiatorChoices() {
    for (size_t i = 0; i < modeChoices().size(); ++i) mMode.addItem(modeChoices()[i].second, static_cast<int>(i) + 1);
    for (size_t i = 0; i < rateChoices().size(); ++i) mRate.addItem(rateChoices()[i].second, static_cast<int>(i) + 1);
    for (int o = 1; o <= ArpLimits::kMaxOctaves; ++o) mOctaves.addItem(o == 1 ? "1 octave" : juce::String(o) + " octaves", o);
    for (size_t i = 0; i < gateChoices().size(); ++i) mGate.addItem(gateChoices()[i].second, static_cast<int>(i) + 1);
    mArpOn.onClick = [this] { reportArp(); };
    mLatch.onClick = [this] { reportArp(); };
    for (auto* combo : {&mMode, &mRate, &mOctaves, &mGate}) combo->onChange = [this] { reportArp(); };
    mLatch.setTooltip("Keep playing the last chord after you let go of the keys, until you play another.");
}

void SoundControlsBlock::reportArp() {
    if (!onArpeggiator) return;
    ArpeggiatorChange c;
    c.enabled = mArpOn.getToggleState();
    c.latch = mLatch.getToggleState();
    if (const int m = mMode.getSelectedId(); m >= 1 && m <= static_cast<int>(modeChoices().size())) c.mode = modeChoices()[static_cast<size_t>(m - 1)].first;
    if (const int r = mRate.getSelectedId(); r >= 1 && r <= static_cast<int>(rateChoices().size())) c.rate = rateChoices()[static_cast<size_t>(r - 1)].first;
    if (const int o = mOctaves.getSelectedId(); o >= 1) c.octaves = o;
    if (const int gid = mGate.getSelectedId(); gid >= 1 && gid <= static_cast<int>(gateChoices().size())) c.gate = gateChoices()[static_cast<size_t>(gid - 1)].first;
    onArpeggiator(c);
}

void SoundControlsBlock::show(const Track& track, const Region* region) {
    const auto& set = track.patchControls;
    const std::string identity = track.id + "|" + set.patchName + "|" + std::to_string(set.mapRevision) + "|" + std::to_string(set.controls.size());
    if (identity != mShownSet) { rebuildControls(track); mShownSet = identity; }
    showControlValues(track);
    showArpeggiator(track, region);
}

std::unique_ptr<SoundControlsBlock::ControlView> SoundControlsBlock::makeView(const PatchControl& control) {
    auto view = std::make_unique<ControlView>();
    view->id = control.id;
    view->kind = control.kind;
    styleLabel(view->name, juce::Justification::centred);
    styleLabel(view->status, juce::Justification::centredTop);
    view->name.setText(control.label, juce::dontSendNotification);
    view->name.setTooltip(control.purpose);
    if (control.kind == PatchControlKind::Toggle) {
        view->toggle = std::make_unique<juce::ToggleButton>(control.label);
        view->toggle->setTooltip(control.purpose);
        view->toggle->onClick = [this, id = control.id, t = view->toggle.get()] { if (onSwitch) onSwitch(id, t->getToggleState()); };
    } else if (control.kind == PatchControlKind::Pad) {
        view->pad = std::make_unique<ControlPad>();
        view->pad->setAxisNames(control.xLabel, control.yLabel);
        view->pad->setTooltip(control.purpose);
        wirePad(*view);
    } else {
        view->knob = std::make_unique<juce::Slider>(juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox);
        view->knob->setRange(0.0, 1.0);
        view->knob->setColour(juce::Slider::rotarySliderFillColourId, kAccent);
        view->knob->setTooltip(control.purpose);
        wireKnob(*view);
    }
    return view;
}

void SoundControlsBlock::wireKnob(ControlView& view) {
    auto* knob = view.knob.get();
    const std::string id = view.id;
    knob->onDragStart = [this, id] { mDragging = true; if (onGrab) onGrab(id); };
    knob->onValueChange = [this, id, knob] { if (mDragging && onMove) onMove(id, static_cast<float>(knob->getValue()), 0.5f); };
    knob->onDragEnd = [this, id, knob] { mDragging = false; if (onLetGo) onLetGo(id, static_cast<float>(knob->getValue()), 0.5f); };
}

void SoundControlsBlock::wirePad(ControlView& view) {
    const std::string id = view.id;
    view.pad->onGrab = [this, id] { mDragging = true; if (onGrab) onGrab(id); };
    view.pad->onMove = [this, id](float x, float y) { if (onMove) onMove(id, x, y); };
    view.pad->onLetGo = [this, id](float x, float y) { mDragging = false; if (onLetGo) onLetGo(id, x, y); };
}

void SoundControlsBlock::rebuildControls(const Track& track) {
    for (auto& v : mViews) {
        removeChildComponent(&v->name);
        removeChildComponent(&v->status);
    }
    mViews.clear();
    for (const auto& control : track.patchControls.controls) {
        auto view = makeView(control);
        addAndMakeVisible(view->name);
        addAndMakeVisible(view->status);
        if (view->knob) addAndMakeVisible(*view->knob);
        if (view->toggle) addAndMakeVisible(*view->toggle);
        if (view->pad) addAndMakeVisible(*view->pad);
        if (view->toggle) view->name.setVisible(false);   // a switch carries its own name
        mViews.push_back(std::move(view));
    }
    mHeading.setText(track.patchControls.controls.empty() ? "Sound controls"
                     : "Sound controls: " + juce::String(track.patchControls.patchName), juce::dontSendNotification);
    mNoControls.setVisible(track.patchControls.controls.empty());
    resized();
}

void SoundControlsBlock::showControlValues(const Track& track) {
    for (auto& view : mViews) {
        const auto* control = findPatchControl(track.patchControls, view->id);
        if (control == nullptr) continue;
        view->status.setText(patchControlStatusLine(track, *control), juce::dontSendNotification);
        if (mDragging) continue;   // the hand is on a control: do not move it under the hand
        if (view->knob) view->knob->setValue(control->value, juce::dontSendNotification);
        if (view->toggle) view->toggle->setToggleState(controlPosition(*control, 0) >= 0.5f, juce::dontSendNotification);
        if (view->pad) view->pad->setPosition(control->value, control->valueY);
    }
}

void SoundControlsBlock::showHeard(const std::string& controlId, float x, float y) {
    for (auto& view : mViews)
        if (view->id == controlId && view->pad) view->pad->setPosition(x, y);
    juce::ignoreUnused(x);
}

void SoundControlsBlock::showArpeggiator(const Track& track, const Region* region) {
    const auto& a = track.arpeggiator;
    mArpOn.setToggleState(a.enabled, juce::dontSendNotification);
    mLatch.setToggleState(a.latch, juce::dontSendNotification);
    for (size_t i = 0; i < modeChoices().size(); ++i) if (modeChoices()[i].first == a.mode) mMode.setSelectedId(static_cast<int>(i) + 1, juce::dontSendNotification);
    for (size_t i = 0; i < rateChoices().size(); ++i) if (rateChoices()[i].first == a.rate) mRate.setSelectedId(static_cast<int>(i) + 1, juce::dontSendNotification);
    mOctaves.setSelectedId(a.octaves, juce::dontSendNotification);
    int gateId = 0;
    for (size_t i = 0; i < gateChoices().size(); ++i) if (std::abs(gateChoices()[i].first - a.gate) < 1e-4f) gateId = static_cast<int>(i) + 1;
    if (gateId > 0) mGate.setSelectedId(gateId, juce::dontSendNotification);
    else mGate.setText("Custom (" + juce::String(juce::roundToInt(a.gate * 100.0f)) + "%)", juce::dontSendNotification);
    const bool canCapture = a.enabled && region != nullptr && region->type == RegionType::Midi && !regionIsCapturedArpeggio(*region);
    mCapture.setEnabled(canCapture);
    mCaptureNote.setText(canCapture ? "" : !a.enabled ? "Turn the arpeggiator on to capture its notes."
                         : region == nullptr ? "Select a region on this track to capture its arpeggio."
                         : "This region already plays a captured arpeggio.", juce::dontSendNotification);
    for (auto* c : std::initializer_list<juce::Component*>{&mMode, &mRate, &mOctaves, &mGate, &mLatch}) c->setEnabled(a.enabled);
}

int SoundControlsBlock::controlsHeight() const {
    int h = 0, knobsInRow = 0;
    const int perRow = std::max(1, getWidth() / kKnobW);
    for (const auto& v : mViews) {
        if (v->kind == PatchControlKind::Knob) {
            if (knobsInRow++ % perRow == 0) h += kKnobH + kNameH + kStatusH;
        } else {
            h += (v->kind == PatchControlKind::Pad ? kNameH + kPadH : kRowH) + kStatusH;
        }
    }
    return mViews.empty() ? 2 * kNameH + 6 : h;
}

int SoundControlsBlock::preferredHeight() const {
    // heading + controls + gap + arpeggiator (heading, on/latch, 4 labelled choices, capture + note)
    return kNameH + 4 + controlsHeight() + 10 + kNameH + 4 + kRowH + 4 * (kRowH + 2) + kRowH + kStatusH;
}

const SoundControlsBlock::ControlView* SoundControlsBlock::viewFor(const std::string& id) const {
    for (const auto& v : mViews) if (v->id == id) return v.get();
    return nullptr;
}

void SoundControlsBlock::resized() {
    auto area = getLocalBounds();
    mHeading.setBounds(area.removeFromTop(kNameH));
    area.removeFromTop(4);
    if (mViews.empty()) mNoControls.setBounds(area.removeFromTop(2 * kNameH + 6));
    layoutControls(area);
    area.removeFromTop(10);
    layoutArpeggiator(area);
}

void SoundControlsBlock::layoutControls(juce::Rectangle<int>& area) {
    const int perRow = std::max(1, area.getWidth() / kKnobW);
    juce::Rectangle<int> knobRow;
    int inRow = 0;
    for (auto& v : mViews) {
        if (v->kind == PatchControlKind::Knob) {   // knobs share rows, as many as fit
            if (inRow++ % perRow == 0) knobRow = area.removeFromTop(kKnobH + kNameH + kStatusH);
            auto cell = knobRow.removeFromLeft(area.getWidth() / perRow);
            v->knob->setBounds(cell.removeFromTop(kKnobH));
            v->name.setBounds(cell.removeFromTop(kNameH));
            v->status.setBounds(cell);
            continue;
        }
        if (v->pad) {
            v->name.setBounds(area.removeFromTop(kNameH));
            v->pad->setBounds(area.removeFromTop(kPadH).withSizeKeepingCentre(std::min(area.getWidth(), kPadH * 3 / 2), kPadH));
        }
        if (v->toggle) v->toggle->setBounds(area.removeFromTop(kRowH));
        v->status.setBounds(area.removeFromTop(kStatusH));
    }
}

void SoundControlsBlock::layoutArpeggiator(juce::Rectangle<int>& area) {
    mArpHeading.setBounds(area.removeFromTop(kNameH));
    area.removeFromTop(4);
    auto onRow = area.removeFromTop(kRowH);
    mArpOn.setBounds(onRow.removeFromLeft(onRow.getWidth() / 2));
    mLatch.setBounds(onRow);
    for (auto [label, combo] : {std::pair{&mModeLabel, &mMode}, std::pair{&mRateLabel, &mRate},
                                std::pair{&mOctavesLabel, &mOctaves}, std::pair{&mGateLabel, &mGate}}) {
        auto row = area.removeFromTop(kRowH);
        label->setBounds(row.removeFromLeft(62));
        combo->setBounds(row);
        area.removeFromTop(2);
    }
    mCapture.setBounds(area.removeFromTop(kRowH));
    mCaptureNote.setBounds(area.removeFromTop(kStatusH));
}

void SoundControlsBlock::paint(juce::Graphics& g) {
    g.setColour(juce::Colours::white.withAlpha(0.08f));
    g.drawHorizontalLine(0, 0.0f, static_cast<float>(getWidth()));
}

bool SoundControlsBlock::keyPressed(const juce::KeyPress& key) {
    // Keys a knob does not use come up to here; Escape mid-drag puts the sound back.
    return key == juce::KeyPress::escapeKey && onEscape && onEscape();
}

juce::Slider* SoundControlsBlock::knobForTest(const std::string& id) { auto* v = viewFor(id); return v ? v->knob.get() : nullptr; }
juce::ToggleButton* SoundControlsBlock::switchForTest(const std::string& id) { auto* v = viewFor(id); return v ? v->toggle.get() : nullptr; }
ControlPad* SoundControlsBlock::padForTest(const std::string& id) { auto* v = viewFor(id); return v ? v->pad.get() : nullptr; }
juce::String SoundControlsBlock::statusForTest(const std::string& id) const { auto* v = viewFor(id); return v ? v->status.getText() : juce::String(); }

} // namespace MusiqueBox
