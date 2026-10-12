/**
 * StateModels defining the serializable and inspectable object graph of
 * a MusiqueBox project, including tracks, regions, and notes.
 */
#pragma once
#include <string>
#include <string_view>
#include <vector>
#include <map>
#include <algorithm>
#include <cmath>
#include "../ui/LayoutMetrics.h"
#include "TempoMap.h"
#include "TranspositionMap.h"
#include "TimingMap.h"
#include "TimingQuantize.h"

namespace MusiqueBox {

extern bool gIsHeadlessTesting;

enum class EffectType {
    EQ,
    Compressor,
    Reverb,
    Delay,
    Chorus,
    Limiter,
    AmpSim,
    Pedalboard,
    Gate,
    DeEsser,
    Saturation,
    StereoWidth,
    PitchShift,
    ModulationDelay,
    VstPlugin
};

inline std::string effectTypeToString(EffectType type) {
    switch (type) {
        case EffectType::EQ: return "EQ";
        case EffectType::Compressor: return "Compressor";
        case EffectType::Reverb: return "Reverb";
        case EffectType::Delay: return "Delay";
        case EffectType::Chorus: return "Chorus";
        case EffectType::Limiter: return "Limiter";
        case EffectType::AmpSim: return "AmpSim";
        case EffectType::Pedalboard: return "Pedalboard";
        case EffectType::Gate: return "Gate";
        case EffectType::DeEsser: return "DeEsser";
        case EffectType::Saturation: return "Saturation";
        case EffectType::StereoWidth: return "StereoWidth";
        case EffectType::PitchShift: return "PitchShift";
        case EffectType::ModulationDelay: return "ModulationDelay";
        case EffectType::VstPlugin: default: return "VstPlugin";
    }
}

struct InsertEffect {
    std::string id;
    EffectType type;
    std::map<std::string, float> parameters;
    bool isBypassed{false};
    
    // Built-in effect parameter fields
    float eqHighGain{0.0f};
    float eqLowGain{0.0f};
    float compThresholdDb{-12.0f};
    float compRatio{4.0f};
    float compAttackMs{10.0f};
    float compReleaseMs{100.0f};
    float reverbRoomSize{0.5f};
    float reverbDamping{0.5f};
    float reverbMix{0.33f};
    float delayMs{200.0f};
    float delayFeedback{0.3f};
    float delayMix{0.33f};
    float chorusRate{1.5f};
    float chorusDepth{5.0f};
    float chorusMix{0.4f};
    float limiterCeiling{-0.1f};
    float limiterRelease{100.0f};

    // VST3 specific fields
    std::string pluginPath;
    std::string pluginName;
    bool isInstrument{false};
    std::string stateBase64; // base64 string for serializing binary chunk of VST3 state

    // Milestone F33 Sitting 3: Sidechain routing
    std::string sidechainTrackId;

    /** True only for the compressor the duck SWITCH created (F33c s2).

        WHY THIS FIELD EXISTS: turning ducking off has to remove the compressor
        the switch put there, and only that one. Finding it by "a compressor
        sidechained to the same source" would also match a compressor Sowily
        placed by hand for a different reason, and the switch would delete his
        work. So the switch marks what it owns and removes nothing else. */
    bool isDuckCompressor{false};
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
    // F54: which declared tuning this note belongs to, and which step of it.
    // Empty id = an ordinary note. The sounding pitch is still pitch + cents;
    // the identity is kept so a 13-step scale's step 9 is not mistaken for the
    // nearest piano key when the note is read back, saved or exported.
    std::string tuningSystemId;
    int tuningDegree{0};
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
    std::string curveShape{"linear"}; // "linear", "exponential", "scurve"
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

    // 2026-10-06: the recorded take a Tune Take result was made FROM. Tune Take always
    // starts from that original (Sowily's choice, "1"), so each strength is a fresh try
    // that can be compared, never a tune of a tune. Empty for every other take.
    std::string tunedFromTakeId;

    // F38c: candidate performances keep their intended stereo position.
    float pan{0.0f};

    // F48 s1: nondestructive timing edits for THIS take's recording. Empty = as recorded.
    TimingMap timingMap;

    // F48 s3: a quantize waiting to be accepted or discarded (empty = none), and the
    // sentence that says what made it -- so the proposal can be heard before it is kept.
    TimingMap proposedTimingMap;
    std::string timingProposalDescription;
    // F48 s3: which version plays -- the kept edits, the recording as recorded, or the
    // proposal. Saved, so a reopened song plays the version that was chosen.
    TimingListen timingListen{TimingListen::Edited};
    // F48 s3: earlier edits set aside by Reset or by accepting a proposal, newest last,
    // so neither loses them ("reset restores the unwarped take without losing earlier
    // alternatives"). At most ProjectLimits::kMaxTimingAlternativesPerTake.
    std::vector<TimingMap> timingAlternatives;
    // F58: source beat at the start of this take; zero preserves old projects.
    double sourceOffsetBeat{0.0};
    // A partial pass keeps its real extent. Zero means an older, unknown extent.
    double capturedLengthBeats{0.0};
    // Each source can have its own beat clock. Zero inherits an old region's BPM.
    double sourceBpm{0.0};
    // Immutable file-beat clock, rebased to the capture's first sample.
    TempoMap capturedTempoMap;
};

/** F45's audible/drawn contract for the segment that starts at a point.
    Exponential is a slow-start fade (t squared); S-curve is smoothstep. */
inline double automationCurveProgress(std::string_view shape, double t) {
    t = std::clamp(t, 0.0, 1.0);
    if (shape == "exponential") return t * t;
    if (shape == "scurve") return t * t * (3.0 - 2.0 * t);
    return t;
}

inline bool isAutomationCurveShape(const std::string& shape) {
    return shape == "linear" || shape == "exponential" || shape == "scurve";
}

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
    int transposeSemitones{0};

    // F27: Service provenance tags
    std::string serviceId;
    std::string capabilityName;
    // F46: persistent, human-readable provenance for separated audio. A band
    // split must remain distinguishable from source separation after reopen.
    std::string separationMethod;
    std::string separationLabel;
    std::string separationModel;
    std::string separationQualityBasis;
    float separationQuality{0.0f};
    bool separationQualityAvailable{false};

    // F14: Take stack and active take ID
    std::vector<Take> takes;
    std::string activeTakeId;
    bool takesExpanded{false};

    // F25: Crossfade shape
    std::string crossfadeShape{"equal_power"};
    // F61: reverse the selected source window before fitting it to the timeline.
    bool reversed{false};
    bool timingShortWindow{false}; // Signalsmith 100 ms window instead of the default 120 ms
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
    std::string drummerStyle{"jack_rock"};
    float drummerIntensity{0.5f};
    float drummerComplexity{0.5f};
    std::string drummerFollowTrackId;

    int inputChannel{-1};
    std::string inputDeviceId{""};
    // F57 s1: 1 = mono (inputChannel alone), 2 = stereo (inputChannel and the
    // input after it, written as one two-channel file). Audio tracks only.
    int inputChannelCount{1};
    // F57 s1: for MIDI/drummer tracks, which MIDI channel to listen to:
    // 0 = any channel (every song before F57), 1-16 = only that one.
    int midiChannel{0};
    // F57 s1: whether an armed audio track plays its input through the
    // speakers/headphones. ON by default because every song before F57 behaved
    // that way, and recordings Sowily accepted were made like that.
    bool monitorInput{true};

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

    // Milestone F23 Sitting 2: Active Channel Strip Preset name
    std::string activeChannelStripPreset;

    // Milestone F33 Sitting 3: Ducking state
    bool isDuckSource{false};

    // Milestone F35: Track freeze state
    bool isFrozen{false};
    // F59: edit lock protects this track's regions, notes and automation from
    // every edit route. Not freeze: a locked track still plays live and its
    // mixer controls still move. Enforced once, in UndoStack (EditProtection.h).
    bool editLocked{false};
    std::string frozenFileReference;
    bool isDucked{false};
    std::string duckSourceTrackId;
    bool followProjectTranspose{true}; // Drummer tracks always keep their original pitch.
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

struct SelectionState {
    std::vector<std::string> selectedNoteIds;
    std::vector<std::string> selectedRegionIds;
    std::vector<std::string> selectedTrackIds;
    std::vector<std::string> selectedAutomationPointIds;

    void clear() {
        selectedNoteIds.clear();
        selectedRegionIds.clear();
        selectedTrackIds.clear();
        selectedAutomationPointIds.clear();
    }

    bool isEmpty() const {
        return selectedNoteIds.empty() && selectedRegionIds.empty() && 
               selectedTrackIds.empty() && selectedAutomationPointIds.empty();
    }
};

struct DetectedChordMarker {
    double timeSec{0.0};
    double beat{0.0};
    std::string chord;
    float confidence{1.0f};
    // R23 s2 rule 1: false means `confidence` was never computed and must not be
    // read as one. A bar with no energy has nothing to match a chord template
    // against; before R23 every chord was stamped 0.88f regardless of the evidence.
    // Appended last on purpose - DetectedChordMarker is aggregate-initialised
    // positionally in several tests, and appending keeps those compiling.
    bool confidenceMeasured{false};
};

struct SectionMarker {
    std::string id;
    std::string name;
    double timeSec{0.0};
    double beat{0.0};
};

/** A named arrangement span owned by Sowily, not read-only analysis output. */
struct ArrangementSection {
    std::string id;
    std::string name;
    double startBeat{0.0};
    double lengthBeats{4.0};
};

struct SongAnalysisData {
    bool hasAnalysis{false};
    std::string sourceFilePath;
    double detectedBpm{120.0};
    float bpmConfidence{1.0f};
    // R23 s2 rule 1: false means the tempo confidence could not be computed - the
    // consumer is told it is unknown rather than handed a plausible-looking number.
    bool bpmConfidenceMeasured{false};
    std::string detectedKeyRoot{"C"};
    std::string detectedKeyMode{"major"};
    float keyConfidence{1.0f};
    // R23 s2 rules 4 and 5: how each figure was arrived at, in the words of
    // assets/measurement_methods.json. Empty means the analysis never ran.
    std::string bpmMethod;
    std::string keyMethod;
    std::string sectionMethod;
    std::vector<TempoEvent> detectedTempoEvents;
    std::vector<DetectedChordMarker> detectedChords;
    std::vector<SectionMarker> sectionMarkers;
};

/** F50: only the material an accepted option actually changed is attributed. */
struct CollaborationDecision {
    std::string proposalId, author, serviceId, sourceRevision, concern;
    std::string explanation, expectedEffect, checkpointVersionId;
    double startBeat{0.0}, endBeat{0.0};
    std::vector<std::string> affectedIds;
    std::string originalMeasurementsJson, candidateMeasurementsJson;
    // F55: what made the kept option, pinned at Keep (style pack id, version, content
    // SHA-256, alternative, operation API, seed, chosen parameters). Empty = not made by a
    // generator. A pack updated or removed later cannot change what this records.
    std::string generatorJson;
};

/** F54: a declared mathematical tuning. Pitch k sounds at
 *  reference * period^(k / degreeCount) when degreeCents is empty (equal steps),
 *  or reference * period^floor(k/n) * 2^(degreeCents[k mod n] / 1200) otherwise.
 *  The period is kept as two integers so 3:1 stays exactly 3:1 through save. */
struct TuningSystem {
    std::string id;
    std::string name;
    int periodNumerator{2};
    int periodDenominator{1};
    int degreeCount{12};
    std::vector<double> degreeCents;   // empty = equal division of the period
    double referenceFrequencyHz{261.6255653005986}; // what degree 0 sounds at
    std::string mappingVersion{"f54.tuning.1"};
};

struct ProjectState {
    // R28 stage 2: durable song identity. Runtime paths can change on Save As;
    // this does not. Older projects acquire an id on their next successful save.
    std::string projectId;
    SelectionState selection;
    SongAnalysisData songAnalysis;
    double bpm{120.0};
    int timeSignatureNumerator{4};
    int timeSignatureDenominator{4};
    float masterVolumeDb{0.0f};
    bool masterMuted{false};
    bool masterDimmed{false};
    bool masterMono{false};
    std::string referenceTrackPath;
    float referenceTrackGainDb{0.0f};
    bool referenceTrackActive{false};
    bool referenceTrackMatched{false};
    int masterOutputPair{0};
    bool metronomeEnabled{false};
    bool countInEnabled{false};
    std::string keyRoot{"C"};
    std::string keyScale{"major"};
    std::string projectTuning{"equal_temperament"};
    int projectTranspose{0}; // Milestone F32 Sitting 3: Song-level transpose in semitones (-24 to +24)
    TranspositionMap transpositionMap;
    
    // Milestone F10: Project default singing voice ID
    std::string defaultVoiceId{"fable-soprano-v1"};

    // Milestone F41 Sitting 2: Optional Ostinati project ID link
    std::string ostinatiProjectId;

    // Milestone F43 Sitting 3: Provenance tracking
    std::string derivedFromSource;
    std::string derivationType;
    std::string derivationTimestamp;

    // Milestone F27: Interior service request ceiling budget
    int serviceBudget{10};

    // R19: Storage cleanup setting
    bool enableStorageCleanup{true};

    // F52 s2: the normal starter view contains musical content, not diagnostic
    // fixtures. Existing projects still restore their serialized choice. It lives
    // here, beside enableStorageCleanup,
    // for the reason R22 s3 found: a tick a project does not remember lasts until
    // the next reopen.
    bool loopBrowserHidePlaceholders{true};

    // Cycle region transport bounds (Beats, Milestone F7)
    double loopStart{0.0};
    double loopEnd{4.0};
    bool loopActive{false};

    // Punch in/out transport bounds (Beats, Milestone F16 / F34)
    double punchInBeat{0.0};
    double punchOutBeat{4.0};
    bool punchEnabled{false};
    double preRollBeats{1.0};
    double postRollBeats{1.0};
    int countInBars{1};
    // F58: overdub keeps previous MIDI; replace clears only the capture interval.
    bool midiOverdub{true};

    std::vector<Track> tracks;
    std::vector<InsertEffect> masterInserts;
    // F39c sitting 2: the master bus owns automation lanes just like a track.
    // Insert lanes use the same "fx_N:param" / "insert_N_param" namespace.
    std::vector<AutomationLane> masterAutomationLanes;
    std::string activeMasterPreset;
    std::vector<VcaGroup> vcaGroups;
    std::vector<ArrangementSection> sections;
    std::vector<CollaborationDecision> collaborationDecisions;
    std::string collaborationHistoryJson; // F56: bounded durable intentions/candidates; no preview files.
    // F54: tunings the song's notes refer to by id (see MidiNote::tuningSystemId).
    std::vector<TuningSystem> tuningSystems;

    // The destructive choice is asked once by the GUI and then persisted.
    bool sectionDeleteChoiceRemembered{false};
    bool deleteSectionContentsOnDelete{false};
    
    // Tempo map & time signature map (Milestone F32)
    TempoMap tempoMap;
    TimeSignatureMap timeSignatureMap;
    
    // Monotonic ID counters
    int nextTrackId{1};
    int nextRegionId{1};
    int nextTakeId{1};
    int nextNoteId{1};
    int nextControllerId{1};
    int nextAutomationPointId{1};
    int nextInsertId{1};
    int nextTempoEventId{1};
    int nextTimeSignatureEventId{1};
    int nextSectionId{1};
    int nextTimingAnchorId{1}; // F48 s1: "anc_N", never reused
    int nextTimingGrooveId{1}; // F48 s3: "grv_N", never reused

    // F48 s3: feels taken from a reference part, reusable on any take (TimingQuantize.h).
    std::vector<TimingGroove> timingGrooves;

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
    double pitchOffsetCents{0.0};
};

} // namespace MusiqueBox
