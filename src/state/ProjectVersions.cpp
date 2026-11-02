/*
==============================================================================
    ProjectVersions.cpp -- the version store described in ProjectVersions.h.

    Reading order: small helpers (text, hashing, files) -> planning -> writing
    -> listing -> rename/delete -> restore. Every function that touches the
    disk catches what JUCE or the standard library can throw and turns it into
    a sentence, because a version that silently failed to save is the one
    Sowily finds out about only when he needs it.
==============================================================================
*/
#include "ProjectVersions.h"

#include <shadow/ShadowState.h>
#include <state/PathUtils.h>
#include <juce_cryptography/juce_cryptography.h>

#include <algorithm>
#include <map>
#include <mutex>
#include <set>

namespace MusiqueBox {
namespace {

constexpr juce::int64 kMaxVersionJsonBytes = 1024ll * 1024ll;
constexpr juce::int64 kMaxProjectJsonBytes = 512ll * 1024ll * 1024ll;

bool destinationPathSupported(const juce::File& file, const char* purpose, std::string& error)
{
#if JUCE_WINDOWS
    constexpr int kConservativeWin32PathLimit = 259;
    const int chars = file.getFullPathName().length();
    if (chars <= kConservativeWin32PathLimit) return true;
    error = "The version " + std::string(purpose) + " path is " + std::to_string(chars)
          + " characters, beyond this Windows installation's supported 259-character path limit: '"
          + file.getFullPathName().toStdString() + "'. Move or Save As the song to a shorter folder; nothing was changed.";
    return false;
#else
    juce::ignoreUnused(file, purpose, error);
    return true;
#endif
}

/** Windows installations without long-path support still have a 260-character
    Win32 file-name ceiling. Keep ordinary stores below it and refuse before
    copying any source bytes. */
bool versionPathsSupported(const VersionPlan& plan, std::string& error)
{
    if (!destinationPathSupported(
            plan.storeFolder.getChildFile("v000000").getChildFile("version.json"),
            "metadata", error)) return false;
    for (const auto& source : plan.sources) {
        if (source.entry.status != VersionMediaStatus::Kept) continue;
        if (!destinationPathSupported(
                plan.storeFolder.getChildFile("media").getChildFile(juce::String(std::string(64, 'f'))),
                "media", error)) return false;
    }
    return true;
}

juce::File chooseCompactStaging(const juce::File& store)
{
    // The former full UUID made otherwise valid 220-character stores fail only
    // while saving. Eight random hex characters are enough because existence is
    // checked and a fresh candidate is selected on collision.
    for (int attempt = 0; attempt < 32; ++attempt) {
        const auto token = juce::Uuid().toString().substring(0, 8);
        // A sibling avoids repeating the potentially long "song.tocco.versions"
        // component. Publication stays on the same volume, so directory rename is
        // still atomic.
        const auto candidate = store.getSiblingFile(".tv-" + token);
        if (!candidate.exists()) return candidate;
    }
    return {};
}

/** One lock for every store in the process. Writes are rare; clarity wins over throughput. */
std::mutex& storeMutex()
{
    static std::mutex m;
    return m;
}

std::string busySentence()
{
    return "A version is being saved or restored right now. Try again when it finishes.";
}

std::string hashFile(const juce::File& file)
{
    // juce::SHA256 streams the file; it does not load it whole.
    return juce::SHA256(file).toHexString().toStdString();
}

bool isHex64(const juce::String& name)
{
    return name.length() == 64 && name.containsOnly("0123456789abcdef");
}

juce::File mediaFolder(const juce::File& store) { return store.getChildFile("media"); }

juce::File versionFolder(const juce::File& store, const std::string& id)
{
    return store.getChildFile(juce::String(id));
}

std::string nowIso()
{
    return juce::Time::getCurrentTime().toISO8601(true).toStdString();
}

bool writeTextAtomically(const juce::File& file, const std::string& text, std::string& error)
{
    const auto longTemp = file.getSiblingFile(file.getFileName() + ".tmp-" + juce::Uuid().toString());
#if JUCE_WINDOWS
    const auto temp = longTemp.getFullPathName().length() <= 259
        ? longTemp : file.getSiblingFile(file.getFileName() + ".tmp");
#else
    const auto temp = longTemp;
#endif
    // The store lock serialises writers in this process. A stale compact temp
    // from a crashed writer is never evidence and may be replaced.
    if (temp.existsAsFile()) temp.deleteFile();
    // The bytes exactly as given. A text writer that "fixes" line endings changes
    // project.json after its hash was taken, and every restore would then call an
    // intact version damaged.
    bool written = false;
    {
        juce::FileOutputStream out(temp);
        written = out.openedOk() && out.write(text.data(), text.size());
        out.flush();
    }
    if (!written) {
        temp.deleteFile();
        error = "Could not write '" + file.getFullPathName().toStdString() + "'.";
        return false;
    }
    if (!temp.moveFileTo(file)) {
        temp.deleteFile();
        error = "Could not put '" + file.getFullPathName().toStdString() + "' in place.";
        return false;
    }
    return true;
}

/** A staging directory is itself the transaction, so files created inside it
    do not need another UUID-bearing sibling before they become visible. */
bool writeFreshStagedText(const juce::File& file, const std::string& text, std::string& error)
{
    bool written = false;
    {
        juce::FileOutputStream out(file);
        written = out.openedOk() && out.write(text.data(), text.size());
        out.flush();
    }
    if (written) return true;
    file.deleteFile();
    error = "Could not write '" + file.getFullPathName().toStdString() + "'.";
    return false;
}

bool readCappedText(const juce::File& file, juce::int64 cap, std::string& out, std::string& error)
{
    if (!file.existsAsFile()) {
        error = "'" + file.getFileName().toStdString() + "' is missing.";
        return false;
    }
    if (file.getSize() > cap) {
        error = "'" + file.getFileName().toStdString() + "' is larger than the safety limit.";
        return false;
    }
    out = file.loadFileAsString().toStdString();
    return true;
}

std::string kindName(AssetRefKind kind)
{
    switch (kind) {
        case AssetRefKind::Region: return "region";
        case AssetRefKind::Take: return "take";
        case AssetRefKind::SfzInstrument: return "instrument";
        case AssetRefKind::FrozenRender: return "frozen";
        case AssetRefKind::ReferenceTrack: return "reference_track";
        case AssetRefKind::Movie: return "movie";
    }
    return "region";
}

} // namespace

// ---------------------------------------------------------------------------
// Small public helpers
// ---------------------------------------------------------------------------

std::string versionMediaStatusToString(VersionMediaStatus status)
{
    switch (status) {
        case VersionMediaStatus::Kept: return "kept";
        case VersionMediaStatus::UnavailableWhenSaved: return "unavailable_when_saved";
        case VersionMediaStatus::InstrumentReference: return "instrument_reference";
    }
    return "kept";
}

VersionMediaStatus versionMediaStatusFromString(const std::string& text)
{
    if (text == "unavailable_when_saved") return VersionMediaStatus::UnavailableWhenSaved;
    if (text == "instrument_reference") return VersionMediaStatus::InstrumentReference;
    return VersionMediaStatus::Kept;
}

int ProjectVersion::unavailableCount() const
{
    return static_cast<int>(std::count_if(media.begin(), media.end(), [](const VersionMediaEntry& e) {
        return e.status == VersionMediaStatus::UnavailableWhenSaved;
    }));
}

juce::File versionStoreFolder(const ProjectState& project)
{
    if (project.projectFilePath.empty()) return {};
    const juce::File song(juce::String(project.projectFilePath));
    return song.getSiblingFile(song.getFileName() + ".versions");
}

std::string versionsNeedSavedSongSentence()
{
    return "Save the song first. A named version is kept beside the song's file, "
           "and this song has not been saved yet.";
}

bool isValidVersionId(const std::string& id)
{
    if (id.size() < 5 || id.size() > 7 || id[0] != 'v') return false;
    return std::all_of(id.begin() + 1, id.end(), [](char c) { return c >= '0' && c <= '9'; });
}

std::string validateVersionText(std::string& value, size_t maxChars, bool required, const char* what)
{
    value = juce::String::fromUTF8(value.c_str()).trim().toStdString();
    if (required && value.empty())
        return std::string("A version needs a ") + what + " -- something you will recognise later, like \"Vocal I like\".";
    const auto chars = static_cast<size_t>(juce::String::fromUTF8(value.c_str()).length());
    if (chars > maxChars)
        return std::string("The ") + what + " is " + std::to_string(chars) + " characters; the limit is "
             + std::to_string(maxChars) + ".";
    return {};
}

std::string versionSnapshotJson(const ProjectState& project)
{
    ProjectState musical = project;
    // Which regions happened to be selected is not part of the song.
    musical.selection = SelectionState{};
    return serializeProject(musical, 0.0, false);
}

// ---------------------------------------------------------------------------
// Planning (message thread)
// ---------------------------------------------------------------------------

namespace {

VersionPlan::Source describeReference(const std::string& ref, const AssetRefSite& site,
                                      const ProjectState& project)
{
    VersionPlan::Source source;
    source.entry.reference = ref;
    source.entry.kind = kindName(site.kind);
    if (site.kind == AssetRefKind::SfzInstrument) {
        source.entry.status = VersionMediaStatus::InstrumentReference;
        return source;
    }
    const auto file = resolveAssetPath(ref, project);
    if (file == juce::File() || !file.existsAsFile() || !isIngestableAssetKind(file)) {
        source.entry.status = VersionMediaStatus::UnavailableWhenSaved;
        return source;
    }
    source.file = file;
    source.entry.fileName = file.getFileName().toStdString();
    source.entry.bytes = file.getSize();
    return source;
}

} // namespace

VersionPlan planVersion(const ProjectState& project, std::string label, std::string note,
                        const std::string& origin)
{
    VersionPlan plan;
    plan.storeFolder = versionStoreFolder(project);
    if (plan.storeFolder == juce::File()) { plan.error = versionsNeedSavedSongSentence(); return plan; }
    plan.error = validateVersionText(label, kVersionLabelMaxChars, true, "name");
    if (plan.error.empty()) plan.error = validateVersionText(note, kVersionNoteMaxChars, false, "note");
    if (!plan.error.empty()) return plan;

    plan.label = label;
    plan.note = note;
    plan.origin = origin;
    plan.projectId = project.projectId;
    plan.projectJson = versionSnapshotJson(project);
    std::set<std::string> seen;
    forEachAssetRef(project, [&](const std::string& ref, const AssetRefSite& site) {
        if (ref.empty() || !seen.insert(ref).second) return;  // one entry per reference
        plan.sources.push_back(describeReference(ref, site, project));
    });
    plan.ok = true;
    return plan;
}

// ---------------------------------------------------------------------------
// Writing (worker thread)
// ---------------------------------------------------------------------------

namespace {

juce::var mediaEntryToVar(const VersionMediaEntry& e)
{
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("reference", juce::String(e.reference));
    o->setProperty("kind", juce::String(e.kind));
    o->setProperty("status", juce::String(versionMediaStatusToString(e.status)));
    o->setProperty("sha256", juce::String(e.sha256));
    o->setProperty("file_name", juce::String(e.fileName));
    o->setProperty("bytes", static_cast<juce::int64>(e.bytes));
    return juce::var(o.get());
}

VersionMediaEntry mediaEntryFromVar(const juce::var& v)
{
    VersionMediaEntry e;
    e.reference = v.getProperty("reference", "").toString().toStdString();
    e.kind = v.getProperty("kind", "").toString().toStdString();
    e.status = versionMediaStatusFromString(v.getProperty("status", "").toString().toStdString());
    e.sha256 = v.getProperty("sha256", "").toString().toStdString();
    e.fileName = v.getProperty("file_name", "").toString().toStdString();
    e.bytes = static_cast<std::int64_t>(static_cast<juce::int64>(v.getProperty("bytes", 0)));
    // A manifest is a file on disk and can be edited by anyone: a hash that is not a
    // hash would otherwise become a path component below.
    if (e.status == VersionMediaStatus::Kept && !isHex64(juce::String(e.sha256)))
        e.status = VersionMediaStatus::UnavailableWhenSaved;
    return e;
}

/** Keeps one sound: hashes it, and stages a copy unless the store already holds those bytes. */
bool keepOneSound(VersionPlan::Source& source, const juce::File& store, const juce::File& staging,
                  std::string& error)
{
    source.entry.sha256 = hashFile(source.file);
    const auto kept = mediaFolder(store).getChildFile(juce::String(source.entry.sha256));
    if (kept.existsAsFile() && hashFile(kept) == source.entry.sha256) return true;

    const auto staged = staging.getChildFile("media").getChildFile(juce::String(source.entry.sha256));
    if (staged.existsAsFile()) return true;  // two references to one sound in this version
    if (!staged.getParentDirectory().createDirectory() || !source.file.copyFileTo(staged)) {
        const auto free = staging.getBytesFreeOnVolume();
        const auto needed = source.file.getSize();
        if (free >= 0 && free < needed)
            error = "Not enough free space to copy '" + source.file.getFullPathName().toStdString()
                  + "' into the version (needs " + std::to_string(needed) + " bytes, "
                  + std::to_string(free) + " available).";
        else
            error = "Could not copy '" + source.file.getFullPathName().toStdString()
                  + "' into the version store. Check destination access and path length.";
        return false;
    }
    if (hashFile(staged) != source.entry.sha256) {
        error = "The copy of '" + source.entry.fileName + "' did not match the original; nothing was saved.";
        return false;
    }
    return true;
}

bool keepAllSounds(VersionPlan& plan, const juce::File& staging, const std::function<bool()>& isCancelled,
                   const std::function<void(float)>& onProgress, bool& cancelled, std::string& error)
{
    std::int64_t total = 1, done = 0;
    for (const auto& s : plan.sources) total += s.entry.bytes;
    for (auto& source : plan.sources) {
        if (isCancelled && isCancelled()) { cancelled = true; return false; }
        if (source.entry.status != VersionMediaStatus::Kept) continue;
        if (!keepOneSound(source, plan.storeFolder, staging, error)) return false;
        done += source.entry.bytes;
        if (onProgress) onProgress(0.9f * static_cast<float>(done) / static_cast<float>(total));
    }
    return true;
}

int nextVersionNumber(const juce::File& store)
{
    int next = 1;
    const auto counter = juce::JSON::parse(store.getChildFile("versions.json"));
    next = std::max(next, static_cast<int>(counter.getProperty("next_version_number", 1)));
    // A counter file that was lost or rolled back must still never hand out a used id.
    for (const auto& child : store.findChildFiles(juce::File::findDirectories, false, "v*")) {
        const auto id = child.getFileName().toStdString();
        if (isValidVersionId(id)) next = std::max(next, std::stoi(id.substr(1)) + 1);
    }
    return next;
}

std::string idForNumber(int number)
{
    return "v" + juce::String(number).paddedLeft('0', 4).toStdString();
}

juce::var versionToManifest(const ProjectVersion& v)
{
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("schema_version", 1);
    o->setProperty("id", juce::String(v.id));
    o->setProperty("number", v.number);
    o->setProperty("label", juce::String(v.label));
    o->setProperty("note", juce::String(v.note));
    o->setProperty("created_at", juce::String(v.createdAtIso));
    o->setProperty("origin", juce::String(v.origin));
    o->setProperty("project_id", juce::String(v.projectId));
    o->setProperty("revision", juce::String(v.revision));
    juce::Array<juce::var> media;
    for (const auto& e : v.media) media.add(mediaEntryToVar(e));
    o->setProperty("media", media);
    return juce::var(o.get());
}

ProjectVersion versionFromPlan(const VersionPlan& plan, int number)
{
    ProjectVersion v;
    v.number = number;
    v.id = idForNumber(number);
    v.label = plan.label;
    v.note = plan.note;
    v.origin = plan.origin;
    v.createdAtIso = nowIso();
    v.projectId = plan.projectId;
    v.revision = juce::SHA256(plan.projectJson.data(), plan.projectJson.size()).toHexString().toStdString();
    for (const auto& s : plan.sources) {
        v.media.push_back(s.entry);
        if (s.entry.status == VersionMediaStatus::Kept) v.keptBytes += s.entry.bytes;
    }
    return v;
}

/** Moves staged sounds into media/ and the staged version into vNNNN, in that order,
    so a version is never visible before every sound it names is in place. */
bool commitStaged(const juce::File& store, const juce::File& staging, const ProjectVersion& v, std::string& error)
{
    const auto media = mediaFolder(store);
    if (!media.isDirectory() && !media.createDirectory()) { error = "Could not create the version store's media folder."; return false; }
    for (const auto& staged : staging.getChildFile("media").findChildFiles(juce::File::findFiles, false)) {
        const auto target = media.getChildFile(staged.getFileName());
        if (target.existsAsFile()) target.deleteFile();  // same name = same bytes; repairs a damaged copy
        if (!staged.moveFileTo(target)) { error = "Could not place a kept sound in the version store."; return false; }
    }
    if (!staging.getChildFile("version").moveFileTo(versionFolder(store, v.id))) {
        error = "Could not make version " + v.id + " visible.";
        return false;
    }
    juce::DynamicObject::Ptr counter = new juce::DynamicObject();
    counter->setProperty("schema_version", 1);
    counter->setProperty("next_version_number", v.number + 1);
    if (!writeTextAtomically(store.getChildFile("versions.json"),
                             juce::JSON::toString(juce::var(counter.get())).toStdString(), error)) {
        // Publication is transactional to the visible version set. Kept media is
        // content-addressed and may safely remain for cleanup/reuse, but a version
        // whose counter could not commit must not appear to have been saved.
        versionFolder(store, v.id).deleteRecursively();
        return false;
    }
    return true;
}

bool prepareStore(const juce::File& store, std::string& error)
{
    if (store.isSymbolicLink()) { error = "The version folder is a link to somewhere else; refusing to write through it."; return false; }
    if (!store.isDirectory() && !store.createDirectory()) {
        error = "Could not create the version folder '" + store.getFullPathName().toStdString() + "'.";
        return false;
    }
    return true;
}

VersionWriteResult writeVersionLocked(VersionPlan plan, const juce::File& staging,
                                      const std::function<bool()>& isCancelled,
                                      const std::function<void(float)>& onProgress)
{
    VersionWriteResult result;
    if (!keepAllSounds(plan, staging, isCancelled, onProgress, result.cancelled, result.error)) return result;
    if (isCancelled && isCancelled()) { result.cancelled = true; return result; }

    result.version = versionFromPlan(plan, nextVersionNumber(plan.storeFolder));
    const auto staged = staging.getChildFile("version");
    if (!staged.createDirectory()
        || !writeFreshStagedText(staged.getChildFile("project.json"), plan.projectJson, result.error)
        || !writeFreshStagedText(staged.getChildFile("version.json"),
                                 juce::JSON::toString(versionToManifest(result.version)).toStdString(), result.error)) {
        if (result.error.empty()) result.error = "Could not stage the version's files.";
        return result;
    }
    if (!commitStaged(plan.storeFolder, staging, result.version, result.error)) return result;
    if (onProgress) onProgress(1.0f);
    result.ok = true;
    return result;
}

} // namespace

VersionWriteResult writeVersion(const VersionPlan& plan, const std::function<bool()>& isCancelled,
                                const std::function<void(float)>& onProgress)
{
    VersionWriteResult result;
    if (!plan.ok) { result.error = plan.error.empty() ? "The version was not planned." : plan.error; return result; }
    try {
        if (!versionPathsSupported(plan, result.error)) return result;
        std::lock_guard<std::mutex> lock(storeMutex());  // worker thread: waiting here is fine
        if (!prepareStore(plan.storeFolder, result.error)) return result;
        const auto staging = chooseCompactStaging(plan.storeFolder);
        if (staging == juce::File()) {
            result.error = "Could not choose an unused compact staging folder for the version.";
            return result;
        }
        result = writeVersionLocked(plan, staging, isCancelled, onProgress);
        staging.deleteRecursively();
    } catch (const std::exception& e) {
        result.ok = false;
        result.error = std::string("Saving the version failed: ") + e.what();
    }
    if (result.cancelled) result.error = "Cancelled. No version was saved.";
    return result;
}

// ---------------------------------------------------------------------------
// Listing
// ---------------------------------------------------------------------------

namespace {

bool readManifest(const juce::File& folder, ProjectVersion& out, std::string& error)
{
    std::string text;
    if (!readCappedText(folder.getChildFile("version.json"), kMaxVersionJsonBytes, text, error)) return false;
    const auto v = juce::JSON::parse(juce::String(text));
    if (!v.isObject() || static_cast<int>(v.getProperty("schema_version", 0)) != 1) {
        error = "its version.json is not a version record";
        return false;
    }
    out.id = folder.getFileName().toStdString();  // the folder names it; the file cannot rename it
    out.number = std::stoi(out.id.substr(1));
    out.label = v.getProperty("label", "").toString().toStdString();
    out.note = v.getProperty("note", "").toString().toStdString();
    out.createdAtIso = v.getProperty("created_at", "").toString().toStdString();
    out.origin = v.getProperty("origin", "named").toString().toStdString();
    out.projectId = v.getProperty("project_id", "").toString().toStdString();
    out.revision = v.getProperty("revision", "").toString().toStdString();
    if (auto* media = v.getProperty("media", juce::var()).getArray())
        for (const auto& m : *media) out.media.push_back(mediaEntryFromVar(m));
    for (const auto& e : out.media) if (e.status == VersionMediaStatus::Kept) out.keptBytes += e.bytes;
    return true;
}

} // namespace

VersionListResult listVersions(const juce::File& storeFolder)
{
    VersionListResult result;
    result.ok = true;
    if (storeFolder == juce::File() || !storeFolder.isDirectory()) return result;  // no versions yet
    try {
        for (const auto& child : storeFolder.findChildFiles(juce::File::findDirectories, false, "v*")) {
            if (!isValidVersionId(child.getFileName().toStdString())) continue;
            ProjectVersion version;
            std::string why;
            if (readManifest(child, version, why)) result.versions.push_back(std::move(version));
            else result.skipped.push_back(child.getFileName().toStdString() + " could not be read: " + why);
        }
        for (const auto& kept : mediaFolder(storeFolder).findChildFiles(juce::File::findFiles, false))
            result.storeBytes += kept.getSize();
    } catch (const std::exception& e) {
        result.ok = false;
        result.error = std::string("The version folder could not be read: ") + e.what();
    }
    std::sort(result.versions.begin(), result.versions.end(),
              [](const ProjectVersion& a, const ProjectVersion& b) { return a.number < b.number; });
    return result;
}

bool findVersion(const juce::File& storeFolder, const std::string& id, ProjectVersion& out, std::string& error)
{
    if (!isValidVersionId(id)) { error = "'" + id + "' is not a version id (they look like v0001)."; return false; }
    const auto folder = versionFolder(storeFolder, id);
    if (storeFolder == juce::File() || !folder.isDirectory()) {
        error = "There is no version " + id + " for this song.";
        return false;
    }
    std::string why;
    if (!readManifest(folder, out, why)) { error = "Version " + id + " could not be read: " + why; return false; }
    return true;
}

// ---------------------------------------------------------------------------
// Rename and delete (message thread; refused rather than blocked when busy)
// ---------------------------------------------------------------------------

bool renameVersion(const juce::File& storeFolder, const std::string& id, std::string label,
                   std::string note, std::string& error)
{
    error = validateVersionText(label, kVersionLabelMaxChars, true, "name");
    if (error.empty()) error = validateVersionText(note, kVersionNoteMaxChars, false, "note");
    if (!error.empty()) return false;
    std::unique_lock<std::mutex> lock(storeMutex(), std::try_to_lock);
    if (!lock.owns_lock()) { error = busySentence(); return false; }
    try {
        ProjectVersion version;
        if (!findVersion(storeFolder, id, version, error)) return false;
        version.label = label;
        version.note = note;
        return writeTextAtomically(versionFolder(storeFolder, id).getChildFile("version.json"),
                                   juce::JSON::toString(versionToManifest(version)).toStdString(), error);
    } catch (const std::exception& e) {
        error = std::string("Renaming the version failed: ") + e.what();
        return false;
    }
}

namespace {

/** Removes kept sounds no remaining version names, and staging left by a crash. */
std::int64_t sweepUnreferenced(const juce::File& store)
{
    std::set<std::string> named;
    for (const auto& v : listVersions(store).versions)
        for (const auto& e : v.media)
            if (e.status == VersionMediaStatus::Kept) named.insert(e.sha256);
    std::int64_t freed = 0;
    for (const auto& kept : mediaFolder(store).findChildFiles(juce::File::findFiles, false)) {
        const auto name = kept.getFileName();
        if (!isHex64(name) || named.count(name.toStdString()) > 0) continue;
        const auto size = kept.getSize();
        if (kept.deleteFile()) freed += size;
    }
    // We hold the store lock, so no writer is using a staging folder right now.
    for (const char* pattern : {".staging-*", ".s-*"})
        for (const auto& staging : store.findChildFiles(juce::File::findDirectories, false, pattern))
            staging.deleteRecursively();
    for (const auto& staging : store.getParentDirectory().findChildFiles(
             juce::File::findDirectories, false, ".tv-*"))
        staging.deleteRecursively();
    return freed;
}

} // namespace

bool deleteVersion(const juce::File& storeFolder, const std::string& id, std::int64_t& outFreedBytes,
                   std::string& error)
{
    outFreedBytes = 0;
    std::unique_lock<std::mutex> lock(storeMutex(), std::try_to_lock);
    if (!lock.owns_lock()) { error = busySentence(); return false; }
    try {
        ProjectVersion version;
        if (!findVersion(storeFolder, id, version, error)) return false;
        // Renamed out of sight first: a half-deleted folder must never be listed as a damaged version.
        const auto doomed = storeFolder.getChildFile(".deleting-" + juce::Uuid().toString());
        if (!versionFolder(storeFolder, id).moveFileTo(doomed)) {
            error = "Version " + id + " could not be removed (is a file in it open?).";
            return false;
        }
        doomed.deleteRecursively();
        outFreedBytes = sweepUnreferenced(storeFolder);
        // Listening copies are rebuilt on demand; a deleted version must not leave its sounds behind in them.
        versionAuditionFolder(storeFolder).deleteRecursively();
        return true;
    } catch (const std::exception& e) {
        error = std::string("Deleting the version failed: ") + e.what();
        return false;
    }
}

// ---------------------------------------------------------------------------
// Copying a whole store (Archive, F49 s2)
// ---------------------------------------------------------------------------

namespace {

/** Copies every kept sound, checking each copy against the name it is stored under. */
bool copyKeptSounds(const juce::File& from, const juce::File& staging, std::string& error)
{
    const auto dest = mediaFolder(staging);
    if (!dest.createDirectory()) { error = "Could not create the archive's version media folder."; return false; }
    for (const auto& kept : mediaFolder(from).findChildFiles(juce::File::findFiles, false)) {
        if (!isHex64(kept.getFileName())) continue;  // not a kept sound; nothing names it
        const auto copy = dest.getChildFile(kept.getFileName());
        if (!kept.copyFileTo(copy) || hashFile(copy) != kept.getFileName().toStdString()) {
            error = "A sound kept by the versions ('" + kept.getFileName().toStdString()
                  + "') is damaged or could not be copied, so the versions were not archived.";
            return false;
        }
    }
    return true;
}

/** Copies each readable version's two files; a version whose song no longer matches its revision is refused. */
bool copyVersionFolders(const juce::File& from, const juce::File& staging, int& count, std::string& error)
{
    for (const auto& folder : from.findChildFiles(juce::File::findDirectories, false, "v*")) {
        if (!isValidVersionId(folder.getFileName().toStdString())) continue;
        ProjectVersion v;
        std::string why, json;
        if (!readManifest(folder, v, why)) { error = folder.getFileName().toStdString() + " could not be read: " + why; return false; }
        const auto target = staging.getChildFile(folder.getFileName());
        if (!target.createDirectory()
            || !folder.getChildFile("version.json").copyFileTo(target.getChildFile("version.json"))
            || !folder.getChildFile("project.json").copyFileTo(target.getChildFile("project.json"))
            || !readCappedText(target.getChildFile("project.json"), kMaxProjectJsonBytes, json, why)
            || juce::SHA256(json.data(), json.size()).toHexString().toStdString() != v.revision) {
            error = "Version " + v.id + " could not be copied intact, so the versions were not archived.";
            return false;
        }
        ++count;
    }
    return true;
}

} // namespace

bool copyVersionStore(const juce::File& fromStore, const juce::File& toStore, int& outVersionCount, std::string& error)
{
    outVersionCount = 0;
    if (fromStore == juce::File() || !fromStore.isDirectory()) return true;  // no versions: nothing to carry
    if (!destinationPathSupported(toStore.getChildFile("v000000").getChildFile("version.json"),
                                  "archive metadata", error)) return false;
    if (!mediaFolder(fromStore).findChildFiles(juce::File::findFiles, false).isEmpty()
        && !destinationPathSupported(
            mediaFolder(toStore).getChildFile(juce::String(std::string(64, 'f'))),
            "archive media", error)) return false;
    std::unique_lock<std::mutex> lock(storeMutex(), std::try_to_lock);
    if (!lock.owns_lock()) { error = busySentence(); return false; }
    const auto staging = chooseCompactStaging(toStore);
    if (staging == juce::File()) {
        error = "Could not choose an unused compact staging folder for the version archive.";
        return false;
    }
    try {
        bool ok = staging.createDirectory() && copyKeptSounds(fromStore, staging, error)
               && copyVersionFolders(fromStore, staging, outVersionCount, error);
        const auto counter = fromStore.getChildFile("versions.json");
        if (ok && counter.existsAsFile()) ok = counter.copyFileTo(staging.getChildFile("versions.json"));
        if (ok) ok = (!toStore.exists() || toStore.deleteRecursively()) && staging.moveFileTo(toStore);
        if (!ok && error.empty()) error = "The versions could not be copied to '" + toStore.getFullPathName().toStdString() + "'.";
        if (!ok) { staging.deleteRecursively(); outVersionCount = 0; }
        return ok;
    } catch (const std::exception& e) {
        staging.deleteRecursively();
        error = std::string("Copying the versions failed: ") + e.what();
        return false;
    }
}

// ---------------------------------------------------------------------------
// Restore (worker thread)
// ---------------------------------------------------------------------------

namespace {

/** The settings that describe how Sowily is working, not what the song is. They stay as they are. */
void keepWorkingState(const ProjectState& current, ProjectState& restored)
{
    restored.projectFilePath = current.projectFilePath;
    restored.sandboxProjectRoot = current.sandboxProjectRoot;
    restored.projectId = current.projectId;
    restored.selection = SelectionState{};
    restored.metronomeEnabled = current.metronomeEnabled;
    restored.countInEnabled = current.countInEnabled;
    restored.countInBars = current.countInBars;
    restored.loopStart = current.loopStart;
    restored.loopEnd = current.loopEnd;
    restored.loopActive = current.loopActive;
    restored.punchInBeat = current.punchInBeat;
    restored.punchOutBeat = current.punchOutBeat;
    restored.punchEnabled = current.punchEnabled;
    restored.preRollBeats = current.preRollBeats;
    restored.postRollBeats = current.postRollBeats;
    restored.enableStorageCleanup = current.enableStorageCleanup;
    restored.loopBrowserHidePlaceholders = current.loopBrowserHidePlaceholders;
}

/** Ids are minted from these counters. Taking the larger of the two means an id used by the
    song before the restore -- still named in Undo and in other versions -- is never minted again. */
void raiseCounters(const ProjectState& current, ProjectState& restored)
{
    auto raise = [](int& target, int other) { target = std::max(target, other); };
    raise(restored.nextTrackId, current.nextTrackId);
    raise(restored.nextRegionId, current.nextRegionId);
    raise(restored.nextTakeId, current.nextTakeId);
    raise(restored.nextNoteId, current.nextNoteId);
    raise(restored.nextControllerId, current.nextControllerId);
    raise(restored.nextAutomationPointId, current.nextAutomationPointId);
    raise(restored.nextInsertId, current.nextInsertId);
    raise(restored.nextTempoEventId, current.nextTempoEventId);
    raise(restored.nextTimeSignatureEventId, current.nextTimeSignatureEventId);
    raise(restored.nextSectionId, current.nextSectionId);
    raise(restored.nextTimingAnchorId, current.nextTimingAnchorId);
    raise(restored.nextTimingGrooveId, current.nextTimingGrooveId);
}

bool loadVersionSong(const juce::File& store, const ProjectVersion& version, ProjectState& out, std::string& error)
{
    std::string json;
    if (!readCappedText(versionFolder(store, version.id).getChildFile("project.json"), kMaxProjectJsonBytes, json, error)) {
        error = "Version " + version.id + "'s song could not be read: " + error;
        return false;
    }
    if (juce::SHA256(json.data(), json.size()).toHexString().toStdString() != version.revision) {
        error = "Version " + version.id + "'s song file has been changed or damaged since it was saved, so it was not restored.";
        return false;
    }
    std::string parseError;
    if (!deserializeProject(json, out, &parseError)) {
        error = "Version " + version.id + "'s song could not be opened: " + parseError;
        return false;
    }
    return true;
}

/** Copies a kept sound into the song's audio folder under a free name. Never overwrites. */
std::string bringBack(const ProjectState& song, const juce::File& kept, const VersionMediaEntry& entry, std::string& error)
{
    const std::string name = isSafeFileName(entry.fileName) && isIngestableAssetKind(juce::File::getCurrentWorkingDirectory().getChildFile(juce::String(entry.fileName)))
        ? entry.fileName : entry.sha256 + ".wav";
    const auto dir = projectAudioDir(song);
    if (!dir.isDirectory() && !dir.createDirectory()) { error = "Could not create the song's audio folder."; return {}; }
    auto dest = dir.getChildFile(juce::String(name));
    for (int n = 2; dest.existsAsFile() && hashFile(dest) != entry.sha256; ++n) {
        if (n > 999) { error = "Too many different files are already called '" + name + "'."; return {}; }
        dest = dir.getChildFile(juce::File(juce::String(name)).getFileNameWithoutExtension() + "_" + juce::String(n)
                                + juce::File(juce::String(name)).getFileExtension());
    }
    if (!dest.existsAsFile() && !kept.copyFileTo(dest)) { error = "Could not copy '" + name + "' back into the song."; return {}; }
    return relativeAssetRef(song, dest);
}

void repointReference(ProjectState& song, const std::string& from, const std::string& to)
{
    forEachAssetRef(song, [&](std::string& ref, const AssetRefSite&) { if (ref == from) ref = to; });
}

/**
 * F49 s2: a kept sound as a file the renderer can open, for LISTENING only. The store
 * names a sound by its hash with no extension, and an audio reader picks its decoder
 * by extension, so the bytes are copied once to .audition/media/<hash><ext>. The copy
 * lives beside the store, inside the song's folder, where the song may read files.
 */
std::string auditionCopy(const juce::File& store, const juce::File& kept, const VersionMediaEntry& entry, std::string& error)
{
    auto ext = juce::File(juce::String(entry.fileName)).getFileExtension();
    if (!ext.containsOnly(".abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") || ext.length() > 6) ext = ".wav";
    const auto dest = versionAuditionFolder(store).getChildFile("media").getChildFile(juce::String(entry.sha256) + ext);
    if (dest.existsAsFile() && hashFile(dest) == entry.sha256) return dest.getFullPathName().toStdString();
    if (!dest.getParentDirectory().createDirectory() || !kept.copyFileTo(dest)) {
        error = "Could not prepare '" + entry.fileName + "' for listening. Is the disk full?";
        return {};
    }
    return dest.getFullPathName().toStdString();
}

/** Makes one kept sound reachable the way `placement` asks, or says in a sentence why it cannot be. */
bool placeOneSound(const juce::File& store, const VersionMediaEntry& entry, SoundPlacement placement,
                   RestorePreparation& prep, std::string& error)
{
    if (entry.status == VersionMediaStatus::UnavailableWhenSaved) {
        prep.unavailable.push_back(soundMissingWhenSavedSentence(entry.reference));
        return true;
    }
    if (entry.status != VersionMediaStatus::Kept) return true;
    const auto here = resolveAssetPath(entry.reference, prep.restored);
    const bool hereIsTheSameSound = here != juce::File() && here.existsAsFile() && hashFile(here) == entry.sha256;
    const auto kept = mediaFolder(store).getChildFile(juce::String(entry.sha256));
    if (!kept.existsAsFile() || hashFile(kept) != entry.sha256) {
        if (hereIsTheSameSound) return true;  // the song still holds these exact bytes; nothing is lost
        // Leaving the reference as it was would play whatever now sits at that path -- a
        // different take that merely shares the name. So it is pointed at a name that
        // cannot exist, the song reports the sound as missing, and Relink can repair it.
        repointReference(prep.restored, entry.reference, entry.reference + ".unavailable-from-" + prep.version.id);
        prep.unavailable.push_back(keptSoundDamagedSentence(entry.reference));
        return true;
    }
    if (hereIsTheSameSound) return true;
    if (placement == SoundPlacement::CheckOnly) { prep.broughtBack.push_back(entry.reference); return true; }
    const auto ref = placement == SoundPlacement::AuditionCopy ? auditionCopy(store, kept, entry, error)
                                                             : bringBack(prep.restored, kept, entry, error);
    if (ref.empty()) return false;
    repointReference(prep.restored, entry.reference, ref);
    prep.broughtBack.push_back(ref);
    return true;
}

/** A plugin insert whose file is not where the song says it is. Built-in effects never are. */
bool pluginIsMissing(const InsertEffect& fx)
{
    if (fx.type != EffectType::VstPlugin) return false;
    return !juce::File::isAbsolutePath(fx.pluginPath) || !juce::File(juce::String(fx.pluginPath)).exists();
}

/** What a version's song needs that is not a sound: instruments and plugins that must be on this computer. */
void noteMissingProcessing(RestorePreparation& prep)
{
    for (const auto& track : prep.restored.tracks) {
        if (!track.sfzPath.empty() && resolveAssetPath(track.sfzPath, prep.restored) == juce::File())
            prep.missingProcessing.push_back(missingInstrumentSentence(track.name, track.sfzPath));
        for (const auto& fx : track.inserts)
            if (pluginIsMissing(fx)) prep.missingProcessing.push_back(missingPluginSentence(track.name, fx.pluginName, fx.pluginPath));
    }
    for (const auto& fx : prep.restored.masterInserts)
        if (pluginIsMissing(fx)) prep.missingProcessing.push_back(missingPluginSentence("the master", fx.pluginName, fx.pluginPath));
}

bool prepareVersionSongLocked(const ProjectState& current, const juce::File& store, const std::string& versionId,
                              SoundPlacement placement, const std::function<bool()>& isCancelled, RestorePreparation& prep)
{
    if (!findVersion(store, versionId, prep.version, prep.error)) return false;
    if (!prep.version.projectId.empty() && !current.projectId.empty() && prep.version.projectId != current.projectId) {
        prep.error = "Version " + versionId + " belongs to a different song (it has another song id), so it was not restored.";
        return false;
    }
    if (!loadVersionSong(store, prep.version, prep.restored, prep.error)) return false;
    keepWorkingState(current, prep.restored);
    raiseCounters(current, prep.restored);
    for (const auto& entry : prep.version.media) {
        if (isCancelled && isCancelled()) { prep.cancelled = true; prep.error = "Cancelled. Nothing was restored."; return false; }
        if (!placeOneSound(store, entry, placement, prep, prep.error)) return false;
    }
    noteMissingProcessing(prep);
    return true;
}

} // namespace

std::string soundMissingWhenSavedSentence(const std::string& reference)
{
    return "'" + reference + "' was already missing when this version was saved.";
}

std::string keptSoundDamagedSentence(const std::string& reference)
{
    return "'" + reference + "': the copy this version kept is missing or damaged, so this sound is unavailable. "
           "Nothing was put in its place.";
}

std::string missingInstrumentSentence(const std::string& trackName, const std::string& sfzPath)
{
    return "Track '" + trackName + "' plays the instrument '" + sfzPath + "', which is not on this computer, "
           "so that track will be silent.";
}

std::string missingPluginSentence(const std::string& where, const std::string& pluginName, const std::string& pluginPath)
{
    const std::string name = pluginName.empty() ? std::string("a plugin") : "the plugin '" + pluginName + "'";
    return "On " + (where == "the master" ? where : "track '" + where + "'") + ", " + name + " is not installed here"
         + (pluginPath.empty() ? std::string(".") : " (it was at '" + pluginPath + "').");
}

juce::File versionAuditionFolder(const juce::File& storeFolder)
{
    if (storeFolder == juce::File()) return {};
#if JUCE_WINDOWS
    // Auditions are disposable scratch, not part of the version store. Keeping
    // them inside an already-long store made save/list/restore work while Listen
    // alone failed at the Win32 path boundary. Use a deterministic short folder
    // in the system temp root; its hash prevents two song stores from sharing it.
    if (storeFolder.getFullPathName().length() > 200) {
        const auto hash = juce::String::toHexString(
            static_cast<juce::int64>(storeFolder.getFullPathName().hashCode64())).substring(0, 8);
        return juce::File::getSpecialLocation(juce::File::tempDirectory)
            .getChildFile("ToccoVersionAuditions").getChildFile(hash);
    }
#endif
    return storeFolder.getChildFile(".audition");
}

RestorePreparation prepareVersionSong(const ProjectState& current, const std::string& versionId,
                                      SoundPlacement placement, const std::function<bool()>& isCancelled)
{
    RestorePreparation prep;
    const auto store = versionStoreFolder(current);
    if (store == juce::File()) { prep.error = versionsNeedSavedSongSentence(); return prep; }
    try {
        std::lock_guard<std::mutex> lock(storeMutex());
        prep.ok = prepareVersionSongLocked(current, store, versionId, placement, isCancelled, prep);
    } catch (const std::exception& e) {
        prep.ok = false;
        prep.error = std::string("Reading the version failed: ") + e.what();
    }
    return prep;
}

RestorePreparation prepareRestore(const ProjectState& current, const std::string& versionId,
                                  const std::function<bool()>& isCancelled)
{
    return prepareVersionSong(current, versionId, SoundPlacement::BringBackIntoSong, isCancelled);
}

// ---------------------------------------------------------------------------
// Words and JSON
// ---------------------------------------------------------------------------

std::string describeVersion(const ProjectVersion& v)
{
    int kept = 0;
    for (const auto& e : v.media) if (e.status == VersionMediaStatus::Kept) ++kept;
    std::string when = v.createdAtIso.size() >= 16 ? v.createdAtIso.substr(0, 10) + " " + v.createdAtIso.substr(11, 5)
                                                   : v.createdAtIso;
    std::string text = "\"" + v.label + "\" (" + v.id + ", saved " + when + ") -- "
                     + std::to_string(kept) + (kept == 1 ? " sound kept" : " sounds kept");
    if (v.unavailableCount() > 0)
        text += ", " + std::to_string(v.unavailableCount()) + " already missing when saved";
    return text;
}

juce::var versionToVar(const ProjectVersion& v)
{
    auto var = versionToManifest(v);
    if (auto* o = var.getDynamicObject()) {
        o->removeProperty("schema_version");
        o->setProperty("kept_bytes", static_cast<juce::int64>(v.keptBytes));
        o->setProperty("unavailable_count", v.unavailableCount());
        o->setProperty("summary", juce::String(describeVersion(v)));
    }
    return var;
}

} // namespace MusiqueBox
