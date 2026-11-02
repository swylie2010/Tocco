/** F64 stage 2 -- a patch brings its own effects, and switching patches replaces
 * only those.
 *
 * WHY: about 60 of the 101 planned shelf patches are a recording plus effects
 * ("Bright Grand" = the grand piano + EQ + gentle compression). Before this, a
 * preset file could not carry effects at all, so those patches would have played
 * the plain recording under a different name. And the obvious fix -- "a preset
 * replaces the effects chain", as a channel strip does -- would delete a reverb
 * Sowily added by hand every time he tried another piano. So effects that arrive
 * with a patch are marked with the patch's name, and the next instrument change
 * removes only marked effects. Spec F64 stage 2: "Switching a preset must expose
 * replacement scope, preserve unrelated track state and offer one Undo."
 *
 * Cost: no audio rendered, no engine, a temp folder with three tiny preset files.
 */
#include <catch2/catch_test_macros.hpp>
#include <state/CommandVocabulary.h>
#include <shadow/ShadowState.h>
#include <engine/InstrumentAudition.h>
#include <juce_core/juce_core.h>

using namespace MusiqueBox;

namespace {

/** A throwaway project folder holding assets/presets/<file>.json for each preset. */
struct PresetFolder {
    juce::File root = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getNonexistentChildFile("f64_patch_fx", "");
    PresetFolder() {
        const auto dir = root.getChildFile("assets/presets");
        REQUIRE(dir.createDirectory());
        write(dir, "bright_test", R"({"name":"Bright Test","type":"synth","wave_shape":0,
            "inserts":[{"type":"EQ","parameters":{"peak_freq":4500,"peak_q":0.5,"peak_gain":4.5}},
                       {"type":"Compressor","parameters":{"threshold":-18,"ratio":2.5}}]})");
        write(dir, "felt_test", R"({"name":"Felt Test","type":"synth","wave_shape":2,
            "inserts":[{"type":"EQ","parameters":{"peak_freq":4500,"peak_gain":-9}},
                       {"type":"Reverb","parameters":{"room_size":0.35,"wet_level":0.18,"dry_level":0.82}}]})");
        // The first shelf draft's form: fields the audio engine never reads.
        // F69 added a 5-band EQ so low_gain/high_gain are now genuinely read by
        // FiveBandEq; use reverbMix ("mix", whereas Reverb reads wet_level/dry_level)
        // on a Reverb with an EQ beside it so the dead-field refusal is still tested.
        write(dir, "old_eq_test", R"({"name":"Old EQ Test","type":"synth",
            "inserts":[{"type":"Reverb","reverbMix":0.35}]})");
        write(dir, "plain_test", R"({"name":"Plain Test","type":"synth","wave_shape":1})");
        write(dir, "broken_test", R"({"name":"Broken Test","type":"synth",
            "inserts":[{"type":"EQ"},{"type":"NoSuchEffect"}]})");
    }
    ~PresetFolder() { root.deleteRecursively(); }
    static void write(const juce::File& dir, const char* stem, const char* json) {
        REQUIRE(dir.getChildFile(juce::String(stem) + ".json").replaceWithText(json));
    }
};

/** One MIDI track carrying one effect Sowily placed himself. */
ProjectState songWithMyReverb(const PresetFolder& folder) {
    ProjectState song;
    song.projectFilePath = folder.root.getChildFile("song.tocco").getFullPathName().toStdString();
    Track t; t.id = "keys"; t.name = "Keys"; t.type = TrackType::Midi;
    InsertEffect mine; mine.id = "fx_mine"; mine.type = EffectType::Reverb;
    t.inserts.push_back(mine);
    song.tracks.push_back(t);
    return song;
}

bool choose(ProjectState& song, const std::string& preset, std::string* said = nullptr) {
    SetTrackInstrumentCommand cmd(nullptr, "keys", preset);
    const bool ok = cmd.execute(song);
    if (said) *said = ok ? cmd.getResultMessage() : cmd.getErrorMessage();
    return ok;
}

/** "EQ@Bright Test", "Reverb@" (unmarked = mine): the chain as order + owner. */
std::vector<std::string> chain(const ProjectState& song) {
    std::vector<std::string> out;
    for (const auto& fx : song.tracks[0].inserts)
        out.push_back(std::string(fx.type == EffectType::EQ ? "EQ" : fx.type == EffectType::Compressor
                      ? "Compressor" : fx.type == EffectType::Reverb ? "Reverb" : "Other")
                      + "@" + fx.ownerPatch);
    return out;
}

} // namespace

TEST_CASE("F64 patch effects: a patch brings its effects, marked as its own, ahead of mine",
          "[f64][f64_patch_effects]") {
    PresetFolder folder; auto song = songWithMyReverb(folder);
    std::string said;
    REQUIRE(choose(song, "bright_test", &said));
    INFO(said);
    REQUIRE(chain(song) == std::vector<std::string>{"EQ@Bright Test", "Compressor@Bright Test", "Reverb@"});
    CHECK(song.tracks[0].inserts[0].parameters.at("peak_gain") == 4.5f);
    CHECK(song.tracks[0].inserts[2].id == "fx_mine");     // mine is untouched, not re-created
}

TEST_CASE("F64 patch effects: switching replaces only the effects that came with the old patch",
          "[f64][f64_patch_effects]") {
    PresetFolder folder; auto song = songWithMyReverb(folder);
    REQUIRE(choose(song, "bright_test"));
    REQUIRE(song.tracks[0].inserts.size() == 3);
    REQUIRE(choose(song, "felt_test"));
    CHECK(chain(song) == std::vector<std::string>{"EQ@Felt Test", "Reverb@Felt Test", "Reverb@"});
    REQUIRE(choose(song, "plain_test"));                  // a patch with no effects of its own
    CHECK(chain(song) == std::vector<std::string>{"Reverb@"});
}

TEST_CASE("F64 patch effects: the status line names what was replaced and what was kept",
          "[f64][f64_patch_effects]") {
    PresetFolder folder; auto song = songWithMyReverb(folder);
    REQUIRE(choose(song, "bright_test"));
    REQUIRE(song.tracks[0].inserts.size() == 3);
    std::string said;
    REQUIRE(choose(song, "felt_test", &said));
    INFO(said);
    CHECK(said.find("Felt Test is on Keys") != std::string::npos);
    CHECK(said.find("removed 2 effects that came with Bright Test") != std::string::npos);
    CHECK(said.find("added 2 that come with Felt Test") != std::string::npos);
    CHECK(said.find("kept your 1 effect") != std::string::npos);
}

TEST_CASE("F64 patch effects: one Undo puts the whole chain back exactly",
          "[f64][f64_patch_effects]") {
    PresetFolder folder; auto song = songWithMyReverb(folder);
    REQUIRE(choose(song, "bright_test"));
    REQUIRE(song.tracks[0].inserts.size() == 3);
    const auto before = chain(song);
    const auto ids = std::vector<std::string>{song.tracks[0].inserts[0].id, song.tracks[0].inserts[1].id};
    SetTrackInstrumentCommand toFelt(nullptr, "keys", "felt_test");
    REQUIRE(toFelt.execute(song));
    REQUIRE(toFelt.undo(song));
    CHECK(chain(song) == before);
    CHECK(song.tracks[0].inserts[0].id == ids[0]);
    CHECK(song.tracks[0].inserts[1].id == ids[1]);
}

TEST_CASE("F64 patch effects: a plain synth or a plugin instrument drops the old patch's effects",
          "[f64][f64_patch_effects]") {
    PresetFolder folder; auto song = songWithMyReverb(folder);
    REQUIRE(choose(song, "bright_test"));
    REQUIRE(song.tracks[0].inserts.size() == 3);
    SetTrackInstrumentCommand raw(nullptr, "keys", 0.01f, 0.1f, 0.8f, 0.2f, 3);
    REQUIRE(raw.execute(song));
    CHECK(chain(song) == std::vector<std::string>{"Reverb@"});
}

TEST_CASE("F64 patch effects: a preset with an unreadable effect is refused and changes nothing",
          "[f64][f64_patch_effects]") {
    PresetFolder folder; auto song = songWithMyReverb(folder);
    REQUIRE(choose(song, "bright_test"));
    REQUIRE(song.tracks[0].inserts.size() == 3);
    const auto before = chain(song);
    const int shapeBefore = song.tracks[0].synthWaveShape;
    std::string said;
    CHECK_FALSE(choose(song, "broken_test", &said));
    CHECK(said.find("Broken Test") != std::string::npos);
    CHECK(said.find("effect 2") != std::string::npos);   // names WHICH entry, so it can be fixed
    CHECK(chain(song) == before);
    CHECK(song.tracks[0].synthWaveShape == shapeBefore);
}

TEST_CASE("F64 patch effects: the mark survives saving and reopening the song",
          "[f64][f64_patch_effects]") {
    PresetFolder folder; auto song = songWithMyReverb(folder);
    REQUIRE(choose(song, "bright_test"));
    const Track reopened = deserializeTrack(serializeTrack(song.tracks[0], {}, song));
    REQUIRE(reopened.inserts.size() == 3);
    CHECK(reopened.inserts[0].ownerPatch == "Bright Test");
    CHECK(reopened.inserts[2].ownerPatch.empty());       // a song saved before F64 reads as "mine"
}

TEST_CASE("F64 patch effects: a preview refuses only an external instrument, not a patch's effects",
          "[f64][f64_patch_effects]") {
    PresetFolder folder; auto song = songWithMyReverb(folder);
    REQUIRE(choose(song, "bright_test"));
    REQUIRE(song.tracks[0].inserts.size() == 3);
    CHECK(auditionRefusal(song.tracks[0]).empty());
    InsertEffect plugin; plugin.id = "inst_1"; plugin.type = EffectType::VstPlugin; plugin.isInstrument = true;
    song.tracks[0].inserts.insert(song.tracks[0].inserts.begin(), plugin);
    CHECK(auditionRefusal(song.tracks[0]) == "External plugin previews require their own instrument interface.");
}

TEST_CASE("F64 instrument menu: every page of the catalogue is read, not only the first 100",
          "[f64][f64_patch_effects]") {
    // The shelf alone plans 101 patches; the menu used to ask for one page of 100 and
    // stop, so whatever sorted last simply never appeared. A pager stands in for the
    // disk so the rule is tested at 250 rows, not at however many happen to be installed.
    const auto pager = [](int offset, int limit) {
        juce::DynamicObject::Ptr page = new juce::DynamicObject();
        juce::Array<juce::var> items;
        for (int i = offset; i < std::min(250, offset + limit); ++i) items.add(juce::var(i));
        page->setProperty("total", 250); page->setProperty("items", items);
        return juce::var(page.get());
    };
    const auto rows = collectAllCatalogRows(pager);
    REQUIRE(rows.size() == 250);
    for (int i = 0; i < 250; ++i) CHECK(static_cast<int>(rows[i]) == i);
}

TEST_CASE("F64 instrument menu: only the patch actually on the track is ticked",
          "[f64][f64_patch_effects]") {
    // Grand Piano, Bright Grand and Felt Piano share ONE recording. The menu used to
    // tick by recording alone, so all three would claim to be the current instrument.
    PresetFolder folder; auto song = songWithMyReverb(folder);
    const Track& keys = song.tracks[0];
    CHECK(patchEffectsMatch("Plain Test", false, keys));          // no patch effects anywhere
    CHECK_FALSE(patchEffectsMatch("Bright Test", true, keys));    // its effects are not on the track
    REQUIRE(choose(song, "bright_test"));
    CHECK(patchEffectsMatch("Bright Test", true, song.tracks[0]));
    CHECK_FALSE(patchEffectsMatch("Felt Test", true, song.tracks[0]));
    CHECK_FALSE(patchEffectsMatch("Plain Test", false, song.tracks[0]));  // plain != plus effects
}

TEST_CASE("F64 shelf: every shipped preset goes onto a track, effects in range",
          "[f64][f64_patch_effects]") {
    // Walks the REAL assets/presets/, through the same door the menu uses. External
    // plugin presets (type "vst") are optional and need the plugin installed; they are
    // skipped by type, never by name. Everything else must load, and a preset that
    // brings effects must land with every one of them marked as its own.
    const auto dir = juce::File::getCurrentWorkingDirectory().getChildFile("assets/presets");
    auto files = dir.findChildFiles(juce::File::findFiles, false, "*.json");
    files.sort();
    REQUIRE(files.size() >= 100);
    int checked = 0, withEffects = 0;
    for (const auto& file : files) {
        const auto doc = juce::JSON::parse(file);
        if (doc["type"].toString() == "vst") continue;
        ProjectState song;
        song.projectFilePath = juce::File::getCurrentWorkingDirectory().getChildFile("song.tocco").getFullPathName().toStdString();
        Track t; t.id = "keys"; t.name = "Keys"; t.type = TrackType::Midi; song.tracks.push_back(t);
        SetTrackInstrumentCommand cmd(nullptr, "keys", file.getFileNameWithoutExtension().toStdString());
        INFO(file.getFileName().toStdString() << ": " << cmd.getErrorMessage());
        const bool ok = cmd.execute(song);
        INFO(cmd.getErrorMessage());
        CHECK(ok);
        const auto* listed = doc["inserts"].getArray();
        const size_t expected = listed ? static_cast<size_t>(listed->size()) : 0;
        CHECK(song.tracks[0].inserts.size() == expected);
        for (const auto& fx : song.tracks[0].inserts) CHECK(fx.ownerPatch == doc["name"].toString().toStdString());
        ++checked; withEffects += expected > 0;
    }
    std::printf("[F64 shelf] %d presets put on a track, %d of them with their own effects\n", checked, withEffects);
}

TEST_CASE("F64 patch effects: a setting the audio engine does not read is refused, not ignored",
          "[f64][f64_patch_effects]") {
    // The engine's Reverb reads wet_level/dry_level; "reverbMix" ("mix") was accepted by
    // the file reader and then ignored. Refuse it instead.
    PresetFolder folder; auto song = songWithMyReverb(folder);
    std::string said;
    CHECK_FALSE(choose(song, "old_eq_test", &said));
    INFO(said);
    CHECK(said.find("Old EQ Test") != std::string::npos);
    CHECK(said.find("mix") != std::string::npos);
    CHECK(said.find("wet_level") != std::string::npos);    // says what the Reverb DOES have
    CHECK(song.tracks[0].inserts.size() == 1);              // my reverb, untouched
}

TEST_CASE("F64 channel strips: every shipped strip's effects use settings the audio engine reads",
          "[f64][f64_patch_effects]") {
    // Five shipped strips (Vocal bright/warm, Bass, Acoustic guitar, Drum bus) described
    // their EQ as eqLowGain/eqHighGain and their reverb as reverbMix. The reader took
    // them and the engine never read them: the EQs did nothing, every reverb played the
    // default amount. Converted 2026-10-12 (fix_channel_strip_dead_fields.py). This keeps
    // a dead setting from shipping again: each strip's effects, read exactly as Apply
    // reads them, must carry only names in the engine's own table, all in range.
    const auto dir = juce::File::getCurrentWorkingDirectory().getChildFile("assets/channel_strips");
    auto files = dir.findChildFiles(juce::File::findFiles, false, "*.json");
    files.sort();
    REQUIRE(files.size() >= 5);
    int effectsChecked = 0;
    for (const auto& file : files) {
        // Held in a named var: the array lives inside it. Reading it straight off the
        // temporary parse result left a dangling pointer and this test checked NOTHING.
        const juce::var doc = juce::JSON::parse(file);
        const auto* inserts = doc["inserts"].getArray();
        if (inserts == nullptr) continue;
        for (int i = 0; i < inserts->size(); ++i) {
            InsertEffect fx;
            INFO(file.getFileName().toStdString() << ", effect " << (i + 1));
            REQUIRE(parseInsertEffectFromJson(inserts->getReference(i), fx));
            for (const auto& [id, value] : fx.parameters) {
                std::string why;
                const bool readable = validateEffectParamValue(fx.type, id, value, &why);
                INFO(why);
                CHECK(readable);
            }
            ++effectsChecked;
        }
    }
    CHECK(effectsChecked >= 20);   // the shipped strips hold dozens; zero would be a vacuous pass
}
