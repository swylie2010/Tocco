#pragma once

/*
==============================================================================
    LoopFolderRegistry.h -- where "the starter shelf" and "My folders" live.

    F52 stage 2: true multi-folder aggregation.

    WHAT THIS IS FOR
    ----------------
    Before this file, `LoopBrowserPanel` remembered exactly ONE folder
    (`%APPDATA%/Tocco/loop_folder.txt`), and picking a new one replaced it.
    `McpServer::executeListLoops` read that same single file independently, with
    its own copy of the installed-shelf fallback logic -- a second place the
    starter shelf's location could drift from the browser's answer (Rule 21).

    This is the one place both surfaces resolve "the starter shelf" and read/
    write "the registered My folders" list. Neither concept is exclusive: the
    starter shelf is always present and is never registered or removable; a My
    folder is added, removed and rescanned, none of which ever touches a file
    on disk outside this registry's own small JSON record.

    THREADING
    ---------
    Every function here does file I/O (a small JSON read/write or a directory
    probe) and must not be called from the audio thread.
==============================================================================
*/

#include <common/AppPaths.h>

#include <juce_core/juce_core.h>

#include <algorithm>
#include <vector>

namespace MusiqueBox {

std::vector<juce::File> installedLoopPackFolders();

class LoopFolderRegistry {
public:
    /**
     * The installed starter shelf for this process.
     *
     * Checks the isolation override first -- cheap, one file existence probe,
     * re-checked every call so a test or the Check My Controls harness can
     * point an already-running process at an empty folder without a relaunch.
     * Falls back to the real installed location, which IS expensive to resolve
     * (it can cross an antivirus/filesystem boundary) and is therefore cached
     * for the life of the process, exactly as it always has been.
     */
    static juce::File starterFolder() {
        const juce::File overrideFile = starterOverrideFile();
        if (overrideFile.existsAsFile()) {
            const juce::File named(overrideFile.loadFileAsString().trim());
            if (named.isDirectory()) return named;
        }
        return installedShelf();
    }

    /**
     * The registered "My folders", in the order they were added.
     *
     * Reads `loop_user_folders.json`. When that file does not exist yet, this
     * migrates Sowily's one pre-F52 setting (`loop_folder.txt`) as a single
     * entry, but only in memory -- it writes nothing back, so a plain read
     * never has a surprising side effect. The first `addUserFolder`/
     * `removeUserFolder` call persists the list forward from there.
     */
    static std::vector<juce::File> userFolders() {
        const juce::ScopedLock lock(registryMutex());
        const juce::File registry = registryFile();
        if (registry.existsAsFile()) return readRegistry(registry);
        return migrateLegacySetting();
    }

    /** Both surfaces aggregate user folders and atomically published packs. */
    static std::vector<juce::File> libraryFolders() {
        auto folders = userFolders();
        for (const auto& pack : installedLoopPackFolders())
            if (std::find(folders.begin(), folders.end(), pack) == folders.end()) folders.push_back(pack);
        return folders;
    }

    /** Registers `folder`. Already-registered and the starter folder itself are
        silent no-ops (true), never duplicated. False + a reason for anything
        that is not a real directory a person can browse. */
    static bool addUserFolder(const juce::File& folder, juce::String& error) {
        const juce::ScopedLock lock(registryMutex());
        if (!folder.isDirectory()) {
            error = "That folder does not exist: " + folder.getFullPathName();
            return false;
        }
        if (folder == starterFolder()) return true;   // already always present
        auto folders = userFolders();
        for (const auto& existing : folders)
            if (existing == folder) return true;       // already registered
        folders.push_back(folder);
        return writeRegistry(folders, error);
    }

    /** Unregisters `folder`. Never deletes anything on disk -- source files and
        any audio already copied into a song are untouched. A folder that was
        never registered is a no-op success. */
    static bool removeUserFolder(const juce::File& folder) {
        const juce::ScopedLock lock(registryMutex());
        auto folders = userFolders();
        const auto before = folders.size();
        folders.erase(std::remove(folders.begin(), folders.end(), folder), folders.end());
        if (folders.size() == before) return true;   // already gone
        juce::String ignored;
        return writeRegistry(folders, ignored);
    }

private:
    /** Serialize worker registration with GUI read/modify/write operations. */
    static juce::CriticalSection& registryMutex() { static juce::CriticalSection mutex; return mutex; }
    static juce::File installedShelf() {
        static const juce::File resolved = [] {
            auto installed = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                                 .getParentDirectory().getChildFile("assets").getChildFile("loops");
            return installed.isDirectory()
                ? installed
                : juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("loops");
        }();
        return resolved;
    }

    static juce::File appDataDirectory() {
        juce::File dir = toccoApplicationDataDirectory();
        if (!dir.exists()) dir.createDirectory();
        return dir;
    }

    static juce::File registryFile() { return appDataDirectory().getChildFile("loop_user_folders.json"); }
    static juce::File legacySavedFolderFile() { return appDataDirectory().getChildFile("loop_folder.txt"); }
    /** Read by `starterFolder()`; written only by tests and the Check My
        Controls child process, which each own an isolated app-data root. */
    static juce::File starterOverrideFile() {
        return appDataDirectory().getChildFile("starter_loop_folder_override.txt");
    }

    /** No My folder was ever registered before F52 s2's multi-folder work: the
        one remembered setting was either the starter shelf itself (nothing to
        migrate) or a folder a person actually chose (migrate it). */
    static std::vector<juce::File> migrateLegacySetting() {
        const juce::File legacy = legacySavedFolderFile();
        if (!legacy.existsAsFile()) return {};
        const juce::File remembered(legacy.loadFileAsString().trim());
        if (remembered == juce::File() || remembered == starterFolder()) return {};
        // N26: a folder that is gone is a stale setting, here a test folder from 2026-08-02.
        if (!remembered.isDirectory()) return {};
        return { remembered };
    }

    static std::vector<juce::File> readRegistry(const juce::File& registry) {
        std::vector<juce::File> folders;
        try {
            const juce::var parsed = juce::JSON::parse(registry);
            auto* top = parsed.getDynamicObject();
            auto* arr = top != nullptr && top->hasProperty("folders")
                            ? top->getProperty("folders").getArray() : nullptr;
            if (arr != nullptr)
                for (const auto& item : *arr) folders.emplace_back(item.toString());
        } catch (...) {
            // A registry that cannot be parsed is read as empty, never as a crash:
            // the starter shelf still works, and the honest state is "no My
            // folders known", not a fabricated guess at what they might have been.
        }
        return folders;
    }

    /** Atomic write, matching the pattern `LoopBrowserPanel::setUserMetadata`
        already uses for `loops_index.json`: stage to a temp file, then swap. */
    static bool writeRegistry(const std::vector<juce::File>& folders, juce::String& error) {
        juce::DynamicObject::Ptr root = new juce::DynamicObject();
        juce::Array<juce::var> paths;
        for (const auto& folder : folders) paths.add(folder.getFullPathName());
        root->setProperty("folders", juce::var(paths));

        const juce::File registry = registryFile();
        juce::TemporaryFile staged(registry);
        const bool written = staged.getFile().replaceWithText(juce::JSON::toString(juce::var(root.get()), true));
        if (!written || !staged.overwriteTargetFileWithTemporary()) {
            error = "Could not save the loop folder list in " + registry.getFullPathName();
            return false;
        }
        return true;
    }
};

}  // namespace MusiqueBox
