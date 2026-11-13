/*
==============================================================================
    test_r22_sitting3_the_serialiser_enumerates.cpp

    Milestone R22 Sitting 3 -- "The serialiser enumerates."

    What this replaces: about sixty hand-written REQUIRE lines in
    test_serializer_completeness.cpp, which never constructed an InsertEffect and
    had zero hits for tempo, time_signature, transposeSemitones, takesExpanded,
    serviceBudget or isFrozen. That is how nextTempoEventId came to be a field
    the program never saved. A longer hand-written list is not a repair; the next
    field added would be missing from it too.

    Two mechanisms, and each is honest about what it can and cannot see:

      1. FIELD COUNT (breaks the BUILD). countFields<T>() asks the compiler how
         many members an aggregate has, by brace-initialising it with one more
         probe than it will accept. Add a field to Region and the number changes
         and the static_assert fails -- whether or not anybody remembered this
         file exists. It cannot be fooled by padding, which is why this is not a
         sizeof() check.

      2. ROUND-TRIP IDENTITY (turns the TEST red). A fixture with every field set
         to a non-default value is serialised, read back, and serialised again;
         the two documents must be identical, and the first differing JSON path
         is printed when they are not. Any field the writer emits and the reader
         drops shows up here by name.

    Mechanism 1 sees a field that reaches NEITHER half of the serialiser.
    Mechanism 2 sees a field that reaches only one half. Together they cover the
    two ways a field goes missing. Neither can see a field that is populated in
    the fixture, written, and read -- correctly -- but stored under a name that
    means something else; nothing mechanical can.
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <state/PathUtils.h>
#include <shadow/ShadowState.h>
#include <common/AppLogger.h>
#include <juce_core/juce_core.h>
#include <cstddef>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>

#include "TestFixtures.h"
#include <vector>

using namespace MusiqueBox;

namespace {

// ---------------------------------------------------------------------------
// Mechanism 1: how many members does this aggregate have?
// ---------------------------------------------------------------------------

/** Converts to anything, in unevaluated context only. Never defined. */
struct AnyField {
    template <class T> constexpr operator T() const;
};

template <class T, class... A>
struct BraceInitialisable {
    template <class U, class = decltype(U{ std::declval<A>()... })>
    static std::true_type probe(int);
    template <class U>
    static std::false_type probe(...);
    static constexpr bool value = decltype(probe<T>(0))::value;
};

template <class T, class... A>
constexpr std::size_t countFields() {
    if constexpr (BraceInitialisable<T, A..., AnyField>::value) {
        return countFields<T, A..., AnyField>();
    } else {
        return sizeof...(A);
    }
}

// The counter is only a guard if it changes its answer when a field is added.
// These two witnesses differ by exactly one field, and they are the red fixture
// for mechanism 1 (Rule 27-A): if countFields answered a constant, they would be
// equal and this file would not compile.
struct TwoFieldWitness { std::string a; int b; };
struct ThreeFieldWitness { std::string a; int b; double c; };
static_assert(countFields<TwoFieldWitness>() == 2, "countFields cannot count.");
static_assert(countFields<ThreeFieldWitness>() == 3, "countFields cannot count.");
static_assert(countFields<TwoFieldWitness>() != countFields<ThreeFieldWitness>(),
              "countFields does not notice a field being added, so it guards nothing.");

// ---------------------------------------------------------------------------
// Mechanism 2: the first place two JSON documents differ, by path.
// ---------------------------------------------------------------------------

std::string firstDifference(const juce::var& a, const juce::var& b, const std::string& path) {
    // Arrays first: juce::var::isObject() answers true for an array too, because
    // JUCE's array variant type derives from its object variant type.
    if (a.isArray() || b.isArray()) {
        auto* aa = a.getArray();
        auto* ba = b.getArray();
        if (aa == nullptr || ba == nullptr) return path + " (one side stopped being a list)";
        if (aa->size() != ba->size()) {
            return path + " (" + std::to_string(aa->size()) + " items became "
                 + std::to_string(ba->size()) + ")";
        }
        for (int i = 0; i < aa->size(); ++i) {
            std::string d = firstDifference((*aa)[i], (*ba)[i], path + "[" + std::to_string(i) + "]");
            if (!d.empty()) return d;
        }
        return "";
    }
    if (a.isObject() && b.isObject()) {
        auto* ao = a.getDynamicObject();
        auto* bo = b.getDynamicObject();
        if (ao == nullptr || bo == nullptr) return path + " (one side is not an object)";
        for (const auto& prop : ao->getProperties()) {
            const std::string key = prop.name.toString().toStdString();
            if (!bo->hasProperty(prop.name)) return path + "." + key + " (missing after the round trip)";
            std::string d = firstDifference(prop.value, bo->getProperty(prop.name), path + "." + key);
            if (!d.empty()) return d;
        }
        for (const auto& prop : bo->getProperties()) {
            if (!ao->hasProperty(prop.name)) {
                return path + "." + prop.name.toString().toStdString() + " (appeared from nowhere)";
            }
        }
        return "";
    }
    if (a.toString() != b.toString()) {
        return path + " ('" + a.toString().toStdString() + "' became '"
             + b.toString().toStdString() + "')";
    }
    return "";
}

std::string roundTripDifference(const std::string& json) {
    ProjectState reloaded;
    if (!deserializeProject(json, reloaded)) return "the document would not parse at all";
    std::string again = serializeProject(reloaded, 0.0, false);
    return firstDifference(juce::JSON::parse(juce::String(json)),
                           juce::JSON::parse(juce::String(again)),
                           "project");
}

// ---------------------------------------------------------------------------
// Mechanism 3: is every field of the struct MENTIONED by the serialiser at all?
//
// Mechanism 2 cannot see a field that reaches NEITHER half: the writer omits it,
// so both documents omit it, so they match. That is precisely how
// drummerFollowTrackId, takesExpanded, serviceId and capabilityName came to be
// fields the program never saved. This one reads the struct definitions out of
// StateModels.h -- so a field added tomorrow is picked up without anyone editing
// a list here -- and requires each name to appear somewhere in ShadowState.h.
// ---------------------------------------------------------------------------

/** The repository's src/ directory, found from the working directory or the binary. */
juce::File sourceRoot() {
    juce::File candidate = juce::File::getCurrentWorkingDirectory().getChildFile("src");
    if (candidate.isDirectory()) return candidate;
    return juce::File::getSpecialLocation(juce::File::currentExecutableFile)
        .getParentDirectory().getParentDirectory().getParentDirectory().getChildFile("src");
}

std::string toSnakeCase(const std::string& camel) {
    std::string out;
    for (size_t i = 0; i < camel.size(); ++i) {
        char c = camel[i];
        if (c >= 'A' && c <= 'Z') {
            if (i > 0) out += '_';
            out += static_cast<char>(c - 'A' + 'a');
        } else {
            out += c;
        }
    }
    return out;
}

/** Every data member declared in `struct <name> { ... };` in StateModels.h. */
std::vector<std::string> declaredFieldsOf(const std::string& structName) {
    juce::String text = sourceRoot().getChildFile("state").getChildFile("StateModels.h").loadFileAsString();
    juce::String opener = "struct " + juce::String(structName) + " {";
    int start = text.indexOf(opener);
    if (start < 0) return {};
    juce::String body = text.substring(start + opener.length());
    int end = body.indexOf("\n};");
    if (end >= 0) body = body.substring(0, end);

    std::vector<std::string> names;
    juce::StringArray lines = juce::StringArray::fromLines(body);
    for (auto rawLine : lines) {
        juce::String line = rawLine.upToFirstOccurrenceOf("//", false, false).trim();
        if (line.isEmpty() || line.startsWith("*") || line.startsWith("/*")
            || line.startsWith("}") || line.startsWith("{")) {
            continue;
        }
        int cut = -1;
        for (int i = 0; i < line.length(); ++i) {
            juce::juce_wchar c = line[i];
            if (c == '{' || c == '=' || c == ';') { cut = i; break; }
        }
        if (cut <= 0) continue;
        juce::String decl = line.substring(0, cut).trim();
        if (decl.containsChar('(') || decl.containsChar(')')) continue;  // a method, not a field
        if (!decl.containsChar(' ')) continue;            // no type, so not a field
        juce::String name = decl.fromLastOccurrenceOf(" ", false, false).trim();
        if (name.isEmpty() || !juce::CharacterFunctions::isLetter(name[0])) continue;
        names.push_back(name.toStdString());
    }
    return names;
}

/**
 * Fields deliberately NOT persisted, each with the reason it is not.
 * Anything absent from this list must appear in the serialiser.
 */
bool isDeliberatelyNotPersisted(const std::string& structName, const std::string& field) {
    if (structName != "ProjectState") return false;
    // projectFilePath / sandboxProjectRoot: a project file that stores its own
    //   location on one machine is the exact poison R22 exists to remove.
    // selection: what is highlighted on screen is not part of the song, and
    //   saving it would make two people's saves of the same music differ.
    // compatibilityWarnings: F69 load-time notices derived on each deserializeProject
    //   call from unknown effect types or clamped parameters.
    return field == "projectFilePath" || field == "sandboxProjectRoot" || field == "selection"
        || field == "compatibilityWarnings";
}

// ---------------------------------------------------------------------------
// The fixture: every field set to something no default would produce.
// ---------------------------------------------------------------------------

InsertEffect makeInsert(const std::string& id, EffectType type) {
    InsertEffect fx;
    fx.id = id;
    fx.type = type;
    fx.parameters["drive"] = 0.77f;
    fx.parameters["mix"] = 0.31f;
    fx.isBypassed = true;
    fx.eqHighGain = 3.5f;
    fx.eqLowGain = -2.5f;
    fx.compThresholdDb = -18.5f;
    fx.compRatio = 6.5f;
    fx.compAttackMs = 12.5f;
    fx.compReleaseMs = 155.0f;
    fx.reverbRoomSize = 0.71f;
    fx.reverbDamping = 0.29f;
    fx.reverbMix = 0.44f;
    fx.delayMs = 375.0f;
    fx.delayFeedback = 0.42f;
    fx.delayMix = 0.51f;
    fx.chorusRate = 2.25f;
    fx.chorusDepth = 7.5f;
    fx.chorusMix = 0.62f;
    fx.limiterCeiling = -0.7f;
    fx.limiterRelease = 210.0f;
    fx.pluginPath = "plugins/Thing.vst3";
    fx.pluginName = "Thing";
    fx.isInstrument = true;
    fx.stateBase64 = "QUJDREVG";
    if (type == EffectType::VstPlugin) fx.pluginAssetPaths = {"samples/declared.wav", "samples/second.wav"};
    fx.sidechainTrackId = "trk_kick";
    fx.isDuckCompressor = true;
    fx.ownerPatch = "Bright Grand";   // F64: carried as owner_patch; non-empty so a drop fails the round trip
    fx.presetName = "Vocal Air";      // F69: carried as preset_name; non-empty so a drop fails the round trip
    fx.ownerRig = "Edge Blues";       // F70: carried as owner_rig; non-empty so a drop fails the round trip
    fx.rigStage = "amp";              // F70: carried as rig_stage
    return fx;
}

ProjectState buildFullyPopulatedProject() {
    ProjectState p;

    p.selection.selectedNoteIds = { "note_1" };
    p.selection.selectedRegionIds = { "rgn_1" };
    p.selection.selectedTrackIds = { "trk_1" };
    p.selection.selectedAutomationPointIds = { "ap_1" };

    p.songAnalysis.hasAnalysis = true;
    p.songAnalysis.sourceFilePath = "audio/source.wav";
    p.songAnalysis.detectedBpm = 143.5;
    p.songAnalysis.bpmConfidence = 0.81f;
    p.songAnalysis.detectedKeyRoot = "Eb";
    p.songAnalysis.detectedKeyMode = "minor";
    p.songAnalysis.keyConfidence = 0.66f;
    p.songAnalysis.detectedTempoEvents.push_back(TempoEvent{"te_a", 0.0, 143.5, TempoCurveType::Step});
    p.songAnalysis.detectedChords.push_back(DetectedChordMarker{1.5, 3.0, "Cmaj7", 0.72f});
    p.songAnalysis.sectionMarkers.push_back(SectionMarker{"sec_1", "Chorus", 12.0, 24.0});

    p.bpm = 142.5;
    p.timeSignatureNumerator = 7;
    p.timeSignatureDenominator = 8;
    p.masterVolumeDb = -3.5f;
    p.masterMuted = true;
    p.masterDimmed = true;
    p.masterMono = true;
    p.referenceTrackPath = "audio/reference.wav";
    p.referenceTrackGainDb = -4.5f;
    p.referenceTrackActive = true;
    p.referenceTrackMatched = true;
    p.masterOutputPair = 2;
    p.metronomeEnabled = true;
    p.countInEnabled = true;
    p.keyRoot = "F#";
    p.keyScale = "minor";
    p.projectTuning = "quarter_tone_24_edo";
    p.projectTranspose = -5;
    p.transpositionMap.events = {{"initial", 0, -5}, {"change", 8, 2}};
    p.defaultVoiceId = "fable-tenor-v2";
    p.projectId = "project-r28-durable-id";
    p.nextTimingAnchorId = 42;
    p.ostinatiProjectId = "ost_42";
    p.songNotes = "Bridge: try the minor four.\nTake 3 is the keeper."; // F72
    p.songFeel = "half_time"; // R39: the person's word on how the song walks
    // Hearing H3: one AI point the person changed, so every field (ai_wrote too) is off its default.
    p.heardSheet.push_back({"heard_6", "rgn_1", 42.5, "turn", "It opens up here.", "ai", "The key changes."});
    p.nextHeardPointId = 7;
    p.derivedFromSource = "audio/original_mix.wav";
    p.derivationType = "variation";
    p.derivationTimestamp = "2026-08-31T09:00:00Z";
    p.serviceBudget = 7;
    p.enableStorageCleanup = false;
    p.loopBrowserHidePlaceholders = true;
    p.loopStart = 8.0;
    p.loopEnd = 16.0;
    p.loopActive = true;
    p.punchInBeat = 12.0;
    p.punchOutBeat = 14.0;
    p.punchEnabled = true;
    p.preRollBeats = 2.5;
    p.postRollBeats = 3.5;
    p.midiOverdub = false;
    p.countInBars = 3;
    p.activeMasterPreset = "Glue Bus";
    p.masterInserts.push_back(makeInsert("fx_master_1", EffectType::Limiter));
    AutomationLane masterLane;
    masterLane.parameterId = "fx_0:ceiling_db";
    masterLane.points.push_back({"ap_master_1", 2.0, -3.0f, "linear"});
    p.masterAutomationLanes.push_back(masterLane);

    p.tempoMap.events.push_back(TempoEvent{"tempo_1", 0.0, 142.5, TempoCurveType::Step});
    p.tempoMap.events.push_back(TempoEvent{"tempo_2", 16.0, 96.0, TempoCurveType::LinearRamp});
    p.timeSignatureMap.events.push_back(TimeSignatureEvent{"tsig_1", 0.0, 7, 8});
    p.timeSignatureMap.events.push_back(TimeSignatureEvent{"tsig_2", 32.0, 5, 4});

    p.nextTrackId = 42;
    p.nextRegionId = 101;
    p.nextTakeId = 55;
    p.nextNoteId = 200;
    p.nextControllerId = 300;
    p.nextAutomationPointId = 400;
    p.nextInsertId = 500;
    p.nextTempoEventId = 17;
    p.nextTimeSignatureEventId = 23;

    VcaGroup vca;
    vca.id = 3;
    vca.name = "Vocals VCA";
    vca.volumeDb = -1.5f;
    vca.isMuted = true;
    vca.isSoloed = true;
    p.vcaGroups.push_back(vca);

    Track t;
    t.followProjectTranspose = false;
    t.id = "trk_1";
    t.name = "Lead Audio Track";
    t.type = TrackType::Audio;
    t.volumeDb = -6.0f;
    t.pan = -0.5f;
    t.isMuted = true;
    t.isSoloed = true;
    t.isArmed = true;
    t.inserts.push_back(makeInsert("fx_1", EffectType::Compressor));
    t.inserts.push_back(makeInsert("fx_2", EffectType::PitchShift));
    t.inserts.push_back(makeInsert("fx_3", EffectType::VstPlugin));
    t.synthAttack = 0.012f;
    t.synthDecay = 0.25f;
    t.synthSustain = 0.4f;
    t.synthRelease = 0.3f;
    t.synthWaveShape = 2;
    t.drummerStyle = "Jazz";
    t.drummerIntensity = 0.8f;
    t.drummerComplexity = 0.7f;
    t.drummerFollowTrackId = "trk_bass";
    t.drummerSwing = 0.35f;    // F65: each differs from its default
    t.drummerFills = 0.9f;
    t.drummerGroups = 0x15u;
    t.drummerSeed = 4242u;
    t.inputChannel = 2;
    t.inputDeviceId = "in_dev_1";
    t.inputChannelCount = 2;   // F57 s1: every one differs from its default
    t.monitorInput = false;
    t.midiChannel = 9;
    t.rowHeight = 72.0f;
    t.colorHex = "#FF5500";
    t.sfzPath = "audio/instrument.sfz";
    t.patchTrimDb = -4.5f;   // F64
    t.rigName = "Edge Blues";   // F70: carried as rig_name
    t.rigBypassed = true;       // F70: carried as rig_bypassed; true so a drop fails the round trip
    // F67: a patch control set and arpeggiator settings, every field off its default.
    t.patchControls.patchName = "Fixture Pad";
    t.patchControls.catalogueVersion = 3;
    t.patchControls.mapRevision = 2;
    {
        PatchControl c;
        c.id = "space"; c.label = "Space"; c.purpose = "Closer to farther";
        c.kind = PatchControlKind::Pad; c.xLabel = "Room"; c.yLabel = "Shimmer";
        c.value = 0.25f; c.valueY = 0.75f; c.defaultValue = 0.3f; c.defaultValueY = 0.6f; c.smoothingMs = 120.0f;
        PatchControlTarget x; x.parameterId = "synth:attack"; x.authored = "synth attack";
        x.axis = 0; x.minValue = 0.01f; x.maxValue = 1.5f; x.curve = "exponential";
        PatchControlTarget y; y.parameterId = ""; y.authored = "effect 4 (Reverb): mix";
        y.axis = 1; y.minValue = 0.9f; y.maxValue = 0.1f; y.curve = "smooth"; y.unboundReason = "the patch has no effect 4";
        c.targets = {x, y};
        t.patchControls.controls.push_back(c);
    }
    t.arpeggiator.enabled = true;
    t.arpeggiator.mode = ArpMode::Order;
    t.arpeggiator.rate = ArpRate::SixteenthTriplet;
    t.arpeggiator.octaves = 3;
    t.arpeggiator.gate = 0.75f;
    t.arpeggiator.latch = true;
    t.isTimebaseMusical = false;
    t.outputTrackId = "trk_bus_1";
    t.vcaGroup = 3;
    t.voiceId = "fable-alto-v1";
    t.automationMode = TrackAutomationMode::Latch;
    t.activeChannelStripPreset = "Vocal Chain";
    t.isDuckSource = true;
    t.isFrozen = true;
    t.editLocked = true; // F59 s1
    t.frozenFileReference = "frozen_audio/trk_1_frozen.wav";
    t.isDucked = true;
    t.duckSourceTrackId = "trk_kick";

    AuxSend send;
    send.targetTrackId = "trk_bus_2";
    send.sendLevelDb = -12.5f;
    send.isPreFader = true;
    send.isBypassed = true;
    t.sends.push_back(send);

    AutomationLane lane;
    lane.parameterId = "volume";
    AutomationPoint pt;
    pt.id = "ap_1";
    pt.beat = 3.5;
    pt.value = 0.65f;
    pt.curveShape = "scurve";
    lane.points.push_back(pt);
    t.automationLanes.push_back(lane);

    Region r;
    r.id = "rgn_1";
    r.type = RegionType::Audio;
    r.name = "Chorus Vocal";
    r.reversed = true;
    r.timingShortWindow = true;
    r.startBeat = 4.0;
    r.lengthBeats = 12.0;
    r.fileReference = "audio/chorus_vocal.wav";
    r.clipStartBeat = 0.5;
    r.loopOriginalBpm = 96.0;
    r.gain = 0.85f;
    r.fadeInBeats = 0.25;
    r.fadeOutBeats = 0.75;
    r.loopEnabled = true;
    r.loopLengthBeats = 4.0;
    r.lyrics = "hold on";
    r.lyricsSource = "Typed or corrected by the person in Tocco's Words window, 2026-11-08.";
    r.isGenerated = true;
    r.voiceId = "fable-tenor-v2";
    r.modelVersion = "v3.1";
    r.singingRequestPayload = "{\"test\":true}";
    r.sourceMidiTrackId = "trk_midi_1";
    r.sourceMidiRegionId = "rgn_midi_1";
    r.loopBpmPolicy = "apply";
    r.transposeSemitones = -3;
    r.fixedPitch = true;
    r.serviceId = "svc_singer";
    r.capabilityName = "sing";
    r.separationMethod = "source_separation_model";
    r.separationLabel = "Source separation — fixture";
    r.separationModel = "fixture-model-1";
    r.separationQualityBasis = "known-isolated fixture correlation minus leakage";
    r.separationQuality = 0.73f;
    r.separationQualityAvailable = true;
    r.takesExpanded = true;
    r.crossfadeShape = "linear";

    MidiNote note;
    note.id = "note_1";
    note.pitch = 67;
    note.startBeat = 1.25;
    note.lengthBeats = 0.75;
    note.velocity = 0.55f;
    note.pitchOffsetCents = 12.5;
    note.lyric = "hold";
    note.isMelisma = true;
    note.tuningSystemId = "ed3_13";   // F54: a step of the tuning declared below
    note.tuningDegree = 4;
    r.midiNotes.push_back(note);

    MidiControllerEvent ctrl;
    ctrl.id = "cc_1";
    ctrl.beat = 2.5;
    ctrl.type = 1;
    ctrl.num = 74;
    ctrl.value = 0.35f;
    r.controllerEvents.push_back(ctrl);

    Take take;
    take.takeId = "take_101";
    take.label = "Pass 1 Tuned";
    take.source = TakeSource::Edited;
    take.createdAtMs = 1700000000000LL;
    take.fileReference = "audio/tuned_vocal_lead.wav";
    take.midiNotes.push_back(note);
    take.controllerEvents.push_back(ctrl);
    take.pitchProfileJson = "{\"notes\":[{\"pitch\":60,\"cents\":12.5}]}";
    take.tunedFromTakeId = "take_recorded_original";   // 2026-10-06: non-empty, so a dropped field fails the round trip
    take.pan = -0.75f;
    take.arpCaptured = true;   // F67: a captured arpeggio, never arpeggiated again
    // F65: a drummer recipe with every field off its default.
    take.drummerRecipe.generatorVersion = 3; take.drummerRecipe.styleId = "hip_hop"; take.drummerRecipe.styleVersion = 2;
    take.drummerRecipe.intensity = 0.15f; take.drummerRecipe.complexity = 0.85f; take.drummerRecipe.swing = 0.6f;
    take.drummerRecipe.fills = 0.05f; take.drummerRecipe.groups = 0x2Au; take.drummerRecipe.seed = 77u;
    take.drummerRecipe.followTrackId = "trk_bass"; take.drummerRecipe.followStartBeat = 4.0;
    take.drummerRecipe.followEndBeat = 36.0; take.drummerRecipe.followRevision = "0123456789abcdef";
    take.drummerRecipe.followConfidence = 0.875; take.drummerRecipe.followUsed = true;
    take.sourceOffsetBeat = 1.25;
    take.capturedLengthBeats = 7.5;
    take.sourceBpm = 97.0;
    take.capturedTempoMap.events = {{"capture_start", 0, 97}, {"capture_change", 2, 73}};
    take.timingMap.revision = 3;
    take.timingMap.sourceLengthSamples = 96000;
    take.timingMap.sourceSampleRate = 48000.0;
    take.timingMap.anchors = {{"anc_7", 0.0, 0.0, true}, {"anc_8", 0.55, 1.0, false}, {"anc_9", 2.0, 4.0, true}};
    // F48 s3: a proposal waiting, playing, and one earlier version kept.
    take.proposedTimingMap = take.timingMap;
    take.proposedTimingMap.anchors[1].targetOffsetBeats = 1.05;
    take.timingProposalDescription = "Quantize toward the 1-beat grid at 50% strength, swing 0%: 1 anchor moves.";
    take.timingListen = TimingListen::Proposed;
    take.timingAlternatives.push_back(take.timingMap);
    take.timingAlternatives.back().anchors[1].targetOffsetBeats = 1.2;
    r.takes.push_back(take);
    r.activeTakeId = "take_101";

    t.regions.push_back(r);
    p.tracks.push_back(t);

    // F48 s3: a kept groove (one cycle position the reference never played, held as NaN).
    TimingGroove groove;
    groove.id = "grv_4";
    groove.name = "Drums, beats 0.0000 to 16.0000";
    groove.sourceTrackId = t.id;
    groove.sourceRegionId = r.id;
    groove.startBeat = 0.0;
    groove.endBeat = 16.0;
    groove.onsetCount = 12;
    groove.shape.stepBeats = 0.5;
    groove.shape.offsets = {0.0, 0.08, -0.02, std::nan(""), 0.0, 0.09, -0.01, 0.07};
    groove.shape.cycleSteps = 8;
    p.timingGrooves.push_back(groove);
    p.nextTimingGrooveId = 5;
    TuningSystem tuning;              // F54: every field differs from its default
    tuning.id = "ed3_13"; tuning.name = "13 equal divisions of 3:1";
    tuning.periodNumerator = 3; tuning.periodDenominator = 1; tuning.degreeCount = 13;
    tuning.referenceFrequencyHz = 220.0; tuning.mappingVersion = "f54.tuning.1";
    p.tuningSystems.push_back(tuning);
    TuningSystem table; table.id = "five_steps"; table.name = "Five written steps";
    table.periodNumerator = 2; table.periodDenominator = 1; table.degreeCount = 5;
    table.degreeCents = {0.0, 240.0, 480.0, 720.0, 960.0}; table.referenceFrequencyHz = 261.5;
    p.tuningSystems.push_back(table);
    // F56: a nonempty rejected decision must survive; the empty default would hide omission.
    p.collaborationHistoryJson = R"({"schema_version":1,"generation":1,"intentions":[],"active_intention":"","expired_records":2,"candidates":[{"id":"rejected-fixture","status":"rejected","generation":1,"concern":"Keep the original melody","decision_reason":"The original leaves more space"}]})";
    // F77: a real nonempty movie exercises the nested schema and owned path.
    p.movie.path = "audio/numbered-scene.mp4";
    p.movie.identity = std::string(64, 'b');
    p.movie.durationSeconds = 17.25; p.movie.offsetSeconds = -1.125;
    p.movie.frameRate = 29.97; p.movie.width = 640; p.movie.height = 360;
    p.movie.hasAudio = true;
    p.movie.usesPresentationTimestamps = true; // Required invariant, not an optional default.
    return p;
}

} // namespace

TEST_CASE("R22 s3 - the state's field counts are what the serialiser was written against",
          "[r22][r22s3]") {
    // If one of these fails, a field was added to the state. Populate it in
    // buildFullyPopulatedProject(), make the serialiser carry it, then change the
    // number here. Changing only the number is the one wrong answer.
    // 26 -> 27, F33c s2: InsertEffect gained isDuckCompressor. The number was
    // changed LAST -- the field is carried by serializeInsertEffect and
    // deserializeInsertEffect and is populated in makeInsert() above, so the
    // round-trip case below actually exercises it.
    // 27 -> 28, F64 stage 2: ownerPatch (the instrument patch an effect came with).
    // Carried as owner_patch by serializeInsertEffect / deserializeInsertEffect and
    // populated non-empty in makeInsert() above before this number was changed.
    // 28 -> 30, F69: presetName (carried as preset_name, populated non-empty in
    // makeInsert() above) and unknownTypeName (carried as the preserved type string
    // when an unrecognized effect type is round-tripped).
    // 30 -> 32, F70: ownerRig and rigStage (carried as owner_rig / rig_stage, populated
    // non-empty in makeInsert() and asserted by name after load before this number changed).
    // F71: declared resources survive load. The unavailable reason is a transient
    // diagnostic recomputed by the loader, tested separately in test_f71_plugins.
    CHECK(countFields<InsertEffect>() == 34u);
    // 9 -> 10, F48 s1: Take gained timingMap. Carried by serializeTimingMap /
    // deserializeTimingMap and populated in buildFullyPopulatedProject() above (three
    // anchors, a revision and a source identity), so the exact round trip exercises it.
    // 10 -> 14, F48 s3: proposedTimingMap, timingProposalDescription, timingListen and
    // timingAlternatives. Carried by serializeTimingVersions / deserializeTimingVersions and
    // populated above (a proposal, playing, one earlier version), so the round trip exercises them.
    // 14 -> 15, 2026-10-06: tunedFromTakeId (Tune Take starts from the original recording).
    // Carried as tuned_from_take_id and populated above with a non-empty id, so the exact
    // round trip fails if it is dropped.
    // 15 -> 18, F58: source offset, captured extent and source clock. Each is
    // populated non-default above and compared by the exact round-trip guard.
    // F63: the recorded source tempo map is populated above and persisted exactly.
    // 19 -> 20, F65: drummerRecipe (how a drummer take was made). Carried as
    // drummer_recipe; every field populated off its default above and asserted by
    // name after load below before this number changed.
    // 20 -> 21, F67: arpCaptured (a take baked from an arpeggio). Carried as arp_captured;
    // populated true above and asserted by name after load below before this number changed.
    CHECK(countFields<Take>() == 21u);
    // F61: both new flags are populated true above and asserted after load below.
    // 39 -> 40, Hearing H2 part 2: lyricsSource (where a recording's words came from). Carried as
    // lyrics_source; populated above and asserted by name after load below before this number changed.
    CHECK(countFields<Region>() == 40u);
    // 37 -> 40, F57 s1: inputChannelCount, monitorInput and midiChannel. Carried by
    // serializeTrack / deserializeTrack as input_channel_count, monitor_input and
    // midi_channel, and populated above with non-default values, so the exact round
    // trip below fails if any of the three is dropped.
    // 40 -> 41, F59 s1: editLocked. Carried as edit_locked and populated true
    // above, so the exact round trip fails if it is dropped.
    // F63: followProjectTranspose is false above so omission fails the round trip.
    // 42 -> 43, F64 stage 2: patchTrimDb (the instrument patch's measured level trim).
    // Carried as patch_trim_db and populated -4.5 above before this number changed.
    // 43 -> 47, F65: drummerSwing, drummerFills, drummerGroups, drummerSeed (the
    // direction the next drummer take follows). Populated off default above and
    // asserted by name after load below before this number changed.
    // 47 -> 49, F67: patchControls and arpeggiator. Carried as patch_controls and
    // arpeggiator; populated off default above (a pad with a bound and an unbound target,
    // every arpeggiator setting) and asserted field by field after load below.
    // 49 -> 51, F70: rigName and rigBypassed (carried as rig_name / rig_bypassed, populated
    // off default above and asserted by name after load before this number changed).
    CHECK(countFields<Track>() == 51u);
    // 55 -> 59, F45: editable sections, their ID counter, and the remembered
    // delete-content choice are all carried by ShadowState and exercised by the
    // F45 exact round-trip proof.
    // 59 -> 60, R28: durable projectId binds sidecars and background results to
    // the song that created them; the exact round-trip below exercises it.
    // 60 -> 61, F48 s1: nextTimingAnchorId, saved as next_timing_anchor_id and raised
    // past the anchor ids in the file on load; populated as 42 above.
    // 61 -> 63, F48 s3: nextTimingGrooveId and timingGrooves, carried by
    // serializeTimingGrooves / deserializeTimingGrooves; populated above (grv_4, counter 5).
    // 63 -> 64, F50: collaborationDecisions records only the accepted option's
    // provenance and measured evidence. ShadowState carries the bounded list;
    // F50's accept/save/reopen proof exercises its round trip.
    // 64 -> 65, F54: tuningSystems (declared tunings notes refer to). Carried by
    // serializeTuningSystems / deserializeTuningSystem and populated above with an equal-step
    // and a written-step tuning, so the exact round trip exercises both shapes.
    // 65 -> 66, F56: collaborationHistoryJson is populated above and carried by
    // ShadowState as schema-checked collaboration_history; the exact round trip exercises it.
    // 66 -> 67, F58: explicit MIDI replace/overdub mode, populated false above.
    // F63: transpositionMap has two non-default boundaries above.
    // 68 -> 69, F69: compatibilityWarnings (load-time notices for unknown effect types
    // or clamped parameters, exposed in project_metadata.compatibility_warnings).
    // 69 -> 70, F72: songNotes, saved as song_notes (only when non-empty) and populated
    // above with two lines, so the exact round trip exercises it.
    // 70 -> 71, F77: movie is populated above and round-tripped below by every nested field.
    // 71 -> 73, Hearing H3: heardSheet (saved as heard_sheet, only when it has points) and nextHeardPointId
    // (next_heard_point_id). Populated above and asserted by name after load below before this number changed.
    // 73 -> 74, R39: songFeel, saved as song_feel (only when given) and populated above, so the exact round trip
    // exercises it.
    CHECK(countFields<ProjectState>() == 74u);
    CHECK(countFields<MovieReference>() == 9u);
}

TEST_CASE("R22 s3 - every field of the state is known to the serialiser", "[r22][r22s3]") {
    // Reads the structs out of StateModels.h, so a field added tomorrow is
    // included here without anyone remembering this file exists.
    REQUIRE(sourceRoot().isDirectory());
    juce::String shadow = sourceRoot().getChildFile("shadow").getChildFile("ShadowState.h").loadFileAsString();
    REQUIRE(shadow.length() > 1000);

    // The expected count is the COMPILER's count, not a number typed here, so
    // the two halves cannot drift: if the scan misreads the struct the mismatch
    // reads as a parse fault rather than as a clean pass.
    auto census = [&shadow](const char* name, std::size_t compilerFieldCount) {
        std::vector<std::string> declared = declaredFieldsOf(name);
        INFO("struct " << name << ": the scan read " << declared.size()
             << " fields, the compiler counts " << compilerFieldCount);
        REQUIRE(declared.size() == compilerFieldCount);

        for (const auto& field : declared) {
            if (isDeliberatelyNotPersisted(name, field)) continue;
            const bool mentioned = shadow.contains(juce::String(field))
                                || shadow.contains(juce::String(toSnakeCase(field)));
            INFO("struct " << name << ", field " << field
                 << ": never appears in ShadowState.h, so it is neither saved nor loaded");
            REQUIRE(mentioned);
        }
    };

    census("InsertEffect", countFields<InsertEffect>());
    census("Take", countFields<Take>());
    census("Region", countFields<Region>());
    census("Track", countFields<Track>());
    census("ProjectState", countFields<ProjectState>());
    // The value structs the five above are made of. curveShape lives here, and
    // it is one of the fields the round 28 review named: an S-curve automation
    // ramp came back linear on every reopen because nothing carried it.
    census("MidiNote", countFields<MidiNote>());
    census("MidiControllerEvent", countFields<MidiControllerEvent>());
    census("AutomationPoint", countFields<AutomationPoint>());
    census("AutomationLane", countFields<AutomationLane>());
    census("AuxSend", countFields<AuxSend>());
    census("VcaGroup", countFields<VcaGroup>());
    census("DetectedChordMarker", countFields<DetectedChordMarker>());
    census("SectionMarker", countFields<SectionMarker>());
    census("SongAnalysisData", countFields<SongAnalysisData>());
    census("HeardPoint", countFields<HeardPoint>());   // Hearing H3
}

TEST_CASE("R22 s3 - every populated field survives a save and a load", "[r22][r22s3]") {
    ProjectState fixture = buildFullyPopulatedProject();
    std::string json = serializeProject(fixture, 0.0, false);
    REQUIRE_FALSE(json.empty());

    std::string difference = roundTripDifference(json);
    INFO("first field lost or changed by the round trip: " << difference);
    REQUIRE(difference.empty());
}

TEST_CASE("R22 s3 - the round-trip check goes red when a field is dropped", "[r22][r22s3]") {
    // Rule 27-A, written into the sitting: a completeness test that cannot fail
    // is not a completeness test. Here a key is deliberately removed from the
    // saved document, which is exactly what a serialiser that forgot a field
    // would produce, and the check must notice.
    ProjectState fixture = buildFullyPopulatedProject();
    std::string json = serializeProject(fixture, 0.0, false);
    REQUIRE(roundTripDifference(json).empty());

    juce::var doc = juce::JSON::parse(juce::String(json));
    auto* root = doc.getDynamicObject();
    REQUIRE(root != nullptr);
    auto* meta = root->getProperty("project_metadata").getDynamicObject();
    REQUIRE(meta != nullptr);
    REQUIRE(meta->hasProperty("next_tempo_event_id"));
    meta->removeProperty("next_tempo_event_id");

    std::string maimed = juce::JSON::toString(doc).toStdString();
    std::string difference = roundTripDifference(maimed);
    REQUIRE_FALSE(difference.empty());
    REQUIRE(difference.find("next_tempo_event_id") != std::string::npos);
    // The movie's own omission must also fail the same round-trip detector.
    doc = juce::JSON::parse(juce::String(json));
    auto* movie = doc["project_metadata"]["movie"].getDynamicObject();
    REQUIRE(movie != nullptr);
    REQUIRE(movie->hasProperty("offset_seconds"));
    movie->removeProperty("offset_seconds");
    // Movie schema fields are mandatory: the hardened reader rejects omission
    // before a round trip can occur. Verify both the planted field and refusal.
    difference = firstDifference(juce::JSON::parse(juce::String(json)), doc, "project");
    INFO("Planted movie field difference: " << difference);
    REQUIRE(difference.find("project_metadata.movie.offset_seconds") != std::string::npos);
    ProjectState rejected;
    std::string parseError;
    const auto missingOffset = juce::JSON::toString(doc).toStdString();
    const bool accepted = deserializeProject(missingOffset, rejected, &parseError);
    INFO("Missing movie offset parse result: " << accepted << "; reason: " << parseError);
    REQUIRE_FALSE(accepted);
    REQUIRE(parseError.find("Invalid numeric movie metadata") != std::string::npos);
    difference = roundTripDifference(missingOffset);
    INFO("Round-trip detector result: " << difference);
    REQUIRE(difference == "the document would not parse at all");
}

TEST_CASE("R22 s3 - the fields the round 28 review named by hand are saved", "[r22][r22s3]") {
    // A floor, not a scope: these are the ones the review caught, asserted by
    // name so a regression on any of them reads as itself rather than as a JSON
    // path in a diff.
    ProjectState fixture = buildFullyPopulatedProject();
    ProjectState back;
    REQUIRE(deserializeProject(serializeProject(fixture, 0.0, false), back));

    REQUIRE(back.movie.path == "audio/numbered-scene.mp4");
    REQUIRE(back.movie.identity == std::string(64, 'b'));
    REQUIRE(back.movie.durationSeconds == 17.25);
    REQUIRE(back.movie.offsetSeconds == -1.125);
    REQUIRE(back.movie.frameRate == 29.97);
    REQUIRE(back.movie.width == 640);
    REQUIRE(back.movie.height == 360);
    REQUIRE(back.movie.hasAudio);
    REQUIRE(back.movie.usesPresentationTimestamps);
    REQUIRE(back.nextTempoEventId == 17);
    REQUIRE(back.tracks.at(0).regions.at(0).reversed);
    REQUIRE(back.tracks.at(0).regions.at(0).timingShortWindow);
    REQUIRE(back.tracks.at(0).regions.at(0).lyricsSource == "Typed or corrected by the person in Tocco's Words window, 2026-11-08.");
    REQUIRE(back.heardSheet.size() == 1);
    REQUIRE(back.heardSheet[0].aiWrote == "The key changes.");
    REQUIRE(back.heardSheet[0].atSeconds == 42.5);
    REQUIRE(back.nextHeardPointId == 7);
    REQUIRE(back.tracks.at(0).regions.at(0).fixedPitch);
    REQUIRE(back.nextTimeSignatureEventId == 23);
    REQUIRE(back.tempoMap.events.size() == 2);
    REQUIRE(back.tempoMap.events[1].bpm == 96.0);
    REQUIRE(back.timeSignatureMap.events.size() == 2);
    REQUIRE(back.timeSignatureMap.events[1].numerator == 5);
    REQUIRE(back.projectTranspose == -5);
    REQUIRE(back.serviceBudget == 7);
    REQUIRE(back.tracks.size() == 1);
    REQUIRE(back.tracks[0].drummerFollowTrackId == "trk_bass");
    // F65: the drummer's direction and a take's recipe, field by field.
    CHECK(back.tracks[0].drummerSwing == 0.35f);
    CHECK(back.tracks[0].drummerFills == 0.9f);
    CHECK(back.tracks[0].drummerGroups == 0x15u);
    CHECK(back.tracks[0].drummerSeed == 4242u);
    {
        const auto& before = fixture.tracks[0].regions[0].takes.at(0).drummerRecipe;
        const auto& after = back.tracks[0].regions[0].takes.at(0).drummerRecipe;
        CHECK(after.generatorVersion == before.generatorVersion);
        CHECK(after.styleId == before.styleId);
        CHECK(after.styleVersion == before.styleVersion);
        CHECK(after.intensity == before.intensity);
        CHECK(after.complexity == before.complexity);
        CHECK(after.swing == before.swing);
        CHECK(after.fills == before.fills);
        CHECK(after.groups == before.groups);
        CHECK(after.seed == before.seed);
        CHECK(after.followTrackId == before.followTrackId);
        CHECK(after.followStartBeat == before.followStartBeat);
        CHECK(after.followEndBeat == before.followEndBeat);
        CHECK(after.followRevision == before.followRevision);
        CHECK(after.followConfidence == before.followConfidence);
        CHECK(after.followUsed == before.followUsed);
    }
    // F67: the take's captured mark, the arpeggiator and the patch controls, field by field.
    CHECK(back.tracks[0].regions[0].takes.at(0).arpCaptured);
    CHECK(back.tracks[0].arpeggiator.enabled);
    CHECK(back.tracks[0].arpeggiator.mode == ArpMode::Order);
    CHECK(back.tracks[0].arpeggiator.rate == ArpRate::SixteenthTriplet);
    CHECK(back.tracks[0].arpeggiator.octaves == 3);
    CHECK(back.tracks[0].arpeggiator.gate == 0.75f);
    CHECK(back.tracks[0].arpeggiator.latch);
    {
        const auto& set = back.tracks[0].patchControls;
        CHECK(set.patchName == "Fixture Pad");
        CHECK(set.catalogueVersion == 3);
        CHECK(set.mapRevision == 2);
        REQUIRE(set.controls.size() == 1);
        const auto& c = set.controls[0];
        CHECK(c.id == "space"); CHECK(c.label == "Space"); CHECK(c.purpose == "Closer to farther");
        CHECK(c.kind == PatchControlKind::Pad); CHECK(c.xLabel == "Room"); CHECK(c.yLabel == "Shimmer");
        CHECK(c.value == 0.25f); CHECK(c.valueY == 0.75f);
        CHECK(c.defaultValue == 0.3f); CHECK(c.defaultValueY == 0.6f); CHECK(c.smoothingMs == 120.0f);
        REQUIRE(c.targets.size() == 2);
        CHECK(c.targets[0].parameterId == "synth:attack"); CHECK(c.targets[0].authored == "synth attack");
        CHECK(c.targets[0].axis == 0); CHECK(c.targets[0].minValue == 0.01f); CHECK(c.targets[0].maxValue == 1.5f);
        CHECK(c.targets[0].curve == "exponential");
        CHECK(c.targets[1].parameterId.empty()); CHECK(c.targets[1].authored == "effect 4 (Reverb): mix");
        CHECK(c.targets[1].axis == 1); CHECK(c.targets[1].minValue == 0.9f); CHECK(c.targets[1].maxValue == 0.1f);
        CHECK(c.targets[1].curve == "smooth"); CHECK(c.targets[1].unboundReason == "the patch has no effect 4");
    }
    REQUIRE(back.tracks[0].isFrozen);
    REQUIRE(back.tracks[0].frozenFileReference == "frozen_audio/trk_1_frozen.wav");
    REQUIRE(back.tracks[0].isDuckSource);
    REQUIRE(back.tracks[0].isDucked);
    REQUIRE(back.tracks[0].duckSourceTrackId == "trk_kick");
    REQUIRE(back.masterMono);
    REQUIRE(back.tracks[0].automationLanes.size() == 1);
    REQUIRE(back.tracks[0].automationLanes[0].points.size() == 1);
    REQUIRE(back.tracks[0].automationLanes[0].points[0].curveShape == "scurve");
    REQUIRE(back.tracks[0].regions.size() == 1);
    REQUIRE(back.tracks[0].regions[0].takesExpanded);
    REQUIRE(back.tracks[0].regions[0].transposeSemitones == -3);
    REQUIRE(back.tracks[0].inserts.size() == 3);
    REQUIRE(back.tracks[0].inserts[0].sidechainTrackId == "trk_kick");
    REQUIRE(back.tracks[0].inserts[2].stateBase64 == "QUJDREVG");
    REQUIRE(back.tracks[0].inserts[2].pluginAssetPaths == fixture.tracks[0].inserts[2].pluginAssetPaths);
    // F70: the rig an effect belongs to, its stage, and the track's rig and switch, by name.
    CHECK(back.tracks[0].inserts[0].ownerRig == "Edge Blues");
    CHECK(back.tracks[0].inserts[0].rigStage == "amp");
    CHECK(back.tracks[0].rigName == "Edge Blues");
    CHECK(back.tracks[0].rigBypassed);
}

TEST_CASE("R22 s3 - an evicted undo entry says which files it was holding", "[r22][r22s3]") {
    // s3 rule 5: an entry dropped past the depth limit may be the last thing in
    // the program that knows a file exists. Deleting on uncertainty is forbidden,
    // so the release is announced at the moment it happens.
    juce::File base = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getChildFile("ToccoTest_R22s3_Eviction");
    if (base.exists()) base.deleteRecursively();
    base.createDirectory();
    juce::File genDir = base.getChildFile(".generated");
    genDir.createDirectory();
    juce::File generated = genDir.getChildFile("generated_vocal.wav");
    generated.replaceWithText("not really audio, but a file all the same");

    ProjectState project;
    project.projectFilePath = base.getChildFile("song.tocco").getFullPathName().toStdString();
    Track t;
    t.id = "trk_1";
    t.name = "Vocals";
    t.type = TrackType::Audio;
    Region r;
    r.id = "rgn_1";
    r.name = "Verse";
    r.type = RegionType::Audio;
    r.lengthBeats = 4.0;
    r.fileReference = ".generated/generated_vocal.wav";
    t.regions.push_back(r);
    project.tracks.push_back(t);

    std::vector<std::string> released;
    // Scoped, and released explicitly below where the old code cleared it, so a
    // failing REQUIRE in between cannot leave the listener holding a reference
    // to `released` after it is destroyed (R27 sitting 1 notes).
    auto logGuard = std::make_unique<TestFixtures::ScopedGlobalLogListener>(
        [&released](const std::string& tag, const std::string& msg) {
            if (tag == "UNDO_RELEASE") released.push_back(msg);
        });

    UndoStack stack(4);   // a small depth, so eviction happens in this lifetime
    REQUIRE(stack.executeCommand(std::make_unique<DeleteRegionCommand>("rgn_1"), project));
    for (int i = 0; i < 12; ++i) {
        REQUIRE(stack.executeCommand(std::make_unique<SetProjectTransposeCommand>(i % 12), project));
    }
    logGuard.reset();

    // Expected from rule 5: one of the two, never neither.
    bool stillOnDisk = generated.existsAsFile();
    bool namedInLog = false;
    for (const auto& line : released) {
        if (line.find("generated_vocal.wav") != std::string::npos) namedInLog = true;
    }
    INFO("release lines seen: " << released.size());
    REQUIRE((stillOnDisk || namedInLog));
    REQUIRE(namedInLog);

    base.deleteRecursively();
}
