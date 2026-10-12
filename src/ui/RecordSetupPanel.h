/**
 * RecordSetupPanel -- the Recording Setup & Tuner window (F57 s1, C01/C04).
 *
 * WHAT A PERSON SEES, IN ONE PLACE: the audio device, every track that can
 * record with its Arm switch, its input (mono or a stereo pair), its Monitor
 * switch and a live level with a word ("signal", "quiet", "input missing");
 * where the take will start after the count-in; a feedback warning only when
 * the route can howl; and a tuner for any input.
 *
 * HOW IT FITS: the panel computes nothing about recording itself. Ten times a
 * second it asks `describe` for a RecordSetup (the same function the agent's
 * get_record_setup uses) and draws it. Its switches call back into
 * MainComponent, which runs the same commands the track header and the agent
 * run (ArmTrackCommand, SetTrackMonitorCommand, SetTrackInputWidthCommand),
 * so everything is undoable and nothing has a private path. The tuner reads
 * the engine's lock-free TunerTap and calls readTuner(), the one function the
 * agent's get_tuner_reading uses too.
 *
 * Opening the panel never arms, monitors or records anything. The tuner listens
 * only while this window is open, and stops when it closes.
 */
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <engine/AudioEngine.h>
#include <state/RecordSetup.h>
#include <engine/Tuner.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace MusiqueBox {

class RecordSetupPanel : public juce::Component, private juce::Timer {
public:
    struct Callbacks {
        std::function<RecordSetup()> describe;
        std::function<void(const std::string& trackId, bool armed)> setArmed;
        std::function<void(const std::string& trackId, bool monitor)> setMonitor;
        std::function<void(const std::string& trackId, int channels)> setWidth;
        std::function<void(const std::string& trackId, int midiChannel)> setMidiChannel;   // 0 = any
    };

    RecordSetupPanel(AudioEngine& engine, Callbacks callbacks);
    ~RecordSetupPanel() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    /** One refresh, as the timer would do it. Tests call this directly. */
    void refreshNow();
    const RecordSetup& getLastSetup() const { return mSetup; }
    const TunerReading& getLastTunerReading() const { return mTuner; }
    /** True when the tuner's last refresh found no new audio from the device. */
    bool tunerAudioStalled() const { return mTunerStalled; }
    /** Points the tuner at input `channel` (0-based), or -1 for off. */
    void setTunerChannel(int channel);

private:
    struct Row {
        std::string trackId;
        bool isAudio{false};
        std::unique_ptr<juce::ToggleButton> arm;
        std::unique_ptr<juce::ToggleButton> monitor;
        std::unique_ptr<juce::ComboBox> width;
    };

    void timerCallback() override { refreshNow(); }
    bool rowsMatch() const;
    void rebuildRows();
    void addRowControls(Row& row, const RecordSetupTrack& track);
    void addMidiChannelControl(Row& row, const std::string& trackId);
    void updateRowControls();
    void buildTunerControls();
    void refillTunerInputs();
    void refreshTuner();
    void paintDevice(juce::Graphics& g, juce::Rectangle<int>& area) const;
    void paintMessages(juce::Graphics& g, juce::Rectangle<int>& area) const;
    void paintRows(juce::Graphics& g) const;
    void paintRowLevel(juce::Graphics& g, const RecordSetupTrack& track, juce::Rectangle<int> box) const;
    void paintTuner(juce::Graphics& g) const;
    void paintTunerNeedle(juce::Graphics& g, juce::Rectangle<int> box) const;

    AudioEngine& mEngine;
    Callbacks mCallbacks;
    RecordSetup mSetup;
    std::vector<Row> mRows;
    juce::Rectangle<int> mRowsArea, mTunerArea;

    juce::ComboBox mTunerInput;
    juce::TextButton mReferenceDown{"-"}, mReferenceUp{"+"};
    TunerReading mTuner;
    bool mTunerStalled{false};
    uint64_t mTunerLastTotal{0};
    int mTunerInputsListed{-1};
};

} // namespace MusiqueBox
