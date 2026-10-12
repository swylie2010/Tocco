#pragma once

/*
==============================================================================
    ProjectTemplates.h

    ONE list of the project templates Tocco ships, computed from the template
    files themselves.

    WHY THIS EXISTS (F47 stage 3, and CONVENTIONS.md Rule 21).
    ---------------------------------------------------------
    The "Choose Project Template" dialog used to hold its own hard-coded array of
    six rows. Five of them named a file in `assets/templates/`; the sixth,
    "Cinematic", named a file that has never existed, so choosing it put an error
    in the status bar. Each row also carried a hand-typed description, and those
    had drifted from the files they describe: the dialog said Beat Maker was
    124 BPM when the file says 128, and that Songwriter was 100 BPM when the file
    says 110.

    That is the same shape F47 stage 2 found in the instrument picker -- a menu
    offering something it cannot open, and labelling it with a fact nothing
    checks. The repair is the same: ask the files what is there, and describe each
    one from its own contents, so the dialog cannot claim a template that is not
    installed or a tempo the song is not in.

    WHAT "PLAYS ON ITS OWN" MEANS.
    ------------------------------
    A template either contains a performance or it does not. `Songwriter` and
    `Vocal Take` are skeletons: named, routed, empty tracks for someone about to
    record. The F47 starter songs contain notes, so opening one and pressing Play
    makes music with no further work. That is a real difference to a person
    choosing between them, so it is measured (are there any notes?) rather than
    asserted in prose, and it decides both the wording and the running order.

    THREADING. Called from the message thread when the dialog opens, and from
    tests. It reads and parses every file in `assets/templates` (about 600 KB
    today), so it is not for the audio thread and not for a timer callback.
==============================================================================
*/

#include <juce_core/juce_core.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace MusiqueBox {

/** One row of the template dialog, entirely derived from one file on disk. */
struct ProjectTemplateEntry {
    std::string id;           ///< filename stem; what `loadTemplateFile` is given
    std::string displayName;  ///< the template's own name, or the stem if it has none
    std::string summary;      ///< tempo/key/size, read out of this file
    std::string filePath;     ///< absolute path, and it existed when this was built
    double bpm{0.0};
    int bars{0};
    int trackCount{0};
    int noteCount{0};
    bool playsOnItsOwn{false}; ///< it contains notes: open it, press Play, hear it
};

/** The shipped templates folder: beside the project, else beside the executable. */
inline juce::File projectTemplatesDir() {
    juce::File dir = juce::File::getCurrentWorkingDirectory()
                         .getChildFile("assets").getChildFile("templates");
    if (!dir.isDirectory()) {
        dir = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                  .getParentDirectory().getChildFile("assets").getChildFile("templates");
    }
    return dir;
}

namespace TemplateDetail {

/** "G major" / "A minor", or "" when the file states no key. */
inline std::string readKey(const juce::var& metadata) {
    const juce::String root = metadata.getProperty("key_root", "").toString();
    const juce::String scale = metadata.getProperty("key_scale", "").toString();
    if (root.isEmpty()) return "";
    return (scale.isEmpty() ? root : root + " " + scale).toStdString();
}

/**
 * How much music is in this file: the last beat any region reaches, and how many
 * notes there are in total.
 *
 * The length is taken from the REGIONS rather than from `loop_end`, because
 * loop_end is where the cycle bracket happens to sit and a person reading "24
 * bars" means the arrangement.
 */
inline void measureContent(const juce::var& root, double& outEndBeat,
                           int& outTracks, int& outNotes) {
    outEndBeat = 0.0;
    outTracks = 0;
    outNotes = 0;
    auto* tracks = root.getProperty("tracks", juce::var()).getArray();
    if (tracks == nullptr) return;
    outTracks = tracks->size();
    for (const auto& trackVar : *tracks) {
        auto* regions = trackVar.getProperty("regions", juce::var()).getArray();
        if (regions == nullptr) continue;
        for (const auto& regionVar : *regions) {
            const double start = static_cast<double>(regionVar.getProperty("start_beat", 0.0));
            const double length = static_cast<double>(regionVar.getProperty("length_beats", 0.0));
            outEndBeat = std::max(outEndBeat, start + length);
            if (auto* notes = regionVar.getProperty("midi_notes", juce::var()).getArray()) {
                outNotes += notes->size();
            }
        }
    }
}

/** The sentence under the template's name in the dialog. */
inline std::string buildSummary(const ProjectTemplateEntry& entry, const std::string& key) {
    juce::String text;
    if (entry.playsOnItsOwn && entry.bars > 0) {
        text << entry.bars << " bars, ";
    }
    if (entry.bpm > 0.0) {
        text << juce::String(entry.bpm, entry.bpm == std::floor(entry.bpm) ? 0 : 1) << " BPM";
    }
    if (!key.empty()) {
        if (text.isNotEmpty()) text << ", ";
        text << juce::String(key);
    }
    if (text.isNotEmpty()) text << " - ";
    if (entry.playsOnItsOwn) {
        text << entry.trackCount << (entry.trackCount == 1 ? " part" : " parts")
             << ", ready to play";
    } else if (entry.trackCount > 0) {
        text << entry.trackCount << (entry.trackCount == 1 ? " empty track" : " empty tracks")
             << ", ready to record";
    } else {
        text << "start from nothing";
    }
    return text.toStdString();
}

/**
 * One template file, described from its own contents.
 *
 * `outEntry` is untouched and false is returned when the file does not parse: a
 * dialog is a list of things you can open, so a broken file is left out rather
 * than offered with a warning nobody can act on. The load path keeps its own
 * error sentence for a file that goes bad between this call and the click.
 */
inline bool describeTemplate(const juce::File& file, ProjectTemplateEntry& outEntry) {
    const juce::var root = juce::JSON::parse(file);
    if (root.getDynamicObject() == nullptr) return false;

    ProjectTemplateEntry entry;
    entry.id = file.getFileNameWithoutExtension().toStdString();
    entry.filePath = file.getFullPathName().toStdString();

    const juce::var metadata = root.getProperty("project_metadata", juce::var());
    const juce::String declaredName = metadata.getProperty("name", "").toString();
    entry.displayName = declaredName.isNotEmpty() ? declaredName.toStdString() : entry.id;
    entry.bpm = static_cast<double>(metadata.getProperty("bpm", 0.0));

    double endBeat = 0.0;
    measureContent(root, endBeat, entry.trackCount, entry.noteCount);
    entry.playsOnItsOwn = entry.noteCount > 0;
    // 4/4 throughout the shipped templates; a bar is four beats. Rounded up,
    // because a song ending mid-bar still occupies that bar.
    entry.bars = static_cast<int>(std::ceil(endBeat / 4.0 - 1e-6));
    entry.summary = buildSummary(entry, readKey(metadata));
    outEntry = entry;
    return true;
}

/**
 * Songs that play on their own first, then the empty skeletons, alphabetically
 * inside each group, with the blank project last because it is the one choice
 * that needs no describing.
 */
inline void sortForDisplay(std::vector<ProjectTemplateEntry>& entries) {
    std::stable_sort(entries.begin(), entries.end(),
        [](const ProjectTemplateEntry& a, const ProjectTemplateEntry& b) {
            const bool aBlank = a.trackCount == 0;
            const bool bBlank = b.trackCount == 0;
            if (aBlank != bBlank) return bBlank;
            if (a.playsOnItsOwn != b.playsOnItsOwn) return a.playsOnItsOwn;
            return a.displayName < b.displayName;
        });
}

} // namespace TemplateDetail

/**
 * Every template actually installed, described from its own contents.
 *
 * Ordering: the songs that play on their own first, then the empty skeletons,
 * alphabetically inside each group, with the blank project last because it is
 * the one choice that needs no describing.
 *
 * A file that does not parse is LEFT OUT rather than listed as broken: a dialog
 * is a list of things you can open, and the load path already has its own error
 * sentence for a file that goes bad between this call and the click.
 */
inline std::vector<ProjectTemplateEntry> listProjectTemplates() {
    std::vector<ProjectTemplateEntry> entries;
    const juce::File dir = projectTemplatesDir();
    if (!dir.isDirectory()) return entries;

    juce::Array<juce::File> files;
    dir.findChildFiles(files, juce::File::TypesOfFileToFind::findFiles, false, "*.json");
    files.sort();

    for (const auto& file : files) {
        ProjectTemplateEntry entry;
        if (TemplateDetail::describeTemplate(file, entry)) entries.push_back(entry);
    }
    TemplateDetail::sortForDisplay(entries);
    return entries;
}

/**
 * Which of the templates Tocco PROMISES are not in the listing.
 *
 * WHY THIS EXISTS (Rule 27-A). The rows used to be typed into the dialog, so a
 * template Tocco promises was named in the source whether or not the file was
 * installed -- broken, but loud. Deriving the rows from the folder fixes the
 * broken half and introduces a quiet one: delete `Songwriter.json` and the row
 * simply is not there. Nothing is wrong on screen, and a route an earlier
 * milestone promised a person has gone without a word.
 *
 * So the caller states what it promises, and this says what is missing. An empty
 * result is the healthy case and prints nothing (see
 * feedback_guards_must_be_silent_when_healthy): the sentence only exists when
 * there is something to say.
 */
inline std::vector<std::string> missingPromisedTemplates(
        const std::vector<std::string>& promisedIds,
        const std::vector<ProjectTemplateEntry>& listed) {
    std::vector<std::string> missing;
    for (const auto& promised : promisedIds) {
        const bool present = std::any_of(listed.begin(), listed.end(),
            [&](const ProjectTemplateEntry& e) { return e.id == promised; });
        if (!present) missing.push_back(promised);
    }
    return missing;
}

} // namespace MusiqueBox
