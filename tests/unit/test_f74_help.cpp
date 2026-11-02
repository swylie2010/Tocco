/** F74 help workflow. Cost: small JUCE controls only, no MainComponent/engine,
 * filesystem or rendering. A bounded message pump delivers real text-change
 * callbacks; removing the callback must fail the search result assertion.
 */
#include <catch2/catch_test_macros.hpp>
#include <ui/HelpContentComponent.h>
#include "MessageDispatchProof.h"
#include <cstdlib>

using namespace MusiqueBox;

TEST_CASE("F74 help searches all words and offers recovery without files", "[f74][help]") {
    CHECK(searchHelpTopics("  SaVe   writable ").size() == 1);
    CHECK(helpText("save writable").contains("keep the song open"));
    CHECK(helpText("audio device").contains("Audio Settings"));
    CHECK(helpText("nonesuchxyz").contains("No matching help"));
    CHECK(searchHelpTopics("").size() == helpTopics().size());
    for (const auto* query : {"metronome", "count-in", "lesson", "plugin", "movie", "video"})
        CHECK_FALSE(searchHelpTopics(query).empty());
}

TEST_CASE("F74 visible search callback changes readable help results", "[f74][help][gui]") {
    HelpContentComponent content;
    REQUIRE(content.getNumChildComponents() == 2);
    auto* search = dynamic_cast<juce::TextEditor*>(content.getChildComponent(0));
    auto* results = dynamic_cast<juce::TextEditor*>(content.getChildComponent(1));
    REQUIRE(search != nullptr);
    REQUIRE(results != nullptr);
    CHECK(search->getTitle() == "Search Tocco Help");
    CHECK(results->isReadOnly());
    // Deliberate fault mode removes the actual production callback, then runs
    // the unchanged user-workflow assertions below. Never used by the app.
    if (std::getenv("TOCCO_F74_DISABLE_HELP_SEARCH")) search->onTextChange = nullptr;
    search->setText("save writable", true);
    pumpProofMessages(30);
    CHECK(results->getText() == helpText("save writable"));
    CHECK_FALSE(results->getText().contains("Record a vocal"));
    for (auto size : {juce::Point<int>(480, 320), juce::Point<int>(600, 530)}) {
        content.setSize(size.x, size.y);
        CHECK(content.getLocalBounds().contains(search->getBounds()));
        CHECK(content.getLocalBounds().contains(results->getBounds()));
        CHECK(results->getHeight() >= 200);
    }
}

TEST_CASE("F74 help text controls return Escape to their owning window", "[f74][help][gui]") {
    struct Window : juce::DocumentWindow {
        Window() : DocumentWindow("Help", juce::Colours::black, 0) {}
        void closeButtonPressed() override { closed = true; }
        bool closed{false};
    } window;
    auto* content = new HelpContentComponent();
    window.setContentOwned(content, true);
    for (int index = 0; index < 2; ++index) {
        auto* editor = dynamic_cast<juce::TextEditor*>(content->getChildComponent(index));
        REQUIRE(editor != nullptr);
        CHECK(editor->getWantsKeyboardFocus());
        window.closed = false;
        editor->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
        pumpProofMessages(30);
        CHECK(window.closed);
    }
}
