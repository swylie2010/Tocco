/** F52 owned loop packs. A manifest names every copied byte by SHA-256.
 * Validation and decoding happen on JobQueue, never on the audio/UI thread.
 * Publication is a directory rename; removal retires only an owned pack.
 * Project media and the original supplied folder are never removed.
 */
#pragma once
#include <state/Command.h>
#include <engine/JobQueue.h>
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>

namespace MusiqueBox {
/** Returned folders are published packs only; staging/retired content is hidden. */
std::vector<juce::File> installedLoopPackFolders();
bool isInstalledLoopPackFolder(const juce::File& loops);
juce::String libraryPackId(const juce::File& loops);
/** Compact read-only details, including missing manifest status. */
juce::var listLibraryPacks(int offset = 0, int limit = 24);
juce::ChangeBroadcaster& libraryPackChanges();
/** Worker-only operations; inspect and install share the exact same validator. */
juce::var inspectLibraryPack(const juce::File&, const std::function<bool()>& cancelled = {});
juce::var installLibraryPack(const juce::File&, const std::function<bool()>& cancelled = {});
juce::var updateLibraryPack(const juce::File&, const std::function<bool()>& cancelled = {});
juce::var removeLibraryPack(const juce::String& id);

/** Library changes are separate from song Undo. Removal keeps a retired copy
 * whose path is returned for reinstallation; callers never delete that copy. */
class LibraryPackCommand : public DescriptiveCommand {
public:
    using Delivery = std::function<void(const Job&)>;
    LibraryPackCommand(std::string action, std::string target, Delivery delivery = {})
        : mAction(std::move(action)), mTarget(std::move(target)), mDelivery(std::move(delivery)) {}
    bool execute(ProjectState&) override;
    bool undo(ProjectState&) override { mErrorMsg = "Use install/remove pack; the song's Undo history is unchanged."; return false; }
    std::string getName() const override { return "Library Pack"; }
    std::string getCreatedId() const override { return mJob; }
    std::string getResultMessage() const override { return "Library " + mAction + " queued (" + mJob + ")."; }
    bool affectsTracks() const override { return false; }
    bool affectsMidiNotes() const override { return false; }
private:
    std::string mAction, mTarget, mJob;
    Delivery mDelivery;
};

/** Register/unregister a user folder through the same registry as the browser.
 * Only the registry changes; source files and song Undo are untouched. */
class LibraryFolderCommand : public DescriptiveCommand {
public:
    LibraryFolderCommand(std::string action, std::string path)
        : mAction(std::move(action)), mPath(std::move(path)) {}
    bool execute(ProjectState&) override;
    bool undo(ProjectState&) override { mErrorMsg = "Use register/unregister folder; song Undo is unchanged."; return false; }
    std::string getName() const override { return "Library Folder"; }
    std::string getCreatedId() const override { return mJob; }
    std::string getResultMessage() const override { return "Library folder " + mAction + " queued (" + mJob + ")."; }
    bool affectsTracks() const override { return false; }
    bool affectsMidiNotes() const override { return false; }
private:
    std::string mAction, mPath, mJob;
};
}
