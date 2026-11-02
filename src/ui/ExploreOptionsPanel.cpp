/**
 * ExploreOptionsPanel.cpp — see ExploreOptionsPanel.h. The panel turns plain-word
 * choices into a request, shows the options the shared service calculated in
 * sentences, and sends a chosen option to the Review window. No musical
 * arithmetic lives here: the numbers below are only what each named choice means.
 */
#include <ui/ExploreOptionsPanel.h>
#include <agent/FocusedMusicalContext.h>
#include <agent/MusicalOptions.h>
#include <packs/StylePackStore.h>
#include <theory/OperationFamily.h>
#include <ui/MetalLookAndFeel.h>
#include <algorithm>
#include <cmath>

namespace MusiqueBox {
namespace {
/** One named choice and the number it stands for. NaN = "not declared" (Tocco's stated default). */
struct Choice { const char* words; double value; double second = std::nan(""); };
struct ChoiceRow { const char* question; std::vector<Choice> choices; };
const double kNone = std::nan("");

const std::vector<ChoiceRow>& voicingRows() {
    static const std::vector<ChoiceRow> rows = {
        {"Where the chords sit", {{"Near where they are now", kNone}, {"Lower", 36, 60}, {"Middle", 48, 72},
                                  {"Higher", 60, 84}, {"Spread from low to high", 36, 84}}},
        {"How far each note may move", {{"Smoothly (small steps)", 7}, {"Very smoothly (tiny steps)", 3}, {"Freely", kNone}}},
        {"The top note", {{"Can change", 0}, {"Keep it the same", 1}}}};
    return rows;
}
const std::vector<ChoiceRow>& rhythmRows() {
    static const std::vector<ChoiceRow> rows = {
        {"How many notes", {{"Half as many", 0.5}, {"A few less", 0.75}, {"Same number, just tidied", 1.0},
                            {"A few more", 1.25}, {"Twice as many", 2.0}}},
        {"Line notes up to", {{"Eighth notes", 0.5}, {"Sixteenth notes", 0.25}, {"Quarter notes (the beat)", 1.0}}},
        {"Swing (a lilt)", {{"None", 0.0}, {"Light", 0.15}, {"Strong", 0.3}}},
        {"Loud notes (accents)", {{"Keep them exactly where they are", 0.9}, {"May move or go", kNone}}}};
    return rows;
}
const std::vector<ChoiceRow>& tuningRows() {
    static const std::vector<ChoiceRow> rows = {
        {"Tuning", {{"13 equal steps of 3:1 (13-ED3)", 0}, {"Equal temperament (piano)", 1},
                    {"Just intonation (5-limit)", 2}, {"Pythagorean", 3}}},
        {"Step 0 sounds at", {{"A below middle C (220 Hz)", 220.0}, {"Middle C (261.63 Hz)", 261.6255653005986},
                              {"A above middle C (440 Hz)", 440.0}}}};
    return rows;
}
/** F76: the family behind a menu id (ids are 1-based positions in the registry). */
const MusicalOperationFamily& familyAt(int id) {
    const auto& all = musicalOperationFamilies();
    return all[static_cast<size_t>(juce::jlimit(1, static_cast<int>(all.size()), id) - 1)];
}

const std::vector<ChoiceRow>& rowsFor(int family) {
    return family == 2 ? rhythmRows() : family == 3 ? tuningRows() : voicingRows();
}

juce::var object() { return juce::var(new juce::DynamicObject()); }
void put(juce::var& v, const char* key, const juce::var& value) { v.getDynamicObject()->setProperty(key, value); }

std::string noteName(int pitch) {
    static const char* names[] = {"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
    return std::string(names[((pitch % 12) + 12) % 12]) + std::to_string(pitch / 12 - 1);
}
juce::String yesNo(const juce::var& v) { return static_cast<bool>(v) ? "Yes" : "No"; }

juce::String joinLines(const juce::var& list, const juce::String& indent) {
    juce::String text;
    if (auto* rows = list.getArray()) for (const auto& row : *rows) text << indent << "- " << row.toString() << "\n";
    return text;
}

/** One sentence per known check; anything unknown is still shown, in words, never hidden. */
juce::String plainChecks(const juce::var& c) {
    juce::String t;
    auto line = [&t](const juce::String& s) { t << "    " << s << "\n"; };
    auto has = [&c](const char* k) { auto* o = c.getDynamicObject(); return o && o->hasProperty(k); };
    if (has("register_low_observed"))
        line("Notes used run from " + juce::String(noteName(c.getProperty("register_low_observed", 0))) + " to "
             + juce::String(noteName(c.getProperty("register_high_observed", 0))));
    if (has("within_register")) line("Every note stays in the chosen range: " + yesNo(c.getProperty("within_register", false)));
    if (has("harmony_pitch_classes_kept")) line("Same chords as before: " + yesNo(c.getProperty("harmony_pitch_classes_kept", false)));
    if (has("bass_rule_kept")) line("Bass note of each chord kept: " + yesNo(c.getProperty("bass_rule_kept", false)));
    if (has("total_voice_movement"))
        line("Total movement between chords: " + c.getProperty("total_voice_movement", 0).toString()
             + " steps (the original moves " + c.getProperty("original_total_voice_movement", 0).toString() + ")");
    if (has("largest_voice_move")) line("Biggest single jump: " + c.getProperty("largest_voice_move", 0).toString() + " steps");
    if (has("onset_count_before"))
        line("Notes: " + c.getProperty("onset_count_before", 0).toString() + " before, "
             + c.getProperty("onset_count_after", 0).toString() + " after");
    if (has("density_target_met")) line("Reached the amount you asked for: " + yesNo(c.getProperty("density_target_met", false)));
    if (has("protected_accents_kept"))
        line("Accents left exactly as they were (" + c.getProperty("protected_accents", 0).toString() + "): "
             + yesNo(c.getProperty("protected_accents_kept", false)));
    if (has("unprotected_notes_on_grid")) line("Other notes line up with the grid: " + yesNo(c.getProperty("unprotected_notes_on_grid", false)));
    if (has("exact_pitch_representable")) line("Exact pitches kept, nothing rounded: " + yesNo(c.getProperty("exact_pitch_representable", false)));
    if (has("every_track_can_play_cents")) line("This track can play these pitches: " + yesNo(c.getProperty("every_track_can_play_cents", false)));
    // F55: a style pack's facts and its author's declared checks, in words.
    if (has("notes_after"))
        line("Notes in the part: " + c.getProperty("notes_before", 0).toString() + " before, " + c.getProperty("notes_after", 0).toString() + " after");
    if (has("first_bar_onsets")) {
        juce::StringArray beats;
        if (auto* a = c.getProperty("first_bar_onsets", {}).getArray()) for (const auto& b : *a) beats.add(juce::String(static_cast<double>(b), 3).trimCharactersAtEnd("0").trimCharactersAtEnd("."));
        line("First bar plays at beats: " + beats.joinIntoString(", "));
    }
    if (has("max_notes_per_onset")) line("Most notes played at once: " + c.getProperty("max_notes_per_onset", 0).toString());
    if (auto* checks = c.getProperty("declared_checks", {}).getArray())
        for (const auto& d : *checks) line("Pack check - " + d.getProperty("detail", "").toString() + ": " + yesNo(d.getProperty("passed", false)));
    // F76: a registered family says how its own checks read (OperationFamily.h checkWords).
    for (const auto& family : musicalOperationFamilies())
        for (const auto& words : family.checkWords) {
            if (!has(words.key.c_str())) continue;
            const auto value = c.getProperty(words.key.c_str(), {});
            line(juce::String(words.sentence) + ": " + (value.isBool() ? yesNo(value) : value.toString()));
        }
    return t;
}

double chosen(const juce::ComboBox& box, const ChoiceRow& row, bool second = false) {
    const int index = juce::jlimit(0, static_cast<int>(row.choices.size()) - 1, box.getSelectedId() - 1);
    return second ? row.choices[static_cast<size_t>(index)].second : row.choices[static_cast<size_t>(index)].value;
}
} // namespace

ExploreOptionsPanel::ExploreOptionsPanel(ProjectState& project, std::function<void(const std::string&)> onSent)
    : mProject(project), mOnSent(std::move(onSent)) {
    for (juce::Component* c : {static_cast<juce::Component*>(&mFamily), static_cast<juce::Component*>(&mPurpose),
                               static_cast<juce::Component*>(&mOptions), static_cast<juce::Component*>(&mIntention),
                               static_cast<juce::Component*>(&mSteps), static_cast<juce::Component*>(&mFind),
                               static_cast<juce::Component*>(&mSend), static_cast<juce::Component*>(&mResults),
                               static_cast<juce::Component*>(&mStatus)})
        addAndMakeVisible(c);
    for (size_t i = 0; i < mChoices.size(); ++i) { addAndMakeVisible(mChoiceLabels[i]); addAndMakeVisible(mChoices[i]); }
    int menuId = 1;   // F76: one menu entry per registered family, in registry order
    for (const auto& family : musicalOperationFamilies()) mFamily.addItem(juce::String(family.menuLabel), menuId++);
    mChoices[0].onChange = [this] { if (mFamily.getSelectedId() == kStylePackFamily) packChanged(); };
    mFamily.setTitle("Kind of musical option"); mOptions.setTitle("Calculated options");
    mIntention.setTitle("What you want, in words"); mSteps.setTitle("Tuning steps, one per note");
    mFind.setTitle("Find musical options"); mSend.setTitle("Send selected option to review");
    mResults.setTitle("Options, their changes and checks"); mStatus.setTitle("Explore status");
    mPurpose.setTitle("What this kind of option is for");
    // Honest about what this box is: Tocco does not read it. It is a note carried to the Review
    // window. A connected AI reads words; Tocco on its own does not (2026-10-03, Sowily asked).
    mIntention.setTextToShowWhenEmpty("Optional note for the review (Tocco doesn't read this; it just labels the option)", juce::Colours::grey);
    mSteps.setTextToShowWhenEmpty("Steps, one per note, in order. Example: 0 2 4 6 9 11 13 9", juce::Colours::grey);
    mResults.setMultiLine(true); mResults.setReadOnly(true); mResults.setScrollbarsShown(true);
    mFamily.onChange = [this] { familyChanged(); };
    mFind.onClick = [this] { findOptions(); };
    mSend.onClick = [this] { sendToReview(); };
    mFamily.setSelectedId(1, juce::dontSendNotification);
    familyChanged();   // now, not later: an async change would reset what someone already chose
    showStatus("Pick a kind of option, answer the questions if you like, then Find options.");
}

void ExploreOptionsPanel::paint(juce::Graphics& g) {
    const Finish& finish = MetalLookAndFeel::activeFinish(*this);
    MetalLookAndFeel::paintCachedPanel(g, *this, getLocalBounds(), finish, true, 0.0f);
    g.setColour(finish.ink);
    g.setFont(18.0f);
    g.drawText("Explore musical options", 18, 8, getWidth() - 36, 28, juce::Justification::centredLeft);
}

void ExploreOptionsPanel::resized() {
    const int w = getWidth() - 36;
    mFamily.setBounds(18, 44, w, 30);
    mPurpose.setBounds(18, 78, w, 40);
    mIntention.setBounds(18, 122, w, 30);
    for (size_t i = 0; i < mChoices.size(); ++i) {
        const int y = 160 + static_cast<int>(i) * 34;
        mChoiceLabels[i].setBounds(18, y, w / 2 - 8, 30);
        mChoices[i].setBounds(18 + w / 2, y, w / 2, 30);
    }
    mSteps.setBounds(18, 160 + 2 * 34, w, 30);   // tuning uses rows 0-1 for choices, row 2 for its steps
    // Four rows were always reserved (F54); a style pack may use up to eight, and the buttons move down.
    const int y = 160 + std::max(4, mRowsUsed) * 34 + 4;
    mFind.setBounds(18, y, 150, 34);
    mOptions.setBounds(176, y, w - 316, 34);
    mSend.setBounds(getWidth() - 150, y, 132, 34);
    mResults.setBounds(18, y + 42, w, std::max(60, getHeight() - y - 100));
    mStatus.setBounds(18, getHeight() - 52, w, 44);
}

void ExploreOptionsPanel::showRow(size_t row, const juce::String& question, const juce::StringArray& choices, int selectedIndex) {
    mChoiceLabels[row].setText(question, juce::dontSendNotification);
    mChoices[row].setTitle(question);
    mChoices[row].clear(juce::dontSendNotification);
    for (int c = 0; c < choices.size(); ++c) mChoices[row].addItem(choices[c], c + 1);
    mChoices[row].setSelectedId(selectedIndex + 1, juce::dontSendNotification);
    mChoiceLabels[row].setVisible(true); mChoices[row].setVisible(true);
    mRowsUsed = std::max(mRowsUsed, static_cast<int>(row) + 1);
}

/** F55: row 0 = pack, row 1 = the part to change, rows 2.. = the pack's own named choices. */
void ExploreOptionsPanel::packChanged() {
    const auto packs = StylePackStore::instance().all();
    for (size_t i = 1; i < mChoices.size(); ++i) { mChoiceLabels[i].setVisible(false); mChoices[i].setVisible(false); }
    mRowsUsed = 1;
    mParameterIds.clear(); mParameterChoiceIds.clear(); mPartTrackIds.clear();
    const int picked = mChoices[0].getSelectedId() - 1;
    if (packs.empty() || picked < 0 || picked >= static_cast<int>(packs.size())) {
        mPurpose.setText("No style packs were found. Options > Style Packs installs one from a folder or a .zip.", juce::dontSendNotification);
        resized(); return;
    }
    const auto& pack = *packs[static_cast<size_t>(picked)];
    juce::StringArray parts{"Let Tocco tell (the track that plays chords)"};
    mPartTrackIds.push_back("");
    for (const auto& t : mProject.tracks) {
        const bool selected = std::count(mProject.selection.selectedTrackIds.begin(), mProject.selection.selectedTrackIds.end(), t.id)
            || std::any_of(t.regions.begin(), t.regions.end(), [this](const Region& r) {
                   return std::count(mProject.selection.selectedRegionIds.begin(), mProject.selection.selectedRegionIds.end(), r.id) > 0; });
        if (selected && t.type == TrackType::Midi) { parts.add(juce::String(t.name)); mPartTrackIds.push_back(t.id); }
    }
    showRow(1, "The part to change", parts, 0);
    size_t row = 2;
    for (const auto& param : pack.parameters) {
        if (row >= mChoices.size()) break;
        juce::StringArray words; std::vector<std::string> ids; int selected = 0;
        for (const auto& c : param.choices) {
            if (c.id == param.defaultChoice) selected = words.size();
            words.add(juce::String(c.label)); ids.push_back(c.id);
        }
        showRow(row++, juce::String(param.question), words, selected);
        mParameterIds.push_back(param.id); mParameterChoiceIds.push_back(ids);
    }
    juce::String sounds;
    for (const auto& s : pack.soundsFor) sounds << (sounds.isEmpty() ? "" : ", ") << s;
    mPurpose.setText(juce::String(pack.description).upToFirstOccurrenceOf(". ", true, false)
        + (sounds.isEmpty() ? juce::String() : " Written for: " + sounds + "."), juce::dontSendNotification);
    resized();
}

/** F76: a registered family that declares its questions gets exactly those rows; nothing else to wire. */
void ExploreOptionsPanel::showDeclaredQuestions(const MusicalOperationFamily& family) {
    mRowsUsed = 0;
    for (size_t i = 0; i < mChoices.size(); ++i) { mChoiceLabels[i].setVisible(false); mChoices[i].setVisible(false); }
    for (size_t i = 0; i < family.questions.size() && i < mChoices.size(); ++i) {
        juce::StringArray words;
        for (const auto& c : family.questions[i].choices) words.add(juce::String(c.words));
        showRow(i, juce::String(family.questions[i].question), words, 0);
    }
    mSteps.setVisible(false);
    mPurpose.setText(juce::String(family.purpose), juce::dontSendNotification);
    resized();
}

void ExploreOptionsPanel::addDeclaredChoices(const MusicalOperationFamily& family, juce::var& c) const {
    for (size_t i = 0; i < family.questions.size() && i < mChoices.size(); ++i) {
        const auto& q = family.questions[i];
        if (q.choices.empty()) continue;
        const int index = juce::jlimit(0, static_cast<int>(q.choices.size()) - 1, mChoices[i].getSelectedId() - 1);
        const auto& value = q.choices[static_cast<size_t>(index)].value;
        if (!value.isVoid()) put(c, q.field.c_str(), value);   // void = "not declared": the operation's default
    }
}

void ExploreOptionsPanel::familyChanged() {
    const int family = juce::jlimit(1, familyCount(), mFamily.getSelectedId());
    mOptions.clear(juce::dontSendNotification); mResults.clear(); mResultId.clear();
    if (family == kStylePackFamily) {
        mSteps.setVisible(false);
        juce::StringArray names; mPackIds.clear();
        for (const auto* p : StylePackStore::instance().all()) { names.add(juce::String(p->name)); mPackIds.push_back(p->id); }
        if (names.isEmpty()) names.add("(no packs found)");
        showRow(0, "Style pack", names, 0);
        packChanged();
        return;
    }
    if (family > kStylePackFamily) { showDeclaredQuestions(familyAt(family)); return; }
    mRowsUsed = 0;
    const auto& rows = rowsFor(family);
    for (size_t i = 0; i < mChoices.size(); ++i) {
        const bool used = i < rows.size();
        mChoiceLabels[i].setVisible(used); mChoices[i].setVisible(used);
        mChoices[i].clear(juce::dontSendNotification);
        if (!used) continue;
        mChoiceLabels[i].setText(rows[i].question, juce::dontSendNotification);
        mChoices[i].setTitle(rows[i].question);
        for (size_t c = 0; c < rows[i].choices.size(); ++c) mChoices[i].addItem(rows[i].choices[c].words, static_cast<int>(c) + 1);
        mChoices[i].setSelectedId(1, juce::dontSendNotification);
        mRowsUsed = static_cast<int>(i) + 1;
    }
    mSteps.setVisible(family == 3);
    mPurpose.setText(juce::String(familyAt(family).purpose), juce::dontSendNotification);
    resized();
}

bool ExploreOptionsPanel::addPackChoices(juce::var& request, juce::var& c, std::string& error) const {
    const int picked = mChoices[0].getSelectedId() - 1;
    if (mPackIds.empty() || picked < 0 || picked >= static_cast<int>(mPackIds.size())) {
        error = "No style pack is chosen. Options > Style Packs installs one."; return false;
    }
    const auto* pack = StylePackStore::instance().find(mPackIds[static_cast<size_t>(picked)]);
    if (!pack) { error = "That pack is no longer installed. Choose another."; return false; }
    put(c, "pack_id", juce::String(pack->id));
    auto params = object();
    for (size_t i = 0; i < mParameterIds.size(); ++i) {
        const int choice = mChoices[i + 2].getSelectedId() - 1;
        if (choice >= 0 && choice < static_cast<int>(mParameterChoiceIds[i].size()))
            put(params, mParameterIds[i].c_str(), juce::String(mParameterChoiceIds[i][static_cast<size_t>(choice)]));
    }
    put(c, "parameters", params);
    const int part = mChoices[1].getSelectedId() - 1;
    if (part > 0 && part < static_cast<int>(mPartTrackIds.size())) {
        std::string role = "harmony";
        for (const auto& r : pack->roles) if (r.edits) role = r.songRoles.front();
        auto roles = object();
        put(roles, mPartTrackIds[static_cast<size_t>(part)].c_str(), juce::String(role));
        put(request, "track_roles", roles);
    }
    return true;
}

void ExploreOptionsPanel::addVoicingChoices(juce::var& c) const {
    const auto& rows = voicingRows();
    const double low = chosen(mChoices[0], rows[0]), high = chosen(mChoices[0], rows[0], true);
    if (!std::isnan(low)) { put(c, "register_low", low); put(c, "register_high", high); }
    const double move = chosen(mChoices[1], rows[1]);
    if (!std::isnan(move)) put(c, "max_voice_movement", move);
    put(c, "keep_top_voice", chosen(mChoices[2], rows[2]) > 0.5);
}

void ExploreOptionsPanel::addRhythmChoices(juce::var& c) const {
    const auto& rows = rhythmRows();
    put(c, "density", chosen(mChoices[0], rows[0]));
    put(c, "pulse_grid", chosen(mChoices[1], rows[1]));
    put(c, "swing", chosen(mChoices[2], rows[2]));
    const double accents = chosen(mChoices[3], rows[3]);
    if (!std::isnan(accents)) put(c, "protect_velocity_at_least", accents);
}

bool ExploreOptionsPanel::addTuningChoices(juce::var& c, std::string& error) const {
    static const char* builtins[] = {"ed3_13", "equal_temperament", "just_intonation_major", "pythagorean"};
    const auto& rows = tuningRows();
    auto tuning = object();
    put(tuning, "builtin", builtins[static_cast<int>(chosen(mChoices[0], rows[0]))]);
    put(tuning, "reference_frequency_hz", chosen(mChoices[1], rows[1]));
    put(c, "tuning", tuning);
    juce::Array<juce::var> degrees;
    for (const auto& token : juce::StringArray::fromTokens(mSteps.getText().trim(), " ,", "")) {
        if (token.isEmpty()) continue;
        if (!token.trimCharactersAtStart("-").containsOnly("0123456789") || token.trimCharactersAtStart("-").isEmpty()) {
            error = "Steps must be whole numbers like 0 2 4 6; '" + token.toStdString() + "' is not one."; return false;
        }
        degrees.add(token.getIntValue());
    }
    if (degrees.isEmpty()) { error = "Type one step per selected note, for example: 0 2 4 6 9 11 13 9."; return false; }
    put(c, "degrees", degrees);
    return true;
}

juce::var ExploreOptionsPanel::buildRequest(std::string& error) const {
    const int family = juce::jlimit(1, familyCount(), mFamily.getSelectedId());
    auto request = object();
    put(request, "operation", juce::String(familyAt(family).name));
    put(request, "source_revision", juce::String(focusedSongRevision(mProject)));
    put(request, "selection_revision", juce::String(focusedSelectionRevision(mProject)));
    put(request, "intention", mIntention.getText().trim().isEmpty() ? juce::String("Explore musical options") : mIntention.getText().trim());
    put(request, "max_results", 3);
    put(request, "seed", 0);
    auto constraints = object();
    if (family > kStylePackFamily) addDeclaredChoices(familyAt(family), constraints);
    else if (family == 1) addVoicingChoices(constraints);
    else if (family == 2) addRhythmChoices(constraints);
    else if (family == kStylePackFamily) { if (!addPackChoices(request, constraints, error)) return {}; }
    else if (!addTuningChoices(constraints, error)) return {};
    put(request, "hard_constraints", constraints);
    return request;
}

void ExploreOptionsPanel::findOptions() {
    std::string error;
    const auto request = buildRequest(error);
    if (!error.empty()) { showStatus(juce::String(error)); return; }
    const auto result = MusicalOptionStore::instance().request(mProject, request);
    if (!result) { mOptions.clear(); mResults.clear(); mResultId.clear(); showStatus("Refused: " + juce::String(result.error)); return; }
    showResult(result.data);
}

void ExploreOptionsPanel::showResult(const juce::var& result) {
    mResultId = result.getProperty("result_id", "").toString();
    mOptions.clear(juce::dontSendNotification);
    juce::String text;
    const auto pack = result.getProperty("style_pack", {});
    if (pack.isObject())
        text << "Style pack " << pack.getProperty("name", "").toString() << " " << pack.getProperty("version", "").toString() << "\n  "
             << pack.getProperty("required_sounds", "").toString() << "\n  " << pack.getProperty("affected", "").toString() << "\n\n";
    int id = 1;
    if (auto* list = result.getProperty("candidates", {}).getArray())
        for (const auto& c : *list) {
            const auto label = c.getProperty("candidate_id", "").toString() + ": " + c.getProperty("label", "").toString();
            mOptions.addItem(label, id++);
            text << "Option " << label << "\n  What changes:\n" << joinLines(c.getProperty("changed", {}), "    ");
            if (auto* d = c.getProperty("descriptors", {}).getDynamicObject(); d && pack.isObject())
                for (const auto& prop : d->getProperties())
                    text << "    (" << prop.name.toString() << ": " << prop.value.toString() << ")\n";
            const auto fixed = joinLines(c.getProperty("fixed", {}), "    ");
            if (fixed.isNotEmpty()) text << "  What stays the same:\n" << fixed;
            text << "  Checked:\n" << plainChecks(c.getProperty("checks", {})) << "\n";
        }
    const auto assumptions = joinLines(result.getProperty("assumptions", {}), "  ");
    const auto notDone = joinLines(result.getProperty("unsupported", {}), "  ");
    if (assumptions.isNotEmpty()) text << "Tocco assumed:\n" << assumptions;
    if (notDone.isNotEmpty()) text << "Not done:\n" << notDone;
    text << "None of these is called better or more original: you decide by ear.\n";
    mResults.setText(text, false);
    if (mOptions.getNumItems() > 0) mOptions.setSelectedId(1, juce::dontSendNotification);
    showStatus(juce::String(mOptions.getNumItems()) + " option(s). Pick one, then Send to review to hear it against the original.");
}

void ExploreOptionsPanel::sendToReview() {
    const auto label = mOptions.getText();
    if (mResultId.isEmpty() || label.isEmpty()) { showStatus("Find options first."); return; }
    auto args = object();
    put(args, "result_id", mResultId);
    put(args, "candidate_id", label.upToFirstOccurrenceOf(":", false, false));
    put(args, "author", "Tocco musical operations");
    const auto sent = MusicalOptionStore::instance().submit(mProject, args);
    if (!sent) { showStatus("Not sent: " + juce::String(sent.error)); return; }
    showStatus("Option " + label.upToFirstOccurrenceOf(":", false, false) + " is in Review Musical Options. Hear it, then Keep or Reject.");
    if (mOnSent) mOnSent(sent.data.getProperty("proposal_id", "").toString().toStdString());
}

int ExploreOptionsPanel::familyCount() { return static_cast<int>(musicalOperationFamilies().size()); }

void ExploreOptionsPanel::showStatus(const juce::String& sentence) {
    mStatus.setText(sentence, juce::dontSendNotification);
}

} // namespace MusiqueBox
