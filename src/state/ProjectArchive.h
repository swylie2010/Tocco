/*
==============================================================================
    ProjectArchive.h -- F72 stage 1: a song you can take to another computer.

    WHAT AN ARCHIVE IS. One folder holding the song file, every sound it plays,
    its named versions, and a plain list of what it carries and what it still
    needs from the computer it is opened on. Move the folder anywhere, open the
    song inside it, and it plays.

    HOW IT IS BUILT. Not by a collector of its own. Until F72 the archive had a
    second, weaker copier that missed frozen renders and imported instruments
    with their samples, so an archive could "succeed" and arrive silent. Now the
    archive is written by the same Save transaction File > Save As uses
    (saveProjectTransaction), so it carries exactly what a save carries.

    WHOLE OR NOT AT ALL. Everything is built in a hidden staging folder beside
    the destination, checked (every sound the archived song names must be inside
    the archive, or be one of Tocco's own installed instruments), and only then
    renamed into place. A failure part-way leaves nothing behind but the error.
    An existing folder of the same name is refused, never merged into.

    WHAT IS LISTED BUT NOT CARRIED. Plugins and the files a plugin was told it
    uses (often licensed sample libraries) are not Tocco's to hand on. They are
    named in ARCHIVE_CONTENTS.md with whether they exist here, so the person on
    the other computer knows what to install. Undo history does not travel: an
    archive opens with a clean Undo.

    THREADING. File work only; call it from a job worker, never the audio thread.
==============================================================================
*/
#pragma once

#include <state/StateModels.h>
#include <juce_core/juce_core.h>

#include <functional>
#include <string>
#include <vector>

namespace MusiqueBox {

struct ArchiveParams;
struct ArchiveResult;

/** Test seams. Production passes nothing. */
struct ArchiveOptions {
    /** Called after the staging folder is filled and before it is checked. A planted-defect
        test removes a sound here and requires the check to refuse the archive. */
    std::function<void(const juce::File& stagingFolder)> beforeCheck;
};

/** The file names written inside every archive. */
constexpr const char* kArchiveContentsJson = "ARCHIVE_CONTENTS.json";
constexpr const char* kArchiveContentsText = "ARCHIVE_CONTENTS.md";

/**
 * Builds a self-contained archive of `project` in params.destinationFolder/params.archiveName.
 * Inputs: the song as it is now and where to put the archive.
 * Output: success with the archive's paths and counts, or a sentence saying what stopped it.
 * Side effects: writes only inside a staging folder, then renames it into place.
 */
ArchiveResult buildProjectArchive(const ProjectState& project, const ArchiveParams& params,
                                  const ArchiveOptions* options = nullptr);

/**
 * Every reference in `archived` that is not inside `archiveFolder` and is not an installed
 * Tocco instrument, in words. Empty means the archive holds every sound it names.
 * Also used by tests to check an archive that has been moved.
 */
std::vector<std::string> archiveSelfContainmentProblems(const ProjectState& archived,
                                                        const juce::File& archiveFolder);

/** The plugins and plugin-declared files the song relies on, one sentence each (Rule 21). */
std::vector<std::string> pluginDependencySentences(const ProjectState& project);

} // namespace MusiqueBox
