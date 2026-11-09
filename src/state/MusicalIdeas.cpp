/**
 * MusicalIdeas.cpp -- see MusicalIdeas.h.
 */
#include <state/MusicalIdeas.h>
#include <state/IdeaSpotting.h>

#include <common/AppPaths.h>

#include <algorithm>
#include <cctype>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <tuple>

namespace MusiqueBox {
namespace {

std::mutex& fileLock() { static std::mutex m; return m; }   // the window and an AI may save at the same moment

// ---- the file --------------------------------------------------------------------------------------------------

juce::var toVar(const MusicalIdea& i) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("id", juce::String(i.id));                 o->setProperty("name", juce::String(i.name));
    o->setProperty("what", juce::String(i.what));             o->setProperty("notes", juce::String(i.notes));
    o->setProperty("meant", juce::String(i.meant));           o->setProperty("set_against", juce::String(i.setAgainst));
    o->setProperty("examples", juce::String(i.examples));     o->setProperty("source", juce::String(i.source));
    o->setProperty("added_by", juce::String(i.addedBy));      o->setProperty("status", juce::String(i.status));
    if (!i.fromCorrection.empty()) o->setProperty("from_correction", juce::String(i.fromCorrection));
    return juce::var(o.get());
}

MusicalIdea fromVar(const juce::var& v) {
    auto get = [&v](const char* key) { return v.getProperty(key, "").toString().toStdString(); };
    return {get("id"), get("name"), get("what"), get("notes"), get("meant"), get("set_against"), get("examples"),
            get("source"), get("added_by"), get("status"), get("from_correction")};
}

/** The file's own entries and its next "mine_N" number. False with `error` when the file exists but cannot be read. */
bool readFileLayer(std::vector<MusicalIdea>& out, int& nextMine, std::string& error) {
    out.clear(); nextMine = 1;
    const auto file = musicalIdeasFile();
    if (!file.existsAsFile()) return true;                                     // nothing added yet
    const auto parsed = juce::JSON::parse(file.loadFileAsString());
    const auto* list = parsed.getProperty("ideas", {}).getArray();
    if (!parsed.isObject() || !list) {
        error = "The musical ideas file cannot be read (" + file.getFullPathName().toStdString() + "). It was left as it is.";
        return false;
    }
    for (const auto& item : *list) if (out.size() < kMaxMusicalIdeas) out.push_back(fromVar(item));
    nextMine = std::max(1, static_cast<int>(parsed.getProperty("next_mine", 1)));
    return true;
}

bool writeFileLayer(const std::vector<MusicalIdea>& layer, int nextMine) {
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("next_mine", nextMine);
    juce::Array<juce::var> list;
    for (const auto& i : layer) list.add(toVar(i));
    root->setProperty("ideas", list);
    const auto file = musicalIdeasFile();
    return file.getParentDirectory().createDirectory() && file.replaceWithText(juce::JSON::toString(juce::var(root.get())));
}

/** The next "mine_N" id that no entry in `layer` already uses. */
std::string nextMineId(const std::vector<MusicalIdea>& layer, int& nextMine) {
    for (const auto& i : layer)
        if (juce::String(i.id).startsWith("mine_")) nextMine = std::max(nextMine, juce::String(i.id).substring(5).getIntValue() + 1);
    return "mine_" + std::to_string(nextMine++);
}

// ---- finding -----------------------------------------------------------------------------------------------------

/** `w` with one common ending cut off ("joyful" -> "joy", "lifting" -> "lift"), so different forms of a word meet.
 *  Used on the asker's words AND on the feeling-group words below: if only one side were cut, a group word with a
 *  cut-off ending ("melancholy" -> "melancho") could never match itself. Returns the cut word; changes nothing else. */
std::string withoutEnding(std::string w) {
    for (const char* end : {"fulness", "ful", "ness", "ing", "ed", "ly", "es", "s"}) {
        const std::string e(end);
        // only cut when 3 letters stay, so a short word like "sad" or "less" is never cut to nothing
        if (w.size() >= e.size() + 3 && w.compare(w.size() - e.size(), e.size(), e) == 0) { w.resize(w.size() - e.size()); break; }
    }
    return w;
}

/** Everyday words for the same feeling, so "happy" finds an idea written as "joy" and "energetic" finds "drive".
 *  Each word (after its ending is taken off) maps to the first word of its group. A small, plain list: the AI asking
 *  brings the rest of the meaning itself. */
const std::map<std::string, std::string>& feelingGroups() {
    static const std::map<std::string, std::string> groups = [] {
        const std::vector<std::vector<std::string>> lists{
            {"joy", "happy", "happi", "glad", "elat", "elation", "cheer", "delight", "joyou", "upbeat", "bright"},
            {"energy", "energetic", "excit", "excitement", "drive", "driv", "urgency", "urgent", "rush", "live", "lively", "power"},
            {"sad", "grief", "sorrow", "mourn", "melancholy", "heartbreak", "loss", "griev", "tear"},
            {"calm", "rest", "peace", "still", "stillnes", "tranquil", "serene", "gentle"},
            {"tension", "tense", "dread", "anxiety", "anxiou", "suspense", "unease", "fear"},
            {"triumph", "victory", "victoriou", "arrival", "arriv", "win", "glory"},
            {"nostalgia", "nostalgic", "wist", "memory", "remember"},
            {"hope", "hopeful", "hopefu", "optimism", "optimistic"},
            {"release", "catharsi", "relief", "letting"},
            {"longing", "yearn", "ache", "aching", "desire"},
            {"defiant", "defiance", "swagger", "bold", "rebel"},
            {"build", "anticipation", "rise", "rising", "lift", "climb"}};
        std::map<std::string, std::string> out;
        // each word is filed under its cut form too, because the asker's words arrive already cut
        for (const auto& list : lists) for (const auto& w : list) { out[w] = list.front(); out[withoutEnding(w)] = list.front(); }
        return out;
    }();
    return groups;
}

/** Lower-case words, with common endings taken off so "joyful" finds "joy" and "lifting" finds "lift", and every
 *  word of a feeling group turned into that group's first word. */
std::vector<std::string> words(const std::string& text) {
    static const std::set<std::string> skip{"a", "an", "the", "and", "or", "of", "to", "in", "into", "on", "for", "with",
                                            "is", "it", "that", "this", "at", "by", "as", "be", "from", "some", "my", "her", "his"};
    std::vector<std::string> out;
    std::string w;
    static const std::set<std::string> negators{"without", "not", "no", "never", "than"};
    bool negated = false;   // "minor without sadness", "cool rather than sad": the next word is what it is NOT
    auto flush = [&] {
        if (w.empty()) return;
        if (negators.count(w)) { negated = true; w.clear(); return; }
        if (negated) { negated = false; w.clear(); return; }
        w = withoutEnding(w);
        if (const auto g = feelingGroups().find(w); g != feelingGroups().end()) w = g->second;
        if (!w.empty() && !skip.count(w)) out.push_back(w);
        w.clear();
    };
    for (unsigned char c : text) { if (std::isalnum(c)) w += static_cast<char>(std::tolower(c)); else flush(); }
    flush();
    return out;
}

bool sameWord(const std::string& a, const std::string& b) {
    if (a == b) return true;
    const auto& shorter = a.size() < b.size() ? a : b;
    const auto& longer = a.size() < b.size() ? b : a;
    return shorter.size() >= 4 && longer.compare(0, shorter.size(), shorter) == 0;
}

int hits(const std::vector<std::string>& query, const std::string& field) {
    int n = 0;
    const auto inField = words(field);
    for (const auto& q : query)
        if (std::any_of(inField.begin(), inField.end(), [&q](const std::string& f) { return sameWord(q, f); })) ++n;
    return n;
}

/** How well an entry matches: its name and meaning count most, then what it is, then its notes and examples. */
int score(const MusicalIdea& i, const std::vector<std::string>& query) {
    return 3 * hits(query, i.name) + 3 * hits(query, i.meant) + 2 * hits(query, i.what)
           + hits(query, i.notes) + hits(query, i.examples);
}

std::string statusLine(const MusicalIdea& i) {
    if (i.status == "checked") return "checked by the person";
    if (i.status == "wrong") return "marked WRONG by the person: do not use";
    if (!i.fromCorrection.empty()) return "proposed from the person's correction, waiting for their word";
    return i.source.empty() ? "unchecked: from an AI's memory, may be wrong" : "unchecked: its source is named but not yet confirmed";
}

std::string fieldProblem(const std::string& label, const std::string& text, bool required) {
    if (required && juce::String(text).trim().isEmpty()) return "An idea needs " + label + ".";
    if (text.size() > kMaxIdeaFieldChars) return label + " is " + std::to_string(text.size()) + " characters; at most "
                                                 + std::to_string(kMaxIdeaFieldChars) + ".";
    for (unsigned char c : text)
        if (c < 0x20 && c != '\n' && c != '\t' && c != '\r') return label + " contains a control character; send plain text.";
    return "";
}

} // namespace

juce::File musicalIdeasFile() { return toccoApplicationDataDirectory().getChildFile("musical-ideas.json"); }

std::vector<MusicalIdea> loadMusicalIdeas(std::string& error) {
    error.clear();
    std::vector<MusicalIdea> layer;
    int nextMine = 1;
    { std::lock_guard<std::mutex> guard(fileLock()); readFileLayer(layer, nextMine, error); }
    auto all = starterMusicalIdeas();
    for (const auto& mine : layer) {
        auto it = std::find_if(all.begin(), all.end(), [&mine](const MusicalIdea& i) { return i.id == mine.id; });
        if (it != all.end()) *it = mine; else all.push_back(mine);
    }
    return all;
}

std::string musicalIdeaProblem(const MusicalIdea& idea) {
    for (const auto& [label, text, required] : std::vector<std::tuple<std::string, std::string, bool>>{
             {"a name", idea.name, true}, {"a description (what it is)", idea.what, true}, {"its notes", idea.notes, true},
             {"what it has meant", idea.meant, false}, {"what it is set against", idea.setAgainst, false},
             {"where it shows up", idea.examples, false}, {"a source", idea.source, false}})
        if (const auto p = fieldProblem(label, text, required); !p.empty()) return p;
    if (idea.status != "unchecked" && idea.status != "checked" && idea.status != "wrong")
        return "An idea's status is unchecked, checked or wrong.";
    return "";
}

std::string saveMusicalIdea(MusicalIdea& idea) {
    if (const auto p = musicalIdeaProblem(idea); !p.empty()) return p;
    std::lock_guard<std::mutex> guard(fileLock());
    std::vector<MusicalIdea> layer;
    int nextMine = 1;
    std::string error;
    if (!readFileLayer(layer, nextMine, error)) return error + " Nothing was saved.";
    if (idea.id.empty()) idea.id = nextMineId(layer, nextMine);
    auto it = std::find_if(layer.begin(), layer.end(), [&idea](const MusicalIdea& i) { return i.id == idea.id; });
    if (it != layer.end()) *it = idea;
    else if (layer.size() >= kMaxMusicalIdeas) return "The catalogue holds at most " + std::to_string(kMaxMusicalIdeas) + " entries of its own.";
    else layer.push_back(idea);
    return writeFileLayer(layer, nextMine) ? "" : "The musical ideas file could not be written (" + musicalIdeasFile().getFullPathName().toStdString() + ").";
}

std::vector<MusicalIdea> findMusicalIdeas(const std::vector<MusicalIdea>& all, const std::string& query, size_t limit,
                                          bool includeWrong) {
    const auto q = words(query);
    std::vector<std::pair<int, const MusicalIdea*>> ranked;
    for (const auto& i : all) {
        if (i.status == "wrong" && !includeWrong) continue;                    // the person said no
        const int s = q.empty() ? 1 : score(i, q);
        if (s > 0) ranked.push_back({s + (i.status == "checked" ? 1 : 0), &i});   // checked wins a tie
    }
    std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<MusicalIdea> out;
    for (const auto& [s, i] : ranked) { if (out.size() >= limit) break; out.push_back(*i); }
    return out;
}

std::string musicalIdeaText(const MusicalIdea& i) {
    std::ostringstream out;
    out << i.name << " (id " << i.id << "; " << statusLine(i) << "; added by " << i.addedBy << ")\n"
        << "What it is: " << i.what << "\nIn notes: " << i.notes << "\n";
    if (!i.meant.empty()) out << "What it has meant: " << i.meant << "\n";
    if (!i.setAgainst.empty()) out << "Set against: " << i.setAgainst << "\n";
    if (!i.examples.empty()) out << "Where it shows up: " << i.examples << "\n";
    out << "Source: " << (i.source.empty() ? std::string("none named (an AI's memory)") : i.source) << "\n";
    if (!i.fromCorrection.empty()) out << "From the person's correction: " << i.fromCorrection << "\n";
    if (const auto rule = spottingRuleFor(i.id); !rule.empty())   // Hearing H5b: where an AI can find it in a vocal
        out << "Tocco listens for this in a vocal (spot_musical_ideas): " << rule << ".\n";
    return out.str();
}

std::string musicalIdeasLookupText(const std::vector<MusicalIdea>& found, const std::string& query, size_t total) {
    std::ostringstream out;
    out << "Musical ideas" << (query.empty() ? std::string() : " for \"" + query + "\"") << ": " << found.size() << " of "
        << total << " in the catalogue. These are ingredients, not recipes: tie any you use to a moment in this vocal and "
        << "say which. Unchecked entries come from an AI's memory and may be wrong.\n";
    for (const auto& i : found)
        out << "- " << i.id << ": " << i.name << " [" << statusLine(i) << "]. In notes: " << i.notes
            << (i.meant.empty() ? std::string() : " Has meant: " + i.meant) << "\n";
    if (found.empty()) out << "Nothing matched. Call find_musical_ideas with no query to see every idea.\n";
    out << "read_musical_idea gives an entry in full; add_musical_idea adds one (it stays unchecked until the person checks it).\n";
    return out.str();
}

} // namespace MusiqueBox
