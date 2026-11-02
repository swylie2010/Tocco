/**
 * StylePack.cpp — the pure validator for `tocco.style-pack.1`. See StylePack.h.
 *
 * Every rule here protects the pack contract itself: a recipe can only name
 * Tocco operations, every argument is range-checked before anything runs, the
 * recipe is a finite graph, and a pack carries no program of any kind. Problems
 * are collected (not stopped at the first) and each sentence names its field.
 */
#include <packs/StylePack.h>
#include <juce_cryptography/juce_cryptography.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <set>

namespace MusiqueBox {
namespace {

enum class ArgType { Number, Whole, Bool, Enum, Register, Onsets, Velocities, Role };

struct ArgSpec {
    const char* name; ArgType type; bool required; double lo{0.0}, hi{0.0};
    std::vector<std::string> options{};
};

struct OpSpec { const char* name; std::vector<ArgSpec> args; };

const std::vector<OpSpec>& operationSpecs() {
    static const std::vector<OpSpec> specs = {
        {"voice_chords", {{"strategy", ArgType::Enum, true, 0, 0, {"close_position", "open_position", "register_shift"}},
                          {"register", ArgType::Register, false},
                          {"max_voice_movement", ArgType::Whole, false, 1, 24},
                          {"keep_top_voice", ArgType::Bool, false}}},
        {"reshape_rhythm", {{"variant", ArgType::Enum, true, 0, 0, {"strong_pulses", "off_pulses"}},
                            {"density", ArgType::Number, true, 0.25, 2.0},
                            {"pulse_grid", ArgType::Number, true, 1.0 / 32.0, 4.0},
                            {"swing", ArgType::Number, false, 0.0, 0.49}}},
        {"strike_pattern", {{"onsets", ArgType::Onsets, true},
                            {"gate", ArgType::Number, true, 0.05, 1.0},
                            {"accents", ArgType::Velocities, false},
                            {"swing_position", ArgType::Number, false, 0.5, 0.75},
                            {"anticipate", ArgType::Number, false, 0.0, 1.0}}},
        {"keep_voices", {{"count", ArgType::Whole, true, 1, 8}}},
        {"fold_into_register", {{"register", ArgType::Register, true}}},
        {"stay_below_role", {{"role", ArgType::Role, true}, {"gap", ArgType::Whole, false, 1, 12}}},
        {"vary_velocity", {{"amount", ArgType::Number, true, 0.0, 0.25}}},
    };
    return specs;
}

const std::vector<OpSpec>& checkSpecs() {
    static const std::vector<OpSpec> specs = {
        {"onsets_on_grid", {{"grid", ArgType::Number, true, 1.0 / 32.0, 4.0},
                            {"swing_position", ArgType::Number, false, 0.5, 0.75}}},
        {"register_within", {{"register", ArgType::Register, true}}},
        {"stay_below_role", {{"role", ArgType::Role, true}}},
        {"max_notes_per_onset", {{"count", ArgType::Whole, true, 1, 8}}},
        {"onsets_per_bar_between", {{"min", ArgType::Whole, true, 0, 32}, {"max", ArgType::Whole, true, 1, 32}}},
    };
    return specs;
}

const OpSpec* findSpec(const std::vector<OpSpec>& specs, const std::string& name) {
    for (const auto& s : specs) if (name == s.name) return &s;
    return nullptr;
}

std::string str(const juce::var& v, const char* key) { return v.getProperty(key, "").toString().toStdString(); }
bool has(const juce::var& v, const char* key) { auto* o = v.getDynamicObject(); return o && o->hasProperty(key); }
bool isNumber(const juce::var& v) { return v.isInt() || v.isInt64() || v.isDouble(); }

/** Collects problems with the path they belong to, e.g. "alternatives[A].steps[voiced].args.register". */
class Checker {
public:
    std::vector<std::string>& problems;
    explicit Checker(std::vector<std::string>& p) : problems(p) {}
    void fail(const std::string& where, const std::string& what) { if (problems.size() < 200) problems.push_back(where + ": " + what); }

    bool text(const juce::var& from, const char* key, std::string& out, size_t maxLen, bool required, const std::string& where) {
        if (!has(from, key)) { if (required) fail(where + "." + key, "is required."); return !required; }
        const auto v = from.getProperty(key, {});
        if (!v.isString()) { fail(where + "." + key, "must be text."); return false; }
        out = v.toString().toStdString();
        if (required && juce::String(out).trim().isEmpty()) { fail(where + "." + key, "must not be empty."); return false; }
        if (out.size() > maxLen) { fail(where + "." + key, "is longer than " + std::to_string(maxLen) + " characters."); return false; }
        return true;
    }
    bool whole(const juce::var& v, double lo, double hi, double& out, const std::string& where) {
        if (!isNumber(v)) { fail(where, "must be a whole number."); return false; }
        const double n = static_cast<double>(v);
        if (!std::isfinite(n) || n != std::floor(n) || n < lo || n > hi) {
            fail(where, "must be a whole number from " + juce::String(lo).toStdString() + " to " + juce::String(hi).toStdString() + ".");
            return false;
        }
        out = n; return true;
    }
    bool number(const juce::var& v, double lo, double hi, double& out, const std::string& where) {
        if (!isNumber(v)) { fail(where, "must be a number."); return false; }
        const double n = static_cast<double>(v);
        if (!std::isfinite(n) || n < lo || n > hi) {
            fail(where, "must be a finite number from " + juce::String(lo, 4).toStdString() + " to " + juce::String(hi, 4).toStdString() + ".");
            return false;
        }
        out = n; return true;
    }
};

bool idLike(const std::string& s, bool allowDot) {
    if (s.empty() || s.size() > 64) return false;
    for (char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || (allowDot && c == '.');
        if (!ok) return false;
    }
    return true;
}

bool altIdLike(const std::string& s) {
    if (s.empty() || s.size() > 16) return false;
    for (char c : s) if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') return false;
    return true;
}

double beatsPerBar(const StylePack& p) { return p.meterNumerator * 4.0 / std::max(1, p.meterDenominator); }

/** Validates one literal argument value against its spec. */
void checkValue(Checker& ck, const StylePack& pack, const ArgSpec& spec, const juce::var& v, const std::string& where) {
    double n = 0.0;
    switch (spec.type) {
        case ArgType::Number: ck.number(v, spec.lo, spec.hi, n, where); break;
        case ArgType::Whole: ck.whole(v, spec.lo, spec.hi, n, where); break;
        case ArgType::Bool: if (!v.isBool()) ck.fail(where, "must be true or false."); break;
        case ArgType::Enum: {
            const auto s = v.toString().toStdString();
            if (!v.isString() || std::find(spec.options.begin(), spec.options.end(), s) == spec.options.end()) {
                std::string list; for (const auto& o : spec.options) list += (list.empty() ? "" : ", ") + o;
                ck.fail(where, "must be one of " + list + ".");
            }
            break;
        }
        case ArgType::Register: {
            double lo = 0, hi = 0;
            if (!v.isObject()) { ck.fail(where, "must be {\"low\": MIDI note, \"high\": MIDI note}."); break; }
            const bool a = ck.whole(v.getProperty("low", {}), 0, 127, lo, where + ".low");
            const bool b = ck.whole(v.getProperty("high", {}), 0, 127, hi, where + ".high");
            if (a && b && (hi - lo < 12 || hi - lo > 48)) ck.fail(where, "must span 12 to 48 semitones (high - low).");
            break;
        }
        case ArgType::Onsets: {
            const auto* list = v.getArray();
            const double bar = beatsPerBar(pack);
            if (!list || list->isEmpty() || list->size() > pack.maxOnsetsPerBar) {
                ck.fail(where, "must be a list of 1 to " + std::to_string(pack.maxOnsetsPerBar) + " beat positions inside one bar."); break;
            }
            double previous = -1.0;
            for (int i = 0; i < list->size(); ++i) {
                double at = 0.0;
                if (!ck.number(list->getReference(i), 0.0, bar - 1.0 / 64.0, at, where + "[" + std::to_string(i) + "]")) continue;
                if (at <= previous) ck.fail(where, "beat positions must rise strictly (each later than the one before).");
                previous = at;
            }
            break;
        }
        case ArgType::Velocities: {
            const auto* list = v.getArray();
            if (!list || list->isEmpty() || list->size() > 32) { ck.fail(where, "must be a list of 1 to 32 loudness values."); break; }
            for (int i = 0; i < list->size(); ++i) ck.number(list->getReference(i), 0.05, 1.0, n, where + "[" + std::to_string(i) + "]");
            break;
        }
        case ArgType::Role:
            if (!v.isString() || pack.findRole(v.toString().toStdString()) == nullptr)
                ck.fail(where, "must name one of this pack's roles.");
            break;
    }
}

/** Checks an args object: unknown keys, required keys, and each value or {"param": id}. */
void checkArgs(Checker& ck, const StylePack& pack, const OpSpec& spec, const juce::var& args, const std::string& where,
               std::set<std::string>& usedParams, const std::set<std::string>& allowedExtra = {}) {
    auto* o = args.getDynamicObject();
    if (!o) { ck.fail(where, "must be an object."); return; }
    for (const auto& prop : o->getProperties()) {
        const auto key = prop.name.toString().toStdString();
        if (allowedExtra.count(key)) continue;
        if (std::none_of(spec.args.begin(), spec.args.end(), [&](const ArgSpec& a) { return key == a.name; }))
            ck.fail(where + "." + key, "is not an argument of '" + std::string(spec.name) + "'.");
    }
    for (const auto& a : spec.args) {
        const auto path = where + "." + a.name;
        if (!o->hasProperty(a.name)) { if (a.required) ck.fail(path, "is required."); continue; }
        const auto v = o->getProperty(a.name);
        if (has(v, "param")) {   // has() is null-safe: a JSON list also counts as isObject()
            const auto id = str(v, "param");
            const auto* param = pack.findParameter(id);
            if (!param) { ck.fail(path, "names parameter '" + id + "', which this pack does not declare."); continue; }
            usedParams.insert(id);
            for (const auto& c : param->choices) checkValue(ck, pack, a, c.value, "parameters[" + id + "].choices[" + c.id + "].value (used by " + path + ")");
            continue;
        }
        checkValue(ck, pack, a, v, path);
    }
}

void readIdentity(Checker& ck, const juce::var& root, StylePack& p) {
    if (str(root, "schema") != kStylePackSchema) ck.fail("schema", std::string("must be \"") + kStylePackSchema + "\".");
    if (ck.text(root, "id", p.id, 64, true, "pack") && !idLike(p.id, true))
        ck.fail("id", "must be 1-64 lower-case letters, digits, '.', '-' or '_'.");
    if (ck.text(root, "version", p.version, 32, true, "pack") && StylePack::versionParts(p.version).empty())
        ck.fail("version", "must look like 1.0.0 (three whole numbers).");
    ck.text(root, "name", p.name, 80, true, "pack");
    ck.text(root, "description", p.description, 600, true, "pack");
    ck.text(root, "creator", p.creator, 120, true, "pack");
    ck.text(root, "license", p.license, 80, true, "pack");
    ck.text(root, "source", p.source, 300, true, "pack");
}

void readCompatibility(Checker& ck, const juce::var& root, StylePack& p) {
    const auto api = root.getProperty("operation_api", {});
    double lo = 0, hi = 0;
    if (!api.isObject()) ck.fail("operation_api", "is required: {\"min\": 1, \"below\": 2}.");
    else if (ck.whole(api.getProperty("min", {}), 1, 1000, lo, "operation_api.min")
             && ck.whole(api.getProperty("below", {}), 2, 1001, hi, "operation_api.below")) {
        p.apiMin = static_cast<int>(lo); p.apiBelow = static_cast<int>(hi);
        if (hi <= lo) ck.fail("operation_api", "'below' must be greater than 'min'.");
    }
    const auto tuning = root.getProperty("tuning", {});
    if (tuning.isObject()) { p.tuningSystem = str(tuning, "system"); p.tuningPeriod = str(tuning, "period"); }
    if (p.tuningSystem != "12-tet" || p.tuningPeriod != "2:1")
        ck.fail("tuning", "this version of Tocco's pack operations plays only {\"system\": \"12-tet\", \"period\": \"2:1\"}.");
    const auto* meter = root.getProperty("meter", {}).getArray();
    double num = 0, den = 0;
    if (!meter || meter->size() != 2) ck.fail("meter", "is required: [beats, note value], e.g. [4, 4].");
    else if (ck.whole(meter->getReference(0), 1, 16, num, "meter[0]") && ck.whole(meter->getReference(1), 2, 16, den, "meter[1]")) {
        if (den != 2 && den != 4 && den != 8 && den != 16) ck.fail("meter[1]", "must be 2, 4, 8 or 16.");
        p.meterNumerator = static_cast<int>(num); p.meterDenominator = static_cast<int>(den);
    }
    if (const auto* sounds = root.getProperty("sounds_for", {}).getArray()) {
        if (sounds->size() > 8) ck.fail("sounds_for", "lists more than 8 sounds.");
        for (const auto& s : *sounds) {
            const auto id = s.toString().toStdString();
            if (!idLike(id, false)) ck.fail("sounds_for", "'" + id + "' is not a Tocco sound id (e.g. electric_piano).");
            else p.soundsFor.push_back(id);
        }
    } else if (has(root, "sounds_for")) ck.fail("sounds_for", "must be a list of Tocco sound ids.");
}

void readLimitsAndSeed(Checker& ck, const juce::var& root, StylePack& p) {
    const auto limits = root.getProperty("limits", {});
    double n = 0;
    if (!limits.isObject()) { ck.fail("limits", "is required: max_notes, max_onsets_per_bar, max_range_beats."); }
    else {
        if (ck.whole(limits.getProperty("max_notes", {}), 1, PackLimits::kMaxNotes, n, "limits.max_notes")) p.maxNotes = static_cast<int>(n);
        if (ck.whole(limits.getProperty("max_onsets_per_bar", {}), 1, PackLimits::kMaxOnsetsPerBar, n, "limits.max_onsets_per_bar")) p.maxOnsetsPerBar = static_cast<int>(n);
        if (ck.number(limits.getProperty("max_range_beats", {}), 1.0, PackLimits::kMaxRangeBeats, n, "limits.max_range_beats")) p.maxRangeBeats = n;
    }
    if (!has(root, "seed")) ck.fail("seed", "is required (a whole number 0..4294967295): the same seed gives the same result.");
    else if (ck.whole(root.getProperty("seed", {}), 0, 4294967295.0, n, "seed")) p.seed = static_cast<uint32_t>(n);
}

void readRoles(Checker& ck, const juce::var& root, StylePack& p) {
    auto* roles = root.getProperty("roles", {}).getDynamicObject();
    if (!roles || roles->getProperties().isEmpty()) { ck.fail("roles", "is required: which parts the pack reads and which it edits."); return; }
    static const std::set<std::string> songRoles{"harmony", "melody", "bass", "rhythm"};
    int editing = 0;
    for (const auto& prop : roles->getProperties()) {
        PackRole r; r.name = prop.name.toString().toStdString();
        const auto where = "roles." + r.name;
        if (!idLike(r.name, false)) ck.fail(where, "role names use lower-case letters, digits, '_' or '-'.");
        const auto* list = prop.value.getProperty("song_roles", {}).getArray();
        if (!list || list->isEmpty()) ck.fail(where + ".song_roles", "must list harmony, melody, bass or rhythm.");
        else for (const auto& s : *list) {
            const auto name = s.toString().toStdString();
            if (!songRoles.count(name)) ck.fail(where + ".song_roles", "'" + name + "' is not harmony, melody, bass or rhythm.");
            else r.songRoles.push_back(name);
        }
        r.edits = static_cast<bool>(prop.value.getProperty("edits", false));
        r.required = static_cast<bool>(prop.value.getProperty("required", false));
        if (r.edits) { ++editing; r.required = true; }
        p.roles.push_back(r);
    }
    if (editing != 1) ck.fail("roles", "exactly one role must have \"edits\": true (this version edits one part per pack).");
}

void readParameters(Checker& ck, const juce::var& root, StylePack& p) {
    const auto* list = root.getProperty("parameters", {}).getArray();
    if (!list) { if (has(root, "parameters")) ck.fail("parameters", "must be a list."); return; }
    if (list->size() > PackLimits::kMaxParameters) ck.fail("parameters", "at most 6 musician-facing choices.");
    const auto& measures = packMeasureNames();
    std::set<std::string> ids;
    for (const auto& v : *list) {
        PackParameter param;
        const auto where = "parameters[" + str(v, "id") + "]";
        if (ck.text(v, "id", param.id, 32, true, where) && (!idLike(param.id, false) || !ids.insert(param.id).second))
            ck.fail(where + ".id", "must be a unique lower-case id.");
        ck.text(v, "question", param.question, 80, true, where);
        ck.text(v, "help", param.help, 200, false, where);
        if (ck.text(v, "measures", param.measures, 32, true, where)
            && std::find(measures.begin(), measures.end(), param.measures) == measures.end())
            ck.fail(where + ".measures", "must name a measurable property Tocco can check (see the schema).");
        const auto* choices = v.getProperty("choices", {}).getArray();
        if (!choices || choices->size() < 2 || choices->size() > PackLimits::kMaxChoices)
            ck.fail(where + ".choices", "needs 2 to 8 named choices.");
        std::set<std::string> choiceIds;
        if (choices) for (const auto& c : *choices) {
            PackChoice choice;
            const auto cw = where + ".choices[" + str(c, "id") + "]";
            if (ck.text(c, "id", choice.id, 32, true, cw) && (!idLike(choice.id, false) || !choiceIds.insert(choice.id).second))
                ck.fail(cw + ".id", "must be a unique lower-case id.");
            ck.text(c, "label", choice.label, 60, true, cw);
            if (!has(c, "value")) ck.fail(cw + ".value", "is required.");
            choice.value = c.getProperty("value", {});
            param.choices.push_back(choice);
        }
        if (ck.text(v, "default", param.defaultChoice, 32, true, where) && !param.find(param.defaultChoice))
            ck.fail(where + ".default", "must be the id of one of its choices.");
        p.parameters.push_back(param);
    }
}

/** Steps: known operations, valid inputs, unique ids; the graph has no cycle and bounded fan-out. */
void checkGraph(Checker& ck, PackAlternative& alt, const std::string& where) {
    std::map<std::string, const PackStep*> byId;
    for (const auto& s : alt.steps) byId[s.id] = &s;
    std::map<std::string, int> fanOut;
    for (const auto& s : alt.steps) {
        if (s.input != "passage" && !byId.count(s.input))
            ck.fail(where + ".steps[" + s.id + "].input", "must be \"passage\" or the id of a step in this alternative.");
        if (s.input != "passage" && ++fanOut[s.input] > PackLimits::kMaxFanOut)
            ck.fail(where + ".steps[" + s.input + "]", "feeds more than 2 other steps.");
    }
    for (const auto& s : alt.steps) {                     // walk back to "passage"; a revisit is a cycle
        std::set<std::string> seen; const PackStep* at = &s;
        while (at && at->input != "passage") {
            if (!seen.insert(at->id).second) { ck.fail(where + ".steps[" + s.id + "]", "is part of a cycle (a step feeds itself)."); break; }
            const auto next = byId.find(at->input);
            at = next == byId.end() ? nullptr : next->second;
        }
    }
    if (!byId.count(alt.output)) { ck.fail(where + ".output", "must name the step whose notes are the result."); return; }
    std::set<std::string> used; const PackStep* at = byId[alt.output];
    while (at && used.insert(at->id).second) at = at->input == "passage" ? nullptr : (byId.count(at->input) ? byId[at->input] : nullptr);
    for (const auto& s : alt.steps)
        if (!used.count(s.id)) ck.fail(where + ".steps[" + s.id + "]", "never reaches the output; remove it.");
}

void readAlternatives(Checker& ck, const juce::var& root, StylePack& p, std::set<std::string>& usedParams) {
    const auto* list = root.getProperty("alternatives", {}).getArray();
    if (!list || list->isEmpty() || list->size() > PackLimits::kMaxAlternatives) {
        ck.fail("alternatives", "needs 1 to 3 alternatives."); return;
    }
    std::set<std::string> ids;
    for (const auto& v : *list) {
        PackAlternative alt;
        const auto where = "alternatives[" + str(v, "id") + "]";
        if (ck.text(v, "id", alt.id, 16, true, where) && (!altIdLike(alt.id) || !ids.insert(alt.id).second))
            ck.fail(where + ".id", "must be a unique short id such as A or B.");
        ck.text(v, "label", alt.label, 160, true, where);
        alt.differences = v.getProperty("differences", {});
        for (const char* key : {"role", "density", "register", "rhythm", "voicing"}) {
            std::string words;
            if (!alt.differences.isObject()) { ck.fail(where + ".differences", "must say, in words, its role, density, register, rhythm and voicing."); break; }
            ck.text(alt.differences, key, words, 200, true, where + ".differences");
        }
        const auto* steps = v.getProperty("steps", {}).getArray();
        if (!steps || steps->isEmpty() || steps->size() > PackLimits::kMaxSteps) ck.fail(where + ".steps", "needs 1 to 12 steps.");
        std::set<std::string> stepIds;
        if (steps) for (const auto& sv : *steps) {
            PackStep step;
            const auto sw = where + ".steps[" + str(sv, "id") + "]";
            if (ck.text(sv, "id", step.id, 32, true, sw) && (!idLike(step.id, false) || step.id == "passage" || !stepIds.insert(step.id).second))
                ck.fail(sw + ".id", "must be a unique lower-case id (not \"passage\").");
            ck.text(sv, "input", step.input, 32, true, sw);
            ck.text(sv, "op", step.op, 32, true, sw);
            step.args = sv.getProperty("args", juce::var(new juce::DynamicObject()));
            if (const auto* spec = findSpec(operationSpecs(), step.op)) checkArgs(ck, p, *spec, step.args, sw + ".args", usedParams);
            else if (!step.op.empty()) ck.fail(sw + ".op", "'" + step.op + "' is not a Tocco pack operation; unsupported operators are refused.");
            alt.steps.push_back(step);
        }
        ck.text(v, "output", alt.output, 32, true, where);
        checkGraph(ck, alt, where);
        const auto* checks = v.getProperty("checks", {}).getArray();
        if (checks && checks->size() > PackLimits::kMaxChecks) ck.fail(where + ".checks", "at most 8 checks.");
        if (checks) for (int i = 0; i < checks->size(); ++i) {
            const auto& c = checks->getReference(i);
            const auto name = str(c, "check");
            const auto cw = where + ".checks[" + std::to_string(i) + "]";
            if (const auto* spec = findSpec(checkSpecs(), name)) checkArgs(ck, p, *spec, c, cw, usedParams, {"check"});
            else ck.fail(cw + ".check", "'" + name + "' is not a Tocco pack check.");
            alt.checks.push_back(c);
        }
        p.alternatives.push_back(alt);
    }
}

void readDependencies(Checker& ck, const juce::var& root, StylePack& p) {
    if (!has(root, "depends_on")) return;
    const auto* list = root.getProperty("depends_on", {}).getArray();
    if (!list || list->size() > PackLimits::kMaxDependencies) { ck.fail("depends_on", "must be a list of at most 8 packs."); return; }
    for (const auto& v : *list) {
        PackDependency d;
        const auto where = "depends_on[" + str(v, "id") + "]";
        ck.text(v, "id", d.id, 64, true, where);
        ck.text(v, "min_version", d.minVersion, 32, true, where);
        ck.text(v, "below_version", d.belowVersion, 32, false, where);
        if (!d.minVersion.empty() && StylePack::versionParts(d.minVersion).empty()) ck.fail(where + ".min_version", "must look like 1.0.0.");
        if (!d.belowVersion.empty() && StylePack::versionParts(d.belowVersion).empty()) ck.fail(where + ".below_version", "must look like 2.0.0.");
        if (d.id == p.id) ck.fail(where, "a pack cannot depend on itself (a dependency cycle).");
        p.dependsOn.push_back(d);
    }
}

void readCorpus(Checker& ck, const juce::var& root, StylePack& p) {
    if (!has(root, "reference_corpus") || root.getProperty("reference_corpus", {}).isVoid()) return;
    const auto c = root.getProperty("reference_corpus", {});
    if (!c.isObject()) { ck.fail("reference_corpus", "must be an object, or left out."); return; }
    std::string s;
    for (const char* key : {"name", "license", "version", "method", "missing_data"}) ck.text(c, key, s, 300, true, "reference_corpus");
    double n = 0;
    if (!has(c, "sample_size")) ck.fail("reference_corpus.sample_size", "is required: how many pieces the corpus holds.");
    else ck.whole(c.getProperty("sample_size", {}), 1, 1e9, n, "reference_corpus.sample_size");
    p.referenceCorpus = c;
}

bool safeFileName(const std::string& name) {
    if (name.empty() || name.size() > 64 || name[0] == '.') return false;
    if (name.find_first_of("/\\:") != std::string::npos || name.find("..") != std::string::npos) return false;
    const auto ext = juce::File::createFileWithoutCheckingPath("x/" + juce::String(name)).getFileExtension().toLowerCase();
    return ext == ".json" || ext == ".md" || ext == ".txt";
}

/** Every file present is listed with a matching hash, and nothing listed is missing. */
void checkFiles(Checker& ck, const juce::var& root, const PackFiles& files, StylePack& p) {
    if (files.size() > static_cast<size_t>(PackLimits::kMaxFiles)) ck.fail("files", "a pack holds at most 64 files.");
    juce::int64 total = 0;
    for (const auto& [name, bytes] : files) {
        total += static_cast<juce::int64>(bytes.getSize());
        if (!safeFileName(name)) ck.fail("file '" + name + "'", "is not allowed: plain names only (no folders), ending .json, .md or .txt.");
        if (static_cast<juce::int64>(bytes.getSize()) > PackLimits::kMaxFileBytes) ck.fail("file '" + name + "'", "is larger than 1 MiB.");
        if (looksExecutable(bytes)) ck.fail("file '" + name + "'", "looks like a program or archive; packs carry data only.");
    }
    if (total > PackLimits::kMaxTotalBytes) ck.fail("files", "a pack holds at most 4 MiB in total.");
    auto* listed = root.getProperty("files", {}).getDynamicObject();
    if (has(root, "files") && !listed) { ck.fail("files", "must map each file name to its SHA-256."); return; }
    if (listed) for (const auto& prop : listed->getProperties()) {
        const auto name = prop.name.toString().toStdString();
        const auto want = prop.value.toString().toLowerCase().toStdString();
        const auto found = files.find(name);
        if (name == "pack.json") { ck.fail("files.pack.json", "pack.json cannot list its own hash."); continue; }
        if (found == files.end()) { ck.fail("files." + name, "is listed but not in the pack."); continue; }
        const auto have = sha256Hex(found->second.getData(), found->second.getSize());
        if (have != want) ck.fail("files." + name, "SHA-256 does not match (the file reads " + have + ").");
        p.fileHashes[name] = have;
    }
    for (const auto& [name, bytes] : files)
        if (name != "pack.json" && !p.fileHashes.count(name))
            ck.fail("file '" + name + "'", "is in the pack but not listed in \"files\" with its SHA-256.");
    std::string manifest;
    for (const auto& [name, bytes] : files) manifest += name + "\n" + sha256Hex(bytes.getData(), bytes.getSize()) + "\n";
    p.contentSha256 = sha256Hex(manifest.data(), manifest.size());
}

juce::var parseJsonFile(Checker& ck, const PackFiles& files, const std::string& name, const std::string& field) {
    const auto found = files.find(name);
    if (found == files.end()) { ck.fail(field, "names '" + name + "', which is not in the pack."); return {}; }
    juce::var parsed;
    const auto result = juce::JSON::parse(found->second.toString(), parsed);
    if (result.failed()) { ck.fail(field, "'" + name + "' is not valid JSON: " + result.getErrorMessage().toStdString()); return {}; }
    return parsed;
}

void readAttachments(Checker& ck, const juce::var& root, const PackFiles& files, StylePack& p) {
    if (has(root, "guidance")) {
        ck.text(root, "guidance", p.guidanceFile, 64, true, "pack");
        const auto found = files.find(p.guidanceFile);
        if (found == files.end()) ck.fail("guidance", "names '" + p.guidanceFile + "', which is not in the pack.");
        else p.guidance = found->second.toString().substring(0, 4000).toStdString();
    }
    const auto demo = root.getProperty("demonstration", {});
    if (!demo.isObject()) { ck.fail("demonstration", "is required: {\"input\": file, \"expected\": file}."); return; }
    if (ck.text(demo, "input", p.demoInputFile, 64, true, "demonstration"))
        p.demoInput = parseJsonFile(ck, files, p.demoInputFile, "demonstration.input");
    if (ck.text(demo, "expected", p.demoExpectedFile, 64, true, "demonstration"))
        p.demoExpected = parseJsonFile(ck, files, p.demoExpectedFile, "demonstration.expected");
}

void checkTopLevelKeys(Checker& ck, const juce::var& root) {
    static const std::set<std::string> known{"$comment", "schema", "id", "version", "name", "description", "creator",
        "license", "source", "operation_api", "tuning", "meter", "sounds_for", "roles", "limits", "seed", "parameters",
        "alternatives", "guidance", "demonstration", "files", "depends_on", "reference_corpus"};
    if (auto* o = root.getDynamicObject())
        for (const auto& prop : o->getProperties())
            if (!known.count(prop.name.toString().toStdString()))
                ck.fail(prop.name.toString().toStdString(), "is not a field of tocco.style-pack.1 (a typo?).");
}
} // namespace

const PackChoice* PackParameter::find(const std::string& choiceId) const {
    for (const auto& c : choices) if (c.id == choiceId) return &c;
    return nullptr;
}
const PackParameter* StylePack::findParameter(const std::string& id) const {
    for (const auto& p : parameters) if (p.id == id) return &p;
    return nullptr;
}
const PackAlternative* StylePack::findAlternative(const std::string& id) const {
    for (const auto& a : alternatives) if (a.id == id) return &a;
    return nullptr;
}
const PackRole* StylePack::findRole(const std::string& name) const {
    for (const auto& r : roles) if (r.name == name) return &r;
    return nullptr;
}

std::vector<int> StylePack::versionParts(const std::string& version) {
    const auto parts = juce::StringArray::fromTokens(juce::String(version), ".", "");
    if (parts.size() != 3) return {};
    std::vector<int> out;
    for (const auto& part : parts) {
        if (part.isEmpty() || part.length() > 6 || !part.containsOnly("0123456789")) return {};
        out.push_back(part.getIntValue());
    }
    return out;
}

int StylePack::compareVersions(const std::string& a, const std::string& b) {
    const auto x = versionParts(a), y = versionParts(b);
    if (x.empty() || y.empty()) return 0;
    return x < y ? -1 : (y < x ? 1 : 0);
}

std::string sha256Hex(const void* data, size_t size) {
    return juce::SHA256(data, size).toHexString().toStdString();
}

bool looksExecutable(const juce::MemoryBlock& bytes) {
    const auto* b = static_cast<const unsigned char*>(bytes.getData());
    const size_t n = bytes.getSize();
    auto starts = [&](std::initializer_list<unsigned char> sig) {
        if (n < sig.size()) return false;
        size_t i = 0; for (auto c : sig) if (b[i++] != c) return false;
        return true;
    };
    return starts({'M', 'Z'}) || starts({0x7f, 'E', 'L', 'F'}) || starts({'#', '!'}) || starts({'P', 'K', 3, 4})
        || starts({0xCA, 0xFE, 0xBA, 0xBE}) || starts({0xFE, 0xED, 0xFA, 0xCE}) || starts({0xFE, 0xED, 0xFA, 0xCF})
        || starts({0xCF, 0xFA, 0xED, 0xFE}) || starts({0xCE, 0xFA, 0xED, 0xFE}) || starts({0x00, 'a', 's', 'm'});
}

const std::vector<std::string>& packOperationNames() {
    static const std::vector<std::string> names = [] {
        std::vector<std::string> out; for (const auto& s : operationSpecs()) out.push_back(s.name); return out; }();
    return names;
}
const std::vector<std::string>& packCheckNames() {
    static const std::vector<std::string> names = [] {
        std::vector<std::string> out; for (const auto& s : checkSpecs()) out.push_back(s.name); return out; }();
    return names;
}
const std::vector<std::string>& packMeasureNames() {
    static const std::vector<std::string> names{"onset_count", "offbeat_position", "mean_pitch", "notes_per_onset",
                                                "mean_length", "velocity_spread", "velocity_contrast"};
    return names;
}

PackParse parseStylePack(const PackFiles& files) {
    PackParse out;
    Checker ck(out.problems);
    const auto found = files.find("pack.json");
    if (found == files.end()) { ck.fail("pack.json", "is missing; every pack has one."); return out; }
    if (static_cast<juce::int64>(found->second.getSize()) > PackLimits::kMaxPackJsonBytes) { ck.fail("pack.json", "is larger than 256 KiB."); return out; }
    juce::var root;
    const auto parsed = juce::JSON::parse(found->second.toString(), root);
    if (parsed.failed() || !root.isObject()) { ck.fail("pack.json", "is not a JSON object: " + parsed.getErrorMessage().toStdString()); return out; }
    auto& p = out.pack;
    checkTopLevelKeys(ck, root);
    readIdentity(ck, root, p);
    readCompatibility(ck, root, p);
    readLimitsAndSeed(ck, root, p);
    readRoles(ck, root, p);
    readParameters(ck, root, p);
    std::set<std::string> usedParams;
    readAlternatives(ck, root, p, usedParams);
    for (const auto& param : p.parameters)
        if (!usedParams.count(param.id)) ck.fail("parameters[" + param.id + "]", "is not used by any step or check; a choice must change something.");
    readDependencies(ck, root, p);
    readCorpus(ck, root, p);
    checkFiles(ck, root, files, p);
    readAttachments(ck, root, files, p);
    return out;
}

juce::var stylePackSchemaSummary() {
    auto list = [](const std::vector<OpSpec>& specs) {
        juce::Array<juce::var> rows;
        for (const auto& s : specs) {
            juce::DynamicObject::Ptr row = new juce::DynamicObject();
            row->setProperty("name", s.name);
            juce::Array<juce::var> args;
            for (const auto& a : s.args) args.add(juce::String(a.name) + (a.required ? "" : " (optional)"));
            row->setProperty("arguments", args);
            rows.add(juce::var(row.get()));
        }
        return rows;
    };
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("schema", kStylePackSchema);
    root->setProperty("operation_vocabulary", kPackOperationVocabulary);
    root->setProperty("operation_api", kPackOperationApi);
    root->setProperty("operations", list(operationSpecs()));
    root->setProperty("checks", list(checkSpecs()));
    juce::Array<juce::var> measures; for (const auto& m : packMeasureNames()) measures.add(juce::String(m));
    root->setProperty("measures", measures);
    root->setProperty("limits", "parameters <= 6 (2-8 named choices each), alternatives 1-3, steps <= 12 each, "
        "fan-out <= 2, notes <= 512, files <= 64 (.json .md .txt only, 1 MiB each, 4 MiB total)");
    root->setProperty("data_only", "Packs are data. No code, script, plug-in, model or network address is accepted.");
    root->setProperty("guide", "developer/style-packs/AUTHORING.md");
    return juce::var(root.get());
}

} // namespace MusiqueBox
