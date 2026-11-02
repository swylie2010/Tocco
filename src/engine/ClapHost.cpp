/** F71 CLAP-to-JUCE adapter. Discovery reads vendor descriptors, never filenames.
 * Lifecycle/state run off the audio callback. Audio uses preallocated ports and
 * event arrays; callbacks only publish atomics. Native crashes remain in-process.
 * Supported envelope: 16 ports, 32 channels total, 4096 parameters, 8192 events,
 * 65536 frames/block, 16 MiB state. Generic JUCE editors expose all parameters. */
#include <engine/ClapHost.h>
#include "../../thirdparty/clap/include/clap/clap.h"
#include <array>
#include <atomic>
#include <cmath>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>

namespace MusiqueBox {
namespace {
thread_local bool inClapAudio = false;
/** Mark CLAP audio calls even for offline rendering on the message thread. */
struct AudioScope { bool previous = inClapAudio; AudioScope() { inClapAudio = true; }
    ~AudioScope() { inClapAudio = previous; } };
/** Keep one initialized entry per DLL until its last instance has gone. */
struct Module {
    juce::DynamicLibrary library;
    const clap_plugin_entry_t* entry = nullptr;
    const clap_plugin_factory_t* factory = nullptr;
    explicit Module(const juce::String& path) {
        if (!library.open(path)) throw std::runtime_error("Cannot load CLAP library: " + path.toStdString());
        entry = static_cast<const clap_plugin_entry_t*>(library.getFunction("clap_entry"));
        if (!entry || !clap_version_is_compatible(entry->clap_version))
            throw std::runtime_error("Missing or incompatible CLAP entrypoint.");
        if (!entry->init(path.toRawUTF8())) { entry = nullptr; throw std::runtime_error("CLAP entry initialization failed."); }
        factory = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
        if (!factory) { entry->deinit(); entry = nullptr; throw std::runtime_error("CLAP plugin factory unavailable."); }
    }
    ~Module() { if (entry) entry->deinit(); }
};
/** Main/scan-thread module acquisition; never called by processBlock. */
std::shared_ptr<Module> moduleFor(const juce::String& path) {
    static std::mutex mutex;
    static std::map<juce::String, std::weak_ptr<Module>> modules;
    std::lock_guard<std::mutex> lock(mutex);
    auto& cached = modules[path];
    if (auto result = cached.lock()) return result;
    auto result = std::make_shared<Module>(path); cached = result; return result;
}
/** Read the vendor's instrument feature instead of guessing from its name. */
bool instrument(const clap_plugin_descriptor_t& d) {
    if (d.features) for (size_t n = 0; n < 128 && d.features[n]; ++n)
        if (std::strcmp(d.features[n], CLAP_PLUGIN_FEATURE_INSTRUMENT) == 0) return true;
    return false;
}
/** Stable ID binds selection to one factory entry, including multi-plugin DLLs. */
juce::PluginDescription describe(const clap_plugin_descriptor_t& d, const juce::String& path) {
    juce::PluginDescription out;
    out.name = d.name; out.descriptiveName = d.description;
    out.pluginFormatName = "CLAP"; out.manufacturerName = d.vendor; out.version = d.version;
    out.fileOrIdentifier = path; out.isInstrument = instrument(d);
    out.category = out.isInstrument ? "Synth" : "Effect";
    out.uniqueId = juce::String(d.id).hashCode(); out.deprecatedUid = out.uniqueId;
    out.lastFileModTime = juce::File(path).getLastModificationTime();
    out.numInputChannels = out.isInstrument ? 0 : 2; out.numOutputChannels = 2;
    return out;
}
/** Parameter edits publish a normalized value without allocating on audio. */
class ClapParameter final : public juce::HostedAudioProcessorParameter {
public:
    clap_param_info_t info{};
    std::atomic<float> value{0};
    std::atomic<bool> dirty{false};
    explicit ClapParameter(const clap_param_info_t& i) : info(i) { receive(i.default_value); }
    float normalize(double v) const { return static_cast<float>(juce::jlimit(0.0, 1.0,
        (v - info.min_value) / (info.max_value - info.min_value))); }
    double plain(float v) const {
        auto p = info.min_value + v * (info.max_value - info.min_value);
        return (info.flags & CLAP_PARAM_IS_STEPPED) ? std::round(p) : p;
    }
    void receive(double v) { if (std::isfinite(v)) value.store(normalize(v)); }
    float getValue() const override { return value.load(); }
    void setValue(float v) override {
        if (std::isfinite(v) && !(info.flags & CLAP_PARAM_IS_READONLY)) {
            value.store(juce::jlimit(0.0f, 1.0f, v)); dirty.store(true);
        }
    }
    float getDefaultValue() const override { return normalize(info.default_value); }
    juce::String getName(int length) const override { return juce::String(info.name).substring(0, length); }
    juce::String getLabel() const override { return {}; }
    juce::String getParameterID() const override { return juce::String(info.id); }
    bool isAutomatable() const override { return (info.flags & CLAP_PARAM_IS_AUTOMATABLE) != 0; }
    bool isDiscrete() const override { return (info.flags & CLAP_PARAM_IS_STEPPED) != 0; }
    juce::String getText(float v, int length) const override { return juce::String(plain(v)).substring(0, length); }
    float getValueForText(const juce::String& text) const override { return normalize(text.getDoubleValue()); }
};
/** Fixed storage shared by parameter changes and MIDI, in ascending sample order. */
struct Events {
    union Event { clap_event_header_t header; clap_event_param_value_t param;
        clap_event_midi_t midi; clap_event_note_t note; Event() : param{} {} };
    std::array<Event, 8192> items;
    uint32_t count = 0;
    clap_input_events_t input{this,
        [](const clap_input_events_t* list) -> uint32_t { return static_cast<Events*>(list->ctx)->count; },
        [](const clap_input_events_t* list, uint32_t i) -> const clap_event_header_t* {
            auto& e = *static_cast<Events*>(list->ctx); return i < e.count ? &e.items[i].header : nullptr;
        }};
    bool parameter(ClapParameter& p) {
        if (count == items.size()) return false;
        auto& e = items[count++].param; e = {};
        e.header = {sizeof(e), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
        e.param_id = p.info.id; e.cookie = nullptr; e.note_id = -1;
        e.port_index = e.channel = e.key = -1; e.value = p.plain(p.getValue()); return true;
    }
    bool midi(const juce::MidiMessageMetadata& m, bool clapNotes) {
        if (count == items.size() || m.numBytes > 3 || m.numBytes < 1) return false;
        const auto status = m.data[0] & 0xf0;
        if (clapNotes && m.numBytes == 3 && (status == 0x90 || status == 0x80)) {
            auto& e = items[count++].note; e = {};
            e.header = {sizeof(e), static_cast<uint32_t>(m.samplePosition), 0,
                static_cast<uint16_t>(status == 0x90 && m.data[2] ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF), 0};
            e.note_id = -1; e.port_index = 0; e.channel = m.data[0] & 15;
            e.key = m.data[1]; e.velocity = m.data[2] / 127.0; return true;
        }
        auto& e = items[count++].midi; e = {};
        e.header = {sizeof(e), static_cast<uint32_t>(m.samplePosition), 0, CLAP_EVENT_MIDI, 0};
        std::memcpy(e.data, m.data, static_cast<size_t>(m.numBytes)); return true;
    }
};
/** One adapter owns plugin lifetime, JUCE parameters and bounded port storage. */
class Instance final : public juce::AudioPluginInstance, private juce::Timer {
public:
    std::atomic<bool> failed{false};
    explicit Instance(const juce::PluginDescription& description) : AudioPluginInstance(BusesProperties{}), desc(description), module(moduleFor(desc.fileOrIdentifier)) {
        host = {CLAP_VERSION, this, "Tocco", "Tocco", "https://github.com", "F71",
            extension, requestRestart, requestProcess, requestCallback};
        create();
        try { configurePorts(); configureParameters(); configureNotes(); startTimerHz(30); }
        catch (...) { plugin->destroy(plugin); plugin = nullptr; throw; }
    }
    ~Instance() override {
        stopTimer(); releaseResources();
        if (plugin) plugin->destroy(plugin);
    }
    const juce::String getName() const override { return desc.name; }
    void fillInPluginDescription(juce::PluginDescription& d) const override { d = desc; }
    bool acceptsMidi() const override { return noteInput; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return tailSeconds; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override { return new juce::GenericAudioProcessorEditor(*this); }
    void prepareToPlay(double rate, int block) override {
        releaseResources();
        if (!std::isfinite(rate) || rate <= 0 || block <= 0 || block > 65536)
            throw std::runtime_error("CLAP unsupported rate or block size (maximum 65536 frames).");
        inputs.setSize(std::max(1, inputChannels), block); outputs.setSize(std::max(1, outputChannels), block);
        maxBlock = block; sampleRate = rate; steadyTime = 0;
        if (auto* r = get<clap_plugin_render_t>(CLAP_EXT_RENDER))
            if (!r->set(plugin, isNonRealtime() ? CLAP_RENDER_OFFLINE : CLAP_RENDER_REALTIME))
                throw std::runtime_error("CLAP refused render mode.");
        if (!plugin->activate(plugin, rate, 1, static_cast<uint32_t>(block)))
            throw std::runtime_error("CLAP activation failed.");
        active = true; restartRequested.store(false); failed.store(false); updateLatencyAndTail();
    }
    void releaseResources() override {
        if (processing) { AudioScope scope; plugin->stop_processing(plugin); processing = false; }
        if (active) { plugin->deactivate(plugin); active = false; }
    }
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override {
        AudioScope scope;
        if (!active || buffer.getNumSamples() > maxBlock || restartRequested.load()) { failed.store(true); buffer.clear(); return; }
        if (!processing) processing = plugin->start_processing(plugin);
        if (!processing) { failed.store(true); buffer.clear(); return; }
        collectEvents(midi, buffer.getNumSamples());
        if (failed.load()) { buffer.clear(); return; }
        prepareClapBlockBuffers(buffer);
        clap_process_t process{}; process.steady_time = steadyTime;
        process.frames_count = static_cast<uint32_t>(buffer.getNumSamples());
        process.audio_inputs = inputPorts.data(); process.audio_inputs_count = inputCount;
        process.audio_outputs = outputPorts.data(); process.audio_outputs_count = outputCount;
        process.in_events = &events.input; process.out_events = &outEvents;
        auto transport = transportEvent(); process.transport = &transport;
        if (plugin->process(plugin, &process) == CLAP_PROCESS_ERROR) { failed.store(true); buffer.clear(); }
        else copyOutput(buffer);
        steadyTime += buffer.getNumSamples(); midi.clear();
    }
    void getStateInformation(juce::MemoryBlock& destination) override {
        auto* state = get<clap_plugin_state_t>(CLAP_EXT_STATE);
        if (!state) throw std::runtime_error("CLAP plugin does not support state saving.");
        if (!active) flushParameters();
        juce::MemoryOutputStream stream;
        clap_ostream_t out{&stream, [](const clap_ostream_t* s, const void* data, uint64_t size) -> int64_t {
            auto& sink = *static_cast<juce::MemoryOutputStream*>(s->ctx);
            if (size > 16u * 1024u * 1024u - sink.getDataSize()) return -1;
            return sink.write(data, static_cast<size_t>(size)) ? static_cast<int64_t>(size) : -1;
        }};
        if (!state->save(plugin, &out)) throw std::runtime_error("CLAP state save failed or exceeded 16 MiB.");
        destination = stream.getMemoryBlock();
    }
    void setStateInformation(const void* data, int size) override {
        auto* state = get<clap_plugin_state_t>(CLAP_EXT_STATE);
        if (!state || size <= 0 || size > 16 * 1024 * 1024)
            throw std::runtime_error("CLAP state missing, unsupported or larger than 16 MiB.");
        const bool reactivate = active;
        if (reactivate) releaseResources();
        juce::MemoryInputStream stream(data, static_cast<size_t>(size), false);
        clap_istream_t in{&stream, [](const clap_istream_t* s, void* dest, uint64_t count) -> int64_t {
            return static_cast<juce::MemoryInputStream*>(s->ctx)->read(dest, static_cast<int>(std::min<uint64_t>(count, 16u * 1024u * 1024u)));
        }};
        if (!state->load(plugin, &in)) throw std::runtime_error("CLAP rejected corrupt or incompatible state.");
        for (auto* parameter : parameters) parameter->dirty.store(false);
        readParameters();
        if (reactivate) prepareToPlay(sampleRate, maxBlock);
    }
private:
    juce::PluginDescription desc;
    std::shared_ptr<Module> module;
    clap_host_t host{};
    const clap_plugin_t* plugin = nullptr;
    const clap_plugin_params_t* params = nullptr;
    std::vector<ClapParameter*> parameters;
    juce::AudioBuffer<float> inputs, outputs;
    std::array<clap_audio_buffer_t, 16> inputPorts{}, outputPorts{};
    std::array<float*, 32> inputPointers{}, outputPointers{};
    uint32_t inputCount = 0, outputCount = 0;
    int inputChannels = 0, outputChannels = 0, maxBlock = 0;
    bool active = false, processing = false, noteInput = false, clapNotes = false;
    double sampleRate = 48000, tailSeconds = 0;
    int64_t steadyTime = 0;
    Events events;
    std::atomic<bool> callbackRequested{false}, restartRequested{false}, rescanRequested{false};
    struct TimerInfo { clap_id id; uint32_t period; double next; };
    std::vector<TimerInfo> timers;
    clap_id nextTimer = 1;
    BusProperties pendingBus;
    bool addingPort = false;
    bool canAddBus(bool) const override { return addingPort; }
    bool canApplyBusCountChange(bool, bool adding, BusProperties& properties) override {
        if (!addingPort || !adding) return false;
        properties = pendingBus; return true;
    }
    clap_output_events_t outEvents{this, receiveEvent};
    template<class T> const T* get(const char* id) const { return static_cast<const T*>(plugin->get_extension(plugin, id)); }
    static Instance& self(const clap_host_t* h) { return *static_cast<Instance*>(h->host_data); }
    static void CLAP_ABI requestCallback(const clap_host_t* h) { self(h).callbackRequested.store(true); }
    static void CLAP_ABI requestRestart(const clap_host_t* h) { self(h).restartRequested.store(true); }
    static void CLAP_ABI requestProcess(const clap_host_t*) {} // Host continuously processes active instances.
    /** Select exact ID and name: never silently substitute a different plugin. */
    void create() {
        const auto count = module->factory->get_plugin_count(module->factory);
        if (count > 1024) throw std::runtime_error("CLAP factory exceeds 1024 descriptors.");
        for (uint32_t i = 0; i < count; ++i) {
            auto* d = module->factory->get_plugin_descriptor(module->factory, i);
            if (!d || !d->id || !d->name || !clap_version_is_compatible(d->clap_version)) continue;
            if (juce::String(d->id).hashCode() != desc.uniqueId || juce::String(d->name) != desc.name) continue;
            plugin = module->factory->create_plugin(module->factory, &host, d->id); break;
        }
        if (!plugin) throw std::runtime_error("CLAP descriptor no longer matches the scanned plugin; rescan.");
        if (!plugin->init(plugin)) { plugin->destroy(plugin); plugin = nullptr; throw std::runtime_error("CLAP plugin initialization failed."); }
    }
    /** Allocate port topology off audio and enforce the engine's channel ceiling. */
    void configurePorts() {
        auto* ports = get<clap_plugin_audio_ports_t>(CLAP_EXT_AUDIO_PORTS);
        if (!ports) throw std::runtime_error("CLAP plugin has no audio ports.");
        configureDirection(*ports, true); configureDirection(*ports, false);
        if (outputChannels == 0) throw std::runtime_error("CLAP plugin has no audio output.");
        desc.numInputChannels = inputChannels; desc.numOutputChannels = outputChannels;
    }
    void configureDirection(const clap_plugin_audio_ports_t& ports, bool input) {
        auto& count = input ? inputCount : outputCount;
        auto& channels = input ? inputChannels : outputChannels;
        auto& buffers = input ? inputPorts : outputPorts;
        auto& pointers = input ? inputPointers : outputPointers;
        count = ports.count(plugin, input);
        if (count > 16) throw std::runtime_error("CLAP exceeds 16 ports.");
        for (uint32_t i = 0; i < count; ++i) {
            clap_audio_port_info_t info{};
            if (!ports.get(plugin, i, input, &info) || info.channel_count == 0 || info.channel_count > 32u - channels)
                throw std::runtime_error("CLAP invalid ports or more than 32 channels.");
            buffers[i].channel_count = info.channel_count; buffers[i].data32 = pointers.data() + channels;
            channels += static_cast<int>(info.channel_count);
            pendingBus = {juce::String(info.name), juce::AudioChannelSet::discreteChannels(static_cast<int>(info.channel_count)), i == 0};
            addingPort = true; const bool added = addBus(input); addingPort = false;
            if (!added) throw std::runtime_error("CLAP port could not be mapped to JUCE.");
        }
    }
    void configureParameters() {
        params = get<clap_plugin_params_t>(CLAP_EXT_PARAMS);
        if (!params) return;
        auto count = params->count(plugin);
        if (count > 4096) throw std::runtime_error("CLAP exceeds 4096 parameters.");
        std::set<clap_id> ids;
        for (uint32_t i = 0; i < count; ++i) {
            clap_param_info_t info{};
            if (!params->get_info(plugin, i, &info) || !ids.insert(info.id).second ||
                !std::isfinite(info.min_value) || !std::isfinite(info.max_value) || info.max_value <= info.min_value)
                throw std::runtime_error("CLAP parameter descriptor invalid.");
            auto parameter = std::make_unique<ClapParameter>(info);
            parameters.push_back(parameter.get()); addHostedParameter(std::move(parameter));
        }
        readParameters();
    }
    void readParameters() {
        for (auto* p : parameters) { double v = 0;
            // A queued vendor rescan must not erase a host edit awaiting process/flush.
            if (p->dirty.load()) continue;
            if (params->get_value(plugin, p->info.id, &v)) p->receive(v);
        }
    }
    void configureNotes() {
        auto* ports = get<clap_plugin_note_ports_t>(CLAP_EXT_NOTE_PORTS);
        clap_note_port_info_t info{};
        noteInput = ports && ports->count(plugin, true) > 0 && ports->get(plugin, 0, true, &info);
        clapNotes = noteInput && !(info.supported_dialects & CLAP_NOTE_DIALECT_MIDI);
        if (clapNotes && !(info.supported_dialects & CLAP_NOTE_DIALECT_CLAP))
            throw std::runtime_error("CLAP note port has no supported MIDI/CLAP dialect.");
    }
    void collectEvents(const juce::MidiBuffer& midi, int frames) {
        events.count = 0;
        for (auto* p : parameters) if (p->dirty.exchange(false)) events.parameter(*p);
        if (noteInput) for (const auto m : midi) if (m.samplePosition >= 0 && m.samplePosition < frames) {
            if (events.count == events.items.size()) { failed.store(true); return; }
            events.midi(m, clapNotes);
        }
    }
    void flushParameters() {
        juce::MidiBuffer empty; collectEvents(empty, 0);
        if (params) params->flush(plugin, &events.input, &outEvents);
    }
    void prepareClapBlockBuffers(const juce::AudioBuffer<float>& buffer) {
        inputs.clear(); outputs.clear();
        for (int c = 0; c < inputChannels; ++c) {
            if (c < buffer.getNumChannels()) inputs.copyFrom(c, 0, buffer, c, 0, buffer.getNumSamples());
            inputPointers[c] = inputs.getWritePointer(c);
        }
        for (int c = 0; c < outputChannels; ++c) outputPointers[c] = outputs.getWritePointer(c);
        for (auto& port : outputPorts) port.constant_mask = 0;
    }
    void copyOutput(juce::AudioBuffer<float>& buffer) {
        for (int c = 0; c < buffer.getNumChannels(); ++c) {
            if (c < outputChannels) buffer.copyFrom(c, 0, outputs, c, 0, buffer.getNumSamples());
            else buffer.clear(c, 0, buffer.getNumSamples());
        }
    }
    clap_event_transport_t transportEvent() {
        clap_event_transport_t t{}; t.header = {sizeof(t), 0, 0, CLAP_EVENT_TRANSPORT, 0};
        if (auto* playhead = getPlayHead()) if (auto position = playhead->getPosition()) {
            if (auto bpm = position->getBpm()) { t.tempo = *bpm; t.flags |= CLAP_TRANSPORT_HAS_TEMPO; }
            if (auto beats = position->getPpqPosition()) { t.song_pos_beats = static_cast<int64_t>(*beats * CLAP_BEATTIME_FACTOR); t.flags |= CLAP_TRANSPORT_HAS_BEATS_TIMELINE; }
            if (position->getIsPlaying()) t.flags |= CLAP_TRANSPORT_IS_PLAYING;
            if (position->getIsRecording()) t.flags |= CLAP_TRANSPORT_IS_RECORDING;
        }
        return t;
    }
    static bool CLAP_ABI receiveEvent(const clap_output_events_t* list, const clap_event_header_t* e) {
        if (!e || e->space_id != 0) return false;
        auto& instance = *static_cast<Instance*>(list->ctx);
        if (e->type != CLAP_EVENT_PARAM_VALUE || e->size < sizeof(clap_event_param_value_t)) return false;
        const auto& change = *reinterpret_cast<const clap_event_param_value_t*>(e);
        for (auto* p : instance.parameters) if (p->info.id == change.param_id) { p->receive(change.value); return true; }
        return false;
    }
    void updateLatencyAndTail() {
        if (auto* latency = get<clap_plugin_latency_t>(CLAP_EXT_LATENCY))
            setLatencySamples(static_cast<int>(std::min<uint32_t>(latency->get(plugin), 10000000)));
        if (auto* tail = get<clap_plugin_tail_t>(CLAP_EXT_TAIL)) tailSeconds = tail->get(plugin) / sampleRate;
    }
    void timerCallback() override {
        try {
            if (callbackRequested.exchange(false)) plugin->on_main_thread(plugin);
            if (rescanRequested.exchange(false)) readParameters();
            if (!active) flushParameters();
            auto* api = get<clap_plugin_timer_support_t>(CLAP_EXT_TIMER_SUPPORT);
            const auto now = juce::Time::getMillisecondCounterHiRes();
            // A plugin may unregister itself in on_timer. Iterate a value snapshot.
            const auto snapshot = timers;
            for (const auto& t : snapshot) if (api && now >= t.next) {
                bool registered = false;
                for (auto& live : timers) if (live.id == t.id) { live.next = now + t.period; registered = true; }
                if (registered) api->on_timer(plugin, t.id);
            }
        } catch (...) { restartRequested.store(true); }
    }
    static const void* CLAP_ABI extension(const clap_host_t*, const char* id) {
        static const clap_host_thread_check_t threads{
            [](const clap_host_t*) { return !inClapAudio && juce::MessageManager::getInstance()->isThisTheMessageThread(); },
            [](const clap_host_t*) { return inClapAudio; }};
        static const clap_host_params_t parameterHost{
            [](const clap_host_t* h, uint32_t flags) {
                if (flags & CLAP_PARAM_RESCAN_ALL) self(h).restartRequested.store(true);
                else self(h).rescanRequested.store(true); },
            [](const clap_host_t*, clap_id, uint32_t) {}, requestCallback};
        static const clap_host_timer_support_t timerHost{registerTimer, unregisterTimer};
        if (std::strcmp(id, CLAP_EXT_THREAD_CHECK) == 0) return &threads;
        if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) return &parameterHost;
        if (std::strcmp(id, CLAP_EXT_TIMER_SUPPORT) == 0) return &timerHost;
        return nullptr;
    }
    static bool CLAP_ABI registerTimer(const clap_host_t* h, uint32_t period, clap_id* id) {
        auto& s = self(h); if (!id || s.timers.size() >= 64) return false;
        *id = s.nextTimer++; period = std::max<uint32_t>(period, 16);
        s.timers.push_back({*id, period, juce::Time::getMillisecondCounterHiRes() + period}); return true;
    }
    static bool CLAP_ABI unregisterTimer(const clap_host_t* h, clap_id id) {
        auto& timers = self(h).timers;
        for (auto it = timers.begin(); it != timers.end(); ++it)
            if (it->id == id) { timers.erase(it); return true; }
        return false;
    }
};
}
void discoverClap(const juce::String& path, juce::OwnedArray<juce::PluginDescription>& results) {
    if (!juce::File(path).existsAsFile()) throw std::runtime_error("CLAP binary is missing.");
    auto module = moduleFor(path);
    const auto count = module->factory->get_plugin_count(module->factory);
    if (count > 1024) throw std::runtime_error("CLAP factory exceeds 1024 descriptors.");
    for (uint32_t i = 0; i < count; ++i) {
        auto* d = module->factory->get_plugin_descriptor(module->factory, i);
        if (!d || !d->id || !d->name || !clap_version_is_compatible(d->clap_version)) continue;
        results.add(new juce::PluginDescription(describe(*d, path)));
    }
}
std::unique_ptr<juce::AudioPluginInstance> loadClap(const juce::PluginDescription& description) {
    return std::make_unique<Instance>(description);
}
bool clapProcessingFailed(const juce::AudioPluginInstance* instance) noexcept {
    const auto* clap = dynamic_cast<const Instance*>(instance);
    return clap && clap->failed.load(std::memory_order_relaxed);
}
}
