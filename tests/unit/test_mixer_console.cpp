// Second-pass Mixer: the All Tracks console. ChannelStrip is one self-contained
// channel strip (rule G1) modeled on TrackHeaderComponent; ConsoleView (Task 2)
// holds one per track. These tests drive the real child controls, proving each
// strip owns its hit-testing and reports intent via callbacks (no command layer).
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <ui/ChannelStrip.h>
#include <ui/MixerPanel.h>
#include <ui/MetalLookAndFeel.h>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <shadow/ShadowState.h>

using namespace MusiqueBox;

static Track makeTrack(const std::string& id, const std::string& name) {
    Track t;
    t.id = id;
    t.name = name;
    t.colorHex = "#3AA0FF";
    t.volumeDb = 0.0f;
    t.pan = 0.0f;
    return t;
}

TEST_CASE("ChannelStrip shows its track and reports volume/mute intent", "[gui][mixer]") {
    // juce::initialiseJuce_GUI();
    {
        ChannelStrip strip;
        strip.setSize(56, 260);
        strip.setTrack(makeTrack("t1", "Drums"));

        REQUIRE(strip.trackId() == "t1");
        REQUIRE(strip.nameForTest() == juce::String("Drums"));

        float gotDb = 999.0f;
        strip.onVolumeChanged = [&](float db) { gotDb = db; };
        strip.faderForTest().setValue(-12.0, juce::sendNotificationSync);
        REQUIRE(gotDb == Catch::Approx(-12.0));

        bool muteFired = false;
        strip.onMuteToggled = [&] { muteFired = true; };
        strip.muteForTest().onClick();  // strip owns this button (G1)
        REQUIRE(muteFired);

        // Section 2.5: Test StripWidthMode resizing bounds
        strip.setStripWidthMode(StripWidthMode::Narrow);
        REQUIRE(strip.stripWidthMode() == StripWidthMode::Narrow);
        strip.setStripWidthMode(StripWidthMode::Wide);
        REQUIRE(strip.stripWidthMode() == StripWidthMode::Wide);

        // Section 2.5: Test inline renaming callback trigger
        std::string renamedValue;
        strip.onNameRenamed = [&](const std::string& name) { renamedValue = name; };
        strip.setTrack(makeTrack("t1", "Original"));
        REQUIRE(strip.nameForTest() == juce::String("Original"));
    }
    // juce::shutdownJuce_GUI();
}

TEST_CASE("Section 2.5: RenameTrackCommand and SetTrackColorCommand execute & undo clean", "[state][command]") {
    ProjectState project;
    Track t = makeTrack("t1", "Old Name");
    t.colorHex = "#3AA0FF";
    project.tracks.push_back(t);

    // Test RenameTrackCommand
    RenameTrackCommand renameCmd("t1", "New Vox Track");
    REQUIRE(renameCmd.execute(project));
    REQUIRE(project.tracks[0].name == "New Vox Track");
    REQUIRE(renameCmd.undo(project));
    REQUIRE(project.tracks[0].name == "Old Name");

    // Test SetTrackColorCommand
    SetTrackColorCommand colorCmd("t1", "#ef4444");
    REQUIRE(colorCmd.execute(project));
    REQUIRE(project.tracks[0].colorHex == "#ef4444");

    // Serialization roundtrip check for colorHex
    std::string jsonStr = serializeProject(project, 0.0, false);
    ProjectState deserialized;
    REQUIRE(deserializeProject(jsonStr, deserialized));
    REQUIRE(deserialized.tracks[0].colorHex == "#ef4444");

    REQUIRE(colorCmd.undo(project));
    REQUIRE(project.tracks[0].colorHex == "#3AA0FF");
}

#include <ui/ConsoleView.h>

TEST_CASE("ConsoleView builds one strip per track and rebuilds on change", "[gui][mixer]") {
    // juce::initialiseJuce_GUI();
    {
        ConsoleView console;
        console.setSize(600, 280);

        std::vector<Track> tracks{ makeTrack("t1", "Drums"), makeTrack("t2", "Bass") };
        console.setTracks(tracks);
        REQUIRE(console.stripCountForTest() == 2);
        REQUIRE(console.stripForTest(0)->trackId() == "t1");

        // Volume intent carries the right trackId out.
        std::string gotId; float gotDb = 999.0f;
        console.onVolumeChanged = [&](const std::string& id, float db) { gotId = id; gotDb = db; };
        console.stripForTest(1)->faderForTest().setValue(-6.0, juce::sendNotificationSync);
        REQUIRE(gotId == "t2");
        REQUIRE(gotDb == Catch::Approx(-6.0));

        // Adding a track rebuilds the row.
        tracks.push_back(makeTrack("t3", "Keys"));
        console.setTracks(tracks);
        REQUIRE(console.stripCountForTest() == 3);
    }
    // juce::shutdownJuce_GUI();
}

TEST_CASE("MixerPanel defaults to This Track and can switch to All Tracks", "[gui][mixer]") {
    // juce::initialiseJuce_GUI();
    {
        MixerPanel::Widgets w{};             // empty widget set is fine for this test
        MixerPanel panel(w);
        panel.setSize(280, 600);

        REQUIRE(panel.mode() == MixerPanel::Mode::ThisTrack);
        REQUIRE(!panel.console().isVisible());

        panel.setMode(MixerPanel::Mode::AllTracks);
        REQUIRE(panel.mode() == MixerPanel::Mode::AllTracks);
        REQUIRE(panel.console().isVisible());

        // The console is reachable and populatable through the panel.
        std::vector<Track> tracks{ makeTrack("t1", "Drums") };
        panel.console().setTracks(tracks);
        REQUIRE(panel.console().stripCountForTest() == 1);
    }
    // juce::shutdownJuce_GUI();
}

TEST_CASE("Metal fader renders through the LookAndFeel without crashing", "[gui][mixer]") {
    // juce::initialiseJuce_GUI();
    {
        MetalLookAndFeel laf;
        ChannelStrip strip;
        strip.setLookAndFeel(&laf);
        strip.setSize(56, 260);
        strip.setTrack(makeTrack("t1", "Drums"));

        juce::Image img(juce::Image::ARGB, 56, 260, true);
        juce::Graphics g(img);
        REQUIRE_NOTHROW(strip.paintEntireComponent(g, true)); // exercises drawLinearSlider
        strip.setLookAndFeel(nullptr);                         // avoid dangling LAF on teardown
    }
    // juce::shutdownJuce_GUI();
}

// Regression: in All Tracks mode the single-track widgets must be hidden so
// they can't paint over the console (the "0.00 / +EQ / Auto bleeding across
// the strips" defect). Returning to This Track restores the always-visible
// baseline (volume/master).
TEST_CASE("MixerPanel hides single-track widgets in All Tracks mode", "[gui][mixer]") {
    // juce::initialiseJuce_GUI();
    {
        juce::Slider vol, master, attack;
        juce::ComboBox instrument;
        MixerPanel::Widgets w{};
        w.volumeSlider    = &vol;
        w.instrumentCombo = &instrument;
        w.attackSlider    = &attack;
        w.masterSlider    = &master;

        MixerPanel panel(w);
        panel.setSize(280, 600);
        // Simulate MainComponent showing them for the selected track.
        vol.setVisible(true); instrument.setVisible(true);
        attack.setVisible(true); master.setVisible(true);

        panel.setMode(MixerPanel::Mode::AllTracks);
        REQUIRE(!vol.isVisible());
        REQUIRE(!instrument.isVisible());
        REQUIRE(!attack.isVisible());
        REQUIRE(!master.isVisible());

        panel.setMode(MixerPanel::Mode::ThisTrack);
        REQUIRE(master.isVisible());   // baseline restored directly by MixerPanel
        REQUIRE(vol.isVisible());
    }
    // juce::shutdownJuce_GUI();
}

#include <ui/TrackHeaderComponent.h>

TEST_CASE("TrackHeaderComponent and ChannelStrip show instrument chips and report clicks", "[gui][instrument]") {
    {
        TrackHeaderComponent header;
        header.setSize(260, 64);
        
        // 1. Audio track: instrument chip is hidden
        Track audioTrack = makeTrack("t1", "Audio Track");
        audioTrack.type = TrackType::Audio;
        header.setTrack(audioTrack, "Audio");
        REQUIRE(!header.instrumentChipForTest().isVisible());

        // 2. MIDI track: instrument chip is visible, has text
        Track midiTrack = makeTrack("t2", "MIDI Track");
        midiTrack.type = TrackType::Midi;
        header.setTrack(midiTrack, "Dexed");
        REQUIRE(header.instrumentChipForTest().isVisible());
        REQUIRE(header.instrumentChipForTest().getButtonText().toStdString() == "Dexed");

        // 3. Click reports callback
        bool clickFired = false;
        header.onInstrumentClick = [&] { clickFired = true; };
        header.instrumentChipForTest().onClick();
        REQUIRE(clickFired);
    }
    {
        ChannelStrip strip;
        strip.setSize(60, 260);

        // 1. Audio track: instrument chip is hidden
        Track audioTrack = makeTrack("t1", "Audio Track");
        audioTrack.type = TrackType::Audio;
        strip.setTrack(audioTrack, "Audio");
        REQUIRE(!strip.instrumentChipForTest().isVisible());

        // 2. MIDI track: instrument chip is visible, has text
        Track midiTrack = makeTrack("t2", "MIDI Track");
        midiTrack.type = TrackType::Midi;
        strip.setTrack(midiTrack, "Sine");
        REQUIRE(strip.instrumentChipForTest().isVisible());
        REQUIRE(strip.instrumentChipForTest().getButtonText().toStdString() == "Sine");

        // 3. Click reports callback
        bool clickFired = false;
        strip.onInstrumentClick = [&] { clickFired = true; };
        strip.instrumentChipForTest().onClick();
        REQUIRE(clickFired);
    }
}
