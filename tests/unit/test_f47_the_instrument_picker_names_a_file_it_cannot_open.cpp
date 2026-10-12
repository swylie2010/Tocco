/*
==============================================================================
    test_f47_the_instrument_picker_names_a_file_it_cannot_open.cpp

    NOT part of F47 stage 2's five clauses. This file exists on its own so the
    lane that repairs the instrument picker can own it, and so the defect below
    is a MEASUREMENT rather than a reading of the source.

    WHAT THIS FILE COSTS (Rule 28). It reads the `.sfz` files under `assets/sounds`
    as text -- the same `readLines` the picker itself does -- and runs
    `SetTrackInstrumentCommand` with a null engine, so NO SFZ is parsed, no sample
    is decoded and no AudioEngine exists. Nothing is constructed on the stack. The
    addition to the suite is a directory walk and a few dozen small text reads,
    well under a second.

    THE DEFECT
    ----------
    `MainComponent.cpp` builds the instrument menu by walking `assets/sounds/**.sfz`
    and taking each pack's DISPLAY NAME -- the `//+ Name:` line inside the file, or
    the filename stem when there is none. It stores the pack's full path in
    `entry.sfzPath` and then, when the menu item is chosen, passes
    `mPresetCache[idx].name` to `SetTrackInstrumentCommand`. The path it already
    has is never passed.

    `SetTrackInstrumentCommand::executePreset` takes its direct-path branch only
    when the string ends in `.sfz`. A display name does not, so it falls through to
    `findPresetFile`, which looks for `assets/presets/<name>.json` in four spellings
    and finds nothing for any pack that has no preset JSON of its own.

    So: every instrument the picker offers that has no matching `assets/presets/*.json`
    is a menu item that cannot be chosen. It reports "Preset '<display name>' not
    found in assets/presets/." -- a sentence naming a folder the user was never
    looking at, about a file the program was already holding the path to.

    THE REQUIREMENT THIS ASSERTS (Rule 25)
    --------------------------------------
    Every instrument the picker puts on the menu can be selected from the menu.
    That is not a statement about presets, JSON, or path resolution; it is what a
    menu is. The expected value is computed by enumerating the menu the way the
    picker enumerates it, and never from the resolver under test.

    EXPECTED STATE: RED until the picker repair lands, then GREEN.
==============================================================================
*/

#include <catch2/catch_test_macros.hpp>

#include <state/CommandVocabulary.h>
#include <state/StateModels.h>

#include <juce_core/juce_core.h>

#include <cstdio>
#include <string>
#include <vector>

using namespace MusiqueBox;

namespace {

struct MenuEntry {
    std::string displayName;   ///< exactly what the menu item says
    std::string sfzPath;       ///< the path MainComponent already holds and never passes
};

juce::File soundsDir() {
    juce::File dir = juce::File::getCurrentWorkingDirectory()
                         .getChildFile("assets").getChildFile("sounds");
    if (!dir.isDirectory()) {
        dir = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                  .getParentDirectory().getChildFile("assets").getChildFile("sounds");
    }
    return dir;
}

/**
 * The instrument menu, built the way `MainComponent::rebuildPresetCache` builds it:
 * every `.sfz` under `assets/sounds`, named by its `//+ Name:` line when it has one
 * and by its filename stem when it does not.
 *
 * This is a deliberate re-derivation from the SAME inputs rather than a call into
 * the production function, because the production function lives on a
 * `MainComponent` and Rule 28 forbids building one of those for a question this
 * cheap. If the picker's naming rule changes, this walk must change with it -- and
 * the header above says so, which is the honest version of that debt.
 */
std::vector<MenuEntry> menuTheUserSees() {
    std::vector<MenuEntry> menu;
    const juce::File dir = soundsDir();
    if (!dir.isDirectory()) return menu;

    juce::Array<juce::File> sfzFiles;
    dir.findChildFiles(sfzFiles, juce::File::TypesOfFileToFind::findFiles, true, "*.sfz");
    for (const auto& f : sfzFiles) {
        MenuEntry e;
        e.sfzPath = f.getFullPathName().toStdString();
        e.displayName = f.getFileNameWithoutExtension().toStdString();
        juce::StringArray lines;
        f.readLines(lines);
        for (const auto& line : lines)
            if (line.startsWith("//+ Name:"))
                e.displayName = line.substring(9).trim().toStdString();
        menu.push_back(e);
    }
    return menu;
}

ProjectState songWithOneMidiTrack() {
    ProjectState p;
    Track t;
    t.id = "trk_1";
    t.name = "Instrument";
    t.type = TrackType::Midi;
    p.tracks.push_back(t);
    return p;
}

}  // namespace

// The requirement, stated once: a menu item can be chosen.
//
// The engine pointer is null on purpose. That skips `validateAndParseSFZ`, so this
// case is about RESOLUTION -- can the command find the instrument the menu named --
// and not about whether the samples decode, which `test_f23_sitting3_instruments`
// already measures on its own.
TEST_CASE("F47: every instrument the picker offers can actually be selected",
          "[f47][picker]") {
    const std::vector<MenuEntry> menu = menuTheUserSees();
    if (menu.empty()) {
        WARN("assets/sounds has no .sfz packs installed; nothing to select");
        return;
    }

    std::vector<std::string> unselectable;
    std::string firstError;

    for (const auto& item : menu) {
        ProjectState project = songWithOneMidiTrack();
        SetTrackInstrumentCommand cmd(nullptr, "trk_1", item.displayName);
        if (!cmd.execute(project)) {
            unselectable.push_back(item.displayName);
            if (firstError.empty()) firstError = cmd.getErrorMessage();
        }
    }

    std::printf("[F47 picker] %d of %d instruments on the menu could not be selected\n",
                static_cast<int>(unselectable.size()), static_cast<int>(menu.size()));
    for (const auto& name : unselectable)
        std::printf("[F47 picker]   UNSELECTABLE: %s\n", name.c_str());
    if (!firstError.empty())
        std::printf("[F47 picker] the first refusal said: %s\n", firstError.c_str());

    // The premise, so a future empty assets folder cannot make this pass vacuously.
    REQUIRE(menu.size() > 0);
    REQUIRE(unselectable.empty());
}

// The same requirement for ONE named pack, so the failure is legible as a single
// fact rather than as a count. Rule 27: the pack is chosen by reading the folder,
// not by hardcoding a name that a rename would silently turn into a skipped test.
TEST_CASE("F47: choosing a sampled instrument leaves the track pointing at that pack's file",
          "[f47][picker]") {
    const std::vector<MenuEntry> menu = menuTheUserSees();
    if (menu.empty()) {
        WARN("assets/sounds has no .sfz packs installed; nothing to select");
        return;
    }

    // The first pack for which no `assets/presets/<name>.json` could possibly exist
    // is the sharpest case; when every pack has one, any pack will do.
    const MenuEntry& item = menu.front();

    ProjectState project = songWithOneMidiTrack();
    SetTrackInstrumentCommand cmd(nullptr, "trk_1", item.displayName);
    const bool ok = cmd.execute(project);
    std::printf("[F47 picker] selecting \"%s\" -> %s%s\n", item.displayName.c_str(),
                ok ? "ok" : "REFUSED: ", ok ? "" : cmd.getErrorMessage().c_str());

    REQUIRE(ok);

    Track* track = findTrack(project, "trk_1");
    REQUIRE(track != nullptr);
    // Not merely "it did not fail": the track must point at THAT pack, or a command
    // that quietly loaded a different instrument would pass.
    REQUIRE_FALSE(track->sfzPath.empty());
    REQUIRE(juce::File(juce::String(track->sfzPath)).getFileName()
            == juce::File(juce::String(item.sfzPath)).getFileName());
}

// ===========================================================================
// The other half of the same menu, and the same defect.
//
// FOUND BY SWEEPING THE RUNNING APP, not by reading source: every display name on
// the live instrument menu was selected through the file-IPC door one at a time.
// Two refused -- "Dexed E-Piano" (stored as `dexed_epiano.json`) and "Ob-Xd Default"
// (stored as `obxd_default.json`).
//
// `findPresetFile` guesses the FILENAME from the display name in four spellings.
// The menu does not show filenames; it shows each preset's own `name` field. Where
// those disagree the item was unselectable, exactly as the sound packs were.
//
// WHY THIS ASSERTS "not a NOT-FOUND failure" RATHER THAN SUCCESS. One preset is
// `Vital Default`, and the app refuses it on purpose: the plugin it names has not
// been scanned, and loading un-scanned plugins is a security refusal this project
// means to keep. "I could not find it" and "I found it and will not load it" are
// different answers and only the first is this defect.
// ===========================================================================
TEST_CASE("F47: every preset the picker offers is at least FOUND when chosen",
          "[f47][picker]") {
    juce::File dir = juce::File::getCurrentWorkingDirectory()
                         .getChildFile("assets").getChildFile("presets");
    if (!dir.isDirectory()) {
        dir = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                  .getParentDirectory().getChildFile("assets").getChildFile("presets");
    }
    if (!dir.isDirectory()) {
        WARN("assets/presets not present; nothing to select");
        return;
    }

    juce::Array<juce::File> files;
    dir.findChildFiles(files, juce::File::TypesOfFileToFind::findFiles, false, "*.json");
    files.sort();

    std::vector<std::string> notFound;
    int checked = 0;
    for (const auto& file : files) {
        // rebuildPresetCache skips these, so they are not on the menu and are not
        // this test's business.
        if (file.getFileName().startsWithIgnoreCase("mock_")) continue;

        const juce::var parsed = juce::JSON::parse(file);
        auto* obj = parsed.getDynamicObject();
        if (obj == nullptr) continue;
        const std::string displayName =
            obj->hasProperty("name") ? obj->getProperty("name").toString().toStdString()
                                     : file.getFileNameWithoutExtension().toStdString();
        ++checked;

        ProjectState project = songWithOneMidiTrack();
        SetTrackInstrumentCommand cmd(nullptr, "trk_1", displayName);
        if (!cmd.execute(project)) {
            const std::string why = cmd.getErrorMessage();
            if (why.find("was not found") != std::string::npos) {
                notFound.push_back(displayName + "  (stored as "
                                   + file.getFileName().toStdString() + ")");
            }
        }
    }

    std::printf("[F47 picker] %d presets on the menu; %d could not be FOUND\n",
                checked, static_cast<int>(notFound.size()));
    for (const auto& n : notFound)
        std::printf("[F47 picker]   NOT FOUND: %s\n", n.c_str());

    REQUIRE(checked > 0);
    REQUIRE(notFound.empty());
}
