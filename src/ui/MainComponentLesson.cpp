/** F78 reachable lesson window; all edits use the same command funnel as MCP. */
#include "MainComponent.h"
#include "LessonPanel.h"
namespace MusiqueBox {
void MainComponent::showLessonWindow() {
    if (!mLessonWindow) {
        juce::Component::SafePointer<MainComponent> safe(this);
        mLessonWindow=std::make_unique<HelpWindow>("Learn / Practice",[safe] { juce::MessageManager::callAsync([safe] { if(safe) safe->mLessonWindow.reset(); }); });
        auto* panel=new LessonPanel(mProject,mEngine,[safe](std::unique_ptr<Command> command,std::string* id) { return safe && safe->executeCommandWithGUIFeedback(std::move(command),id); });
        mLessonWindow->setContentOwned(panel,true); mLessonWindow->centreWithSize(840,800);
    }
    mLessonWindow->setVisible(true); mLessonWindow->toFront(true);
}
}
