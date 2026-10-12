/**
 * PackRecipe.cpp — F55: plays a style pack's recipe on the selected passage.
 *
 * HOW IT WORKS, in plain words:
 *  1. The pack names the part it edits (say "accompaniment" = the song's harmony
 *     track) and the parts it only listens to (say "lead" = the melody). Exactly
 *     one selected track is edited; the others are never touched.
 *  2. Before anything runs, the worst-case note count of every alternative is
 *     worked out from the passage size. Too many refuses before any work.
 *  3. Each alternative's steps run in order, each one a Tocco operation:
 *     voice_chords and reshape_rhythm hand the notes to F54's own voicing and
 *     rhythm operations; strike_pattern, keep_voices, fold_into_register,
 *     stay_below_role and vary_velocity are small, exact transforms defined here.
 *  4. The result is checked against the pack's declared checks (facts such as
 *     "every onset is on the eighth-note grid"). A failed check withholds that
 *     alternative and says why; a result identical to the original is not an
 *     option (metadata-only "success" fails).
 *  5. What reaches review is one `replace_region_notes` edit per region, plus
 *     sentences saying what changed and what stayed fixed, and a record of
 *     exactly which pack, version, seed and choices made it.
 * Nothing here reads files or changes the song.
 */
#include <theory/PackRecipe.h>
#include <theory/MusicalOperationsDetail.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <set>

namespace MusiqueBox {
using namespace OpDetail;

namespace {
constexpr double kEps = 1e-6;

struct RegionSpan { std::string id; double start{0.0}, length{0.0}; };

struct Context {
    const OperationInput& in;
    const StylePack& pack;
    std::map<std::string, std::string> choices;              // parameter -> choice id
    std::string editTrackId, editRole;
    std::vector<RegionSpan> editRegions;
    std::vector<RecipeNote> passage;                          // the edited part, inside the range
    std::map<std::string, std::vector<RecipeNote>> listening; // read-only pack role -> notes
};

std::string trackName(const OperationInput& in, const std::string& id) {
    const auto found = in.trackNames.find(id);
    return found == in.trackNames.end() || found->second.empty() ? id : found->second;
}

/** {"param": id}? Null-safe: JUCE counts a JSON list as isObject() too, with no DynamicObject. */
bool isParamRef(const juce::var& v) { auto* o = v.getDynamicObject(); return o != nullptr && o->hasProperty("param"); }

juce::var resolve(const Context& ctx, const juce::var& v) {
    if (isParamRef(v)) {
        const auto* param = ctx.pack.findParameter(v.getProperty("param", "").toString().toStdString());
        if (!param) return {};
        const auto chosen = ctx.choices.find(param->id);
        const auto* choice = param->find(chosen == ctx.choices.end() ? param->defaultChoice : chosen->second);
        return choice ? choice->value : juce::var();
    }
    return v;
}
juce::var arg(const Context& ctx, const juce::var& args, const char* key) { return resolve(ctx, args.getProperty(key, {})); }
double argNumber(const Context& ctx, const juce::var& args, const char* key, double fallback) {
    const auto v = arg(ctx, args, key);
    return v.isVoid() ? fallback : static_cast<double>(v);
}

bool sameNotes(std::vector<RecipeNote> a, std::vector<RecipeNote> b) {
    if (a.size() != b.size()) return false;
    auto order = [](const RecipeNote& x, const RecipeNote& y) {
        return std::tie(x.start, x.pitch, x.length) < std::tie(y.start, y.pitch, y.length); };
    std::sort(a.begin(), a.end(), order); std::sort(b.begin(), b.end(), order);
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i].pitch != b[i].pitch || std::abs(a[i].start - b[i].start) > kEps || std::abs(a[i].length - b[i].length) > kEps
            || std::abs(a[i].velocity - b[i].velocity) > 1e-4f) return false;
    return true;
}

void sortNotes(std::vector<RecipeNote>& notes) {
    std::stable_sort(notes.begin(), notes.end(), [](const RecipeNote& a, const RecipeNote& b) {
        return std::abs(a.start - b.start) > kEps ? a.start < b.start : a.pitch < b.pitch; });
}

// ---- roles -------------------------------------------------------------------------------

/** A track whose notes stack 3+ at one onset reads as harmony; one with no overlaps as melody. */
std::string inferRole(const OperationInput& in, const std::string& trackId) {
    std::map<long long, int> perOnset;
    std::vector<std::pair<double, double>> spans;
    for (const auto& n : in.notes) if (n.trackId == trackId) {
        ++perOnset[std::llround(n.start * 1e6)];
        spans.push_back({n.start, n.start + n.length});
    }
    for (const auto& [at, count] : perOnset) if (count >= 3) return "harmony";
    std::sort(spans.begin(), spans.end());
    for (size_t i = 1; i < spans.size(); ++i) if (spans[i].first < spans[i - 1].second - kEps) return "";
    return spans.empty() ? "" : "melody";
}

bool mapRoles(Context& ctx, std::vector<std::string>& assumptions, std::string& error) {
    const auto& in = ctx.in;
    std::vector<std::string> tracks;
    auto note = [&tracks](const std::string& id) { if (std::find(tracks.begin(), tracks.end(), id) == tracks.end()) tracks.push_back(id); };
    for (const auto& n : in.notes) note(n.trackId);
    for (const auto& r : in.regions) note(r.trackId);
    const PackRole* edit = nullptr;
    for (const auto& r : ctx.pack.roles) if (r.edits) edit = &r;
    if (!edit) { error = "The pack declares no part to edit."; return false; }
    ctx.editRole = edit->name;
    std::map<std::string, std::string> roleOf;
    for (const auto& t : tracks) {
        const auto given = in.trackRoles.find(t);
        if (given != in.trackRoles.end()) { roleOf[t] = given->second; continue; }
        if (tracks.size() == 1) {
            roleOf[t] = edit->songRoles.front();
            assumptions.push_back("The only selected track, " + trackName(in, t) + ", is the part the pack edits (" + edit->name + ").");
            continue;
        }
        roleOf[t] = inferRole(in, t);
        if (!roleOf[t].empty())
            assumptions.push_back("Track " + trackName(in, t) + " was read as " + roleOf[t]
                + (roleOf[t] == "harmony" ? " (it plays 3 or more notes together)." : " (one note at a time)."));
    }
    std::vector<std::string> editTracks;
    for (const auto& t : tracks)
        if (std::count(edit->songRoles.begin(), edit->songRoles.end(), roleOf[t])) editTracks.push_back(t);
    if (editTracks.size() != 1) {
        error = editTracks.empty()
            ? "No selected track is a " + edit->songRoles.front() + " part for this pack to edit. Select it, or name the parts with track_roles."
            : "This pack edits one " + edit->songRoles.front() + " track, but " + std::to_string(editTracks.size())
              + " selected tracks are " + edit->songRoles.front() + ". Name the parts with track_roles.";
        return false;
    }
    ctx.editTrackId = editTracks.front();
    for (const auto& role : ctx.pack.roles) {
        if (role.edits) continue;
        auto& notes = ctx.listening[role.name];
        for (const auto& n : in.notes)
            if (n.trackId != ctx.editTrackId && std::count(role.songRoles.begin(), role.songRoles.end(), roleOf[n.trackId]))
                notes.push_back({n.pitch, n.start, n.length, n.cents, n.velocity});
        if (role.required && notes.empty()) {
            error = "This pack needs a " + role.name + " part (" + role.songRoles.front() + ") in the selection; none was found.";
            return false;
        }
    }
    return true;
}

bool gatherEditedPart(Context& ctx, std::string& error) {
    const auto& in = ctx.in;
    for (const auto& r : in.regions)
        if (r.trackId == ctx.editTrackId) ctx.editRegions.push_back({r.id, r.start, r.length});
    for (const auto& n : in.notes) {
        if (n.trackId != ctx.editTrackId) continue;
        if (!n.editable) {
            error = "A note on " + trackName(in, n.trackId) + " at " + beatText(n.start)
                  + " runs past the end of the passage or is protected. Select whole bars, or leave that note out.";
            return false;
        }
        if (std::none_of(ctx.editRegions.begin(), ctx.editRegions.end(), [&](const RegionSpan& r) { return r.id == n.regionId; }))
            ctx.editRegions.push_back({n.regionId, n.regionStart, n.regionLength});
        ctx.passage.push_back({n.pitch, n.start, n.length, n.cents, n.velocity});
    }
    if (ctx.editRegions.empty()) { error = "The part this pack edits has no selected MIDI region."; return false; }
    return true;
}

bool readChoices(Context& ctx, std::vector<std::string>& assumptions, std::string& error) {
    for (const auto& [id, choice] : ctx.in.packChoices) {
        const auto* param = ctx.pack.findParameter(id);
        if (!param) { error = "This pack has no parameter '" + id + "'."; return false; }
        if (!param->find(choice)) { error = "Parameter '" + id + "' has no choice '" + choice + "'."; return false; }
        ctx.choices[id] = choice;
    }
    for (const auto& param : ctx.pack.parameters)
        if (!ctx.choices.count(param.id)) {
            ctx.choices[param.id] = param.defaultChoice;
            assumptions.push_back(param.question + ": " + param.find(param.defaultChoice)->label + " (the pack's default).");
        }
    return true;
}

// ---- the cost bound, before anything runs --------------------------------------------------

size_t maxOnsets(const Context& ctx, const juce::var& onsets) {
    if (isParamRef(onsets)) {
        size_t most = 0;
        if (const auto* p = ctx.pack.findParameter(onsets.getProperty("param", "").toString().toStdString()))
            for (const auto& c : p->choices) if (auto* l = c.value.getArray()) most = std::max(most, static_cast<size_t>(l->size()));
        return most;
    }
    const auto* l = onsets.getArray();
    return l ? static_cast<size_t>(l->size()) : 0;
}

size_t worstCase(const Context& ctx, const PackAlternative& alt) {
    std::map<long long, size_t> perOnset;
    for (const auto& n : ctx.passage) ++perOnset[std::llround(n.start * 1e6)];
    size_t widest = 1;
    for (const auto& [at, count] : perOnset) widest = std::max(widest, count);
    // Exactly as many bars as strikePattern's loop visits (it steps from startBeat, one bar at a time).
    const double bars = std::ceil((ctx.in.endBeat - ctx.in.startBeat) / std::max(0.25, ctx.in.beatsPerBar) - kEps);
    std::map<std::string, size_t> memo;
    std::function<size_t(const std::string&, int)> bound = [&](const std::string& id, int depth) -> size_t {
        if (id == "passage" || depth > PackLimits::kMaxSteps) return ctx.passage.size();
        if (memo.count(id)) return memo[id];
        const auto step = std::find_if(alt.steps.begin(), alt.steps.end(), [&](const PackStep& s) { return s.id == id; });
        if (step == alt.steps.end()) return 0;
        size_t inCount = bound(step->input, depth + 1);
        if (step->op == "reshape_rhythm") inCount *= 2;
        if (step->op == "strike_pattern") inCount = maxOnsets(ctx, step->args.getProperty("onsets", {})) * static_cast<size_t>(bars) * widest;
        return memo[id] = inCount;
    };
    return bound(alt.output, 0);
}

// ---- the operations --------------------------------------------------------------------

/** Wraps the recipe's notes as an F54 passage (one synthetic region at beat 0, absolute beats). */
OperationInput subInput(const Context& ctx, const std::vector<RecipeNote>& notes, const char* operation) {
    OperationInput sub;
    sub.operation = operation;
    sub.startBeat = ctx.in.startBeat; sub.endBeat = ctx.in.endBeat;
    sub.seed = ctx.in.seed; sub.maxResults = 3; sub.beatsPerBar = ctx.in.beatsPerBar;
    sub.editCeiling = 4 * PackLimits::kMaxNotes; sub.keepIdentityCandidates = true;
    sub.trackNames[ctx.editTrackId] = trackName(ctx.in, ctx.editTrackId);
    for (size_t i = 0; i < notes.size(); ++i) {
        PassageNote p;
        p.noteId = "n" + std::to_string(i); p.regionId = "recipe"; p.trackId = ctx.editTrackId;
        p.regionStart = 0.0; p.regionLength = ctx.in.endBeat + 64.0;
        p.start = notes[i].start; p.length = notes[i].length; p.pitch = notes[i].pitch;
        p.cents = notes[i].cents; p.velocity = notes[i].velocity;
        sub.notes.push_back(p);
    }
    std::stable_sort(sub.notes.begin(), sub.notes.end(), [](const auto& a, const auto& b) {
        return std::abs(a.start - b.start) > 1e-9 ? a.start < b.start : a.pitch < b.pitch; });
    return sub;
}

/** Applies an F54 candidate's update/delete/add edits to the notes it was computed from. */
std::vector<RecipeNote> applyF54Edits(const OperationInput& sub, const OperationCandidate& c) {
    std::map<std::string, RecipeNote> byId;
    std::vector<std::string> order;
    for (const auto& n : sub.notes) { byId[n.noteId] = {n.pitch, n.start, n.length, n.cents, n.velocity}; order.push_back(n.noteId); }
    std::vector<RecipeNote> added;
    for (const auto& e : c.edits) {
        const auto command = e.getProperty("command_name", "").toString();
        const auto a = e.getProperty("arguments", {});
        const auto id = a.getProperty("note_id", "").toString().toStdString();
        if (command == "update_midi_note" && byId.count(id)) {
            auto& n = byId[id];
            n.pitch = static_cast<int>(a.getProperty("pitch", n.pitch));
            n.start = static_cast<double>(a.getProperty("start_beat", n.start));
            n.length = static_cast<double>(a.getProperty("length_beats", n.length));
            n.velocity = static_cast<float>(static_cast<double>(a.getProperty("velocity", n.velocity)));
        } else if (command == "delete_midi_note") {
            byId.erase(id);
        } else if (command == "add_midi_note") {
            added.push_back({static_cast<int>(a.getProperty("pitch", 60)), static_cast<double>(a.getProperty("start_beat", 0.0)),
                             static_cast<double>(a.getProperty("length_beats", 1.0)), static_cast<double>(a.getProperty("pitch_offset_cents", 0.0)),
                             static_cast<float>(static_cast<double>(a.getProperty("velocity", 0.8)))});
        }
    }
    std::vector<RecipeNote> out;
    for (const auto& id : order) if (byId.count(id)) out.push_back(byId[id]);
    out.insert(out.end(), added.begin(), added.end());
    sortNotes(out);
    return out;
}

std::string f54Reason(const OperationOutcome& outcome) {
    if (!outcome.refusal.empty()) return outcome.refusal;
    return outcome.unsupported.empty() ? std::string("no option was produced") : outcome.unsupported.front();
}

bool runF54(const Context& ctx, const std::vector<RecipeNote>& notes, const char* operation, const std::string& strategy,
            const juce::var& constraints, std::vector<RecipeNote>& out, std::string& error) {
    auto sub = subInput(ctx, notes, operation);
    sub.hardConstraints = constraints;
    const auto outcome = std::string(operation) == "propose_voicings" ? runVoicingOperation(sub) : runRhythmOperation(sub);
    for (const auto& c : outcome.candidates)
        if (c.strategy == strategy) { out = applyF54Edits(sub, c); return true; }
    error = std::string(operation) + " (" + strategy + "): " + f54Reason(outcome);
    return false;
}

bool voiceChords(const Context& ctx, const juce::var& args, const std::vector<RecipeNote>& notes,
                 std::vector<RecipeNote>& out, std::string& error) {
    auto c = object();
    const auto reg = arg(ctx, args, "register");
    if (reg.isObject()) { put(c, "register_low", reg.getProperty("low", 0)); put(c, "register_high", reg.getProperty("high", 127)); }
    const auto move = arg(ctx, args, "max_voice_movement");
    if (!move.isVoid()) put(c, "max_voice_movement", move);
    const auto top = arg(ctx, args, "keep_top_voice");
    if (!top.isVoid()) put(c, "keep_top_voice", top);
    return runF54(ctx, notes, "propose_voicings", arg(ctx, args, "strategy").toString().toStdString(), c, out, error);
}

bool reshapeRhythm(const Context& ctx, const juce::var& args, const std::vector<RecipeNote>& notes,
                   std::vector<RecipeNote>& out, std::string& error) {
    auto c = object();
    put(c, "density", argNumber(ctx, args, "density", 1.0));
    put(c, "pulse_grid", argNumber(ctx, args, "pulse_grid", 0.5));
    put(c, "swing", argNumber(ctx, args, "swing", 0.0));
    return runF54(ctx, notes, "propose_rhythm_variants", arg(ctx, args, "variant").toString().toStdString(), c, out, error);
}

/** Chords = notes sharing an onset; each lasts until the next onset (or the passage end). */
struct Segment { double start{0.0}; std::vector<RecipeNote> chord; };

std::vector<Segment> segments(const std::vector<RecipeNote>& notes) {
    std::vector<Segment> out;
    for (const auto& n : notes) {
        if (out.empty() || std::abs(out.back().start - n.start) > kEps) out.push_back({n.start, {}});
        out.back().chord.push_back(n);
    }
    return out;
}

bool strikePattern(const Context& ctx, const juce::var& args, const std::vector<RecipeNote>& notes,
                   std::vector<RecipeNote>& out, std::string& error) {
    const auto onsets = arg(ctx, args, "onsets");
    const auto* pattern = onsets.getArray();
    if (!pattern || pattern->isEmpty()) { error = "strike_pattern: no onsets."; return false; }
    const double gate = argNumber(ctx, args, "gate", 0.5);
    const double swingAt = argNumber(ctx, args, "swing_position", 0.5);
    const double anticipate = argNumber(ctx, args, "anticipate", 0.0);
    const auto accents = arg(ctx, args, "accents");
    const auto segs = segments(notes);
    if (segs.empty()) { error = "strike_pattern: the part has no notes to play."; return false; }
    const auto& in = ctx.in;
    std::vector<double> times;
    for (double bar = in.startBeat; bar < in.endBeat - kEps; bar += in.beatsPerBar)
        for (const auto& o : *pattern) {
            double at = static_cast<double>(o);
            if (std::abs((at - std::floor(at)) - 0.5) < kEps) at = std::floor(at) + swingAt;   // swung off-beat
            if (bar + at < in.endBeat - kEps) times.push_back(bar + at);
        }
    for (size_t i = 0; i < times.size(); ++i) {
        const double t = times[i];
        const double next = i + 1 < times.size() ? times[i + 1] : in.endBeat;
        size_t s = 0;
        while (s + 1 < segs.size() && segs[s + 1].start <= t + kEps) ++s;
        if (segs[s].start > t + kEps) continue;                        // before the first chord: silence
        if (anticipate > 0.0 && s + 1 < segs.size() && segs[s + 1].start - t <= anticipate + kEps) ++s;
        float velocity = -1.0f;
        if (const auto* list = accents.getArray(); list && !list->isEmpty())
            velocity = static_cast<float>(static_cast<double>(list->getReference(static_cast<int>(i % static_cast<size_t>(list->size())))));
        for (const auto& n : segs[s].chord)
            out.push_back({n.pitch, t, std::max(1.0 / 64.0, (next - t) * gate), n.cents, velocity > 0.0f ? velocity : n.velocity});
    }
    sortNotes(out);
    return true;
}

void keepVoices(const Context& ctx, const juce::var& args, const std::vector<RecipeNote>& notes, std::vector<RecipeNote>& out) {
    const size_t count = static_cast<size_t>(argNumber(ctx, args, "count", 3));
    for (auto seg : segments(notes)) {
        auto& chord = seg.chord;
        std::sort(chord.begin(), chord.end(), [](const auto& a, const auto& b) { return a.pitch < b.pitch; });
        if (chord.size() <= count) { out.insert(out.end(), chord.begin(), chord.end()); continue; }
        // The lowest, then from the top down -- first only notes that add a pitch class not yet
        // kept, so thinning F-C-F-A to three gives F-C-A (the whole triad), never F-F-A.
        std::vector<RecipeNote> kept{chord.front()};
        std::vector<bool> taken(chord.size(), false); taken[0] = true;
        auto keptPc = [&](int pitch) { return std::any_of(kept.begin(), kept.end(), [&](const auto& k) { return k.pitch % 12 == pitch % 12; }); };
        for (size_t i = chord.size() - 1; kept.size() < count && i > 0; --i)
            if (!keptPc(chord[i].pitch)) { kept.push_back(chord[i]); taken[i] = true; }
        for (size_t i = chord.size() - 1; kept.size() < count && i > 0; --i)
            if (!taken[i]) { kept.push_back(chord[i]); taken[i] = true; }
        out.insert(out.end(), kept.begin(), kept.end());
    }
    sortNotes(out);
}

void foldIntoRegister(const Context& ctx, const juce::var& args, const std::vector<RecipeNote>& notes, std::vector<RecipeNote>& out) {
    const auto reg = arg(ctx, args, "register");
    const int low = static_cast<int>(reg.getProperty("low", 0)), high = static_cast<int>(reg.getProperty("high", 127));
    out = notes;
    for (auto& n : out) { while (n.pitch < low) n.pitch += 12; while (n.pitch > high) n.pitch -= 12; }
    sortNotes(out);
}

/** The lowest listening-part pitch sounding at any moment of [start, end); INT_MAX when none. */
int lowestAbove(const std::vector<RecipeNote>& lead, double start, double end) {
    int lowest = std::numeric_limits<int>::max();
    for (const auto& l : lead) if (l.start < end - kEps && l.start + l.length > start + kEps) lowest = std::min(lowest, l.pitch);
    return lowest;
}

bool stayBelowRole(const Context& ctx, const juce::var& args, const std::vector<RecipeNote>& notes,
                   std::vector<RecipeNote>& out, std::string& error) {
    const auto role = arg(ctx, args, "role").toString().toStdString();
    const int gap = static_cast<int>(argNumber(ctx, args, "gap", 1));
    const auto found = ctx.listening.find(role);
    out = notes;
    if (found == ctx.listening.end() || found->second.empty()) return true;   // optional part absent: nothing to stay under
    for (auto& n : out) {
        const int lead = lowestAbove(found->second, n.start, n.start + n.length);
        while (lead != std::numeric_limits<int>::max() && n.pitch > lead - gap) n.pitch -= 12;
        if (n.pitch < 0) { error = "stay_below_role: a note cannot fit below the " + role + " part."; return false; }
    }
    sortNotes(out);
    return true;
}

void varyVelocity(const Context& ctx, const juce::var& args, const std::vector<RecipeNote>& notes, std::vector<RecipeNote>& out) {
    const double amount = argNumber(ctx, args, "amount", 0.0);
    out = notes;
    for (size_t i = 0; i < out.size(); ++i) {
        const auto key = static_cast<uint64_t>(std::llround(out[i].start * 1e4)) * 131ull + static_cast<uint64_t>(out[i].pitch);
        const double u = static_cast<double>(seededOrder(ctx.in.seed, key) >> 11) / 9007199254740992.0;   // [0,1)
        out[i].velocity = static_cast<float>(juce::jlimit(0.05, 1.0, out[i].velocity + amount * (2.0 * u - 1.0)));
    }
}

bool runStep(const Context& ctx, const PackStep& step, const std::vector<RecipeNote>& notes,
             std::vector<RecipeNote>& out, std::string& error) {
    if (step.op == "voice_chords") return voiceChords(ctx, step.args, notes, out, error);
    if (step.op == "reshape_rhythm") return reshapeRhythm(ctx, step.args, notes, out, error);
    if (step.op == "strike_pattern") return strikePattern(ctx, step.args, notes, out, error);
    if (step.op == "keep_voices") { keepVoices(ctx, step.args, notes, out); return true; }
    if (step.op == "fold_into_register") { foldIntoRegister(ctx, step.args, notes, out); return true; }
    if (step.op == "stay_below_role") return stayBelowRole(ctx, step.args, notes, out, error);
    if (step.op == "vary_velocity") { varyVelocity(ctx, step.args, notes, out); return true; }
    error = "'" + step.op + "' is not a Tocco pack operation."; return false;
}

bool runAlternative(const Context& ctx, const PackAlternative& alt, std::vector<RecipeNote>& out, std::string& error) {
    std::map<std::string, std::vector<RecipeNote>> done;
    std::function<bool(const std::string&, std::vector<RecipeNote>&, int)> eval =
        [&](const std::string& id, std::vector<RecipeNote>& result, int depth) -> bool {
        if (id == "passage") { result = ctx.passage; return true; }
        if (depth > PackLimits::kMaxSteps) { error = "The recipe is deeper than 12 steps (a cycle?)."; return false; }
        if (done.count(id)) { result = done[id]; return true; }
        const auto step = std::find_if(alt.steps.begin(), alt.steps.end(), [&](const PackStep& s) { return s.id == id; });
        if (step == alt.steps.end()) { error = "The recipe names a missing step '" + id + "'."; return false; }
        std::vector<RecipeNote> input;
        if (!eval(step->input, input, depth + 1)) return false;
        std::vector<RecipeNote> produced;
        if (!runStep(ctx, *step, input, produced, error)) { error = "step '" + step->id + "': " + error; return false; }
        done[id] = produced; result = std::move(produced);
        return true;
    };
    return eval(alt.output, out, 0);
}

/** Keeps notes inside the passage and inside a region of the edited track; shortens what overhangs. */
int confine(const Context& ctx, std::vector<RecipeNote>& notes) {
    int dropped = 0;
    std::vector<RecipeNote> kept;
    for (auto n : notes) {
        const auto r = std::find_if(ctx.editRegions.begin(), ctx.editRegions.end(), [&](const RegionSpan& s) {
            return n.start >= s.start - kEps && n.start < s.start + s.length - kEps; });
        if (r == ctx.editRegions.end() || n.start < ctx.in.startBeat - kEps || n.start >= ctx.in.endBeat - kEps
            || n.pitch < 0 || n.pitch > 127) { ++dropped; continue; }
        n.length = std::min(n.length, std::min(ctx.in.endBeat, r->start + r->length) - n.start);
        if (n.length <= kEps) { ++dropped; continue; }
        kept.push_back(n);
    }
    notes = std::move(kept);
    sortNotes(notes);
    return dropped;
}

// ---- facts and checks ------------------------------------------------------------------

std::vector<double> onsetTimes(const std::vector<RecipeNote>& notes) {
    std::vector<double> t;
    for (const auto& n : notes) if (t.empty() || std::abs(t.back() - n.start) > kEps) t.push_back(n.start);
    return t;
}

juce::var checkResult(const char* name, bool passed, const std::string& detail) {
    auto v = object(); put(v, "check", name); put(v, "passed", passed); put(v, "detail", juce::String(detail)); return v;
}

juce::var runCheck(const Context& ctx, const juce::var& c, const std::vector<RecipeNote>& notes) {
    const auto name = c.getProperty("check", "").toString().toStdString();
    const auto& in = ctx.in;
    if (name == "onsets_on_grid") {
        const double grid = argNumber(ctx, c, "grid", 0.5), swingAt = argNumber(ctx, c, "swing_position", 0.5);
        for (double t : onsetTimes(notes)) {
            double rel = t - in.startBeat;
            if (std::abs((rel - std::floor(rel + kEps)) - swingAt) < kEps) rel = std::floor(rel + kEps) + 0.5;
            const double steps = rel / grid;
            if (std::abs(steps - std::round(steps)) > 1e-4)
                return checkResult("onsets_on_grid", false, "onset at " + beatText(t) + " is off the declared grid");
        }
        return checkResult("onsets_on_grid", true, "every onset on the " + juce::String(grid).toStdString() + "-beat grid"
            + (std::abs(swingAt - 0.5) > kEps ? " (off-beats swung to " + juce::String(swingAt, 3).toStdString() + ")" : ""));
    }
    if (name == "register_within") {
        const auto reg = arg(ctx, c, "register");
        const int low = static_cast<int>(reg.getProperty("low", 0)), high = static_cast<int>(reg.getProperty("high", 127));
        for (const auto& n : notes) if (n.pitch < low || n.pitch > high)
            return checkResult("register_within", false, pitchName(n.pitch) + " at " + beatText(n.start) + " is outside " + pitchName(low) + "-" + pitchName(high));
        return checkResult("register_within", true, "every note between " + pitchName(low) + " and " + pitchName(high));
    }
    if (name == "stay_below_role") {
        const auto role = arg(ctx, c, "role").toString().toStdString();
        const auto found = ctx.listening.find(role);
        if (found == ctx.listening.end() || found->second.empty()) return checkResult("stay_below_role", true, "no " + role + " part selected");
        for (const auto& n : notes) {
            const int lead = lowestAbove(found->second, n.start, n.start + n.length);
            if (lead != std::numeric_limits<int>::max() && n.pitch >= lead)
                return checkResult("stay_below_role", false, pitchName(n.pitch) + " at " + beatText(n.start) + " is not below the " + role);
        }
        return checkResult("stay_below_role", true, "every note sits below the " + role + " part");
    }
    if (name == "max_notes_per_onset") {
        const size_t most = static_cast<size_t>(argNumber(ctx, c, "count", 8));
        for (const auto& s : segments(notes)) if (s.chord.size() > most)
            return checkResult("max_notes_per_onset", false, std::to_string(s.chord.size()) + " notes at " + beatText(s.start));
        return checkResult("max_notes_per_onset", true, "at most " + std::to_string(most) + " notes at once");
    }
    if (name == "onsets_per_bar_between") {
        const int lo = static_cast<int>(argNumber(ctx, c, "min", 0)), hi = static_cast<int>(argNumber(ctx, c, "max", 32));
        const auto times = onsetTimes(notes);
        for (double bar = in.startBeat; bar < in.endBeat - kEps; bar += in.beatsPerBar) {
            const auto count = std::count_if(times.begin(), times.end(), [&](double t) { return t >= bar - kEps && t < bar + in.beatsPerBar - kEps; });
            if (count < lo || count > hi)
                return checkResult("onsets_per_bar_between", false, std::to_string(count) + " onsets in the bar at " + beatText(bar));
        }
        return checkResult("onsets_per_bar_between", true, "every bar has " + std::to_string(lo) + " to " + std::to_string(hi) + " onsets");
    }
    return checkResult(name.c_str(), false, "unknown check");
}

juce::var facts(const Context& ctx, const std::vector<RecipeNote>& before, const std::vector<RecipeNote>& after) {
    auto v = object();
    put(v, "notes_before", static_cast<int>(before.size()));
    put(v, "notes_after", static_cast<int>(after.size()));
    const auto times = onsetTimes(after);
    put(v, "onset_count_before", static_cast<int>(onsetTimes(before).size()));
    put(v, "onset_count_after", static_cast<int>(times.size()));
    juce::Array<juce::var> first;
    for (double t : times) if (t < ctx.in.startBeat + ctx.in.beatsPerBar - kEps) first.add(t - ctx.in.startBeat);
    put(v, "first_bar_onsets", first);
    int lo = 127, hi = 0; double pitchSum = 0, lengthSum = 0; float vlo = 1.0f, vhi = 0.0f;
    size_t widest = 0;
    for (const auto& s : segments(after)) widest = std::max(widest, s.chord.size());
    for (const auto& n : after) {
        lo = std::min(lo, n.pitch); hi = std::max(hi, n.pitch); pitchSum += n.pitch; lengthSum += n.length;
        vlo = std::min(vlo, n.velocity); vhi = std::max(vhi, n.velocity);
    }
    if (!after.empty()) {
        put(v, "register_low_observed", lo); put(v, "register_high_observed", hi);
        put(v, "mean_pitch", pitchSum / static_cast<double>(after.size()));
        put(v, "mean_length_beats", lengthSum / static_cast<double>(after.size()));
        put(v, "velocity_low", static_cast<double>(vlo)); put(v, "velocity_high", static_cast<double>(vhi));
    }
    put(v, "max_notes_per_onset", static_cast<int>(widest));
    put(v, "listening_parts_untouched", true);
    return v;
}

// ---- the review edit ---------------------------------------------------------------------

juce::Array<juce::var> replaceEdits(const Context& ctx, const std::vector<RecipeNote>& after) {
    juce::Array<juce::var> edits;
    for (const auto& r : ctx.editRegions) {
        const double lo = std::max(ctx.in.startBeat, r.start), hi = std::min(ctx.in.endBeat, r.start + r.length);
        if (hi <= lo + kEps) continue;
        auto args = object();
        put(args, "region_id", juce::String(r.id));
        put(args, "range_start_beat", lo); put(args, "range_end_beat", hi);
        juce::Array<juce::var> notes;
        for (const auto& n : after) {
            if (n.start < lo - kEps || n.start >= hi - kEps) continue;
            auto note = object();
            put(note, "pitch", n.pitch); put(note, "start_beat", n.start - r.start);
            put(note, "length_beats", n.length); put(note, "velocity", static_cast<double>(n.velocity));
            if (std::abs(n.cents) > 1e-9) put(note, "pitch_offset_cents", n.cents);
            notes.add(note);
        }
        put(args, "notes", notes);
        auto op = object();
        put(op, "command_name", "replace_region_notes"); put(op, "arguments", args);
        edits.add(op);
    }
    return edits;
}

std::string registerWords(const std::vector<RecipeNote>& notes) {
    if (notes.empty()) return "no notes";
    int lo = 127, hi = 0;
    for (const auto& n : notes) { lo = std::min(lo, n.pitch); hi = std::max(hi, n.pitch); }
    return pitchName(lo) + " to " + pitchName(hi);
}

std::string onsetWords(const juce::var& list) {
    std::string out;
    if (auto* a = list.getArray()) for (const auto& t : *a)
        out += (out.empty() ? "" : ", ") + juce::String(static_cast<double>(t), 3).trimCharactersAtEnd("0").trimCharactersAtEnd(".").toStdString();
    return out.empty() ? "none" : out;
}

juce::var generatorRecord(const Context& ctx, const PackAlternative& alt) {
    auto g = object();
    put(g, "kind", "style_pack");
    put(g, "pack_id", juce::String(ctx.pack.id)); put(g, "pack_version", juce::String(ctx.pack.version));
    put(g, "pack_sha256", juce::String(ctx.pack.contentSha256));
    put(g, "alternative", juce::String(alt.id)); put(g, "alternative_label", juce::String(alt.label).substring(0, 120));
    put(g, "operation_api", kPackOperationApi); put(g, "operation_vocabulary", kPackOperationVocabulary);
    put(g, "catalogue_version", kMusicalOperationCatalogueVersion);
    put(g, "seed", static_cast<juce::int64>(ctx.in.seed));
    auto params = object();
    for (const auto& [id, choice] : ctx.choices) put(params, id.c_str(), juce::String(choice));
    put(g, "parameters", params);
    return g;
}

OperationCandidate buildCandidate(const Context& ctx, const PackAlternative& alt, const std::vector<RecipeNote>& after,
                                  const juce::Array<juce::var>& checkResults) {
    OperationCandidate c;
    c.id = alt.id; c.label = alt.label; c.strategy = "style_pack:" + ctx.pack.id + "/" + alt.id;
    c.edits = replaceEdits(ctx, after);
    const auto name = trackName(ctx.in, ctx.editTrackId);
    auto fact = facts(ctx, ctx.passage, after);
    c.changed.push_back(name + ": " + std::to_string(ctx.passage.size()) + " notes from " + beatText(ctx.in.startBeat) + " to "
        + beatText(ctx.in.endBeat) + " replaced by " + std::to_string(after.size()) + " notes.");
    c.changed.push_back("Chords play " + fact.getProperty("onset_count_after", 0).toString().toStdString() + " times (before: "
        + fact.getProperty("onset_count_before", 0).toString().toStdString() + "); first bar at beats "
        + onsetWords(fact.getProperty("first_bar_onsets", {})) + ".");
    c.changed.push_back("Notes now run " + registerWords(after) + " (before: " + registerWords(ctx.passage) + "), up to "
        + fact.getProperty("max_notes_per_onset", 0).toString().toStdString() + " at once.");
    for (const auto& [role, notes] : ctx.listening)
        c.fixed.push_back("The " + role + " part (" + std::to_string(notes.size()) + " notes) is not changed.");
    c.fixed.push_back("Nothing outside " + beatText(ctx.in.startBeat) + " to " + beatText(ctx.in.endBeat) + " changes.");
    put(fact, "declared_checks", checkResults);
    c.checks = fact;
    c.descriptors = alt.differences;
    c.generator = generatorRecord(ctx, alt);
    return c;
}

bool sameMeter(const OperationInput& in, const StylePack& pack) {
    return in.meterNumerator == pack.meterNumerator && in.meterDenominator == pack.meterDenominator;
}
} // namespace

OperationOutcome runStylePackOperation(const OperationInput& in) {
    OperationOutcome out;
    if (!in.stylePack) { out.refusal = "Name an installed style pack (hard_constraints.pack_id)."; return out; }
    const auto& pack = *in.stylePack;
    if (pack.apiMin > kPackOperationApi || pack.apiBelow <= kPackOperationApi) {
        out.refusal = "Pack '" + pack.id + "' was written for operation API " + std::to_string(pack.apiMin) + " up to (not including) "
            + std::to_string(pack.apiBelow) + "; this Tocco provides " + std::to_string(kPackOperationApi) + "."; return out;
    }
    if (!sameMeter(in, pack)) {
        out.refusal = "Pack '" + pack.name + "' is written for " + std::to_string(pack.meterNumerator) + "/" + std::to_string(pack.meterDenominator)
            + "; the passage is in " + std::to_string(in.meterNumerator) + "/" + std::to_string(in.meterDenominator) + "."; return out;
    }
    if (in.endBeat - in.startBeat > pack.maxRangeBeats + kEps) {
        out.refusal = "Pack '" + pack.name + "' works on at most " + juce::String(pack.maxRangeBeats).toStdString()
            + " beats at a time; select fewer bars."; return out;
    }
    Context ctx{in, pack, {}, {}, {}, {}, {}, {}};
    if (!readChoices(ctx, out.assumptions, out.refusal) || !mapRoles(ctx, out.assumptions, out.refusal)
        || !gatherEditedPart(ctx, out.refusal)) return out;
    out.requirements = {"pack meter " + std::to_string(pack.meterNumerator) + "/" + std::to_string(pack.meterDenominator),
                        "one edited part (" + ctx.editRole + ")", "at most " + std::to_string(pack.maxNotes) + " notes",
                        "every declared check passes"};
    for (const auto& alt : pack.alternatives) {
        if (static_cast<int>(out.candidates.size()) >= in.maxResults) break;
        const size_t bound = worstCase(ctx, alt);
        if (bound > static_cast<size_t>(pack.maxNotes)) {
            out.unsupported.push_back("Option " + alt.id + " could make up to " + std::to_string(bound) + " notes here; the pack allows "
                + std::to_string(pack.maxNotes) + ". Select fewer bars. (Checked before running.)");
            continue;
        }
        std::vector<RecipeNote> after; std::string error;
        if (!runAlternative(ctx, alt, after, error)) { out.unsupported.push_back("Option " + alt.id + " not made: " + error); continue; }
        const int dropped = confine(ctx, after);
        if (dropped > 0) out.assumptions.push_back("Option " + alt.id + ": " + std::to_string(dropped) + " notes fell outside the selected regions or range and were left out.");
        if (after.size() > static_cast<size_t>(pack.maxNotes)) {
            out.unsupported.push_back("Option " + alt.id + " made " + std::to_string(after.size()) + " notes; the pack allows "
                + std::to_string(pack.maxNotes) + ". Not offered."); continue;
        }
        if (sameNotes(after, ctx.passage)) { out.unsupported.push_back("Option " + alt.id + " made no musical change on this passage; not offered."); continue; }
        juce::Array<juce::var> results; std::string failed;
        for (const auto& check : alt.checks) {
            auto r = runCheck(ctx, check, after);
            if (!static_cast<bool>(r.getProperty("passed", false)) && failed.empty()) failed = r.getProperty("detail", "").toString().toStdString();
            results.add(r);
        }
        if (!failed.empty()) { out.unsupported.push_back("Option " + alt.id + " withheld: its own check failed (" + failed + ")."); continue; }
        out.candidates.push_back(buildCandidate(ctx, alt, after, results));
    }
    if (out.candidates.empty())
        out.refusal = "The pack produced no option for this passage." + (out.unsupported.empty() ? std::string() : " " + out.unsupported.front());
    return out;
}

std::string recipeNotesSha256(const std::vector<RecipeNote>& notes) {
    std::vector<std::string> lines;
    for (const auto& n : notes)
        lines.push_back(std::to_string(n.pitch) + "@" + juce::String(n.start, 6).toStdString() + "+" + juce::String(n.length, 6).toStdString()
                        + ":" + juce::String(static_cast<double>(n.velocity), 4).toStdString());
    std::sort(lines.begin(), lines.end());
    std::string text; for (const auto& l : lines) text += l + "\n";
    return sha256Hex(text.data(), text.size());
}

std::vector<RecipeNote> notesFromReplaceEdits(const juce::Array<juce::var>& edits, const OperationInput& in) {
    std::vector<RecipeNote> out;
    for (const auto& e : edits) {
        const auto a = e.getProperty("arguments", {});
        const auto regionId = a.getProperty("region_id", "").toString().toStdString();
        double base = 0.0;
        for (const auto& r : in.regions) if (r.id == regionId) base = r.start;
        for (const auto& n : in.notes) if (n.regionId == regionId) base = n.regionStart;
        if (const auto* list = a.getProperty("notes", {}).getArray())
            for (const auto& n : *list)
                out.push_back({static_cast<int>(n.getProperty("pitch", 60)), base + static_cast<double>(n.getProperty("start_beat", 0.0)),
                               static_cast<double>(n.getProperty("length_beats", 1.0)), static_cast<double>(n.getProperty("pitch_offset_cents", 0.0)),
                               static_cast<float>(static_cast<double>(n.getProperty("velocity", 0.8)))});
    }
    sortNotes(out);
    return out;
}

bool demonstrationInput(const StylePack& pack, OperationInput& in, std::string& error) {
    const auto& demo = pack.demoInput;
    const double bars = static_cast<double>(demo.getProperty("bars", 0));
    const double bar = pack.meterNumerator * 4.0 / pack.meterDenominator;
    if (!std::isfinite(bars) || bars < 1 || bars > 32 || bars != std::floor(bars)) { error = "demonstration input: 'bars' must be a whole number 1..32."; return false; }
    in.operation = "apply_style_pack";
    in.startBeat = 0.0; in.endBeat = bars * bar;
    in.beatsPerBar = bar; in.meterNumerator = pack.meterNumerator; in.meterDenominator = pack.meterDenominator;
    in.seed = pack.seed; in.maxResults = 3; in.stylePack = &pack;
    auto* parts = demo.getProperty("parts", {}).getDynamicObject();
    if (!parts) { error = "demonstration input: 'parts' must map role names to note lists."; return false; }
    int counter = 0;
    for (const auto& prop : parts->getProperties()) {
        const auto role = prop.name.toString().toStdString();
        const auto* r = pack.findRole(role);
        if (!r) { error = "demonstration input: '" + role + "' is not one of the pack's roles."; return false; }
        const std::string track = "demo_" + role, region = track + "_region";
        in.trackNames[track] = "Demo " + role; in.trackRoles[track] = r->songRoles.front(); in.trackCanPlayCents[track] = true;
        in.regions.push_back({region, track, 0.0, in.endBeat});
        const auto* notes = prop.value.getArray();
        if (!notes || notes->size() > PackLimits::kMaxNotes) { error = "demonstration input: part '" + role + "' must be a list of at most 512 notes."; return false; }
        for (const auto& n : *notes) {
            PassageNote p;
            p.noteId = "demo_" + std::to_string(counter++); p.trackId = track; p.regionId = region;
            p.regionStart = 0.0; p.regionLength = in.endBeat;
            p.pitch = static_cast<int>(n.getProperty("pitch", -1)); p.start = static_cast<double>(n.getProperty("start", -1.0));
            p.length = static_cast<double>(n.getProperty("length", 0.0)); p.velocity = static_cast<float>(static_cast<double>(n.getProperty("velocity", 0.8)));
            if (p.pitch < 0 || p.pitch > 127 || !std::isfinite(p.start) || p.start < 0 || !(p.length > 0) || p.start + p.length > in.endBeat + kEps) {
                error = "demonstration input: a note in '" + role + "' has a pitch, start or length outside the demonstration."; return false;
            }
            in.notes.push_back(p);
        }
    }
    std::stable_sort(in.notes.begin(), in.notes.end(), [](const auto& a, const auto& b) {
        return std::abs(a.start - b.start) > 1e-9 ? a.start < b.start : a.pitch < b.pitch; });
    return true;
}

PackDemoRun runPackDemonstration(const StylePack& pack) {
    PackDemoRun run;
    OperationInput in; std::string error;
    if (!demonstrationInput(pack, in, error)) { run.problems.push_back(error); return run; }
    const auto outcome = runStylePackOperation(in);
    for (const auto& alt : pack.alternatives) {
        PackDemoAlternative row; row.alternativeId = alt.id;
        const auto c = std::find_if(outcome.candidates.begin(), outcome.candidates.end(), [&](const auto& x) { return x.id == alt.id; });
        if (c == outcome.candidates.end()) {
            row.error = outcome.refusal.empty() ? "not produced" : outcome.refusal;
            for (const auto& u : outcome.unsupported) if (u.rfind("Option " + alt.id + " ", 0) == 0) row.error = u;
            run.problems.push_back("demonstration: option " + alt.id + " was not produced on the pack's own input (" + row.error + ").");
        } else {
            row.result = notesFromReplaceEdits(c->edits, in);
            row.notes = static_cast<int>(row.result.size());
            row.notesSha256 = recipeNotesSha256(row.result);
            const auto want = pack.demoExpected.getProperty(juce::Identifier(alt.id), {});
            const int wantNotes = static_cast<int>(want.getProperty("notes", -1));
            const auto wantSha = want.getProperty("notes_sha256", "").toString().toStdString();
            if (!want.isObject()) run.problems.push_back("demonstration.expected: has no entry for option " + alt.id + ".");
            else if (wantNotes != row.notes || wantSha != row.notesSha256)
                run.problems.push_back("demonstration: option " + alt.id + " made " + std::to_string(row.notes) + " notes (sha256 " + row.notesSha256
                    + "); the expected file says " + std::to_string(wantNotes) + " (sha256 " + wantSha + ").");
        }
        run.alternatives.push_back(row);
    }
    return run;
}

} // namespace MusiqueBox
