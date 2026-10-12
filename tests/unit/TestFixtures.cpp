/*
 * TestFixtures.cpp
 * =============================================================================
 * R27 sitting 1. The definitions for TestFixtures.h.
 *
 * Cost (Rule 28): constructs one AudioEngine or one MainComponent per call, on
 * the heap. It opens no files, renders no audio, and sizes nothing unless the
 * caller asks for a size. It adds nothing measurable to the suite's duration --
 * the objects it makes are the ones the tests were already making.
 * =============================================================================
 */

#include "TestFixtures.h"

#include <engine/AudioEngine.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <ui/MainComponent.h>

namespace MusiqueBox::TestFixtures {

std::unique_ptr<AudioEngine> makeEngine()
{
    return std::make_unique<AudioEngine>();
}

std::unique_ptr<MainComponent> makeMainComponent(ProjectState& project,
                                                 AudioEngine& engine,
                                                 UndoStack& undoStack,
                                                 MainComponentOptions options)
{
    auto component = std::make_unique<MainComponent>(project, engine, undoStack);

    if (options.detachAudioCallback)
        component->getDeviceManager().removeAudioCallback(component.get());

    if (options.width > 0 && options.height > 0)
        component->setSize(options.width, options.height);

    return component;
}

ScopedGlobalLogListener::ScopedGlobalLogListener(GlobalLogListener listener)
{
    setGlobalLogListener(std::move(listener));
}

ScopedGlobalLogListener::~ScopedGlobalLogListener()
{
    setGlobalLogListener(nullptr);
}

namespace {
/** The same files LoopBrowserPanel/LoopFolderRegistry write, resolved the same
    way they resolve them. */
juce::File savedLoopsFolderFile()
{
    return AudioEngine::getAppDataDirectory().getChildFile("loop_folder.txt");
}
juce::File savedLoopFoldersRegistryFile()
{
    return AudioEngine::getAppDataDirectory().getChildFile("loop_user_folders.json");
}
juce::File starterLoopsFolderOverrideFile()
{
    return AudioEngine::getAppDataDirectory().getChildFile("starter_loop_folder_override.txt");
}
}  // namespace

ScopedSavedLoopsFolder::ScopedSavedLoopsFolder()
{
    const juce::File saved = savedLoopsFolderFile();
    mExisted = saved.existsAsFile();
    if (mExisted) mPrevious = saved.loadFileAsString().toStdString();

    const juce::File registry = savedLoopFoldersRegistryFile();
    mRegistryExisted = registry.existsAsFile();
    if (mRegistryExisted) mRegistryPrevious = registry.loadFileAsString().toStdString();

    // F52 s2: LoopFolderRegistry::userFolders() migrates a real loop_folder.txt
    // setting into the aggregate; a test on Sowily's own machine must not have
    // his actual My-folder registration (or its pre-F52 predecessor) silently
    // join an assertion about a controlled fixture. Snapshotting is not enough
    // on its own -- clearing here, restoring in the destructor, is what makes
    // "the tests found here" mean the tests' own fixtures and nothing else.
    if (mExisted) saved.deleteFile();
    if (mRegistryExisted) registry.deleteFile();
}

ScopedSavedLoopsFolder::~ScopedSavedLoopsFolder()
{
    const juce::File saved = savedLoopsFolderFile();
    // Absent before means absent after: writing an empty file would leave the
    // panel resolving a folder named "", which is not the state it was found in.
    if (mExisted) saved.replaceWithText(juce::String(mPrevious));
    else if (saved.existsAsFile()) saved.deleteFile();

    const juce::File registry = savedLoopFoldersRegistryFile();
    if (mRegistryExisted) registry.replaceWithText(juce::String(mRegistryPrevious));
    else if (registry.existsAsFile()) registry.deleteFile();
}

ScopedStarterLoopsFolderOverride::ScopedStarterLoopsFolderOverride(const std::string& folderPath)
{
    const juce::File override_ = starterLoopsFolderOverrideFile();
    mExisted = override_.existsAsFile();
    if (mExisted) mPrevious = override_.loadFileAsString().toStdString();
    override_.getParentDirectory().createDirectory();
    override_.replaceWithText(juce::String(folderPath));
}

ScopedStarterLoopsFolderOverride::~ScopedStarterLoopsFolderOverride()
{
    const juce::File override_ = starterLoopsFolderOverrideFile();
    if (mExisted) override_.replaceWithText(juce::String(mPrevious));
    else if (override_.existsAsFile()) override_.deleteFile();
}

} // namespace MusiqueBox::TestFixtures

#include "MessageDispatchProof.h"
#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif
/** Deliver queued messages in this test process for a bounded time. */
void pumpProofMessages(int milliseconds) {
    const double deadline = juce::Time::getMillisecondCounterHiRes() + milliseconds;
    do {
#if JUCE_WINDOWS
        MSG message{};
        while (juce::Time::getMillisecondCounterHiRes() < deadline && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message); DispatchMessageW(&message);
        }
#elif JUCE_MODAL_LOOPS_PERMITTED
        juce::MessageManager::getInstance()->runDispatchLoopUntil(1);
#else
        FAIL("This platform needs a bounded native message pump for the loop GUI proof.");
#endif
        juce::Thread::sleep(1);
    } while (juce::Time::getMillisecondCounterHiRes() < deadline);
}
