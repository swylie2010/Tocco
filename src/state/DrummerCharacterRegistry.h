/**
 * DrummerCharacterRegistry.h
 * Loads the drummer STYLES from assets/drummers/*.json (F65).
 *
 * A style is a small drum chart, not a persona: for each drum piece a 16-step
 * lane (one bar of sixteenth notes) in which a digit 1-9 says how IMPORTANT that
 * hit is and '.' is a rest. "Simple <-> Busy" then removes the least important hits
 * first -- the way a drummer simplifies -- and the 9s (the backbeat, the downbeat)
 * always stay. Each file also carries a version, a description of what it
 * actually plays, its kit (DrumKits.h), its feel (swing, push/pull) and its fill.
 *
 * F39 shipped eight personas ("Jack (Heavy Rock)") whose numbers were density
 * knobs over hard-coded C++ bars. Songs saved with those ids still open: each
 * file names the old ids it `replaces`, and a few generic words ("rock", "jazz")
 * resolve too. An id nothing resolves is NOT swapped for another style -- the
 * caller gets nullptr and says so. (Before F65 an unknown id silently played the
 * alphabetically-first drummer.)
 *
 * Thread use: message thread only (loads files).
 */
#pragma once
#include <algorithm>
#include <array>
#include <map>
#include <string>
#include <vector>
#include <juce_core/juce_core.h>
#include <state/DrumKits.h>

namespace MusiqueBox {

inline constexpr int kDrummerStepsPerBar = 16;

/** One drum's part for one bar: importance 1..9 per sixteenth step, 0 = rest. */
struct DrummerLane {
    DrumPiece piece{DrumPiece::Count};
    std::array<int, kDrummerStepsPerBar> steps{};
    bool isEmpty() const {
        return std::all_of(steps.begin(), steps.end(), [](int s) { return s == 0; });
    }
};

struct DrummerCharacter {
    std::string id;
    int version{1};
    int order{0};
    std::string displayName;
    std::string description;
    std::string kit;                   ///< DrumKits.h id
    std::vector<std::string> replaces; ///< retired ids that open as this style
    float swingAmount{0.0f};           ///< 0 straight .. 1 full 2:1 (triplet) swing
    int swingGrid{8};                  ///< which notes swing: 8 = eighths, 16 = sixteenths
    float pushPull{0.0f};              ///< beats; + sits behind the beat, - pushes ahead (every piece but the kick)
    float velocityVar{0.06f};          ///< +/- velocity spread a person hears as "human"
    std::string fill{"toms"};          ///< toms | snare_roll | congas
    std::vector<DrummerLane> groove;    ///< the normal bar
    std::vector<DrummerLane> variation; ///< lanes that replace the groove's in a varied bar
    std::vector<DrummerLane> intense;   ///< lanes that replace the groove's when loud
};

namespace drummer_detail {
/** "9..5" -> {9,0,0,5,...}; false when the text is not exactly 16 of '.' or 1-9. */
inline bool parseSteps(const juce::String& text, std::array<int, kDrummerStepsPerBar>& out) {
    if (text.length() != kDrummerStepsPerBar) return false;
    for (int i = 0; i < kDrummerStepsPerBar; ++i) {
        const auto c = text[i];
        if (c == '.') out[static_cast<size_t>(i)] = 0;
        else if (c >= '1' && c <= '9') out[static_cast<size_t>(i)] = static_cast<int>(c - '0');
        else return false;
    }
    return true;
}

/** Every lane of one JSON object; a bad piece name or chart refuses the whole file. */
inline bool parseLanes(const juce::var& obj, std::vector<DrummerLane>& out, juce::String& why) {
    auto* dyn = obj.getDynamicObject();
    if (dyn == nullptr) return true;   // an absent section is an empty one
    for (const auto& prop : dyn->getProperties()) {
        DrummerLane lane;
        lane.piece = drumPieceFromId(prop.name.toString().toStdString());
        if (lane.piece == DrumPiece::Count) { why = "unknown drum piece '" + prop.name.toString() + "'"; return false; }
        if (!parseSteps(prop.value.toString(), lane.steps)) { why = "lane '" + prop.name.toString() + "' is not 16 steps of . or 1-9"; return false; }
        out.push_back(lane);
    }
    return true;
}

/** The scalar fields, with their meaning-preserving defaults. */
inline void parseFeel(const juce::var& json, DrummerCharacter& c) {
    c.version = static_cast<int>(json.getProperty("version", 1));
    c.order = static_cast<int>(json.getProperty("order", 0));
    c.displayName = json["displayName"].toString().toStdString();
    c.description = json["description"].toString().toStdString();
    c.kit = json["kit"].toString().toStdString();
    c.swingAmount = std::clamp(static_cast<float>(json.getProperty("swing", 0.0)), 0.0f, 1.0f);
    c.swingGrid = static_cast<int>(json.getProperty("swingGrid", 8)) == 16 ? 16 : 8;
    c.pushPull = std::clamp(static_cast<float>(json.getProperty("pushPull", 0.0)), -0.05f, 0.05f);
    c.velocityVar = std::clamp(static_cast<float>(json.getProperty("velocityVar", 0.06)), 0.0f, 0.3f);
    c.fill = json.getProperty("fill", "toms").toString().toStdString();
    if (auto* arr = json["replaces"].getArray())
        for (const auto& r : *arr) c.replaces.push_back(r.toString().toStdString());
}
} // namespace drummer_detail

class DrummerCharacterRegistry {
public:
    static DrummerCharacterRegistry& getInstance() {
        static DrummerCharacterRegistry instance;
        return instance;
    }

    /** Parse one style file. Returns "" or the reason it was refused (named, never guessed). */
    static std::string parseCharacter(const juce::var& json, DrummerCharacter& c) {
        if (!json.isObject()) return "not a JSON object";
        c.id = json["id"].toString().toStdString();
        if (c.id.empty()) return "no id";
        drummer_detail::parseFeel(json, c);
        if (findDrumKit(c.kit) == nullptr) return "unknown kit '" + c.kit + "'";
        juce::String why;
        if (!drummer_detail::parseLanes(json["groove"], c.groove, why)
            || !drummer_detail::parseLanes(json["variation"], c.variation, why)
            || !drummer_detail::parseLanes(json["intense"], c.intense, why))
            return why.toStdString();
        if (c.groove.empty()) return "the groove has no lanes";
        return {};
    }

    /** Load every *.json in dir. Refused files are listed in loadProblems(), not skipped silently. */
    void loadCharactersFromDirectory(const juce::File& dir) {
        if (!dir.isDirectory()) { mProblems.push_back("no drummer folder at " + dir.getFullPathName().toStdString()); return; }
        for (const auto& file : dir.findChildFiles(juce::File::findFiles, false, "*.json")) {
            DrummerCharacter c;
            const auto why = parseCharacter(juce::JSON::parse(file), c);
            if (why.empty()) mCharacters[c.id] = c;
            else mProblems.push_back(file.getFileName().toStdString() + ": " + why);
        }
    }

    void loadDefaultCharacters() {
        mCharacters.clear();
        mProblems.clear();
        loadCharactersFromDirectory(defaultDirectory());
    }

    /** The style an id means today: itself, the style that replaced it, or "" for none. */
    std::string resolveId(const std::string& rawId) const {
        auto id = juce::String(rawId).toLowerCase().toStdString();
        if (mCharacters.count(id)) return id;
        for (const auto& [styleId, c] : mCharacters)
            if (std::find(c.replaces.begin(), c.replaces.end(), id) != c.replaces.end()) return styleId;
        const auto generic = genericWords().find(id);
        if (generic != genericWords().end() && mCharacters.count(generic->second)) return generic->second;
        return {};
    }

    bool hasCharacter(const std::string& id) const { return !resolveId(id).empty(); }

    /** The style, or nullptr when the id resolves to nothing. Never a stand-in. */
    const DrummerCharacter* findCharacter(const std::string& id) const {
        const auto resolved = resolveId(id);
        auto it = mCharacters.find(resolved);
        return it == mCharacters.end() ? nullptr : &it->second;
    }

    /** All styles in the order a person reads them (the files' `order`). */
    std::vector<DrummerCharacter> getAllCharacters() const {
        std::vector<DrummerCharacter> result;
        for (const auto& kv : mCharacters) result.push_back(kv.second);
        std::stable_sort(result.begin(), result.end(), [](const auto& a, const auto& b) { return a.order < b.order; });
        return result;
    }

    const std::vector<std::string>& loadProblems() const { return mProblems; }

    /** Tests only: add a style without touching the shipped folder. */
    void addCharacterForTest(const DrummerCharacter& c) { mCharacters[c.id] = c; }

private:
    DrummerCharacterRegistry() { loadDefaultCharacters(); }

    static juce::File defaultDirectory() {
        const auto exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
        const auto beside = exeDir.getChildFile("assets").getChildFile("drummers");
        if (beside.isDirectory()) return beside;
        return juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("drummers");
    }

    /** Words F8/F39-era songs and scripts used for a style before styles had ids. */
    static const std::map<std::string, std::string>& genericWords() {
        static const std::map<std::string, std::string> words{
            {"rock", "pop_rock"}, {"pop", "pop_rock"}, {"metal", "heavy_rock"}, {"jazz", "swung_acoustic"},
            {"indie", "straight_acoustic"}, {"electronic", "electronic_dance"}, {"edm", "electronic_dance"},
            {"euclidean", "electronic_dance"}, {"rnb", "hip_hop"}, {"latin", "percussion"}, {"steady_rock", "pop_rock"}};
        return words;
    }

    std::map<std::string, DrummerCharacter> mCharacters;
    std::vector<std::string> mProblems;
};

} // namespace MusiqueBox
