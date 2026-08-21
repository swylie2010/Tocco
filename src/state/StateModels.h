/**
 * StateModels defining the serializable and inspectable object graph of
 * a MusiqueBox project, including tracks, regions, and notes.
 */
#pragma once
#include <string>
#include <vector>
#include <map>
#include "../ui/LayoutMetrics.h"

namespace MusiqueBox {

enum class EffectType {
    EQ,
    Compressor,
    Reverb,
    VstPlugin
};

struct InsertEffect {
    std::string id;
    EffectType type;
    std::map<std::string, float> parameters;
    bool isBypassed{false};
    
    // VST3 specific fields
    std::string pluginPath;
    std::string pluginName;
    bool isInstrument{false};
    std::string stateBase64; // base64 string for serializing binary chunk of VST3 state
};

struct MidiNote {
    std::string id;
    int pitch{60}; // MIDI note number (C4)
    double startBeat{0.0};
    double lengthBeats{1.0};
    float velocity{0.8f}; // 0.0f to 1.0f
    double pitchOffsetCents{0.0}; // per-note pitch offset in cents (additive)
    std::string lyric; // UTF-8 syllable text (default empty)
    bool isMelisma{false}; // Melisma / continuation flag (default false)
};

struct MidiControllerEvent {
    std::string id;
    double beat{0.0};
    int type{0}; // 0: CC, 1: PitchBend
    int num{0};  // CC number (if CC)
    float value{0.0f}; // Value (0-127 for CC, -1.0 to 1.0 for PitchBend)
};

struct AutomationPoint {
    std::string id;      // e.g. "ap_1"
    double beat{0.0};    // timeline position in beats
    float value{0.0f};   // parameter value
};

struct AutomationLane {
    std::string parameterId; // "volume", "pan", or "insertId:paramName"
    std::vector<AutomationPoint> points;
};

enum class TrackAutomationMode {
    Read,
    Touch,
    Latch,
    Write
};

inline std::string trackAutomationModeToString(TrackAutomationMode mode) {
    switch (mode) {
        case TrackAutomationMode::Touch: return "Touch";
        case TrackAutomationMode::Latch: return "Latch";
        case TrackAutomationMode::Write: return "Write";
        case TrackAutomationMode::Read:
        default: return "Read";
    }
}

inline TrackAutomationMode stringToTrackAutomationMode(const std::string& str) {
    if (str == "Touch" || str == "touch") return TrackAutomationMode::Touch;
    if (str == "Latch" || str == "latch") return TrackAutomationMode::Latch;
    if (str == "Write" || str == "write") return TrackAutomationMode::Write;
    return TrackAutomationMode::Read;
}

enum class RegionType {
    Audio,
    Midi
};

enum class TakeSource {
    Recorded,
    Generated,
    Edited
};

struct Take {
    std::string takeId;
    std::string label;
    TakeSource source{TakeSource::Recorded};
    int64_t createdAtMs{0};
    
    // Payload fields: for Audio, fileReference; for MIDI, midiNotes & controllerEvents
    std::string fileReference;
    std::vector<MidiNote> midiNotes;
    std::vector<MidiControllerEvent> controllerEvents;

    // F18: Pitch profile for vocal pitch detection & correction
    std::string pitchProfileJson;
};

struct Region {
    std::string id;
    RegionType type{RegionType::Midi};
    std::string name;
    double startBeat{0.0};
    double lengthBeats{4.0};
    
    // Audio specific fields
    std::string fileReference;
    
    // MIDI specific fields
    std::vector<MidiNote> midiNotes;
    
    // Additional parameters (keep at end for initializer compatibility)
    double clipStartBeat{0.0};
    double loopOriginalBpm{0.0};
    float gain{1.0f};
    double fadeInBeats{0.0};
    double fadeOutBeats{0.0};
    bool loopEnabled{false};
    double loopLengthBeats{0.0};
    std::vector<MidiControllerEvent> controllerEvents;
    std::string lyrics;
    bool isGenerated{false};
    std::string voiceId;
    std::string modelVersion;
    std::string singingRequestPayload;
    std::string sourceMidiTrackId;
    std::string sourceMidiRegionId;
    std::string loopBpmPolicy;

    // F14: Take stack and active take ID
    std::vector<Take> takes;
    std::string activeTakeId;
    bool takesExpanded{false};
};

struct AuxSend {
    std::string targetTrackId;
    float sendLevelDb{-100.0f};
    bool isPreFader{false};
    bool isBypassed{false};
};

enum class TrackType {
    Audio,
    Midi,
    Drummer,
    Bus
};

struct Track {
    std::string id;
    std::string name;
    TrackType type{TrackType::Midi};
    float volumeDb{0.0f}; // Fader level
    float pan{0.0f};      // -1.0f (left) to 1.0f (right)
    bool isMuted{false};
    bool isSoloed{false};
    bool isArmed{false};
    std::vector<Region> regions;
    std::vector<InsertEffect> inserts;
    
    // Track synth parameters (ADSR, waveshape)
    float synthAttack{0.004f};
    float synthDecay{0.1f};
    float synthSustain{0.65f};
    float synthRelease{0.15f};
    int synthWaveShape{4};
    std::vector<AutomationLane> automationLanes;

    // Drummer parameters
    std::string drummerStyle{"Rock"};
    float drummerIntensity{0.5f};
    float drummerComplexity{0.5f};

    int inputChannel{-1};
    std::string inputDeviceId{""};

    // Row height in pixels for the timeline display (Phase 6 polish). Default
    // matches the fixed 45px row spacing every project used before this field
    // existed, so old saves render identically until a user resizes a row.
    float rowHeight{Layout::kDefaultTrackH};

    // Track color as a hex string ("#rrggbb"), empty means "use the default
    // palette color for this track's type" (Phase 6 polish).
    std::string colorHex;

    // SFZ instrument path for sampled waveshapes (Milestone V3).
    std::string sfzPath;

    // Timebase setting (Milestone T1 - Timebases)
    bool isTimebaseMusical{true};

    // Routing, Aux Sends, and VCA Group (Milestone F5 §2.4)
    std::string outputTrackId{""}; // Empty or "master" -> Master Output; otherwise target Bus track ID
    std::vector<AuxSend> sends;
    int vcaGroup{-1}; // -1 = no VCA group, 0..7 = VCA group 1..8

    // Milestone F10: Per-track singing voice override (empty -> use project defaultVoiceId)
    std::string voiceId;

    // Milestone F19: Per-track automation mode (Read, Touch, Latch, Write)
    TrackAutomationMode automationMode{TrackAutomationMode::Read};
};

struct GuestVoice {
    std::string id;
    std::string displayName;
    std::vector<std::string> tags;
    std::string licenseName;
    std::string provenance;
    bool isVerified{false};
    std::string rejectionReason;
};

struct VcaGroup {
    int id{0};
    std::string name;
    float volumeDb{0.0f};
    bool isMuted{false};
    bool isSoloed{false};
};

struct ProjectState {
    double bpm{120.0};
    int timeSignatureNumerator{4};
    int timeSignatureDenominator{4};
    float masterVolumeDb{0.0f};
    bool masterMuted{false};
    bool masterDimmed{false};
    int masterOutputPair{0};
    bool metronomeEnabled{false};
    bool countInEnabled{false};
    std::string keyRoot{"C"};
    std::string keyScale{"major"};
    std::string projectTuning{"equal_temperament"};
    
    // Milestone F10: Project default singing voice ID
    std::string defaultVoiceId{"fable-soprano-v1"};

    // Cycle region transport bounds (Beats, Milestone F7)
    double loopStart{0.0};
    double loopEnd{4.0};
    bool loopActive{false};

    // Punch in/out transport bounds (Beats, Milestone F16)
    double punchInBeat{0.0};
    double punchOutBeat{4.0};
    bool punchEnabled{false};

    std::vector<Track> tracks;
    std::vector<VcaGroup> vcaGroups;
    
    // Monotonic ID counters
    int nextTrackId{1};
    int nextRegionId{1};
    int nextTakeId{1};
    int nextNoteId{1};
    int nextControllerId{1};
    int nextAutomationPointId{1};
    int nextInsertId{1};

    // Non-serialized runtime project file path
    std::string projectFilePath;
    
    // Non-serialized runtime sandbox project root (S-1)
    std::string sandboxProjectRoot;
};

struct RecordedMidiNote {
    std::string trackId;
    int pitch;
    double startBeat;
    double lengthBeats;
    float velocity;
    int passIndex{0};
};

} // namespace MusiqueBox
