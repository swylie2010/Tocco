#include <state/MoviePersistence.h>
/**
 * ShadowState defines the JSON serialization and deserialization pathways
 * for project states, utilizing JUCE's built-in JSON system.
 */
#pragma once
#include <string>
#include <vector>
#include <algorithm>
#include <cmath>
#include <juce_core/juce_core.h>
#include <state/StateModels.h>
#include <state/DrumKits.h>
#include <state/EffectMetadata.h>
#include <state/PatchControls.h>
#include <agent/CollaborationHistory.h>
#include <state/ArrangementCanonicalization.h>
#include <state/StalenessEvaluator.h>
#include <common/JsonLimits.h>
#include <theory/TuningMath.h>

namespace MusiqueBox {

/**
 * The ceilings a project file may not exceed. A project a person made never comes
 * near them; a file built to exhaust memory passes every one of them on the way up.
 *
 * WHY THEY LIVE TOGETHER (R21 s2): the counts used to be magic numbers scattered
 * through the loader, and four collections had no ceiling at all. One table means a
 * new collection is visibly missing a cap rather than invisibly lacking one.
 */
namespace ProjectLimits {
    constexpr int kMaxTracks = 256;
    constexpr int kMaxRegionsPerTrack = 4096;
    constexpr int kMaxNotesPerRegion = 65536;
    constexpr int kMaxControllerEventsPerRegion = 65536;
    constexpr int kMaxTakesPerRegion = 64;
    // F48 s1: a take's timing anchors. One per note of a dense 3-minute part is
    // well under a thousand; this ceiling only exists to refuse a hostile file.
    constexpr int kMaxTimingAnchorsPerTake = 4096;
    // F48 s3: earlier timing edits kept by Reset / Accept. A person steps back a few
    // versions, not hundreds; the oldest is let go when a ninth is set aside.
    constexpr int kMaxTimingAlternativesPerTake = 8;
    // F48 s3: grooves kept in a project, and grid lines in one groove's cycle (a bar of
    // 64th notes in 16/4 is 256; nothing musical comes near either).
    constexpr int kMaxTimingGrooves = 256;
    constexpr int kMaxTimingGrooveSteps = 1024;
    constexpr int kMaxAutomationLanesPerTrack = 512;
    constexpr int kMaxAutomationPointsPerLane = 4096;
    constexpr int kMaxInsertsPerTrack = 64;
    constexpr int kMaxSendsPerTrack = 64;
    constexpr int kMaxVcaGroups = 64;
    constexpr int kMaxMasterInserts = 64;
    constexpr int kMaxPluginAssets = 128;
    constexpr int kMaxTempoEvents = 4096;
    constexpr int kMaxTimeSignatureEvents = 4096;
    constexpr int kMaxSectionMarkers = 4096;
    constexpr int kMaxArrangementSections = 4096;
    constexpr int kMaxHeardSheetPoints = 500;   // H3: equals kMaxHeardPoints in state/HeardSheet.h
    constexpr int kMaxCollaborationDecisions = 64;
    constexpr int kMaxCollaborationAffectedIds = 32;
    constexpr int kMaxDetectedChords = 65536;
    // R22 s3: the analysis learned to save its detected tempo events, which makes
    // it a collection an untrusted project file can fill. Same ceiling as the
    // project's own tempo map, because it is the same kind of thing.
    constexpr int kMaxDetectedTempoEvents = 4096;
    constexpr int kMaxSelectedRegions = 4096;
    constexpr int kMaxSelectedTracks = kMaxTracks;
    constexpr int kMaxSelectedAutomationPoints = 4096;

    /**
     * Every std::vector member deserializeProject fills, by member name. The R21 s2
     * proof reads this list against the loader's own push_back sites: a collection
     * that is filled but not named here fails the test, which is how the NEXT
     * uncapped collection gets caught by a machine instead of by a user.
     */
    inline const char* const kCappedCollections[] = {
        "tracks", "regions", "midiNotes", "controllerEvents", "takes",
        "automationLanes", "points", "inserts", "sends", "vcaGroups",
        "masterInserts", "masterAutomationLanes", "events", "sectionMarkers", "detectedChords",
        "detectedTempoEvents", "sections", "heardSheet", "collaborationDecisions", "affectedIds",
        "selectedRegionIds", "selectedTrackIds",
        "selectedAutomationPointIds",
        "anchors", // F48 s1: kMaxTimingAnchorsPerTake, checked before any anchor is read
        "timingAlternatives", // F48 s3: kMaxTimingAlternativesPerTake, checked before any is read
        "timingGrooves", // F48 s3: kMaxTimingGrooves, checked before any is read
        "offsets", // F48 s3: kMaxTimingGrooveSteps, checked before any is read
        "tuningSystems", // F54: TuningLimits::kMaxSystemsPerSong, checked before any is read
        "degreeCents", // F54: TuningLimits::kMaxDegreeCount, checked per system before it is read
        "controls", // F67: PatchControlLimits::kMaxControlsPerSet, checked before any is read
        "targets",  // F67: PatchControlLimits::kMaxTargetsPerControl, checked per control before it is read
        "compatibilityWarnings", // F69: bounded by track/insert/parameter caps
        "pluginAssetPaths" // F71: kMaxPluginAssets, checked before any path is read
    };
}

/**
 * Carries the first refusal found while reading a project file.
 *
 * WHY A GUARD RATHER THAN A RETURN CODE: the deserialize helpers return the object
 * they built, so they have no channel to say "field X was not a number". The guard
 * is that channel, and it keeps the FIRST reason, because the first thing wrong
 * with a file is the useful thing to tell someone about.
 */
struct LoadGuard {
    std::string error;
    std::vector<std::string> warnings;
    bool failed() const { return !error.empty(); }
    void refuse(const std::string& reason) {
        if (error.empty()) error = reason;
    }
    void warn(const std::string& notice) {
        if (std::find(warnings.begin(), warnings.end(), notice) == warnings.end()) {
            warnings.push_back(notice);
        }
    }
};

/**
 * Reads a numeric property, refusing NaN and infinity by name.
 *
 * @param obj      The JSON object being read.
 * @param prop     Property name, quoted back in the refusal.
 * @param fallback Returned when the property is absent (absent is not an error).
 * @param context  What owns the field, e.g. "region 'r_04'", so a refusal locates it.
 * @param guard    Optional; when supplied, a non-finite value refuses the whole load.
 * @return The value, or the fallback when absent or refused.
 */
inline double readNumber(juce::DynamicObject* obj, const char* prop, double fallback,
                         const std::string& context, LoadGuard* guard) {
    if (obj == nullptr || !obj->hasProperty(prop)) return fallback;
    const double value = static_cast<double>(obj->getProperty(prop));
    if (!std::isfinite(value)) {
        if (guard != nullptr) {
            guard->refuse(std::string("'") + prop + "' on " + context + " is not a finite number.");
        }
        return fallback;
    }
    return value;
}

/** float-typed convenience for readNumber; same refusal, same context. */
inline float readFloat(juce::DynamicObject* obj, const char* prop, float fallback,
                       const std::string& context, LoadGuard* guard) {
    return static_cast<float>(readNumber(obj, prop, static_cast<double>(fallback), context, guard));
}

// --- SERIALIZATION HELPERS ---

/** F65: how a drummer take was made. Written only on drummer takes. */
inline juce::var serializeDrummerRecipe(const DrummerRecipe& r) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("generator_version", r.generatorVersion);
    o->setProperty("style_id", juce::String(r.styleId));
    o->setProperty("style_version", r.styleVersion);
    o->setProperty("intensity", r.intensity);
    o->setProperty("complexity", r.complexity);
    o->setProperty("swing", r.swing);
    o->setProperty("fills", r.fills);
    o->setProperty("groups", static_cast<int>(r.groups));
    o->setProperty("seed", static_cast<juce::int64>(r.seed));
    o->setProperty("follow_track_id", juce::String(r.followTrackId));
    o->setProperty("follow_start_beat", r.followStartBeat);
    o->setProperty("follow_end_beat", r.followEndBeat);
    o->setProperty("follow_revision", juce::String(r.followRevision));
    o->setProperty("follow_confidence", r.followConfidence);
    o->setProperty("follow_used", r.followUsed);
    return juce::var(o.get());
}

/** Reads a recipe; numbers that are not numbers refuse the load (LoadGuard), like every field. */
inline DrummerRecipe deserializeDrummerRecipe(const juce::var& v, const std::string& ctx, LoadGuard* guard) {
    DrummerRecipe r;
    auto* o = v.getDynamicObject();
    if (o == nullptr) return r;
    r.generatorVersion = static_cast<int>(readNumber(o, "generator_version", 0.0, ctx, guard));
    r.styleId = o->getProperty("style_id").toString().toStdString();
    r.styleVersion = static_cast<int>(readNumber(o, "style_version", 0.0, ctx, guard));
    r.intensity = readFloat(o, "intensity", 0.5f, ctx, guard);
    r.complexity = readFloat(o, "complexity", 0.5f, ctx, guard);
    r.swing = readFloat(o, "swing", -1.0f, ctx, guard);
    r.fills = readFloat(o, "fills", 0.5f, ctx, guard);
    r.groups = static_cast<unsigned>(readNumber(o, "groups", 63.0, ctx, guard)) & 63u;
    r.seed = static_cast<uint32_t>(static_cast<juce::int64>(readNumber(o, "seed", 1.0, ctx, guard)) & 0xFFFFFFFF);
    r.followTrackId = o->getProperty("follow_track_id").toString().toStdString();
    r.followStartBeat = readNumber(o, "follow_start_beat", 0.0, ctx, guard);
    r.followEndBeat = readNumber(o, "follow_end_beat", 0.0, ctx, guard);
    r.followRevision = o->getProperty("follow_revision").toString().toStdString();
    r.followConfidence = readNumber(o, "follow_confidence", -1.0, ctx, guard);
    r.followUsed = static_cast<bool>(o->getProperty("follow_used"));
    return r;
}

// --- F67: patch controls and the arpeggiator ---------------------------------------

inline juce::var serializePatchControlTarget(const PatchControlTarget& t) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("parameter_id", juce::String(t.parameterId));
    o->setProperty("authored", juce::String(t.authored));
    o->setProperty("axis", t.axis == 1 ? "y" : "x");
    o->setProperty("min", t.minValue);
    o->setProperty("max", t.maxValue);
    o->setProperty("curve", juce::String(t.curve));
    if (!t.unboundReason.empty()) o->setProperty("unbound_reason", juce::String(t.unboundReason));
    return juce::var(o.get());
}

/** What the agent is told about one target right now (derived; never read back on load). */
inline juce::var serializeResolvedTarget(const ResolvedTarget& r) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("parameter_id", juce::String(r.parameterId.empty() ? r.authored : r.parameterId));
    o->setProperty("available", r.available);
    if (!r.available) { o->setProperty("reason", juce::String(r.reason)); return juce::var(o.get()); }
    o->setProperty("value_from_control", r.implied);
    o->setProperty("value_on_track", r.actual);
    o->setProperty("agrees", r.agrees);   // false = set by hand since the control last moved
    o->setProperty("automated", r.automated);
    return juce::var(o.get());
}

inline juce::var serializePatchControl(const Track& track, const PatchControl& c) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("id", juce::String(c.id));
    o->setProperty("label", juce::String(c.label));
    o->setProperty("purpose", juce::String(c.purpose));
    o->setProperty("kind", patchControlKindName(c.kind));
    if (c.kind == PatchControlKind::Pad) { o->setProperty("x_label", juce::String(c.xLabel)); o->setProperty("y_label", juce::String(c.yLabel)); }
    o->setProperty("value", c.value);
    o->setProperty("value_y", c.valueY);
    o->setProperty("default", c.defaultValue);
    o->setProperty("default_y", c.defaultValueY);
    o->setProperty("smoothing_ms", c.smoothingMs);
    o->setProperty("status", juce::String(patchControlStatusLine(track, c)));   // the sentence the panel shows
    juce::Array<juce::var> targets, resolved;
    for (const auto& t : c.targets) targets.add(serializePatchControlTarget(t));
    for (const auto& r : resolvePatchControl(track, c)) resolved.add(serializeResolvedTarget(r));
    o->setProperty("targets", targets);
    o->setProperty("resolved", resolved);   // Rule 21: the same resolvePatchControl the panel shows
    return juce::var(o.get());
}

inline juce::var serializePatchControls(const Track& track) {
    const auto& set = track.patchControls;
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("schema", set.schema);
    o->setProperty("patch_name", juce::String(set.patchName));
    o->setProperty("catalogue_version", set.catalogueVersion);
    o->setProperty("map_revision", set.mapRevision);
    o->setProperty("precedence", "The last deliberate act on a parameter wins: moving a control writes its targets; "
                                 "a hand edit wins until the control moves again (agrees=false); a lane plays over both (automated=true).");
    juce::Array<juce::var> controls;
    for (const auto& c : set.controls) controls.add(serializePatchControl(track, c));
    o->setProperty("controls", controls);
    return juce::var(o.get());
}

inline juce::var serializeArpeggiator(const ArpeggiatorSettings& a) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("schema", ArpeggiatorSettings::kSchema);
    o->setProperty("enabled", a.enabled);
    o->setProperty("mode", arpModeName(a.mode));
    o->setProperty("rate", arpRateName(a.rate));
    o->setProperty("octaves", a.octaves);
    o->setProperty("gate", a.gate);
    o->setProperty("latch", a.latch);
    return juce::var(o.get());
}

/** A saved schema newer than this Tocco knows refuses the load rather than guessing. */
inline bool readSchema(juce::DynamicObject* o, int known, const std::string& ctx, LoadGuard* guard) {
    const int schema = static_cast<int>(readNumber(o, "schema", known, ctx, guard));
    if (schema >= 1 && schema <= known) return true;
    if (guard) guard->refuse(ctx + " was saved with format " + std::to_string(schema) + ", which this Tocco cannot read.");
    return false;
}

inline PatchControlTarget deserializePatchControlTarget(const juce::var& v, const std::string& ctx, LoadGuard* guard) {
    PatchControlTarget t;
    auto* o = v.getDynamicObject();
    if (o == nullptr) { t.unboundReason = "a target was not readable"; return t; }
    t.parameterId = o->getProperty("parameter_id").toString().toStdString();
    t.authored = o->getProperty("authored").toString().toStdString();
    t.axis = o->getProperty("axis").toString() == "y" ? 1 : 0;
    t.minValue = readFloat(o, "min", 0.0f, ctx, guard);
    t.maxValue = readFloat(o, "max", 1.0f, ctx, guard);
    if (o->hasProperty("curve")) t.curve = o->getProperty("curve").toString().toStdString();   // a bad curve is shown unavailable
    t.unboundReason = o->getProperty("unbound_reason").toString().toStdString();
    return t;
}

inline PatchControl deserializePatchControl(const juce::var& v, const std::string& ctx, LoadGuard* guard) {
    PatchControl c;
    auto* o = v.getDynamicObject();
    if (o == nullptr) { if (guard) guard->refuse(ctx + ": a control is not an object."); return c; }
    c.id = o->getProperty("id").toString().toStdString();
    c.label = o->getProperty("label").toString().toStdString();
    c.purpose = o->getProperty("purpose").toString().toStdString();
    if (!parsePatchControlKind(o->getProperty("kind").toString().toStdString(), c.kind) && guard)
        guard->refuse(ctx + ": control '" + c.id + "' has an unknown kind.");
    c.xLabel = o->getProperty("x_label").toString().toStdString();
    c.yLabel = o->getProperty("y_label").toString().toStdString();
    c.value = std::clamp(readFloat(o, "value", 0.5f, ctx, guard), 0.0f, 1.0f);
    c.valueY = std::clamp(readFloat(o, "value_y", 0.5f, ctx, guard), 0.0f, 1.0f);
    c.defaultValue = std::clamp(readFloat(o, "default", c.value, ctx, guard), 0.0f, 1.0f);
    c.defaultValueY = std::clamp(readFloat(o, "default_y", c.valueY, ctx, guard), 0.0f, 1.0f);
    c.smoothingMs = std::clamp(readFloat(o, "smoothing_ms", 40.0f, ctx, guard), PatchControlLimits::kMinSmoothingMs, PatchControlLimits::kMaxSmoothingMs);
    if (auto* list = o->getProperty("targets").getArray())
        for (int i = 0; i < list->size(); ++i) c.targets.push_back(deserializePatchControlTarget(list->getReference(i), ctx, guard));
    return c;
}

/** Absent (every song before F67) = no controls. Counts were checked before this runs. */
inline PatchControlSet deserializePatchControls(const juce::var& v, const std::string& ctx, LoadGuard* guard) {
    PatchControlSet set;
    auto* o = v.getDynamicObject();
    if (o == nullptr || !readSchema(o, PatchControlSet::kSchema, ctx + " patch controls", guard)) return set;
    set.patchName = o->getProperty("patch_name").toString().toStdString();
    set.catalogueVersion = static_cast<int>(readNumber(o, "catalogue_version", 0.0, ctx, guard));
    set.mapRevision = static_cast<int>(readNumber(o, "map_revision", 0.0, ctx, guard));
    if (auto* list = o->getProperty("controls").getArray())
        for (int i = 0; i < list->size(); ++i) set.controls.push_back(deserializePatchControl(list->getReference(i), ctx, guard));
    if (auto conflict = patchControlMapConflict(set); !conflict.empty() && guard) guard->refuse(ctx + ": " + conflict + ".");
    return set;
}

/** Absent = off (every song before F67). A value that is not one this Tocco plays refuses the load. */
inline ArpeggiatorSettings deserializeArpeggiator(const juce::var& v, const std::string& ctx, LoadGuard* guard) {
    ArpeggiatorSettings a;
    auto* o = v.getDynamicObject();
    if (o == nullptr || !readSchema(o, ArpeggiatorSettings::kSchema, ctx + " arpeggiator", guard)) return a;
    a.enabled = static_cast<bool>(o->getProperty("enabled"));
    a.latch = static_cast<bool>(o->getProperty("latch"));
    a.octaves = static_cast<int>(readNumber(o, "octaves", 1.0, ctx, guard));
    a.gate = readFloat(o, "gate", 0.5f, ctx, guard);
    const bool named = parseArpMode(o->getProperty("mode").toString().toStdString(), a.mode)
                    && parseArpRate(o->getProperty("rate").toString().toStdString(), a.rate);
    const std::string problem = named ? arpSettingsProblem(a) : "its mode or rate is not one Tocco knows";
    if (!problem.empty()) { if (guard) guard->refuse(ctx + " arpeggiator: " + problem + "."); return ArpeggiatorSettings{}; }
    return a;
}

inline juce::var serializeCaptureClock(const TempoMap& clock) {
    juce::Array<juce::var> rows;
    for (const auto& e : clock.events) {
        juce::DynamicObject::Ptr row = new juce::DynamicObject();
        row->setProperty("start_beat", e.startBeat);
        row->setProperty("bpm", e.bpm);
        row->setProperty("curve", juce::String(tempoCurveTypeToString(e.curveType)));
        rows.add(juce::var(row.get()));
    }
    return rows;
}

/** Read one capture boundary before adding it to the staged clock. */
inline bool readCaptureBoundary(const juce::var& v, TempoMap& clock, LoadGuard* guard) {
    auto* row = v.getDynamicObject();
    const auto number = [](const juce::var& x) { return x.isInt() || x.isInt64() || x.isDouble(); };
    if (!row || !number(row->getProperty("start_beat")) || !number(row->getProperty("bpm"))) {
        if (guard) guard->refuse("Captured tempo beats and BPM must be numbers.");
        return false;
    }
    const double beat = static_cast<double>(row->getProperty("start_beat")), bpm = static_cast<double>(row->getProperty("bpm"));
    const auto curve = row->getProperty("curve").toString();
    if (!std::isfinite(beat) || !std::isfinite(bpm) || beat < 0 || bpm <= 0
        || (clock.events.empty() ? beat != 0 : beat <= clock.events.back().startBeat)
        || (curve != "step" && curve != "linear_ramp")) {
        if (guard) guard->refuse("Invalid captured tempo boundary, BPM, or curve.");
        return false;
    }
    clock.events.push_back({"capture-" + std::to_string(clock.events.size()), beat, bpm, tempoCurveTypeFromString(curve.toStdString())});
    return true;
}

/** Absent clocks are legacy scalar sources; malformed clocks refuse the load. */
inline TempoMap deserializeCaptureClock(const juce::var& value, LoadGuard* guard) {
    TempoMap clock;
    if (value.isVoid()) return clock;
    const auto* rows = value.getArray();
    if (!rows || rows->size() > ProjectLimits::kMaxTempoEvents + 2) {
        if (guard) guard->refuse("Invalid or oversized captured tempo map.");
        return clock;
    }
    for (const auto& v : *rows) if (!readCaptureBoundary(v, clock, guard)) return {};
    return clock;
}

/** Versioned absolute offsets. Legacy scalar values migrate to one initial event. */
inline juce::var serializeTransposition(const ProjectState& project) {
    juce::DynamicObject::Ptr map = new juce::DynamicObject();
    map->setProperty("version", 1);
    juce::Array<juce::var> rows;
    for (const auto& event : project.transpositionMap.events) {
        juce::DynamicObject::Ptr row = new juce::DynamicObject();
        row->setProperty("id", juce::String(event.id));
        row->setProperty("start_beat", event.startBeat);
        row->setProperty("semitones", event.semitones);
        rows.add(juce::var(row.get()));
    }
    map->setProperty("events", rows);
    return juce::var(map.get());
}

/** Parse one row before adding it to a staged event map. */
inline bool readTranspositionEvent(const juce::var& value, TranspositionEvent& event, LoadGuard& guard) {
    auto* row = value.getDynamicObject();
    if (!row) { guard.refuse("Invalid transposition event."); return false; }
    if (!row->getProperty("id").isString()) { guard.refuse("Transposition event ID must be text."); return false; }
    const auto numeric = [](const juce::var& v) { return v.isInt() || v.isInt64() || v.isDouble(); };
    if (!numeric(row->getProperty("semitones")) || !numeric(row->getProperty("start_beat"))) {
        guard.refuse("Transposition beat and semitones must be numbers."); return false;
    }
    const auto amount = readNumber(row, "semitones", 100, "transposition event", &guard);
    if (amount < -24 || amount > 24 || std::floor(amount) != amount) {
        guard.refuse("Transposition requires whole semitones from -24 to +24."); return false;
    }
    event = {row->getProperty("id").toString().toStdString(),
        readNumber(row, "start_beat", -1, "transposition event", &guard), static_cast<int>(amount)};
    return true;
}

/** Refuse unknown versions and malformed rows before the staged song is committed. */
inline void deserializeTransposition(juce::DynamicObject* meta, ProjectState& project, LoadGuard& guard) {
    if (!meta->hasProperty("transposition_map")) {
        project.transpositionMap.events = {{"transpose_legacy", 0, project.projectTranspose}};
        return;
    }
    auto* map = meta->getProperty("transposition_map").getDynamicObject();
    auto* rows = map ? map->getProperty("events").getArray() : nullptr;
    const auto version = map ? map->getProperty("version") : juce::var();
    if (!map || !(version.isInt() || version.isInt64() || version.isDouble()) || static_cast<double>(version) != 1 || !rows
        || rows->size() > static_cast<int>(TranspositionMap::maxEvents)) {
        guard.refuse("Unsupported or oversized transposition map."); return;
    }
    project.transpositionMap.events.clear();
    for (const auto& value : *rows) {
        TranspositionEvent event;
        if (!readTranspositionEvent(value, event, guard)) return;
        project.transpositionMap.events.push_back(std::move(event));
    }
    const auto error = project.transpositionMap.validate();
    if (!error.empty()) guard.refuse(error);
    project.transpositionMap.sortEvents();
}

/** F54: the song's declared tunings, period kept as two whole numbers. */
inline juce::var serializeTuningSystems(const ProjectState& project) {
    juce::Array<juce::var> rows;
    for (const auto& t : project.tuningSystems) {
        juce::DynamicObject::Ptr row = new juce::DynamicObject();
        row->setProperty("id", juce::String(t.id));
        row->setProperty("name", juce::String(t.name));
        row->setProperty("period_numerator", t.periodNumerator);
        row->setProperty("period_denominator", t.periodDenominator);
        row->setProperty("degree_count", t.degreeCount);
        juce::Array<juce::var> cents;
        for (double c : t.degreeCents) cents.add(c);
        row->setProperty("degree_cents", cents);
        row->setProperty("reference_frequency_hz", t.referenceFrequencyHz);
        row->setProperty("mapping_version", juce::String(t.mappingVersion));
        rows.add(juce::var(row.get()));
    }
    return rows;
}

/** F54: reads one declared tuning; a malformed one refuses the whole load by name. */
inline TuningSystem deserializeTuningSystem(const juce::var& value, LoadGuard& guard) {
    TuningSystem t;
    auto* row = value.getDynamicObject();
    if (row == nullptr) { guard.refuse("A saved tuning is not an object."); return t; }
    t.id = row->getProperty("id").toString().toStdString();
    t.name = row->getProperty("name").toString().toStdString().substr(0, 128);
    const std::string ctx = "tuning '" + t.id + "'";
    t.periodNumerator = static_cast<int>(readNumber(row, "period_numerator", 0.0, ctx, &guard));
    t.periodDenominator = static_cast<int>(readNumber(row, "period_denominator", 0.0, ctx, &guard));
    t.degreeCount = static_cast<int>(readNumber(row, "degree_count", 0.0, ctx, &guard));
    if (auto* cents = row->getProperty("degree_cents").getArray()) {
        if (cents->size() > TuningLimits::kMaxDegreeCount) guard.refuse(ctx + " lists more than 96 steps.");
        else for (const auto& c : *cents) t.degreeCents.push_back(static_cast<double>(c));
    }
    t.referenceFrequencyHz = readNumber(row, "reference_frequency_hz", 0.0, ctx, &guard);
    t.mappingVersion = row->getProperty("mapping_version").toString().toStdString().substr(0, 64);
    std::string error;
    if (!validateTuningSystem(t, error)) guard.refuse(error);
    return t;
}

inline juce::var serializeMidiNote(const MidiNote& note) {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("id", juce::String(note.id));
    obj->setProperty("pitch", note.pitch);
    obj->setProperty("start_beat", note.startBeat);
    obj->setProperty("length_beats", note.lengthBeats);
    obj->setProperty("velocity", note.velocity);
    obj->setProperty("pitch_offset_cents", note.pitchOffsetCents);
    obj->setProperty("lyric", juce::String(note.lyric));
    obj->setProperty("is_melisma", note.isMelisma);
    // F54: written only for notes that belong to a declared tuning, so every
    // ordinary song saves byte-for-byte as it did before.
    if (!note.tuningSystemId.empty()) {
        obj->setProperty("tuning_system_id", juce::String(note.tuningSystemId));
        obj->setProperty("tuning_degree", note.tuningDegree);
    }
    return juce::var(obj.get());
}

inline juce::var serializeMidiControllerEvent(const MidiControllerEvent& evt) {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("id", juce::String(evt.id));
    obj->setProperty("beat", evt.beat);
    obj->setProperty("type", evt.type);
    obj->setProperty("num", evt.num);
    obj->setProperty("value", evt.value);
    return juce::var(obj.get());
}

inline juce::var serializeAutomationPoint(const AutomationPoint& pt) {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("id", juce::String(pt.id));
    obj->setProperty("beat", pt.beat);
    obj->setProperty("value", pt.value);
    // R22 s3 rule 4: named by the round 28 review. Without this an exponential
    // or S-curve automation ramp came back linear every time the song reopened.
    obj->setProperty("curve_shape", juce::String(pt.curveShape));
    return juce::var(obj.get());
}

inline juce::var serializeAutomationLane(const AutomationLane& lane) {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("parameter_id", juce::String(lane.parameterId));
    juce::Array<juce::var> points;
    for (const auto& pt : lane.points) {
        points.add(serializeAutomationPoint(pt));
    }
    obj->setProperty("points", points);
    return juce::var(obj.get());
}

/** F48 s1: one take's timing map as JSON. An empty map writes an empty object so a
    file says "no timing edits" rather than leaving a reader to guess. */
inline juce::var serializeTimingMap(const TimingMap& map) {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("revision", static_cast<juce::int64>(map.revision));
    obj->setProperty("source_length_samples", static_cast<juce::int64>(map.sourceLengthSamples));
    obj->setProperty("source_sample_rate", map.sourceSampleRate);
    juce::Array<juce::var> anchors;
    for (const auto& a : map.anchors) {
        juce::DynamicObject::Ptr ao = new juce::DynamicObject();
        ao->setProperty("id", juce::String(a.id));
        ao->setProperty("source_seconds", a.sourceSeconds);
        ao->setProperty("target_offset_beats", a.targetOffsetBeats);
        ao->setProperty("pinned", a.pinned);
        anchors.add(juce::var(ao.get()));
    }
    obj->setProperty("anchors", anchors);
    return juce::var(obj.get());
}

/** Reads a take's timing map. Non-finite numbers and an oversized anchor list
    refuse the whole load by name (the file is hostile or broken). An anchor list
    that breaks the ORDER rules is kept as written: the engine refuses to play it
    by name, and the person can still see and reset it, which is better than a
    loader that silently throws their edits away. */
inline TimingMap deserializeTimingMap(const juce::var& var, const std::string& takeCtx, LoadGuard* guard) {
    TimingMap map;
    auto* obj = var.getDynamicObject();
    if (obj == nullptr) return map;
    const std::string ctx = "timing map of " + takeCtx;
    map.revision = static_cast<uint64_t>(static_cast<juce::int64>(obj->getProperty("revision")));
    map.sourceLengthSamples = static_cast<int64_t>(obj->getProperty("source_length_samples"));
    map.sourceSampleRate = readNumber(obj, "source_sample_rate", 0.0, ctx, guard);
    auto* arr = obj->getProperty("anchors").getArray();
    if (arr == nullptr) return map;
    if (arr->size() > ProjectLimits::kMaxTimingAnchorsPerTake) {
        if (guard) guard->refuse(ctx + " has " + std::to_string(arr->size()) + " anchors; the limit is "
                                 + std::to_string(ProjectLimits::kMaxTimingAnchorsPerTake) + ".");
        return map;
    }
    for (const auto& av : *arr) {
        auto* ao = av.getDynamicObject();
        if (ao == nullptr) continue;
        TimingAnchor a;
        a.id = ao->getProperty("id").toString().toStdString();
        a.sourceSeconds = readNumber(ao, "source_seconds", 0.0, ctx + " anchor '" + a.id + "'", guard);
        a.targetOffsetBeats = readNumber(ao, "target_offset_beats", 0.0, ctx + " anchor '" + a.id + "'", guard);
        a.pinned = static_cast<bool>(ao->getProperty("pinned"));
        map.anchors.push_back(a);
    }
    return map;
}

/** F48 s3: the project's grooves and their id counter. An offset the reference had no
    onset for is NaN in memory and null in the file (JSON has no NaN). */
inline void serializeTimingGrooves(juce::DynamicObject& meta, const ProjectState& project) {
    meta.setProperty("next_timing_groove_id", project.nextTimingGrooveId);
    juce::Array<juce::var> grooves;
    for (const auto& g : project.timingGrooves) {
        juce::DynamicObject::Ptr o = new juce::DynamicObject();
        o->setProperty("id", juce::String(g.id));
        o->setProperty("name", juce::String(g.name));
        o->setProperty("source_track_id", juce::String(g.sourceTrackId));
        o->setProperty("source_region_id", juce::String(g.sourceRegionId));
        o->setProperty("start_beat", g.startBeat);
        o->setProperty("end_beat", g.endBeat);
        o->setProperty("onset_count", g.onsetCount);
        o->setProperty("step_beats", g.shape.stepBeats);
        juce::Array<juce::var> offsets;
        for (double v : g.shape.offsets) offsets.add(std::isfinite(v) ? juce::var(v) : juce::var());
        o->setProperty("offsets", offsets);
        grooves.add(juce::var(o.get()));
    }
    meta.setProperty("timing_grooves", grooves);
}

inline TimingGroove deserializeTimingGroove(juce::DynamicObject& o, LoadGuard* guard) {
    TimingGroove g;
    g.id = o.getProperty("id").toString().toStdString();
    const std::string ctx = "groove '" + g.id + "'";
    g.name = o.getProperty("name").toString().toStdString();
    g.sourceTrackId = o.getProperty("source_track_id").toString().toStdString();
    g.sourceRegionId = o.getProperty("source_region_id").toString().toStdString();
    g.startBeat = readNumber(&o, "start_beat", 0.0, ctx, guard);
    g.endBeat = readNumber(&o, "end_beat", 0.0, ctx, guard);
    g.onsetCount = static_cast<int>(o.getProperty("onset_count"));
    g.shape.stepBeats = readNumber(&o, "step_beats", 0.25, ctx, guard);
    if (auto* arr = o.getProperty("offsets").getArray()) {
        if (arr->size() > ProjectLimits::kMaxTimingGrooveSteps) {
            if (guard) guard->refuse(ctx + " has " + std::to_string(arr->size()) + " steps; the limit is "
                                     + std::to_string(ProjectLimits::kMaxTimingGrooveSteps) + ".");
            return g;
        }
        for (const auto& v : *arr) g.shape.offsets.push_back(v.isVoid() ? std::nan("") : static_cast<double>(v));
    }
    g.shape.cycleSteps = static_cast<int>(g.shape.offsets.size());
    if (!(g.shape.stepBeats > 0.0) && guard) guard->refuse(ctx + " has a grid step that is not longer than zero beats.");
    return g;
}

inline void deserializeTimingGrooves(juce::DynamicObject& meta, ProjectState& staged, LoadGuard* guard) {
    staged.nextTimingGrooveId = meta.hasProperty("next_timing_groove_id") ? static_cast<int>(meta.getProperty("next_timing_groove_id")) : 1;
    staged.timingGrooves.clear();
    auto* arr = meta.getProperty("timing_grooves").getArray();
    if (arr == nullptr) return; // files before stage 3 kept no grooves
    if (arr->size() > ProjectLimits::kMaxTimingGrooves) {
        if (guard) guard->refuse("The project keeps " + std::to_string(arr->size()) + " grooves; the limit is "
                                 + std::to_string(ProjectLimits::kMaxTimingGrooves) + ".");
        return;
    }
    for (const auto& v : *arr) {
        if (auto* o = v.getDynamicObject()) staged.timingGrooves.push_back(deserializeTimingGroove(*o, guard));
    }
    // The counter is raised past the ids in the file by deserializeProject, with the others.
}

/** F48 s3: a take's proposal, its listen choice and its earlier edits. Written every
    time (empty when there are none), so a file never leaves a reader to guess. */
inline void serializeTimingVersions(juce::DynamicObject& tkObj, const Take& tk) {
    tkObj.setProperty("proposed_timing_map", serializeTimingMap(tk.proposedTimingMap));
    tkObj.setProperty("timing_proposal_description", juce::String(tk.timingProposalDescription));
    tkObj.setProperty("timing_listen", juce::String(timingListenName(tk.timingListen)));
    juce::Array<juce::var> alternatives;
    for (const auto& m : tk.timingAlternatives) alternatives.add(serializeTimingMap(m));
    tkObj.setProperty("timing_alternatives", alternatives);
}

/** Reads what serializeTimingVersions wrote. Absent in files written before stage 3,
    which had no proposals and played their edits: exactly the defaults. An unknown
    listen name refuses the load by name rather than quietly playing something. */
inline void deserializeTimingVersions(const juce::DynamicObject& tkObj, Take& tk, LoadGuard* guard) {
    const std::string ctx = "take '" + tk.takeId + "'";
    tk.proposedTimingMap = deserializeTimingMap(tkObj.getProperty("proposed_timing_map"), ctx + " (proposal)", guard);
    tk.timingProposalDescription = tkObj.getProperty("timing_proposal_description").toString().toStdString();
    if (tkObj.hasProperty("timing_listen")
        && !parseTimingListen(tkObj.getProperty("timing_listen").toString().toStdString(), tk.timingListen) && guard) {
        guard->refuse(ctx + " says to play timing version '" + tkObj.getProperty("timing_listen").toString().toStdString()
                      + "'; the versions are edited, original and proposed.");
    }
    auto* arr = tkObj.getProperty("timing_alternatives").getArray();
    if (arr == nullptr) return;
    if (arr->size() > ProjectLimits::kMaxTimingAlternativesPerTake) {
        if (guard) guard->refuse(ctx + " keeps " + std::to_string(arr->size()) + " earlier timing edits; the limit is "
                                 + std::to_string(ProjectLimits::kMaxTimingAlternativesPerTake) + ".");
        return;
    }
    for (const auto& m : *arr) tk.timingAlternatives.push_back(deserializeTimingMap(m, ctx + " (earlier edits)", guard));
}

inline juce::var serializeRegion(const Region& region, const std::map<std::string, std::vector<float>>& geometries = {}, const ProjectState& project = ProjectState{}) {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("id", juce::String(region.id));
    obj->setProperty("type", region.type == RegionType::Audio ? "audio" : "midi");
    obj->setProperty("name", juce::String(region.name));
    obj->setProperty("start_beat", region.startBeat);
    obj->setProperty("length_beats", region.lengthBeats);
    obj->setProperty("clip_start_beat", region.clipStartBeat);
    obj->setProperty("reversed", region.reversed);
    obj->setProperty("timing_short_window", region.timingShortWindow);
    obj->setProperty("fixed_pitch", region.fixedPitch);
    obj->setProperty("loop_original_bpm", region.loopOriginalBpm);
    obj->setProperty("gain", region.gain);
    obj->setProperty("fade_in_beats", region.fadeInBeats);
    obj->setProperty("fade_out_beats", region.fadeOutBeats);
    obj->setProperty("crossfade_shape", juce::String(region.crossfadeShape));
    obj->setProperty("loop_enabled", region.loopEnabled);
    obj->setProperty("loop_length_beats", region.loopLengthBeats);
    obj->setProperty("loop_bpm_policy", juce::String(region.loopBpmPolicy));
    obj->setProperty("transpose_semitones", region.transposeSemitones);
    
    std::string derivedLyrics;
    if (region.type == RegionType::Midi) {
        std::vector<MidiNote> sortedNotes = region.midiNotes;
        std::sort(sortedNotes.begin(), sortedNotes.end(), [](const MidiNote& a, const MidiNote& b) {
            return a.startBeat < b.startBeat;
        });
        for (const auto& note : sortedNotes) {
            if (!note.lyric.empty()) {
                if (!derivedLyrics.empty()) {
                    bool join = (derivedLyrics.back() == '-' || note.lyric.front() == '-');
                    if (!join) {
                        derivedLyrics += " ";
                    }
                }
                derivedLyrics += note.lyric;
            }
        }
    } else {
        derivedLyrics = region.lyrics;
    }
    obj->setProperty("lyrics", juce::String(derivedLyrics));
    if (!region.lyricsSource.empty()) obj->setProperty("lyrics_source", juce::String(region.lyricsSource));
    
    if (geometries.count(region.id)) {
        juce::DynamicObject::Ptr geom = new juce::DynamicObject();
        juce::Array<juce::var> bbox;
        for (float val : geometries.at(region.id)) bbox.add(val);
        geom->setProperty("screen_bbox", bbox);
        obj->setProperty("geometry", juce::var(geom.get()));
    }
    
    obj->setProperty("is_generated", region.isGenerated);
    if (region.type == RegionType::Audio) {
        obj->setProperty("file_reference", juce::String(region.fileReference));
        obj->setProperty("voice_id", juce::String(region.voiceId));
        obj->setProperty("model_version", juce::String(region.modelVersion));
        obj->setProperty("singing_request_payload", juce::String(region.singingRequestPayload));
        obj->setProperty("source_midi_track_id", juce::String(region.sourceMidiTrackId));
        obj->setProperty("source_midi_region_id", juce::String(region.sourceMidiRegionId));

        state::StalenessResult stRes = state::evaluateStaleness(project, region);
        obj->setProperty("is_stale", stRes.isStale);
        obj->setProperty("stale_reason", juce::String(stRes.reason));
    } else {
        juce::Array<juce::var> notes;
        for (const auto& note : region.midiNotes) {
            notes.add(serializeMidiNote(note));
        }
        obj->setProperty("midi_notes", notes);
        
        juce::Array<juce::var> ctrlEvts;
        for (const auto& evt : region.controllerEvents) {
            ctrlEvts.add(serializeMidiControllerEvent(evt));
        }
        obj->setProperty("controller_events", ctrlEvts);
    }

    // F14: Serialize takes array & active_take_id
    juce::Array<juce::var> takesArr;
    for (const auto& tk : region.takes) {
        juce::DynamicObject::Ptr tkObj = new juce::DynamicObject();
        tkObj->setProperty("take_id", juce::String(tk.takeId));
        tkObj->setProperty("label", juce::String(tk.label));
        std::string srcStr = tk.source == TakeSource::Recorded ? "recorded" :
                             (tk.source == TakeSource::Generated ? "generated" : "edited");
        tkObj->setProperty("source", juce::String(srcStr));
        tkObj->setProperty("created_at_ms", tk.createdAtMs);
        if (region.type == RegionType::Audio) {
            tkObj->setProperty("file_reference", juce::String(tk.fileReference));
        } else {
            juce::Array<juce::var> tkNotes;
            for (const auto& n : tk.midiNotes) tkNotes.add(serializeMidiNote(n));
            tkObj->setProperty("midi_notes", tkNotes);
            juce::Array<juce::var> tkEvts;
            for (const auto& e : tk.controllerEvents) tkEvts.add(serializeMidiControllerEvent(e));
            tkObj->setProperty("controller_events", tkEvts);
        }
        tkObj->setProperty("pitch_profile_json", juce::String(tk.pitchProfileJson));
        if (!tk.tunedFromTakeId.empty()) tkObj->setProperty("tuned_from_take_id", juce::String(tk.tunedFromTakeId));
        if (!tk.drummerRecipe.styleId.empty()) tkObj->setProperty("drummer_recipe", serializeDrummerRecipe(tk.drummerRecipe));
        if (tk.arpCaptured) tkObj->setProperty("arp_captured", true);   // F67
        tkObj->setProperty("pan", tk.pan);
        tkObj->setProperty("source_offset_beat", tk.sourceOffsetBeat);
        tkObj->setProperty("captured_length_beats", tk.capturedLengthBeats);
        tkObj->setProperty("source_bpm", tk.sourceBpm);
        if (!tk.capturedTempoMap.events.empty()) tkObj->setProperty("captured_tempo_map", serializeCaptureClock(tk.capturedTempoMap));
        tkObj->setProperty("timing_map", serializeTimingMap(tk.timingMap));
        serializeTimingVersions(*tkObj, tk);
        takesArr.add(juce::var(tkObj.get()));
    }
    obj->setProperty("takes", takesArr);
    obj->setProperty("active_take_id", juce::String(region.activeTakeId));
    // R22 s3: three Region fields the serialiser had never carried. The take
    // stack's open/closed state is the one a person notices; the two provenance
    // tags are the ones an audit needs.
    obj->setProperty("takes_expanded", region.takesExpanded);
    obj->setProperty("service_id", juce::String(region.serviceId));
    obj->setProperty("capability_name", juce::String(region.capabilityName));
    obj->setProperty("separation_method", juce::String(region.separationMethod));
    obj->setProperty("separation_label", juce::String(region.separationLabel));
    obj->setProperty("separation_model", juce::String(region.separationModel));
    obj->setProperty("separation_quality_basis", juce::String(region.separationQualityBasis));
    obj->setProperty("separation_quality", region.separationQuality);
    obj->setProperty("separation_quality_available", region.separationQualityAvailable);

    return juce::var(obj.get());
}

inline juce::var serializeInsertEffect(const InsertEffect& fx) {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("id", juce::String(fx.id));
    std::string typeStr = !fx.unknownTypeName.empty() ? fx.unknownTypeName :
                          (fx.type == EffectType::EQ ? "eq" :
                          (fx.type == EffectType::Compressor ? "compressor" :
                           (fx.type == EffectType::Reverb ? "reverb" :
                            (fx.type == EffectType::Delay ? "delay" :
                             (fx.type == EffectType::Chorus ? "chorus" :
                              (fx.type == EffectType::Limiter ? "limiter" :
                               (fx.type == EffectType::AmpSim ? "amp_sim" :
                                (fx.type == EffectType::Pedalboard ? "pedalboard" :
                                 (fx.type == EffectType::Gate ? "gate" :
                                  (fx.type == EffectType::DeEsser ? "de_esser" :
                                   (fx.type == EffectType::Saturation ? "saturation" :
                                    (fx.type == EffectType::StereoWidth ? "stereo_width" :
                                     (fx.type == EffectType::PitchShift ? "pitch_shift" :
                                      (fx.type == EffectType::ModulationDelay ? "modulation_delay" : "vst_plugin"))))))))))))));
    obj->setProperty("type", juce::String(typeStr));
    obj->setProperty("is_bypassed", fx.isBypassed);
    obj->setProperty("preset_name", juce::String(fx.presetName));
    obj->setProperty("sidechain_track_id", juce::String(fx.sidechainTrackId));
    // F33c s2: saved so a reopened project's duck switch still knows which
    // compressor it owns and may remove. Without it, turning ducking off after
    // a reload would leave the compressor behind, still ducking.
    obj->setProperty("is_duck_compressor", fx.isDuckCompressor);
    // F64: which instrument patch brought this effect ("" = the musician placed it).
    // Saved so a reopened song still knows which effects the next instrument switch
    // may replace -- without it, every patch effect would read as the musician's own.
    obj->setProperty("owner_patch", juce::String(fx.ownerPatch));
    // F70: which rig, and which stage of it, this effect is ("" = placed by the musician).
    obj->setProperty("owner_rig", juce::String(fx.ownerRig));
    obj->setProperty("rig_stage", juce::String(fx.rigStage));

    obj->setProperty("eqHighGain", fx.eqHighGain);
    obj->setProperty("eqLowGain", fx.eqLowGain);
    obj->setProperty("compThresholdDb", fx.compThresholdDb);
    obj->setProperty("compRatio", fx.compRatio);
    obj->setProperty("compAttackMs", fx.compAttackMs);
    obj->setProperty("compReleaseMs", fx.compReleaseMs);
    obj->setProperty("reverbRoomSize", fx.reverbRoomSize);
    obj->setProperty("reverbDamping", fx.reverbDamping);
    obj->setProperty("reverbMix", fx.reverbMix);
    obj->setProperty("delayMs", fx.delayMs);
    obj->setProperty("delayFeedback", fx.delayFeedback);
    obj->setProperty("delayMix", fx.delayMix);
    obj->setProperty("chorusRate", fx.chorusRate);
    obj->setProperty("chorusDepth", fx.chorusDepth);
    obj->setProperty("chorusMix", fx.chorusMix);
    obj->setProperty("limiterCeiling", fx.limiterCeiling);
    obj->setProperty("limiterRelease", fx.limiterRelease);

    if (fx.type == EffectType::VstPlugin) {
        obj->setProperty("plugin_path", juce::String(fx.pluginPath));
        obj->setProperty("plugin_name", juce::String(fx.pluginName));
        obj->setProperty("is_instrument", fx.isInstrument);
        obj->setProperty("state_base64", juce::String(fx.stateBase64));
        obj->setProperty("plugin_unavailable_reason", juce::String(fx.pluginUnavailableReason));
        juce::Array<juce::var> pluginAssets;
        for (const auto& path : fx.pluginAssetPaths) pluginAssets.add(juce::String(path));
        obj->setProperty("plugin_assets", pluginAssets);
    }
    
    juce::DynamicObject::Ptr paramsObj = new juce::DynamicObject();
    for (const auto& [name, value] : fx.parameters) {
        paramsObj->setProperty(juce::String(name), value);
    }
    obj->setProperty("parameters", juce::var(paramsObj.get()));
    return juce::var(obj.get());
}

inline juce::var serializeAuxSend(const AuxSend& send) {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("target_track_id", juce::String(send.targetTrackId));
    obj->setProperty("send_level_db", send.sendLevelDb);
    obj->setProperty("is_pre_fader", send.isPreFader);
    obj->setProperty("is_bypassed", send.isBypassed);
    return juce::var(obj.get());
}

inline juce::var serializeTrack(const Track& track, const std::map<std::string, std::vector<float>>& geometries, const ProjectState& project) {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("id", juce::String(track.id));
    obj->setProperty("name", juce::String(track.name));
    obj->setProperty("type", track.type == TrackType::Audio ? "audio" : 
                             (track.type == TrackType::Midi ? "midi" : 
                              (track.type == TrackType::Bus ? "bus" : "drummer")));
    obj->setProperty("volume_db", track.volumeDb);
    obj->setProperty("pan", track.pan);
    obj->setProperty("is_muted", track.isMuted);
    obj->setProperty("is_soloed", track.isSoloed);
    obj->setProperty("is_armed", track.isArmed);
    
    if (geometries.count(track.id)) {
        juce::DynamicObject::Ptr geom = new juce::DynamicObject();
        juce::Array<juce::var> bbox;
        for (float val : geometries.at(track.id)) bbox.add(val);
        geom->setProperty("screen_bbox", bbox);
        obj->setProperty("geometry", juce::var(geom.get()));
    }
    
    juce::Array<juce::var> regions;
    for (const auto& r : track.regions) {
        regions.add(serializeRegion(r, geometries, project));
    }
    obj->setProperty("regions", regions);

    juce::Array<juce::var> inserts;
    for (const auto& fx : track.inserts) {
        inserts.add(serializeInsertEffect(fx));
    }
    obj->setProperty("inserts", inserts);

    // Serialize track synth parameters
    obj->setProperty("synth_attack", track.synthAttack);
    obj->setProperty("synth_decay", track.synthDecay);
    obj->setProperty("synth_sustain", track.synthSustain);
    obj->setProperty("synth_release", track.synthRelease);
    obj->setProperty("synth_wave_shape", track.synthWaveShape);

    // Serialize drummer parameters
    obj->setProperty("drummer_style", juce::String(track.drummerStyle));
    obj->setProperty("follow_project_transpose", track.followProjectTranspose);
    obj->setProperty("drummer_intensity", track.drummerIntensity);
    obj->setProperty("drummer_complexity", track.drummerComplexity);
    // R22 s3 rule 4: named by the round 28 review. A drummer that follows the
    // bass forgot which track it was following every time the song was reopened.
    obj->setProperty("drummer_follow_track_id", juce::String(track.drummerFollowTrackId));
    // F65: the rest of the direction the next drummer take follows.
    obj->setProperty("drummer_swing", track.drummerSwing);
    obj->setProperty("drummer_fills", track.drummerFills);
    obj->setProperty("drummer_groups", static_cast<int>(track.drummerGroups));
    obj->setProperty("drummer_seed", static_cast<juce::int64>(track.drummerSeed));
    obj->setProperty("input_channel", track.inputChannel);
    obj->setProperty("input_device_id", juce::String(track.inputDeviceId));
    obj->setProperty("input_channel_count", track.inputChannelCount);
    obj->setProperty("monitor_input", track.monitorInput);
    obj->setProperty("midi_channel", track.midiChannel);
    obj->setProperty("row_height", track.rowHeight);
    obj->setProperty("color_hex", juce::String(track.colorHex));
    obj->setProperty("sfz_path", juce::String(track.sfzPath));
    obj->setProperty("patch_trim_db", track.patchTrimDb);   // F64
    if (!track.patchControls.controls.empty()) obj->setProperty("patch_controls", serializePatchControls(track));   // F67
    obj->setProperty("arpeggiator", serializeArpeggiator(track.arpeggiator));   // F67
    obj->setProperty("is_timebase_musical", track.isTimebaseMusical);
    obj->setProperty("voice_id", juce::String(track.voiceId));

    // Serialize F5 routing state (A22-26)
    obj->setProperty("output_track_id", juce::String(track.outputTrackId));
    obj->setProperty("vca_group", track.vcaGroup);
    juce::Array<juce::var> sendsArr;
    for (const auto& s : track.sends) {
        sendsArr.add(serializeAuxSend(s));
    }
    obj->setProperty("sends", sendsArr);

    juce::Array<juce::var> autoLanes;
    for (const auto& lane : track.automationLanes) {
        autoLanes.add(serializeAutomationLane(lane));
    }
    obj->setProperty("automation_lanes", autoLanes);
    obj->setProperty("automation_mode", juce::String(trackAutomationModeToString(track.automationMode)));
    obj->setProperty("active_channel_strip_preset", juce::String(track.activeChannelStripPreset));
    obj->setProperty("rig_name", juce::String(track.rigName));      // F70
    obj->setProperty("rig_bypassed", track.rigBypassed);           // F70
    obj->setProperty("is_duck_source", track.isDuckSource);
    obj->setProperty("is_ducked", track.isDucked);
    obj->setProperty("duck_source_track_id", juce::String(track.duckSourceTrackId));
    obj->setProperty("is_frozen", track.isFrozen);
    obj->setProperty("edit_locked", track.editLocked);
    obj->setProperty("frozen_file_reference", juce::String(track.frozenFileReference));

    return juce::var(obj.get());
}

inline juce::var serializeVcaGroup(const VcaGroup& vca) {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("id", vca.id);
    obj->setProperty("name", juce::String(vca.name));
    obj->setProperty("volume_db", vca.volumeDb);
    obj->setProperty("is_muted", vca.isMuted);
    obj->setProperty("is_soloed", vca.isSoloed);
    return juce::var(obj.get());
}

inline juce::var serializeSongAnalysisData(const SongAnalysisData& data) {
    if (!data.hasAnalysis) return juce::var();
    juce::DynamicObject::Ptr saObj = new juce::DynamicObject();
    saObj->setProperty("has_analysis", data.hasAnalysis);
    saObj->setProperty("source_file_path", juce::String(data.sourceFilePath));
    saObj->setProperty("detected_bpm", data.detectedBpm);
    saObj->setProperty("bpm_confidence", data.bpmConfidence);
    saObj->setProperty("detected_key_root", juce::String(data.detectedKeyRoot));
    saObj->setProperty("detected_key_mode", juce::String(data.detectedKeyMode));
    saObj->setProperty("key_confidence", data.keyConfidence);
    // R23 s2: a confidence that survives a save without its measured-ness comes back
    // looking like a measurement. The flag and the method travel with the number.
    saObj->setProperty("bpm_confidence_measured", data.bpmConfidenceMeasured);
    saObj->setProperty("bpm_method", juce::String(data.bpmMethod));
    saObj->setProperty("key_method", juce::String(data.keyMethod));
    saObj->setProperty("section_method", juce::String(data.sectionMethod));

    juce::Array<juce::var> secArr;
    for (const auto& sec : data.sectionMarkers) {
        juce::DynamicObject::Ptr sObj = new juce::DynamicObject();
        sObj->setProperty("id", juce::String(sec.id));
        sObj->setProperty("name", juce::String(sec.name));
        sObj->setProperty("time_sec", sec.timeSec);
        sObj->setProperty("beat", sec.beat);
        secArr.add(juce::var(sObj.get()));
    }
    saObj->setProperty("section_markers", secArr);

    juce::Array<juce::var> chordArr;
    for (const auto& ch : data.detectedChords) {
        juce::DynamicObject::Ptr cObj = new juce::DynamicObject();
        cObj->setProperty("time_sec", ch.timeSec);
        cObj->setProperty("beat", ch.beat);
        cObj->setProperty("chord", juce::String(ch.chord));
        cObj->setProperty("confidence", ch.confidence);
        cObj->setProperty("confidence_measured", ch.confidenceMeasured);
        chordArr.add(juce::var(cObj.get()));
    }
    saObj->setProperty("detected_chords", chordArr);

    // R22 s3: the analysis kept its chords and its section markers across a save
    // and dropped the tempo events it detected, so a song imported with a tempo
    // that moves came back believing the tempo never moved.
    juce::Array<juce::var> detectedTempoArr;
    for (const auto& te : data.detectedTempoEvents) {
        juce::DynamicObject::Ptr tObj = new juce::DynamicObject();
        tObj->setProperty("id", juce::String(te.id));
        tObj->setProperty("start_beat", te.startBeat);
        tObj->setProperty("bpm", te.bpm);
        tObj->setProperty("curve_type", juce::String(tempoCurveTypeToString(te.curveType)));
        detectedTempoArr.add(juce::var(tObj.get()));
    }
    saObj->setProperty("detected_tempo_events", detectedTempoArr);
    return juce::var(saObj.get());
}

inline void deserializeSongAnalysisData(const juce::var& saVar, SongAnalysisData& data, LoadGuard* guard = nullptr) {
    data = SongAnalysisData();
    auto* saObj = saVar.getDynamicObject();
    if (!saObj) return;
    const std::string ctx = "song analysis";
    data.hasAnalysis = saObj->getProperty("has_analysis");
    data.sourceFilePath = saObj->getProperty("source_file_path").toString().toStdString();
    data.detectedBpm = readNumber(saObj, "detected_bpm", 0.0, ctx, guard);
    data.bpmConfidence = readFloat(saObj, "bpm_confidence", 0.0f, ctx, guard);
    data.detectedKeyRoot = saObj->getProperty("detected_key_root").toString().toStdString();
    data.detectedKeyMode = saObj->getProperty("detected_key_mode").toString().toStdString();
    data.keyConfidence = readFloat(saObj, "key_confidence", 0.0f, ctx, guard);
    // Absent in a project saved before R23 s2, and false is the right answer for one:
    // those confidences were not measured, so loading them as unmeasured is not a
    // downgrade, it is the truth about that file.
    data.bpmConfidenceMeasured = saObj->getProperty("bpm_confidence_measured");
    data.bpmMethod = saObj->getProperty("bpm_method").toString().toStdString();
    data.keyMethod = saObj->getProperty("key_method").toString().toStdString();
    data.sectionMethod = saObj->getProperty("section_method").toString().toStdString();

    if (saObj->hasProperty("section_markers")) {
        if (auto* sArr = saObj->getProperty("section_markers").getArray()) {
            for (int i = 0; i < sArr->size(); ++i) {
                if (auto* sObj = sArr->getReference(i).getDynamicObject()) {
                    SectionMarker sec;
                    sec.id = sObj->getProperty("id").toString().toStdString();
                    sec.name = sObj->getProperty("name").toString().toStdString();
                    sec.timeSec = readNumber(sObj, "time_sec", 0.0, "section marker '" + sec.id + "'", guard);
                    sec.beat = readNumber(sObj, "beat", 0.0, "section marker '" + sec.id + "'", guard);
                    data.sectionMarkers.push_back(sec);
                }
            }
        }
    }

    if (saObj->hasProperty("detected_chords")) {
        if (auto* cArr = saObj->getProperty("detected_chords").getArray()) {
            for (int i = 0; i < cArr->size(); ++i) {
                if (auto* cObj = cArr->getReference(i).getDynamicObject()) {
                    DetectedChordMarker ch;
                    ch.timeSec = readNumber(cObj, "time_sec", 0.0, "detected chord", guard);
                    ch.beat = readNumber(cObj, "beat", 0.0, "detected chord", guard);
                    ch.chord = cObj->getProperty("chord").toString().toStdString();
                    ch.confidence = readFloat(cObj, "confidence", 0.0f, "detected chord", guard);
                    ch.confidenceMeasured = cObj->getProperty("confidence_measured");
                    data.detectedChords.push_back(ch);
                }
            }
        }
    }

    if (saObj->hasProperty("detected_tempo_events")) {
        if (auto* tArr = saObj->getProperty("detected_tempo_events").getArray()) {
            for (int i = 0; i < tArr->size(); ++i) {
                if (auto* tObj = tArr->getReference(i).getDynamicObject()) {
                    TempoEvent te;
                    te.id = tObj->getProperty("id").toString().toStdString();
                    const std::string teCtx = "detected tempo event '" + te.id + "'";
                    // Preserve invalid input for the arrangement validator below.
                    // Silently clamping a downloaded project would make Open report
                    // success while installing a different timeline than the file.
                    te.startBeat = readNumber(tObj, "start_beat", 0.0, teCtx, guard);
                    te.bpm = readNumber(tObj, "bpm", 120.0, teCtx, guard);
                    te.curveType = tempoCurveTypeFromString(
                        tObj->hasProperty("curve_type") ? tObj->getProperty("curve_type").toString().toStdString() : "step");
                    data.detectedTempoEvents.push_back(te);
                }
            }
        }
    }
}

/** The scanned-plugin list, as a type of its own so that a bare `juce::var`
    cannot quietly become one.

    R29. This parameter used to be a plain `juce::Array<juce::var>`, and
    `juce_Array.h:112` declares `Array (const ElementType& singleElementToAdd)`
    WITHOUT `explicit`. So when the MCP server started staging the list in a
    `juce::var` on 2026-08-29, the compiler wrapped the whole array as the single
    element of a new one-element array, and `get_shadow_state` published
    `[[{...},{...}]]` where the contract says `[{...},{...}]` -- silently, for
    thirteen days, because the only test that reads the field died before it got
    there.

    Going through this struct makes that conversion a BUILD ERROR: `var` ->
    `Array<var>` -> `ScannedPluginList` is two user-defined conversions, which
    C++ will not do. A correct caller passing an `Array<var>` still compiles
    unchanged. This is a guard in the write path rather than a note asking the
    next author to be careful. */
struct ScannedPluginList {
    juce::Array<juce::var> entries;

    ScannedPluginList() = default;
    ScannedPluginList(juce::Array<juce::var> pluginEntries) : entries(std::move(pluginEntries)) {}
};

inline std::string serializeProject(const ProjectState& project, double playheadBeats, bool isPlaying, bool isRecording = false, double manualLatencyMs = 0.0, int inputLatency = 0, int outputLatency = 0, const std::string& activeTrackId = "", const std::string& activeRegionId = "", const std::map<std::string, std::vector<float>>& geometries = {}, const std::string& scanStatus = "idle", const ScannedPluginList& scannedPlugins = {}, uint64_t mirrorDesyncCount = 0) {
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    juce::DynamicObject::Ptr meta = new juce::DynamicObject();
    
    meta->setProperty("bpm", project.bpm);
    meta->setProperty("time_sig_num", project.timeSignatureNumerator);
    meta->setProperty("time_sig_den", project.timeSignatureDenominator);

    juce::Array<juce::var> tempoEventsArr;
    for (const auto& te : project.tempoMap.events) {
        juce::DynamicObject::Ptr teObj = new juce::DynamicObject();
        teObj->setProperty("id", juce::String(te.id));
        teObj->setProperty("start_beat", te.startBeat);
        teObj->setProperty("bpm", te.bpm);
        teObj->setProperty("curve_type", juce::String(tempoCurveTypeToString(te.curveType)));
        tempoEventsArr.add(juce::var(teObj.get()));
    }
    meta->setProperty("tempo_events", tempoEventsArr);

    juce::Array<juce::var> tsEventsArr;
    for (const auto& tse : project.timeSignatureMap.events) {
        juce::DynamicObject::Ptr tseObj = new juce::DynamicObject();
        tseObj->setProperty("id", juce::String(tse.id));
        tseObj->setProperty("start_beat", tse.startBeat);
        tseObj->setProperty("numerator", tse.numerator);
        tseObj->setProperty("denominator", tse.denominator);
        tsEventsArr.add(juce::var(tseObj.get()));
    }
    meta->setProperty("time_signature_events", tsEventsArr);

    juce::Array<juce::var> sectionsArr;
    for (const auto& section : project.sections) {
        juce::DynamicObject::Ptr sectionObj = new juce::DynamicObject();
        sectionObj->setProperty("id", juce::String(section.id));
        sectionObj->setProperty("name", juce::String(section.name));
        sectionObj->setProperty("start_beat", section.startBeat);
        sectionObj->setProperty("length_beats", section.lengthBeats);
        sectionsArr.add(juce::var(sectionObj.get()));
    }
    meta->setProperty("sections", sectionsArr);
    // Hearing H3: the What I Heard sheet. Saved only when it has points, so older songs keep their exact form.
    juce::Array<juce::var> heardArr;
    for (const auto& point : project.heardSheet) {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("id", juce::String(point.id));
        obj->setProperty("region_id", juce::String(point.regionId));
        obj->setProperty("at_seconds", point.atSeconds);
        obj->setProperty("kind", juce::String(point.kind));
        obj->setProperty("text", juce::String(point.text));
        obj->setProperty("written_by", juce::String(point.writtenBy));
        if (!point.aiWrote.empty()) obj->setProperty("ai_wrote", juce::String(point.aiWrote));
        heardArr.add(juce::var(obj.get()));
    }
    if (!heardArr.isEmpty()) meta->setProperty("heard_sheet", heardArr);
    juce::Array<juce::var> decisions;
    for (const auto& d : project.collaborationDecisions) {
        juce::DynamicObject::Ptr row = new juce::DynamicObject();
        row->setProperty("proposal_id", juce::String(d.proposalId));
        row->setProperty("author", juce::String(d.author));
        row->setProperty("service_id", juce::String(d.serviceId));
        row->setProperty("source_revision", juce::String(d.sourceRevision));
        row->setProperty("concern", juce::String(d.concern));
        row->setProperty("explanation", juce::String(d.explanation));
        row->setProperty("expected_effect", juce::String(d.expectedEffect));
        row->setProperty("checkpoint_version_id", juce::String(d.checkpointVersionId));
        row->setProperty("start_beat", d.startBeat); row->setProperty("end_beat", d.endBeat);
        juce::Array<juce::var> ids;
        for (const auto& id : d.affectedIds) ids.add(juce::String(id));
        row->setProperty("affected_ids", ids);
        row->setProperty("original_measurements_json", juce::String(d.originalMeasurementsJson));
        row->setProperty("candidate_measurements_json", juce::String(d.candidateMeasurementsJson));
        if (!d.generatorJson.empty()) row->setProperty("generator_json", juce::String(d.generatorJson));
        decisions.add(juce::var(row.get()));
    }
    meta->setProperty("collaboration_decisions", decisions);
    if (!project.collaborationHistoryJson.empty())
        meta->setProperty("collaboration_history", juce::JSON::parse(juce::String(project.collaborationHistoryJson)));
    if (!project.tuningSystems.empty()) meta->setProperty("tuning_systems", serializeTuningSystems(project));
    meta->setProperty("section_delete_choice_remembered", project.sectionDeleteChoiceRemembered);
    meta->setProperty("delete_section_contents_on_delete", project.deleteSectionContentsOnDelete);

    juce::Array<juce::var> selectedRegions;
    for (const auto& id : project.selection.selectedRegionIds) selectedRegions.add(juce::String(id));
    meta->setProperty("selected_region_ids", selectedRegions);
    juce::Array<juce::var> selectedTracks;
    for (const auto& id : project.selection.selectedTrackIds) selectedTracks.add(juce::String(id));
    meta->setProperty("selected_track_ids", selectedTracks);
    juce::Array<juce::var> selectedPoints;
    for (const auto& id : project.selection.selectedAutomationPointIds) selectedPoints.add(juce::String(id));
    meta->setProperty("selected_automation_point_ids", selectedPoints);
    meta->setProperty("master_volume_db", project.masterVolumeDb);
    meta->setProperty("master_muted", project.masterMuted);
    meta->setProperty("master_dimmed", project.masterDimmed);
    meta->setProperty("master_mono", project.masterMono);
    meta->setProperty("reference_track_path", juce::String(project.referenceTrackPath));
    meta->setProperty("reference_track_gain_db", project.referenceTrackGainDb);
    meta->setProperty("reference_track_active", project.referenceTrackActive);
    meta->setProperty("reference_track_matched", project.referenceTrackMatched);
    meta->setProperty("master_output_pair", project.masterOutputPair);
    meta->setProperty("key_root", juce::String(project.keyRoot));
    meta->setProperty("key_scale", juce::String(project.keyScale));
    meta->setProperty("project_tuning", juce::String(project.projectTuning));
    meta->setProperty("project_transpose", project.projectTranspose);
    meta->setProperty("transposition_map", serializeTransposition(project));
    meta->setProperty("service_budget", project.serviceBudget);
    // R22 s3: "Generated audio cleanup" is a tick in the Options menu that the
    // project never remembered, so turning it off lasted until the next reopen.
    meta->setProperty("enable_storage_cleanup", project.enableStorageCleanup);
    meta->setProperty("loop_browser_hide_placeholders", project.loopBrowserHidePlaceholders);
    meta->setProperty("default_voice_id", juce::String(project.defaultVoiceId));
    if (!project.projectId.empty()) {
        meta->setProperty("project_id", juce::String(project.projectId));
    }
    // F72: the musician's own notes about the song. Written only when there are some, so
    // every older song's file is unchanged byte for byte.
    if (!project.movie.path.empty()) meta->setProperty("movie", serializeMovie(project.movie));
    if (!project.songNotes.empty()) meta->setProperty("song_notes", juce::String::fromUTF8(project.songNotes.c_str()));
    // R39: the person's word on how the song walks. Written only when given, so older songs are unchanged.
    if (!project.songFeel.empty()) meta->setProperty("song_feel", juce::String::fromUTF8(project.songFeel.c_str()));
    if (!project.ostinatiProjectId.empty()) {
        meta->setProperty("ostinati_project_id", juce::String(project.ostinatiProjectId));
    }
    if (!project.derivedFromSource.empty()) {
        meta->setProperty("derived_from_source", juce::String(project.derivedFromSource));
        meta->setProperty("derivation_type", juce::String(project.derivationType));
        meta->setProperty("derivation_timestamp", juce::String(project.derivationTimestamp));
    }
    if (project.songAnalysis.hasAnalysis) {
        meta->setProperty("song_analysis", serializeSongAnalysisData(project.songAnalysis));
    }
    meta->setProperty("next_track_id", project.nextTrackId);
    meta->setProperty("next_region_id", project.nextRegionId);
    meta->setProperty("next_take_id", project.nextTakeId);
    meta->setProperty("next_note_id", project.nextNoteId);
    meta->setProperty("next_controller_id", project.nextControllerId);
    meta->setProperty("next_automation_point_id", project.nextAutomationPointId);
    meta->setProperty("next_insert_id", project.nextInsertId);
    // R22 s3 rule 4: these two counters were the only ones the program never
    // saved, so every reopen restarted them at 1 and the next tempo event minted
    // an id a tempo event already had. Recycled ids silently break undo and
    // cross-references, which is why rule 6 of CONVENTIONS says where ids come from.
    meta->setProperty("next_tempo_event_id", project.nextTempoEventId);
    meta->setProperty("next_time_signature_event_id", project.nextTimeSignatureEventId);
    meta->setProperty("next_section_id", project.nextSectionId);
    meta->setProperty("next_heard_point_id", project.nextHeardPointId);
    meta->setProperty("next_timing_anchor_id", project.nextTimingAnchorId);
    serializeTimingGrooves(*meta, project);
    meta->setProperty("metronome_enabled", project.metronomeEnabled);
    meta->setProperty("count_in_enabled", project.countInEnabled);
    meta->setProperty("loop_start", project.loopStart);
    meta->setProperty("loop_end", project.loopEnd);
    meta->setProperty("loop_active", project.loopActive);
    meta->setProperty("punch_in_beat", project.punchInBeat);
    meta->setProperty("punch_out_beat", project.punchOutBeat);
    meta->setProperty("punch_enabled", project.punchEnabled);
    meta->setProperty("pre_roll_beats", project.preRollBeats);
    meta->setProperty("post_roll_beats", project.postRollBeats);
    meta->setProperty("count_in_bars", project.countInBars);
    meta->setProperty("midi_overdub", project.midiOverdub);
    meta->setProperty("playhead_beats", playheadBeats);
    meta->setProperty("is_playing", isPlaying);
    meta->setProperty("is_recording", isRecording);
    meta->setProperty("manual_latency_offset_ms", manualLatencyMs);
    meta->setProperty("reported_input_latency_samples", inputLatency);
    meta->setProperty("reported_output_latency_samples", outputLatency);
    meta->setProperty("active_track_id", juce::String(activeTrackId));
    meta->setProperty("active_region_id", juce::String(activeRegionId));
    meta->setProperty("state_hash", juce::String("00000000"));
    meta->setProperty("schema_version", 4);
    meta->setProperty("plugin_scan_status", juce::String(scanStatus));
    meta->setProperty("scanned_plugins", scannedPlugins.entries);
    meta->setProperty("mirror_desync_count", static_cast<juce::int64>(mirrorDesyncCount));
    
    juce::Array<juce::var> masterInserts;
    for (const auto& fx : project.masterInserts) {
        masterInserts.add(serializeInsertEffect(fx));
    }
    meta->setProperty("master_inserts", masterInserts);
    juce::Array<juce::var> masterAutomationLanes;
    for (const auto& lane : project.masterAutomationLanes) {
        masterAutomationLanes.add(serializeAutomationLane(lane));
    }
    meta->setProperty("master_automation_lanes", masterAutomationLanes);
    meta->setProperty("active_master_preset", juce::String(project.activeMasterPreset));
    juce::Array<juce::var> compatWarnings;
    for (const auto& w : project.compatibilityWarnings) compatWarnings.add(juce::String(w));
    meta->setProperty("compatibility_warnings", compatWarnings);
    
    if (!geometries.empty()) {
        juce::DynamicObject::Ptr controlsObj = new juce::DynamicObject();
        for (const auto& [ctrlId, bboxVec] : geometries) {
            if (ctrlId.rfind("trk_", 0) != 0 && ctrlId.rfind("reg_", 0) != 0) {
                juce::Array<juce::var> bbox;
                for (float val : bboxVec) bbox.add(val);
                controlsObj->setProperty(juce::String(ctrlId), bbox);
            }
        }
        meta->setProperty("controls_geometry", juce::var(controlsObj.get()));
    }
    
    root->setProperty("project_metadata", juce::var(meta.get()));
    
    juce::Array<juce::var> tracks;
    for (const auto& t : project.tracks) {
        tracks.add(serializeTrack(t, geometries, project));
    }
    root->setProperty("tracks", tracks);

    juce::Array<juce::var> vcaArray;
    for (const auto& vca : project.vcaGroups) {
        vcaArray.add(serializeVcaGroup(vca));
    }
    root->setProperty("vca_groups", vcaArray);
    
    return juce::JSON::toString(juce::var(root.get())).toStdString();
}

// --- DESERIALIZATION HELPERS ---

inline MidiNote deserializeMidiNote(const juce::var& var, LoadGuard* guard = nullptr) {
    MidiNote note;
    if (auto* obj = var.getDynamicObject()) {
        note.id = obj->getProperty("id").toString().toStdString();
        const std::string ctx = "note '" + note.id + "'";
        note.pitch = static_cast<int>(obj->getProperty("pitch"));
        note.startBeat = readNumber(obj, "start_beat", 0.0, ctx, guard);
        note.lengthBeats = readNumber(obj, "length_beats", 0.0, ctx, guard);
        note.velocity = readFloat(obj, "velocity", 0.0f, ctx, guard);
        if (obj->hasProperty("pitch_offset_cents")) {
            note.pitchOffsetCents = readNumber(obj, "pitch_offset_cents", 0.0, ctx, guard);
        }
        if (obj->hasProperty("lyric")) {
            note.lyric = obj->getProperty("lyric").toString().toStdString();
        }
        if (obj->hasProperty("is_melisma")) {
            note.isMelisma = static_cast<bool>(obj->getProperty("is_melisma"));
        }
        if (obj->hasProperty("tuning_system_id")) {
            note.tuningSystemId = obj->getProperty("tuning_system_id").toString().toStdString();
            const double degree = readNumber(obj, "tuning_degree", 0.0, ctx, guard);
            if (guard && (note.tuningSystemId.size() > TuningLimits::kMaxIdLength
                          || std::abs(degree) > TuningLimits::kMaxDegreeMagnitude
                          || degree != std::floor(degree)))
                guard->refuse("Note '" + note.id + "' names a tuning step that is not a whole number within 512, or a tuning id longer than 64 characters.");
            note.tuningDegree = static_cast<int>(degree);
        }
    }
    return note;
}

inline MidiControllerEvent deserializeMidiControllerEvent(const juce::var& var, LoadGuard* guard = nullptr) {
    MidiControllerEvent evt;
    if (auto* obj = var.getDynamicObject()) {
        evt.id = obj->getProperty("id").toString().toStdString();
        const std::string ctx = "controller event '" + evt.id + "'";
        evt.beat = readNumber(obj, "beat", 0.0, ctx, guard);
        evt.type = static_cast<int>(obj->getProperty("type"));
        evt.num = static_cast<int>(obj->getProperty("num"));
        evt.value = readFloat(obj, "value", 0.0f, ctx, guard);
    }
    return evt;
}

inline AutomationPoint deserializeAutomationPoint(const juce::var& var, LoadGuard* guard = nullptr) {
    AutomationPoint pt;
    if (auto* obj = var.getDynamicObject()) {
        pt.id = obj->getProperty("id").toString().toStdString();
        const std::string ctx = "automation point '" + pt.id + "'";
        pt.beat = readNumber(obj, "beat", 0.0, ctx, guard);
        pt.value = readFloat(obj, "value", 0.0f, ctx, guard);
        pt.curveShape = obj->hasProperty("curve_shape")
            ? obj->getProperty("curve_shape").toString().toStdString() : "linear";
    }
    return pt;
}

inline AutomationLane deserializeAutomationLane(const juce::var& var, LoadGuard* guard = nullptr) {
    AutomationLane lane;
    if (auto* obj = var.getDynamicObject()) {
        lane.parameterId = obj->getProperty("parameter_id").toString().toStdString();
        if (auto* pointsArray = obj->getProperty("points").getArray()) {
            for (int i = 0; i < pointsArray->size(); ++i) {
                lane.points.push_back(deserializeAutomationPoint(pointsArray->getReference(i), guard));
            }
        }
    }
    return lane;
}

/** Migration: a region with no takes (older files, hand-built regions) gets its own
    payload as Take 1 of 1. Loading applies it to every region; Undo applies it to the
    song it restores (F73: Undo restores a copy, no longer a re-loaded JSON), so both
    keep the shape they always had. */
inline void materializeLegacyTake(Region& r) {
    if (!r.takes.empty()) return;
    Take initialTake;
    initialTake.takeId = r.id + "_take_1";
    initialTake.label = "Take 1";
    initialTake.source = r.isGenerated ? TakeSource::Generated : TakeSource::Recorded;
    initialTake.createdAtMs = 0;
    if (r.type == RegionType::Audio) {
        initialTake.fileReference = r.fileReference;
    } else {
        initialTake.midiNotes = r.midiNotes;
        initialTake.controllerEvents = r.controllerEvents;
    }
    r.takes.push_back(initialTake);
    r.activeTakeId = initialTake.takeId;
}

inline Region deserializeRegion(const juce::var& var, LoadGuard* guard = nullptr) {
    Region r;
    if (auto* obj = var.getDynamicObject()) {
        r.id = obj->getProperty("id").toString().toStdString();
        const std::string ctx = "region '" + r.id + "'";
        std::string typeStr = obj->getProperty("type").toString().toStdString();
        r.type = (typeStr == "audio") ? RegionType::Audio : RegionType::Midi;
        r.name = obj->getProperty("name").toString().toStdString();
        r.startBeat = readNumber(obj, "start_beat", 0.0, ctx, guard);
        r.lengthBeats = readNumber(obj, "length_beats", 0.0, ctx, guard);
        r.clipStartBeat = readNumber(obj, "clip_start_beat", 0.0, ctx, guard);
        r.reversed = static_cast<bool>(obj->getProperty("reversed"));
        r.timingShortWindow = static_cast<bool>(obj->getProperty("timing_short_window"));
        r.fixedPitch = static_cast<bool>(obj->getProperty("fixed_pitch"));
        r.loopOriginalBpm = readNumber(obj, "loop_original_bpm", 0.0, ctx, guard);
        r.gain = readFloat(obj, "gain", 1.0f, ctx, guard);
        r.fadeInBeats = readNumber(obj, "fade_in_beats", 0.0, ctx, guard);
        r.fadeOutBeats = readNumber(obj, "fade_out_beats", 0.0, ctx, guard);
        r.crossfadeShape = obj->hasProperty("crossfade_shape") ? obj->getProperty("crossfade_shape").toString().toStdString() : "equal_power";
        r.loopEnabled = obj->hasProperty("loop_enabled") ? static_cast<bool>(obj->getProperty("loop_enabled")) : false;
        r.loopLengthBeats = readNumber(obj, "loop_length_beats", 0.0, ctx, guard);
        r.loopBpmPolicy = obj->hasProperty("loop_bpm_policy") ? obj->getProperty("loop_bpm_policy").toString().toStdString() : "";
        r.transposeSemitones = obj->hasProperty("transpose_semitones") ? static_cast<int>(obj->getProperty("transpose_semitones")) : 0;
        r.lyrics = obj->hasProperty("lyrics") ? obj->getProperty("lyrics").toString().toStdString() : "";
        r.lyricsSource = obj->hasProperty("lyrics_source") ? obj->getProperty("lyrics_source").toString().toStdString() : "";
        r.isGenerated = obj->hasProperty("is_generated") ? static_cast<bool>(obj->getProperty("is_generated")) : false;
        
        if (r.type == RegionType::Audio) {
            r.fileReference = obj->getProperty("file_reference").toString().toStdString();
            r.voiceId = obj->hasProperty("voice_id") ? obj->getProperty("voice_id").toString().toStdString() : "";
            r.modelVersion = obj->hasProperty("model_version") ? obj->getProperty("model_version").toString().toStdString() : "";
            r.singingRequestPayload = obj->hasProperty("singing_request_payload") ? obj->getProperty("singing_request_payload").toString().toStdString() : "";
            r.sourceMidiTrackId = obj->hasProperty("source_midi_track_id") ? obj->getProperty("source_midi_track_id").toString().toStdString() : "";
            r.sourceMidiRegionId = obj->hasProperty("source_midi_region_id") ? obj->getProperty("source_midi_region_id").toString().toStdString() : "";
        } else {
            if (auto* notesArray = obj->getProperty("midi_notes").getArray()) {
                for (int i = 0; i < notesArray->size(); ++i) {
                    r.midiNotes.push_back(deserializeMidiNote(notesArray->getReference(i), guard));
                }
            }
            if (auto* ctrlArray = obj->getProperty("controller_events").getArray()) {
                for (int i = 0; i < ctrlArray->size(); ++i) {
                    r.controllerEvents.push_back(deserializeMidiControllerEvent(ctrlArray->getReference(i), guard));
                }
            }
        }

        // F14: Deserialize takes array & active_take_id
        if (auto* takesArray = obj->getProperty("takes").getArray()) {
            for (int i = 0; i < takesArray->size(); ++i) {
                if (auto* tkObj = takesArray->getReference(i).getDynamicObject()) {
                    Take tk;
                    tk.takeId = tkObj->getProperty("take_id").toString().toStdString();
                    tk.label = tkObj->getProperty("label").toString().toStdString();
                    std::string srcStr = tkObj->getProperty("source").toString().toStdString();
                    tk.source = (srcStr == "generated") ? TakeSource::Generated :
                                ((srcStr == "edited") ? TakeSource::Edited : TakeSource::Recorded);
                    tk.createdAtMs = static_cast<int64_t>(tkObj->getProperty("created_at_ms"));
                    if (r.type == RegionType::Audio) {
                        tk.fileReference = tkObj->getProperty("file_reference").toString().toStdString();
                    } else {
                        if (auto* notesArr = tkObj->getProperty("midi_notes").getArray()) {
                            for (int n = 0; n < notesArr->size(); ++n) {
                                tk.midiNotes.push_back(deserializeMidiNote(notesArr->getReference(n), guard));
                            }
                        }
                        if (auto* ctrlArr = tkObj->getProperty("controller_events").getArray()) {
                            for (int c = 0; c < ctrlArr->size(); ++c) {
                                tk.controllerEvents.push_back(deserializeMidiControllerEvent(ctrlArr->getReference(c), guard));
                            }
                        }
                    }
                    tk.pitchProfileJson = tkObj->hasProperty("pitch_profile_json") ? tkObj->getProperty("pitch_profile_json").toString().toStdString() : "";
                    // Absent before 2026-10-06 and on every take that is not a tune.
                    tk.tunedFromTakeId = tkObj->getProperty("tuned_from_take_id").toString().toStdString();
                    // F65: absent on every take that is not a generated drummer take.
                    tk.drummerRecipe = deserializeDrummerRecipe(tkObj->getProperty("drummer_recipe"), "take '" + tk.takeId + "'", guard);
                    tk.arpCaptured = static_cast<bool>(tkObj->getProperty("arp_captured"));   // F67: absent = a played take
                    tk.pan = readFloat(tkObj, "pan", 0.0f, "take '" + tk.takeId + "'", guard);
                    tk.sourceOffsetBeat = readNumber(tkObj, "source_offset_beat", 0.0, "take '" + tk.takeId + "'", guard);
                    tk.capturedLengthBeats = readNumber(tkObj, "captured_length_beats", 0.0, "take '" + tk.takeId + "'", guard);
                    tk.sourceBpm = readNumber(tkObj, "source_bpm", 0.0, "take '" + tk.takeId + "'", guard);
                    tk.capturedTempoMap = deserializeCaptureClock(tkObj->getProperty("captured_tempo_map"), guard);
                    // Absent in files written before F48: an absent map means no
                    // timing edits, which is exactly what those files had.
                    tk.timingMap = deserializeTimingMap(tkObj->getProperty("timing_map"), "take '" + tk.takeId + "'", guard);
                    deserializeTimingVersions(*tkObj, tk, guard);
                    r.takes.push_back(tk);
                }
            }
        }
        r.activeTakeId = obj->hasProperty("active_take_id") ? obj->getProperty("active_take_id").toString().toStdString() : "";
        r.takesExpanded = obj->hasProperty("takes_expanded") ? static_cast<bool>(obj->getProperty("takes_expanded")) : false;
        r.serviceId = obj->hasProperty("service_id") ? obj->getProperty("service_id").toString().toStdString() : "";
        r.capabilityName = obj->hasProperty("capability_name") ? obj->getProperty("capability_name").toString().toStdString() : "";
        r.separationMethod = obj->hasProperty("separation_method") ? obj->getProperty("separation_method").toString().toStdString() : "";
        r.separationLabel = obj->hasProperty("separation_label") ? obj->getProperty("separation_label").toString().toStdString() : "";
        r.separationModel = obj->hasProperty("separation_model") ? obj->getProperty("separation_model").toString().toStdString() : "";
        r.separationQualityBasis = obj->hasProperty("separation_quality_basis") ? obj->getProperty("separation_quality_basis").toString().toStdString() : "";
        r.separationQuality = obj->hasProperty("separation_quality") ? static_cast<float>(obj->getProperty("separation_quality")) : 0.0f;
        r.separationQualityAvailable = obj->hasProperty("separation_quality_available") ? static_cast<bool>(obj->getProperty("separation_quality_available")) : false;

        materializeLegacyTake(r);
    }
    return r;
}

inline InsertEffect deserializeInsertEffect(const juce::var& var, LoadGuard* guard = nullptr) {
    InsertEffect fx;
    if (auto* obj = var.getDynamicObject()) {
        fx.id = obj->getProperty("id").toString().toStdString();
        const std::string ctx = "insert effect '" + fx.id + "'";
        const std::string rawType = obj->getProperty("type").toString().toStdString();
        std::string typeStr = rawType;
        for (auto& c : typeStr) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        
        if (typeStr == "eq") fx.type = EffectType::EQ;
        else if (typeStr == "compressor") fx.type = EffectType::Compressor;
        else if (typeStr == "reverb") fx.type = EffectType::Reverb;
        else if (typeStr == "delay") fx.type = EffectType::Delay;
        else if (typeStr == "chorus") fx.type = EffectType::Chorus;
        else if (typeStr == "limiter") fx.type = EffectType::Limiter;
        else if (typeStr == "ampsim" || typeStr == "amp_sim") fx.type = EffectType::AmpSim;
        else if (typeStr == "pedalboard") fx.type = EffectType::Pedalboard;
        else if (typeStr == "gate") fx.type = EffectType::Gate;
        else if (typeStr == "deesser" || typeStr == "de_esser") fx.type = EffectType::DeEsser;
        else if (typeStr == "saturation") fx.type = EffectType::Saturation;
        else if (typeStr == "stereowidth" || typeStr == "stereo_width") fx.type = EffectType::StereoWidth;
        else if (typeStr == "pitchshift" || typeStr == "pitch_shift") fx.type = EffectType::PitchShift;
        else if (typeStr == "modulationdelay" || typeStr == "modulation_delay") fx.type = EffectType::ModulationDelay;
        else if (typeStr == "vst_plugin" || typeStr == "vstplugin") fx.type = EffectType::VstPlugin;
        else {
            fx.type = EffectType::VstPlugin;
            fx.unknownTypeName = rawType.empty() ? "unknown" : rawType;
            if (guard != nullptr) {
                guard->warn("Compatibility Notice: " + ctx + " uses unknown effect type '"
                            + fx.unknownTypeName + "' and has been loaded bypassed.");
            }
        }
        fx.isBypassed = !fx.unknownTypeName.empty() ? true : static_cast<bool>(obj->getProperty("is_bypassed"));
        if (obj->hasProperty("preset_name")) fx.presetName = obj->getProperty("preset_name").toString().toStdString();
        if (obj->hasProperty("sidechain_track_id")) fx.sidechainTrackId = obj->getProperty("sidechain_track_id").toString().toStdString();
        // Absent in every project saved before F33c s2, and false is the right
        // answer for those: the switch had never created a compressor.
        fx.isDuckCompressor = obj->hasProperty("is_duck_compressor")
                            ? static_cast<bool>(obj->getProperty("is_duck_compressor"))
                            : false;
        // Absent in every song saved before F64: those effects were all placed by
        // the musician, and "" (not owned by any patch) is exactly that.
        if (obj->hasProperty("owner_patch")) fx.ownerPatch = obj->getProperty("owner_patch").toString().toStdString();
        // Absent before F70: no rig existed, so "" (placed by the musician) is the truth.
        if (obj->hasProperty("owner_rig")) fx.ownerRig = obj->getProperty("owner_rig").toString().toStdString();
        if (obj->hasProperty("rig_stage")) fx.rigStage = obj->getProperty("rig_stage").toString().toStdString();


        fx.eqHighGain = readFloat(obj, "eqHighGain", fx.eqHighGain, ctx, guard);
        fx.eqLowGain = readFloat(obj, "eqLowGain", fx.eqLowGain, ctx, guard);
        fx.compThresholdDb = readFloat(obj, "compThresholdDb", fx.compThresholdDb, ctx, guard);
        fx.compRatio = readFloat(obj, "compRatio", fx.compRatio, ctx, guard);
        fx.compAttackMs = readFloat(obj, "compAttackMs", fx.compAttackMs, ctx, guard);
        fx.compReleaseMs = readFloat(obj, "compReleaseMs", fx.compReleaseMs, ctx, guard);
        fx.reverbRoomSize = readFloat(obj, "reverbRoomSize", fx.reverbRoomSize, ctx, guard);
        fx.reverbDamping = readFloat(obj, "reverbDamping", fx.reverbDamping, ctx, guard);
        fx.reverbMix = readFloat(obj, "reverbMix", fx.reverbMix, ctx, guard);
        fx.delayMs = readFloat(obj, "delayMs", fx.delayMs, ctx, guard);
        fx.delayFeedback = readFloat(obj, "delayFeedback", fx.delayFeedback, ctx, guard);
        fx.delayMix = readFloat(obj, "delayMix", fx.delayMix, ctx, guard);
        fx.chorusRate = readFloat(obj, "chorusRate", fx.chorusRate, ctx, guard);
        fx.chorusDepth = readFloat(obj, "chorusDepth", fx.chorusDepth, ctx, guard);
        fx.chorusMix = readFloat(obj, "chorusMix", fx.chorusMix, ctx, guard);
        fx.limiterCeiling = readFloat(obj, "limiterCeiling", fx.limiterCeiling, ctx, guard);
        fx.limiterRelease = readFloat(obj, "limiterRelease", fx.limiterRelease, ctx, guard);

        if (fx.type == EffectType::VstPlugin) {
            fx.pluginPath = obj->getProperty("plugin_path").toString().toStdString();
            fx.pluginName = obj->getProperty("plugin_name").toString().toStdString();
            fx.isInstrument = static_cast<bool>(obj->getProperty("is_instrument"));
            fx.stateBase64 = obj->getProperty("state_base64").toString().toStdString();
            const auto assets = obj->getProperty("plugin_assets");
            if (auto* paths = assets.getArray()) {
                if (paths->size() > ProjectLimits::kMaxPluginAssets) { if (guard) guard->refuse("Plugin dependency manifest exceeds 128 files."); }
                else for (const auto& path : *paths) fx.pluginAssetPaths.push_back(path.toString().toStdString());
            }
        }
        
        if (auto* paramsObj = obj->getProperty("parameters").getDynamicObject()) {
            for (auto& entry : paramsObj->getProperties()) {
                std::string name = entry.name.toString().toStdString();
                const double paramValue = static_cast<double>(entry.value);
                if (!std::isfinite(paramValue)) {
                    if (guard != nullptr) guard->refuse("parameter '" + name + "' on " + ctx + " is not a finite number.");
                    continue;
                }
                float fVal = static_cast<float>(paramValue);
                if (fx.type != EffectType::VstPlugin && name != "bypassed") {
                    const ParamMeta* meta = findParamMeta(fx.type, name);
                    if (meta != nullptr && (fVal < meta->minValue || fVal > meta->maxValue)) {
                        const float clamped = std::clamp(fVal, meta->minValue, meta->maxValue);
                        if (guard != nullptr) {
                            char buf[256];
                            std::snprintf(buf, sizeof(buf),
                                          "Compatibility Notice: parameter '%s' on %s was %.2f (valid %.2f..%.2f) and was clamped to %.2f.",
                                          name.c_str(), ctx.c_str(), static_cast<double>(fVal),
                                          static_cast<double>(meta->minValue), static_cast<double>(meta->maxValue),
                                          static_cast<double>(clamped));
                            guard->warn(buf);
                        }
                        fVal = clamped;
                    }
                }
                fx.parameters[name] = fVal;
            }
        }
        if (!fx.unknownTypeName.empty()) {
            fx.isBypassed = true;
            fx.parameters["bypassed"] = 1.0f;
        }
    }
    return fx;
}

inline VcaGroup deserializeVcaGroup(const juce::var& var, LoadGuard* guard = nullptr) {
    VcaGroup vca;
    if (auto* obj = var.getDynamicObject()) {
        vca.id = static_cast<int>(obj->getProperty("id"));
        vca.name = obj->getProperty("name").toString().toStdString();
        const std::string ctx = "VCA group '" + vca.name + "'";
        vca.volumeDb = readFloat(obj, "volume_db", 0.0f, ctx, guard);
        vca.isMuted = static_cast<bool>(obj->getProperty("is_muted"));
        vca.isSoloed = static_cast<bool>(obj->getProperty("is_soloed"));
    }
    return vca;
}

inline AuxSend deserializeAuxSend(const juce::var& var, LoadGuard* guard = nullptr) {
    AuxSend send;
    if (auto* obj = var.getDynamicObject()) {
        send.targetTrackId = obj->getProperty("target_track_id").toString().toStdString();
        const std::string ctx = "send to track '" + send.targetTrackId + "'";
        send.sendLevelDb = readFloat(obj, "send_level_db", 0.0f, ctx, guard);
        send.isPreFader = static_cast<bool>(obj->getProperty("is_pre_fader"));
        send.isBypassed = static_cast<bool>(obj->getProperty("is_bypassed"));
    }
    return send;
}

inline Track deserializeTrack(const juce::var& var, LoadGuard* guard = nullptr) {
    Track t;
    if (auto* obj = var.getDynamicObject()) {
        t.id = obj->getProperty("id").toString().toStdString();
        t.name = obj->getProperty("name").toString().toStdString();
        const std::string ctx = "track '" + t.id + "'";
        std::string typeStr = obj->getProperty("type").toString().toStdString();
        t.type = (typeStr == "audio") ? TrackType::Audio : 
                 ((typeStr == "midi") ? TrackType::Midi : 
                  ((typeStr == "bus") ? TrackType::Bus : TrackType::Drummer));
        t.volumeDb = readFloat(obj, "volume_db", 0.0f, ctx, guard);
        t.pan = readFloat(obj, "pan", 0.0f, ctx, guard);
        t.isMuted = static_cast<bool>(obj->getProperty("is_muted"));
        t.isSoloed = static_cast<bool>(obj->getProperty("is_soloed"));
        t.isArmed = static_cast<bool>(obj->getProperty("is_armed"));
        
        if (auto* regionsArray = obj->getProperty("regions").getArray()) {
            for (int i = 0; i < regionsArray->size(); ++i) {
                t.regions.push_back(deserializeRegion(regionsArray->getReference(i), guard));
            }
        }
        if (auto* insertsArray = obj->getProperty("inserts").getArray()) {
            for (int i = 0; i < insertsArray->size(); ++i) {
                t.inserts.push_back(deserializeInsertEffect(insertsArray->getReference(i), guard));
            }
        }

        // Deserialize track synth parameters
        t.synthAttack = readFloat(obj, "synth_attack", 0.004f, ctx, guard);
        t.synthDecay = readFloat(obj, "synth_decay", 0.1f, ctx, guard);
        t.synthSustain = readFloat(obj, "synth_sustain", 0.65f, ctx, guard);
        t.synthRelease = readFloat(obj, "synth_release", 0.15f, ctx, guard);
        t.synthWaveShape = obj->hasProperty("synth_wave_shape") ? static_cast<int>(obj->getProperty("synth_wave_shape")) : 0;

        // Deserialize drummer parameters
        t.drummerStyle = obj->hasProperty("drummer_style") ? obj->getProperty("drummer_style").toString().toStdString() : "straight_acoustic";
        if (obj->hasProperty("follow_project_transpose") && !obj->getProperty("follow_project_transpose").isBool())
            if (guard) guard->refuse("follow_project_transpose must be a boolean.");
        t.followProjectTranspose = !obj->hasProperty("follow_project_transpose") || static_cast<bool>(obj->getProperty("follow_project_transpose"));
        t.drummerIntensity = readFloat(obj, "drummer_intensity", 0.5f, ctx, guard);
        t.drummerComplexity = readFloat(obj, "drummer_complexity", 0.5f, ctx, guard);
        t.drummerFollowTrackId = obj->hasProperty("drummer_follow_track_id") ? obj->getProperty("drummer_follow_track_id").toString().toStdString() : "";
        // F65: absent before F65 -- the defaults are what those songs' drummers did.
        t.drummerSwing = readFloat(obj, "drummer_swing", -1.0f, ctx, guard);
        t.drummerFills = readFloat(obj, "drummer_fills", 0.5f, ctx, guard);
        t.drummerGroups = static_cast<unsigned>(readNumber(obj, "drummer_groups", 63.0, ctx, guard)) & 63u;
        if (t.drummerGroups == 0) t.drummerGroups = 63u;
        t.drummerSeed = static_cast<uint32_t>(static_cast<juce::int64>(readNumber(obj, "drummer_seed", 1.0, ctx, guard)) & 0xFFFFFFFF);
        t.inputChannel = obj->hasProperty("input_channel") ? static_cast<int>(obj->getProperty("input_channel")) : -1;
        t.inputDeviceId = obj->hasProperty("input_device_id") ? obj->getProperty("input_device_id").toString().toStdString() : "";
        // F57 s1. Absent in every song before F57: mono, monitoring on -- exactly
        // how those songs recorded. Anything but 2 reads as mono, so a hand-edited
        // or damaged value can never ask the writer for a channel count it lacks.
        t.inputChannelCount = (obj->hasProperty("input_channel_count")
                               && static_cast<int>(obj->getProperty("input_channel_count")) == 2) ? 2 : 1;
        t.monitorInput = obj->hasProperty("monitor_input") ? static_cast<bool>(obj->getProperty("monitor_input")) : true;
        // Outside 0-16 is not a MIDI channel: read as "any", the pre-F57 meaning.
        const int midiChannel = obj->hasProperty("midi_channel") ? static_cast<int>(obj->getProperty("midi_channel")) : 0;
        t.midiChannel = (midiChannel >= 1 && midiChannel <= 16) ? midiChannel : 0;
        t.rowHeight = readFloat(obj, "row_height", Layout::kDefaultTrackH, ctx, guard);
        if (t.rowHeight == 45.0f) {
            t.rowHeight = Layout::kDefaultTrackH;
        }
        t.colorHex = obj->hasProperty("color_hex") ? obj->getProperty("color_hex").toString().toStdString() : "";
        t.sfzPath = obj->hasProperty("sfz_path") ? obj->getProperty("sfz_path").toString().toStdString() : "";
        // F65: a drummer with no instrument used to hum its notes as pitched tones. Every
        // drummer track made since Add Track existed carries the recorded acoustic kit; an
        // older one gets that same kit rather than silence.
        if (t.type == TrackType::Drummer && t.sfzPath.empty()) {
            t.sfzPath = findDrumKit("acoustic")->sfzPath;
            t.synthWaveShape = 4;
        }
        // F64: absent (a song saved before F64) = 0. A damaged value is not trusted
        // into anyone's speakers: anything outside -24..24 dB reads as 0.
        if (obj->hasProperty("patch_trim_db")) {
            const double trim = obj->getProperty("patch_trim_db");
            t.patchTrimDb = std::isfinite(trim) && trim >= -24.0 && trim <= 24.0 ? static_cast<float>(trim) : 0.0f;
        }
        // F67: absent in every older song -> no controls, arpeggiator off.
        if (obj->hasProperty("patch_controls")) t.patchControls = deserializePatchControls(obj->getProperty("patch_controls"), ctx, guard);
        if (obj->hasProperty("arpeggiator")) t.arpeggiator = deserializeArpeggiator(obj->getProperty("arpeggiator"), ctx, guard);
        t.isTimebaseMusical = obj->hasProperty("is_timebase_musical") ? static_cast<bool>(obj->getProperty("is_timebase_musical")) : true;
        t.voiceId = obj->hasProperty("voice_id") ? obj->getProperty("voice_id").toString().toStdString() : "";
        if (t.type != TrackType::Audio && !t.isTimebaseMusical) {
            t.isTimebaseMusical = true;
            juce::Logger::writeToLog("Load Note: Track '" + t.name + "' is non-audio but has linear timebase; clamped to musical.");
        }

        // Deserialize F5 routing state (A22-26)
        t.outputTrackId = obj->hasProperty("output_track_id") ? obj->getProperty("output_track_id").toString().toStdString() : "";
        t.vcaGroup = obj->hasProperty("vca_group") ? static_cast<int>(obj->getProperty("vca_group")) : -1;
        if (auto* sendsArray = obj->getProperty("sends").getArray()) {
            for (int i = 0; i < sendsArray->size(); ++i) {
                t.sends.push_back(deserializeAuxSend(sendsArray->getReference(i), guard));
            }
        }

        if (auto* autoLanesArray = obj->getProperty("automation_lanes").getArray()) {
            for (int i = 0; i < autoLanesArray->size(); ++i) {
                t.automationLanes.push_back(deserializeAutomationLane(autoLanesArray->getReference(i), guard));
            }
        }
        t.automationMode = obj->hasProperty("automation_mode") ? stringToTrackAutomationMode(obj->getProperty("automation_mode").toString().toStdString()) : TrackAutomationMode::Read;
        t.activeChannelStripPreset = obj->hasProperty("active_channel_strip_preset") ? obj->getProperty("active_channel_strip_preset").toString().toStdString() : "";
        // F70: absent before F70 -- no rig, nothing switched off.
        t.rigName = obj->hasProperty("rig_name") ? obj->getProperty("rig_name").toString().toStdString() : "";
        t.rigBypassed = obj->hasProperty("rig_bypassed") ? static_cast<bool>(obj->getProperty("rig_bypassed")) : false;
        t.isDuckSource = obj->hasProperty("is_duck_source") ? static_cast<bool>(obj->getProperty("is_duck_source")) : false;
        t.isDucked = obj->hasProperty("is_ducked") ? static_cast<bool>(obj->getProperty("is_ducked")) : false;
        t.duckSourceTrackId = obj->hasProperty("duck_source_track_id") ? obj->getProperty("duck_source_track_id").toString().toStdString() : "";
        t.isFrozen = obj->hasProperty("is_frozen") ? static_cast<bool>(obj->getProperty("is_frozen")) : false;
        // F59: older songs have no lock field; absent means unlocked.
        t.editLocked = obj->hasProperty("edit_locked") ? static_cast<bool>(obj->getProperty("edit_locked")) : false;
        t.frozenFileReference = obj->hasProperty("frozen_file_reference") ? obj->getProperty("frozen_file_reference").toString().toStdString() : "";
    }
    return t;
}

/** Refuses one collection whose declared size is over its cap, naming both. */
inline bool checkCount(const juce::var& owner, const char* property, int cap,
                       const std::string& context, std::string& outError) {
    auto* obj = owner.getDynamicObject();
    if (obj == nullptr || !obj->hasProperty(property)) return true;
    auto* arr = obj->getProperty(property).getArray();
    if (arr == nullptr) return true;
    if (arr->size() > cap) {
        outError = std::string("Refused: '") + property + "' on " + context + " declares "
                 + std::to_string(arr->size()) + " elements, over the limit of " + std::to_string(cap) + ".";
        return false;
    }
    return true;
}

/** Returns the array at owner.property, or nullptr; used only by the count pre-pass. */
inline juce::Array<juce::var>* arrayAt(const juce::var& owner, const char* property) {
    auto* obj = owner.getDynamicObject();
    if (obj == nullptr || !obj->hasProperty(property)) return nullptr;
    return obj->getProperty(property).getArray();
}

/** Counts declared inside one region, including the collections its takes declare. */
inline bool checkRegionCounts(const juce::var& regionVar, const std::string& context, std::string& outError) {
    using namespace ProjectLimits;
    if (!checkCount(regionVar, "midi_notes", kMaxNotesPerRegion, context, outError)) return false;
    if (!checkCount(regionVar, "controller_events", kMaxControllerEventsPerRegion, context, outError)) return false;
    if (!checkCount(regionVar, "takes", kMaxTakesPerRegion, context, outError)) return false;
    if (auto* takes = arrayAt(regionVar, "takes")) {
        for (int i = 0; i < takes->size(); ++i) {
            const std::string takeCtx = context + " take " + std::to_string(i + 1);
            if (!checkCount(takes->getReference(i), "midi_notes", kMaxNotesPerRegion, takeCtx, outError)) return false;
            if (!checkCount(takes->getReference(i), "controller_events", kMaxControllerEventsPerRegion, takeCtx, outError)) return false;
        }
    }
    return true;
}

/** Counts declared inside one track, and inside each of its regions and lanes. */
inline bool checkTrackCounts(const juce::var& trackVar, const std::string& context, std::string& outError) {
    using namespace ProjectLimits;
    if (!checkCount(trackVar, "regions", kMaxRegionsPerTrack, context, outError)) return false;
    if (!checkCount(trackVar, "inserts", kMaxInsertsPerTrack, context, outError)) return false;
    if (!checkCount(trackVar, "sends", kMaxSendsPerTrack, context, outError)) return false;
    if (!checkCount(trackVar, "automation_lanes", kMaxAutomationLanesPerTrack, context, outError)) return false;
    // F67: a track's patch controls, and each control's targets.
    const juce::var controlsVar = trackVar.getProperty("patch_controls", juce::var());
    if (!checkCount(controlsVar, "controls", PatchControlLimits::kMaxControlsPerSet, context + " patch controls", outError)) return false;
    if (auto* controls = arrayAt(controlsVar, "controls"))
        for (int i = 0; i < controls->size(); ++i)
            if (!checkCount(controls->getReference(i), "targets", PatchControlLimits::kMaxTargetsPerControl,
                            context + " control " + std::to_string(i + 1), outError)) return false;
    if (auto* lanes = arrayAt(trackVar, "automation_lanes")) {
        for (int i = 0; i < lanes->size(); ++i) {
            if (!checkCount(lanes->getReference(i), "points", kMaxAutomationPointsPerLane,
                            context + " automation lane " + std::to_string(i + 1), outError)) return false;
        }
    }
    if (auto* regions = arrayAt(trackVar, "regions")) {
        for (int i = 0; i < regions->size(); ++i) {
            if (!checkRegionCounts(regions->getReference(i), context + " region " + std::to_string(i + 1), outError)) return false;
        }
    }
    return true;
}

/**
 * Walks the parsed project and refuses any collection larger than its cap BEFORE a
 * single element is constructed.
 *
 * WHY BEFORE (R21 s2 item 3): the old checks ran after deserializeTrack had already
 * materialised the track and everything in it, so a file declaring two hundred
 * million notes allocated them all and was then politely refused.
 */
inline bool checkDeclaredCounts(const juce::var& root, std::string& outError) {
    using namespace ProjectLimits;
    if (!checkCount(root, "tracks", kMaxTracks, "the project", outError)) return false;
    if (!checkCount(root, "vca_groups", kMaxVcaGroups, "the project", outError)) return false;
    auto* rootObj = root.getDynamicObject();
    if (rootObj != nullptr && rootObj->hasProperty("project_metadata")) {
        juce::var meta = rootObj->getProperty("project_metadata");
        if (!checkCount(meta, "master_inserts", kMaxMasterInserts, "the master bus", outError)) return false;
        if (!checkCount(meta, "master_automation_lanes", kMaxAutomationLanesPerTrack, "the master bus", outError)) return false;
        if (auto* lanes = arrayAt(meta, "master_automation_lanes")) {
            for (int i = 0; i < lanes->size(); ++i) {
                if (!checkCount(lanes->getReference(i), "points", kMaxAutomationPointsPerLane,
                                "master automation lane " + std::to_string(i + 1), outError)) return false;
            }
        }
        if (!checkCount(meta, "tempo_events", kMaxTempoEvents, "the tempo map", outError)) return false;
        if (!checkCount(meta, "time_signature_events", kMaxTimeSignatureEvents, "the time signature map", outError)) return false;
        if (!checkCount(meta, "sections", kMaxArrangementSections, "the arrangement", outError)) return false;
        if (!checkCount(meta, "heard_sheet", kMaxHeardSheetPoints, "the What I Heard sheet", outError)) return false;
        if (!checkCount(meta, "collaboration_decisions", kMaxCollaborationDecisions,
                        "the collaboration record", outError)) return false;
        if (!checkCount(meta, "selected_region_ids", kMaxSelectedRegions, "the selection", outError)) return false;
        if (!checkCount(meta, "selected_track_ids", kMaxSelectedTracks, "the selection", outError)) return false;
        if (!checkCount(meta, "selected_automation_point_ids", kMaxSelectedAutomationPoints, "the selection", outError)) return false;
        if (auto* metaObj2 = meta.getDynamicObject()) {
            if (metaObj2->hasProperty("song_analysis")) {
                juce::var analysis = metaObj2->getProperty("song_analysis");
                if (!checkCount(analysis, "section_markers", kMaxSectionMarkers, "the song analysis", outError)) return false;
                if (!checkCount(analysis, "detected_chords", kMaxDetectedChords, "the song analysis", outError)) return false;
                if (!checkCount(analysis, "detected_tempo_events", kMaxDetectedTempoEvents, "the song analysis", outError)) return false;
            }
        }
    }
    if (auto* tracks = arrayAt(root, "tracks")) {
        for (int i = 0; i < tracks->size(); ++i) {
            if (!checkTrackCounts(tracks->getReference(i), "track " + std::to_string(i + 1), outError)) return false;
        }
    }
    return true;
}

/**
 * Reads a project file into `project`.
 *
 * A project file is UNTRUSTED INPUT: it may have been downloaded, mailed, or built
 * to break this function. Everything before the first assignment below exists for
 * that reason — size, depth and element caps first, then the counts, then the
 * numbers. Nothing is written into `project` until the whole file has been read
 * successfully, so a refused file leaves the open project exactly as it was.
 *
 * @param jsonString The raw file contents.
 * @param project    Overwritten only on success.
 * @param outError   Optional; populated with the reason a file was refused.
 * @return true when the project was read and installed.
 */
inline bool deserializeProject(const std::string& jsonString, ProjectState& project, std::string* outError = nullptr) {
    auto fail = [outError](const std::string& reason) {
        if (outError != nullptr) *outError = reason;
        juce::Logger::writeToLog("deserializeProject failed: " + juce::String(reason));
        return false;
    };

    const juce::String jsonText(jsonString);
    std::string limitError;
    if (!JsonLimits::isWithinLimits(jsonText, limitError)) {
        return fail(limitError);
    }

    auto parsed = juce::JSON::parse(jsonText);
    if (parsed.isVoid() || !parsed.isObject()) return fail("The file is not valid JSON.");

    auto* root = parsed.getDynamicObject();
    if (!root) return fail("The file is not a JSON object.");

    if (!root->hasProperty("project_metadata") || !root->hasProperty("tracks")) {
        return fail("The file has no 'project_metadata' or no 'tracks'; it is not a Tocco project.");
    }

    std::string countError;
    if (!checkDeclaredCounts(parsed, countError)) return fail(countError);

    auto* meta = root->getProperty("project_metadata").getDynamicObject();
    if (!meta) return fail("'project_metadata' is not an object.");

    // Everything lands in a copy first. The open project is only replaced once the
    // whole file has been read without a refusal (R21 s2 proof: "project unchanged").
    ProjectState staged = project;
    staged.compatibilityWarnings.clear();
    LoadGuard guard;

    int schemaVer = meta->hasProperty("schema_version") ? static_cast<int>(meta->getProperty("schema_version")) : 1;
    if (schemaVer > 10) return fail("The file was written by a newer Tocco (schema version " + std::to_string(schemaVer) + ").");

    if (!meta->hasProperty("bpm") || !meta->hasProperty("time_sig_num") || !meta->hasProperty("time_sig_den")) {
        return fail("'project_metadata' is missing 'bpm', 'time_sig_num' or 'time_sig_den'.");
    }

    const std::string metaCtx = "the project";
    staged.bpm = readNumber(meta, "bpm", 120.0, metaCtx, &guard);
    staged.timeSignatureNumerator = static_cast<int>(meta->getProperty("time_sig_num"));
    staged.timeSignatureDenominator = static_cast<int>(meta->getProperty("time_sig_den"));

    deserializeSongAnalysisData(meta->getProperty("song_analysis"), staged.songAnalysis, &guard);

    staged.tempoMap.events.clear();
    if (meta->hasProperty("tempo_events")) {
        if (auto* tArr = meta->getProperty("tempo_events").getArray()) {
            for (int i = 0; i < tArr->size(); ++i) {
                if (auto* teObj = tArr->getReference(i).getDynamicObject()) {
                    TempoEvent te;
                    te.id = teObj->getProperty("id").toString().toStdString();
                    const std::string teCtx = "tempo event '" + te.id + "'";
                    te.startBeat = readNumber(teObj, "start_beat", 0.0, teCtx, &guard);
                    te.bpm = readNumber(teObj, "bpm", 120.0, teCtx, &guard);
                    std::string curveStr = teObj->hasProperty("curve_type") ? teObj->getProperty("curve_type").toString().toStdString() : "step";
                    te.curveType = tempoCurveTypeFromString(curveStr);
                    staged.tempoMap.events.push_back(te);
                }
            }
        }
    }
    staged.tempoMap.sortEvents();

    staged.timeSignatureMap.events.clear();
    if (meta->hasProperty("time_signature_events")) {
        if (auto* tsArr = meta->getProperty("time_signature_events").getArray()) {
            for (int i = 0; i < tsArr->size(); ++i) {
                if (auto* tsObj = tsArr->getReference(i).getDynamicObject()) {
                    TimeSignatureEvent tse;
                    tse.id = tsObj->getProperty("id").toString().toStdString();
                    tse.startBeat = readNumber(tsObj, "start_beat", 0.0, "time signature event '" + tse.id + "'", &guard);
                    tse.numerator = static_cast<int>(tsObj->getProperty("numerator"));
                    tse.denominator = static_cast<int>(tsObj->getProperty("denominator"));
                    staged.timeSignatureMap.events.push_back(tse);
                }
            }
        }
    }
    staged.timeSignatureMap.sortEvents();

    staged.sections.clear();
    if (meta->hasProperty("sections")) {
        if (auto* sections = meta->getProperty("sections").getArray()) {
            for (int i = 0; i < sections->size(); ++i) {
                if (auto* obj = sections->getReference(i).getDynamicObject()) {
                    ArrangementSection section;
                    section.id = obj->getProperty("id").toString().toStdString();
                    section.name = obj->getProperty("name").toString().toStdString();
                    const auto context = "section '" + section.id + "'";
                    section.startBeat = readNumber(obj, "start_beat", 0.0, context, &guard);
                    section.lengthBeats = readNumber(obj, "length_beats", 4.0, context, &guard);
                    staged.sections.push_back(std::move(section));
                }
            }
        }
    }
    staged.heardSheet.clear();
    if (auto* heard = meta->getProperty("heard_sheet").getArray()) {
        for (const auto& item : *heard) {
            auto* obj = item.getDynamicObject();
            if (!obj) continue;
            HeardPoint point;
            point.id = obj->getProperty("id").toString().toStdString();
            point.regionId = obj->getProperty("region_id").toString().toStdString();
            point.atSeconds = readNumber(obj, "at_seconds", 0.0, "What I Heard point '" + point.id + "'", &guard);
            point.kind = obj->getProperty("kind").toString().toStdString();
            point.text = obj->getProperty("text").toString().toStdString();
            point.writtenBy = obj->getProperty("written_by").toString().toStdString();
            point.aiWrote = obj->getProperty("ai_wrote").toString().toStdString();
            staged.heardSheet.push_back(std::move(point));
        }
    }
    staged.collaborationHistoryJson.clear();
    if (meta->hasProperty("collaboration_history")) {
        staged.collaborationHistoryJson = juce::JSON::toString(meta->getProperty("collaboration_history"), true).toStdString();
        std::string historyError;
        if (!validateCollaborationHistory(staged.collaborationHistoryJson, historyError)) guard.refuse(historyError);
    }
    staged.collaborationDecisions.clear();
    if (auto* decisions = meta->getProperty("collaboration_decisions").getArray()) {
        for (const auto& value : *decisions) {
            auto* row = value.getDynamicObject(); if (!row) continue;
            CollaborationDecision d;
            d.proposalId = row->getProperty("proposal_id").toString().toStdString();
            d.author = row->getProperty("author").toString().toStdString();
            d.serviceId = row->getProperty("service_id").toString().toStdString();
            d.sourceRevision = row->getProperty("source_revision").toString().toStdString();
            d.concern = row->getProperty("concern").toString().toStdString();
            d.explanation = row->getProperty("explanation").toString().toStdString();
            d.expectedEffect = row->getProperty("expected_effect").toString().toStdString();
            d.checkpointVersionId = row->getProperty("checkpoint_version_id").toString().toStdString();
            d.startBeat = readNumber(row, "start_beat", 0.0, "collaboration decision", &guard);
            d.endBeat = readNumber(row, "end_beat", 0.0, "collaboration decision", &guard);
            if (auto* ids = row->getProperty("affected_ids").getArray()) {
                if (ids->size() > ProjectLimits::kMaxCollaborationAffectedIds)
                    guard.refuse("Collaboration decision has more than 32 affected IDs.");
                else for (const auto& id : *ids) d.affectedIds.push_back(id.toString().toStdString());
            }
            d.originalMeasurementsJson = row->getProperty("original_measurements_json").toString().toStdString();
            d.candidateMeasurementsJson = row->getProperty("candidate_measurements_json").toString().toStdString();
            if (d.originalMeasurementsJson.size() > 8192 || d.candidateMeasurementsJson.size() > 8192)
                guard.refuse("Collaboration measurement record exceeds 8 KiB.");
            d.generatorJson = row->getProperty("generator_json").toString().toStdString();
            if (d.generatorJson.size() > 4096) guard.refuse("Collaboration generator record exceeds 4 KiB.");
            staged.collaborationDecisions.push_back(std::move(d));
        }
    }
    staged.tuningSystems.clear();
    if (auto* tunings = meta->getProperty("tuning_systems").getArray()) {
        if (tunings->size() > TuningLimits::kMaxSystemsPerSong)
            guard.refuse("The song declares more than 16 tunings.");
        else for (const auto& value : *tunings)
            staged.tuningSystems.push_back(deserializeTuningSystem(value, guard));
    }

    // F32c s3.5: the counters are raised past the highest id the file actually
    // carries, rather than trusted. R22 s3 started SAVING them, which fixes the
    // ordinary case -- but a project written before that, edited by hand, or
    // built by merging two songs can hold ids at or above the stored counter, and
    // then the next Add mints an id an event already has. Two events with one id
    // means every later Edit and Delete silently retargets the wrong one, and
    // nothing anywhere says so. Both minting prefixes are read, because there are
    // two: "te_" (AddTempoEventCommand) and "tempo_ev_" (the import path).
    auto raisePast = [](int& counter, const std::string& id, std::initializer_list<const char*> prefixes) {
        for (const char* prefix : prefixes) {
            std::string p(prefix);
            if (id.size() > p.size() && id.compare(0, p.size(), p) == 0) {
                try {
                    int n = std::stoi(id.substr(p.size()));
                    if (n >= counter) counter = n + 1;
                } catch (const std::exception&) {
                    // An id that is not <prefix><number> was not minted by a
                    // counter, so it cannot collide with one. Nothing to raise.
                }
                return;
            }
        }
    };
    staged.masterVolumeDb = readFloat(meta, "master_volume_db", 0.0f, metaCtx, &guard);
    staged.masterMuted = meta->hasProperty("master_muted") ? static_cast<bool>(meta->getProperty("master_muted")) : false;
    staged.masterDimmed = meta->hasProperty("master_dimmed") ? static_cast<bool>(meta->getProperty("master_dimmed")) : false;
    staged.masterMono = meta->hasProperty("master_mono") ? static_cast<bool>(meta->getProperty("master_mono")) : false;
    staged.referenceTrackPath = meta->hasProperty("reference_track_path") ? meta->getProperty("reference_track_path").toString().toStdString() : "";
    staged.referenceTrackGainDb = readFloat(meta, "reference_track_gain_db", 0.0f, metaCtx, &guard);
    staged.referenceTrackActive = meta->hasProperty("reference_track_active") ? static_cast<bool>(meta->getProperty("reference_track_active")) : false;
    staged.referenceTrackMatched = meta->hasProperty("reference_track_matched") ? static_cast<bool>(meta->getProperty("reference_track_matched")) : false;
    staged.masterOutputPair = meta->hasProperty("master_output_pair") ? static_cast<int>(meta->getProperty("master_output_pair")) : 0;
    staged.nextTrackId = meta->hasProperty("next_track_id") ? static_cast<int>(meta->getProperty("next_track_id")) : 1;
    staged.nextRegionId = meta->hasProperty("next_region_id") ? static_cast<int>(meta->getProperty("next_region_id")) : 1;
    staged.nextTakeId = meta->hasProperty("next_take_id") ? static_cast<int>(meta->getProperty("next_take_id")) : 1;
    staged.nextNoteId = meta->hasProperty("next_note_id") ? static_cast<int>(meta->getProperty("next_note_id")) : 1;
    staged.nextControllerId = meta->hasProperty("next_controller_id") ? static_cast<int>(meta->getProperty("next_controller_id")) : 1;
    staged.nextAutomationPointId = meta->hasProperty("next_automation_point_id") ? static_cast<int>(meta->getProperty("next_automation_point_id")) : 1;
    staged.nextInsertId = meta->hasProperty("next_insert_id") ? static_cast<int>(meta->getProperty("next_insert_id")) : 1;
    staged.nextTempoEventId = meta->hasProperty("next_tempo_event_id") ? static_cast<int>(meta->getProperty("next_tempo_event_id")) : 1;
    staged.nextTimeSignatureEventId = meta->hasProperty("next_time_signature_event_id") ? static_cast<int>(meta->getProperty("next_time_signature_event_id")) : 1;
    staged.nextSectionId = meta->hasProperty("next_section_id") ? static_cast<int>(meta->getProperty("next_section_id")) : 1;
    staged.nextHeardPointId = meta->hasProperty("next_heard_point_id") ? static_cast<int>(meta->getProperty("next_heard_point_id")) : 1;
    for (const auto& point : staged.heardSheet) raisePast(staged.nextHeardPointId, point.id, {"heard_"});
    staged.sectionDeleteChoiceRemembered = meta->hasProperty("section_delete_choice_remembered") ? static_cast<bool>(meta->getProperty("section_delete_choice_remembered")) : false;
    staged.deleteSectionContentsOnDelete = meta->hasProperty("delete_section_contents_on_delete") ? static_cast<bool>(meta->getProperty("delete_section_contents_on_delete")) : false;
    for (const auto& section : staged.sections) raisePast(staged.nextSectionId, section.id, {"section_"});
    // F48 s1: read here with the other counters; raised past the anchor ids really
    // in the file once the tracks are read, below.
    staged.nextTimingAnchorId = meta->hasProperty("next_timing_anchor_id") ? static_cast<int>(meta->getProperty("next_timing_anchor_id")) : 1;
    staged.selection.selectedRegionIds.clear();
    if (auto* ids = meta->getProperty("selected_region_ids").getArray())
        for (const auto& id : *ids) staged.selection.selectedRegionIds.push_back(id.toString().toStdString());
    staged.selection.selectedTrackIds.clear();
    if (auto* ids = meta->getProperty("selected_track_ids").getArray())
        for (const auto& id : *ids) staged.selection.selectedTrackIds.push_back(id.toString().toStdString());
    staged.selection.selectedAutomationPointIds.clear();
    if (auto* ids = meta->getProperty("selected_automation_point_ids").getArray())
        for (const auto& id : *ids) staged.selection.selectedAutomationPointIds.push_back(id.toString().toStdString());
    // ...and only NOW, after the file's own counters have been read, are they
    // raised past the ids that are really in it. Doing this before the read --
    // which is where it first went -- lets the file's number overwrite the
    // measurement, which is the whole failure being defended against.
    for (const auto& te : staged.tempoMap.events) {
        raisePast(staged.nextTempoEventId, te.id, {"te_", "tempo_ev_"});
    }
    for (const auto& tse : staged.timeSignatureMap.events) {
        raisePast(staged.nextTimeSignatureEventId, tse.id, {"tse_"});
    }
    // F32c s3.5: the counters are raised past the highest id actually in the file
    // AFTER the maps are read, at the end of this function. R22 s3 started saving
    // them, which fixed the common case; a file written before that, edited by
    // hand, or merged from two songs can still carry ids at or above the stored
    // counter, and then the next Add mints an id an event already has -- which
    // silently retargets every later Edit and Delete at the wrong event.
    staged.metronomeEnabled = meta->hasProperty("metronome_enabled") ? static_cast<bool>(meta->getProperty("metronome_enabled")) : false;
    staged.countInEnabled = meta->hasProperty("count_in_enabled") ? static_cast<bool>(meta->getProperty("count_in_enabled")) : false;
    staged.loopStart = readNumber(meta, "loop_start", 0.0, metaCtx, &guard);
    staged.loopEnd = readNumber(meta, "loop_end", 4.0, metaCtx, &guard);
    staged.loopActive = meta->hasProperty("loop_active") ? static_cast<bool>(meta->getProperty("loop_active")) : false;
    staged.punchInBeat = readNumber(meta, "punch_in_beat", 0.0, metaCtx, &guard);
    staged.punchOutBeat = readNumber(meta, "punch_out_beat", 4.0, metaCtx, &guard);
    staged.punchEnabled = meta->hasProperty("punch_enabled") ? static_cast<bool>(meta->getProperty("punch_enabled")) : false;
    staged.preRollBeats = readNumber(meta, "pre_roll_beats", 1.0, metaCtx, &guard);
    staged.postRollBeats = readNumber(meta, "post_roll_beats", 1.0, metaCtx, &guard);
    staged.countInBars = meta->hasProperty("count_in_bars") ? static_cast<int>(meta->getProperty("count_in_bars")) : 1;
    staged.midiOverdub = meta->hasProperty("midi_overdub") ? static_cast<bool>(meta->getProperty("midi_overdub")) : true;
    staged.keyRoot = meta->hasProperty("key_root") ? meta->getProperty("key_root").toString().toStdString() : "C";
    staged.keyScale = meta->hasProperty("key_scale") ? meta->getProperty("key_scale").toString().toStdString() : "major";
    staged.projectTuning = meta->hasProperty("project_tuning") ? meta->getProperty("project_tuning").toString().toStdString() : "equal_temperament";
    staged.projectTranspose = meta->hasProperty("project_transpose") ? static_cast<int>(meta->getProperty("project_transpose")) : 0;
    deserializeTransposition(meta, staged, guard);
    staged.serviceBudget = meta->hasProperty("service_budget") ? static_cast<int>(meta->getProperty("service_budget")) : 10;
    staged.enableStorageCleanup = meta->hasProperty("enable_storage_cleanup") ? static_cast<bool>(meta->getProperty("enable_storage_cleanup")) : true;
    staged.loopBrowserHidePlaceholders = meta->hasProperty("loop_browser_hide_placeholders") ? static_cast<bool>(meta->getProperty("loop_browser_hide_placeholders")) : false;
    staged.defaultVoiceId = meta->hasProperty("default_voice_id") ? meta->getProperty("default_voice_id").toString().toStdString() : "fable-soprano-v1";
    staged.projectId = meta->hasProperty("project_id") ? meta->getProperty("project_id").toString().toStdString() : "";
    { std::string movieError; if (!deserializeMovie(meta->getProperty("movie"), staged.movie, movieError)) guard.refuse(movieError); }
    staged.songNotes = meta->getProperty("song_notes").toString().toStdString();
    if (staged.songNotes.size() > kSongNotesMaxBytes) guard.refuse("Song notes exceed " + std::to_string(kSongNotesMaxBytes) + " bytes.");
    // R39: kept as written. A word this version does not know (from a newer Tocco) is carried, not dropped:
    // song_feel::effectiveFeel ignores it, and the next save writes it back unchanged.
    staged.songFeel = meta->getProperty("song_feel").toString().toStdString();
    if (staged.songFeel.size() > 64) guard.refuse("The song's feel is longer than 64 characters.");
    staged.ostinatiProjectId = meta->hasProperty("ostinati_project_id") ? meta->getProperty("ostinati_project_id").toString().toStdString() : "";
    staged.derivedFromSource = meta->hasProperty("derived_from_source") ? meta->getProperty("derived_from_source").toString().toStdString() : "";
    staged.derivationType = meta->hasProperty("derivation_type") ? meta->getProperty("derivation_type").toString().toStdString() : "";
    staged.derivationTimestamp = meta->hasProperty("derivation_timestamp") ? meta->getProperty("derivation_timestamp").toString().toStdString() : "";

    auto* tracksArray = root->getProperty("tracks").getArray();
    if (!tracksArray) return fail("'tracks' is not an array.");

    // Every count was checked against its cap by checkDeclaredCounts above, before
    // any of this was built. There is deliberately no second set of numbers here.
    staged.tracks.clear();
    for (int i = 0; i < tracksArray->size(); ++i) {
        staged.tracks.push_back(deserializeTrack(tracksArray->getReference(i), &guard));
        if (guard.failed()) return fail(guard.error);
    }
    // F48 s1: the counter read from meta above is raised past every anchor id the
    // tracks actually hold, so the next anchor can never be minted a used id.
    for (const auto& track : staged.tracks)
        for (const auto& region : track.regions)
            for (const auto& take : region.takes) {
                // F48 s3: a proposal and the earlier edits carry anchor ids too; a restored one must not collide.
                for (const auto& anchor : take.timingMap.anchors) raisePast(staged.nextTimingAnchorId, anchor.id, {"anc_"});
                for (const auto& anchor : take.proposedTimingMap.anchors) raisePast(staged.nextTimingAnchorId, anchor.id, {"anc_"});
                for (const auto& m : take.timingAlternatives)
                    for (const auto& anchor : m.anchors) raisePast(staged.nextTimingAnchorId, anchor.id, {"anc_"});
            }
    deserializeTimingGrooves(*meta, staged, &guard);
    for (const auto& g : staged.timingGrooves) raisePast(staged.nextTimingGrooveId, g.id, {"grv_"});

    staged.vcaGroups.clear();
    if (auto* vcaArray = root->getProperty("vca_groups").getArray()) {
        for (int i = 0; i < vcaArray->size(); ++i) {
            staged.vcaGroups.push_back(deserializeVcaGroup(vcaArray->getReference(i), &guard));
        }
    }

    staged.masterInserts.clear();
    if (auto* mInsertsArray = meta->getProperty("master_inserts").getArray()) {
        for (int i = 0; i < mInsertsArray->size(); ++i) {
            staged.masterInserts.push_back(deserializeInsertEffect(mInsertsArray->getReference(i), &guard));
        }
    }
    staged.masterAutomationLanes.clear();
    if (auto* lanes = meta->getProperty("master_automation_lanes").getArray()) {
        for (int i = 0; i < lanes->size(); ++i) {
            staged.masterAutomationLanes.push_back(deserializeAutomationLane(lanes->getReference(i), &guard));
        }
    }
    staged.activeMasterPreset = meta->hasProperty("active_master_preset") ? meta->getProperty("active_master_preset").toString().toStdString() : "";

    if (guard.failed()) return fail(guard.error);
    staged.compatibilityWarnings = guard.warnings;

    if (meta->hasProperty("transposition_map")
        && (hasCoincidentTimelineEvents(staged.tempoMap.events)
            || hasCoincidentTimelineEvents(staged.timeSignatureMap.events)))
        return fail("Arrangement refused: duplicate timeline events share a beat.");
    std::string arrangementError;
    if (!canonicalizeArrangementState(staged, arrangementError)) return fail(arrangementError);

    // Only now, with the whole file read and refused by nothing, does the open project change.
    project = std::move(staged);
    return true;
}

} // namespace MusiqueBox
