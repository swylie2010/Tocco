/*
==============================================================================
    MainComponentRemote.cpp -- F79 reachable Remote & Companion window;
    all edits route through MainComponent::executeCommandWithGUIFeedback.
==============================================================================
*/
#include "MainComponent.h"
#include "RemotePanel.h"

namespace MusiqueBox {

void MainComponent::showRemoteWindow() {
    if (!mRemoteWindow) {
        juce::Component::SafePointer<MainComponent> safe(this);
        mRemoteWindow = std::make_unique<HelpWindow>("Remote & Companion", [safe] {
            juce::MessageManager::callAsync([safe] {
                if (safe) safe->mRemoteWindow.reset();
            });
        });
        auto* panel = new RemotePanel(
            mProject, mEngine, mUndoStack,
            [safe](std::unique_ptr<Command> command, std::string* id) {
                return safe && safe->executeCommandWithGUIFeedback(std::move(command), id);
            });
        mRemoteWindow->setContentOwned(panel, true);
        mRemoteWindow->centreWithSize(880, 780);
    }
    mRemoteWindow->setVisible(true);
    mRemoteWindow->toFront(true);
}

} // namespace MusiqueBox
