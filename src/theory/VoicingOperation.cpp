/**
 * VoicingOperation.cpp — F54 family 1: two or three re-voicings of the chords
 * in the selected passage, under the caller's register and voice-leading limits.
 *
 * HOW IT WORKS, in plain words:
 *  - Notes that start together (3 or more) are one chord. Its pitch classes are
 *    the harmony, unless the caller supplies chord symbols.
 *  - Every way of placing that many voices on those pitch classes inside the
 *    register is listed (bounded), then filtered by a declared strategy:
 *      close_position  — the whole chord fits inside one octave;
 *      open_position   — wider than an octave and a minor third, no two voices
 *                        closer than a minor third;
 *      register_shift  — the chord's average pitch moves at least 5 semitones.
 *  - For each strategy, the chain of voicings with the least total voice
 *    movement is chosen (a shortest path), starting from the original first chord.
 *  - An option identical to the original, or to an earlier option, is dropped and
 *    the drop is reported. Nothing is scored as better.
 */
#include <theory/MusicalOperations.h>
#include <theory/MusicalOperationsDetail.h>
#include <theory/MusicTheory.h>
#include <algorithm>
#include <limits>
#include <numeric>
#include <set>

namespace MusiqueBox {
using namespace OpDetail;

namespace {
using Voicing = std::vector<int>;
constexpr size_t kMaxVoicingsPerChord = 600;
constexpr int kMaxVoices = 6;

struct ChordGroup {
    double start{0.0};
    std::vector<const PassageNote*> notes;   // sorted by pitch, then id
    Voicing original;                        // sorted original pitches
    std::vector<int> pcs;                    // target pitch classes (sorted, unique)
    std::vector<int> mustContain;            // pitches of preserved notes
    int bassPc{-1}, topPitch{-1};
    std::string symbol;
    bool fixedInPlace{false};                // left exactly as it is
    std::vector<Voicing> states;
};

struct VoicingLimits {
    int low{0}, high{127}, maxMove{-1};
    bool keepBass{true}, keepTop{false};
};

int pitchClass(int p) { return ((p % 12) + 12) % 12; }

std::vector<int> uniquePcs(const Voicing& pitches) {
    std::set<int> pcs; for (int p : pitches) pcs.insert(pitchClass(p));
    return {pcs.begin(), pcs.end()};
}

bool readBool(const juce::var& from, const char* key, bool fallback, bool& out, std::string& error) {
    out = fallback;
    if (!has(from, key)) return true;
    const auto v = from.getProperty(key, {});
    if (!v.isBool()) { error = std::string("'") + key + "' must be true or false."; return false; }
    out = static_cast<bool>(v); return true;
}

/** Reads register and movement limits; defaults are stated as assumptions, never hidden. */
bool readLimits(const OperationInput& in, VoicingLimits& lim, OperationOutcome& out) {
    int lo = 127, hi = 0;
    for (const auto& n : in.notes) if (n.editable) { lo = std::min(lo, n.pitch); hi = std::max(hi, n.pitch); }
    lim.low = std::max(0, lo - 7); lim.high = std::min(127, hi + 7);
    const auto& c = in.hardConstraints;
    if (!has(c, "register_low") || !has(c, "register_high"))
        out.assumptions.push_back("Register not declared; used " + pitchName(lim.low) + " to "
            + pitchName(lim.high) + " (the passage's own range widened by 7 semitones each way).");
    if (!readOptionalWhole(c, "register_low", lim.low, 0, 127, out.refusal)
        || !readOptionalWhole(c, "register_high", lim.high, 0, 127, out.refusal)
        || !readOptionalWhole(c, "max_voice_movement", lim.maxMove, 0, 24, out.refusal)
        || !readBool(c, "keep_bass_pitch_class", true, lim.keepBass, out.refusal)
        || !readBool(c, "keep_top_voice", false, lim.keepTop, out.refusal)) return false;
    const bool declared = has(c, "register_low") || has(c, "register_high");
    if (!declared && lim.high - lim.low > 48) {
        // R33 #7: the AI gave no register, so the refusal must name the passage, not the AI's input.
        out.refusal = "The passage itself spans " + pitchName(lo) + " to " + pitchName(hi) + ", wider than the 48 semitones "
            "a voicing works within. Give register_low and register_high (e.g. 40 and 76), or select fewer tracks."; return false;
    }
    if (lim.high <= lim.low || lim.high - lim.low > 48) {
        out.refusal = "Lowest and highest note are note numbers (60 = middle C): the highest must be above the lowest, at most 48 apart. Try 40 and 76, or leave both blank."; return false;
    }
    return true;
}

/** Groups notes that start together; groups of fewer than 3 notes stay as they are. */
std::vector<ChordGroup> buildGroups(const OperationInput& in) {
    std::map<long long, ChordGroup> byStart;
    for (const auto& n : in.notes) {
        if (!n.editable) continue;
        auto& g = byStart[std::llround(n.start * 1000.0)];
        g.start = n.start; g.notes.push_back(&n);
    }
    std::vector<ChordGroup> groups;
    for (auto& [key, g] : byStart) {
        std::sort(g.notes.begin(), g.notes.end(), [](auto* a, auto* b) {
            return a->pitch != b->pitch ? a->pitch < b->pitch : a->noteId < b->noteId; });
        for (auto* n : g.notes) { g.original.push_back(n->pitch); if (n->preserved) g.mustContain.push_back(n->pitch); }
        g.fixedInPlace = g.notes.size() < 3;
        groups.push_back(std::move(g));
    }
    return groups;
}

/** Parses "C", "F#m7", "Bbmaj7" against the chord table. Returns false when unknown. */
bool parseChordSymbol(const std::string& symbol, int& root, std::vector<int>& pcs) {
    if (symbol.empty() || symbol[0] < 'A' || symbol[0] > 'G') return false;
    size_t cut = (symbol.size() > 1 && (symbol[1] == '#' || symbol[1] == 'b')) ? 2 : 1;
    std::string letter = symbol.substr(0, cut);
    if (cut == 2 && symbol[1] == 'b') letter = std::string(1, symbol[0]) + "B";
    root = noteNameToPitchClass(letter);
    const auto suffix = symbol.substr(cut);
    for (const auto& chord : getLoadedChords())
        if (chord.suffix == suffix) {
            pcs.clear();
            for (int iv : chord.intervals) pcs.push_back((root + iv) % 12);
            std::sort(pcs.begin(), pcs.end());
            return true;
        }
    return false;
}

/** Root pitch class of a detected chord name such as "Am" or "C#7"; -1 when none. */
int rootOfDetected(const Voicing& pitches) {
    const auto name = detectChord(pitches);
    if (name.empty()) return -1;
    std::string letter = name.substr(0, (name.size() > 1 && name[1] == '#') ? 2 : 1);
    return noteNameToPitchClass(letter);
}

/** Sets each chord's target pitch classes from supplied symbols, or from its own notes. */
bool applyHarmony(std::vector<ChordGroup>& groups, const VoicingLimits& lim,
                  const OperationInput& in, OperationOutcome& out) {
    std::vector<ChordGroup*> chords;
    for (auto& g : groups) if (!g.fixedInPlace) chords.push_back(&g);
    const auto* supplied = in.hardConstraints.getProperty("harmony", {}).getArray();
    if (has(in.hardConstraints, "harmony") && (!supplied || supplied->size() != static_cast<int>(chords.size()))) {
        out.refusal = "'harmony' must list one chord symbol for each of the passage's "
            + std::to_string(chords.size()) + " chords."; return false;
    }
    if (!supplied) out.assumptions.push_back("Harmony read from the selected notes' own pitch classes.");
    for (size_t i = 0; i < chords.size(); ++i) {
        auto& g = *chords[i];
        int root = rootOfDetected(g.original);
        g.pcs = uniquePcs(g.original);
        if (supplied) {
            g.symbol = supplied->getReference(static_cast<int>(i)).toString().toStdString();
            if (!parseChordSymbol(g.symbol, root, g.pcs)) {
                out.refusal = "Chord symbol '" + g.symbol + "' is not in the chord table."; return false;
            }
        } else if (root >= 0) g.symbol = detectChord(g.original);
        const int bass = pitchClass(g.original.front());
        g.bassPc = !lim.keepBass ? -1 : (std::count(g.pcs.begin(), g.pcs.end(), bass) ? bass : root);
        g.topPitch = lim.keepTop ? g.original.back() : -1;
    }
    return true;
}

/** True when a full voicing satisfies the chord's own rules (coverage, bass, top, preserved). */
bool fitsChord(const ChordGroup& g, const Voicing& v) {
    if (uniquePcs(v) != g.pcs && v.size() >= g.pcs.size()) return false;
    if (g.bassPc >= 0 && pitchClass(v.front()) != g.bassPc) return false;
    if (g.topPitch >= 0 && v.back() != g.topPitch) return false;
    for (int p : g.mustContain) if (!std::count(v.begin(), v.end(), p)) return false;
    return true;
}

void enumerate(const ChordGroup& g, const std::vector<int>& allowed, size_t from,
               Voicing& current, std::vector<Voicing>& out) {
    if (out.size() > 20000) return;           // bounded: a register this crowded is refused below
    if (current.size() == g.original.size()) { if (fitsChord(g, current)) out.push_back(current); return; }
    for (size_t i = from; i < allowed.size(); ++i) {
        current.push_back(allowed[i]);
        enumerate(g, allowed, i + 1, current, out);
        current.pop_back();
    }
}

/** Per-voice moves from a to b: rank by rank when sizes match, else each voice to its nearest. */
std::vector<int> voiceMoves(const Voicing& a, const Voicing& b) {
    std::vector<int> moves;
    for (size_t i = 0; i < b.size(); ++i) {
        if (a.size() == b.size()) { moves.push_back(std::abs(b[i] - a[i])); continue; }
        int best = 128;
        for (int p : a) best = std::min(best, std::abs(b[i] - p));
        moves.push_back(best);
    }
    return moves;
}

int movement(const Voicing& a, const Voicing& b) {
    const auto m = voiceMoves(a, b);
    return std::accumulate(m.begin(), m.end(), 0);
}

/** Lists the chord's legal voicings, keeping the nearest to the original when there are many. */
bool listVoicings(ChordGroup& g, const VoicingLimits& lim, OperationOutcome& out) {
    if (g.fixedInPlace) { g.states = {g.original}; return true; }
    if (g.original.size() > static_cast<size_t>(kMaxVoices) || g.original.size() < g.pcs.size()) {
        out.unsupported.push_back("Chord at " + beatText(g.start) + " has " + std::to_string(g.original.size())
            + " notes for " + std::to_string(g.pcs.size()) + " pitch classes; it was left as it is.");
        g.fixedInPlace = true; g.states = {g.original}; return true;
    }
    std::vector<int> allowed;
    for (int p = lim.low; p <= lim.high; ++p) if (std::count(g.pcs.begin(), g.pcs.end(), pitchClass(p))) allowed.push_back(p);
    Voicing current;
    enumerate(g, allowed, 0, current, g.states);
    if (g.states.size() > 20000) { out.refusal = "The register is too wide for chords this large; narrow it."; return false; }
    std::stable_sort(g.states.begin(), g.states.end(), [&](const Voicing& a, const Voicing& b) {
        return movement(g.original, a) < movement(g.original, b); });
    if (g.states.size() > kMaxVoicingsPerChord) g.states.resize(kMaxVoicingsPerChord);
    if (g.states.empty()) {
        // F75 blind-author finding: name the limits, or an author cannot tell which one to change.
        out.refusal = "No voicing of the chord at " + beatText(g.start) + " fits the declared limits: register "
            + pitchName(lim.low, 0.0) + " to " + pitchName(lim.high, 0.0)
            + (lim.keepBass ? ", the lowest voice keeps the chord's bass pitch class (keep_bass_pitch_class, default true)" : "")
            + (lim.keepTop ? ", the top voice stays fixed (keep_top_voice)" : "")
            + (lim.maxMove >= 0 ? ", each voice moves at most " + std::to_string(lim.maxMove) + " semitones" : "")
            + ". Widen the register or relax one of these.";
        return false;
    }
    return true;
}

double meanPitch(const Voicing& v) { return std::accumulate(v.begin(), v.end(), 0.0) / static_cast<double>(v.size()); }

/** The declared strategy filters. Each is a geometric fact about one voicing, not a taste. */
bool strategyAllows(const std::string& strategy, const ChordGroup& g, const Voicing& v) {
    if (g.fixedInPlace) return true;
    const int span = v.back() - v.front();
    if (strategy == "close_position") return span <= 12;
    if (strategy == "open_position") {
        for (size_t i = 1; i < v.size(); ++i) if (v[i] - v[i - 1] < 3) return false;
        return span >= 15;
    }
    return std::abs(meanPitch(v) - meanPitch(g.original)) >= 5.0;   // register_shift
}

bool moveAllowed(const Voicing& a, const Voicing& b, int maxMove) {
    if (maxMove < 0) return true;
    for (int m : voiceMoves(a, b)) if (m > maxMove) return false;
    return true;
}

struct PathCost { long long cost{std::numeric_limits<long long>::max()}; uint64_t tie{0}; int from{-1}; };

bool better(const PathCost& a, const PathCost& b) {
    return a.cost != b.cost ? a.cost < b.cost : a.tie < b.tie;
}

/** One layer of the shortest path: best way to reach each voicing of chord `gi`. */
std::vector<PathCost> stepLayer(const std::vector<ChordGroup>& groups, size_t gi, const std::vector<PathCost>& prev,
                                const std::string& strategy, const VoicingLimits& lim, uint32_t seed) {
    const auto& g = groups[gi];
    std::vector<PathCost> layer(g.states.size());
    for (size_t s = 0; s < g.states.size(); ++s) {
        if (!strategyAllows(strategy, g, g.states[s])) continue;
        const uint64_t tie = seededOrder(seed, gi * 100003ull + s);
        for (size_t p = 0; p < prev.size(); ++p) {
            if (prev[p].from == -2 || prev[p].cost == std::numeric_limits<long long>::max()) continue;
            const auto& before = gi == 0 ? groups[0].original : groups[gi - 1].states[p];
            if (gi > 0 && !moveAllowed(before, g.states[s], lim.maxMove)) continue;
            PathCost c{prev[p].cost + movement(before, g.states[s]), tie, static_cast<int>(p)};
            if (better(c, layer[s])) layer[s] = c;
        }
    }
    return layer;
}

/** Shortest total voice movement through all chords for one strategy; empty when none exists. */
std::vector<Voicing> bestChain(const std::vector<ChordGroup>& groups, const std::string& strategy,
                               const VoicingLimits& lim, uint32_t seed) {
    std::vector<std::vector<PathCost>> layers;
    std::vector<PathCost> start(1); start[0].cost = 0;
    for (size_t gi = 0; gi < groups.size(); ++gi) layers.push_back(stepLayer(groups, gi, gi == 0 ? start : layers.back(), strategy, lim, seed));
    if (layers.empty()) return {};
    int at = -1;
    for (size_t s = 0; s < layers.back().size(); ++s)
        if (layers.back()[s].from >= 0 && (at < 0 || better(layers.back()[s], layers.back()[static_cast<size_t>(at)]))) at = static_cast<int>(s);
    if (at < 0) return {};
    std::vector<Voicing> chain(groups.size());
    for (size_t gi = groups.size(); gi-- > 0;) {
        chain[gi] = groups[gi].states[static_cast<size_t>(at)];
        at = layers[gi][static_cast<size_t>(at)].from;
    }
    return chain;
}

std::string voicingText(const Voicing& v) {
    std::string t;
    for (int p : v) t += (t.empty() ? "" : " ") + pitchName(p);
    return t;
}

/** Which note takes which new pitch: preserved notes keep theirs, the rest go in pitch order. */
std::vector<std::pair<const PassageNote*, int>> assignPitches(const ChordGroup& g, const Voicing& v) {
    std::vector<std::pair<const PassageNote*, int>> out;
    Voicing remaining = v;
    for (auto* n : g.notes) if (n->preserved) {
        out.push_back({n, n->pitch});
        remaining.erase(std::find(remaining.begin(), remaining.end(), n->pitch));
    }
    size_t next = 0;
    for (auto* n : g.notes) if (!n->preserved) out.push_back({n, remaining[next++]});
    return out;
}

int totalChainMovement(const std::vector<Voicing>& chain) {
    int total = 0;
    for (size_t i = 1; i < chain.size(); ++i) total += movement(chain[i - 1], chain[i]);
    return total;
}

int largestMove(const std::vector<Voicing>& chain) {
    int largest = 0;
    for (size_t i = 1; i < chain.size(); ++i) for (int m : voiceMoves(chain[i - 1], chain[i])) largest = std::max(largest, m);
    return largest;
}

/** Parallel perfect fifths/octaves between neighbouring chords: a DESCRIPTOR, never an error. */
int parallelPerfects(const std::vector<Voicing>& chain) {
    int count = 0;
    for (size_t c = 1; c < chain.size(); ++c) {
        const auto& a = chain[c - 1]; const auto& b = chain[c];
        if (a.size() != b.size()) continue;
        for (size_t i = 0; i < a.size(); ++i) for (size_t j = i + 1; j < a.size(); ++j) {
            const int ia = (a[j] - a[i]) % 12, ib = (b[j] - b[i]) % 12;
            const int mi = b[i] - a[i], mj = b[j] - a[j];
            if (ia == ib && (ia == 0 || ia == 7) && mi != 0 && (mi > 0) == (mj > 0)) ++count;
        }
    }
    return count;
}

juce::var chainChecks(const std::vector<ChordGroup>& groups, const std::vector<Voicing>& chain, const VoicingLimits& lim) {
    std::vector<Voicing> original; for (const auto& g : groups) original.push_back(g.original);
    int lo = 127, hi = 0; bool harmony = true, bass = true, top = true;
    for (size_t i = 0; i < chain.size(); ++i) {
        lo = std::min(lo, chain[i].front()); hi = std::max(hi, chain[i].back());
        if (groups[i].fixedInPlace) continue;
        harmony = harmony && uniquePcs(chain[i]) == groups[i].pcs;
        bass = bass && (groups[i].bassPc < 0 || pitchClass(chain[i].front()) == groups[i].bassPc);
        top = top && (groups[i].topPitch < 0 || chain[i].back() == groups[i].topPitch);
    }
    auto checks = object();
    put(checks, "register_low_observed", lo); put(checks, "register_high_observed", hi);
    put(checks, "register_low_declared", lim.low); put(checks, "register_high_declared", lim.high);
    put(checks, "within_register", lo >= lim.low && hi <= lim.high);
    put(checks, "total_voice_movement", totalChainMovement(chain));
    put(checks, "original_total_voice_movement", totalChainMovement(original));
    put(checks, "largest_voice_move", largestMove(chain));
    if (lim.maxMove >= 0) put(checks, "max_voice_movement_respected", largestMove(chain) <= lim.maxMove);
    put(checks, "harmony_pitch_classes_kept", harmony);
    put(checks, "bass_rule_kept", bass); put(checks, "top_voice_rule_kept", top);
    return checks;
}

OperationCandidate makeCandidate(const std::vector<ChordGroup>& groups, const std::vector<Voicing>& chain,
                                 const std::string& strategy, const VoicingLimits& lim) {
    OperationCandidate c; c.strategy = strategy;
    // Plain words first (Sowily, 2026-10-03: "I had no place to understand what they do").
    // "Usually" describes, it does not judge: the ear decides.
    c.label = strategy == "close_position" ? "Tight: each chord's notes packed close together (within one octave). Usually warmer and more compact."
            : strategy == "open_position" ? "Wide: chord notes spread out with gaps. Usually bigger and more open."
            : "Moved: the same chords placed higher or lower. Higher usually sounds brighter, lower darker.";
    bool preservedKept = true;
    for (size_t i = 0; i < groups.size(); ++i) {
        const auto& g = groups[i];
        const std::string where = "Chord at " + beatText(g.start) + (g.symbol.empty() ? "" : " (" + g.symbol + ")");
        if (chain[i] == g.original) { c.fixed.push_back(where + " kept: " + voicingText(g.original)); continue; }
        c.changed.push_back(where + ": " + voicingText(g.original) + " -> " + voicingText(chain[i]));
        for (const auto& [note, pitch] : assignPitches(g, chain[i])) {
            if (note->preserved && pitch != note->pitch) preservedKept = false;
            if (pitch != note->pitch) c.edits.add(updateEdit(*note, pitch, note->start, note->length, note->cents));
        }
    }
    c.checks = chainChecks(groups, chain, lim);
    put(c.checks, "preserved_notes_unchanged", preservedKept);
    put(c.checks, "voices_per_chord_unchanged", true);
    c.descriptors = object();
    put(c.descriptors, "parallel_perfect_fifths_or_octaves", parallelPerfects(chain));
    put(c.descriptors, "note", "Descriptors explain; they are not errors and are not enforced.");
    return c;
}

void addStrategies(const std::vector<ChordGroup>& groups, const VoicingLimits& lim,
                   const OperationInput& in, OperationOutcome& out) {
    std::vector<Voicing> original; for (const auto& g : groups) original.push_back(g.original);
    std::vector<std::vector<Voicing>> seen{original};
    for (const char* strategy : {"close_position", "open_position", "register_shift"}) {
        if (static_cast<int>(out.candidates.size()) >= in.maxResults) break;
        const auto chain = bestChain(groups, strategy, lim, in.seed);
        if (chain.empty()) { out.unsupported.push_back(std::string("No ") + strategy + " voicing fits every declared limit."); continue; }
        if (!in.keepIdentityCandidates && std::find(seen.begin(), seen.end(), chain) != seen.end()) {
            out.unsupported.push_back(std::string(strategy) + " gave the original or an earlier option; omitted."); continue;
        }
        seen.push_back(chain);
        auto candidate = makeCandidate(groups, chain, strategy, lim);
        if (candidate.edits.size() > in.editCeiling) {
            out.refusal = "This passage needs " + std::to_string(candidate.edits.size())
                + " note changes; a review holds at most 32. Select fewer chords."; return;
        }
        candidate.id = std::string(1, static_cast<char>('A' + out.candidates.size()));
        out.candidates.push_back(std::move(candidate));
    }
}
/**
 * R38 N48: an open voicing needs room (15 semitones or more), and the default register is only the passage's
 * own range widened by 7 each way. Chords voiced high and close together (Bb C Eb around C5, with the bass
 * pitch class kept) have no open voicing there, so the groove pack's off-beat stabs were never made on
 * Claude2's song. When no register was declared and open found nothing, try once more with 12 more
 * semitones each way, and say so. Anything that already worked is untouched: this runs only after a miss.
 */
void retryOpenWider(const OperationInput& in, const VoicingLimits& lim, OperationOutcome& out) {
    if (has(in.hardConstraints, "register_low") || has(in.hardConstraints, "register_high")) return;
    if (static_cast<int>(out.candidates.size()) >= in.maxResults) return;
    for (const auto& c : out.candidates) if (c.strategy == "open_position") return;
    VoicingLimits wide = lim;
    wide.low = std::max(0, lim.low - 12); wide.high = std::min(127, lim.high + 12);
    if (wide.high - wide.low > 48) return;
    auto groups = buildGroups(in);
    groups.erase(std::remove_if(groups.begin(), groups.end(), [](const auto& g) { return g.fixedInPlace; }), groups.end());
    OperationOutcome scratch;   // a second listing's own notes stay out of the answer
    if (groups.empty() || !applyHarmony(groups, wide, in, scratch)) return;
    for (auto& g : groups) if (!listVoicings(g, wide, scratch)) return;
    const auto chain = bestChain(groups, "open_position", wide, in.seed);
    if (chain.empty()) return;
    auto candidate = makeCandidate(groups, chain, "open_position", wide);
    if (candidate.edits.size() > in.editCeiling) return;
    candidate.id = std::string(1, static_cast<char>('A' + out.candidates.size()));
    // The first try's "no open voicing fits" is no longer true; the assumption below says what changed.
    out.unsupported.erase(std::remove(out.unsupported.begin(), out.unsupported.end(),
                                      std::string("No open_position voicing fits every declared limit.")), out.unsupported.end());
    out.assumptions.push_back("Open voicing needed more room: used " + pitchName(wide.low) + " to " + pitchName(wide.high)
        + " for it (the passage's range widened by 19 semitones each way).");
    out.candidates.push_back(std::move(candidate));
}
} // namespace

OperationOutcome runVoicingOperation(const OperationInput& in) {
    OperationOutcome out;
    VoicingLimits lim;
    out.requirements = {"register_low", "register_high", "keep_bass_pitch_class", "keep_top_voice",
                        "max_voice_movement", "harmony", "preserved_note_ids"};
    if (!readLimits(in, lim, out)) return out;
    auto groups = buildGroups(in);
    // Single notes and pairs are not chords: they are reported, left alone, and kept
    // out of the voice-leading chain so they cannot bend the chords' path.
    for (const auto& g : groups) if (g.fixedInPlace)
        out.unsupported.push_back("Notes at " + beatText(g.start) + " are not a chord; left as they are.");
    groups.erase(std::remove_if(groups.begin(), groups.end(), [](const auto& g) { return g.fixedInPlace; }), groups.end());
    if (groups.empty()) {
        out.refusal = "The selection has no chords (3 or more notes starting together) on an editable track."; return out;
    }
    if (!applyHarmony(groups, lim, in, out)) return out;
    for (auto& g : groups) if (!listVoicings(g, lim, out)) return out;
    addStrategies(groups, lim, in, out);
    if (out.refusal.empty()) retryOpenWider(in, lim, out);
    if (out.refusal.empty() && out.candidates.empty()) out.refusal = "No voicing option differs from the original within these limits.";
    return out;
}

} // namespace MusiqueBox
