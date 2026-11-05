/**
 * MusicalOptions.cpp — gathers the selected passage, runs one native musical
 * operation, stores the full result for paging, and hands a chosen option to
 * the F50 proposal lifecycle. See MusicalOptions.h.
 */
#include <agent/MusicalOptions.h>
#include <agent/CollaborationProposals.h>
#include <agent/FocusedMusicalContext.h>
#include <theory/MusicalOperations.h>
#include <theory/OperationFamily.h>
#include <packs/StylePackStore.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace MusiqueBox {
namespace {
constexpr int kPageSize = 16;
constexpr size_t kMaxResultsPerSong = 16;

juce::var object() { return juce::var(new juce::DynamicObject()); }
void put(juce::var& v, const char* key, const juce::var& value) { v.getDynamicObject()->setProperty(key, value); }
std::string str(const juce::var& v, const char* key) { return v.getProperty(key, "").toString().toStdString(); }
bool has(const juce::var& v, const char* key) { auto* o = v.getDynamicObject(); return o && o->hasProperty(key); }
juce::var clone(const juce::var& v) { return juce::JSON::parse(juce::JSON::toString(v, true)); }

bool isSelectedTrack(const ProjectState& song, const Track& track) {
    const auto& ids = song.selection.selectedTrackIds;
    if (std::find(ids.begin(), ids.end(), track.id) != ids.end()) return true;
    for (const auto& r : track.regions)
        if (std::count(song.selection.selectedRegionIds.begin(), song.selection.selectedRegionIds.end(), r.id)) return true;
    return false;
}

bool regionChosen(const ProjectState& song, const Region& region) {
    const auto& picked = song.selection.selectedRegionIds;
    return picked.empty() || std::find(picked.begin(), picked.end(), region.id) != picked.end();
}

/** Selected regions' span, or the request's explicit range when only tracks are selected. */
bool passageRange(const ProjectState& song, const juce::var& req, double& lo, double& hi, std::string& error) {
    if (song.selection.selectedRegionIds.empty()) {
        if (song.selection.selectedTrackIds.empty()) { error = "Select a passage first: regions, or tracks plus start_beat/end_beat."; return false; }
        lo = static_cast<double>(req.getProperty("start_beat", -1.0)); hi = static_cast<double>(req.getProperty("end_beat", -1.0));
    } else {
        lo = std::numeric_limits<double>::infinity(); hi = -1.0;
        for (const auto& t : song.tracks) for (const auto& r : t.regions)
            if (std::count(song.selection.selectedRegionIds.begin(), song.selection.selectedRegionIds.end(), r.id)) {
                lo = std::min(lo, r.startBeat); hi = std::max(hi, r.startBeat + r.lengthBeats);
            }
    }
    // R33 #7: with regions selected, an explicit start_beat/end_beat narrows the passage to
    // that part of them. It used to be ignored, so a 96-note range inside a 1,536-note region
    // was refused as "more than 512 notes".
    if (!song.selection.selectedRegionIds.empty() && (has(req, "start_beat") || has(req, "end_beat"))) {
        const double askLo = static_cast<double>(req.getProperty("start_beat", lo));
        const double askHi = static_cast<double>(req.getProperty("end_beat", hi));
        if (!std::isfinite(askLo) || !std::isfinite(askHi) || askHi <= askLo) {
            error = "start_beat and end_beat must be finite numbers, end after start."; return false;
        }
        lo = std::max(lo, askLo); hi = std::min(hi, askHi);
        if (hi <= lo) { error = "start_beat to end_beat lies outside the selected regions."; return false; }
    }
    if (std::isfinite(lo) && std::isfinite(hi) && lo >= 0.0 && hi > lo) return true;
    error = "The passage needs a finite start_beat and end_beat, end after start."; return false;
}

bool readRoles(const juce::var& req, std::map<std::string, std::string>& roles, std::string& error) {
    if (!has(req, "track_roles")) return true;
    auto* o = req.getProperty("track_roles", {}).getDynamicObject();
    if (!o || o->getProperties().size() > 256) { error = "'track_roles' must be an object of track ids to roles."; return false; }
    static const std::set<std::string> known{"harmony", "melody", "bass", "rhythm", "fixed"};
    for (const auto& p : o->getProperties()) {
        const auto role = p.value.toString().toStdString();
        if (!known.count(role)) { error = "Track role '" + role + "' is not one of harmony, melody, bass, rhythm, fixed."; return false; }
        roles[p.name.toString().toStdString()] = role;
    }
    return true;
}

/** Which roles an operation may edit (its family's onlyRole). An unassigned track is editable by every operation. */
bool roleEditable(const std::string& operation, const std::map<std::string, std::string>& roles, const std::string& trackId) {
    const auto found = roles.find(trackId);
    if (found == roles.end()) return true;
    if (found->second == "fixed") return false;
    const auto* family = findMusicalOperationFamily(operation);
    return family == nullptr || family->onlyRole.empty() || found->second == family->onlyRole;
}

bool trackCanPlayCents(const Track& track) {
    if (track.type != TrackType::Midi) return false;
    for (const auto& insert : track.inserts)
        if (insert.isInstrument && !insert.isBypassed && !insert.pluginPath.empty()) return false;
    return true;
}

bool trackTypeFits(const std::string& operation, const Track& track) {
    if (track.type == TrackType::Midi) return true;
    const auto* family = findMusicalOperationFamily(operation);
    return track.type == TrackType::Drummer && family != nullptr && family->editsDrummerTracks;
}

PassageNote passageNote(const Track& t, const Region& r, const MidiNote& n) {
    PassageNote p;
    p.noteId = n.id; p.regionId = r.id; p.trackId = t.id;
    p.regionStart = r.startBeat; p.regionLength = r.lengthBeats;
    p.start = r.startBeat + n.startBeat; p.length = n.lengthBeats;
    p.pitch = n.pitch; p.cents = n.pitchOffsetCents; p.velocity = n.velocity;
    return p;
}

void gatherTrack(const ProjectState& song, const Track& t, OperationInput& in,
                 const std::map<std::string, std::string>& roles, const std::set<std::string>& preserved) {
    in.trackCanPlayCents[t.id] = trackCanPlayCents(t);
    in.trackNames[t.id] = t.name;
    for (const auto& r : t.regions) {
        if (r.type != RegionType::Midi || !regionChosen(song, r)) continue;
        for (const auto& n : r.midiNotes) {
            auto p = passageNote(t, r, n);
            if (p.start < in.startBeat - 1e-9 || p.start >= in.endBeat - 1e-9) continue;
            p.preserved = preserved.count(n.id) != 0;
            // A note that runs past the passage end is part of the song outside it: fixed.
            p.editable = p.start + p.length <= in.endBeat + 1e-9 && roleEditable(in.operation, roles, t.id) && trackTypeFits(in.operation, t);
            in.notes.push_back(p);
        }
    }
}

/** F55: the selected MIDI regions the passage overlaps, so a recipe may write into an empty bar. */
void gatherRegions(const ProjectState& song, OperationInput& in) {
    for (const auto& t : song.tracks) {
        if (!isSelectedTrack(song, t) || t.type != TrackType::Midi) continue;
        for (const auto& r : t.regions)
            if (r.type == RegionType::Midi && regionChosen(song, r) && r.startBeat < in.endBeat && r.startBeat + r.lengthBeats > in.startBeat)
                in.regions.push_back({r.id, t.id, r.startBeat, r.lengthBeats});
    }
}

bool gatherNotes(const ProjectState& song, const juce::var& req, OperationInput& in, std::string& error) {
    std::map<std::string, std::string> roles;
    if (!readRoles(req, roles, error)) return false;
    in.trackRoles = roles;
    std::set<std::string> preserved;
    if (const auto* ids = req.getProperty("preserved_note_ids", {}).getArray()) {
        if (ids->size() > kMaxPassageNotes) { error = "Too many preserved notes."; return false; }
        for (const auto& id : *ids) preserved.insert(id.toString().toStdString());
    }
    for (const auto& t : song.tracks) if (isSelectedTrack(song, t)) gatherTrack(song, t, in, roles, preserved);
    gatherRegions(song, in);
    if (in.notes.size() > static_cast<size_t>(kMaxPassageNotes)) { error = "The passage holds more than 512 notes; select less."; return false; }
    if (in.notes.empty()) { error = "The selected passage has no MIDI notes."; return false; }
    std::stable_sort(in.notes.begin(), in.notes.end(), [](const auto& a, const auto& b) {
        return std::abs(a.start - b.start) > 1e-9 ? a.start < b.start : a.pitch < b.pitch; });
    return true;
}

bool readScalars(const juce::var& req, OperationInput& in, std::vector<std::string>& assumptions, std::string& error) {
    const auto seed = req.getProperty("seed", 0);
    const double s = (seed.isInt() || seed.isInt64() || seed.isDouble()) ? static_cast<double>(seed) : std::nan("");
    if (!std::isfinite(s) || s != std::floor(s) || s < 0 || s > 4294967295.0) { error = "'seed' must be a whole number 0..4294967295."; return false; }
    if (!has(req, "seed")) assumptions.push_back("No seed given; seed 0 used.");
    in.seed = static_cast<uint32_t>(s);
    const double maxResults = static_cast<double>(req.getProperty("max_results", 3));
    if (!std::isfinite(maxResults) || maxResults != std::floor(maxResults)) { error = "'max_results' must be 1, 2 or 3."; return false; }
    in.maxResults = static_cast<int>(maxResults);
    in.intention = str(req, "intention").substr(0, 512);
    in.hardConstraints = req.getProperty("hard_constraints", {});
    in.preferences = req.getProperty("preferences", {});
    if (!in.preferences.isVoid() && !in.preferences.isObject()) { error = "'preferences' must be an object."; return false; }
    return true;
}

juce::var candidateVar(const OperationCandidate& c) {
    auto v = object();
    put(v, "candidate_id", juce::String(c.id)); put(v, "label", juce::String(c.label));
    put(v, "strategy", juce::String(c.strategy)); put(v, "edits_total", c.edits.size());
    put(v, "edits", c.edits);
    juce::Array<juce::var> changed, fixed;
    for (const auto& line : c.changed) changed.add(juce::String(line));
    for (const auto& line : c.fixed) fixed.add(juce::String(line));
    put(v, "changed", changed); put(v, "fixed", fixed);
    put(v, "checks", c.checks); put(v, "descriptors", c.descriptors);
    if (!c.generator.isVoid()) put(v, "generator", c.generator);
    return v;
}

juce::Array<juce::var> lines(const std::vector<std::string>& from) {
    juce::Array<juce::var> out; for (const auto& l : from) out.add(juce::String(l)); return out;
}

juce::var resultVar(const OperationInput& in, const OperationOutcome& out, const std::vector<std::string>& extra,
                    const std::string& id, const ProjectState& live) {
    auto v = object();
    put(v, "catalogue_version", kMusicalOperationCatalogueVersion);
    put(v, "operation", juce::String(in.operation)); put(v, "operation_version", 1);
    put(v, "result_id", juce::String(id));
    put(v, "source_revision", juce::String(focusedSongRevision(live)));
    put(v, "selection_revision", juce::String(focusedSelectionRevision(live)));
    put(v, "range_start_beat", in.startBeat); put(v, "range_end_beat", in.endBeat);
    put(v, "seed", static_cast<juce::int64>(in.seed)); put(v, "intention", juce::String(in.intention));
    put(v, "preferences_recorded_not_enforced", in.preferences);
    put(v, "requirements_enforced", lines(out.requirements));
    auto assumptions = extra; assumptions.insert(assumptions.end(), out.assumptions.begin(), out.assumptions.end());
    put(v, "assumptions", lines(assumptions)); put(v, "unsupported", lines(out.unsupported));
    put(v, "novelty", "not assessed: no reference set or method is declared");
    juce::Array<juce::var> candidates; for (const auto& c : out.candidates) candidates.add(candidateVar(c));
    put(v, "candidates", candidates);
    put(v, "detail_tool", "read_musical_option_detail"); put(v, "page_size", kPageSize);
    return v;
}

void trimList(juce::var& owner, const char* key, int keep) {
    auto* list = owner.getProperty(key, {}).getArray();
    if (!list || list->size() <= keep) return;
    const int more = list->size() - keep;
    list->removeRange(keep, more);
    list->add(juce::String("+" + juce::String(more) + " more (read_musical_option_detail)"));
}

size_t bytes(const juce::var& v) { return static_cast<size_t>(juce::JSON::toString(v, true).getNumBytesAsUTF8()); }

/** F55: hard_constraints = {pack_id, parameters: {parameter: choice}}. Anything else refuses by name. */
bool readPackRequest(const juce::var& req, OperationInput& in, std::string& error) {
    const auto c = req.getProperty("hard_constraints", {});
    auto* o = c.getDynamicObject();
    if (!o) { error = "apply_style_pack needs hard_constraints {pack_id, parameters}."; return false; }
    for (const auto& prop : o->getProperties()) {
        const auto key = prop.name.toString();
        if (key != "pack_id" && key != "parameters") { error = "apply_style_pack does not take '" + key.toStdString() + "'; use pack_id and parameters."; return false; }
    }
    const auto id = str(c, "pack_id");
    in.stylePack = StylePackStore::instance().find(id);
    if (!in.stylePack) { error = "No style pack '" + id + "' is installed (see list_style_packs)."; return false; }
    if (has(c, "parameters")) {
        auto* params = c.getProperty("parameters", {}).getDynamicObject();
        if (!params || params->getProperties().size() > 6) { error = "'parameters' must map up to 6 parameter ids to choice ids."; return false; }
        for (const auto& prop : params->getProperties())
            in.packChoices[prop.name.toString().toStdString()] = prop.value.toString().toStdString();
    }
    return true;
}

/** Which Tocco sound a track plays, in words ("electric_piano", "a plug-in instrument"). */
std::string soundOf(const Track& t) {
    for (const auto& insert : t.inserts)
        if (insert.isInstrument && !insert.isBypassed && !insert.pluginPath.empty()) return "a plug-in instrument";
    if (t.sfzPath.empty()) return "Tocco's built-in synth";
    return juce::File::createFileWithoutCheckingPath(juce::String(t.sfzPath).replaceCharacter(juce::juce_wchar(92), '/'))
        .getParentDirectory().getFileName().toStdString();
}

/** The pack summary beside its options: identity, the sounds it was written for and what the tracks play. */
juce::var packSummary(const StylePack& pack, const ProjectState& song, const OperationInput& in) {
    auto v = object();
    put(v, "pack_id", juce::String(pack.id)); put(v, "version", juce::String(pack.version));
    put(v, "name", juce::String(pack.name)); put(v, "sha256", juce::String(pack.contentSha256));
    std::string written, playing;
    for (const auto& s : pack.soundsFor) written += (written.empty() ? "" : ", ") + s;
    for (const auto& t : song.tracks)
        if (in.trackNames.count(t.id)) playing += (playing.empty() ? "" : "; ") + t.name + " plays " + soundOf(t);
    put(v, "required_sounds", juce::String(written.empty()
        ? "The pack names no particular sound."
        : "Written for: " + written + ". Your tracks: " + playing + ". The option plays on each track's own sound; "
          "Tocco does not swap instruments. Change a track's instrument yourself if you want the pack's sound."));
    put(v, "affected", juce::String("Beats " + juce::String(in.startBeat).toStdString() + " to " + juce::String(in.endBeat).toStdString()
        + " of the selected tracks; only the part the pack edits changes."));
    put(v, "novelty", "not assessed: pack checks are the author's declared facts, not a judgment of style or quality");
    return v;
}

/** F55: a replace_region_notes edit becomes a header row plus one row per note, so pages stay small. */
juce::Array<juce::var> flatEdits(const juce::var& edits) {
    juce::Array<juce::var> out;
    if (auto* list = edits.getArray()) for (const auto& e : *list) {
        if (e.getProperty("command_name", "").toString() != "replace_region_notes") { out.add(e); continue; }
        const auto a = e.getProperty("arguments", {});
        auto header = object(), args = object();
        put(args, "region_id", a.getProperty("region_id", ""));
        put(args, "range_start_beat", a.getProperty("range_start_beat", 0.0));
        put(args, "range_end_beat", a.getProperty("range_end_beat", 0.0));
        const auto* notes = a.getProperty("notes", {}).getArray();
        put(args, "notes_total", notes ? notes->size() : 0);
        put(header, "command_name", "replace_region_notes"); put(header, "arguments", args);
        out.add(header);
        if (notes) for (const auto& n : *notes) {
            auto row = clone(n);
            put(row, "note_of_region", a.getProperty("region_id", ""));
            out.add(row);
        }
    }
    return out;
}
} // namespace

juce::var fitMusicalEnvelope(const juce::var& full, size_t limitBytes) {
    auto v = clone(full);
    if (bytes(v) <= limitBytes) return v;
    auto* candidates = v.getProperty("candidates", {}).getArray();
    if (candidates == nullptr) return v;
    for (auto& c : *candidates) { c.getDynamicObject()->removeProperty("edits"); put(c, "edits_omitted", true); }
    for (int keep : {8, 4, 2}) {
        if (bytes(v) <= limitBytes) break;
        for (auto& c : *candidates) {
            trimList(c, "changed", keep); trimList(c, "fixed", keep);
            auto checks = c.getProperty("checks", {});
            if (checks.isObject()) { trimList(checks, "onsets_after_beats", keep); trimList(checks, "notes", keep); }
        }
    }
    if (bytes(v) > limitBytes) for (auto& c : *candidates) put(c, "checks", "omitted to fit 8 KiB; read_musical_option_detail");
    return v;
}

MusicalOptionStore& MusicalOptionStore::instance() { static MusicalOptionStore store; return store; }

size_t MusicalOptionStore::countFor(const std::string& projectId) const {
    return static_cast<size_t>(std::count_if(mResults.begin(), mResults.end(), [&](const auto& r) { return r.second.projectId == projectId; }));
}

void MusicalOptionStore::clearForProject(const std::string& projectId) {
    for (auto it = mResults.begin(); it != mResults.end();) it = it->second.projectId == projectId ? mResults.erase(it) : std::next(it);
}

void MusicalOptionStore::remember(const std::string& id, Stored stored) {
    while (countFor(stored.projectId) >= kMaxResultsPerSong) {
        auto oldest = std::min_element(mResults.begin(), mResults.end(), [&](const auto& a, const auto& b) {
            const bool am = a.second.projectId == stored.projectId, bm = b.second.projectId == stored.projectId;
            if (am != bm) return am;
            return std::stoi(a.first.substr(a.first.rfind('_') + 1)) < std::stoi(b.first.substr(b.first.rfind('_') + 1));
        });
        mResults.erase(oldest);
    }
    mResults[id] = std::move(stored);
}

MusicalOptionsResult MusicalOptionStore::request(const ProjectState& live, const juce::var& req) {
    if (live.projectId.empty()) return {{}, "Save this song first so its options have a stable project ID."};
    if (str(req, "source_revision") != focusedSongRevision(live) || str(req, "selection_revision") != focusedSelectionRevision(live))
        return {{}, "The song or selection changed since the context was read; read it again (stale revision)."};
    OperationInput in; in.operation = str(req, "operation");
    if (!isKnownMusicalOperation(in.operation))
        return {{}, "Unsupported musical operation '" + in.operation + "'. Known: " + musicalOperationNamesText() + "."};
    std::string error; std::vector<std::string> assumptions;
    if (!passageRange(live, req, in.startBeat, in.endBeat, error) || !readScalars(req, in, assumptions, error)
        || !gatherNotes(live, req, in, error)) return {{}, error};
    const auto signature = live.timeSignatureMap.valueAtBeat(in.startBeat, live.timeSignatureNumerator, live.timeSignatureDenominator);
    in.beatsPerBar = signature.numerator * 4.0 / std::max(1, signature.denominator);
    in.meterNumerator = signature.numerator; in.meterDenominator = signature.denominator;
    in.songTunings = live.tuningSystems;
    if (in.operation == "apply_style_pack" && !readPackRequest(req, in, error)) return {{}, error};
    const auto outcome = runMusicalOperation(in);
    if (!outcome) return {{}, outcome.refusal};
    const std::string id = "musical_result_" + std::to_string(mNextId++);
    auto full = resultVar(in, outcome, assumptions, id, live);
    if (in.stylePack) put(full, "style_pack", packSummary(*in.stylePack, live, in));
    remember(id, {live.projectId, focusedSongRevision(live), focusedSelectionRevision(live), in.intention, in.operation,
                  in.startBeat, in.endBeat, full});
    return {fitMusicalEnvelope(full), {}};
}

const MusicalOptionStore::Stored* MusicalOptionStore::findFresh(const ProjectState& live, const std::string& id, std::string& error) const {
    const auto found = mResults.find(id);
    if (found == mResults.end() || found->second.projectId != live.projectId) { error = "Musical result '" + id + "' not found for this song."; return nullptr; }
    if (found->second.sourceRevision != focusedSongRevision(live) || found->second.selectionRevision != focusedSelectionRevision(live)) {
        error = "Musical result '" + id + "' is stale: the song or selection changed. Ask for fresh options."; return nullptr;
    }
    return &found->second;
}

namespace {
juce::var findCandidate(const juce::var& full, const std::string& candidateId) {
    if (auto* list = full.getProperty("candidates", {}).getArray())
        for (const auto& c : *list) if (c.getProperty("candidate_id", "").toString().toStdString() == candidateId) return c;
    return {};
}
} // namespace

MusicalOptionsResult MusicalOptionStore::detail(const ProjectState& live, const juce::var& args) const {
    std::string error;
    const auto* stored = findFresh(live, str(args, "result_id"), error);
    if (!stored) return {{}, error};
    const auto candidate = findCandidate(stored->full, str(args, "candidate_id"));
    if (!candidate.isObject()) return {{}, "Option '" + str(args, "candidate_id") + "' is not in that result."};
    const double offset = static_cast<double>(args.getProperty("offset", 0));
    const auto flat = flatEdits(candidate.getProperty("edits", {}));
    const auto* edits = &flat;
    if (!std::isfinite(offset) || offset < 0 || offset != std::floor(offset)) return {{}, "'offset' must be a whole number from 0."};
    auto page = object();
    put(page, "result_id", juce::String(str(args, "result_id"))); put(page, "candidate_id", candidate.getProperty("candidate_id", ""));
    put(page, "offset", static_cast<int>(offset)); put(page, "page_size", kPageSize);
    put(page, "edits_total", edits ? edits->size() : 0);
    juce::Array<juce::var> slice;
    for (int i = static_cast<int>(offset); edits && i < edits->size() && slice.size() < kPageSize; ++i) slice.add(edits->getReference(i));
    put(page, "edits", slice);
    put(page, "checks", candidate.getProperty("checks", {}));
    return {page, {}};
}

MusicalOptionsResult MusicalOptionStore::submit(ProjectState& live, const juce::var& args) {
    std::string error;
    const auto* stored = findFresh(live, str(args, "result_id"), error);
    if (!stored) return {{}, error};
    const auto candidate = findCandidate(stored->full, str(args, "candidate_id"));
    if (!candidate.isObject()) return {{}, "Option '" + str(args, "candidate_id") + "' is not in that result."};
    auto data = object();
    const auto author = str(args, "author");
    put(data, "author", juce::String(author.empty() ? "Tocco musical operations" : author).substring(0, 128));
    put(data, "service_id", juce::String(str(args, "service_id")).substring(0, 128));
    put(data, "source_revision", juce::String(stored->sourceRevision));
    put(data, "selection_revision", juce::String(stored->selectionRevision));
    put(data, "concern", juce::String(stored->intention.empty() ? "Explore musical options" : stored->intention).substring(0, 512));
    put(data, "explanation", (candidate.getProperty("label", "").toString() + " - " + juce::String(stored->operation)
        + ", option " + candidate.getProperty("candidate_id", "").toString() + ". Calculated by Tocco; you decide by ear.").substring(0, 512));
    put(data, "expected_effect", candidate.getProperty("label", "").toString().substring(0, 256));
    put(data, "range_start_beat", stored->startBeat); put(data, "range_end_beat", stored->endBeat);
    put(data, "operations", clone(candidate.getProperty("edits", {})));
    const auto generator = candidate.getProperty("generator", {});
    if (generator.isObject()) {
        put(data, "generator", clone(generator));
        put(data, "explanation", ("Style pack " + generator.getProperty("pack_id", "").toString() + " "
            + generator.getProperty("pack_version", "").toString() + ", option " + candidate.getProperty("candidate_id", "").toString()
            + ": " + candidate.getProperty("label", "").toString() + " Calculated by Tocco; you decide by ear.").substring(0, 512));
    }
    if (!generator.getDynamicObject()) {
        auto origin = object(); put(origin, "operation", juce::String(stored->operation));
        put(origin, "operation_version", 1); put(origin, "catalogue_version", kMusicalOperationCatalogueVersion);
        put(origin, "alternative", candidate.getProperty("candidate_id", "")); put(data, "generator", origin);
    }
    const auto proposal = CollaborationWorkspace::instance().submit(live, data);
    if (!proposal) return {{}, proposal.error};
    auto reply = proposal.data;
    put(reply, "result_id", juce::String(str(args, "result_id"))); put(reply, "candidate_id", candidate.getProperty("candidate_id", ""));
    return {reply, {}};
}

} // namespace MusiqueBox
