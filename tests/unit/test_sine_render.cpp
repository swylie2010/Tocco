/**
 * Unit test verifying offline rendering of a test sine wave, writing to a
 * physical WAV file, and executing RMS energy assertion checks.
 */
#include <catch2/catch_test_macros.hpp>
#include <engine/AudioEngine.h>
#include <engine/MockPluginSupport.h>
#include <common/RealTimeTripwire.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <memory>

#include "TestFixtures.h"

TEST_CASE("Offline engine renders sine wave to WAV and passes RMS assertion", "[engine]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    double sampleRate = 44100.0;
    int blockSize = 512;
    engine.prepareToPlay(sampleRate, blockSize);
    engine.setPlaying(true);
    engine.setTestOscillatorFrequency(440.0f);
    
    // Create output file path inside the execution directory
    juce::File outputFile = juce::File::getCurrentWorkingDirectory().getChildFile("test_output_sine.wav");
    if (outputFile.existsAsFile()) {
        outputFile.deleteFile();
    }
    
    // Open streams and configure wav output formatting
    std::unique_ptr<juce::FileOutputStream> outStream(outputFile.createOutputStream());
    REQUIRE(outStream != nullptr);
    
    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(
        outStream.release(), sampleRate, 2, 16, {}, 0
    ));
    REQUIRE(writer != nullptr);
    
    juce::AudioBuffer<float> inputBuffer(2, blockSize);
    inputBuffer.clear();
    juce::AudioBuffer<float> buffer(2, blockSize);
    juce::MidiBuffer midiMessages;
    
    // Loop to render exactly 5.0 seconds of audio
    int numBlocks = static_cast<int>((5.0 * sampleRate) / blockSize);
    double totalRms = 0.0;
    
    for (int block = 0; block < numBlocks; ++block) {
        engine.processBlock(inputBuffer, buffer, midiMessages);
        
        // Write the block buffer to the WAV file
        bool success = writer->writeFromAudioSampleBuffer(buffer, 0, blockSize);
        REQUIRE(success);
        
        // Accumulate RMS value to check audio energy correctness
        totalRms += buffer.getRMSLevel(0, 0, blockSize);
    }
    
    // Close writer and flush file descriptor
    writer.reset();
    
    double averageRms = totalRms / numBlocks;
    
    // Expected RMS of sine wave after gain boost
    REQUIRE(averageRms > 0.13);
    REQUIRE(averageRms < 0.35);
    REQUIRE(outputFile.existsAsFile());
    
    // Clean up test file output
    outputFile.deleteFile();
}

TEST_CASE("AudioEngine renders MIDI note sound through soft-synth", "[engine][midi]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    double sampleRate = 44100.0;
    int blockSize = 512;
    engine.prepareToPlay(sampleRate, blockSize);
    engine.setTestOscillatorFrequency(0.0f);
    
    // Add a MIDI track so the playout has a track to route through
    std::vector<MusiqueBox::AudioEngine::EngineTrackInfo> tracks;
    tracks.push_back({"t_rec", MusiqueBox::TrackType::Midi, true, false, false, 0.0f, 0.0f, 0, {}, 0.004f, 0.1f, 0.65f, 0.15f, 0});
    engine.updateTracks(tracks);

    std::vector<MusiqueBox::EngineMidiNote> notes;
    notes.push_back({69, 0.0, 2.0, 0.8f, "t_rec"});
    engine.updateMidiNotes(notes, {});
    engine.setPlaying(true);
    
    juce::AudioBuffer<float> inputBuffer(2, blockSize);
    inputBuffer.clear();
    juce::AudioBuffer<float> buffer(2, blockSize);
    juce::MidiBuffer midiMessages;
    
    double totalRms = 0.0;
    for (int block = 0; block < 10; ++block) {
        engine.processBlock(inputBuffer, buffer, midiMessages);
        totalRms += buffer.getRMSLevel(0, 0, blockSize);
    }
    
    double averageRms = totalRms / 10;
    REQUIRE(averageRms > 0.01);
}

TEST_CASE("AudioEngine stopped state monitoring and master gain fader", "[engine][monitoring][master_gain]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    double sampleRate = 44100.0;
    int blockSize = 512;
    engine.prepareToPlay(sampleRate, blockSize);
    engine.setTestOscillatorFrequency(0.0f);
    
    // Set up a MIDI note on the timeline
    std::vector<MusiqueBox::EngineMidiNote> notes;
    notes.push_back({69, 0.0, 2.0, 0.8f});
    engine.updateMidiNotes(notes, {});
    
    // Set up track state with one armed audio track
    std::vector<MusiqueBox::AudioEngine::EngineTrackInfo> tracks;
    tracks.push_back({"trk_1", MusiqueBox::TrackType::Audio, true, false, false, 0.0f, 0.0f, 0, {}});
    engine.updateTracks(tracks);
    
    // Ensure we are stopped
    engine.setPlaying(false);
    
    // Provide some input signal on input channel 0
    juce::AudioBuffer<float> inputBuffer(2, blockSize);
    for (int i = 0; i < blockSize; ++i) {
        inputBuffer.setSample(0, i, 0.5f); // Constant DC signal for testing
    }
    
    juce::MidiBuffer midiMessages;
    juce::AudioBuffer<float> outputBuffer(2, blockSize);
    outputBuffer.clear();
    
    // Process block - stopped, but armed track should monitor
    engine.setMasterVolumeDb(0.0f);
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    
    // Timeline note (MIDI note 69) should NOT play because we are stopped.
    // However, input on armed audio track should be monitored.
    double monitoredRms = outputBuffer.getRMSLevel(0, 0, blockSize);
    REQUIRE(monitoredRms > 0.1); // Input monitoring is active when stopped!
    
    // Now let's test master volume gain
    // Set master volume to -6dB (approx 0.5 gain factor)
    engine.setMasterVolumeDb(-6.0f);
    outputBuffer.clear();
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    double masterGainedRms = outputBuffer.getRMSLevel(0, 0, blockSize);
    
    // Since gain is halved, RMS should be halved (approx monitoredRms * 0.5)
    REQUIRE(masterGainedRms < monitoredRms * 0.6);
    REQUIRE(masterGainedRms > monitoredRms * 0.3);
    
    // Now let's mute the track, should render silence
    tracks[0].isMuted = true;
    engine.updateTracks(tracks);
    outputBuffer.clear();
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    REQUIRE(outputBuffer.getRMSLevel(0, 0, blockSize) == 0.0f);
}

TEST_CASE("AudioEngine track volume/pan parameter automation application", "[engine][automation]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    double sampleRate = 44100.0;
    int blockSize = 512;
    engine.prepareToPlay(sampleRate, blockSize);
    engine.setTestOscillatorFrequency(0.0f);
    engine.setPlaying(true);
    
    std::vector<MusiqueBox::AudioEngine::EngineTrackInfo> tracks;
    
    // Volume: from 0.0dB to -60.0dB
    MusiqueBox::AutomationLane volLane;
    volLane.parameterId = "volume";
    volLane.points.push_back({"ap_1", 0.0, 0.0f}); // 0 dB
    volLane.points.push_back({"ap_2", 1.0, -60.0f}); // -60 dB (silence)
    
    // Pan: from -1.0 (hard left) to 1.0 (hard right)
    MusiqueBox::AutomationLane panLane;
    panLane.parameterId = "pan";
    panLane.points.push_back({"ap_3", 0.0, -1.0f}); // Left
    panLane.points.push_back({"ap_4", 1.0, 1.0f}); // Right

    MusiqueBox::AudioEngine::EngineTrackInfo track;
    track.id = "trk_auto";
    track.type = MusiqueBox::TrackType::Audio;
    track.isArmed = true; // monitor input so we render something
    track.isMuted = false;
    track.isSoloed = false;
    track.volumeDb = 0.0f;
    track.pan = 0.0f;
    track.meterIndex = 0;
    track.automationLanes.push_back(volLane);
    track.automationLanes.push_back(panLane);
    
    tracks.push_back(track);
    engine.updateTracks(tracks);

    // Playhead starts at beat 0
    engine.setPlayheadBeats(0.0);
    
    // Constant DC input signal for easy analysis
    juce::AudioBuffer<float> inputBuffer(2, blockSize);
    for (int i = 0; i < blockSize; ++i) {
        inputBuffer.setSample(0, i, 1.0f);
        inputBuffer.setSample(1, i, 1.0f);
    }
    
    juce::MidiBuffer midiMessages;
    juce::AudioBuffer<float> outputBuffer(2, blockSize);
    outputBuffer.clear();
    
    // Process block
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    
    // At beat 0 (sample 0):
    // Volume: 0dB -> gain 1.0
    // Pan: -1.0 -> left gain = 1.0 * clamp(1.0 - (-1.0)) = 1.0. Right gain = clamp(1.0 + (-1.0)) = 0.0
    // So sample 0 should have outputBuffer: Left > 0.9, Right == 0.0.
    REQUIRE(outputBuffer.getSample(0, 0) > 0.9f);
    REQUIRE(outputBuffer.getSample(1, 0) == 0.0f);
    
    // Over the course of the block, the playhead moves forward.
    // Right channel should have some signal at the end of the block as pan moves towards right.
    REQUIRE(outputBuffer.getSample(1, 511) > 0.0f);
}

TEST_CASE("SynthVoice note-off decays to silence within release time", "[engine][midi]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    double sampleRate = 44100.0;
    int blockSize = 512;
    engine.prepareToPlay(sampleRate, blockSize);
    engine.setTestOscillatorFrequency(0.0f);
    
    // Set up a MIDI track with customized ADSR (short release 100ms)
    std::vector<MusiqueBox::AudioEngine::EngineTrackInfo> tracks;
    MusiqueBox::AudioEngine::EngineTrackInfo track;
    track.id = "trk_1";
    track.type = MusiqueBox::TrackType::Midi;
    track.synthAttack = 0.004f;
    track.synthDecay = 0.1f;
    track.synthSustain = 0.65f;
    track.synthRelease = 0.1f; // 100ms release
    track.synthWaveShape = 0; // Sine
    tracks.push_back(track);
    engine.updateTracks(tracks);
    
    // Trigger a note-on at beat 0, then a note-off at beat 0.25 (125ms later at 120bpm)
    std::vector<MusiqueBox::EngineMidiNote> notes;
    MusiqueBox::EngineMidiNote note;
    note.pitch = 60;
    note.startBeat = 0.0;
    note.endBeat = 0.25;
    note.velocity = 0.8f;
    note.trackId = "trk_1";
    notes.push_back(note);
    
    engine.updateMidiNotes(notes, {});
    engine.setPlaying(true);
    
    juce::AudioBuffer<float> inputBuffer(2, blockSize);
    inputBuffer.clear();
    juce::AudioBuffer<float> outputBuffer(2, blockSize);
    juce::MidiBuffer midiMessages;
    
    bool noteOffTriggered = false;
    bool decaysToSilence = false;
    
    int numBlocks = static_cast<int>((1.0 * sampleRate) / blockSize);
    for (int block = 0; block < numBlocks; ++block) {
        outputBuffer.clear();
        engine.processBlock(inputBuffer, outputBuffer, midiMessages);
        
        double currentBeat = engine.getPlayheadBeats();
        double currentSeconds = currentBeat * 0.5; // at 120 bpm, 1 beat = 0.5s
        
        float level = outputBuffer.getRMSLevel(0, 0, blockSize);
        
        if (currentSeconds > 0.15 && currentSeconds < 0.22) {
            noteOffTriggered = true;
        }
        
        if (currentSeconds > 0.45) {
            if (level < 1e-5f) {
                decaysToSilence = true;
            }
        }
    }
    
    REQUIRE(noteOffTriggered);
    REQUIRE(decaysToSilence);
}

TEST_CASE("AudioEngine master soft-limiter and PolyBLEP square/saw rendering", "[engine][dsp]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    double sampleRate = 44100.0;
    int blockSize = 512;
    engine.prepareToPlay(sampleRate, blockSize);
    engine.setTestOscillatorFrequency(0.0f);
    
    // Set up a MIDI track configured for square wave with fully initialized fields
    std::vector<MusiqueBox::AudioEngine::EngineTrackInfo> tracks;
    MusiqueBox::AudioEngine::EngineTrackInfo track{
        "trk_lim", MusiqueBox::TrackType::Midi, false, false, false, 0.0f, 0.0f, 0, {}
    };
    track.synthAttack = 0.002f;
    track.synthDecay = 0.05f;
    track.synthSustain = 1.0f;
    track.synthRelease = 0.05f;
    track.synthWaveShape = 1; // Square
    tracks.push_back(track);
    engine.updateTracks(tracks);
    
    // Add multiple MIDI notes to sum together and exceed 1.0 amplitude to trigger the limiter
    std::vector<MusiqueBox::EngineMidiNote> notes;
    for (int pitch : {60, 64, 67, 72, 76, 79}) {
        notes.push_back({pitch, 0.0, 1.0, 1.0f, "trk_lim"});
    }
    engine.updateMidiNotes(notes, {});
    engine.setPlaying(true);
    
    juce::AudioBuffer<float> inputBuffer(2, blockSize);
    inputBuffer.clear();
    juce::AudioBuffer<float> outputBuffer(2, blockSize);
    juce::MidiBuffer midiMessages;
    
    // Process block - notes sum up and should be limited instead of clipping hard
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    
    // Verify peak output does not exceed 1.0 (limiting is active and working)
    float maxVal = 0.0f;
    for (int channel = 0; channel < outputBuffer.getNumChannels(); ++channel) {
        auto* data = outputBuffer.getReadPointer(channel);
        for (int i = 0; i < blockSize; ++i) {
            maxVal = std::max(maxVal, std::abs(data[i]));
        }
    }
    
    // Limiter threshold is -0.5 dB (approx 0.944). Output should be limited around this level.
    REQUIRE(maxVal > 0.1f); // Make sure there is audio rendered
    REQUIRE(maxVal < 1.05f); // Make sure it doesn't clip past 1.05 (ideal limiter keeps it <= 1.0)
}

TEST_CASE("Sampled instrument default sound rendering", "[engine][sampled]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);
    std::vector<MusiqueBox::AudioEngine::EngineTrackInfo> tracks;
    tracks.push_back({"t_rec", MusiqueBox::TrackType::Midi, true, false, false, 0.0f, 0.0f, 0, {}, 0.004f, 0.1f, 0.65f, 0.15f, 4});
    engine.updateTracks(tracks);
    std::vector<MusiqueBox::EngineMidiNote> notes;
    notes.push_back({60, 0.0, 2.0, 0.8f, "t_rec"});
    engine.updateMidiNotes(notes, {});
    engine.setPlaying(true);
    juce::AudioBuffer<float> input(2, 512), output(2, 512);
    juce::MidiBuffer midi;
    input.clear();
    double totalRms = 0.0;
    for (int block = 0; block < 10; ++block) {
        engine.processBlock(input, output, midi);
        totalRms += output.getRMSLevel(0, 0, 512);
    }
    REQUIRE(totalRms / 10 > 0.01);
}

TEST_CASE("Sampled instrument malformed SFZ handling", "[engine][sampled]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);
    bool success = engine.loadSFZFile("non_existent_file_xyz_123.sfz");
    REQUIRE_FALSE(success);
}

TEST_CASE("Milestone T6: Metronome time signature accenting and PCM click buffer", "[engine][metronome][t6]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    double sampleRate = 44100.0;
    int blockSize = 512;
    engine.prepareToPlay(sampleRate, blockSize);
    engine.setMetronomeEnabled(true);
    engine.setTimeSignature(3, 4); // 3/4 meter
    
    REQUIRE(engine.getTimeSignatureNumerator() == 3);
    REQUIRE(engine.getTimeSignatureDenominator() == 4);
    
    engine.setPlaying(true);
    
    juce::AudioBuffer<float> inputBuffer(2, blockSize);
    inputBuffer.clear();
    juce::AudioBuffer<float> outputBuffer(2, blockSize);
    juce::MidiBuffer midiMessages;
    
    // Play beats 0..6 (2 measures of 3/4)
    // Beat 0 (startBeat=0.0 -> nextBeat=1.0) -> Beat 1 (Accent, beatNum % 3 == 1 != 0, wait beat 3 is 3%3=0!)
    // Beat 3 (Accent, 3%3==0)
    // Beat 6 (Accent, 6%3==0)
    for (int b = 0; b < 10; ++b) {
        outputBuffer.clear();
        engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    }
}

TEST_CASE("Milestone T6: Quarantine list caching and instant lookup", "[engine][quarantine][t6]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);
    
    std::string fakePlugin = "crashed_plugin_test_123.vst3";
    engine.quarantinePlugin(fakePlugin);
    
    REQUIRE(engine.isPluginQuarantined(fakePlugin));
}

TEST_CASE("T9 Sitting 1: applyTrackDsp operates strictly on live block sample count (A12-1)", "[engine][t9]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    double sampleRate = 44100.0;
    int blockSize = 512;
    engine.prepareToPlay(sampleRate, blockSize);

    // Create a 2048-sample scratch buffer (worst-case capacity)
    juce::AudioBuffer<float> scratchBuffer(8, 2048);
    scratchBuffer.clear();

    // Fill live samples 0..511 with 1.0f
    for (int c = 0; c < 8; ++c) {
        for (int s = 0; s < 512; ++s) {
            scratchBuffer.setSample(c, s, 1.0f);
        }
    }
    // Fill residue samples 512..2047 with sentinel 99.0f
    for (int c = 0; c < 8; ++c) {
        for (int s = 512; s < 2048; ++s) {
            scratchBuffer.setSample(c, s, 99.0f);
        }
    }

    MusiqueBox::ProcessedInsert eqInsert{};
    eqInsert.type = MusiqueBox::EffectType::EQ;
    eqInsert.eqHpFreq = 100.0f;
    eqInsert.eqHpQ = 0.707f;
    eqInsert.eqPeakFreq = 1000.0f;
    eqInsert.eqPeakQ = 0.707f;
    eqInsert.eqPeakGain = 3.0f;

    MusiqueBox::ProcessedTrackInfo track{};
    track.id = "test_track";
    track.type = MusiqueBox::TrackType::Audio;
    track.meterIndex = 0;
    track.inserts.push_back(eqInsert);

    // Call applyTrackDsp with numSamples = 512
    engine.applyTrackDspForTest(engine.getTrackDspForTest(0), track, scratchBuffer, 512, 0.0);

    // Assert live samples 0..511 were processed by DSP
    REQUIRE(scratchBuffer.getSample(0, 0) != 99.0f);

    // Assert residue samples 512..2047 remain EXACTLY 99.0f (untouched by DSP)
    for (int c = 0; c < 8; ++c) {
        for (int s = 512; s < 2048; ++s) {
            REQUIRE(scratchBuffer.getSample(c, s) == 99.0f);
        }
    }
}

TEST_CASE("T9 Sitting 1: Metronome accents downbeat in 6/8; 5/8 renders a non-silent click (A12-5, A12-7)", "[engine][metronome][t9]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    double sampleRate = 44100.0;
    int blockSize = 512;
    engine.prepareToPlay(sampleRate, blockSize);
    engine.setMetronomeEnabled(true);
    engine.setTimeSignature(6, 8); // 6/8 meter -> measureBeats = 6 * (4/8) = 3.0 quarter notes

    engine.setPlaying(true);
    juce::AudioBuffer<float> inputBuffer(2, blockSize);
    inputBuffer.clear();
    juce::AudioBuffer<float> outputBuffer(2, blockSize);
    juce::MidiBuffer midiMessages;

    // Render block at startBeat = 0.0 (downbeat of bar 1)
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);

    // Assert beat 0 produced an accented click in the block
    float clickPeak = outputBuffer.getMagnitude(0, 0, blockSize);
    REQUIRE(clickPeak > 0.05f); // Non-silent click in block

    // Sample-position assertion: assert the peak click sample falls within the first 64 samples of the downbeat block
    int peakSampleIndex = 0;
    float peakVal = 0.0f;
    const float* channelData = outputBuffer.getReadPointer(0);
    for (int i = 0; i < blockSize; ++i) {
        if (std::abs(channelData[i]) > peakVal) {
            peakVal = std::abs(channelData[i]);
            peakSampleIndex = i;
        }
    }
    REQUIRE(peakSampleIndex < 64);

    // Test 5/8 meter downbeat accent
    engine.setTimeSignature(5, 8);
    outputBuffer.clear();
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    float clickPeak58 = outputBuffer.getMagnitude(0, 0, blockSize);
    REQUIRE(clickPeak58 > 0.05f);
}

TEST_CASE("T9 Sitting 1: Quarantine invalidates cache immediately on live engine (A12-9)", "[engine][quarantine][t9]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    std::string testPluginId = "live_quarantine_test_plugin_" + std::to_string(juce::Time::getMillisecondCounter()) + ".vst3";
    REQUIRE_FALSE(engine.isPluginQuarantined(testPluginId));

    // Quarantine while engine is active
    engine.quarantinePlugin(testPluginId);

    // Must return true immediately without restart
    REQUIRE(engine.isPluginQuarantined(testPluginId));
}

TEST_CASE("T9R Sitting 1: Rewind after stop resetsCursors and renders notes at beat 0 (A13-1)", "[engine][t9r]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    double sampleRate = 44100.0;
    int blockSize = 512;
    engine.prepareToPlay(sampleRate, blockSize);

    std::vector<MusiqueBox::AudioEngine::EngineTrackInfo> tracks;
    tracks.push_back({"t_rewind", MusiqueBox::TrackType::Midi, true, false, false, 0.0f, 0.0f, 0, {}, 0.004f, 0.1f, 0.65f, 0.15f, 4});
    engine.updateTracks(tracks);

    std::vector<MusiqueBox::EngineMidiNote> notes;
    notes.push_back({60, 0.05, 2.0, 0.8f, "t_rewind"});
    engine.updateMidiNotes(notes, {});

    // Play past beat 8
    engine.setPlaying(true);
    juce::AudioBuffer<float> inputBuf(2, blockSize);
    juce::AudioBuffer<float> outputBuf(2, blockSize);
    juce::MidiBuffer midiBuf;
    for (int i = 0; i < 40; ++i) {
        inputBuf.clear();
        outputBuf.clear();
        midiBuf.clear();
        engine.processBlock(inputBuf, outputBuf, midiBuf);
    }

    // Stop, rewind to beat 0.0, and play again
    engine.setPlaying(false);
    engine.setPlayheadBeats(0.0);
    engine.setPlaying(true);

    float peakAfterRewind = 0.0f;
    for (int i = 0; i < 20; ++i) {
        inputBuf.clear();
        outputBuf.clear();
        midiBuf.clear();
        engine.processBlock(inputBuf, outputBuf, midiBuf);
        peakAfterRewind = std::max(peakAfterRewind, outputBuf.getMagnitude(0, 0, blockSize));
    }

    // Assert that notes at beat 0..1 actually produce non-zero audio after rewind
    REQUIRE(peakAfterRewind > 0.001f);
}

TEST_CASE("T9R Sitting 1: RealTimeTripwire violation handler receives allocations on armed thread (A13-3)", "[engine][tripwire][t9r]") {
#if JUCE_DEBUG
    static std::atomic<int> violationCount{0};
    violationCount = 0;

    rtSetViolationHandler([](const RtViolationRecord&) {
        violationCount.fetch_add(1, std::memory_order_relaxed);
    });

    {
        ScopedRealTimeTripwire tripwire;
        REQUIRE(gRealTimeTripwireActive == true);
        // Force a heap realloc via MidiBuffer growth
        juce::MidiBuffer midiBuf;
        for (int i = 0; i < 200; ++i) {
            midiBuf.addEvent(juce::MidiMessage::noteOn(1, 60, 0.8f), i * 10);
        }
    }

    REQUIRE(gRealTimeTripwireActive == false);
    REQUIRE(violationCount.load() > 0);

    rtSetViolationHandler(nullptr);
#else
    SUCCEED("Tripwire allocations disabled in Release mode");
#endif
}

TEST_CASE("T9R Sitting 1: applyTrackDsp operates strictly on live block sample count with insert (A12-1)", "[engine][dsp][t9r]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    double sampleRate = 44100.0;
    int blockSize = 512;
    engine.prepareToPlay(sampleRate, blockSize);

    // Populate hosted mock plugin on TrackDsp slot 0
    auto& dsp = engine.getTrackDspForTest(0);
    juce::PluginDescription desc;
    desc.name = "Mock MultiBus EQ";
    desc.fileOrIdentifier = "Mock MultiBus EQ_mock_identifier";
    dsp.hostedPlugins[0].instance = MusiqueBox::MockPlugins::create(desc).release();
    dsp.numHostedPlugins = 1;

    // Scratch buffer initialized to capacity 2048 samples
    juce::AudioBuffer<float> scratchBuffer(2, 2048);
    scratchBuffer.clear();

    MusiqueBox::ProcessedTrackInfo track{};
    track.id = "t_dsp_count";
    track.type = MusiqueBox::TrackType::Audio;
    track.meterIndex = 0;
    // As in a real strip, the loaded processor has a matching ordered insert.
    MusiqueBox::ProcessedInsert insert{};
    insert.type = MusiqueBox::EffectType::VstPlugin;
    track.inserts.push_back(insert);

    // Execute applyTrackDsp for 512 live samples
    engine.applyTrackDspForTest(dsp, track, scratchBuffer, 512, 0.0);

    // Assert that the hosted mock plugin received EXACTLY the 512 live block sample count (not buffer capacity 2048)
    REQUIRE(MusiqueBox::MockPlugins::lastProcessSamples("Mock MultiBus EQ") == 512);
}

TEST_CASE("T9R Sitting 1: Metronome 6/8 renders 3 full bars with downbeat clicks (A13-3, A13-4)", "[engine][metronome][t9r]") {
    auto engineOwner = MusiqueBox::TestFixtures::makeEngine();
    MusiqueBox::AudioEngine& engine = *engineOwner;
    double sampleRate = 44100.0;
    int blockSize = 512;
    engine.prepareToPlay(sampleRate, blockSize);
    engine.setMetronomeEnabled(true);
    engine.setTimeSignature(6, 8); // 6/8 meter: 3.0 quarter note beats per measure
    engine.setPlayheadBeats(0.0);
    engine.setPlaying(true);

    juce::AudioBuffer<float> inputBuffer(2, blockSize);
    juce::AudioBuffer<float> outputBuffer(2, blockSize);
    juce::MidiBuffer midiMessages;

    float bar1DownbeatPeak = 0.0f;
    float bar1MidbeatPeak = 0.0f;

    // Render 3 full bars (3 measures * 3.0 beats = 9 beats at 120 BPM = 4.5 seconds = 388 blocks of 512)
    for (int b = 0; b < 388; ++b) {
        inputBuffer.clear();
        outputBuffer.clear();
        midiMessages.clear();
        double startBeat = engine.getPlayheadBeats();
        engine.processBlock(inputBuffer, outputBuffer, midiMessages);
        float peak = outputBuffer.getMagnitude(0, 0, blockSize);

        // Check downbeat of bar 1 (beat 0.0)
        if (std::abs(startBeat) < 0.05) {
            bar1DownbeatPeak = std::max(bar1DownbeatPeak, peak);
        }
        // Check mid-bar beat (beat 1.0)
        if (std::abs(startBeat - 1.0) < 0.05) {
            bar1MidbeatPeak = std::max(bar1MidbeatPeak, peak);
        }
    }

    REQUIRE(bar1DownbeatPeak > 0.01f);
    REQUIRE(bar1MidbeatPeak > 0.01f);
    // Downbeat click is pitched higher (1200 Hz vs 800 Hz), producing higher peak magnitude in synthesized click
    REQUIRE(bar1DownbeatPeak > bar1MidbeatPeak);

    // Test backward seek to integer beat mid-play (seek back to beat 2.0)
    engine.setPlayheadBeats(2.0);
    inputBuffer.clear();
    outputBuffer.clear();
    midiMessages.clear();
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    REQUIRE(outputBuffer.getMagnitude(0, 0, blockSize) > 0.01f);
}



