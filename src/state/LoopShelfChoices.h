/**
 * LoopShelfChoices: per-user favorites and the last 32 successfully auditioned
 * loops. GUI and MCP share this store and command. It never edits a song or its
 * Undo history. Small bounded file I/O is serialized off the audio thread;
 * corrupt settings are reported and preserved rather than silently overwritten.
 */
#pragma once
#include <common/AppPaths.h>
#include <state/Command.h>
#include <state/LoopFolderRegistry.h>
#include <juce_events/juce_events.h>
#include <mutex>

namespace MusiqueBox {

/** A read snapshot; recent is newest first. An error means neither list is known. */
struct LoopShelfSnapshot {
    juce::StringArray favorites, recent;
    juce::String error;
    bool matches(const juce::String& key, const juce::String& view) const {
        return view == "favorites" ? favorites.contains(key)
             : view == "recent" ? recent.contains(key) : true;
    }
};

class LoopShelfChoices {
public:
    /** Installed choices survive relocation; user choices retain folder identity,
        regardless of catalog order or filename collisions in another folder. */
    static juce::String keyForFile(const juce::File& file) {
        return keyForFile(file, file.getParentDirectory() == LoopFolderRegistry::starterFolder());
    }
    /** A scanned catalog already knows source ownership; avoid per-row disk probes. */
    static juce::String keyForFile(const juce::File& file, bool starter) {
        auto path = file.getFullPathName().replaceCharacter('\\', '/');
        auto name = file.getFileName();
       #if JUCE_WINDOWS
        path = path.toLowerCase();
        name = name.toLowerCase();
       #endif
        return starter ? "starter:" + name : "user:" + path;
    }
    /** Resolve without creating directories: a query has no persisted effects. */
    static juce::File settingsFile() {
        return toccoApplicationDataDirectory().getChildFile("loop_shelf_choices.json");
    }
    /** Async notification only; listeners are added/removed on the message thread. */
    static juce::ChangeBroadcaster& changes() {
        static juce::ChangeBroadcaster broadcaster;
        return broadcaster;
    }
    /** Read one bounded snapshot, never from the audio callback. */
    static LoopShelfSnapshot read() {
        const std::lock_guard<std::mutex> lock(mutex());
        return readUnlocked();
    }
    /** Atomic favorite edit. previous is returned only for a successful commit. */
    static bool favorite(const juce::String& key, bool enabled, bool& previous, juce::String& error) {
        const std::lock_guard<std::mutex> lock(mutex());
        auto state = readUnlocked();
        if (!validateKeyAndState(key, state, error)) return false;
        const bool before = state.favorites.contains(key);
        if (enabled) state.favorites.addIfNotAlreadyThere(key);
        else state.favorites.removeString(key);
        if (state.favorites.size() > 2048) { error = "Favorite limit reached (2048)."; return false; }
        if (!writeUnlocked(state, error)) return false;
        previous = before;
        return true;
    }
    /** Record only after a real preview has acquired playback ownership. */
    static bool remember(const juce::String& key, juce::String& error) {
        const std::lock_guard<std::mutex> lock(mutex());
        auto state = readUnlocked();
        if (!validateKeyAndState(key, state, error)) return false;
        state.recent.removeString(key);
        state.recent.insert(0, key);
        while (state.recent.size() > 32) state.recent.remove(32);
        return writeUnlocked(state, error);
    }
private:
    static std::mutex& mutex() { static std::mutex value; return value; }
    /** Validate persisted records before using any of them. */
    static bool readList(const juce::var& value, int limit, juce::StringArray& out) {
        const auto* array = value.getArray();
        if (!array || array->size() > limit) return false;
        for (const auto& item : *array) {
            if (!item.isString() || !validKey(item.toString())) return false;
            out.addIfNotAlreadyThere(item.toString());
        }
        return true;
    }
    static bool validKey(const juce::String& key) {
        return key.length() > 5 && key.length() <= 4096
            && (key.startsWith("starter:") || key.startsWith("user:"));
    }
    static bool validateKeyAndState(const juce::String& key, const LoopShelfSnapshot& state, juce::String& error) {
        error = state.error;
        if (error.isEmpty() && !validKey(key)) error = "Invalid loop choice identity.";
        return error.isEmpty();
    }
    /** Called under the store mutex; a malformed file is never an empty success. */
    static LoopShelfSnapshot readUnlocked() {
        LoopShelfSnapshot state;
        const auto file = settingsFile();
        try {
            if (!file.exists()) return state;
            juce::var parsed;
            const bool sized = file.existsAsFile() && file.getSize() <= 1024 * 1024;
            const auto result = sized ? juce::JSON::parse(file.loadFileAsString(), parsed)
                                      : juce::Result::fail("Oversized or unreadable settings");
            if (result.wasOk() && static_cast<int>(parsed.getProperty("version", 0)) == 1
                && readList(parsed.getProperty("favorites", {}), 2048, state.favorites)
                && readList(parsed.getProperty("recent", {}), 32, state.recent)) return state;
        } catch (...) {
            state.favorites.clear(); state.recent.clear();
            state.error = "Exception reading loop favorites/recent choices: " + file.getFullPathName();
            return state;
        }
        state.favorites.clear(); state.recent.clear();
        state.error = "Cannot read loop favorites/recent choices: " + file.getFullPathName();
        return state;
    }
    /** Stage then replace the single record; no source files are ever touched. */
    static bool writeUnlocked(const LoopShelfSnapshot& state, juce::String& error) {
        const auto file = settingsFile();
        try {
            juce::DynamicObject::Ptr data = new juce::DynamicObject();
            data->setProperty("version", 1);
            data->setProperty("favorites", juce::var(state.favorites));
            data->setProperty("recent", juce::var(state.recent));
            const auto json = juce::JSON::toString(juce::var(data.get()));
            if (json.getNumBytesAsUTF8() > 1024 * 1024) {
                error = "Loop favorites/recent choices exceed the 1 MiB settings limit.";
                return false;
            }
            if (file.getParentDirectory().createDirectory().wasOk()) {
                juce::TemporaryFile staged(file);
                if (staged.getFile().replaceWithText(json)
                    && staged.overwriteTargetFileWithTemporary()) {
                    changes().sendChangeMessage();
                    return true;
                }
            }
        } catch (...) {
            error = "Exception saving loop favorites/recent choices: " + file.getFullPathName();
            return false;
        }
        error = "Could not save loop favorites/recent choices: " + file.getFullPathName();
        return false;
    }
};

/** Shared UI/agent preference command. Inverse favorite edits are explicit;
    the song's Undo remains reserved for musical edits such as insertion. */
class SetLoopFavoriteCommand : public Command {
public:
    SetLoopFavoriteCommand(juce::String key, bool enabled) : mKey(std::move(key)), mEnabled(enabled) {}
    bool execute(ProjectState&) override {
        mExecuted = LoopShelfChoices::favorite(mKey, mEnabled, mPrevious, mError);
        return mExecuted;
    }
    bool undo(ProjectState&) override {
        bool ignored = false;
        return mExecuted && LoopShelfChoices::favorite(mKey, mPrevious, ignored, mError);
    }
    std::string getName() const override { return "Set loop favorite"; }
    std::string getErrorMessage() const override { return mError.toStdString(); }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }
private:
    juce::String mKey, mError;
    bool mEnabled, mPrevious{false}, mExecuted{false};
};

} // namespace MusiqueBox
