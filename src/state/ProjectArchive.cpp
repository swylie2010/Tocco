/*
 * ProjectArchive.cpp -- F72 stage 1. See ProjectArchive.h for what an archive is and why it is
 * built by the Save transaction rather than by a copier of its own.
 */
#include "state/ProjectArchive.h"
#include "state/PublishService.h"
#include "state/ProjectPersistence.h"
#include "state/ProjectVersions.h"
#include "state/PathUtils.h"
#include "shadow/ShadowState.h"
#include "engine/JobQueue.h"
#include <common/SfzDependencies.h>
#include <juce_cryptography/juce_cryptography.h>

namespace MusiqueBox {
namespace {

/** Deletes the staging folder unless the archive was delivered. */
struct StagingGuard {
    juce::File folder;
    ~StagingGuard() { if (folder != juce::File()) folder.deleteRecursively(); }
};

std::string kindWord(AssetRefKind kind)
{
    switch (kind) {
        case AssetRefKind::Region: return "clip";
        case AssetRefKind::Take: return "take";
        case AssetRefKind::SfzInstrument: return "instrument";
        case AssetRefKind::FrozenRender: return "frozen track";
        case AssetRefKind::ReferenceTrack: return "reference track";
        case AssetRefKind::Movie: return "reference movie";
    }
    return "sound";
}

std::string whereWords(const AssetRefSite& site)
{
    if (site.kind == AssetRefKind::ReferenceTrack) return "the reference track";
    if (site.kind == AssetRefKind::Movie) return "the reference movie";
    return "track '" + site.trackName + "'" + (site.regionName.empty() ? "" : ", clip '" + site.regionName + "'");
}

/** A Tocco instrument the archive names by its installed spelling instead of carrying. */
bool isInstalledInstrumentRef(const std::string& ref, const juce::File& resolved, const juce::File& archive)
{
    const auto spelling = juce::String(ref).replaceCharacter('\\', '/');
    return spelling.startsWithIgnoreCase("assets/sounds/") && spelling.endsWithIgnoreCase(".sfz")
        && resolved.existsAsFile() && !resolved.isAChildOf(archive);
}

/** Sounds the song names that this computer cannot find. An archive of them would be a lie. */
std::vector<std::string> missingSourceSentences(const ProjectState& project)
{
    std::vector<std::string> missing;
    forEachAssetRef(project, [&](const std::string& ref, const AssetRefSite& site) {
        if (ref.empty() || resolveAssetPath(ref, project).existsAsFile()) return;
        // A file that exists but sits outside the song's folder is refused by the resolver on
        // purpose (a song file must not reach anywhere on the disk), so say that, not "missing".
        const bool outside = juce::File::isAbsolutePath(ref) && juce::File(ref).existsAsFile();
        missing.push_back("The " + kindWord(site.kind) + " '" + ref + "' on " + whereWords(site)
            + (outside ? " is outside the song's folder, where Tocco does not read." : " is missing."));
    });
    return missing;
}

bool refuseDestination(const ProjectState& project, const ArchiveParams& params, juce::File& finalFolder,
                       std::string& error)
{
    juce::File parent;
    if (!resolveExportDestination("destination_folder", params.destinationFolder, project, parent, error)) return true;
    if (!isSafeFileName(params.archiveName)) { error = fileNameRefusal("archive_name", params.archiveName); return true; }
    if (!parent.isDirectory() && !parent.createDirectory()) {
        error = "Could not create the folder the archive goes in: " + parent.getFullPathName().toStdString();
        return true;
    }
    finalFolder = parent.getChildFile(params.archiveName);
    if (finalFolder.exists()) {
        // Merging into an older archive would mix two songs' sounds in one folder.
        error = "An archive named '" + params.archiveName + "' already exists in "
            + parent.getFullPathName().toStdString() + ". Choose another name; Tocco never adds to an existing folder.";
        return true;
    }
    return false;
}

/** The archived song read back from its own file, the way the other computer will read it. */
bool readArchivedSong(const juce::File& songFile, ProjectState& song, std::string& error)
{
    std::string parseError;
    if (!deserializeProject(songFile.loadFileAsString().toStdString(), song, &parseError)) {
        error = "The archived song file could not be read back: " + parseError;
        return false;
    }
    song.projectFilePath = songFile.getFullPathName().toStdString();
    return true;
}

juce::var mediaRow(const std::string& ref, const AssetRefSite& site, const juce::File& file)
{
    juce::DynamicObject::Ptr row = new juce::DynamicObject();
    row->setProperty("reference", juce::String(ref));
    row->setProperty("kind", juce::String(kindWord(site.kind)));
    row->setProperty("where", juce::String(whereWords(site)));
    row->setProperty("bytes", static_cast<juce::int64>(file.getSize()));
    row->setProperty("sha256", juce::SHA256(file).toHexString());
    return juce::var(row.get());
}

juce::var stringArray(const std::vector<std::string>& lines)
{
    juce::Array<juce::var> out;
    for (const auto& line : lines) out.add(juce::String(line));
    return out;
}

/** What the archive carries, what it names without carrying, and what never travels. */
juce::var archiveContents(const ProjectState& archived, const juce::File& folder, int versions)
{
    juce::Array<juce::var> carried, installed;
    forEachAssetRef(archived, [&](const std::string& ref, const AssetRefSite& site) {
        if (ref.empty()) return;
        const auto file = resolveAssetPath(ref, archived);
        if (isInstalledInstrumentRef(ref, file, folder)) installed.add(juce::String(ref));
        else carried.add(mediaRow(ref, site, file));
    });
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("schema_version", 1);
    root->setProperty("song_file", juce::File(archived.projectFilePath).getFileName());
    root->setProperty("carried", carried);
    root->setProperty("installed_instruments_not_carried", installed);
    root->setProperty("plugins_not_carried", stringArray(pluginDependencySentences(archived)));
    root->setProperty("named_versions", versions);
    root->setProperty("not_carried", stringArray({"Undo history: an archive opens with a clean Undo."}));
    return juce::var(root.get());
}

std::string archiveContentsText(const juce::var& contents)
{
    juce::String text = "# What this archive holds\n\nOpen `" + contents["song_file"].toString()
        + "` in Tocco. Every sound below is inside this folder.\n\n## Carried\n\n";
    for (const auto& row : *contents["carried"].getArray())
        text << "- " << row["reference"].toString() << " (" << row["kind"].toString() << ", "
             << row["where"].toString() << ", " << row["bytes"].toString() << " bytes)\n";
    text << "\nNamed versions: " << contents["named_versions"].toString() << "\n\n## Needed from the computer that opens it\n\n";
    for (const auto& ref : *contents["installed_instruments_not_carried"].getArray())
        text << "- Tocco's own instrument " << ref.toString() << " (installed with Tocco)\n";
    for (const auto& line : *contents["plugins_not_carried"].getArray())
        text << "- " << line.toString() << "\n";
    text << "\n## Not carried\n\n";
    for (const auto& line : *contents["not_carried"].getArray()) text << "- " << line.toString() << "\n";
    return text.toStdString();
}

bool writeContents(const juce::File& folder, const juce::var& contents, std::string& error)
{
    if (!folder.getChildFile(kArchiveContentsJson).replaceWithText(juce::JSON::toString(contents))
        || !folder.getChildFile(kArchiveContentsText).replaceWithText(juce::String(archiveContentsText(contents)))) {
        error = "Could not write the archive's contents list.";
        return false;
    }
    return true;
}

/** Save transaction + versions into the staging folder. */
bool fillStaging(const ProjectState& project, const juce::File& songFile, ArchiveResult& result)
{
    JobQueue noJobs; // the archive starts with no job history of its own
    const auto saved = saveProjectTransaction(project, songFile, nullptr, &noJobs);
    noJobs.shutdown();
    if (!saved.success) { result.errorMessage = "The archive's song could not be written: " + saved.error; return false; }
    result.assetCountCopied = static_cast<int>(saved.carriedRefs.size());
    std::string versionsError;
    if (!copyVersionStore(versionStoreFolder(project), versionStoreFolder(saved.savedProject),
                          result.versionCountCopied, versionsError)) {
        result.errorMessage = "The archive's song and sounds were written, but its named versions were not: " + versionsError;
        return false;
    }
    return true;
}

/** Reads the staged song back and refuses it if any sound it names is not where it will be. */
bool checkStaging(const juce::File& staging, const juce::File& songFile, ProjectState& archived, ArchiveResult& result)
{
    if (!readArchivedSong(songFile, archived, result.errorMessage)) return false;
    const auto problems = archiveSelfContainmentProblems(archived, staging);
    if (problems.empty()) return true;
    result.errorMessage = "The archive was not delivered because it would not open complete elsewhere: " + problems.front()
        + (problems.size() > 1 ? " (and " + std::to_string(problems.size() - 1) + " more)" : "");
    return false;
}

} // namespace

std::vector<std::string> pluginDependencySentences(const ProjectState& project)
{
    std::vector<std::string> lines;
    auto visit = [&lines](const std::vector<InsertEffect>& inserts, const std::string& where) {
        for (const auto& insert : inserts) {
            if (insert.pluginPath.empty()) continue;
            const bool here = juce::File(insert.pluginPath).exists();
            lines.push_back("Plugin '" + insert.pluginName + "' on " + where + ": " + insert.pluginPath
                + (here ? " (installed here; not included)" : " (NOT found on this computer; not included)"));
            for (const auto& path : insert.pluginAssetPaths)
                lines.push_back("File that plugin uses: " + path
                    + (juce::File(path).existsAsFile() ? " (present here; not included)" : " (NOT found here; not included)"));
        }
    };
    for (const auto& track : project.tracks) visit(track.inserts, "track '" + track.name + "'");
    visit(project.masterInserts, "the master");
    return lines;
}

std::vector<std::string> archiveSelfContainmentProblems(const ProjectState& archived, const juce::File& archiveFolder)
{
    std::vector<std::string> problems;
    forEachAssetRef(archived, [&](const std::string& ref, const AssetRefSite& site) {
        if (ref.empty()) return;
        const auto file = resolveAssetPath(ref, archived);
        if (isInstalledInstrumentRef(ref, file, archiveFolder)) return;
        if (!file.existsAsFile() || !file.isAChildOf(archiveFolder)) {
            problems.push_back("the " + kindWord(site.kind) + " '" + ref + "' on " + whereWords(site) + " is not inside the archive");
            return;
        }
        std::vector<SfzSampleDependency> samples;
        std::string sfzError;
        if (site.kind == AssetRefKind::SfzInstrument && !collectSfzSampleDependencies(file, samples, sfzError))
            problems.push_back("the instrument '" + ref + "' is missing its samples (" + sfzError + ")");
    });
    return problems;
}

namespace {

/** Refusals that need no folder: where it goes, and every sound the song names being here. */
bool refuseBeforeStaging(const ProjectState& project, const ArchiveParams& params, juce::File& finalFolder,
                         std::string& error)
{
    if (refuseDestination(project, params, finalFolder, error)) return true;
    const auto missing = missingSourceSentences(project);
    if (missing.empty()) return false;
    error = "The archive was not made: " + missing.front()
        + " Relink it first (File > Relink Missing Audio), or remove it from the song.";
    return true;
}

/** The checked staging folder becomes the archive in one rename; the result names its files. */
bool deliverArchive(const ProjectState& project, const juce::File& staging, const juce::File& finalFolder,
                    const juce::File& songFile, ArchiveResult& result)
{
    if (!staging.moveFileTo(finalFolder)) {
        result.errorMessage = "The archive was complete but could not be moved into place at " + finalFolder.getFullPathName().toStdString();
        return false;
    }
    result.success = true;
    result.archiveDirectoryPath = finalFolder.getFullPathName().toStdString();
    result.projectFilePath = finalFolder.getChildFile(songFile.getFileName()).getFullPathName().toStdString();
    result.contentsPath = finalFolder.getChildFile(kArchiveContentsText).getFullPathName().toStdString();
    result.dependencies = pluginDependencySentences(project);
    return true;
}

} // namespace

ArchiveResult buildProjectArchive(const ProjectState& project, const ArchiveParams& params, const ArchiveOptions* options)
{
    ArchiveResult result;
    juce::File finalFolder;
    if (refuseBeforeStaging(project, params, finalFolder, result.errorMessage)) return result;
    const auto staging = finalFolder.getSiblingFile(juce::String("." + params.archiveName + ".archive-") + juce::Uuid().toString());
    if (!staging.createDirectory()) { result.errorMessage = "Could not create the archive's staging folder."; return result; }
    StagingGuard guard{staging};
    const auto songFile = staging.getChildFile(params.archiveName + ".mbx");
    // Cancel is honoured between steps; the staging folder is removed, so nothing is left behind.
    auto cancelled = [&params, &result] {
        const bool stop = params.isCancelled && params.isCancelled();
        if (stop) result.errorMessage = "Archive cancelled; nothing was written.";
        return stop;
    };
    if (cancelled() || !fillStaging(project, songFile, result) || cancelled()) return result;
    if (options && options->beforeCheck) options->beforeCheck(staging);
    ProjectState archived;
    if (!checkStaging(staging, songFile, archived, result) || cancelled()) return result;
    if (!writeContents(staging, archiveContents(archived, staging, result.versionCountCopied), result.errorMessage)) return result;
    // The notes are inside the song file already; a NOTES.txt beside it can be read without Tocco.
    if (!project.songNotes.empty()
        && !writeSongNotesFile(staging.getChildFile(kSongNotesFileName), project.songNotes, result.errorMessage)) return result;
    if (deliverArchive(project, staging, finalFolder, songFile, result)) guard.folder = juce::File();
    return result;
}

} // namespace MusiqueBox
