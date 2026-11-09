/** F52 pack validation/ownership. Untrusted manifests cannot name absolute,
 * linked or parent paths. Only declared data files are copied, then every hash
 * and decoded loop is verified again in staging before one atomic publication.
 * Limits: 250 MiB, 4096 files, 10 minutes per loop, 2 minutes per operation.
 */
#include <state/LibraryPack.h>
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in
#include <state/LoopLibrary.h>
#include <state/LoopFolderRegistry.h>
#include <common/AppPaths.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_cryptography/juce_cryptography.h>
#include <cmath>
#include <set>
#include <stdexcept>

namespace MusiqueBox {
namespace {
constexpr juce::int64 maxBytes = 250LL * 1024 * 1024;
/** Only this profile-owned folder receives pack changes. */
juce::File packsRoot() { return toccoApplicationDataDirectory().getChildFile("library_packs"); }
/** An ID is a single portable directory name, never a path. */
bool validId(const juce::String& id) {
    return id.length() > 0 && id.length() <= 64 && id.containsOnly("abcdefghijklmnopqrstuvwxyz0123456789-_");
}
/** Turn invalid external input into a named operation failure. */
void require(bool condition, const juce::String& message) {
    if (!condition) throw std::runtime_error(message.toStdString());
}
/** Both surfaces receive the same named failure, without publication. */
juce::var failure(const std::exception& error) {
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    result->setProperty("status", "error"); result->setProperty("reason", juce::String(error.what()));
    return juce::var(result.get());
}
/** Check every path component, including junctions, before reading/copying. */
juce::File ownedChild(const juce::File& root, const juce::String& path) {
    require(path.isNotEmpty() && path.length() < 180 && !path.contains("..") && !path.containsChar(':')
        && !path.containsChar('\\') && !path.startsWithChar('/') && !juce::File::isAbsolutePath(path), "Unsafe pack path: " + path);
    const auto file = root.getChildFile(path);
    require(file.isAChildOf(root), "Pack path leaves its root: " + path);
    for (auto part = file; part != root; part = part.getParentDirectory())
        require(!part.isSymbolicLink(), "Linked pack path: " + path);
    require(!root.isSymbolicLink(), "Linked pack root is not supported.");
    return file;
}
/** Bound JSON reads and require an object before interpreting fields. */
juce::var readJson(const juce::File& file) {
    require(file.existsAsFile() && file.getSize() <= 4 * 1024 * 1024, "Missing or oversized pack JSON: " + file.getFileName());
    juce::var result;
    const auto parsed = juce::JSON::parse(file.loadFileAsString(), result);
    require(parsed.wasOk() && result.isObject(), "Malformed pack JSON: " + file.getFileName());
    return result;
}
/** Bounded cross-process ownership; enter is performed exactly once. */
struct PackLock {
    juce::InterProcessLock lock{"Tocco-pack-" + juce::String(packsRoot().getFullPathName().hashCode64())};
    PackLock() { require(lock.enter(1000), "Another pack operation is active."); }
    ~PackLock() { lock.exit(); }
};
struct Pack {
    juce::String id, title;
    juce::var manifest;
    juce::StringArray paths;
    juce::int64 bytes{0};
    int loops{0};
};
/** One atomic pointer selects a fully validated immutable revision. Legacy
 * installs without a pointer keep their original loops directory. */
juce::File activeFolder(const juce::File& home) {
    const auto pointer = home.getChildFile("current.json");
    require(!pointer.exists() || pointer.existsAsFile(), "Invalid pack revision pointer file.");
    if (!pointer.existsAsFile()) return home.getChildFile("loops");
    const auto revision = readJson(pointer)["revision"].toString();
    require(revision.startsWith(".version-") && revision.substring(9).containsOnly("0123456789abcdef-")
        && revision.length() <= 64 && revision.length() > 9, "Invalid pack revision pointer.");
    return ownedChild(packsRoot(), revision + "/loops");
}
/** Cancellation is checked between bounded chunks, before publication. */
void checkCancelled(const std::function<bool()>& cancelled) {
    require(!cancelled || !cancelled(), "Pack operation cancelled; no partial pack was published.");
}
/** Full streaming decode bounds memory independently of the file's length. */
void decodeLoop(const juce::File& file, const std::function<bool()>& cancelled) {
    juce::AudioFormatManager formats; MusiqueBox::registerToccoFormats(formats);
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    require(reader && reader->sampleRate >= 8000 && reader->sampleRate <= 192000,
            "Unsupported or unreadable loop: " + file.getFileName());
    require(reader->numChannels >= 1 && reader->numChannels <= 2 && reader->lengthInSamples > 0
            && reader->lengthInSamples <= reader->sampleRate * 600, "Loop format/duration limit: " + file.getFileName());
    juce::AudioBuffer<float> block(int(reader->numChannels), 32768);
    for (juce::int64 offset = 0; offset < reader->lengthInSamples; offset += 32768) {
        checkCancelled(cancelled);
        const int count = int(std::min<juce::int64>(32768, reader->lengthInSamples - offset));
        require(reader->read(&block, 0, count, offset, true, true), "Loop decoding failed: " + file.getFileName());
        for (int c = 0; c < block.getNumChannels(); ++c) for (int i = 0; i < count; ++i)
            if (!std::isfinite(block.getSample(c, i)))
                throw std::runtime_error("Non-finite loop samples: " + file.getFileName().toStdString());
    }
}
/** Validate only declared files; arbitrary extras never enter the installed tree. */
void validateFiles(Pack& pack, const juce::File& source, const std::function<bool()>& cancelled) {
    const auto* files = pack.manifest["files"].getArray();
    require(files && files->size() > 0 && files->size() <= 4096, "Pack requires 1-4096 declared files.");
    std::set<std::string> seen;
    for (const auto& row : *files) {
        checkCancelled(cancelled);
        const auto path = row["path"].toString(); const auto file = ownedChild(source, path);
        require(seen.insert(path.toLowerCase().toStdString()).second, "Duplicate pack path: " + path);
        require(file.hasFileExtension("wav;flac;aiff;aif;json;txt;md"), "Unsupported pack file type: " + path);
        require(file.existsAsFile(), "Missing declared pack file: " + path);
        pack.bytes += file.getSize(); require(pack.bytes <= maxBytes, "Pack exceeds the 250 MiB limit.");
        const auto hash = row["sha256"].toString();
        require(hash.length() == 64 && hash.containsOnly("0123456789abcdef"), "Invalid SHA-256: " + path);
        require(juce::SHA256(file).toHexString() == hash, "Pack hash mismatch: " + path);
        pack.paths.add(path);
    }
    require(pack.paths.contains("loops/loops_index.json") && pack.paths.contains("PROVENANCE.json"),
            "Pack must declare loops/loops_index.json and PROVENANCE.json.");
}
/** Optional annotations must retain their type; a malformed string is not zero. */
void validateAnnotations(const juce::var& loop) {
    require(loop.isObject(), "Loop metadata must be an object.");
    for (const auto* field : {"free_time", "fixed_pitch"})
        require(!loop.hasProperty(field) || loop[field].isBool(), "Invalid loop flag: " + juce::String(field));
    for (const auto* field : {"bpm", "audition_trim_db", "duration_beats", "duration_seconds", "downbeat_seconds"}) {
        if (!loop.hasProperty(field)) continue;
        const auto value = loop[field];
        require((value.isInt() || value.isInt64() || value.isDouble()) && std::isfinite(double(value)),
                "Invalid loop number: " + juce::String(field));
        if (juce::String(field).startsWith("duration")) require(double(value) > 0, "Invalid loop duration.");
        if (juce::String(field) == "downbeat_seconds") require(double(value) >= 0, "Invalid loop downbeat.");
    }
}
/** Check indexed identities and metadata, then decode every declared loop. */
void validateLoops(Pack& pack, const juce::File& source, const std::function<bool()>& cancelled) {
    const auto index = readJson(source.getChildFile("loops/loops_index.json"));
    const auto* loops = index["loops"].getArray();
    require(loops && loops->size() > 0 && loops->size() <= 2048, "Pack index requires 1-2048 loops.");
    std::set<std::string> names;
    std::set<std::string> identities;
    for (const auto& loop : *loops) {
        validateAnnotations(loop);
        const auto name = loop["filename"].toString();
        require(identities.insert(makeLoopAssetId(name.toStdString())).second, "Duplicate loop asset ID: " + name);
        require(!name.containsChar('/') && names.insert(name.toLowerCase().toStdString()).second, "Invalid/duplicate loop filename: " + name);
        require(pack.paths.contains("loops/" + name), "Loop is absent from pack manifest: " + name);
        const auto bpm = double(loop.getProperty("bpm", 0.0)), trim = double(loop.getProperty("audition_trim_db", 0.0));
        require(std::isfinite(bpm) && (bpm == 0 || (bpm >= 20 && bpm <= 400)), "Invalid loop tempo: " + name);
        require(std::isfinite(trim) && trim >= -60 && trim <= 12, "Invalid audition trim: " + name);
        decodeLoop(ownedChild(source, "loops/" + name), cancelled); ++pack.loops;
    }
    readJson(source.getChildFile("PROVENANCE.json"));
}
/** Combine manifest, hashes, index, provenance and complete audio decoding. */
Pack validate(const juce::File& source, const std::function<bool()>& cancelled) {
    Pack pack;
    pack.manifest = readJson(ownedChild(source, "tocco-pack.json"));
    require(int(pack.manifest["schema"]) == 1 && pack.manifest["kind"].toString() == "loops", "Incompatible pack: schema 1 / kind loops required.");
    pack.id = pack.manifest["id"].toString(); pack.title = pack.manifest["title"].toString();
    require(validId(pack.id), "Invalid pack ID.");
    require(pack.title.isNotEmpty() && pack.title.length() <= 120, "Invalid pack title.");
    require(!pack.manifest.hasProperty("version") || (pack.manifest["version"].isString()
        && pack.manifest["version"].toString().length() <= 64), "Invalid pack version.");
    require(!pack.manifest.hasProperty("license") || (pack.manifest["license"].isString()
        && pack.manifest["license"].toString().length() <= 4096), "Invalid pack license description.");
    validateFiles(pack, source, cancelled); validateLoops(pack, source, cancelled);
    return pack;
}
/** Compact identity and outcome for both library surfaces. */
juce::var describe(const Pack& pack, const juce::String& status) {
    juce::DynamicObject::Ptr data = new juce::DynamicObject();
    data->setProperty("status", status); data->setProperty("id", pack.id); data->setProperty("title", pack.title);
    data->setProperty("files", pack.paths.size()); data->setProperty("loops", pack.loops);
    data->setProperty("bytes", pack.bytes); data->setProperty("song_undo", "unchanged");
    data->setProperty("version", pack.manifest.getProperty("version", "legacy"));
    data->setProperty("license", pack.manifest.getProperty("license", "See PROVENANCE.json for per-loop rights"));
    const auto revisionText = juce::JSON::toString(pack.manifest).toStdString();
    data->setProperty("source_revision", juce::SHA256(revisionText.data(), revisionText.size()).toHexString());
    data->setProperty("summary", pack.title + ": " + status + ". " + juce::String(pack.loops)
        + " loops, " + juce::String(double(pack.bytes) / (1024 * 1024), 1) + " MiB. Version: "
        + pack.manifest.getProperty("version", "legacy").toString() + ". License: "
        + pack.manifest.getProperty("license", "See PROVENANCE.json for per-loop rights").toString()
        + ". Song media and Undo are unchanged.");
    return juce::var(data.get());
}
/** One wall-clock deadline covers the whole operation, including its second check. */
std::function<bool()> bounded(const std::function<bool()>& cancelled) {
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + 120000.0;
    return [cancelled, deadline] {
        require(juce::Time::getMillisecondCounterHiRes() <= deadline,
                "Pack operation exceeded 120 seconds; no partial pack was published.");
        return cancelled && cancelled();
    };
}
/** Copy declared files into an already-owned stage; revalidation follows. */
void copyIntoStage(const Pack& pack, const juce::File& source, const juce::File& folder,
    const std::function<bool()>& cancel) {
    auto paths = pack.paths; paths.add("tocco-pack.json");
    for (const auto& path : paths) {
        checkCancelled(cancel); const auto target = folder.getChildFile(path);
        require(target.getParentDirectory().createDirectory().wasOk() && ownedChild(source, path).copyFileTo(target), "Cannot stage pack file: " + path);
    }
}

/** Missing/incompatible optional content is named before a caller inserts it. */
juce::var packCatalogRow(const juce::File& folder) {
    juce::DynamicObject::Ptr row = new juce::DynamicObject();
    const auto id = libraryPackId(folder);
    row->setProperty("id", id); row->setProperty("folder", folder.getFullPathName());
    try {
        const auto manifest = readJson(folder.getParentDirectory().getChildFile("tocco-pack.json"));
        require(int(manifest["schema"]) == 1 && manifest["kind"].toString() == "loops"
            && manifest["id"].toString() == id, "Incompatible optional loop-pack manifest.");
        require(folder.isDirectory() && folder.getChildFile("loops_index.json").existsAsFile(),
            "Missing optional loop-pack index.");
        row->setProperty("title", manifest["title"]); row->setProperty("available", true);
        row->setProperty("version", manifest.getProperty("version", "legacy"));
    } catch (const std::exception& e) { row->setProperty("available", false); row->setProperty("reason", juce::String(e.what())); }
    return juce::var(row.get());
}

/** Cleanup is allowed only for a staging child created by this operation. */
struct Stage {
    juce::File folder;
    ~Stage() { if (folder.getParentDirectory() == packsRoot() && folder.getFileName().startsWith(".staging-")) folder.deleteRecursively(); }
};
}

std::vector<juce::File> installedLoopPackFolders() {
    std::vector<juce::File> result;
    juce::Array<juce::File> dirs; packsRoot().findChildFiles(dirs, juce::File::findDirectories, false);
    dirs.sort();
    for (const auto& dir : dirs)
        if (validId(dir.getFileName()) && !dir.isSymbolicLink()) {
            try { result.push_back(activeFolder(dir)); }
            catch (...) { result.push_back(dir.getChildFile("loops-unavailable")); }
        }
    return result;
}
bool isInstalledLoopPackFolder(const juce::File& loops) {
    return libraryPackId(loops).isNotEmpty();
}
juce::String libraryPackId(const juce::File& loops) {
    juce::Array<juce::File> dirs; packsRoot().findChildFiles(dirs, juce::File::findDirectories, false);
    for (const auto& home : dirs) if (validId(home.getFileName()) && !home.isSymbolicLink()) {
        try { if (activeFolder(home) == loops) return home.getFileName(); }
        catch (...) { if (home.getChildFile("loops-unavailable") == loops) return home.getFileName(); }
    }
    return {};
}
juce::ChangeBroadcaster& libraryPackChanges() { static juce::ChangeBroadcaster value; return value; }
/** Query only the requested page; full hashes/decoding belong to Inspect. */
juce::var listLibraryPacks(int offset, int limit) {
    juce::Array<juce::var> rows; const auto folders = installedLoopPackFolders();
    const int begin = std::min(int(folders.size()), std::max(0, offset));
    const int end = std::min(int(folders.size()), begin + juce::jlimit(1, 100, limit));
    for (int i = begin; i < end; ++i) rows.add(packCatalogRow(folders[size_t(i)]));
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    result->setProperty("items", rows); result->setProperty("total", int(folders.size()));
    result->setProperty("detail", folders.empty() ? "No optional loop packs installed."
        : "Published optional loop packs. Inspect validates file hashes and audio.");
    return juce::var(result.get());
}
juce::var inspectLibraryPack(const juce::File& source, const std::function<bool()>& cancelled) {
    try { return describe(validate(source, bounded(cancelled)), "validated"); }
    catch (const std::exception& e) { return failure(e); }
}
juce::var installLibraryPack(const juce::File& source, const std::function<bool()>& cancelled) {
    Stage stage;
    try {
        PackLock lock;
        const auto cancel = bounded(cancelled); const auto pack = validate(source, cancel);
        require(packsRoot().createDirectory().wasOk() && !packsRoot().isSymbolicLink(), "Cannot create owned pack folder.");
        require(installedLoopPackFolders().size() < 128, "Installed pack limit reached (128).");
        const auto destination = packsRoot().getChildFile(pack.id);
        require(!destination.exists(), "Pack is already installed; remove it explicitly before replacing it.");
        stage.folder = packsRoot().getChildFile(".staging-" + juce::Uuid().toString());
        require(stage.folder.createDirectory().wasOk(), "Cannot stage the pack.");
        copyIntoStage(pack, source, stage.folder, cancel);
        const auto staged = validate(stage.folder, cancel); checkCancelled(cancel);
        require(juce::JSON::toString(staged.manifest) == juce::JSON::toString(pack.manifest),
                "The pack changed while staging; nothing was installed.");
        require(staged.id == pack.id && stage.folder.moveFileTo(destination), "Pack publication failed; nothing was installed.");
        return describe(staged, "installed");
    } catch (const std::exception& e) { return failure(e); }
}
juce::var removeLibraryPack(const juce::String& id) {
    try {
        PackLock lock;
        require(validId(id), "Invalid pack ID."); const auto source = packsRoot().getChildFile(id);
        require(source.isDirectory() && !source.isSymbolicLink(), "Installed pack is missing or linked.");
        auto activeSource = source;
        try { activeSource = activeFolder(source).getParentDirectory(); } catch (...) { /* Retire a broken pointer too. */ }
        const auto retired = packsRoot().getChildFile(".retired-" + id + "-" + juce::Uuid().toString());
        require(source.moveFileTo(retired), "Could not remove the pack; it may be in use.");
        juce::DynamicObject::Ptr result = new juce::DynamicObject();
        result->setProperty("status", "removed"); result->setProperty("id", id);
        const auto reinstall = activeSource == source ? retired : activeSource;
        result->setProperty("reinstall_from", reinstall.getFullPathName());
        result->setProperty("detail", "Source and project media are unchanged. The owned copy is retained for reinstallation.");
        result->setProperty("summary", "Removed " + id + ". Your songs and original folder are unchanged. To reinstall, choose " + reinstall.getFullPathName());
        return juce::var(result.get());
    } catch (const std::exception& e) { return failure(e); }
}
/** Updates never move/delete the active revision. A crash before pointer
 * replacement leaves the old version selected; after it, the new complete one. */
juce::var updateLibraryPack(const juce::File& source, const std::function<bool()>& cancelled) {
    Stage stage;
    try {
        PackLock lock; const auto cancel = bounded(cancelled); const auto pack = validate(source, cancel);
        const auto home = packsRoot().getChildFile(pack.id);
        require(home.isDirectory() && !home.isSymbolicLink(), "Install the pack before updating it.");
        require(pack.manifest["version"].toString().isNotEmpty(), "An update requires an explicit version.");
        stage.folder = packsRoot().getChildFile(".staging-" + juce::Uuid().toString());
        require(stage.folder.createDirectory().wasOk(), "Cannot stage the pack update.");
        copyIntoStage(pack, source, stage.folder, cancel); const auto staged = validate(stage.folder, cancel);
        require(juce::JSON::toString(staged.manifest) == juce::JSON::toString(pack.manifest), "Pack changed while staging.");
        checkCancelled(cancel);
        const auto revision = packsRoot().getChildFile(".version-" + juce::Uuid().toString());
        require(stage.folder.moveFileTo(revision), "Cannot publish pack revision.");
        juce::DynamicObject::Ptr pointer = new juce::DynamicObject(); pointer->setProperty("revision", revision.getFileName());
        juce::TemporaryFile next(home.getChildFile("current.json"));
        require(next.getFile().replaceWithText(juce::JSON::toString(juce::var(pointer.get()))), "Cannot write pack pointer.");
        checkCancelled(cancel);
        require(next.overwriteTargetFileWithTemporary(), "Cannot publish pack update; previous version remains selected.");
        return describe(staged, "updated");
    } catch (const std::exception& error) { return failure(error); }
}
/** Queue registry I/O off the UI thread, then notify the shared shelf. */
bool LibraryFolderCommand::execute(ProjectState&) {
    if ((mAction != "register" && mAction != "unregister") || !juce::File::isAbsolutePath(mPath)) {
        mErrorMsg = "Choose register or unregister with an absolute folder path."; return false;
    }
    mJob = JobQueue::getSharedJobQueue().enqueue("library_folder", "Library folder: " + mAction, 10,
        [action = mAction, path = mPath](std::function<bool()> cancel, std::function<void(float)>, std::string& error, std::string& ref) {
            if (cancel()) { error = "Folder operation cancelled."; return false; }
            const juce::File folder(path); juce::String reason;
            const bool ok = action == "register" ? LoopFolderRegistry::addUserFolder(folder, reason)
                                                : LoopFolderRegistry::removeUserFolder(folder);
            if (!ok) { error = reason.isNotEmpty() ? reason.toStdString() : "Cannot save the library folder registry."; return false; }
            juce::DynamicObject::Ptr result = new juce::DynamicObject();
            result->setProperty("status", action == "register" ? "registered" : "unregistered");
            result->setProperty("path", folder.getFullPathName());
            result->setProperty("detail", "Source files and project media are unchanged.");
            ref = juce::JSON::toString(juce::var(result.get()), true).toStdString(); return true;
        }, [](const Job& job) {
            if (job.status == JobStatus::Done) libraryPackChanges().sendChangeMessage();
        }, "", nullptr, {}, JobLane::Background);
    if (mJob.empty()) { mErrorMsg = "The folder operation could not be queued."; return false; }
    return true;
}

bool LibraryPackCommand::execute(ProjectState&) {
    if ((mAction != "inspect" && mAction != "install" && mAction != "update" && mAction != "remove") || mTarget.empty()) {
        mErrorMsg = "Choose inspect/install/update with a folder, or remove with an installed pack ID."; return false;
    }
    mJob = JobQueue::getSharedJobQueue().enqueue("library_pack", "Library: " + mAction, 10,
        [action = mAction, target = mTarget](std::function<bool()> cancel, std::function<void(float)>, std::string& error, std::string& ref) {
            const auto result = action == "remove" ? removeLibraryPack(target)
                : action == "update" ? updateLibraryPack(juce::File(target), cancel)
                : action == "install" ? installLibraryPack(juce::File(target), cancel) : inspectLibraryPack(juce::File(target), cancel);
            if (result["status"].toString() == "error") { error = result["reason"].toString().toStdString(); return false; }
            ref = juce::JSON::toString(result, true).toStdString(); return true;
        }, [action = mAction, delivery = mDelivery](const Job& job) {
            if (job.status == JobStatus::Done && action != "inspect") libraryPackChanges().sendChangeMessage();
            if (delivery) delivery(job);
        }, "", nullptr, {}, JobLane::Background);
    if (mJob.empty()) { mErrorMsg = "The library operation could not be queued."; return false; }
    return true;
}
}
