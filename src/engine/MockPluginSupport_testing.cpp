/**
 * The testing implementation of the mock-plugin seam: the fake plugins the unit
 * and E2E suites drive in place of real VST3s. Linked into unit_tests and
 * Tocco_testing ONLY -- the shipped Tocco application links
 * MockPluginSupport_disabled.cpp instead, so none of this reaches a user.
 *
 * This code previously lived inside AudioEngine.cpp behind #ifdef TOCCO_TESTING,
 * which forced the entire core library to be compiled twice. See
 * MockPluginSupport.h for why the choice now happens at link time.
 */
#include <engine/MockPluginSupport.h>
#include <atomic>
#include <map>
#include <mutex>

namespace MusiqueBox::MockPlugins {
namespace {

class MockBombException final : public std::exception {
public:
    const char* what() const noexcept override { return "Mock Bomb Exploded!"; }
};

    static std::atomic<int> gMockMultiBusSynthChannels{0};
    static std::atomic<int> gMockMultiBusEqChannels{0};
    static std::atomic<int> gMock64ChannelEffectChannels{0};
    static std::atomic<int> gMockMultiBusEqSamples{0};
    static std::mutex gMockLatencyLock;
    static std::map<std::string, int> gMockLatencies;
    static std::atomic<int> gLastDestroyedOnMessageThread{-1};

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
            mDelayBufferL.assign(65536, 0.0f);
            mDelayBufferR.assign(65536, 0.0f);
            setLatencySamples(getMockPluginLatency(pluginName.toStdString()));
        }
    
        ~MockAudioPluginInstance() override {
            gLastDestroyedOnMessageThread.store(juce::MessageManager::existsAndIsCurrentThread() ? 1 : 0);
        }
    
        void fillInPluginDescription(juce::PluginDescription& description) const override {
            description.name = pluginName;
            description.fileOrIdentifier = pluginName.contains("CLAP") ? (pluginName + ".clap") : (pluginName + "_mock_identifier");
            description.pluginFormatName = pluginName.contains("CLAP") ? "CLAP" : "VST3";
            description.isInstrument = isInst;
            description.category = isInst ? "Synth" : "Effect";
            description.manufacturerName = "Mock DAW Corp";
            description.version = "1.0.0";
        }
    
        const juce::String getName() const override { return pluginName; }
    
        void prepareToPlay(double sampleRate, int /*samplesPerBlock*/) override {
            sr = sampleRate;
            setLatencySamples(getMockPluginLatency(pluginName.toStdString()));
            mWritePos = 0;
            std::fill(mDelayBufferL.begin(), mDelayBufferL.end(), 0.0f);
            std::fill(mDelayBufferR.begin(), mDelayBufferR.end(), 0.0f);
        }
        void releaseResources() override {}
    
        void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages) override {
            setLastProcessChannels(pluginName.toRawUTF8(), buffer.getNumChannels());
            setLastProcessSamples(pluginName.toRawUTF8(), buffer.getNumSamples());
            if (pluginName == "Mock Bomb") {
                processCount++;
                if (processCount > 1) {
                    // The fixture must not allocate while the real-time tripwire
                    // is armed; otherwise it measures construction of its own
                    // std::runtime_error rather than Tocco's crash handling.
                    throw MockBombException{};
                }
            }
            int lat = getLatencySamples();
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

            if (lat > 0) {
                int numCh = buffer.getNumChannels();
                int numSamples = buffer.getNumSamples();
                float* left = buffer.getWritePointer(0);
                float* right = numCh > 1 ? buffer.getWritePointer(1) : nullptr;
                size_t sz = mDelayBufferL.size();
                for (int i = 0; i < numSamples; ++i) {
                    float inL = left[i];
                    float inR = right ? right[i] : inL;
                    size_t readPos = (mWritePos + sz - static_cast<size_t>(lat)) % sz;
                    left[i] = mDelayBufferL[readPos];
                    if (right) right[i] = mDelayBufferR[readPos];
                    mDelayBufferL[mWritePos] = inL;
                    mDelayBufferR[mWritePos] = inR;
                    mWritePos = (mWritePos + 1) % sz;
                }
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
        std::vector<float> mDelayBufferL;
        std::vector<float> mDelayBufferR;
        size_t mWritePos{0};
    };

} // anonymous namespace

bool enabled() { return true; }

void registerAll(juce::KnownPluginList& list) {
    struct MockEntry { const char* name; bool isInstrument; const char* category; const char* format; };
    static constexpr MockEntry kMocks[] = {
        { "Mock EQ", false, "Effect", "VST3" },
        { "Mock Synth", true, "Synth", "VST3" },
        { "Mock MultiBus Synth", true, "Synth", "VST3" },
        { "Mock MultiBus EQ", false, "Effect", "VST3" },
        { "Mock Bomb", false, "Effect", "VST3" },
        { "Mock 64-Channel Effect", false, "Effect", "VST3" },
        { "Mock Crash", false, "Effect", "VST3" },
        { "Mock CLAP Synth", true, "Synth", "CLAP" },
        { "Mock CLAP Effect", false, "Effect", "CLAP" },
    };

    for (const auto& entry : kMocks) {
        juce::PluginDescription desc;
        desc.name = entry.name;
        desc.fileOrIdentifier = juce::String(entry.format) == "CLAP" ? (juce::String(entry.name) + ".clap") : (juce::String(entry.name) + "_mock_identifier");
        desc.pluginFormatName = entry.format;
        desc.isInstrument = entry.isInstrument;
        desc.category = entry.category;
        desc.manufacturerName = "Mock DAW Corp";
        list.addType(desc);
    }
}

std::unique_ptr<juce::AudioPluginInstance> create(const juce::PluginDescription& desc) {
    if (!desc.fileOrIdentifier.endsWith("_mock_identifier") && !desc.fileOrIdentifier.endsWith(".clap")) return nullptr;
    const bool isMultiBus = desc.name.contains("MultiBus");
    return std::make_unique<MockAudioPluginInstance>(desc.isInstrument, desc.name, isMultiBus);
}

int lastProcessChannels(std::string_view name) {
    if (name == "Mock MultiBus Synth")     return gMockMultiBusSynthChannels.load();
    if (name == "Mock MultiBus EQ")        return gMockMultiBusEqChannels.load();
    if (name == "Mock 64-Channel Effect")  return gMock64ChannelEffectChannels.load();
    return 0;
}

void setLastProcessChannels(std::string_view name, int channels) {
    if (name == "Mock MultiBus Synth")          gMockMultiBusSynthChannels.store(channels);
    else if (name == "Mock MultiBus EQ")        gMockMultiBusEqChannels.store(channels);
    else if (name == "Mock 64-Channel Effect")  gMock64ChannelEffectChannels.store(channels);
}

int lastProcessSamples(std::string_view name) {
    if (name == "Mock MultiBus EQ") return gMockMultiBusEqSamples.load();
    return 0;
}

void setLastProcessSamples(std::string_view name, int samples) {
    if (name == "Mock MultiBus EQ") gMockMultiBusEqSamples.store(samples);
}

int getMockPluginLatency(std::string_view name) {
    std::lock_guard<std::mutex> lock(gMockLatencyLock);
    auto it = gMockLatencies.find(std::string(name));
    if (it != gMockLatencies.end()) return it->second;
    return 0;
}

void setMockPluginLatency(std::string_view name, int latencySamples) {
    std::lock_guard<std::mutex> lock(gMockLatencyLock);
    gMockLatencies[std::string(name)] = latencySamples;
}

int lastDestroyedOnMessageThread() { return gLastDestroyedOnMessageThread.load(); }
void resetLastDestroyed() { gLastDestroyedOnMessageThread.store(-1); }

} // namespace MusiqueBox::MockPlugins
