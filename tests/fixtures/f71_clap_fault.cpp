/** F71 deliberately adversarial DLL. Built only by the explicit fixture target;
 * never registered by production. The scanner must survive abort and a 12-second
 * initialization (its candidate deadline is 10 seconds). No personal data/I/O.
 */
#include <clap/clap.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace {
const char* features[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT, nullptr};
const clap_plugin_descriptor_t descriptor{CLAP_VERSION, "org.tocco.f71.fault", "F71 Fault Fixture", "Tocco test fixture",
    "", "", "", "1.0", "Adversarial qualification only", features};
struct Voice {
    clap_plugin_t plugin{};
    const clap_host_t* host = nullptr;
    double rate = 48000, phase = 0, gain = 0.5;
    bool sounding = false;
    double expectedTransportBeat = -1;
};
Voice& voice(const clap_plugin_t* p) { return *static_cast<Voice*>(p->plugin_data); }
bool mode(const char* expected) { const auto* value = std::getenv("TOCCO_F71_FIXTURE_MODE"); return value && std::strcmp(value, expected) == 0; }
bool initEntry(const char*) {
    if (mode("scan-crash")) std::abort();
    if (mode("scan-timeout")) std::this_thread::sleep_for(std::chrono::seconds(12));
    return true;
}
const clap_plugin_audio_ports_t audioPorts{
    [](const clap_plugin_t*, bool in) -> uint32_t { return in ? 0 : 1; },
    [](const clap_plugin_t*, uint32_t index, bool in, clap_audio_port_info_t* info) {
        if (in || index != 0) return false;
        *info = {}; info->id = 0; info->channel_count = 2; info->flags = CLAP_AUDIO_PORT_IS_MAIN;
        info->port_type = CLAP_PORT_STEREO; info->in_place_pair = CLAP_INVALID_ID;
        std::strcpy(info->name, "Stereo"); return true;
    }};
const clap_plugin_note_ports_t notePorts{
    [](const clap_plugin_t*, bool in) -> uint32_t { return in ? 1 : 0; },
    [](const clap_plugin_t*, uint32_t index, bool in, clap_note_port_info_t* info) {
        if (!in || index != 0) return false;
        *info = {}; info->id = 0; info->supported_dialects = info->preferred_dialect = CLAP_NOTE_DIALECT_MIDI; return true;
    }};
void events(Voice& v, const clap_input_events_t* list) {
    if (!list) return;
    for (uint32_t i = 0; i < list->size(list); ++i) {
        auto* event = list->get(list, i);
        if (event->type == CLAP_EVENT_PARAM_VALUE) v.gain = reinterpret_cast<const clap_event_param_value_t*>(event)->value;
        if (event->type == CLAP_EVENT_MIDI) {
            auto* midi = reinterpret_cast<const clap_event_midi_t*>(event);
            if ((midi->data[0] & 0xf0) == 0x90) v.sounding = midi->data[2] != 0;
            if ((midi->data[0] & 0xf0) == 0x80) v.sounding = false;
        }
    }
}
const clap_plugin_params_t parameters{
    [](const clap_plugin_t*) -> uint32_t { return 1; },
    [](const clap_plugin_t*, uint32_t i, clap_param_info_t* info) {
        if (i) return false; *info = {}; info->id = 42; info->max_value = 1; info->default_value = 0.5;
        info->flags = CLAP_PARAM_IS_AUTOMATABLE; std::strcpy(info->name, "Gain"); return true;
    },
    [](const clap_plugin_t* p, clap_id id, double* value) { *value = voice(p).gain; return id == 42; },
    nullptr, nullptr,
    [](const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t*) { events(voice(p), in); }};
struct State { uint32_t magic = 0x713abcde; double gain = 0.5; };
const clap_plugin_state_t state{
    [](const clap_plugin_t* p, const clap_ostream_t* stream) {
        State data; data.gain = voice(p).gain; return stream->write(stream, &data, sizeof(data)) == sizeof(data);
    },
    [](const clap_plugin_t* p, const clap_istream_t* stream) {
        State data; if (stream->read(stream, &data, sizeof(data)) != sizeof(data) || data.magic != 0x713abcde) return false;
        voice(p).gain = data.gain; return true;
    }};
const clap_plugin_latency_t latency{[](const clap_plugin_t*) -> uint32_t { return 8192; }};
const clap_plugin_tail_t tail{[](const clap_plugin_t*) -> uint32_t { return 96000; }};
const void* extension(const clap_plugin_t*, const char* id) {
    if (!std::strcmp(id, CLAP_EXT_AUDIO_PORTS)) return &audioPorts;
    if (!std::strcmp(id, CLAP_EXT_NOTE_PORTS)) return &notePorts;
    if (!std::strcmp(id, CLAP_EXT_PARAMS)) return &parameters;
    if (!std::strcmp(id, CLAP_EXT_STATE)) return &state;
    if (!std::strcmp(id, CLAP_EXT_LATENCY)) return &latency;
    if (!std::strcmp(id, CLAP_EXT_TAIL)) return &tail;
    return nullptr;
}
/** Reject absent/wrong song clocks in the shipping offline-engine qualification. */
bool validTransport(Voice& v, const clap_process_t& block) {
    const auto* t = block.transport;
    const auto required = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE;
    if (!t || (t->flags & required) != required || std::abs(t->tempo - 90.0) > 0.0001) return false;
    if (!(t->flags & CLAP_TRANSPORT_IS_PLAYING)) { v.expectedTransportBeat = -1; return true; }
    if (v.expectedTransportBeat < 0) v.expectedTransportBeat = 4.0;
    const double beat = static_cast<double>(t->song_pos_beats) / CLAP_BEATTIME_FACTOR;
    if (std::abs(beat - v.expectedTransportBeat) > 0.00001) return false;
    v.expectedTransportBeat += block.frames_count * 1.5 / v.rate;
    return true;
}
clap_process_status process(const clap_plugin_t* p, const clap_process_t* block) {
    if (mode("process-crash")) std::abort();
    if (mode("process-error")) return CLAP_PROCESS_ERROR;
    auto& v = voice(p); events(v, block->in_events);
    if (mode("transport-check")) {
        if (!validTransport(v, *block)) return CLAP_PROCESS_ERROR;
        v.sounding = (block->transport->flags & CLAP_TRANSPORT_IS_PLAYING) != 0;
    }
    for (uint32_t i = 0; i < block->frames_count; ++i) {
        const float sample = v.sounding ? static_cast<float>(0.2 * v.gain * std::sin(v.phase)) : 0;
        v.phase += 2 * 3.141592653589793 * 261.625565 / v.rate;
        for (uint32_t c = 0; c < block->audio_outputs[0].channel_count; ++c) block->audio_outputs[0].data32[c][i] = sample;
    }
    return CLAP_PROCESS_CONTINUE;
}
const clap_plugin_t* create(const clap_plugin_factory_t*, const clap_host_t* host, const char* id) {
    if (std::strcmp(id, descriptor.id)) return nullptr;
    auto* v = new Voice; v->host = host;
    v->plugin = {&descriptor, v, [](const clap_plugin_t*) { return true; },
        [](const clap_plugin_t* p) { delete &voice(p); },
        [](const clap_plugin_t* p, double rate, uint32_t, uint32_t) { voice(p).rate = rate; return !mode("activation-failure"); },
        [](const clap_plugin_t*) {}, [](const clap_plugin_t*) { return true; }, [](const clap_plugin_t*) {},
        [](const clap_plugin_t* p) { voice(p).sounding = false; }, process, extension, [](const clap_plugin_t*) {}};
    return &v->plugin;
}
const clap_plugin_factory_t factory{[](const clap_plugin_factory_t*) -> uint32_t { return 1; },
    [](const clap_plugin_factory_t*, uint32_t i) { return i == 0 ? &descriptor : nullptr; }, create};
}
extern "C" __declspec(dllexport) const clap_plugin_entry_t clap_entry{CLAP_VERSION, initEntry, [] {},
    [](const char* id) -> const void* { return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &factory : nullptr; }};
