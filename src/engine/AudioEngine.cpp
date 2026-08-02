#include <engine/AudioEngine.h>
#include <common/RealTimeTripwire.h>
#include <cmath>
#include <set>

#include <fstream>

namespace MusiqueBox {

struct PrecomputedInsertIds {
    std::string hpFreqId;
    std::string hpQId;
    std::string peakFreqId;
    std::string peakQId;
    std::string peakGainId;
    std::string thresholdId;
    std::string ratioId;
    std::string attackId;
    std::string releaseId;
    std::string roomSizeId;
    std::string dampingId;
    std::string wetLevelId;
    std::string dryLevelId;
    std::string widthId;
};

static struct PrecomputedInsertIdsInit {
    PrecomputedInsertIds ids[8];
    PrecomputedInsertIdsInit() {
        for (int idx = 0; idx < 8; ++idx) {
            std::string prefix = "insert_" + std::to_string(idx) + "_";
            ids[idx].hpFreqId = prefix + "hp_freq";
            ids[idx].hpQId = prefix + "hp_q";
            ids[idx].peakFreqId = prefix + "peak_freq";
            ids[idx].peakQId = prefix + "peak_q";
            ids[idx].peakGainId = prefix + "peak_gain";
            ids[idx].thresholdId = prefix + "threshold";
            ids[idx].ratioId = prefix + "ratio";
            ids[idx].attackId = prefix + "attack";
            ids[idx].releaseId = prefix + "release";
            ids[idx].roomSizeId = prefix + "room_size";
            ids[idx].dampingId = prefix + "damping";
            ids[idx].wetLevelId = prefix + "wet_level";
            ids[idx].dryLevelId = prefix + "dry_level";
            ids[idx].widthId = prefix + "width";
        }
    }
} gPrecomputedInsertIds;

inline void updateHighPassCoefficients(juce::dsp::IIR::Coefficients<float>& coeffs, float sampleRate, float frequency, float q) {
    float omega = 2.0f * juce::MathConstants<float>::pi * frequency / sampleRate;
    float cosOmega = std::cos(omega);
    float sinOmega = std::sin(omega);
    float alpha = sinOmega / (2.0f * q);
    
    float a0 = 1.0f + alpha;
    float b0 = (1.0f + cosOmega) / 2.0f;
    float b1 = -(1.0f + cosOmega);
    float b2 = (1.0f + cosOmega) / 2.0f;
    float a1 = -2.0f * cosOmega;
    float a2 = 1.0f - alpha;
    
    float* raw = coeffs.getRawCoefficients();
    raw[0] = b0 / a0;
    raw[1] = b1 / a0;
    raw[2] = b2 / a0;
    raw[3] = a1 / a0;
    raw[4] = a2 / a0;
}

inline void updatePeakFilterCoefficients(juce::dsp::IIR::Coefficients<float>& coeffs, float sampleRate, float frequency, float q, float gainDb) {
    float omega = 2.0f * juce::MathConstants<float>::pi * frequency / sampleRate;
    float alpha = std::sin(omega) / (2.0f * q);
    float A = std::pow(10.0f, gainDb / 40.0f);
    
    float a0 = 1.0f + alpha / A;
    float b0 = 1.0f + alpha * A;
    float b1 = -2.0f * std::cos(omega);
    float b2 = 1.0f - alpha * A;
    float a1 = -2.0f * std::cos(omega);
    float a2 = 1.0f - alpha / A;
    
    float* raw = coeffs.getRawCoefficients();
    raw[0] = b0 / a0;
    raw[1] = b1 / a0;
    raw[2] = b2 / a0;
    raw[3] = a1 / a0;
    raw[4] = a2 / a0;
}

// Copy filter coefficient values from src into dest IN PLACE, without touching
// any reference-counted pointer. Used on the audio thread so we never allocate
// or free an IIR::Coefficients object there (defect R2). Both objects are the
// same 2nd-order filter, so their raw arrays are the same length.
inline void copyRawCoefficients(juce::dsp::IIR::Coefficients<float>& dest,
                                const juce::dsp::IIR::Coefficients<float>& src) {
    const int n = juce::jmin(dest.coefficients.size(), src.coefficients.size());
    float* d = dest.getRawCoefficients();
    const float* s = src.coefficients.getRawDataPointer();
    for (int i = 0; i < n; ++i) d[i] = s[i];
}

#ifdef TOCCO_TESTING
static std::atomic<int> gMockMultiBusSynthChannels{0};
static std::atomic<int> gMockMultiBusEqChannels{0};
static std::atomic<int> gMock64ChannelEffectChannels{0};

// --- MOCK AUDIO PLUGIN INSTANCE FOR CI/TESTING ---
class MockAudioPluginInstance : public juce::AudioPluginInstance {
public:
    static BusesProperties createBusesProperties(bool isInst, bool isMultiBus, const juce::String& name) {
        if (name.contains("64-Channel")) {
            return BusesProperties().withInput("Input", juce::AudioChannelSet::discreteChannels(64), true)
                                    .withOutput("Output", juce::AudioChannelSet::discreteChannels(64), true);
        }
        if (!isMultiBus) {
            if (isInst) {
                return BusesProperties().withOutput("Output", juce::AudioChannelSet::stereo(), true);
            } else {
                return BusesProperties().withInput("Input", juce::AudioChannelSet::stereo(), true)
                                        .withOutput("Output", juce::AudioChannelSet::stereo(), true);
            }
        } else {
            if (isInst) {
                return BusesProperties().withOutput("Output", juce::AudioChannelSet::stereo(), true)
                                        .withOutput("Aux1", juce::AudioChannelSet::stereo(), true)
                                        .withOutput("Aux2", juce::AudioChannelSet::stereo(), true);
            } else {
                return BusesProperties().withInput("Input", juce::AudioChannelSet::stereo(), true)
                                        .withInput("Sidechain", juce::AudioChannelSet::stereo(), true)
                                        .withOutput("Output", juce::AudioChannelSet::stereo(), true);
            }
        }
    }

    MockAudioPluginInstance(bool isInst, const juce::String& name, bool isMultiBus = false)
        : AudioPluginInstance(createBusesProperties(isInst, isMultiBus, name)),
          isInst(isInst), pluginName(name), isMultiBus(isMultiBus) {
        if (name == "Mock Crash") {
            throw std::runtime_error("Instantiation failed!");
        }
        mCutoff = new juce::AudioParameterFloat(
            juce::ParameterID("cutoff", 1),
            "Cutoff",
            juce::NormalisableRange<float>(20.0f, 20000.0f),
            1000.0f
        );
        juce::AudioProcessor::addParameter(mCutoff);
    }
    
    ~MockAudioPluginInstance() override = default;
    
    void fillInPluginDescription(juce::PluginDescription& description) const override {
        description.name = pluginName;
        description.fileOrIdentifier = pluginName + "_mock_identifier";
        description.pluginFormatName = "VST3";
        description.isInstrument = isInst;
        description.category = isInst ? "Synth" : "Effect";
        description.manufacturerName = "Mock DAW Corp";
        description.version = "1.0.0";
    }
    
    const juce::String getName() const override { return pluginName; }
    
    void prepareToPlay(double sampleRate, int /*samplesPerBlock*/) override {
        sr = sampleRate;
    }
    void releaseResources() override {}
    
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages) override {
        AudioEngine::setMockPluginLastProcessChannels(pluginName.toRawUTF8(), buffer.getNumChannels());
        if (pluginName == "Mock Bomb") {
            processCount++;
            if (processCount > 1) {
                throw std::runtime_error("Mock Bomb Exploded!");
            }
        }
        if (isInst) {
            buffer.clear();
            for (const auto metadata : midiMessages) {
                auto msg = metadata.getMessage();
                if (msg.isNoteOn()) {
                    activeNote = msg.getNoteNumber();
                    velocity = msg.getFloatVelocity();
                } else if (msg.isNoteOff() && msg.getNoteNumber() == activeNote) {
                    activeNote = -1;
                }
            }
            if (activeNote >= 0) {
                float freq = 440.0f * std::pow(2.0f, (activeNote - 69.0f) / 12.0f);
                float phaseDelta = 2.0f * juce::MathConstants<float>::pi * freq / static_cast<float>(sr);
                for (int s = 0; s < buffer.getNumSamples(); ++s) {
                    float val = std::sin(phase) * velocity * 0.15f;
                    for (int c = 0; c < buffer.getNumChannels(); ++c) {
                        buffer.addSample(c, s, val);
                    }
                    phase += phaseDelta;
                    if (phase >= 2.0f * juce::MathConstants<float>::pi) {
                        phase -= 2.0f * juce::MathConstants<float>::pi;
                    }
                }
            }
        } else {
            float val = mCutoff->get();
            float norm = mCutoff->convertTo0to1(val);
            buffer.applyGain(0.5f + 0.5f * norm);
        }
    }
    
    bool hasEditor() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return "Default"; }
    void changeProgramName(int, const juce::String&) override {}
    
    void getStateInformation(juce::MemoryBlock& destData) override {
        float val = mCutoff->get();
        destData.append(&val, sizeof(float));
    }
    void setStateInformation(const void* data, int sizeInBytes) override {
        if (sizeInBytes >= static_cast<int>(sizeof(float))) {
            float val = *static_cast<const float*>(data);
            mCutoff->setValueNotifyingHost(mCutoff->convertTo0to1(val));
        }
    }
    
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return isInst; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }

private:
    bool isInst;
    juce::String pluginName;
    bool isMultiBus{false};
    double sr{44100.0};
    int activeNote{-1};
    float velocity{0.0f};
    float phase{0.0f};
    juce::AudioParameterFloat* mCutoff{nullptr};
    int processCount{0};
};
#endif



AudioEngine::AudioEngine() {
    mFormatManager.registerBasicFormats();
    mTimeConverter.setSampleRate(44100.0);
    mTimeConverter.setBpm(120.0);
    mCursors = std::make_unique<AudioThreadCursors>();
    for (int i = 0; i < kMaxTracks; ++i) {
        mInputPeaks[i].store(0.0f, std::memory_order_relaxed);
        mCursors->synthPlayCursors[i].nextNoteIndex = -1;
        mCursors->synthPlayCursors[i].nextNoteOffSearchIndex = 0;
        mCursors->pluginPlayCursors[i].nextNoteIndex = -1;
        mCursors->pluginPlayCursors[i].nextNoteOffSearchIndex = 0;
        mCursors->trackAutomationCursors[i].numCursors = 0;
    }
    mRecordThread.startThread();

    mMidiSnapshotHandler.publish(new EngineMidiState());
    mTrackSnapshotHandler.publish(new ProcessedTrackListState());
    mAudioSnapshotHandler.publish(new EngineAudioState());
    mRecordSnapshotHandler.publish(new EngineRecordState());

    // Initialize Plugin Format Manager
    mPluginFormatManager.addFormat(new juce::VST3PluginFormat());
    
    // Load pre-scanned list
    juce::File appDataDir = getAppDataDirectory();
    
    juce::File scannedFile = appDataDir.getChildFile("scanned_plugins.xml");
    if (scannedFile.existsAsFile()) {
        if (auto xml = juce::XmlDocument::parse(scannedFile)) {
            mKnownPluginList.recreateFromXml(*xml);
        }
    }
    
#ifndef TOCCO_TESTING
    // Scrub mock plugins from scanned list if we are in production release mode
    juce::Array<juce::PluginDescription> mockTypes;
    for (const auto& desc : mKnownPluginList.getTypes()) {
        if (desc.fileOrIdentifier.endsWith("_mock_identifier") || desc.name.startsWith("Mock ")) {
            mockTypes.add(desc);
        }
    }
    for (const auto& desc : mockTypes) {
        mKnownPluginList.removeType(desc);
    }
#endif
    
    // Quarantine check
    juce::File currentlyScanningFile = appDataDir.getChildFile("currently_scanning.txt");
    juce::File quarantineFile = appDataDir.getChildFile("quarantine_plugins.txt");
    if (currentlyScanningFile.existsAsFile()) {
        juce::String crashedPath = currentlyScanningFile.loadFileAsString().trim();
        if (crashedPath.isNotEmpty()) {
            std::cerr << "Warning: Detected crash during last scan of VST3: " << crashedPath.toStdString() << ". Quarantining.\n";
            quarantineFile.appendText(crashedPath + "\n");
        }
        currentlyScanningFile.deleteFile();
    }
    
    // Register mock plugins for CI and E2E tests
#ifdef TOCCO_TESTING
    juce::PluginDescription desc1;
    desc1.name = "Mock EQ";
    desc1.fileOrIdentifier = "Mock EQ_mock_identifier";
    desc1.pluginFormatName = "VST3";
    desc1.isInstrument = false;
    desc1.category = "Effect";
    desc1.manufacturerName = "Mock DAW Corp";
    mKnownPluginList.addType(desc1);

    juce::PluginDescription desc2;
    desc2.name = "Mock Synth";
    desc2.fileOrIdentifier = "Mock Synth_mock_identifier";
    desc2.pluginFormatName = "VST3";
    desc2.isInstrument = true;
    desc2.category = "Synth";
    desc2.manufacturerName = "Mock DAW Corp";
    mKnownPluginList.addType(desc2);

    juce::PluginDescription desc3;
    desc3.name = "Mock MultiBus Synth";
    desc3.fileOrIdentifier = "Mock MultiBus Synth_mock_identifier";
    desc3.pluginFormatName = "VST3";
    desc3.isInstrument = true;
    desc3.category = "Synth";
    desc3.manufacturerName = "Mock DAW Corp";
    mKnownPluginList.addType(desc3);

    juce::PluginDescription desc4;
    desc4.name = "Mock MultiBus EQ";
    desc4.fileOrIdentifier = "Mock MultiBus EQ_mock_identifier";
    desc4.pluginFormatName = "VST3";
    desc4.isInstrument = false;
    desc4.category = "Effect";
    desc4.manufacturerName = "Mock DAW Corp";
    mKnownPluginList.addType(desc4);

    juce::PluginDescription desc5;
    desc5.name = "Mock Bomb";
    desc5.fileOrIdentifier = "Mock Bomb_mock_identifier";
    desc5.pluginFormatName = "VST3";
    desc5.isInstrument = false;
    desc5.category = "Effect";
    desc5.manufacturerName = "Mock DAW Corp";
    mKnownPluginList.addType(desc5);

    juce::PluginDescription desc6;
    desc6.name = "Mock 64-Channel Effect";
    desc6.fileOrIdentifier = "Mock 64-Channel Effect_mock_identifier";
    desc6.pluginFormatName = "VST3";
    desc6.isInstrument = false;
    desc6.category = "Effect";
    desc6.manufacturerName = "Mock DAW Corp";
    mKnownPluginList.addType(desc6);

    juce::PluginDescription desc7;
    desc7.name = "Mock Crash";
    desc7.fileOrIdentifier = "Mock Crash_mock_identifier";
    desc7.pluginFormatName = "VST3";
    desc7.isInstrument = false;
    desc7.category = "Effect";
    desc7.manufacturerName = "Mock DAW Corp";
    mKnownPluginList.addType(desc7);
#endif
    
    initializeDefaultInstrument();
}

AudioEngine::~AudioEngine() {
    mRecordThread.stopThread(1000);
    clearPluginsInternal();
    reclaimPlugins();
    
    // Clean up instrument snapshots
    if (auto* snapshot = mCurrentInstrumentSnapshot.load(std::memory_order_relaxed)) {
        delete snapshot;
    }
    for (auto* snapshot : mRetiredInstruments) {
        delete snapshot;
    }
    mRetiredInstruments.clear();

    for (auto& voice : mVoices) {
        voice.instrumentSnapshot = nullptr; // prevent dangling refs
    }
}

void AudioEngine::reclaimSnapshots() {
    if (auto* mm = juce::MessageManager::getInstanceWithoutCreating()) {
        if (!mm->isThisTheMessageThread()) {
            mm->callAsync([this]() { reclaimSnapshots(); });
            return;
        }
    }

    mMidiSnapshotHandler.reclaim();
    mTrackSnapshotHandler.reclaim();
    mAudioSnapshotHandler.reclaim();
    mRecordSnapshotHandler.reclaim();

    if (mMidiInputQueueOverflow.exchange(false, std::memory_order_relaxed)) {
        std::cerr << "Warning: MIDI input queue overflow, message dropped!\n";
    }
    if (mRecordedMidiQueueOverflow.exchange(false, std::memory_order_relaxed)) {
        std::cerr << "Warning: Recorded MIDI notes queue full, note dropped!\n";
    }

    if (mPluginActionQueue.isEmpty()) {
        for (int t = 0; t < kMaxTracks; ++t) {
            const auto& mirror = mMainTrackMirrors[t];
            const auto& dsp = mTrackDsp[t];
            if (mirror.plugins.size() != static_cast<size_t>(dsp.numHostedPlugins)) {
                mMirrorDesyncCount.fetch_add(1, std::memory_order_relaxed);
                jassert(mirror.plugins.size() == static_cast<size_t>(dsp.numHostedPlugins));
            }
        }
    }

    // Reclaim retired instrument snapshots whose refCount has reached 0 and sufficient time has passed
    uint64_t currentGen = mProcessBlockCount.load(std::memory_order_acquire);
    mRetiredInstruments.erase(
        std::remove_if(mRetiredInstruments.begin(), mRetiredInstruments.end(),
                       [currentGen](InstrumentSnapshot* snapshot) {
                           if (snapshot->refCount.load(std::memory_order_acquire) == 0 &&
                               currentGen > snapshot->retiredGeneration + 1) {
                               delete snapshot;
                               return true;
                           }
                           return false;
                       }),
        mRetiredInstruments.end());
}

juce::File AudioEngine::getAppDataDirectory() {
    juce::File newDir = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("Tocco");
    if (!newDir.exists()) {
        juce::File oldDir = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("MusiqueBox");
        if (oldDir.exists()) {
            oldDir.copyDirectoryTo(newDir);
        } else {
            newDir.createDirectory();
        }
    }
    return newDir;
}

int AudioEngine::getMockPluginLastProcessChannels(std::string_view name) {
#ifdef TOCCO_TESTING
    if (name == "Mock MultiBus Synth") return gMockMultiBusSynthChannels.load();
    if (name == "Mock MultiBus EQ") return gMockMultiBusEqChannels.load();
    if (name == "Mock 64-Channel Effect") return gMock64ChannelEffectChannels.load();
#endif
    juce::ignoreUnused(name);
    return 0;
}

void AudioEngine::setMockPluginLastProcessChannels(std::string_view name, int channels) {
#ifdef TOCCO_TESTING
    if (name == "Mock MultiBus Synth") gMockMultiBusSynthChannels.store(channels);
    else if (name == "Mock MultiBus EQ") gMockMultiBusEqChannels.store(channels);
    else if (name == "Mock 64-Channel Effect") gMock64ChannelEffectChannels.store(channels);
#else
    juce::ignoreUnused(name, channels);
#endif
}

void AudioEngine::prepareToPlay(double sampleRate, int samplesPerBlock) {
    mAudioCallbackIsActive.store(true, std::memory_order_release);
    mSampleRate.store(sampleRate, std::memory_order_relaxed);
    mBlockSize.store(samplesPerBlock, std::memory_order_relaxed);
    mTimeConverter.setSampleRate(sampleRate);
    // Preallocate for the widest output we support so the audio thread never
    // reallocates this buffer on a multi-channel device (defect R3).
    mTrackBuffer.setSize(kMaxOutputChannels, samplesPerBlock);
    // Preallocate the per-block MIDI buffers so a dense MIDI burst never grows
    // their backing store on the audio thread (defect R4). clear() keeps
    // capacity, so this budget only has to cover the busiest single block.
    mTrackMidiBuffer.ensureSize(static_cast<size_t>(samplesPerBlock) * 8 + 512);
    mIncomingMidiBuffer.ensureSize(static_cast<size_t>(samplesPerBlock) * 8 + 512);
    mSliceMidiBuffer.ensureSize(static_cast<size_t>(samplesPerBlock) * 8 + 512);
    mTestOscPhase = 0.0f;
    mNumRetireOverflow.store(0, std::memory_order_relaxed);
    std::fill(std::begin(mRetireOverflow), std::end(mRetireOverflow), nullptr);
    mWasRecording.store(false, std::memory_order_relaxed);
    
    juce::dsp::ProcessSpec spec;
    spec.sampleRate = sampleRate;
    spec.maximumBlockSize = static_cast<juce::uint32>(samplesPerBlock);
    spec.numChannels = 2;
    
    for (int i = 0; i < kMaxTracks; ++i) {
        // Seed both EQ filters with owned, correctly-sized coefficient objects
        // now, off the audio thread, so updateEqCompDsp can always update them
        // in place and never has to allocate (or null-check-and-allocate) on the
        // audio thread (defect R2).
        mTrackDsp[i].chain.get<0>().state =
            juce::dsp::IIR::Coefficients<float>::makeHighPass(sampleRate, 20.0f, 0.707f);
        mTrackDsp[i].chain.get<1>().state =
            juce::dsp::IIR::Coefficients<float>::makePeakFilter(sampleRate, 1000.0f, 0.707f, 1.0f);
            
        mTrackDsp[i].chain.prepare(spec);
        mTrackDsp[i].pluginScratchBuffer.setSize(32, samplesPerBlock);
        mTrackDsp[i].dspCache.reset();
        for (int p = 0; p < mTrackDsp[i].numHostedPlugins; ++p) {
            auto* inst = mTrackDsp[i].hostedPlugins[p].instance;
            if (inst != nullptr) {
                try {
                    inst->prepareToPlay(sampleRate, samplesPerBlock);
                } catch (const std::exception& e) {
                    std::cerr << "Exception in prepareToPlay for plugin '" << mTrackDsp[i].hostedPlugins[p].id << "': " << e.what() << "\n";
                } catch (...) {
                    std::cerr << "Unknown exception in prepareToPlay for plugin '" << mTrackDsp[i].hostedPlugins[p].id << "'\n";
                }
            }
        }
    }
}

void AudioEngine::releaseResources() {
    mAudioCallbackIsActive.store(false, std::memory_order_release);
}

void AudioEngine::processCalibration(const juce::AudioBuffer<float>& inputBuffer, juce::AudioBuffer<float>& outputBuffer, int numSamples, CalibState calib) {
    outputBuffer.clear();
    if (calib == CalibState::TriggerClick) {
        int clickLength = std::min(50, numSamples);
        double sr = mSampleRate.load(std::memory_order_relaxed);
        float phaseDelta = 2.0f * juce::MathConstants<float>::pi * 1000.0f / static_cast<float>(sr);
        float phase = 0.0f;
        for (int s = 0; s < clickLength; ++s) {
            float val = std::sin(phase) * 0.8f;
            for (int c = 0; c < outputBuffer.getNumChannels(); ++c) outputBuffer.setSample(c, s, val);
            phase += phaseDelta;
        }
        mCalibOutputSampleCounter.store(numSamples, std::memory_order_relaxed);
        mCalibInputSampleCounter.store(-1, std::memory_order_relaxed);
        mCalibState.store(CalibState::WaitingForInput, std::memory_order_release);
    } else if (calib == CalibState::WaitingForInput) {
        processCalibrationInput(inputBuffer, numSamples);
    }
}

void AudioEngine::processCalibrationInput(const juce::AudioBuffer<float>& inputBuffer, int numSamples) {
    int baseOutIdx = mCalibOutputSampleCounter.load(std::memory_order_relaxed);
    mCalibOutputSampleCounter.store(baseOutIdx + numSamples, std::memory_order_relaxed);
    if (baseOutIdx > static_cast<int>(mSampleRate.load(std::memory_order_relaxed) * 2.0)) {
        mCalibInputSampleCounter.store(-1, std::memory_order_relaxed);
        mCalibState.store(CalibState::Idle, std::memory_order_release);
    } else if (inputBuffer.getNumChannels() > 0 && inputBuffer.getNumSamples() > 0) {
        const float* inputData = inputBuffer.getReadPointer(0);
        float thresh = mCalibThreshold.load(std::memory_order_relaxed);
        for (int s = 0; s < numSamples; ++s) {
            if (std::abs(inputData[s]) >= thresh) {
                mCalibInputSampleCounter.store(baseOutIdx + s, std::memory_order_relaxed);
                mCalibState.store(CalibState::Idle, std::memory_order_release);
                break;
            }
        }
    }
}

void AudioEngine::processLiveMidi(juce::MidiBuffer& midiMessages, const ProcessedTrackListState& tracksState) {
    if (tracksState.tracks.empty()) return;
    
    for (const auto metadata : midiMessages) {
        auto msg = metadata.getMessage();
        int msgChannel = msg.getChannel();
        
        for (int i = 0; i < static_cast<int>(tracksState.tracks.size()); ++i) {
            const auto& track = tracksState.tracks[i];
            if ((track.type == TrackType::Midi || track.type == TrackType::Drummer) && track.isArmed) {
                if (trackHasHostedInstrument(track.meterIndex)) continue;
                bool matches = (track.inputChannel == -1) || (msgChannel == track.inputChannel + 1);
                if (matches) {
                    if (msg.isNoteOn()) {
                        triggerNoteOn(&tracksState, track.meterIndex, msg.getNoteNumber(), msg.getFloatVelocity(), metadata.samplePosition);
                    } else if (msg.isNoteOff()) {
                        triggerNoteOff(&tracksState, track.meterIndex, msg.getNoteNumber(), metadata.samplePosition);
                    }
                }
            }
        }
    }
}

void AudioEngine::decayPeaksAndRecord(const juce::AudioBuffer<float>& inputBuffer, int numSamples) {
    for (int idx = 0; idx < kMaxTracks; ++idx) {
        float peak = mInputPeaks[idx].load(std::memory_order_relaxed);
        mInputPeaks[idx].store(peak * 0.95f, std::memory_order_relaxed);
    }
    processAudioRecording(inputBuffer, numSamples);
}

void AudioEngine::processAudioRecording(const juce::AudioBuffer<float>& inputBuffer, int numSamples) {
    if (inputBuffer.getNumChannels() > 0 && inputBuffer.getNumSamples() > 0) {
        const auto* recState = mRecordSnapshotHandler.get();
        if (recState != nullptr) {
            double currentPlayhead = mPlayheadBeats.load(std::memory_order_relaxed);
            double bpm = getBpm();
            double sr = mSampleRate.load(std::memory_order_relaxed);
            double beatsPerSample = (sr > 0.0 && bpm > 0.0) ? (bpm / (60.0 * sr)) : 0.0;
            
            for (const auto& recTrack : recState->tracks) {
                if (recTrack.writer != nullptr) {
                    int startSampleIndex = -1;
                    if (currentPlayhead >= recTrack.startBeat) {
                        startSampleIndex = 0;
                    } else if (beatsPerSample > 0.0) {
                        double endPlayhead = currentPlayhead + numSamples * beatsPerSample;
                        if (endPlayhead >= recTrack.startBeat) {
                            startSampleIndex = static_cast<int>(std::round((recTrack.startBeat - currentPlayhead) / beatsPerSample));
                            startSampleIndex = std::max(0, std::min(numSamples, startSampleIndex));
                        }
                    }
                    
                    if (startSampleIndex >= 0 && startSampleIndex < numSamples) {
                        int inputChan = recTrack.inputChannel % inputBuffer.getNumChannels();
                        const float* inputData = inputBuffer.getReadPointer(inputChan) + startSampleIndex;
                        const float* channels[1] = { inputData };
                        recTrack.writer->write(channels, numSamples - startSampleIndex);
                    }
                }
            }
        }
    }
}

void AudioEngine::accumulateInputMonitor(juce::AudioBuffer<float>& trackBuffer, const juce::AudioBuffer<float>& inputBuffer, int meterIdx, int numSamples) {
    int inputChan = meterIdx % inputBuffer.getNumChannels();
    const float* inputData = inputBuffer.getReadPointer(inputChan);
    for (int c = 0; c < trackBuffer.getNumChannels(); ++c) {
        float* destData = trackBuffer.getWritePointer(c);
        for (int s = 0; s < numSamples; ++s) {
            destData[s] += inputData[s];
        }
    }
}

void AudioEngine::updateTrackPeakMeter(const juce::AudioBuffer<float>& trackBuffer, int meterIdx, int numSamples) {
    float trackPeak = 0.0f;
    for (int c = 0; c < trackBuffer.getNumChannels(); ++c) {
        float chPeak = trackBuffer.getMagnitude(c, 0, numSamples);
        if (chPeak > trackPeak) trackPeak = chPeak;
    }
    float curPeak = mInputPeaks[meterIdx].load(std::memory_order_relaxed);
    mInputPeaks[meterIdx].store(std::max(trackPeak, curPeak), std::memory_order_relaxed);
}

void AudioEngine::renderSingleTrack(const ProcessedTrackInfo& track, const juce::AudioBuffer<float>& inputBuffer, juce::AudioBuffer<float>& outputBuffer, double startBeat, int numSamples, juce::AudioBuffer<float>& trackBuffer, bool anySoloed) {
    trackBuffer.clear();
    
    int meterIdx = track.meterIndex;
    if (meterIdx < 0 || meterIdx >= kMaxTracks) return;
    auto& trackDsp = mTrackDsp[meterIdx];
    
    bool hasHostedInstrument = false;
    juce::AudioPluginInstance* instrumentInstance = nullptr;
    int instrumentPluginIdx = -1;
    for (int p = 0; p < trackDsp.numHostedPlugins; ++p) {
        if (trackDsp.hostedPlugins[p].isInstrument && trackDsp.hostedPlugins[p].instance != nullptr) {
            if (!trackDsp.hostedPlugins[p].isFailed.load()) {
                hasHostedInstrument = true;
                instrumentInstance = trackDsp.hostedPlugins[p].instance;
                instrumentPluginIdx = p;
            }
            break;
        }
    }

    if (track.type == TrackType::Audio) {
        if (isPlaying()) {
            renderTrackAudioRegions(trackBuffer, track.id, startBeat, numSamples);
        }
        if (track.isArmed && inputBuffer.getNumChannels() > 0) {
            accumulateInputMonitor(trackBuffer, inputBuffer, track.meterIndex, numSamples);
        }
    } else if (track.type == TrackType::Midi || track.type == TrackType::Drummer) {
        if (hasHostedInstrument) {
            mTrackMidiBuffer.clear();
            if (mSendAllNotesOff.load(std::memory_order_relaxed)) {
                mTrackMidiBuffer.addEvent(juce::MidiMessage::controllerEvent(1, 120, 0), 0);
                mTrackMidiBuffer.addEvent(juce::MidiMessage::controllerEvent(1, 123, 0), 0);
            }
            double endBeat = startBeat + mTimeConverter.samplesToBeats(numSamples);
            
            const auto* midiState = mMidiSnapshotHandler.get();
            if (isPlaying() && midiState != nullptr) {
                double sr = getSampleRate();
                const std::vector<EngineMidiNote>* noteList = nullptr;
                for (const auto& trackMidi : midiState->tracks) {
                    if (trackMidi.trackId == track.id) {
                        noteList = &trackMidi.notes;
                        break;
                    }
                }
                if (noteList != nullptr && !noteList->empty()) {
                    auto& cursor = mCursors->pluginPlayCursors[meterIdx];
                    int listSize = static_cast<int>(noteList->size());
                    cursor.nextNoteIndex = std::clamp(cursor.nextNoteIndex, -1, listSize);
                    cursor.nextNoteOffSearchIndex = std::clamp(cursor.nextNoteOffSearchIndex, 0, listSize);

                    if (cursor.nextNoteIndex == -1) {
                        auto it = std::lower_bound(noteList->begin(), noteList->end(), startBeat, [](const EngineMidiNote& note, double beat) {
                            return note.startBeat < beat;
                        });
                        cursor.nextNoteIndex = static_cast<int>(std::distance(noteList->begin(), it));
                        cursor.nextNoteOffSearchIndex = 0;
                    }

                    while (cursor.nextNoteOffSearchIndex < cursor.nextNoteIndex && 
                           (*noteList)[cursor.nextNoteOffSearchIndex].endBeat < startBeat) {
                        cursor.nextNoteOffSearchIndex++;
                    }

                    int idx = cursor.nextNoteIndex;
                    while (idx < static_cast<int>(noteList->size())) {
                        const auto& note = (*noteList)[idx];
                        if (note.startBeat >= endBeat) {
                            break;
                        }
                        if (note.startBeat >= startBeat && note.startBeat < endBeat) {
                            int offset = static_cast<int>(mTimeConverter.beatsToSeconds(note.startBeat - startBeat) * sr);
                            mTrackMidiBuffer.addEvent(juce::MidiMessage::noteOn(1, note.pitch, note.velocity), std::clamp(offset, 0, numSamples - 1));
                        }
                        idx++;
                    }
                    cursor.nextNoteIndex = idx;

                    for (int i = cursor.nextNoteOffSearchIndex; i < cursor.nextNoteIndex; ++i) {
                        const auto& note = (*noteList)[i];
                        if (note.endBeat >= startBeat && note.endBeat < endBeat) {
                            int offset = static_cast<int>(mTimeConverter.beatsToSeconds(note.endBeat - startBeat) * sr);
                            mTrackMidiBuffer.addEvent(juce::MidiMessage::noteOff(1, note.pitch), std::clamp(offset, 0, numSamples - 1));
                        }
                    }
                }

                // Feed controller events to plugin MIDI buffer
                const std::vector<EngineMidiControllerEvent>* ctrlList = nullptr;
                for (const auto& trackMidi : midiState->tracks) {
                    if (trackMidi.trackId == track.id) {
                        ctrlList = &trackMidi.controllerEvents;
                        break;
                    }
                }
                if (ctrlList != nullptr && !ctrlList->empty()) {
                    auto& cursor = mCursors->pluginPlayCursors[meterIdx];
                    int listSize = static_cast<int>(ctrlList->size());
                    cursor.nextControllerIndex = std::clamp(cursor.nextControllerIndex, -1, listSize);
                    
                    if (cursor.nextControllerIndex == -1) {
                        auto it = std::lower_bound(ctrlList->begin(), ctrlList->end(), startBeat, [](const EngineMidiControllerEvent& evt, double beat) {
                            return evt.beat < beat;
                        });
                        cursor.nextControllerIndex = static_cast<int>(std::distance(ctrlList->begin(), it));
                    }
                    
                    int idx = cursor.nextControllerIndex;
                    while (idx < listSize) {
                        const auto& evt = (*ctrlList)[idx];
                        if (evt.beat >= endBeat) break;
                        if (evt.beat >= startBeat && evt.beat < endBeat) {
                            int offset = static_cast<int>(mTimeConverter.beatsToSeconds(evt.beat - startBeat) * sr);
                            int clampedOffset = std::clamp(offset, 0, numSamples - 1);
                            if (evt.type == 0) {
                                mTrackMidiBuffer.addEvent(juce::MidiMessage::controllerEvent(1, evt.num, static_cast<int>(evt.value)), clampedOffset);
                            } else if (evt.type == 1) {
                                int pbVal = static_cast<int>((evt.value + 1.0f) * 8191.5f);
                                pbVal = std::clamp(pbVal, 0, 16383);
                                mTrackMidiBuffer.addEvent(juce::MidiMessage::pitchWheel(1, pbVal), clampedOffset);
                            }
                        }
                        idx++;
                    }
                    cursor.nextControllerIndex = idx;
                }
            }
            if (track.isArmed) {
                for (const auto metadata : mIncomingMidiBuffer) {
                    auto msg = metadata.getMessage();
                    int msgChannel = msg.getChannel();
                    bool matches = (track.inputChannel == -1) || (msgChannel == track.inputChannel + 1);
                    if (matches) {
                        msg.setChannel(1);
                        mTrackMidiBuffer.addEvent(msg, metadata.samplePosition);
                    }
                }
            }
            int numInputChannels = instrumentInstance->getTotalNumInputChannels();
            int numOutputChannels = instrumentInstance->getTotalNumOutputChannels();
            int maxPluginChannels = std::max(numInputChannels, numOutputChannels);
            if (maxPluginChannels > 0 && track.meterIndex >= 0 && track.meterIndex < kMaxTracks) {
                int channelsToUse = std::min(maxPluginChannels, 32);
                int samples = numSamples;
                
                auto& scratch = mTrackDsp[track.meterIndex].pluginScratchBuffer;
                if (scratch.getNumSamples() < samples || scratch.getNumChannels() < channelsToUse) {
                    scratch.setSize(std::max(32, channelsToUse), std::max(512, samples), false, false, true);
                }
                
                scratch.clear(0, samples);
                
                int inputChannelsToCopy = std::min(numInputChannels, trackBuffer.getNumChannels());
                for (int c = 0; c < inputChannelsToCopy; ++c) {
                    mTrackDsp[track.meterIndex].pluginScratchBuffer.copyFrom(c, 0, trackBuffer.getReadPointer(c), samples);
                }
                
                juce::AudioBuffer<float> pluginBuffer (mTrackDsp[track.meterIndex].pluginScratchBuffer.getArrayOfWritePointers(), channelsToUse, samples);
                
                try {
                    instrumentInstance->processBlock(pluginBuffer, mTrackMidiBuffer);
                } catch (...) {
                    if (instrumentPluginIdx >= 0) {
                        trackDsp.hostedPlugins[instrumentPluginIdx].isFailed.store(true);
                    }
                }
                
                if (instrumentPluginIdx < 0 || !trackDsp.hostedPlugins[instrumentPluginIdx].isFailed.load()) {
                    int outputChannelsToCopy = std::min(numOutputChannels, trackBuffer.getNumChannels());
                    for (int c = 0; c < outputChannelsToCopy; ++c) {
                        trackBuffer.copyFrom(c, 0, pluginBuffer.getReadPointer(c), samples);
                    }
                }
            }
        } else {
            renderTrackSynth(trackBuffer, track.meterIndex, numSamples);
        }
    }
    if (track.meterIndex >= 0 && track.meterIndex < kMaxTracks) {
        bool isPlaying = mIsPlaying.load(std::memory_order_relaxed);
        bool isTailSilent = (!isPlaying && mStoppedSamplesCounter > 441000);
        if (!isTailSilent || track.isArmed) {
            applyTrackDsp(mTrackDsp[track.meterIndex], track, trackBuffer, startBeat);
        }
        updateTrackPeakMeter(trackBuffer, track.meterIndex, numSamples);
    }
    bool shouldMix = anySoloed ? (track.isSoloed && !track.isMuted) : !track.isMuted;
    if (shouldMix) {
        mixTrackBuffer(outputBuffer, trackBuffer, track.volumeDb, track.pan, track, startBeat);
    }
}

void AudioEngine::renderAndMixTracks(const ProcessedTrackListState& tracksState, const juce::AudioBuffer<float>& inputBuffer, juce::AudioBuffer<float>& outputBuffer, double startBeat, int numSamples) {
    if (tracksState.tracks.empty()) {
        for (auto& voice : mVoices) {
            if (voice.pitch >= 0 && voice.envelopeState != 0) voice.render(outputBuffer, numSamples);
        }
        if (isPlaying()) {
            renderTrackAudioRegions(outputBuffer, "", startBeat, numSamples);
        }
        return;
    }
    bool anySoloed = false;
    for (const auto& track : tracksState.tracks) {
        if (track.isSoloed) { anySoloed = true; break; }
    }
    int reqChannels = std::min(outputBuffer.getNumChannels(), kMaxOutputChannels);
    if (mTrackBuffer.getNumChannels() < reqChannels || mTrackBuffer.getNumSamples() < numSamples) {
        mTrackBuffer.setSize(reqChannels, numSamples, false, false, true);
    }
    for (const auto& track : tracksState.tracks) {
        renderSingleTrack(track, inputBuffer, outputBuffer, startBeat, numSamples, mTrackBuffer, anySoloed);
    }
}

void AudioEngine::processBlock(const juce::AudioBuffer<float>& inputBuffer, juce::AudioBuffer<float>& outputBuffer, juce::MidiBuffer& midiMessages) {
    double startMs = juce::Time::getMillisecondCounterHiRes();
    ScopedRealTimeTripwire tripwire;
    juce::ScopedNoDenormals nd;
    mLastProcessBlockTime.store(juce::Time::getMillisecondCounter(), std::memory_order_relaxed);
    
    mProcessBlockCount.fetch_add(1, std::memory_order_release);

    if (mMidiRecordingFlushRequested.load(std::memory_order_acquire)) {
        flushActiveMidiNotes();
        mMidiRecordingFlushRequested.store(false, std::memory_order_release);
    }

    if (auto* mm = juce::MessageManager::getInstanceWithoutCreating()) {
        if (mm->isThisTheMessageThread()) {
            updatePluginAutomationParametersMessageThread(mPlayheadBeats.load(std::memory_order_relaxed));
        }
    }

    int totalSamples = outputBuffer.getNumSamples();
    int prepBlockSize = mBlockSize.load(std::memory_order_relaxed);
    if (prepBlockSize <= 0) prepBlockSize = 512; // fallback

    if (totalSamples <= prepBlockSize) {
        processBlockInternal(inputBuffer, outputBuffer, midiMessages);
    } else {
        int numInputChannels = inputBuffer.getNumChannels();
        int numOutputChannels = outputBuffer.getNumChannels();
        
        juce::AudioBuffer<float> inputSlice;
        juce::AudioBuffer<float> outputSlice;
        
        int samplesProcessed = 0;
        while (samplesProcessed < totalSamples) {
            int sliceSamples = std::min(prepBlockSize, totalSamples - samplesProcessed);
            
            if (numInputChannels > 0 && inputBuffer.getArrayOfReadPointers() != nullptr) {
                inputSlice.setDataToReferTo(const_cast<float**>(inputBuffer.getArrayOfReadPointers()), numInputChannels, samplesProcessed, sliceSamples);
            } else {
                inputSlice.setSize(0, 0, false, false, true);
            }
            outputSlice.setDataToReferTo(outputBuffer.getArrayOfWritePointers(), numOutputChannels, samplesProcessed, sliceSamples);
            
            mSliceMidiBuffer.clear();
            mSliceMidiBuffer.addEvents(midiMessages, samplesProcessed, sliceSamples, -samplesProcessed);
            
            processBlockInternal(inputSlice, outputSlice, mSliceMidiBuffer);
            
            samplesProcessed += sliceSamples;
        }
    }

    double endMs = juce::Time::getMillisecondCounterHiRes();
    double timeSpent = (endMs - startMs) * 0.001;
    double sr = mSampleRate.load(std::memory_order_relaxed);
    if (sr > 0.0) {
        double blockDuration = static_cast<double>(totalSamples) / sr;
        if (blockDuration > 0.0) {
            double usage = timeSpent / blockDuration;
            double currentLoad = mCpuLoad.load(std::memory_order_relaxed);
            mCpuLoad.store(currentLoad * 0.9 + usage * 0.1, std::memory_order_relaxed);
        }
    }
}

void AudioEngine::processBlockInternal(const juce::AudioBuffer<float>& inputBuffer, juce::AudioBuffer<float>& outputBuffer, juce::MidiBuffer& midiMessages) {
    int numSamples = outputBuffer.getNumSamples();
    
    if (mClearVoicesRequested.exchange(false, std::memory_order_acq_rel)) {
        clearVoicesInternal();
    }
    
    mIncomingMidiBuffer.clear();
    mIncomingMidiBuffer.addEvents(midiMessages, 0, numSamples, 0);

    processRetireOverflow();
    processPluginActions();

    auto calib = mCalibState.load(std::memory_order_acquire);
    if (calib != CalibState::Idle) {
        processCalibration(inputBuffer, outputBuffer, numSamples, calib);
        return;
    }
    
    const auto* tracksState = mTrackSnapshotHandler.updateAndGet();
    const auto* midiState = mMidiSnapshotHandler.updateAndGet();
    const auto* audioState = mAudioSnapshotHandler.updateAndGet();
    const auto* recState = mRecordSnapshotHandler.updateAndGet();
    juce::ignoreUnused(audioState, recState);

    if (mAudioRecordingFlushRequested.load(std::memory_order_acquire)) {
        mAudioRecordingFlushRequested.store(false, std::memory_order_release);
    }

    uint64_t currentGen = midiState != nullptr ? midiState->generation : 0;
    if (currentGen != mLastMidiGeneration) {
        mLastMidiGeneration = currentGen;
        for (int i = 0; i < kMaxTracks; ++i) {
            mCursors->synthPlayCursors[i].nextNoteIndex = -1;
            mCursors->synthPlayCursors[i].nextNoteOffSearchIndex = 0;
            mCursors->synthPlayCursors[i].nextControllerIndex = -1;
            mCursors->pluginPlayCursors[i].nextNoteIndex = -1;
            mCursors->pluginPlayCursors[i].nextNoteOffSearchIndex = 0;
            mCursors->pluginPlayCursors[i].nextControllerIndex = -1;
            mCursors->trackAutomationCursors[i].numCursors = 0;
        }
    }

    bool isPlaying = mIsPlaying.load(std::memory_order_relaxed);
    if (isPlaying) {
        mStoppedSamplesCounter = 0;
    } else {
        mStoppedSamplesCounter += numSamples;
    }

    if (tracksState != nullptr) {
        processLiveMidi(midiMessages, *tracksState);
        processMidiInputQueue(*tracksState);
    }

    outputBuffer.clear();

    if (!isPlaying) {
        mLastEndBeat = 0.0;
        for (int idx = 0; idx < kMaxTracks; ++idx) {
            float peak = mInputPeaks[idx].load(std::memory_order_relaxed);
            mInputPeaks[idx].store(peak * 0.95f, std::memory_order_relaxed);
        }
        
        if (tracksState != nullptr) {
            renderAndMixTracks(*tracksState, inputBuffer, outputBuffer, 0.0, numSamples);
        }
        
        float masterGain = juce::Decibels::decibelsToGain(mMasterVolumeDb.load(std::memory_order_relaxed));
        outputBuffer.applyGain(masterGain);
        
        int numChannels = outputBuffer.getNumChannels();
        for (int chan = 0; chan < numChannels; ++chan) {
            float* channelData = outputBuffer.getWritePointer(chan);
            for (int s = 0; s < numSamples; ++s) {
                float x = channelData[s];
                if (x > 0.8f) {
                    channelData[s] = 0.8f + 0.2f * std::tanh((x - 0.8f) / 0.2f);
                } else if (x < -0.8f) {
                    channelData[s] = -0.8f + 0.2f * std::tanh((x + 0.8f) / 0.2f);
                }
            }
        }
        
        mSendAllNotesOff.store(false, std::memory_order_relaxed);
        return;
    }

    double startBeat = mPlayheadBeats.load(std::memory_order_relaxed);
    
    if (std::abs(startBeat - mLastEndBeat) > 0.0001) {
        clearVoicesInternal();
        for (int i = 0; i < kMaxTracks; ++i) {
            mCursors->synthPlayCursors[i].nextNoteIndex = -1;
            mCursors->synthPlayCursors[i].nextNoteOffSearchIndex = 0;
            mCursors->synthPlayCursors[i].nextControllerIndex = -1;
            mCursors->pluginPlayCursors[i].nextNoteIndex = -1;
            mCursors->pluginPlayCursors[i].nextNoteOffSearchIndex = 0;
            mCursors->pluginPlayCursors[i].nextControllerIndex = -1;
            mCursors->trackAutomationCursors[i].numCursors = 0;
        }
    }
    
    double endBeat = startBeat + mTimeConverter.samplesToBeats(numSamples);
    if (midiState != nullptr) {
        processMidiNotes(midiState, startBeat, endBeat, numSamples);
    }
    
    renderTestOscillator(outputBuffer, numSamples);
    decayPeaksAndRecord(inputBuffer, numSamples);
    if (tracksState != nullptr) {
        renderAndMixTracks(*tracksState, inputBuffer, outputBuffer, startBeat, numSamples);
    }
    renderMetronomeClick(outputBuffer, numSamples, startBeat, endBeat);
    mPlayheadBeats.store(endBeat, std::memory_order_relaxed);
    mLastEndBeat = endBeat;
    
    float masterGain = juce::Decibels::decibelsToGain(mMasterVolumeDb.load(std::memory_order_relaxed));
    outputBuffer.applyGain(masterGain);
    
    int numChannels = outputBuffer.getNumChannels();
    for (int chan = 0; chan < numChannels; ++chan) {
        float* channelData = outputBuffer.getWritePointer(chan);
        for (int s = 0; s < numSamples; ++s) {
            float x = channelData[s];
            if (x > 0.8f) {
                channelData[s] = 0.8f + 0.2f * std::tanh((x - 0.8f) / 0.2f);
            } else if (x < -0.8f) {
                channelData[s] = -0.8f + 0.2f * std::tanh((x + 0.8f) / 0.2f);
            }
        }
    }
    
    mSendAllNotesOff.store(false, std::memory_order_relaxed);
}

void AudioEngine::renderTestOscillator(juce::AudioBuffer<float>& buffer, int numSamples) {
    float freq = mTestOscFrequency.load(std::memory_order_relaxed);
    if (freq <= 0.0f) return;
    double sr = mSampleRate.load(std::memory_order_relaxed);
    float phaseDelta = 2.0f * juce::MathConstants<float>::pi * freq / static_cast<float>(sr);
    int numChannels = buffer.getNumChannels();
    for (int sample = 0; sample < numSamples; ++sample) {
        float value = std::sin(mTestOscPhase) * 0.2f;
        for (int chan = 0; chan < numChannels; ++chan) {
            buffer.setSample(chan, sample, value);
        }
        mTestOscPhase += phaseDelta;
        if (mTestOscPhase >= 2.0f * juce::MathConstants<float>::pi) {
            mTestOscPhase -= 2.0f * juce::MathConstants<float>::pi;
        }
    }
}

void AudioEngine::renderMetronomeClick(juce::AudioBuffer<float>& buffer, int numSamples, double startBeat, double endBeat) {
    if (!mMetronomeEnabled.load(std::memory_order_relaxed)) return;
    
    double nextBeat = std::floor(startBeat) + 1.0;
    if (startBeat < nextBeat && endBeat >= nextBeat) {
        double beatsToBoundary = nextBeat - startBeat;
        mMetronomeClickOffset = std::clamp(static_cast<int>(mTimeConverter.beatsToSamples(beatsToBoundary)), 0, numSamples - 1);
        mMetronomeClickActive = true;
        mMetronomeClickSampleCount = 0;
        mMetronomeClickPitch = (static_cast<int>(nextBeat) % 4 == 0) ? 1200.0f : 800.0f;
    }
    
    if (mMetronomeClickActive) {
        double sr = mSampleRate.load(std::memory_order_relaxed);
        float phaseDelta = 2.0f * juce::MathConstants<float>::pi * mMetronomeClickPitch / static_cast<float>(sr);
        
        int startS = mMetronomeClickOffset;
        mMetronomeClickOffset = 0;
        
        int clickLength = static_cast<int>(sr * 0.05); // 50ms click
        
        for (int s = startS; s < numSamples; ++s) {
            if (mMetronomeClickSampleCount >= clickLength) {
                mMetronomeClickActive = false;
                break;
            }
            
            float env = 1.0f - (static_cast<float>(mMetronomeClickSampleCount) / static_cast<float>(clickLength));
            float val = std::sin(mMetronomeClickSampleCount * phaseDelta) * env * 0.4f;
            
            for (int c = 0; c < buffer.getNumChannels(); ++c) {
                buffer.addSample(c, s, val);
            }
            
            mMetronomeClickSampleCount++;
        }
    }
}

void AudioEngine::updateMidiNotes(const std::vector<EngineMidiNote>& notes, const std::vector<EngineMidiControllerEvent>& controllers) {
    auto* newState = new EngineMidiState();
    newState->notes = notes;
    newState->generation = ++mMidiGeneration;
    
    std::map<std::string, std::vector<EngineMidiNote>> groups;
    for (const auto& note : notes) {
        groups[note.trackId].push_back(note);
    }
    
    std::map<std::string, std::vector<EngineMidiControllerEvent>> ctrlGroups;
    for (const auto& ctrl : controllers) {
        ctrlGroups[ctrl.trackId].push_back(ctrl);
    }
    
    std::vector<std::string> trackIds;
    auto addTrackId = [&](const std::string& id) {
        if (std::find(trackIds.begin(), trackIds.end(), id) == trackIds.end()) {
            trackIds.push_back(id);
        }
    };
    for (const auto& pair : groups) addTrackId(pair.first);
    for (const auto& pair : ctrlGroups) addTrackId(pair.first);
    
    for (const auto& tid : trackIds) {
        auto notesVec = groups[tid];
        std::sort(notesVec.begin(), notesVec.end(), [](const EngineMidiNote& a, const EngineMidiNote& b) {
            if (a.startBeat != b.startBeat) return a.startBeat < b.startBeat;
            return a.endBeat < b.endBeat;
        });
        
        auto ctrlsVec = ctrlGroups[tid];
        std::sort(ctrlsVec.begin(), ctrlsVec.end(), [](const EngineMidiControllerEvent& a, const EngineMidiControllerEvent& b) {
            return a.beat < b.beat;
        });
        
        newState->tracks.push_back({ tid, std::move(notesVec), std::move(ctrlsVec) });
    }
    
    mMidiSnapshotHandler.publish(newState);
}

void AudioEngine::clearVoices() {
    mClearVoicesRequested.store(true, std::memory_order_release);
}

void AudioEngine::clearVoicesInternal() {
    double sr = mSampleRate.load(std::memory_order_relaxed);
    if (sr <= 0.0) sr = 44100.0;
    float fastRelease = 0.005f; // 5 ms fade-out to prevent clicks
    for (auto& voice : mVoices) {
        voice.sustainHeld = false;
        if (voice.pitch >= 0 && voice.envelopeState != 0) {
            voice.stop(sr, fastRelease, 0);
            voice.envelopeState = 4; // Force Release state immediately
            voice.stopSampleOffset = -1;
        }
    }
    for (int i = 0; i < kMaxTracks; ++i) {
        mTrackPitchBend[i] = 0.0f;
        mTrackSustainPedal[i] = false;
    }
    mSendAllNotesOff.store(true, std::memory_order_relaxed);
}

bool AudioEngine::trackHasHostedInstrument(int meterIndex) const {
    if (meterIndex >= 0 && meterIndex < kMaxTracks) {
        const auto& trackDsp = mTrackDsp[meterIndex];
        for (int p = 0; p < trackDsp.numHostedPlugins; ++p) {
            if (trackDsp.hostedPlugins[p].isInstrument && trackDsp.hostedPlugins[p].instance != nullptr) {
                return true;
            }
        }
    }
    return false;
}

void AudioEngine::processMidiNotes(const EngineMidiState* midiState, double startBeat, double endBeat, int numSamples) {
    double sr = mSampleRate.load(std::memory_order_relaxed);
    const auto* tracksState = mTrackSnapshotHandler.get();
    if (tracksState == nullptr || tracksState->tracks.empty() || midiState == nullptr) {
        return;
    }

    for (int trackIndex = 0; trackIndex < static_cast<int>(tracksState->tracks.size()); ++trackIndex) {
        if (trackIndex >= kMaxTracks) break;
        const auto& track = tracksState->tracks[trackIndex];
        if (trackHasHostedInstrument(track.meterIndex)) continue;

        int meterIdx = track.meterIndex;
        if (meterIdx < 0 || meterIdx >= kMaxTracks) continue;

        // Process controller events for this track
        const std::vector<EngineMidiControllerEvent>* ctrlList = nullptr;
        for (const auto& trackMidi : midiState->tracks) {
            if (trackMidi.trackId == track.id) {
                ctrlList = &trackMidi.controllerEvents;
                break;
            }
        }
        if (ctrlList != nullptr && !ctrlList->empty()) {
            auto& cursor = mCursors->synthPlayCursors[meterIdx];
            int listSize = static_cast<int>(ctrlList->size());
            cursor.nextControllerIndex = std::clamp(cursor.nextControllerIndex, -1, listSize);
            
            if (cursor.nextControllerIndex == -1) {
                auto it = std::lower_bound(ctrlList->begin(), ctrlList->end(), startBeat, [](const EngineMidiControllerEvent& evt, double beat) {
                    return evt.beat < beat;
                });
                cursor.nextControllerIndex = static_cast<int>(std::distance(ctrlList->begin(), it));
            }
            
            int idx = cursor.nextControllerIndex;
            while (idx < listSize) {
                const auto& evt = (*ctrlList)[idx];
                if (evt.beat >= endBeat) break;
                if (evt.beat >= startBeat && evt.beat < endBeat) {
                    if (evt.type == 0) { // CC
                        if (evt.num == 64) { // Sustain pedal
                            bool down = (evt.value >= 64.0f);
                            mTrackSustainPedal[meterIdx] = down;
                            if (!down) {
                                float r = track.synthRelease;
                                int offset = static_cast<int>(mTimeConverter.beatsToSeconds(evt.beat - startBeat) * sr);
                                for (auto& voice : mVoices) {
                                    if (voice.trackIndex == meterIdx && voice.sustainHeld) {
                                        voice.sustainHeld = false;
                                        voice.stop(sr, r, std::clamp(offset, 0, numSamples - 1));
                                    }
                                }
                            }
                        }
                    } else if (evt.type == 1) { // PitchBend
                        mTrackPitchBend[meterIdx] = evt.value;
                    }
                }
                idx++;
            }
            cursor.nextControllerIndex = idx;
        }

        const std::vector<EngineMidiNote>* noteList = nullptr;
        for (const auto& trackMidi : midiState->tracks) {
            if (trackMidi.trackId == track.id) {
                noteList = &trackMidi.notes;
                break;
            }
        }
        if (noteList == nullptr || noteList->empty()) continue;

        auto& cursor = mCursors->synthPlayCursors[meterIdx];
        int listSize = static_cast<int>(noteList->size());
        cursor.nextNoteIndex = std::clamp(cursor.nextNoteIndex, -1, listSize);
        cursor.nextNoteOffSearchIndex = std::clamp(cursor.nextNoteOffSearchIndex, 0, listSize);

        if (cursor.nextNoteIndex == -1) {
            auto it = std::lower_bound(noteList->begin(), noteList->end(), startBeat, [](const EngineMidiNote& note, double beat) {
                return note.startBeat < beat;
            });
            cursor.nextNoteIndex = static_cast<int>(std::distance(noteList->begin(), it));
            cursor.nextNoteOffSearchIndex = 0;
        }

        while (cursor.nextNoteOffSearchIndex < cursor.nextNoteIndex && 
               (*noteList)[cursor.nextNoteOffSearchIndex].endBeat < startBeat) {
            cursor.nextNoteOffSearchIndex++;
        }

        int idx = cursor.nextNoteIndex;
        while (idx < static_cast<int>(noteList->size())) {
            const auto& note = (*noteList)[idx];
            if (note.startBeat >= endBeat) {
                break;
            }
            if (note.startBeat >= startBeat && note.startBeat < endBeat) {
                int offset = static_cast<int>(mTimeConverter.beatsToSeconds(note.startBeat - startBeat) * sr);
                triggerNoteOn(tracksState, meterIdx, note.pitch, note.velocity, std::clamp(offset, 0, numSamples - 1), note.pitchOffsetCents);
            }
            idx++;
        }
        cursor.nextNoteIndex = idx;

        for (int i = cursor.nextNoteOffSearchIndex; i < cursor.nextNoteIndex; ++i) {
            const auto& note = (*noteList)[i];
            if (note.endBeat >= startBeat && note.endBeat < endBeat) {
                int offset = static_cast<int>(mTimeConverter.beatsToSeconds(note.endBeat - startBeat) * sr);
                triggerNoteOff(tracksState, meterIdx, note.pitch, std::clamp(offset, 0, numSamples - 1));
            }
        }
    }
}

int AudioEngine::stealVoice() const {
    int bestStealIndex = -1;
    float lowestAmp = 999.0f;
    for (int i = 0; i < kMaxVoices; ++i) {
        float score = mVoices[i].amplitude;
        if (mVoices[i].envelopeState == 4) score -= 10.0f;
        if (score < lowestAmp) {
            lowestAmp = score;
            bestStealIndex = i;
        }
    }
    return bestStealIndex;
}

void AudioEngine::triggerNoteOn(const ProcessedTrackListState* tracksState, int trackMeterIndex, int pitch, float velocity, int offset, double pitchOffsetCents) {
    double sr = mSampleRate.load(std::memory_order_relaxed);
    float a = mAttack.load(std::memory_order_relaxed);
    float d = mDecay.load(std::memory_order_relaxed);
    float s = mSustain.load(std::memory_order_relaxed);
    float r = mRelease.load(std::memory_order_relaxed);
    int ws = mWaveShape.load(std::memory_order_relaxed);
    if (tracksState != nullptr) {
        for (const auto& t : tracksState->tracks) {
            if (t.meterIndex == trackMeterIndex) {
                a = t.synthAttack; d = t.synthDecay; s = t.synthSustain; r = t.synthRelease; ws = t.synthWaveShape;
                break;
            }
        }
    }
    for (auto& voice : mVoices) {
        if (voice.pitch == pitch && voice.trackIndex == trackMeterIndex) voice.stop(sr, r, offset);
    }
    if (ws == 4) {
        if (triggerSampledNote(trackMeterIndex, pitch, velocity, offset, a, d, s, r, pitchOffsetCents)) return;
    }
    for (auto& voice : mVoices) {
        if (voice.pitch == -1 || voice.envelopeState == 0) {
            voice.start(pitch, velocity, sr, offset, a, d, s, r, ws, pitchOffsetCents);
            voice.trackIndex = trackMeterIndex; return;
        }
    }
    int stealIdx = stealVoice();
    if (stealIdx >= 0) {
        mVoices[stealIdx].start(pitch, velocity, sr, offset, a, d, s, r, ws, pitchOffsetCents);
        mVoices[stealIdx].trackIndex = trackMeterIndex;
    }
}

void AudioEngine::triggerNoteOff(const ProcessedTrackListState* tracksState, int trackMeterIndex, int pitch, int offset) {
    double sr = mSampleRate.load(std::memory_order_relaxed);
    float r = mRelease.load(std::memory_order_relaxed);
    
    if (tracksState != nullptr) {
        for (const auto& t : tracksState->tracks) {
            if (t.meterIndex == trackMeterIndex) {
                r = t.synthRelease;
                break;
            }
        }
    }
    
    for (auto& voice : mVoices) {
        if (voice.pitch == pitch && voice.trackIndex == trackMeterIndex) {
            if (trackMeterIndex >= 0 && trackMeterIndex < kMaxTracks && mTrackSustainPedal[trackMeterIndex]) {
                voice.sustainHeld = true;
            } else {
                voice.stop(sr, r, offset);
            }
        }
    }
}

bool AudioEngine::isPitchActive(int pitch) const {
    for (const auto& voice : mVoices) {
        if (voice.pitch == pitch && voice.amplitude > 0.001f) {
            return true;
        }
    }
    return false;
}

void AudioEngine::setPlaying(bool play) {
    mIsPlaying.store(play, std::memory_order_relaxed);
    if (!play) {
        clearVoices();
    } else {
        double beat = mPlayheadBeats.load(std::memory_order_relaxed);
        if (mMetronomeEnabled.load(std::memory_order_relaxed) && std::abs(beat - std::round(beat)) < 0.001) {
            mMetronomeClickActive = true;
            mMetronomeClickSampleCount = 0;
            mMetronomeClickPitch = (static_cast<int>(std::round(beat)) % 4 == 0) ? 1200.0f : 800.0f;
            mMetronomeClickOffset = 0;
        }
    }
}

void AudioEngine::setRecording(bool record) {
    mIsRecording.store(record, std::memory_order_relaxed);
    if (record) {
        startMidiRecording();
    }
}

void AudioEngine::setBpm(double bpm) {
    mTimeConverter.setBpm(bpm);
}

void AudioEngine::setPlayheadBeats(double beats) {
    mPlayheadBeats.store(beats, std::memory_order_relaxed);
}

void AudioEngine::setTestOscillatorFrequency(float hz) {
    mTestOscFrequency.store(hz, std::memory_order_relaxed);
}

ProcessedInsert AudioEngine::processInsertEffect(const InsertEffect& fx, double sr) {
    ProcessedInsert pi;
    pi.id = fx.id;
    pi.type = fx.type;
    pi.parameters = fx.parameters;
    
    if (fx.type == EffectType::EQ) {
        pi.eqHpFreq = fx.parameters.count("hp_freq") ? fx.parameters.at("hp_freq") : 20.0f;
        pi.eqHpQ = fx.parameters.count("hp_q") ? fx.parameters.at("hp_q") : 0.707f;
        pi.eqPeakFreq = fx.parameters.count("peak_freq") ? fx.parameters.at("peak_freq") : 1000.0f;
        pi.eqPeakQ = fx.parameters.count("peak_q") ? fx.parameters.at("peak_q") : 0.707f;
        pi.eqPeakGain = fx.parameters.count("peak_gain") ? fx.parameters.at("peak_gain") : 0.0f;
        
        pi.hpCoefficients = juce::dsp::IIR::Coefficients<float>::makeHighPass(sr, pi.eqHpFreq, pi.eqHpQ);
        pi.peakCoefficients = juce::dsp::IIR::Coefficients<float>::makePeakFilter(sr, pi.eqPeakFreq, pi.eqPeakQ, std::pow(10.0f, pi.eqPeakGain / 20.0f));
    } else if (fx.type == EffectType::Compressor) {
        pi.compThreshold = fx.parameters.count("threshold") ? fx.parameters.at("threshold") : 0.0f;
        pi.compRatio = fx.parameters.count("ratio") ? fx.parameters.at("ratio") : 2.0f;
        pi.compAttack = fx.parameters.count("attack") ? fx.parameters.at("attack") : 20.0f;
        pi.compRelease = fx.parameters.count("release") ? fx.parameters.at("release") : 250.0f;
    } else if (fx.type == EffectType::Reverb) {
        pi.reverbRoomSize = fx.parameters.count("room_size") ? fx.parameters.at("room_size") : 0.5f;
        pi.reverbDamping = fx.parameters.count("damping") ? fx.parameters.at("damping") : 0.5f;
        pi.reverbWetLevel = fx.parameters.count("wet_level") ? fx.parameters.at("wet_level") : 0.3f;
        pi.reverbDryLevel = fx.parameters.count("dry_level") ? fx.parameters.at("dry_level") : 0.7f;
        pi.reverbWidth = fx.parameters.count("width") ? fx.parameters.at("width") : 1.0f;
    }
    return pi;
}

inline ProcessedAutomationLane parseAutomationLane(const AutomationLane& lane) {
    ProcessedAutomationLane pl;
    pl.parameterId = lane.parameterId;
    pl.points = lane.points;
    
    if (lane.parameterId == "volume") {
        pl.isVolume = true;
    } else if (lane.parameterId == "pan") {
        pl.isPan = true;
    } else if (lane.parameterId.rfind("insert_", 0) == 0) { // starts with "insert_"
        pl.isInsert = true;
        std::string s = lane.parameterId.substr(7); // past "insert_"
        size_t nextUnderscore = s.find('_');
        if (nextUnderscore != std::string::npos) {
            try {
                pl.insertIndex = std::stoi(s.substr(0, nextUnderscore));
                pl.insertParamName = s.substr(nextUnderscore + 1);
            } catch (...) {
                pl.isInsert = false;
            }
        } else {
            pl.isInsert = false;
        }
    } else if (lane.parameterId.rfind("plugin_", 0) == 0) { // starts with "plugin_"
        pl.isPlugin = true;
        std::string s = lane.parameterId.substr(7); // past "plugin_"
        size_t lastUnderscore = s.rfind('_');
        if (lastUnderscore != std::string::npos) {
            try {
                pl.pluginId = s.substr(0, lastUnderscore);
                pl.pluginParamIndex = std::stoi(s.substr(lastUnderscore + 1));
            } catch (...) {
                pl.isPlugin = false;
            }
        } else {
            pl.isPlugin = false;
        }
    }
    return pl;
}

void AudioEngine::updateTracks(const std::vector<EngineTrackInfo>& tracks) {
    auto* newSnapshot = new ProcessedTrackListState();
    double sr = mSampleRate.load(std::memory_order_relaxed);
    if (sr <= 0.0) sr = 44100.0;
    
    for (const auto& t : tracks) {
        ProcessedTrackInfo pt{
            t.id, t.type, t.isArmed, t.isMuted, t.isSoloed, t.volumeDb, t.pan, t.meterIndex, {},
            t.synthAttack, t.synthDecay, t.synthSustain, t.synthRelease, t.synthWaveShape, {},
            t.inputChannel
        };
        for (const auto& lane : t.automationLanes) {
            pt.automationLanes.push_back(parseAutomationLane(lane));
        }
        for (const auto& fx : t.inserts) {
            pt.inserts.push_back(processInsertEffect(fx, sr));
        }
        newSnapshot->tracks.push_back(pt);
    }
    mTrackSnapshotHandler.publish(newSnapshot);
}

int AudioEngine::getOrCreateMeterIndex(const std::string& trackId) {
    auto it = mTrackMeterMap.find(trackId);
    if (it != mTrackMeterMap.end()) {
        return it->second;
    }
    
    std::vector<bool> usedIndices(kMaxTracks, false);
    for (const auto& pair : mTrackMeterMap) {
        if (pair.second >= 0 && pair.second < kMaxTracks) {
            usedIndices[pair.second] = true;
        }
    }
    
    for (int i = 0; i < kMaxTracks; ++i) {
        if (!usedIndices[i]) {
            mTrackMeterMap[trackId] = i;
            mInputPeaks[i].store(0.0f, std::memory_order_relaxed);
            return i;
        }
    }
    return -1;
}

float AudioEngine::getTrackInputPeak(int meterIndex) const {
    if (meterIndex >= 0 && meterIndex < kMaxTracks) {
        return mInputPeaks[meterIndex].load(std::memory_order_relaxed);
    }
    return 0.0f;
}

int AudioEngine::getMeterIndexForTrack(std::string_view trackId) const {
    for (const auto& pair : mTrackMeterMap) {
        if (pair.first == trackId) {
            return pair.second;
        }
    }
    return -1;
}

void AudioEngine::startAudioRecording(const std::map<std::string, RecordingFileInfo>& recordingInfo, double startBeat) {
    // 1. Prepare writers outside the lock
    std::vector<RecordingTrack> tempWriters;
    std::vector<EngineRecordTrackInfo> activeTracks;
    
    double sampleRate = mSampleRate.load(std::memory_order_relaxed);
    if (sampleRate <= 0.0) sampleRate = 44100.0;
    
    for (const auto& [trackId, info] : recordingInfo) {
        juce::File file(info.filePath);
        if (file.existsAsFile()) {
            file.deleteFile();
        }
        
        auto fileStream = std::make_unique<juce::FileOutputStream>(file);
        if (fileStream && fileStream->openedOk()) {
            juce::WavAudioFormat wavFormat;
            auto writer = wavFormat.createWriterFor(fileStream.release(), sampleRate, 1, 16, {}, 0);
            if (writer != nullptr) {
                auto threadedWriter = std::shared_ptr<juce::AudioFormatWriter::ThreadedWriter>(
                    new juce::AudioFormatWriter::ThreadedWriter(writer, mRecordThread, 32768)
                );
                
                EngineRecordTrackInfo recTrack;
                recTrack.trackId = trackId;
                recTrack.inputChannel = info.inputChannel;
                recTrack.writer = threadedWriter;
                recTrack.startBeat = startBeat;
                activeTracks.push_back(recTrack);
                
                tempWriters.push_back({
                    trackId,
                    info.inputChannel,
                    threadedWriter,
                    info.filePath,
                    startBeat
                });
            }
        }
    }
    
    // 2. Publish to the snapshot handler
    mCurrentWriters = std::move(tempWriters);
    EngineRecordState* newState = new EngineRecordState();
    newState->tracks = activeTracks;
    mRecordSnapshotHandler.publish(newState);
}

void AudioEngine::stopAudioRecording(std::vector<RecordedAudioFile>& recordedFiles) {
    mRecordSnapshotHandler.publish(new EngineRecordState());

    bool callbackWasActive = false;
    if (mAudioCallbackIsActive.load(std::memory_order_acquire)) {
        mAudioRecordingFlushRequested.store(true, std::memory_order_release);
        int timeout = 100; // max 100ms
        while (timeout > 0 && mAudioRecordingFlushRequested.load(std::memory_order_acquire)) {
            juce::Thread::sleep(1);
            timeout--;
        }
        if (mAudioRecordingFlushRequested.load(std::memory_order_acquire)) {
            mAudioRecordingFlushRequested.store(false, std::memory_order_release);
            if (mStopCallback) {
                mStopCallback();
            }
            mAudioCallbackIsActive.store(false, std::memory_order_release);
        } else {
            callbackWasActive = true;
        }
    }

    if (callbackWasActive) {
        // Wait for the snapshot references to be fully retired and reclaimed, dropping use_count to 1
        int timeout = 100;
        while (timeout > 0) {
            mRecordSnapshotHandler.reclaim();
            bool stillActive = false;
            for (const auto& recTrack : mCurrentWriters) {
                if (recTrack.writer.use_count() > 1) {
                    stillActive = true;
                    break;
                }
            }
            if (!stillActive) {
                break;
            }
            juce::Thread::sleep(1);
            timeout--;
        }
    } else {
        mRecordSnapshotHandler.updateAndGet();
        mRecordSnapshotHandler.reclaim();
    }

    for (auto& recTrack : mCurrentWriters) {
        double duration = 0.0;
        recTrack.writer.reset();
        
        juce::File wavFile(recTrack.filePath);
        if (wavFile.existsAsFile()) {
            juce::AudioFormatManager fm;
            fm.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(wavFile));
            if (reader != nullptr) {
                duration = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
            }
        }
        
        recordedFiles.push_back({
            recTrack.trackId,
            recTrack.filePath,
            recTrack.startBeat,
            duration
        });
    }
    
    mCurrentWriters.clear();
}

void AudioEngine::startMidiRecording() {
    // Clear active recording notes array (100% allocation-free)
    for (int t = 0; t < kMaxTracks; ++t) {
        for (int p = 0; p < 128; ++p) {
            mActiveRecordingNotes[t][p] = { -1.0, 0.0f, false };
        }
    }
    
    // Drain handoff queue (consumer = message thread, safe to drain here)
    QueuedRecordedMidiNote dummyNote;
    while (mRecordedMidiNotesQueue.pop(dummyNote)) {}
}

void AudioEngine::stopMidiRecording(std::vector<RecordedMidiNote>& recordedNotes) {
    mIsRecording.store(false, std::memory_order_release);
    
    if (mAudioCallbackIsActive.load(std::memory_order_acquire)) {
        mMidiRecordingFlushRequested.store(true, std::memory_order_release);
        int timeout = 100; // max 100ms
        while (timeout > 0 && mMidiRecordingFlushRequested.load(std::memory_order_acquire)) {
            juce::Thread::sleep(1);
            timeout--;
        }
        if (mMidiRecordingFlushRequested.load(std::memory_order_acquire)) {
            mMidiRecordingFlushRequested.store(false, std::memory_order_release);
            if (mStopCallback) {
                mStopCallback();
            }
            mAudioCallbackIsActive.store(false, std::memory_order_release);
            drainUnconsumedMidiInput();
            flushActiveMidiNotes();
        }
    } else {
        drainUnconsumedMidiInput();
        flushActiveMidiNotes();
    }
    
    // Pop all finished notes from queue
    QueuedRecordedMidiNote note;
    while (mRecordedMidiNotesQueue.pop(note)) {
        std::string trackId = "";
        const auto* tracksState = mTrackSnapshotHandler.getLatest();
        if (tracksState != nullptr) {
            for (const auto& track : tracksState->tracks) {
                if (track.meterIndex == note.trackMeterIndex) {
                    trackId = track.id;
                    break;
                }
            }
        }
        if (!trackId.empty()) {
            recordedNotes.push_back({ trackId, note.pitch, note.startBeat, note.lengthBeats, note.velocity });
        }
    }
}

void AudioEngine::recordIncomingMidiMessage(const juce::MidiMessage& message, int deviceIndex) {
    if (message.getRawDataSize() > 8) return;
    double currentBeat = getPlayheadBeats();
    LiveMidiMessage liveMsg{ message, deviceIndex, currentBeat };
    // Protect push using critical section so multiple MIDI devices can concurrently push safely
    const juce::ScopedLock sl(mMidiInputQueueLock);
    if (!mMidiInputQueue.push(liveMsg)) {
        mMidiInputQueueOverflow.store(true, std::memory_order_relaxed);
    }
}

void AudioEngine::setDeviceLatency(int inputLatency, int outputLatency) {
    mInputLatency.store(inputLatency, std::memory_order_relaxed);
    mOutputLatency.store(outputLatency, std::memory_order_relaxed);
}

void AudioEngine::startLatencyCalibration() {
    mCalibInputSampleCounter.store(-1, std::memory_order_relaxed);
    mCalibOutputSampleCounter.store(0, std::memory_order_relaxed);
    mCalibState.store(CalibState::TriggerClick, std::memory_order_release);
}

std::shared_ptr<juce::AudioBuffer<float>> AudioEngine::getAudioBuffer(const std::string& filePath) const {
    auto* state = mAudioSnapshotHandler.getLatest();
    if (state != nullptr) {
        auto it = state->fileBuffers.find(filePath);
        if (it != state->fileBuffers.end()) return it->second;
    }
    return nullptr;
}

double AudioEngine::getFileSampleRate(const std::string& filePath) const {
    auto* state = mAudioSnapshotHandler.getLatest();
    if (state != nullptr) {
        auto it = state->fileSampleRates.find(filePath);
        if (it != state->fileSampleRates.end()) return it->second;
    }
    return getSampleRate();
}

void AudioEngine::updateAudioRegions(const std::vector<EngineAudioRegion>& regions) {
    const auto* active = mAudioSnapshotHandler.getLatest();
    auto* newSnapshot = new EngineAudioState();
    
    if (active != nullptr) {
        newSnapshot->fileBuffers = active->fileBuffers;
        newSnapshot->fileSampleRates = active->fileSampleRates;
    }
    
    std::set<std::string> referencedFiles;
    for (const auto& r : regions) {
        referencedFiles.insert(r.filePath);
    }
    
    for (const auto& path : referencedFiles) {
        if (newSnapshot->fileBuffers.find(path) == newSnapshot->fileBuffers.end()) {
            juce::File file(path);
            if (!juce::File::isAbsolutePath(path)) {
                file = juce::File::getCurrentWorkingDirectory().getChildFile(path);
            }
            
            // S-4: Reject UNC paths in the engine
            juce::String fullPath = file.getFullPathName();
            if (fullPath.startsWith("\\\\") || fullPath.startsWith("//")) {
                continue;
            }
            
            std::unique_ptr<juce::AudioFormatReader> reader(mFormatManager.createReaderFor(file));
            if (reader != nullptr) {
                // S-4: Cap sample length (600,000,000 samples) and channel count (64)
                juce::int64 maxSamples = 600000000;
                int maxChannels = 64;
                if (reader->lengthInSamples > maxSamples || reader->numChannels > maxChannels) {
                    continue;
                }
                
                try {
                    auto buffer = std::make_shared<juce::AudioBuffer<float>>(
                        static_cast<int>(reader->numChannels),
                        static_cast<int>(reader->lengthInSamples)
                    );
                    reader->read(buffer.get(), 0, static_cast<int>(reader->lengthInSamples), 0, true, true);
                    
                    newSnapshot->fileBuffers[path] = buffer;
                    newSnapshot->fileSampleRates[path] = reader->sampleRate;
                } catch (const std::bad_alloc&) {
                    // Safe recovery if memory allocation fails (S-4)
                    continue;
                }
            }
        }
    }
    
    for (auto it = newSnapshot->fileBuffers.begin(); it != newSnapshot->fileBuffers.end();) {
        if (referencedFiles.find(it->first) == referencedFiles.end()) {
            newSnapshot->fileSampleRates.erase(it->first);
            it = newSnapshot->fileBuffers.erase(it);
        } else {
            ++it;
        }
    }
    
    newSnapshot->regions = regions;
    mAudioSnapshotHandler.publish(newSnapshot);
}

std::string AudioEngine::getArmedMidiTrackId(const ProcessedTrackListState& tracksState) const {
    for (const auto& track : tracksState.tracks) {
        if ((track.type == TrackType::Midi || track.type == TrackType::Drummer) && track.isArmed) {
            return track.id;
        }
    }
    return "";
}

namespace {

inline float calculateFadeGain(const AudioEngine::EngineAudioRegion& region, double elapsed) {
    float fadeGain = 1.0f;
    if (region.fadeInBeats > 0.0 && elapsed < region.fadeInBeats) {
        fadeGain = static_cast<float>(std::max(0.0, elapsed / region.fadeInBeats));
    }
    if (region.fadeOutBeats > 0.0 && (region.lengthBeats - elapsed) < region.fadeOutBeats) {
        double dist = region.lengthBeats - elapsed;
        fadeGain = std::min(fadeGain, static_cast<float>(std::max(0.0, dist / region.fadeOutBeats)));
    }
    return fadeGain;
}

inline long long getLoopLengthSamples(const AudioEngine::EngineAudioRegion& region, int fileLen, double ratio, const TimeConverter& tc) {
    if (!region.loopEnabled) return 0;
    if (region.loopLengthBeats > 0.0) {
        return static_cast<long long>(tc.beatsToSamples(region.loopLengthBeats));
    }
    return static_cast<long long>(std::round(fileLen / ratio));
}

inline long long getWrappedOffset(long long playheadSample, long long s, long long startSample, bool loopEnabled, long long loopLen) {
    long long offset = (playheadSample + s) - startSample;
    if (loopEnabled && loopLen > 0) {
        offset = offset % loopLen;
        if (offset < 0) offset += loopLen;
    }
    return offset;
}

inline void getFileIndices(long long offset, double ratio, bool loopEnabled, int fileLen, int& idx, int& nextIdx, float& frac) {
    double fileIdx = offset * ratio;
    idx = static_cast<int>(std::floor(fileIdx));
    if (loopEnabled && fileLen > 0) {
        idx = idx % fileLen;
        if (idx < 0) idx += fileLen;
    }
    nextIdx = (loopEnabled && fileLen > 0) ? ((idx + 1) % fileLen) : (idx + 1);
    frac = static_cast<float>(fileIdx - std::floor(fileIdx));
}

} // namespace

void AudioEngine::renderTrackAudioRegions(juce::AudioBuffer<float>& trackBuffer, std::string_view trackId, double startBeat, int numSamples) {
    const auto* audioState = mAudioSnapshotHandler.get();
    if (audioState == nullptr) return;
    double sr = mSampleRate.load(std::memory_order_relaxed);
    long long playheadSample = static_cast<long long>(mTimeConverter.beatsToSamples(startBeat));
    
    for (const auto& region : audioState->regions) {
        if (region.trackId != trackId) continue;
        auto it = audioState->fileBuffers.find(region.filePath);
        if (it == audioState->fileBuffers.end()) continue;
        
        double fileSR = audioState->fileSampleRates.at(region.filePath);
        double ratio = (region.loopOriginalBpm > 0.0 && getBpm() > 10.0) ?
            (fileSR / sr) * (getBpm() / region.loopOriginalBpm) : (fileSR / sr);
            
        long long startSample = static_cast<long long>(mTimeConverter.beatsToSamples(region.startBeat));
        long long endSample = static_cast<long long>(mTimeConverter.beatsToSamples(region.startBeat + region.lengthBeats));
        long long startBlock = std::max(0LL, startSample - playheadSample);
        long long endBlock = std::min(static_cast<long long>(numSamples), endSample - playheadSample);
        
        if (startBlock < endBlock) {
            renderRegionSamples(trackBuffer, *(it->second), ratio, startSample, playheadSample, startBlock, endBlock, region, sr, getBpm(), startBeat);
        }
    }
}

void AudioEngine::renderRegionSamples(juce::AudioBuffer<float>& trackBuffer, const juce::AudioBuffer<float>& fileBuf, double ratio, long long regionStartSample, long long playheadSample, long long startBlock, long long endBlock, const EngineAudioRegion& region, double sr, double currentBpm, double startBeat) {
    int fileNumChans = fileBuf.getNumChannels();
    int fileLen = fileBuf.getNumSamples();
    double beatsPerSample = (sr > 0.0 && currentBpm > 0.0) ? (currentBpm / (60.0 * sr)) : 0.0;
    
    double fileSR = ratio * sr;
    if (region.loopOriginalBpm > 0.0 && currentBpm > 10.0) {
        fileSR = ratio * sr * (region.loopOriginalBpm / currentBpm);
    }
    
    double loopLengthBeats = region.loopLengthBeats;
    if (region.loopEnabled && loopLengthBeats <= 0.0) {
        double fileBpm = (region.loopOriginalBpm > 0.0) ? region.loopOriginalBpm : currentBpm;
        if (fileSR > 0.0 && fileBpm > 0.0) {
            loopLengthBeats = (static_cast<double>(fileLen) / fileSR) * fileBpm / 60.0;
        } else {
            loopLengthBeats = region.lengthBeats;
        }
    }

    for (long long s = startBlock; s < endBlock; ++s) {
        double beat = startBeat + s * beatsPerSample;
        double relBeat = beat - region.startBeat;
        
        if (region.loopEnabled && loopLengthBeats > 0.0) {
            relBeat = std::fmod(relBeat, loopLengthBeats);
            if (relBeat < 0.0) relBeat += loopLengthBeats;
        }
        
        double fileBeat = relBeat + region.clipStartBeat;
        double fileBpm = (region.loopOriginalBpm > 0.0) ? region.loopOriginalBpm : currentBpm;
        
        double fileIdx = 0.0;
        if (fileBpm > 0.0 && fileSR > 0.0) {
            fileIdx = fileBeat * 60.0 * fileSR / fileBpm;
        }
        
        int idx = static_cast<int>(std::floor(fileIdx));
        int nextIdx = idx + 1;
        
        if (region.loopEnabled && fileLen > 0) {
            idx = idx % fileLen;
            if (idx < 0) idx += fileLen;
            nextIdx = (idx + 1) % fileLen;
        }
        
        float frac = static_cast<float>(fileIdx - std::floor(fileIdx));
        
        if (idx >= 0 && idx < fileLen) {
            float gain = region.gain * calculateFadeGain(region, beat - region.startBeat);
            for (int c = 0; c < trackBuffer.getNumChannels(); ++c) {
                float srcVal = 0.0f;
                if (c < fileNumChans) {
                    float s1 = fileBuf.getSample(c, idx);
                    float s2 = (nextIdx >= 0 && nextIdx < fileLen) ? fileBuf.getSample(c, nextIdx) : 0.0f;
                    srcVal = (s1 + frac * (s2 - s1)) * gain;
                }
                trackBuffer.addSample(c, static_cast<int>(s), srcVal);
            }
        }
    }
}

void AudioEngine::renderTrackSynth(juce::AudioBuffer<float>& trackBuffer, int trackMeterIndex, int numSamples) {
    if (trackMeterIndex < 0 || trackMeterIndex >= kMaxTracks) return;
    
    double sr = mSampleRate.load(std::memory_order_relaxed);
    if (sr <= 0.0) sr = 44100.0;
    for (auto& voice : mVoices) {
        if (voice.pitch >= 0 && voice.envelopeState != 0 && voice.trackIndex == trackMeterIndex) {
            voice.updatePitch(sr, mTrackPitchBend[trackMeterIndex]);
            voice.render(trackBuffer, numSamples);
        }
    }
}

bool AudioEngine::hasAutomationLane(const std::vector<ProcessedAutomationLane>& lanes, std::string_view parameterId) const {
    for (const auto& lane : lanes) {
        if (lane.parameterId == parameterId && !lane.points.empty()) {
            return true;
        }
    }
    return false;
}

float AudioEngine::getInterpolatedAutomationValue(const std::vector<ProcessedAutomationLane>& lanes, std::string_view parameterId, double beat, float defaultValue) const {
    for (const auto& lane : lanes) {
        if (lane.parameterId == parameterId) {
            if (lane.points.empty()) {
                return defaultValue;
            }
            if (beat <= lane.points.front().beat) {
                return lane.points.front().value;
            }
            if (beat >= lane.points.back().beat) {
                return lane.points.back().value;
            }
            for (size_t i = 0; i < lane.points.size() - 1; ++i) {
                const auto& p1 = lane.points[i];
                const auto& p2 = lane.points[i + 1];
                if (beat >= p1.beat && beat <= p2.beat) {
                    double range = p2.beat - p1.beat;
                    if (range <= 0.0) return p1.value;
                    double t = (beat - p1.beat) / range;
                    return p1.value + static_cast<float>(t) * (p2.value - p1.value);
                }
            }
        }
    }
    return defaultValue;
}

float AudioEngine::getInterpolatedAutomationValueWithCursor(
    const std::vector<ProcessedAutomationLane>& lanes, 
    std::string_view parameterId, 
    double beat, 
    float defaultValue, 
    int trackMeterIndex) const 
{
    if (trackMeterIndex < 0 || trackMeterIndex >= kMaxTracks) {
        return getInterpolatedAutomationValue(lanes, parameterId, beat, defaultValue);
    }
    
    for (const auto& lane : lanes) {
        if (lane.parameterId == parameterId) {
            if (lane.points.empty()) {
                return defaultValue;
            }
            if (beat <= lane.points.front().beat) {
                return lane.points.front().value;
            }
            if (beat >= lane.points.back().beat) {
                return lane.points.back().value;
            }
            
            auto& autoCursors = mCursors->trackAutomationCursors[trackMeterIndex];
            int cursorIndex = -1;
            for (int cIdx = 0; cIdx < autoCursors.numCursors; ++cIdx) {
                if (std::strcmp(autoCursors.cursors[cIdx].parameterId, lane.parameterId.c_str()) == 0) {
                    cursorIndex = cIdx;
                    break;
                }
            }
            if (cursorIndex == -1) {
                if (autoCursors.numCursors < TrackAutomationCursors::kMaxCursors) {
                    cursorIndex = autoCursors.numCursors++;
                    std::strncpy(autoCursors.cursors[cursorIndex].parameterId, lane.parameterId.c_str(), sizeof(AutomationCursor::parameterId) - 1);
                    autoCursors.cursors[cursorIndex].parameterId[sizeof(AutomationCursor::parameterId) - 1] = '\0';
                    autoCursors.cursors[cursorIndex].index = 0;
                }
            }
            
            static thread_local int dummyCursor = 0;
            int& cursor = (cursorIndex != -1) ? autoCursors.cursors[cursorIndex].index : dummyCursor;
            
            int numPoints = static_cast<int>(lane.points.size());
            
            bool cursorValid = (cursor >= 0 && cursor < numPoints - 1 &&
                                beat >= lane.points[cursor].beat &&
                                beat <= lane.points[cursor + 1].beat);
                                
            if (!cursorValid) {
                if (cursor >= 0 && cursor < numPoints - 2 && 
                    beat > lane.points[cursor + 1].beat && 
                    beat <= lane.points[cursor + 2].beat) 
                {
                    cursor++;
                }
                else {
                    auto it = std::upper_bound(lane.points.begin(), lane.points.end(), beat, 
                        [](double b, const AutomationPoint& pt) {
                            return b < pt.beat;
                        });
                    int idx = static_cast<int>(std::distance(lane.points.begin(), it)) - 1;
                    cursor = std::clamp(idx, 0, numPoints - 2);
                }
            }
            
            const auto& p1 = lane.points[cursor];
            const auto& p2 = lane.points[cursor + 1];
            double range = p2.beat - p1.beat;
            if (range <= 0.0) return p1.value;
            double t = (beat - p1.beat) / range;
            return p1.value + static_cast<float>(t) * (p2.value - p1.value);
        }
    }
    return defaultValue;
}

void AudioEngine::updatePluginAutomationParametersMessageThread(double beat) {
    const auto* tracksState = mTrackSnapshotHandler.getLatest();
    if (tracksState == nullptr) return;
    
    for (const auto& track : tracksState->tracks) {
        int meterIdx = track.meterIndex;
        if (meterIdx < 0 || meterIdx >= kMaxTracks) continue;
        
        auto& mirror = mMainTrackMirrors[meterIdx];
        for (auto& hp : mirror.plugins) {
            if (hp.instance != nullptr) {
                // If the plugin has failed on the audio thread, bypass parameter updates
                if (isPluginFailedForTrack(track.id)) continue;
                
                for (const auto& lane : track.automationLanes) {
                    if (lane.isPlugin && lane.pluginId == hp.id) {
                        int paramIdx = lane.pluginParamIndex;
                        if (paramIdx >= 0 && paramIdx < hp.instance->getParameters().size()) {
                            float val = getInterpolatedAutomationValue(track.automationLanes, lane.parameterId, beat, hp.instance->getParameters()[paramIdx]->getDefaultValue());
                            hp.instance->getParameters()[paramIdx]->setValue(val);
                        }
                    }
                }
            }
        }
    }
}

bool AudioEngine::isPluginFailedForTrack(const std::string& trackId) const {
    int meterIdx = getMeterIndexForTrack(trackId);
    if (meterIdx < 0 || meterIdx >= kMaxTracks) return false;
    
    const auto& dsp = mTrackDsp[meterIdx];
    for (int p = 0; p < dsp.numHostedPlugins; ++p) {
        if (dsp.hostedPlugins[p].isFailed.load()) {
            return true;
        }
    }
    return false;
}

void AudioEngine::quarantinePlugin(const std::string& pathOrIdentifier) {
    juce::File appDataDir = getAppDataDirectory();
    juce::File quarantineFile = appDataDir.getChildFile("quarantine_plugins.txt");
    quarantineFile.appendText(juce::String(pathOrIdentifier) + "\n");
}

void AudioEngine::updateEqCompDsp(TrackDsp& dsp, const ProcessedInsert& fx, const std::vector<ProcessedAutomationLane>& lanes, int insertIdx, double beat, double sr) {
    int safeIdx = std::clamp(insertIdx, 0, 7);
    const auto& ids = gPrecomputedInsertIds.ids[safeIdx];
    
    if (fx.type == EffectType::EQ) {
        float defaultHpFreq = fx.eqHpFreq;
        float defaultHpQ = fx.eqHpQ;
        float defaultPeakFreq = fx.eqPeakFreq;
        float defaultPeakQ = fx.eqPeakQ;
        float defaultPeakGainDb = fx.eqPeakGain;

        bool hpAutomated = hasAutomationLane(lanes, ids.hpFreqId) || hasAutomationLane(lanes, ids.hpQId);
        if (auto* coeffs = dsp.chain.get<0>().state.get()) {
            float hpFreq = hpAutomated ? getInterpolatedAutomationValue(lanes, ids.hpFreqId, beat, defaultHpFreq) : defaultHpFreq;
            float hpQ = hpAutomated ? getInterpolatedAutomationValue(lanes, ids.hpQId, beat, defaultHpQ) : defaultHpQ;
            
            if (hpAutomated || hpFreq != dsp.dspCache.lastHpFreq || hpQ != dsp.dspCache.lastHpQ) {
                dsp.dspCache.lastHpFreq = hpFreq;
                dsp.dspCache.lastHpQ = hpQ;
                if (hpAutomated) {
                    updateHighPassCoefficients(*coeffs, static_cast<float>(sr), hpFreq, hpQ);
                } else if (fx.hpCoefficients != nullptr) {
                    copyRawCoefficients(*coeffs, *fx.hpCoefficients);
                } else {
                    updateHighPassCoefficients(*coeffs, static_cast<float>(sr), hpFreq, hpQ);
                }
            }
        }

        bool peakAutomated = hasAutomationLane(lanes, ids.peakFreqId) || hasAutomationLane(lanes, ids.peakQId) || hasAutomationLane(lanes, ids.peakGainId);
        if (auto* coeffs = dsp.chain.get<1>().state.get()) {
            float peakFreq = peakAutomated ? getInterpolatedAutomationValue(lanes, ids.peakFreqId, beat, defaultPeakFreq) : defaultPeakFreq;
            float peakQ = peakAutomated ? getInterpolatedAutomationValue(lanes, ids.peakQId, beat, defaultPeakQ) : defaultPeakQ;
            float peakGainDb = peakAutomated ? getInterpolatedAutomationValue(lanes, ids.peakGainId, beat, defaultPeakGainDb) : defaultPeakGainDb;
            
            if (peakAutomated || peakFreq != dsp.dspCache.lastPeakFreq || peakQ != dsp.dspCache.lastPeakQ || peakGainDb != dsp.dspCache.lastPeakGainDb) {
                dsp.dspCache.lastPeakFreq = peakFreq;
                dsp.dspCache.lastPeakQ = peakQ;
                dsp.dspCache.lastPeakGainDb = peakGainDb;
                if (peakAutomated) {
                    updatePeakFilterCoefficients(*coeffs, static_cast<float>(sr), peakFreq, peakQ, peakGainDb);
                } else if (fx.peakCoefficients != nullptr) {
                    copyRawCoefficients(*coeffs, *fx.peakCoefficients);
                } else {
                    updatePeakFilterCoefficients(*coeffs, static_cast<float>(sr), peakFreq, peakQ, peakGainDb);
                }
            }
        }

        dsp.chain.setBypassed<0>(false);
        dsp.chain.setBypassed<1>(false);
    } else if (fx.type == EffectType::Compressor) {
        auto& comp = dsp.chain.get<2>();
        
        float defaultThreshold = fx.compThreshold;
        float defaultRatio = fx.compRatio;
        float defaultAttack = fx.compAttack;
        float defaultRelease = fx.compRelease;

        bool compAutomated = hasAutomationLane(lanes, ids.thresholdId) || hasAutomationLane(lanes, ids.ratioId) || hasAutomationLane(lanes, ids.attackId) || hasAutomationLane(lanes, ids.releaseId);
        float threshold = compAutomated ? getInterpolatedAutomationValue(lanes, ids.thresholdId, beat, defaultThreshold) : defaultThreshold;
        float ratio = compAutomated ? getInterpolatedAutomationValue(lanes, ids.ratioId, beat, defaultRatio) : defaultRatio;
        float attack = compAutomated ? getInterpolatedAutomationValue(lanes, ids.attackId, beat, defaultAttack) : defaultAttack;
        float release = compAutomated ? getInterpolatedAutomationValue(lanes, ids.releaseId, beat, defaultRelease) : defaultRelease;

        if (compAutomated || threshold != dsp.dspCache.lastThreshold || ratio != dsp.dspCache.lastRatio || attack != dsp.dspCache.lastAttack || release != dsp.dspCache.lastRelease) {
            dsp.dspCache.lastThreshold = threshold;
            dsp.dspCache.lastRatio = ratio;
            dsp.dspCache.lastAttack = attack;
            dsp.dspCache.lastRelease = release;
            comp.setThreshold(threshold);
            comp.setRatio(ratio);
            comp.setAttack(attack);
            comp.setRelease(release);
        }
        dsp.chain.setBypassed<2>(false);
    }
}

void AudioEngine::updateReverbDsp(TrackDsp& dsp, const ProcessedInsert& fx, const std::vector<ProcessedAutomationLane>& lanes, int insertIdx, double beat) {
    if (fx.type == EffectType::Reverb) {
        auto& verb = dsp.chain.get<3>();
        int safeIdx = std::clamp(insertIdx, 0, 7);
        const auto& ids = gPrecomputedInsertIds.ids[safeIdx];
        
        float defaultRoomSize = fx.reverbRoomSize;
        float defaultDamping = fx.reverbDamping;
        float defaultWetLevel = fx.reverbWetLevel;
        float defaultDryLevel = fx.reverbDryLevel;
        float defaultWidth = fx.reverbWidth;

        bool automated = hasAutomationLane(lanes, ids.roomSizeId) || hasAutomationLane(lanes, ids.dampingId) ||
                         hasAutomationLane(lanes, ids.wetLevelId) || hasAutomationLane(lanes, ids.dryLevelId) ||
                         hasAutomationLane(lanes, ids.widthId);

        float roomSize = automated ? getInterpolatedAutomationValue(lanes, ids.roomSizeId, beat, defaultRoomSize) : defaultRoomSize;
        float damping = automated ? getInterpolatedAutomationValue(lanes, ids.dampingId, beat, defaultDamping) : defaultDamping;
        float wetLevel = automated ? getInterpolatedAutomationValue(lanes, ids.wetLevelId, beat, defaultWetLevel) : defaultWetLevel;
        float dryLevel = automated ? getInterpolatedAutomationValue(lanes, ids.dryLevelId, beat, defaultDryLevel) : defaultDryLevel;
        float width = automated ? getInterpolatedAutomationValue(lanes, ids.widthId, beat, defaultWidth) : defaultWidth;

        if (automated || roomSize != dsp.dspCache.lastRoomSize || damping != dsp.dspCache.lastDamping || 
            wetLevel != dsp.dspCache.lastWetLevel || dryLevel != dsp.dspCache.lastDryLevel || width != dsp.dspCache.lastWidth) {
            
            dsp.dspCache.lastRoomSize = roomSize;
            dsp.dspCache.lastDamping = damping;
            dsp.dspCache.lastWetLevel = wetLevel;
            dsp.dspCache.lastDryLevel = dryLevel;
            dsp.dspCache.lastWidth = width;

            juce::Reverb::Parameters p;
            p.roomSize = roomSize;
            p.damping = damping;
            p.wetLevel = wetLevel;
            p.dryLevel = dryLevel;
            p.width = width;
            verb.setParameters(p);
        }
        dsp.chain.setBypassed<3>(false);
    }
}

void AudioEngine::applyTrackDsp(TrackDsp& dsp, const ProcessedTrackInfo& track, juce::AudioBuffer<float>& buffer, double startBeat) {
    double sr = mSampleRate.load(std::memory_order_relaxed);
    if (sr <= 0.0) sr = 44100.0;
    
    dsp.chain.setBypassed<0>(true);
    dsp.chain.setBypassed<1>(true);
    dsp.chain.setBypassed<2>(true);
    dsp.chain.setBypassed<3>(true);

    for (size_t idx = 0; idx < track.inserts.size(); ++idx) {
        const auto& fx = track.inserts[idx];
        if (fx.type != EffectType::VstPlugin) {
            updateEqCompDsp(dsp, fx, track.automationLanes, static_cast<int>(idx), startBeat, sr);
            updateReverbDsp(dsp, fx, track.automationLanes, static_cast<int>(idx), startBeat);
        }
    }
    
    juce::dsp::AudioBlock<float> block(buffer);
    if (block.getNumChannels() > 2) {
        block = block.getSubsetChannelBlock(0, 2);
    }
    juce::dsp::ProcessContextReplacing<float> ctx(block);
    dsp.chain.process(ctx);
    
    juce::MidiBuffer emptyMidi;
    for (int p = 0; p < dsp.numHostedPlugins; ++p) {
        auto* inst = dsp.hostedPlugins[p].instance;
        if (!dsp.hostedPlugins[p].isInstrument && inst != nullptr) {
            if (dsp.hostedPlugins[p].isFailed.load()) {
                continue; // Bypass!
            }
            int numInputChannels = inst->getTotalNumInputChannels();
            int numOutputChannels = inst->getTotalNumOutputChannels();
            int maxPluginChannels = std::max(numInputChannels, numOutputChannels);
            if (maxPluginChannels > 0) {
                int channelsToUse = std::min(maxPluginChannels, 32);
                int samples = buffer.getNumSamples();
                
                auto& scratch = dsp.pluginScratchBuffer;
                if (scratch.getNumSamples() < samples || scratch.getNumChannels() < channelsToUse) {
                    scratch.setSize(std::max(32, channelsToUse), std::max(512, samples), false, false, true);
                }
                
                scratch.clear(0, samples);
                
                int inputChannelsToCopy = std::min(numInputChannels, buffer.getNumChannels());
                for (int c = 0; c < inputChannelsToCopy; ++c) {
                    dsp.pluginScratchBuffer.copyFrom(c, 0, buffer.getReadPointer(c), samples);
                }
                
                juce::AudioBuffer<float> pluginBuffer (dsp.pluginScratchBuffer.getArrayOfWritePointers(), channelsToUse, samples);
                
                try {
                    inst->processBlock(pluginBuffer, emptyMidi);
                } catch (...) {
                    dsp.hostedPlugins[p].isFailed.store(true);
                }
                
                if (!dsp.hostedPlugins[p].isFailed.load()) {
                    int outputChannelsToCopy = std::min(numOutputChannels, buffer.getNumChannels());
                    for (int c = 0; c < outputChannelsToCopy; ++c) {
                        buffer.copyFrom(c, 0, pluginBuffer.getReadPointer(c), samples);
                    }
                }
            }
        }
    }
}

void AudioEngine::mixTrackBuffer(juce::AudioBuffer<float>& dest, const juce::AudioBuffer<float>& src, float volumeDb, float pan, const ProcessedTrackInfo& track, double startBeat) {
    bool volAutomated = hasAutomationLane(track.automationLanes, "volume");
    bool panAutomated = hasAutomationLane(track.automationLanes, "pan");

    if (!volAutomated && !panAutomated) {
        // FAST PATH: fallback to block-level vector/SIMD mixing
        float gain = std::pow(10.0f, volumeDb / 20.0f);
        float leftGain = gain;
        float rightGain = gain;
        if (dest.getNumChannels() == 2) {
            leftGain *= std::clamp(1.0f - pan, 0.0f, 1.0f);
            rightGain *= std::clamp(1.0f + pan, 0.0f, 1.0f);
        }
        for (int c = 0; c < dest.getNumChannels(); ++c) {
            float chGain = (c == 0) ? leftGain : rightGain;
            dest.addFrom(c, 0, src, c % src.getNumChannels(), 0, src.getNumSamples(), chGain);
        }
        return;
    }

    // AUTOMATION PATH: block-rate ramping linear interpolation
    int numSamples = src.getNumSamples();
    int numDestChannels = dest.getNumChannels();
    int numSrcChannels = src.getNumChannels();
    double endBeat = startBeat + mTimeConverter.samplesToBeats(numSamples);

    float startVolDb = getInterpolatedAutomationValueWithCursor(track.automationLanes, "volume", startBeat, volumeDb, track.meterIndex);
    float startPan = getInterpolatedAutomationValueWithCursor(track.automationLanes, "pan", startBeat, pan, track.meterIndex);

    float endVolDb = getInterpolatedAutomationValueWithCursor(track.automationLanes, "volume", endBeat, volumeDb, track.meterIndex);
    float endPan = getInterpolatedAutomationValueWithCursor(track.automationLanes, "pan", endBeat, pan, track.meterIndex);

    float startGain = std::pow(10.0f, startVolDb / 20.0f);
    float startLeftGain = startGain;
    float startRightGain = startGain;
    if (numDestChannels == 2) {
        startLeftGain *= std::clamp(1.0f - startPan, 0.0f, 1.0f);
        startRightGain *= std::clamp(1.0f + startPan, 0.0f, 1.0f);
    }

    float endGain = std::pow(10.0f, endVolDb / 20.0f);
    float endLeftGain = endGain;
    float endRightGain = endGain;
    if (numDestChannels == 2) {
        endLeftGain *= std::clamp(1.0f - endPan, 0.0f, 1.0f);
        endRightGain *= std::clamp(1.0f + endPan, 0.0f, 1.0f);
    }

    float invSamples = (numSamples > 1) ? (1.0f / static_cast<float>(numSamples - 1)) : 1.0f;
    for (int s = 0; s < numSamples; ++s) {
        float t = static_cast<float>(s) * invSamples;
        float leftGain = startLeftGain + t * (endLeftGain - startLeftGain);
        float rightGain = startRightGain + t * (endRightGain - startRightGain);
        
        for (int c = 0; c < numDestChannels; ++c) {
            float chGain = (c == 0) ? leftGain : rightGain;
            float srcSample = src.getSample(c % numSrcChannels, s);
            dest.addSample(c, s, srcSample * chGain);
        }
    }
}

void AudioEngine::renderAudioRegions(juce::AudioBuffer<float>& outputBuffer, double startBeat, int numSamples) {
    const auto* tracksState = mTrackSnapshotHandler.get();
    if (tracksState == nullptr) return;
    int reqChannels = std::min(outputBuffer.getNumChannels(), kMaxOutputChannels);
    if (mTrackBuffer.getNumChannels() < reqChannels || mTrackBuffer.getNumSamples() < numSamples) {
        mTrackBuffer.setSize(reqChannels, numSamples, false, false, true);
    }
    for (const auto& track : tracksState->tracks) {
        if (track.type == TrackType::Audio) {
            mTrackBuffer.clear();
            renderTrackAudioRegions(mTrackBuffer, track.id, startBeat, numSamples);
            if (!track.isMuted) {
                mixTrackBuffer(outputBuffer, mTrackBuffer, track.volumeDb, track.pan, track, startBeat);
            }
        }
    }
}

bool AudioEngine::isAudioCallbackActive() const {
    auto now = juce::Time::getMillisecondCounter();
    auto last = mLastProcessBlockTime.load(std::memory_order_relaxed);
    return mAudioCallbackIsActive.load(std::memory_order_acquire) && (now - last) < 500;
}

// --- VST3 Plugin Hosting Implementations ---

std::unique_ptr<juce::AudioPluginInstance> AudioEngine::createPluginInstance(const juce::PluginDescription& desc, juce::String& errorMsg) {
#ifdef TOCCO_TESTING
    if (desc.fileOrIdentifier.endsWith("_mock_identifier")) {
        bool isMultiBus = desc.name.contains("MultiBus");
        return std::make_unique<MockAudioPluginInstance>(desc.isInstrument, desc.name, isMultiBus);
    }
#endif
    double sr = getSampleRate();
    if (sr <= 0.0) sr = 44100.0;
    int bs = mBlockSize.load(std::memory_order_relaxed);
    if (bs <= 0) bs = 512;
    return mPluginFormatManager.createPluginInstance(desc, sr, bs, errorMsg);
}

bool AudioEngine::isPluginQuarantined(const std::string& pathOrIdentifier) const {
    juce::File appDataDir = getAppDataDirectory();
    juce::File quarantineFile = appDataDir.getChildFile("quarantine_plugins.txt");
    if (quarantineFile.existsAsFile()) {
        juce::StringArray lines;
        quarantineFile.readLines(lines);
        for (const auto& line : lines) {
            std::string trimmed = line.trim().toStdString();
            if (!trimmed.empty() && trimmed == pathOrIdentifier) {
                return true;
            }
        }
    }
    return false;
}

bool AudioEngine::validatePlugin(const std::string& name, const std::string& path, std::string& outErrorMsg) const {
    const auto& knownList = mKnownPluginList;
    bool found = false;
    std::string matchedPath;

    // Path-primary match first
    if (!path.empty()) {
        for (const auto& d : knownList.getTypes()) {
            if (d.fileOrIdentifier.toStdString() == path) {
                found = true;
                matchedPath = d.fileOrIdentifier.toStdString();
                break;
            }
        }
    }

    // Fallback to name match only if path match didn't find anything
    if (!found && !name.empty()) {
        for (const auto& d : knownList.getTypes()) {
            if (d.name.toStdString() == name) {
                found = true;
                matchedPath = d.fileOrIdentifier.toStdString();
                break;
            }
        }
    }

    if (!found) {
        outErrorMsg = "Security Violation (SEC1): Project contains un-scanned plugin: '" 
                    + name + "' (" + path + "). Load rejected.";
        return false;
    }

    if (isPluginQuarantined(matchedPath)) {
        outErrorMsg = "Security Violation (SEC1): Project contains quarantined plugin: '" 
                    + name + "' (" + matchedPath + "). Load rejected.";
        return false;
    }

    return true;
}

void AudioEngine::writePluginError(const std::string& pluginName, const std::string& errorMessage) {
    juce::File appDataDir = getAppDataDirectory();
    juce::File logFile = appDataDir.getChildFile("plugin_errors.log");
    juce::String logLine = juce::Time::getCurrentTime().toString(true, true) + " - " + pluginName + ": " + errorMessage + "\n";
    logFile.appendText(logLine);
}

void AudioEngine::startPluginScan() {
    setScanStatus("scanning");
    
    std::vector<std::string> quarantineList;
    juce::File appDataDir = getAppDataDirectory();
    juce::File quarantineFile = appDataDir.getChildFile("quarantine_plugins.txt");
    if (quarantineFile.existsAsFile()) {
        juce::StringArray lines;
        quarantineFile.readLines(lines);
        for (const auto& line : lines) {
            std::string trimmed = line.trim().toStdString();
            if (!trimmed.empty()) {
                quarantineList.push_back(trimmed);
            }
        }
    }
    
    juce::VST3PluginFormat vst3Format;
    juce::FileSearchPath searchPath = vst3Format.getDefaultLocationsToSearch();
    
    juce::Array<juce::File> files;
    searchPath.findChildFiles(files, juce::File::findFiles, true, "*.vst3");
    
    juce::File currentlyScanningFile = appDataDir.getChildFile("currently_scanning.txt");
    juce::File scannedFile = appDataDir.getChildFile("scanned_plugins.xml");
    
    for (int i = 0; i < files.size(); ++i) {
        juce::File file = files[i];
        std::string path = file.getFullPathName().toStdString();
        
        if (std::find(quarantineList.begin(), quarantineList.end(), path) != quarantineList.end()) {
            std::cerr << "Skipping quarantined VST3 plugin: " << path << "\n";
            continue;
        }
        
        currentlyScanningFile.deleteFile();
        currentlyScanningFile.appendText(juce::String(path));
        
        juce::OwnedArray<juce::PluginDescription> foundTypes;
        vst3Format.findAllTypesForFile(foundTypes, file.getFullPathName());
        for (auto* d : foundTypes) {
            mKnownPluginList.addType(*d);
        }
        
        currentlyScanningFile.deleteFile();
    }
    
    if (auto xml = mKnownPluginList.createXml()) {
        xml->writeTo(scannedFile);
    }
    
    setScanStatus("completed");
}

juce::Array<juce::var> AudioEngine::getScannedPluginsVar() const {
    juce::Array<juce::var> arr;
    for (const auto& desc : mKnownPluginList.getTypes()) {
        auto* obj = new juce::DynamicObject();
        obj->setProperty("name", desc.name);
        obj->setProperty("path", desc.fileOrIdentifier);
        obj->setProperty("is_instrument", desc.isInstrument);
        obj->setProperty("format", desc.pluginFormatName);
        obj->setProperty("category", desc.category);
        obj->setProperty("manufacturer", desc.manufacturerName);
        arr.add(juce::var(obj));
    }
    return arr;
}

bool AudioEngine::queuePluginAction(const PluginAction& action) {
    return mPluginActionQueue.push(action);
}

void AudioEngine::processPluginActions() {
    PluginAction action;
    while (mPluginActionQueue.pop(action)) {
        if (action.type == PluginAction::Type::Add) {
            if (action.trackMeterIndex >= 0 && action.trackMeterIndex < kMaxTracks) {
                auto& dsp = mTrackDsp[action.trackMeterIndex];
                if (dsp.numHostedPlugins < TrackDsp::kMaxPluginsPerTrack) {
                    auto& hp = dsp.hostedPlugins[dsp.numHostedPlugins];
                    std::strncpy(hp.id, action.pluginId, sizeof(hp.id) - 1);
                    std::strncpy(hp.automationPrefix, action.automationPrefix, sizeof(hp.automationPrefix) - 1);
                    hp.instance = action.instance;
                    hp.isInstrument = action.isInstrument;
                    dsp.numHostedPlugins++;
                } else {
                    retirePluginInstance(action.instance);
                }
            } else {
                retirePluginInstance(action.instance);
            }
        } else if (action.type == PluginAction::Type::Remove) {
            if (action.trackMeterIndex >= 0 && action.trackMeterIndex < kMaxTracks) {
                auto& dsp = mTrackDsp[action.trackMeterIndex];
                int foundIdx = -1;
                if (action.pluginId[0] == '\0') {
                    jassertfalse;
                    foundIdx = action.pluginIndex;
                } else {
                    for (int i = 0; i < dsp.numHostedPlugins; ++i) {
                        if (std::strcmp(dsp.hostedPlugins[i].id, action.pluginId) == 0) {
                            foundIdx = i;
                            break;
                        }
                    }
                }
                if (foundIdx >= 0 && foundIdx < dsp.numHostedPlugins) {
                    auto* retired = dsp.hostedPlugins[foundIdx].instance;
                    retirePluginInstance(retired);
                    for (int i = foundIdx; i < dsp.numHostedPlugins - 1; ++i) {
                        dsp.hostedPlugins[i] = dsp.hostedPlugins[i + 1];
                    }
                    dsp.numHostedPlugins--;
                    dsp.hostedPlugins[dsp.numHostedPlugins] = {};
                }
            }
        } else if (action.type == PluginAction::Type::SetParameter) {
            // SetParameter is now executed on the message thread in syncHostedPlugins to avoid threading issues.
        } else if (action.type == PluginAction::Type::ClearAll) {
            for (int t = 0; t < kMaxTracks; ++t) {
                auto& dsp = mTrackDsp[t];
                for (int p = 0; p < dsp.numHostedPlugins; ++p) {
                    retirePluginInstance(dsp.hostedPlugins[p].instance);
                }
                dsp.numHostedPlugins = 0;
                std::fill(std::begin(dsp.hostedPlugins), std::end(dsp.hostedPlugins), HostedPlugin{});
            }
        }
    }
}

void AudioEngine::reclaimPlugins() {
    juce::AudioPluginInstance* retired = nullptr;
    while (mRetireQueue.pop(retired)) {
        if (retired != nullptr) {
            delete retired;
        }
    }
}

void AudioEngine::clearPluginsInternal() {
    for (int t = 0; t < kMaxTracks; ++t) {
        auto& dsp = mTrackDsp[t];
        dsp.numHostedPlugins = 0;
        std::fill(std::begin(dsp.hostedPlugins), std::end(dsp.hostedPlugins), HostedPlugin{});
        
        for (auto& hp : mMainTrackMirrors[t].plugins) {
            if (hp.instance != nullptr) {
                delete hp.instance;
            }
        }
        mMainTrackMirrors[t].plugins.clear();
    }
}

bool AudioEngine::syncHostedPlugins(const std::vector<EngineTrackInfo>& tracks) {
    reclaimPlugins();
    
    // Clean up tracks from mTrackMeterMap that are no longer active
    std::vector<std::string> activeTrackIds;
    for (const auto& t : tracks) {
        activeTrackIds.push_back(t.id);
    }
    
    for (auto it = mTrackMeterMap.begin(); it != mTrackMeterMap.end(); ) {
        if (std::find(activeTrackIds.begin(), activeTrackIds.end(), it->first) == activeTrackIds.end()) {
            it = mTrackMeterMap.erase(it);
        } else {
            ++it;
        }
    }

    // Create a set of active meter indices to detect deleted tracks
    std::vector<bool> activeMeterIndices(kMaxTracks, false);
    for (const auto& t : tracks) {
        int meterIdx = getOrCreateMeterIndex(t.id);
        if (meterIdx >= 0 && meterIdx < kMaxTracks) {
            activeMeterIndices[meterIdx] = true;
        } else if (meterIdx < 0) {
            return false;
        }
    }
    
    // Clean up plugins on inactive track mirrors (deleted tracks)
    for (int meterIdx = 0; meterIdx < kMaxTracks; ++meterIdx) {
        if (!activeMeterIndices[meterIdx]) {
            auto& mirror = mMainTrackMirrors[meterIdx];
            for (int p = static_cast<int>(mirror.plugins.size()) - 1; p >= 0; --p) {
                PluginAction action;
                action.type = PluginAction::Type::Remove;
                action.trackMeterIndex = meterIdx;
                action.pluginIndex = p;
                std::strncpy(action.pluginId, mirror.plugins[p].id.c_str(), sizeof(action.pluginId) - 1);
                if (!mPluginActionQueue.push(action)) {
                    return false;
                }
                mirror.plugins.erase(mirror.plugins.begin() + p);
            }
        }
    }
    
    for (const auto& t : tracks) {
        int meterIdx = getOrCreateMeterIndex(t.id);
        if (meterIdx < 0 || meterIdx >= kMaxTracks) return false;
        
        std::vector<std::string> activeVstIds;
        for (const auto& fx : t.inserts) {
            if (fx.type == EffectType::VstPlugin) {
                activeVstIds.push_back(fx.id);
            }
        }
        
        auto& mirror = mMainTrackMirrors[meterIdx];
        for (int p = static_cast<int>(mirror.plugins.size()) - 1; p >= 0; --p) {
            std::string loadedId = mirror.plugins[p].id;
            if (std::find(activeVstIds.begin(), activeVstIds.end(), loadedId) == activeVstIds.end()) {
                PluginAction action;
                action.type = PluginAction::Type::Remove;
                action.trackMeterIndex = meterIdx;
                action.pluginIndex = p;
                std::strncpy(action.pluginId, loadedId.c_str(), sizeof(action.pluginId) - 1);
                if (!mPluginActionQueue.push(action)) {
                    return false;
                }
                
                mirror.plugins.erase(mirror.plugins.begin() + p);
            }
        }
        
        for (const auto& fx : t.inserts) {
            if (fx.type != EffectType::VstPlugin) continue;
            
            int loadedIdx = -1;
            for (size_t p = 0; p < mirror.plugins.size(); ++p) {
                if (mirror.plugins[p].id == fx.id) {
                    loadedIdx = static_cast<int>(p);
                    break;
                }
            }
            
            if (loadedIdx == -1) {
                if (mirror.plugins.size() >= TrackDsp::kMaxPluginsPerTrack) {
                    std::cerr << "Error: Cannot load VST plugin '" << fx.pluginName << "' on track '" << t.id
                              << "' because it exceeds the limit of " << TrackDsp::kMaxPluginsPerTrack << " VST plugins.\n";
                    continue; // Skip instantiation!
                }
                
                juce::PluginDescription desc;
                bool found = false;
                for (const auto& d : mKnownPluginList.getTypes()) {
                    if (d.fileOrIdentifier.toStdString() == fx.pluginPath || d.name.toStdString() == fx.pluginName) {
                        desc = d;
                        found = true;
                        break;
                    }
                }
                if (!found || isPluginQuarantined(desc.fileOrIdentifier.toStdString())) {
                    std::cerr << "Security Violation (SEC1): Plugin rejected at instantiation time: '" 
                              << fx.pluginName << "' (" << fx.pluginPath << ")\n";
                    continue; // Skip instantiation
                }
                
                juce::String errorMsg;
                std::unique_ptr<juce::AudioPluginInstance> instance;
                try {
                    instance = createPluginInstance(desc, errorMsg);
                    if (instance != nullptr) {
                        instance->disableNonMainBuses();
                        int numInputChannels = instance->getTotalNumInputChannels();
                        int numOutputChannels = instance->getTotalNumOutputChannels();
                        int maxChannels = std::max(numInputChannels, numOutputChannels);
                        if (maxChannels <= 0 || maxChannels > 32) {
                            writePluginError(fx.pluginName, "Plugin rejected: channel count (" + std::to_string(maxChannels) + ") is invalid or exceeds 32.");
                            std::cerr << "Error: Plugin '" << fx.pluginName << "' rejected because its max channel count (" << maxChannels << ") is invalid or exceeds 32.\n";
                            instance = nullptr;
                        }
                    }

                    if (instance != nullptr) {
                        // Prepare the plugin for the engine's current rate/block size
                        // here on the message thread, before the audio thread installs
                        // and drives it. createPluginInstance only sets play-config
                        // details, which does not satisfy JUCE's
                        // prepareToPlay-before-processBlock contract (defect D5).
                        instance->prepareToPlay(mSampleRate.load(std::memory_order_relaxed),
                                                mBlockSize.load(std::memory_order_relaxed));
                        if (!fx.stateBase64.empty()) {
                            juce::MemoryOutputStream out;
                            if (juce::Base64::convertFromBase64(out, fx.stateBase64)) {
                                instance->setStateInformation(out.getData(), static_cast<int>(out.getDataSize()));
                            }
                        }
                        for (const auto& [paramName, paramVal] : fx.parameters) {
                            for (auto* param : instance->getParameters()) {
                                if (param->getName(100).toStdString() == paramName) {
                                    param->setValueNotifyingHost(paramVal);
                                    break;
                                }
                            }
                        }
                        
                        PluginAction action;
                        action.type = PluginAction::Type::Add;
                        action.trackMeterIndex = meterIdx;
                        std::strncpy(action.pluginId, fx.id.c_str(), sizeof(action.pluginId) - 1);
                        std::string prefix = "plugin_" + fx.id + "_";
                        std::strncpy(action.automationPrefix, prefix.c_str(), sizeof(action.automationPrefix) - 1);
                        action.instance = instance.get();
                        action.isInstrument = fx.isInstrument;
                        if (!mPluginActionQueue.push(action)) {
                            delete instance.release();
                            return false;
                        }
                        
                        mirror.plugins.push_back({fx.id, fx.isInstrument, instance.release()});
                    } else if (errorMsg.isNotEmpty()) {
                        writePluginError(fx.pluginName, "Failed to instantiate: " + errorMsg.toStdString());
                        std::cerr << "Error: Failed to instantiate plugin '" << fx.pluginName << "': " << errorMsg.toStdString() << "\n";
                    }
                } catch (const std::exception& e) {
                    writePluginError(fx.pluginName, std::string("Exception caught during initialization: ") + e.what());
                    std::cerr << "Exception caught during initialization of '" << fx.pluginName << "': " << e.what() << "\n";
                    quarantinePlugin(desc.fileOrIdentifier.toStdString());
                } catch (...) {
                    writePluginError(fx.pluginName, "Unknown exception caught during initialization.");
                    std::cerr << "Unknown exception caught during initialization of '" << fx.pluginName << "'\n";
                    quarantinePlugin(desc.fileOrIdentifier.toStdString());
                }
            } else {
                auto* instance = mirror.plugins[loadedIdx].instance;
                if (instance != nullptr) {
                    for (const auto& [paramName, paramVal] : fx.parameters) {
                        for (auto* param : instance->getParameters()) {
                            if (param->getName(100).toStdString() == paramName) {
                                if (std::abs(param->getValue() - paramVal) > 0.0001f) {
                                    param->setValueNotifyingHost(paramVal);
                                }
                                break;
                            }
                        }
                    }
                }
            }
        }
    }
    return true;
}

bool AudioEngine::isPluginMirrorLoaded(const std::string& trackId, const std::string& pluginId) const {
    int meterIdx = getMeterIndexForTrack(trackId);
    if (meterIdx < 0 || meterIdx >= kMaxTracks) return false;
    
    for (const auto& hp : mMainTrackMirrors[meterIdx].plugins) {
        if (hp.id == pluginId) {
            return hp.instance != nullptr;
        }
    }
    return false;
}

juce::AudioPluginInstance* AudioEngine::getPluginInstance(const std::string& trackId, const std::string& pluginId) const {
    int meterIdx = getMeterIndexForTrack(trackId);
    if (meterIdx < 0 || meterIdx >= kMaxTracks) return nullptr;
    
    for (const auto& hp : mMainTrackMirrors[meterIdx].plugins) {
        if (hp.id == pluginId) {
            return hp.instance;
        }
    }
    return nullptr;
}

bool AudioEngine::triggerSampledNote(int trackIndex, int pitch, float velocity, int offset, float a, float d, float s, float r, double pitchOffsetCents) {
    InstrumentSnapshot* snapshot = nullptr;
    int retryCount = 0;
    
    while (retryCount < 5) {
        snapshot = mCurrentInstrumentSnapshot.load(std::memory_order_acquire);
        if (snapshot == nullptr) return false;
        
        snapshot->refCount.fetch_add(1, std::memory_order_relaxed);
        
        if (snapshot == mCurrentInstrumentSnapshot.load(std::memory_order_acquire)) {
            break; // Success!
        }
        
        snapshot->refCount.fetch_sub(1, std::memory_order_release);
        retryCount++;
    }
    
    if (retryCount >= 5) {
        return false;
    }

    const SampledInstrumentSound* matched = nullptr;
    for (const auto& sound : snapshot->sounds) {
        if (pitch >= sound.loNote && pitch <= sound.hiNote) { matched = &sound; break; }
    }
    if (matched == nullptr || matched->buffer == nullptr) {
        snapshot->refCount.fetch_sub(1, std::memory_order_release);
        return false;
    }
    
    double sr = mSampleRate.load(std::memory_order_relaxed);
    for (auto& voice : mVoices) {
        if (voice.pitch == -1 || voice.envelopeState == 0) {
            voice.startSample(pitch, velocity, sr, offset, a, d, s, r,
                              matched->buffer->getReadPointer(0), matched->buffer->getNumSamples(),
                              matched->rootNote, matched->sampleRate, snapshot, pitchOffsetCents);
            voice.trackIndex = trackIndex; return true;
        }
    }
    int stealIdx = stealVoice();
    if (stealIdx >= 0) {
        mVoices[stealIdx].startSample(pitch, velocity, sr, offset, a, d, s, r,
                                      matched->buffer->getReadPointer(0), matched->buffer->getNumSamples(),
                                      matched->rootNote, matched->sampleRate, snapshot, pitchOffsetCents);
        mVoices[stealIdx].trackIndex = trackIndex; return true;
    }
    
    // Decrement refcount if start failed
    snapshot->refCount.fetch_sub(1, std::memory_order_release);
    return false;
}

static void generatePianoSample(int midiNote, double sampleRate, juce::AudioBuffer<float>& buffer) {
    int numSamples = buffer.getNumSamples();
    float f0 = 440.0f * std::pow(2.0f, (midiNote - 69.0f) / 12.0f);
    buffer.clear();
    float* channelData = buffer.getWritePointer(0);
    const int numPartials = 12;
    float inharmonicity = 0.00015f;
    for (int s = 0; s < numSamples; ++s) {
        float t = static_cast<float>(s) / static_cast<float>(sampleRate);
        float sampleVal = 0.0f;
        for (int n = 1; n <= numPartials; ++n) {
            float fn = n * f0 * std::sqrt(1.0f + inharmonicity * n * n);
            float phase = 2.0f * juce::MathConstants<float>::pi * fn * t;
            float decay = std::exp(-t * (1.2f + 0.1f * n * n));
            float weight = 1.0f / static_cast<float>(n);
            if (n % 2 == 0) weight *= 0.5f;
            sampleVal += std::sin(phase) * weight * decay;
        }
        float hammerDecay = std::exp(-t * 200.0f);
        if (hammerDecay > 0.0001f) {
            float noise = (static_cast<float>(std::rand()) / static_cast<float>(RAND_MAX) * 2.0f - 1.0f);
            sampleVal += noise * 0.1f * hammerDecay;
        }
        channelData[s] = sampleVal;
    }
    float maxVal = 0.0f;
    for (int s = 0; s < numSamples; ++s) maxVal = std::max(maxVal, std::abs(channelData[s]));
    if (maxVal > 0.0f) {
        for (int s = 0; s < numSamples; ++s) channelData[s] *= (0.7f / maxVal);
    }
}

void AudioEngine::swapInstrumentSnapshot(std::vector<SampledInstrumentSound> newSounds) {
    InstrumentSnapshot* newSnapshot = new InstrumentSnapshot{ std::move(newSounds), {0}, 0 };
    InstrumentSnapshot* oldSnapshot = mCurrentInstrumentSnapshot.exchange(newSnapshot, std::memory_order_acq_rel);
    if (oldSnapshot != nullptr) {
        oldSnapshot->retiredGeneration = mProcessBlockCount.load(std::memory_order_acquire);
        mRetiredInstruments.push_back(oldSnapshot);
    }
}

void AudioEngine::retirePluginInstance(juce::AudioPluginInstance* instance) {
    if (instance == nullptr) return;
    if (!mRetireQueue.push(instance)) {
        int idx = mNumRetireOverflow.load(std::memory_order_relaxed);
        if (idx < 64) {
            mRetireOverflow[idx] = instance;
            mNumRetireOverflow.store(idx + 1, std::memory_order_release);
        } else {
            // Real-time safety hazard: NEVER call delete on the audio thread to avoid priority inversion / locks.
            // We must leak the instance here as a last-resort recovery rather than blocking/crashing.
        }
    }
}

void AudioEngine::processRetireOverflow() {
    int idx = mNumRetireOverflow.load(std::memory_order_acquire);
    if (idx == 0) return;
    int remaining = 0;
    for (int i = 0; i < idx; ++i) {
        if (mRetireQueue.push(mRetireOverflow[i])) {
            mRetireOverflow[i] = nullptr;
        } else {
            mRetireOverflow[remaining++] = mRetireOverflow[i];
        }
    }
    mNumRetireOverflow.store(remaining, std::memory_order_release);
}

/** Records any MIDI that arrived but was never consumed by the audio callback.
    Inputs: none (reads the pending input queue and the latest track snapshot).
    Output: none.
    Side effects: moves queued messages into mActiveRecordingNotes, which
    flushActiveMidiNotes() then turns into finished notes.

    Incoming MIDI is only parked in a queue; the audio callback is what normally
    drains it. When no sound card could be opened, or the device stopped before it
    flushed, nothing ever pops that queue and every note the player actually played
    is silently discarded. Called only from stop paths that have already
    established no callback is servicing us, so there is no second consumer.

    Deliberately does not go through processMidiInputQueue(): that checks
    isRecording(), which stopMidiRecording() has already cleared by this point, so
    it would pop the messages and drop them on the floor. */
void AudioEngine::drainUnconsumedMidiInput() {
    const auto* tracksState = mTrackSnapshotHandler.getLatest();
    if (tracksState == nullptr) return;

    LiveMidiMessage msg;
    while (mMidiInputQueue.pop(msg)) {
        recordIncomingMidiMessageInternal(msg.message, msg.deviceIndex, msg.beat, *tracksState);
    }
}

void AudioEngine::flushActiveMidiNotes() {
    double currentBeat = getPlayheadBeats();
    for (int trackIdx = 0; trackIdx < kMaxTracks; ++trackIdx) {
        for (int pitch = 0; pitch < 128; ++pitch) {
            auto& activeNote = mActiveRecordingNotes[trackIdx][pitch];
            if (activeNote.active) {
                QueuedRecordedMidiNote note{ trackIdx, pitch, activeNote.startBeat, std::max(0.05, currentBeat - activeNote.startBeat), activeNote.velocity };
                if (!mRecordedMidiNotesQueue.push(note)) {
                    mRecordedMidiQueueOverflow.store(true, std::memory_order_relaxed);
                }
                activeNote.active = false;
            }
        }
    }
}

void AudioEngine::processMidiInputQueue(const ProcessedTrackListState& tracksState) {
    LiveMidiMessage msg;
    bool isRec = isRecording();
    
    if (!isRec && mWasRecording.load(std::memory_order_relaxed)) {
        flushActiveMidiNotes();
    }
    mWasRecording.store(isRec, std::memory_order_relaxed);

    while (mMidiInputQueue.pop(msg)) {
        if (isRec) {
            recordIncomingMidiMessageInternal(msg.message, msg.deviceIndex, msg.beat, tracksState);
        }
    }
}

void AudioEngine::recordIncomingMidiMessageInternal(const juce::MidiMessage& message, int deviceIndex, double currentBeat, const ProcessedTrackListState& tracksState) {
    if (message.isNoteOn()) {
        for (const auto& track : tracksState.tracks) {
            if ((track.type == TrackType::Midi || track.type == TrackType::Drummer) && track.isArmed) {
                if (track.inputChannel == -1 || deviceIndex == track.inputChannel) {
                    int trackIdx = track.meterIndex;
                    int pitch = message.getNoteNumber();
                    if (trackIdx >= 0 && trackIdx < kMaxTracks && pitch >= 0 && pitch < 128) {
                        mActiveRecordingNotes[trackIdx][pitch] = { currentBeat, message.getFloatVelocity(), true };
                    }
                }
            }
        }
    } else if (message.isNoteOff()) {
        for (const auto& track : tracksState.tracks) {
            if ((track.type == TrackType::Midi || track.type == TrackType::Drummer) && track.isArmed) {
                if (track.inputChannel == -1 || deviceIndex == track.inputChannel) {
                    int trackIdx = track.meterIndex;
                    int pitch = message.getNoteNumber();
                    if (trackIdx >= 0 && trackIdx < kMaxTracks && pitch >= 0 && pitch < 128) {
                        auto& activeNote = mActiveRecordingNotes[trackIdx][pitch];
                        if (activeNote.active) {
                            QueuedRecordedMidiNote note{ trackIdx, pitch, activeNote.startBeat, std::max(0.05, currentBeat - activeNote.startBeat), activeNote.velocity };
                            if (!mRecordedMidiNotesQueue.push(note)) {
                                mRecordedMidiQueueOverflow.store(true, std::memory_order_relaxed);
                            }
                            activeNote.active = false;
                        }
                    }
                }
            }
        }
    }
}

void AudioEngine::initializeDefaultInstrument() {
    std::vector<int> notes = {36, 48, 60, 72, 84, 96};
    std::vector<int> loNotes = {0, 43, 55, 67, 79, 91};
    std::vector<int> hiNotes = {42, 54, 66, 78, 90, 127};
    double sr = 44100.0;
    int samplesToRender = static_cast<int>(sr * 2.5);
    std::vector<SampledInstrumentSound> newInstrument;
    for (size_t i = 0; i < notes.size(); ++i) {
        SampledInstrumentSound sound;
        sound.rootNote = notes[i]; sound.loNote = loNotes[i]; sound.hiNote = hiNotes[i]; sound.sampleRate = sr;
        sound.buffer = std::make_shared<juce::AudioBuffer<float>>(1, samplesToRender);
        generatePianoSample(notes[i], sr, *sound.buffer);
        newInstrument.push_back(sound);
    }
    swapInstrumentSnapshot(std::move(newInstrument));
}

static std::string extractSFZValue(const std::string& line, const std::string& key) {
    size_t pos = line.find(key + "=");
    if (pos == std::string::npos) return "";
    size_t start = pos + key.length() + 1;
    size_t end = line.find(" ", start);
    if (end == std::string::npos) return line.substr(start);
    return line.substr(start, end - start);
}

bool AudioEngine::parseSFZRegionLine(const std::string& line, const juce::File& parentDir, SampledInstrumentSound& sound) {
    std::string sampleVal = extractSFZValue(line, "sample");
    std::string loVal = extractSFZValue(line, "lokey");
    std::string hiVal = extractSFZValue(line, "hikey");
    std::string centerVal = extractSFZValue(line, "pitch_keycenter");
    if (sampleVal.empty()) return false;
    juce::File sampleFile = parentDir.getChildFile(sampleVal);
    if (!sampleFile.existsAsFile() || sampleFile.isSymbolicLink()) return false;
    if (!sampleFile.isAChildOf(parentDir) && sampleFile.getParentDirectory() != parentDir) return false;
    juce::AudioFormatManager formatManager;
    formatManager.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(sampleFile));
    if (reader == nullptr) return false;
    try {
        sound.rootNote = centerVal.empty() ? 60 : std::stoi(centerVal);
        sound.loNote = loVal.empty() ? 0 : std::stoi(loVal);
        sound.hiNote = hiVal.empty() ? 127 : std::stoi(hiVal);
    } catch (const std::exception& e) {
        std::cerr << "Warning: Malformed SFZ region values: " << e.what() << "\n";
        return false;
    }
    sound.sampleRate = reader->sampleRate;
    sound.buffer = std::make_shared<juce::AudioBuffer<float>>(1, static_cast<int>(reader->lengthInSamples));
    reader->read(sound.buffer.get(), 0, static_cast<int>(reader->lengthInSamples), 0, true, false);
    return true;
}

bool AudioEngine::loadSFZFile(const std::string& sfzFilePath) {
    juce::File sfzFile(sfzFilePath);
    if (!sfzFile.existsAsFile()) return false;
    juce::StringArray lines;
    sfzFile.readLines(lines);
    std::vector<SampledInstrumentSound> newInstrument;
    juce::File parentDir = sfzFile.getParentDirectory();
    for (const auto& line : lines) {
        std::string sLine = line.trim().toStdString();
        if (sLine.rfind("<region>", 0) == 0) {
            SampledInstrumentSound sound;
            if (parseSFZRegionLine(sLine, parentDir, sound)) newInstrument.push_back(sound);
        }
    }
    if (newInstrument.empty()) return false;
    swapInstrumentSnapshot(std::move(newInstrument));
    return true;
}

const std::vector<SampledInstrumentSound>& AudioEngine::getCurrentInstrument() const {
    static const std::vector<SampledInstrumentSound> empty;
    auto* snapshot = mCurrentInstrumentSnapshot.load(std::memory_order_acquire);
    if (snapshot != nullptr) {
        return snapshot->sounds;
    }
    return empty;
}

} // namespace MusiqueBox
