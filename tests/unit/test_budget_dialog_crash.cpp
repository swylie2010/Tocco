/** 2026-10-07, Sowily: "I remember it gave me a choice and I set it to 5 and boom. Gone."
 * The Assistance Budget dialog (reached from the Suggest menus) was owned twice: a
 * unique_ptr moved into its own close callback, AND enterModalState(..., true) told
 * JUCE to delete it on dismissal -- so closing it deleted the window twice.
 * Expected (hand-written): typing 5 and pressing OK sets the ceiling to 5, Cancel
 * changes nothing, and the process is still alive afterwards.
 */
#include <catch2/catch_test_macros.hpp>
#include <state/UndoStack.h>
#include <ui/MainComponent.h>
#include "TestFixtures.h"
#include "MessageDispatchProof.h"

using namespace MusiqueBox;

namespace {
juce::AlertWindow* openBudgetDialog(MainComponent& ui) {
    ui.promptServiceBudgetDialog();
    pumpProofMessages(50);
    auto* modal = juce::ModalComponentManager::getInstance()->getModalComponent(0);
    return dynamic_cast<juce::AlertWindow*>(modal);
}
} // namespace

TEST_CASE("Assistance Budget dialog closes without deleting itself twice", "[gui][budget_dialog]") {
    ProjectState song;
    song.serviceBudget = 10;
    auto engine = TestFixtures::makeEngine();
    UndoStack undo;
    auto ui = TestFixtures::makeMainComponent(song, *engine, undo);

    auto* dialog = openBudgetDialog(*ui);
    REQUIRE(dialog != nullptr);
    if (auto* editor = dialog->getTextEditor("budget")) editor->setText("5");
    dialog->exitModalState(1);                     // OK, exactly as Sowily did
    pumpProofMessages(200);
    CHECK(song.serviceBudget == 5);

    dialog = openBudgetDialog(*ui);                // a second time, then Cancel
    REQUIRE(dialog != nullptr);
    dialog->exitModalState(0);
    pumpProofMessages(200);
    CHECK(song.serviceBudget == 5);
    CHECK(juce::ModalComponentManager::getInstance()->getNumModalComponents() == 0);
}
