/**
 * GeneratedAudioCleanup.cpp -- see GeneratedAudioCleanup.h for what and why.
 *
 * The order of work is the order of trust: first find the few files that COULD go (generated,
 * old enough), then try every way something could still point at them, and only then move what
 * is left. Any doubt on the way -- a file that will not read, a song with the tick off -- stops
 * the whole tidy before a single file moves.
 */
#include <state/GeneratedAudioCleanup.h>
#include <state/PathUtils.h>
#include <common/AppLogger.h>
#include <regex>
#include <set>
#if JUCE_WINDOWS
#include <windows.h>
#endif

namespace MusiqueBox {
namespace {

constexpr juce::int64 kLargestFileToRecycle = 1024LL * 1024 * 1024;  // Windows deletes, not recycles, past its bin size
constexpr juce::int64 kLargestTextToSearch = 64LL * 1024 * 1024;     // the same cap the Undo/job readers use
constexpr int kMostFilesToSearch = 5000;

RecycleBinMove& activeMove() {
    static RecycleBinMove move;   // empty = the real Recycle Bin
    return move;
}

std::string lower(const juce::String& s) { return s.toLowerCase().toStdString(); }

/** Only what the AI service writes: gjob_<hex>.wav. Anything else in the folder is someone else's. */
bool isGeneratedSoundName(const juce::String& name) {
    static const std::regex pattern("^gjob_[0-9a-f]+\\.wav$", std::regex::icase);
    return std::regex_match(name.toStdString(), pattern);
}

/** Step 1: the generated sounds old enough that they could go. */
juce::Array<juce::File> filesThatCouldGo(const juce::File& generated, juce::Time now) {
    juce::Array<juce::File> could;
    for (const auto& file : generated.findChildFiles(juce::File::findFiles, false, "*.wav")) {
        if (file.isSymbolicLink() || !isGeneratedSoundName(file.getFileName())) continue;
        const auto made = (std::max)(file.getLastModificationTime(), file.getCreationTime());   // (std::max): windows.h defines a max macro
        if (now - made < juce::RelativeTime::days(kGeneratedAudioKeepDays)) continue;  // maybe a take kept for later
        could.add(file);
    }
    return could;
}

/** The names (lower case) of every file this song, its Undo and the running jobs point at. */
std::set<std::string> namesHeldInMemory(const GeneratedAudioCleanupRequest& request) {
    std::set<std::string> names;
    // By NAME, not full path: a reference that does not resolve still keeps its file.
    auto keep = [&names](const std::string& ref) {
        if (!ref.empty()) names.insert(lower(juce::String(ref).replaceCharacter('\\', '/').fromLastOccurrenceOf("/", false, false)));
    };
    forEachAssetRef(request.song, [&keep](const std::string& ref, const AssetRefSite&) { keep(ref); });
    std::vector<std::string> undo;
    request.history.collectReferencedFiles(undo, request.song);
    for (const auto& ref : undo) keep(ref);
    // A job's result may be a path or a JSON blob holding several; take every sound name in it.
    static const std::regex soundName("gjob_[0-9a-f]+\\.wav", std::regex::icase);
    for (const auto& ref : request.filesStillBeingMade)
        for (std::sregex_iterator it(ref.begin(), ref.end(), soundName), end; it != end; ++it) names.insert(lower(it->str()));
    return names;
}

bool looksLikeSongText(const juce::File& file) {
    for (const char* ext : {".tocco", ".json", ".mbx", ".autosave"})
        if (file.getFileName().endsWithIgnoreCase(ext)) return true;
    return false;
}

/** A song file and the files that sit beside it: autosave, Undo history, job history. */
void addSongAndSidecars(const juce::File& song, juce::Array<juce::File>& out) {
    const auto dir = song.getParentDirectory();
    const auto stem = song.getFileNameWithoutExtension();
    // The app writes "<song>.tocco.tocco.autosave" (review finding 5); the plain form is kept too.
    for (const auto& f : { song, dir.getChildFile(song.getFileName() + ".autosave"),
                           dir.getChildFile(song.getFileName() + ".tocco.autosave"),
                           dir.getChildFile(stem + ".undo.json"), dir.getChildFile(stem + ".jobs.json") })
        if (f.existsAsFile()) out.addIfNotAlreadyThere(f);
}

/** Every file that might mention a generated sound by name (see the header's list). */
juce::Array<juce::File> filesThatMightMentionOne(const juce::File& folder, const std::vector<std::string>& otherSongs) {
    juce::Array<juce::File> out;
    for (const auto& f : folder.findChildFiles(juce::File::findFiles, false))
        if (looksLikeSongText(f)) out.addIfNotAlreadyThere(f);
    for (const auto& f : folder.getChildFile(".backups").findChildFiles(juce::File::findFiles, false))
        if (looksLikeSongText(f)) out.addIfNotAlreadyThere(f);
    for (const auto& dir : folder.findChildFiles(juce::File::findDirectories, false, "*.versions"))
        for (const auto& f : dir.findChildFiles(juce::File::findFiles, true, "*.json")) out.addIfNotAlreadyThere(f);
    // F72 (cleanup review finding 10): a save that was cut off leaves its newer song, Undo and job
    // files in ".<song>.save-<id>" (project.new, undo.new, jobs.new, rollback copies). Opening the
    // song names that folder for the person; a sound only it mentions must not be tidied away.
    // Its media/ copies are sounds, not text, and are left out.
    for (const auto& dir : folder.findChildFiles(juce::File::findDirectories, false, ".*.save-*")) {
        for (const auto& f : dir.findChildFiles(juce::File::findFiles, false, "*.new")) out.addIfNotAlreadyThere(f);
        for (const auto& f : dir.getChildFile("rollback").findChildFiles(juce::File::findFiles, false)) out.addIfNotAlreadyThere(f);
    }
    for (const auto& path : otherSongs)
        if (juce::File::isAbsolutePath(path)) addSongAndSidecars(juce::File(path), out);
    return out;
}

/** The tick, written off, in a saved song. JUCE writes `"enable_storage_cleanup": false`. */
bool saysCleanupIsOff(const std::string& lowered) {
    static const std::regex off("\"enable_storage_cleanup\"\\s*:\\s*false");
    return std::regex_search(lowered, off);
}

/**
 * Step 2b: read each file and keep any sound whose name appears in it.
 * Returns "" when every file was read, or the reason the whole tidy must stop.
 */
std::string keepWhatFilesMention(const juce::Array<juce::File>& texts, juce::Array<juce::File>& could) {
    if (texts.size() > kMostFilesToSearch) return "too many song files to check (" + std::to_string(texts.size()) + ")";
    for (const auto& text : texts) {
        if (text.getSize() > kLargestTextToSearch) return "too big to read: " + text.getFullPathName().toStdString();
        juce::MemoryBlock bytes;
        if (!text.loadFileAsData(bytes)) return "could not read: " + text.getFullPathName().toStdString();
        // createStringFromData reads a UTF-16 byte-order mark as the loader does (review finding 2).
        const auto lowered = lower(juce::String::createStringFromData(bytes.getData(), static_cast<int>(bytes.getSize())));
        if (saysCleanupIsOff(lowered)) return "cleanup is turned off in " + text.getFullPathName().toStdString();
        for (int i = could.size(); --i >= 0;)
            if (lowered.find(lower(could[i].getFileName())) != std::string::npos) could.remove(i);
    }
    return {};
}

/**
 * The names this tidy has already moved once, kept in `.generated/.moved-to-recycle-bin.txt`.
 * A name found here AND back in the folder was restored by hand, so it is never moved again
 * (review finding 3: a restored file keeps its old date and would otherwise go straight back).
 */
juce::File movedListFile(const juce::File& generated) { return generated.getChildFile(".moved-to-recycle-bin.txt"); }

std::set<std::string> namesMovedBefore(const juce::File& generated) {
    juce::StringArray lines;
    movedListFile(generated).readLines(lines);
    std::set<std::string> names;
    for (const auto& line : lines)
        if (line.trim().isNotEmpty()) names.insert(lower(line.trim()));
    return names;
}

/** A move that did not happen takes its name back out (review round 2, R2-1), so a sound refused
 *  once -- a locked file, a USB drive, a test run -- can still be tidied later. An empty list goes. */
void forgetMoved(const juce::File& generated, const juce::String& name) {
    juce::StringArray lines;
    movedListFile(generated).readLines(lines);
    for (int i = lines.size(); --i >= 0;)
        if (lines[i].trim().equalsIgnoreCase(name)) { lines.remove(i); break; }   // the line just added
    lines.removeEmptyStrings();
    if (lines.isEmpty()) movedListFile(generated).deleteFile();
    else movedListFile(generated).replaceWithText(lines.joinIntoString("\n") + "\n");
}

GeneratedAudioCleanupResult skipped(const std::string& why) {
    GeneratedAudioCleanupResult result;
    result.skippedBecause = why;
    writeGlobalAppLog("STORAGE_GC", "Generated audio cleanup did nothing: " + why);
    return result;
}

/** Step 3: move what is left, one at a time; a file that will not move stays exactly where it is. */
void moveEach(const juce::Array<juce::File>& going, GeneratedAudioCleanupResult& result) {
    const RecycleBinMove move = activeMove() ? activeMove() : RecycleBinMove(moveToRecycleBin);
    for (const auto& file : going) {
        const auto bytes = file.getSize();
        // The name is written down BEFORE the move: if writing fails, the file is not moved, so a
        // file can never leave without the record that stops it leaving a second time.
        const bool noted = movedListFile(file.getParentDirectory()).appendText(file.getFileName() + "\n");
        const bool gone = noted && move(file) && !file.exists();
        if (noted && !gone) forgetMoved(file.getParentDirectory(), file.getFileName());
        (gone ? result.moved : result.couldNotMove).add(file);
        if (gone) result.movedBytes += bytes;
        writeGlobalAppLog("STORAGE_GC", std::string(gone ? "moved to the Recycle Bin: " : "could not move, kept: ")
                                            + file.getFullPathName().toStdString());
    }
}

} // namespace

#if JUCE_WINDOWS
namespace {

/** A subst drive (`subst X: C:\dir`) reports itself as fixed, but Windows deletes from it outright. */
bool isSubstDrive(const juce::String& letterAndColon) {
    wchar_t target[1024] = {};
    if (QueryDosDeviceW(letterAndColon.toWideCharPointer(), target, 1024) == 0) return true;   // cannot tell: unsafe
    return juce::String(target).startsWith(R"(\??\)");
}

/** A DWORD under HKEY_CURRENT_USER, or 0 when it is not there. */
DWORD userSetting(const juce::String& key, const wchar_t* name) {
    DWORD value = 0, size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, key.toWideCharPointer(), name, RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS)
        return 0;
    return value;
}

/** This drive's bin is set to "remove files immediately", or a policy turns bins off. */
bool binDeletesImmediately(const juce::String& root) {
    wchar_t volume[MAX_PATH] = {};
    if (!GetVolumeNameForVolumeMountPointW(root.toWideCharPointer(), volume, MAX_PATH)) return true;
    const auto guid = juce::String(volume).fromFirstOccurrenceOf("{", true, false).upToFirstOccurrenceOf("}", true, false);
    if (guid.isEmpty()) return true;
    const juce::String explorer(R"(Software\Microsoft\Windows\CurrentVersion\)");
    return userSetting(explorer + R"(Explorer\BitBucket\Volume\)" + guid, L"NukeOnDelete") != 0
        || userSetting(explorer + R"(Policies\Explorer)", L"NoRecycleFiles") != 0;
}

/** An online-only OneDrive file: removing it locally can remove it everywhere, with no bin copy. */
bool isCloudPlaceholder(const juce::File& file) {
    const DWORD attributes = GetFileAttributesW(file.getFullPathName().toWideCharPointer());
    if (attributes == INVALID_FILE_ATTRIBUTES) return true;
    return (attributes & (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS)) != 0;
}

} // namespace
#endif

bool moveToRecycleBin(const juce::File& file) {
#if JUCE_WINDOWS
    // Every refusal below is a place Windows would DELETE instead of recycling (review finding 4).
    const auto path = file.getFullPathName();
    if (path.length() < 3 || path[1] != ':') return false;                  // a network path (\\server\...) has no Recycle Bin
    const auto root = path.substring(0, 3);
    if (GetDriveTypeW(root.toWideCharPointer()) != DRIVE_FIXED) return false;  // nor does a USB stick
    if (isSubstDrive(path.substring(0, 2)) || binDeletesImmediately(root) || isCloudPlaceholder(file)) return false;
    if (file.getSize() > kLargestFileToRecycle) return false;
    return file.moveToTrash() && !file.exists();
#else
    juce::ignoreUnused(file);
    return false;   // Tocco ships for Windows; elsewhere, keeping is the safe answer
#endif
}

ScopedRecycleBinForTests::ScopedRecycleBinForTests(RecycleBinMove move) : mPrevious(activeMove()) { activeMove() = std::move(move); }
ScopedRecycleBinForTests::~ScopedRecycleBinForTests() { activeMove() = mPrevious; }

std::string GeneratedAudioCleanupResult::message() const {
    if (moved.isEmpty() && couldNotMove.isEmpty()) return {};
    std::string text;
    if (!moved.isEmpty())
        text = "Moved " + std::to_string(moved.size()) + " unused generated sound" + (moved.size() == 1 ? "" : "s") + " ("
             + juce::File::descriptionOfSizeInBytes(movedBytes).toStdString() + ") to the Recycle Bin.";
    if (!couldNotMove.isEmpty())
        text += std::string(text.empty() ? "" : " ") + std::to_string(couldNotMove.size()) + " unused generated sound"
              + (couldNotMove.size() == 1 ? " could" : "s could") + " not be moved and stayed where " + (couldNotMove.size() == 1 ? "it was." : "they were.");
    return text;
}

GeneratedAudioCleanupResult tidyGeneratedAudio(const GeneratedAudioCleanupRequest& request) {
    if (!request.song.enableStorageCleanup) return skipped("the song has it turned off");
    if (request.song.projectFilePath.empty()) return skipped("the song has not been saved");
    const auto folder = juce::File(request.song.projectFilePath).getParentDirectory();
    const auto generated = folder.getChildFile(".generated");
    if (!generated.isDirectory() || generated.isSymbolicLink()) return skipped("no generated audio folder");

    auto could = filesThatCouldGo(generated, request.now);
    GeneratedAudioCleanupResult result;
    result.checked = true;
    if (could.isEmpty()) return result;
    const int before = could.size();
    auto held = namesHeldInMemory(request);
    held.merge(namesMovedBefore(generated));
    for (int i = could.size(); --i >= 0;)
        if (held.count(lower(could[i].getFileName())) != 0) could.remove(i);
    const auto stop = keepWhatFilesMention(filesThatMightMentionOne(folder, request.otherSongFiles), could);
    if (!stop.empty()) return skipped(stop);
    result.keptBecauseInUse = before - could.size();
    moveEach(could, result);
    return result;
}

} // namespace MusiqueBox
