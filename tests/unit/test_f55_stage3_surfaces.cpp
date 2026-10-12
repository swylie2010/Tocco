/*
==============================================================================
    F55 stage 3: packs from the person's side -- Explore > Style pack, and
    Options > Style Packs (install / check / remove). Same service as MCP.
    Resource cost: two GUI panels (no window), in-memory songs, a few small
    folders in an owned temp folder. No audio.
==============================================================================
*/
#include <catch2/catch_test_macros.hpp>
#include <agent/CollaborationProposals.h>
#include <agent/FocusedMusicalContext.h>
#include <agent/MusicalOptions.h>
#include <ui/ExploreOptionsPanel.h>
#include <ui/StylePacksPanel.h>
#include "f55_fixtures.h"

using namespace MusiqueBox;
using namespace F55Fixtures;

namespace {
struct Clean {
    Clean() { MusicalOptionStore::instance().clearForTests(); CollaborationWorkspace::instance().clearForTests(); }
    ~Clean() { MusicalOptionStore::instance().clearForTests(); CollaborationWorkspace::instance().clearForTests(); }
};

int itemIndex(juce::ComboBox& box, const juce::String& startsWith) {
    for (int i = 0; i < box.getNumItems(); ++i) if (box.getItemText(i).startsWith(startsWith)) return i;
    return -1;
}
} // namespace

TEST_CASE("F55 s3: Explore > Style pack asks the pack's own questions in words and shows the sounds before calculating", "[f55][gui]") {
    Clean clean; PackHome home;
    auto song = grooveSong();
    std::string sent;
    ExploreOptionsPanel panel(song, [&sent](const std::string& id) { sent = id; });
    panel.setSize(680, 780);
    panel.familyCombo().setSelectedId(ExploreOptionsPanel::kStylePackFamily, juce::sendNotificationSync);
    const int groove = itemIndex(panel.choice(0), "Straight Electronic Groove");
    REQUIRE(groove >= 0);
    REQUIRE(itemIndex(panel.choice(0), "Swung Small-Ensemble Comping") >= 0);
    panel.choice(0).setSelectedId(groove + 1, juce::sendNotificationSync);
    REQUIRE(panel.choiceQuestion(1) == "The part to change");
    REQUIRE(itemIndex(panel.choice(1), "Keys") >= 0);
    REQUIRE(panel.choiceQuestion(2).startsWith("How often the chords play"));
    REQUIRE(panel.choice(2).getText() == "Every half beat");           // the pack's default, as a word
    REQUIRE(panel.purposeText().contains("Written for: synth_pad"));
    for (size_t i = 0; i < 7; ++i) {
        INFO("row " << i);
        REQUIRE(panel.choice(i).isVisible());
        REQUIRE(panel.getLocalBounds().contains(panel.choice(i).getBounds()));
    }
    REQUIRE(panel.getLocalBounds().contains(panel.findButton().getBounds()));
    const auto revision = focusedSongRevision(song);
    panel.choice(1).setSelectedId(itemIndex(panel.choice(1), "Keys") + 1, juce::dontSendNotification);
    panel.findOptions();
    INFO(panel.statusText().toStdString());
    REQUIRE(panel.optionCombo().getNumItems() == 2);
    REQUIRE(panel.resultText().contains("Your tracks: Keys plays"));
    REQUIRE(panel.resultText().contains("Pack check - every note sits below the lead part: Yes"));
    REQUIRE(panel.resultText().contains("you decide by ear"));
    REQUIRE(focusedSongRevision(song) == revision);                  // finding options changes nothing
    panel.sendToReview();
    REQUIRE_FALSE(sent.empty());
    const auto* proposal = CollaborationWorkspace::instance().find(sent);
    REQUIRE(proposal != nullptr);
    REQUIRE(juce::String(proposal->generatorJson).contains("tocco.straight-electronic-groove"));
    const auto lines = describeProposalChanges(*proposal, song);
    REQUIRE(lines.front().find("Keys: replace 32 notes from beat 0 to beat 32 with") != std::string::npos);
    REQUIRE(focusedSongRevision(song) == revision);                  // sending to review changes nothing either
}

TEST_CASE("F55 s3: with no packs, Explore says where to get one and refuses to send a request", "[f55][gui]") {
    Clean clean;
    const auto empty = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("ToccoF55_empty_" + juce::Uuid().toString());
    REQUIRE(empty.getChildFile("installed").createDirectory());
    StylePackStore::instance().setRootsForTests(empty.getChildFile("shipped"), empty.getChildFile("installed"));
    auto song = grooveSong();
    ExploreOptionsPanel panel(song, {});
    panel.familyCombo().setSelectedId(ExploreOptionsPanel::kStylePackFamily, juce::sendNotificationSync);
    REQUIRE(panel.purposeText().contains("Options > Style Packs installs one"));
    panel.findOptions();
    REQUIRE(panel.statusText().contains("No style pack is chosen"));
    REQUIRE(MusicalOptionStore::instance().countFor(song.projectId) == 0);
    StylePackStore::instance().setRootsForTests({}, {});
    empty.deleteRecursively();
}

TEST_CASE("F55 s3: Options > Style Packs describes a pack in words, installs, explains removal, and lists every refusal", "[f55][gui]") {
    PackHome home;
    StylePacksPanel panel;
    panel.setSize(640, 640);
    REQUIRE(panel.packCombo().getNumItems() >= 2);
    REQUIRE(panel.detailsText().contains("Made by:"));
    REQUIRE(panel.detailsText().contains("Licence:"));
    REQUIRE(panel.detailsText().contains("Its choices:"));
    REQUIRE(panel.detailsText().contains("does not judge whether the result is good"));
    REQUIRE_FALSE(panel.removeButton().isEnabled());                 // shipped packs stay
    for (juce::Component* c : {static_cast<juce::Component*>(&panel.installFolderButton()), static_cast<juce::Component*>(&panel.installZipButton()),
                               static_cast<juce::Component*>(&panel.checkButton()), static_cast<juce::Component*>(&panel.removeButton())})
        REQUIRE(panel.getLocalBounds().contains(c->getBounds()));
    // A broken pack: every reason is shown, nothing installed.
    auto files = readFolder(shippedPacks().getChildFile("straight-electronic-groove"));
    auto root = packJson(files);
    root.getDynamicObject()->setProperty("id", "test.mine");
    root.getDynamicObject()->setProperty("license", "");
    setPackJson(files, root);
    const auto broken = home.root.getChildFile("broken"); writeFolder(broken, files);
    panel.installFrom(broken);
    REQUIRE(panel.statusText().contains("Not installed"));
    REQUIRE(panel.detailsText().contains("Everything the check found"));
    REQUIRE(panel.detailsText().contains("license"));
    // Fixed: installs, is chosen, can be removed, and removal is explained.
    root.getDynamicObject()->setProperty("license", "CC0-1.0");
    setPackJson(files, root);
    const auto fixed = home.root.getChildFile("fixed"); writeFolder(fixed, files);
    panel.installFrom(fixed);
    INFO(panel.statusText().toStdString());
    REQUIRE(panel.statusText().contains("Installed"));
    REQUIRE(panel.removeButton().isEnabled());
    panel.removeSelected();
    REQUIRE(panel.detailsText().contains("Notes you kept from it stay in your songs"));
    REQUIRE(StylePackStore::instance().find("test.mine") == nullptr);
}
