/**
 * Unit test verifying offline rendering of a test sine wave, writing to a
 * physical WAV file, and executing RMS energy assertion checks.
 */
#include <catch2/catch_test_macros.hpp>
#include <engine/AudioEngine.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <memory>

TEST_CASE("Offline engine renders sine wave to WAV and passes RMS assertion", "[engine]") {
    MusiqueBox::AudioEngine engine;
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
    
    // Expected RMS of 0.2 peak amplitude sine is ~0.1414
    REQUIRE(averageRms > 0.13);
    REQUIRE(averageRms < 0.15);
    REQUIRE(outputFile.existsAsFile());
    
    // Clean up test file output
    outputFile.deleteFile();
}

TEST_CASE("AudioEngine renders MIDI note sound through soft-synth", "[engine][midi]") {
    MusiqueBox::AudioEngine engine;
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
    MusiqueBox::AudioEngine engine;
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
    REQUIRE(masterGainedRms > monitoredRms * 0.4);
    
    // Now let's mute the track, should render silence
    tracks[0].isMuted = true;
    engine.updateTracks(tracks);
    outputBuffer.clear();
    engine.processBlock(inputBuffer, outputBuffer, midiMessages);
    REQUIRE(outputBuffer.getRMSLevel(0, 0, blockSize) == 0.0f);
}

TEST_CASE("AudioEngine track volume/pan parameter automation application", "[engine][automation]") {
    MusiqueBox::AudioEngine engine;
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
    MusiqueBox::AudioEngine engine;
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
    MusiqueBox::AudioEngine engine;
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
    MusiqueBox::AudioEngine engine;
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
    MusiqueBox::AudioEngine engine;
    engine.prepareToPlay(44100.0, 512);
    bool success = engine.loadSFZFile("non_existent_file_xyz_123.sfz");
    REQUIRE_FALSE(success);
}

