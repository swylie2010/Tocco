/**
 * RecordSetupPanel.cpp -- drawing and wiring for the Recording Setup & Tuner
 * window. See RecordSetupPanel.h for what it shows and why it owns no logic.
 */
#include "RecordSetupPanel.h"

#include <cmath>

namespace MusiqueBox {

namespace {

// Colours measured against the panel background with the WCAG formula on
// 2026-10-05: text 13.31:1, dim text 7.86:1, amber 9.85:1, green 7.10:1 --
// all above the 4.5:1 floor. Re-measure if any of these change.
const juce::Colour kBg(0xff1f212a);
const juce::Colour kText(0xffe8eaed);
const juce::Colour kDim(0xffb0b6bf);
const juce::Colour kAmber(0xffffc04d);
const juce::Colour kSignal(0xff5cc16a);
const juce::Colour kTrough(0xff3a3e4a);

constexpr int kMargin = 16;
constexpr int kRowH = 44;
constexpr int kTunerH = 210;
constexpr int kArmX = 16, kArmW = 84;
constexpr int kNameX = 108, kNameW = 230;
constexpr int kWidthX = 346, kWidthW = 130;
constexpr int kMonitorX = 486, kMonitorW = 110;
constexpr int kLevelX = 604;

juce::Font bodyFont() { return juce::Font(juce::FontOptions(16.0f)); }

} // namespace

RecordSetupPanel::RecordSetupPanel(AudioEngine& engine, Callbacks callbacks)
    : mEngine(engine), mCallbacks(std::move(callbacks)) {
    buildTunerControls();
    setSize(800, 620);
    refreshNow();
    startTimerHz(10);
}

RecordSetupPanel::~RecordSetupPanel() {
    stopTimer();
    // The tuner listens only while this window is open.
    mEngine.setTunerInput(-1);
}

void RecordSetupPanel::refreshNow() {
    if (mCallbacks.describe) mSetup = mCallbacks.describe();
    if (!rowsMatch()) rebuildRows();
    updateRowControls();
    refillTunerInputs();
    refreshTuner();
    repaint();
}

bool RecordSetupPanel::rowsMatch() const {
    if (mRows.size() != mSetup.tracks.size()) return false;
    for (size_t i = 0; i < mRows.size(); ++i) {
        if (mRows[i].trackId != mSetup.tracks[i].trackId || mRows[i].isAudio != mSetup.tracks[i].isAudio) return false;
    }
    return true;
}

void RecordSetupPanel::rebuildRows() {
    mRows.clear();
    for (const auto& track : mSetup.tracks) {
        Row row;
        row.trackId = track.trackId;
        row.isAudio = track.isAudio;
        addRowControls(row, track);
        mRows.push_back(std::move(row));
    }
    resized();
}

void RecordSetupPanel::addRowControls(Row& row, const RecordSetupTrack& track) {
    const std::string id = track.trackId;
    row.arm = std::make_unique<juce::ToggleButton>("Arm");
    row.arm->onClick = [this, id, b = row.arm.get()] { if (mCallbacks.setArmed) mCallbacks.setArmed(id, b->getToggleState()); };
    addAndMakeVisible(*row.arm);
    if (!track.isAudio) { addMidiChannelControl(row, id); return; }   // MIDI is always heard through its instrument
    row.monitor = std::make_unique<juce::ToggleButton>("Monitor");
    row.monitor->setTooltip("Hear this input through the speakers or headphones while it is armed.");
    row.monitor->onClick = [this, id, b = row.monitor.get()] { if (mCallbacks.setMonitor) mCallbacks.setMonitor(id, b->getToggleState()); };
    addAndMakeVisible(*row.monitor);
    row.width = std::make_unique<juce::ComboBox>();
    row.width->addItem("Mono", 1);
    row.width->addItem("Stereo pair", 2);
    row.width->onChange = [this, id, c = row.width.get()] { if (mCallbacks.setWidth) mCallbacks.setWidth(id, c->getSelectedId()); };
    addAndMakeVisible(*row.width);
}

void RecordSetupPanel::addMidiChannelControl(Row& row, const std::string& id) {
    // Same column as an audio track's Mono/Stereo: the one input choice per row.
    row.width = std::make_unique<juce::ComboBox>();
    row.width->setTooltip("Which MIDI channel this track records and plays from.");
    row.width->addItem("Any channel", 1);
    for (int ch = 1; ch <= 16; ++ch) row.width->addItem("Channel " + juce::String(ch), ch + 1);
    row.width->onChange = [this, id, c = row.width.get()] { if (mCallbacks.setMidiChannel) mCallbacks.setMidiChannel(id, c->getSelectedId() - 1); };
    addAndMakeVisible(*row.width);
}

void RecordSetupPanel::updateRowControls() {
    for (size_t i = 0; i < mRows.size() && i < mSetup.tracks.size(); ++i) {
        const auto& t = mSetup.tracks[i];
        mRows[i].arm->setToggleState(t.armed, juce::dontSendNotification);
        if (mRows[i].monitor) mRows[i].monitor->setToggleState(t.monitored, juce::dontSendNotification);
        if (mRows[i].width) mRows[i].width->setSelectedId(t.isAudio ? t.inputWidth : t.midiChannel + 1, juce::dontSendNotification);
    }
}

void RecordSetupPanel::buildTunerControls() {
    mTunerInput.setTooltip("Which input the tuner listens to.");
    mTunerInput.onChange = [this] { setTunerChannel(mTunerInput.getSelectedId() - 2); };
    addAndMakeVisible(mTunerInput);
    mReferenceDown.setTooltip("Lower the A4 reference by 1 Hz");
    mReferenceUp.setTooltip("Raise the A4 reference by 1 Hz");
    mReferenceDown.onClick = [this] { mEngine.setTunerReferenceHz(mEngine.getTunerReferenceHz() - 1.0); repaint(); };
    mReferenceUp.onClick = [this] { mEngine.setTunerReferenceHz(mEngine.getTunerReferenceHz() + 1.0); repaint(); };
    addAndMakeVisible(mReferenceDown);
    addAndMakeVisible(mReferenceUp);
}

void RecordSetupPanel::refillTunerInputs() {
    // Rebuilt only when the number of inputs changes, so an open list is not
    // yanked out from under the mouse ten times a second.
    if (mTunerInputsListed == mSetup.device.inputCount) return;
    mTunerInputsListed = mSetup.device.inputCount;
    mTunerInput.clear(juce::dontSendNotification);
    mTunerInput.addItem("Tuner off", 1);
    for (int ch = 0; ch < mSetup.device.inputCount; ++ch) mTunerInput.addItem("Input " + juce::String(ch + 1), ch + 2);
    const int current = mEngine.getTunerInput();
    mTunerInput.setSelectedId(current >= 0 && current < mSetup.device.inputCount ? current + 2 : 1, juce::dontSendNotification);
}

void RecordSetupPanel::setTunerChannel(int channel) {
    mEngine.setTunerInput(channel);
    mTunerLastTotal = mEngine.tunerTap().totalWritten();
    mTuner = TunerReading{};
    mTunerInput.setSelectedId(channel >= 0 ? channel + 2 : 1, juce::dontSendNotification);
}

void RecordSetupPanel::refreshTuner() {
    mTuner.referenceHz = mEngine.getTunerReferenceHz();
    if (mEngine.getTunerInput() < 0) { mTuner = TunerReading{}; mTunerStalled = false; return; }
    const uint64_t total = mEngine.tunerTap().totalWritten();
    // No new samples since the last tick: the device has stopped sending, and
    // the last reading would describe the past. Say so instead of freezing it.
    mTunerStalled = total == mTunerLastTotal;
    mTunerLastTotal = total;
    std::vector<float> window;
    if (mTunerStalled || !mEngine.tunerTap().readNewest(window, 0)) return;
    mTuner = readTuner(window.data(), static_cast<int>(window.size()), mEngine.getSampleRate(), mEngine.getTunerReferenceHz());
}

void RecordSetupPanel::resized() {
    const int rowsTop = 150;
    mRowsArea = { 0, rowsTop, getWidth(), static_cast<int>(mRows.size()) * kRowH };
    for (size_t i = 0; i < mRows.size(); ++i) {
        const int y = rowsTop + static_cast<int>(i) * kRowH + 8;
        mRows[i].arm->setBounds(kArmX, y, kArmW, 28);
        if (mRows[i].width) mRows[i].width->setBounds(kWidthX, y, kWidthW, 28);
        if (mRows[i].monitor) mRows[i].monitor->setBounds(kMonitorX, y, kMonitorW, 28);
    }
    mTunerArea = { 0, getHeight() - kTunerH, getWidth(), kTunerH };
    mTunerInput.setBounds(kMargin + 70, mTunerArea.getY() + 10, 150, 28);
    mReferenceDown.setBounds(getWidth() - kMargin - 96, mTunerArea.getY() + 10, 40, 28);
    mReferenceUp.setBounds(getWidth() - kMargin - 44, mTunerArea.getY() + 10, 40, 28);
}

void RecordSetupPanel::paint(juce::Graphics& g) {
    g.fillAll(kBg);
    auto area = getLocalBounds().reduced(kMargin, 10);
    paintDevice(g, area);
    paintMessages(g, area);
    paintRows(g);
    paintTuner(g);
}

void RecordSetupPanel::paintDevice(juce::Graphics& g, juce::Rectangle<int>& area) const {
    const auto& d = mSetup.device;
    g.setFont(bodyFont());
    g.setColour(kText);
    if (!d.deviceOpen) {
        g.setColour(kAmber);
        g.drawText("No audio device is open. Options > Audio Settings chooses one.", area.removeFromTop(24), juce::Justification::centredLeft);
        return;
    }
    g.drawText("Recording from: " + juce::String::fromUTF8(d.inputDeviceName.c_str()), area.removeFromTop(24), juce::Justification::centredLeft);
    g.drawText("Listening on: " + juce::String::fromUTF8(d.outputDeviceName.c_str()), area.removeFromTop(24), juce::Justification::centredLeft);
    g.setColour(kDim);
    g.drawText(juce::String(d.inputCount) + " input(s) on   |   " + juce::String(d.sampleRate / 1000.0, 1) + " kHz   |   "
                   + juce::String(d.blockSize) + "-sample blocks", area.removeFromTop(24), juce::Justification::centredLeft);
}

void RecordSetupPanel::paintMessages(juce::Graphics& g, juce::Rectangle<int>& area) const {
    g.setFont(bodyFont());
    g.setColour(kText);
    g.drawFittedText(juce::String::fromUTF8(mSetup.startPlan.c_str()), area.removeFromTop(24), juce::Justification::centredLeft, 1);
    // Above the rows, under the tuner: the warning and the refusal never move
    // the rows, so a switch is never under the mouse one moment and gone the next.
    g.setColour(kAmber);
    const std::string note = !mSetup.feedbackWarning.empty() ? mSetup.feedbackWarning : mSetup.refusal;
    g.drawFittedText(juce::String::fromUTF8(note.c_str()), area.removeFromTop(40), juce::Justification::topLeft, 2);
}

void RecordSetupPanel::paintRows(juce::Graphics& g) const {
    g.setFont(bodyFont());
    for (size_t i = 0; i < mSetup.tracks.size(); ++i) {
        const auto& t = mSetup.tracks[i];
        const int y = mRowsArea.getY() + static_cast<int>(i) * kRowH;
        g.setColour(kText);
        g.drawText(juce::String::fromUTF8(t.trackName.c_str()), kNameX, y + 2, kNameW, 20, juce::Justification::centredLeft);
        g.setColour(kDim);
        g.drawText(juce::String(t.inputLabel), kNameX, y + 22, kNameW, 20, juce::Justification::centredLeft);
        if (t.isAudio) paintRowLevel(g, t, { kLevelX, y + 6, getWidth() - kLevelX - kMargin, 32 });
    }
}

void RecordSetupPanel::paintRowLevel(juce::Graphics& g, const RecordSetupTrack& track, juce::Rectangle<int> box) const {
    auto bar = box.removeFromTop(10);
    g.setColour(kTrough);
    g.fillRect(bar);
    if (track.level > 0.0f) {
        // Drawn in decibels from -60 so a quiet singer still moves the bar.
        const float db = juce::Decibels::gainToDecibels(track.level, -60.0f);
        g.setColour(kSignal);
        g.fillRect(bar.withWidth(static_cast<int>(bar.getWidth() * (db + 60.0f) / 60.0f)));
    }
    g.setColour(track.activity == "input missing" ? kAmber : kDim);
    g.drawText(juce::String(track.activity), box, juce::Justification::centredLeft);
}

void RecordSetupPanel::paintTuner(juce::Graphics& g) const {
    auto area = mTunerArea.reduced(kMargin, 10);
    g.setColour(kTrough);
    g.drawHorizontalLine(mTunerArea.getY(), static_cast<float>(kMargin), static_cast<float>(getWidth() - kMargin));
    g.setFont(bodyFont());
    g.setColour(kText);
    auto top = area.removeFromTop(28);
    g.drawText("Tuner", top.removeFromLeft(70), juce::Justification::centredLeft);
    g.drawText("A4 = " + juce::String(mTuner.referenceHz, 0) + " Hz", top.withTrimmedRight(100).removeFromRight(130), juce::Justification::centredRight);
    area.removeFromTop(8);
    const juce::String headline = mEngine.getTunerInput() < 0 ? "Choose an input to tune"
                                : mTunerStalled ? "No audio arriving from the device"
                                                : juce::String(describeTunerReading(mTuner));
    g.setFont(juce::Font(juce::FontOptions(30.0f, juce::Font::bold)));
    g.setColour(std::abs(mTuner.cents) <= kTunerInTuneCents && mTuner.state == TunerReading::State::Pitch ? kSignal : kText);
    g.drawText(headline, area.removeFromTop(44), juce::Justification::centred);
    paintTunerNeedle(g, area.removeFromTop(40).reduced(60, 6));
    g.setFont(bodyFont());
    g.setColour(kDim);
    g.drawText("Pitch confidence " + juce::String(juce::roundToInt(mTuner.confidence * 100.0f)) + "%   |   level "
                   + juce::String(juce::Decibels::gainToDecibels(mTuner.level, -90.0f), 0) + " dB",
               area.removeFromTop(26), juce::Justification::centred);
}

void RecordSetupPanel::paintTunerNeedle(juce::Graphics& g, juce::Rectangle<int> box) const {
    g.setColour(kTrough);
    g.fillRect(box.withSizeKeepingCentre(box.getWidth(), 6));
    g.setColour(kDim);
    g.fillRect(box.getCentreX() - 1, box.getY(), 2, box.getHeight());   // the in-tune mark
    if (mTuner.state != TunerReading::State::Pitch || mTunerStalled) return;
    // The scale runs -50..+50 cents: a half-step either way is the next note.
    const float x = box.getCentreX() + static_cast<float>(std::clamp(mTuner.cents, -50.0, 50.0) / 50.0) * box.getWidth() * 0.5f;
    g.setColour(std::abs(mTuner.cents) <= kTunerInTuneCents ? kSignal : kAmber);
    g.fillRect(juce::Rectangle<float>(x - 3.0f, static_cast<float>(box.getY()), 6.0f, static_cast<float>(box.getHeight())));
}

} // namespace MusiqueBox
