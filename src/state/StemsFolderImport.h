/**
 * StemsFolderImport.h -- R39: "Import a Stems Folder".
 *
 * WHAT A STEMS FOLDER IS: the audio files and MIDI files one music service exported together for one song. They all
 * start at time 0 on ONE clock: second 61.5 of the bass recording is second 61.5 of the drum notes.
 *
 * WHY THIS EXISTS: brought in one file at a time, the parts lost that shared clock. The MIDI's tempo map was dropped
 * (the song already held a vocal), so the notes sat on a flat grid and slid away from the recordings: about a second
 * late by beat 600. And one instrument arrived scattered over eight tracks. Sowily: "this is a great lesson in how to
 * work around" such exports. Nothing here is named after any one service (his decision, 2026-11-12).
 *
 * THE ORDER, and why (all of it is ONE Undo step):
 *   1. The tempo map first, into an empty grid. Nothing is on the grid yet, so nothing gets rescaled.
 *   2. The MIDI next, merged by instrument, MUTED. The recordings already play every part; the notes are what Tocco
 *      and an AI READ (drums -> how the song walks, bass -> roots, chords -> key).
 *   3. The audio last, at beat 0, each file at its own speed and its true length in seconds.
 *   If any step fails, the song is put back exactly as it was and one sentence says why.
 *
 * FIRST BUILD: an EMPTY song only. A song that already has parts is refused, never mixed into.
 *
 * How the parts fit: `previewPlan` reads a folder and changes nothing; `describe` turns a plan into the short text a
 * person confirms and an AI reads (under 1 KB); `ImportStemsFolderCommand` does the import. The window
 * (File > Import a Stems Folder..., or a dropped folder) and the AI tool `import_stems_folder` both use these three.
 * Reading a MIDI file, writing a tempo map, adding a track and placing a recording are the existing commands' own
 * code (ImportMidiFileCommand, AddTrackCommand, ImportAudioFileCommand), not copies.
 */
#pragma once

#include <state/CommandVocabulary.h>
#include <state/SongFeel.h>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace MusiqueBox {
namespace stems_folder {

// Sowily has not yet said which he wants (2026-11-12), so both choices stay one constant away.
/** false = the MIDI tracks come in muted, beside the recordings that already play those parts. */
inline constexpr bool kStemsMidiPlays = false;
/** false = leave the MIDI notes out entirely (the tempo map is still taken from the MIDI files). */
inline constexpr bool kStemsBringMidi = true;

/** The most part lines one description holds; the rest become "and N more". */
inline constexpr int kMaxPartLines = 16;
/** The description never grows past this many characters, so an AI's reply stays under 1 KB with room to spare. */
inline constexpr size_t kTextBudget = 800;
/** The longest part name shown in a description line. The track itself keeps its whole name. */
inline constexpr int kShownNameLength = 30;
/** Added to a MIDI track's name, so "Drums" (the recording) and "Drums (notes)" can be told apart at a glance. */
inline constexpr const char* kNotesSuffix = " (notes)";
/** Written into Region::capabilityName beside song_feel::kStemsFolderService: which door brought the region in. */
inline constexpr const char* kStemsCapability = "import_stems_folder";


using MidiTrack = ImportMidiFileCommand::TrackData;
using TempoSteps = std::vector<std::pair<double, double>>;   // (beat, BPM), in order

/** One instrument's notes, gathered from every MIDI track in the folder that plays that instrument. */
struct MidiPart {
    std::string name;       // the new track's name, e.g. "Drums (notes)"
    MidiTrack notes;        // the merged notes; notes.channel == 10 means drums
    int sourceTracks = 0;   // how many MIDI tracks were merged into this one
};

/** One recording. */
struct AudioPart {
    std::string name;       // the new track's name, taken from the file name
    juce::File file;
    double seconds = 0.0;   // its true length
};

/** Everything an import would do. `refusal` not empty = nothing may be imported, and it says why and what to do. */
struct Plan {
    std::string refusal;
    int fileCount = 0;      // audio and MIDI files found in the folder
    int midiFileCount = 0;
    int midiTrackCount = 0; // MIDI tracks holding notes, before merging
    bool hasMidiClock = false;   // a MIDI file was read, so the song takes its tempo and time signature
    TempoSteps tempoSteps;
    int numerator = 4, denominator = 4;
    std::vector<MidiPart> midiParts;
    std::vector<AudioPart> audioParts;
};

namespace detail {

/** What one MIDI file holds, kept beside the file so a refusal can name it. */
struct MidiFileRead {
    juce::File file;
    ImportMidiFileCommand::FileContents contents;
    TempoSteps clock;
};

inline bool isMidiFile(const juce::File& f) { return f.hasFileExtension("mid;midi"); }
inline bool isAudioFile(const juce::File& f) { return f.hasFileExtension("wav;mp3;aif;aiff;flac;ogg"); }

/** Marks the plan refused. Output: the same plan, so a caller can write `return refuse(plan, "...")`. */
inline Plan& refuse(Plan& plan, const std::string& why) {
    plan.refusal = why;
    return plan;
}

/** A song "has parts" when any track holds a region. Empty tracks are not parts. */
inline bool songHasParts(const ProjectState& project) {
    return std::any_of(project.tracks.begin(), project.tracks.end(),
                       [](const Track& t) { return !t.regions.empty(); });
}

/** One sentence: why, and what to do. The same words for a person and an AI. */
inline std::string songHasPartsRefusal() {
    return "This song already has parts, and a stems folder sets the song's beat, which would pull those parts out of "
           "time, so nothing was imported; File > New starts an empty song to import the folder into.";
}

/** The folder's audio and MIDI files (not its subfolders), in name order so every run reads them the same way. */
inline std::vector<juce::File> stemFiles(const juce::File& folder) {
    std::vector<juce::File> files;
    for (const auto& f : folder.findChildFiles(juce::File::findFiles, false))
        if (isMidiFile(f) || isAudioFile(f)) files.push_back(f);
    std::sort(files.begin(), files.end(), [](const juce::File& a, const juce::File& b) {
        return a.getFileName().compareIgnoreCase(b.getFileName()) < 0;
    });
    return files;
}

/**
 * How many leading characters every file name shares, cut back to the last character that is not a letter or digit.
 * WHY: exports name files "My Song (Drums).wav", "My Song (Bass).wav". The shared "My Song (" says nothing about
 * the part. Cutting only at a non-letter keeps "Bass" and "Backing" from losing their shared "Ba".
 */
inline int sharedNamePrefix(const std::vector<juce::File>& files) {
    if (files.size() < 2) return 0;
    const juce::String first = files.front().getFileNameWithoutExtension();
    int shared = first.length();
    for (const auto& f : files) {
        const juce::String name = f.getFileNameWithoutExtension();
        int same = 0;
        while (same < shared && same < name.length() && name[same] == first[same]) ++same;
        shared = same;
    }
    while (shared > 0 && juce::CharacterFunctions::isLetterOrDigit(first[shared - 1])) --shared;
    return shared;
}

/** The part's name from its file name: the shared start and loose brackets removed. Never empty. */
inline std::string partName(const juce::File& file, int sharedPrefix) {
    const juce::String whole = file.getFileNameWithoutExtension();
    const juce::String part = whole.substring(sharedPrefix).trimCharactersAtStart(" ()[]{}-_.,")
                                   .trimCharactersAtEnd(" ()[]{}-_.,");
    return (part.isEmpty() ? whole : part).toStdString();
}

/** A MIDI file with no tempo written in it runs at 120 BPM: that is the MIDI standard, not a guess. */
inline TempoSteps clockOf(const ImportMidiFileCommand::FileContents& contents) {
    return contents.tempoBeatBpm.empty() ? TempoSteps{{0.0, 120.0}} : contents.tempoBeatBpm;
}

/** Where two clocks first differ, in plain words; "" when they are the same clock. */
inline std::string clockDifference(const TempoSteps& a, const TempoSteps& b) {
    const auto bpm = [](double v) { return juce::String(v, 1).toStdString(); };
    for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
        const bool sameBeat = std::abs(a[i].first - b[i].first) < 1e-6;
        if (sameBeat && std::abs(a[i].second - b[i].second) < 0.01) continue;
        return "near beat " + juce::String(std::min(a[i].first, b[i].first), 1).toStdString() + " the first says "
             + bpm(a[i].second) + " BPM and the second " + bpm(b[i].second) + " BPM";
    }
    if (a.size() == b.size()) return "";
    return "the first holds " + std::to_string(a.size()) + " tempo steps and the second " + std::to_string(b.size());
}

/**
 * Reads one MIDI file into `read`. Output: false (and the plan refused) when it cannot be read or holds a tempo
 * Tocco cannot play. Side effect: takes note ids from `idsFrom`.
 */
inline bool readMidi(ProjectState& idsFrom, const juce::File& file, std::vector<MidiFileRead>& read, Plan& plan) {
    MidiFileRead one{file, {}, {}};
    std::string error;
    if (!ImportMidiFileCommand::readFileContents(idsFrom, file.getFullPathName().toStdString(), one.contents, error)) {
        refuse(plan, error + " Nothing was imported; take that file out of the folder, or export it again.");
        return false;
    }
    if (one.contents.tempoOutOfRange) {
        refuse(plan, "'" + file.getFileName().toStdString() + "' holds a tempo outside the 10 to 999 BPM Tocco can "
                     "play, so nothing was imported. Export the stems again, or take that file out of the folder.");
        return false;
    }
    one.clock = clockOf(one.contents);
    read.push_back(std::move(one));
    return true;
}

/** Reads one recording's length. Output: false (and the plan refused) when Tocco cannot read the file. */
inline bool readAudio(juce::AudioFormatManager& formats, const juce::File& file, const std::string& name, Plan& plan) {
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if (!reader || reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0) {
        refuse(plan, "Tocco cannot read the audio in '" + file.getFileName().toStdString() + "', so nothing was "
                     "imported. Convert that file to WAV, or take it out of the folder, and import the folder again.");
        return false;
    }
    plan.audioParts.push_back({name, file, static_cast<double>(reader->lengthInSamples) / reader->sampleRate});
    return true;
}

/**
 * Every MIDI file must tell the same time, or its notes would not line up with the others.
 * Output: false (and the plan refused, naming the two files) when they differ; else the plan carries the one clock.
 */
inline bool agreeOnClock(const std::vector<MidiFileRead>& read, Plan& plan) {
    if (read.empty()) return true;   // no MIDI: the song keeps its own tempo
    for (const auto& other : read) {
        const std::string difference = clockDifference(read.front().clock, other.clock);
        if (difference.empty()) continue;
        refuse(plan, "'" + read.front().file.getFileName().toStdString() + "' and '"
                     + other.file.getFileName().toStdString() + "' do not agree on the song's tempo (" + difference
                     + "). The files of one stems folder share one clock, so nothing was imported. Export the stems "
                       "again as one set, or move the file that does not belong out of the folder.");
        return false;
    }
    plan.hasMidiClock = true;
    plan.tempoSteps = read.front().clock;
    plan.numerator = read.front().contents.numerator;
    plan.denominator = read.front().contents.denominator;
    return true;
}

/** Which instrument a MIDI track is: all drums together, each General MIDI program together, else its own file. */
inline std::string instrumentKey(const MidiTrack& track, size_t fileIndex) {
    if (track.channel == 10) return "drums";
    if (track.program >= 0) return "program " + std::to_string(track.program);
    return "file " + std::to_string(fileIndex);
}

/** The merged track's name: "Drums", the General MIDI instrument, or (when the file names none) the file's part. */
inline std::string midiPartName(const MidiTrack& track, const juce::File& file, int sharedPrefix) {
    if (track.channel == 10) return std::string("Drums") + kNotesSuffix;
    if (track.program >= 0) return std::string(juce::MidiMessage::getGMInstrumentName(track.program)) + kNotesSuffix;
    return partName(file, sharedPrefix) + kNotesSuffix;
}

/** Adds one MIDI track's notes to the part of its instrument, starting that part when it is the first. */
inline void mergeTrack(MidiTrack track, const std::string& key, const std::string& name,
                       std::vector<std::string>& keys, Plan& plan) {
    const auto found = std::find(keys.begin(), keys.end(), key);
    if (found == keys.end()) {
        keys.push_back(key);
        plan.midiParts.push_back({name, std::move(track), 1});
        return;
    }
    MidiPart& part = plan.midiParts[static_cast<size_t>(found - keys.begin())];
    part.notes.notes.insert(part.notes.notes.end(), track.notes.begin(), track.notes.end());
    part.notes.controllerEvents.insert(part.notes.controllerEvents.end(), track.controllerEvents.begin(),
                                       track.controllerEvents.end());
    ++part.sourceTracks;
}

/**
 * One instrument, one track: a keyboard split over eight MIDI tracks becomes one keyboard part.
 * A MIDI track with no notes (only pedal or wheel moves) is left out: there is nothing in it to read.
 */
inline void mergeByInstrument(std::vector<MidiFileRead>& read, int sharedPrefix, Plan& plan) {
    std::vector<std::string> keys;
    for (size_t f = 0; f < read.size(); ++f)
        for (auto& track : read[f].contents.tracks) {
            if (track.notes.empty()) continue;
            ++plan.midiTrackCount;
            const std::string name = midiPartName(track, read[f].file, sharedPrefix);
            const std::string key = instrumentKey(track, f);   // read before the track is moved from
            mergeTrack(std::move(track), key, name, keys, plan);
        }
    for (auto& part : plan.midiParts)
        std::stable_sort(part.notes.notes.begin(), part.notes.notes.end(),
                         [](const MidiNote& a, const MidiNote& b) { return a.startBeat < b.startBeat; });
}

/** Reads every file of the folder into the plan. Output: false when the plan was refused on the way. */
inline bool readFiles(ProjectState& idsFrom, const std::vector<juce::File>& files, Plan& plan) {
    juce::AudioFormatManager formats;
    registerToccoFormats(formats);
    const int sharedPrefix = sharedNamePrefix(files);
    std::vector<MidiFileRead> midi;
    for (const auto& file : files) {
        const bool ok = isMidiFile(file) ? readMidi(idsFrom, file, midi, plan)
                                         : readAudio(formats, file, partName(file, sharedPrefix), plan);
        if (!ok) return false;
    }
    plan.midiFileCount = static_cast<int>(midi.size());
    if (!agreeOnClock(midi, plan)) return false;
    if (kStemsBringMidi) mergeByInstrument(midi, sharedPrefix, plan);
    return true;
}

/** "3:41" for 221 seconds. */
inline std::string minutesSeconds(double seconds) {
    const int whole = static_cast<int>(std::lround(std::max(0.0, seconds)));
    return std::to_string(whole / 60) + ":" + (whole % 60 < 10 ? "0" : "") + std::to_string(whole % 60);
}

/** A name short enough for one description line. */
inline std::string shownName(const std::string& name) {
    const juce::String whole = juce::String::fromUTF8(name.c_str());
    return (whole.length() <= kShownNameLength ? whole : whole.substring(0, kShownNameLength - 3) + "...").toStdString();
}

/** The one summary line: how many files, what the MIDI became, whose beat the song now has. */
inline std::string summaryLine(const Plan& plan) {
    std::string s = std::to_string(plan.fileCount) + (plan.fileCount == 1 ? " file" : " files");
    if (!plan.midiParts.empty())
        s += "; " + std::to_string(plan.midiTrackCount) + " MIDI tracks merged into "
           + std::to_string(plan.midiParts.size()) + (plan.midiParts.size() == 1 ? " instrument" : " instruments");
    if (!plan.hasMidiClock) s += "; no MIDI files, so the song keeps its own tempo";
    else if (plan.tempoSteps.size() >= 2)
        s += "; tempo map adopted (" + std::to_string(plan.tempoSteps.size() - 1) + " changes)";
    else s += "; tempo adopted (" + juce::String(plan.tempoSteps.front().second, 1).toStdString() + " BPM)";
    s += "; all at beat 0";
    if (!plan.midiParts.empty())
        s += kStemsMidiPlays ? "; the MIDI tracks play" : "; the MIDI tracks are muted: they are for reading";
    return s + ".";
}

/** One short line per part, in the order the tracks are made: the MIDI parts, then the recordings. */
inline std::vector<std::string> partLines(const Plan& plan) {
    std::vector<std::string> lines;
    for (const auto& part : plan.midiParts)
        lines.push_back(shownName(part.name) + ": " + std::to_string(part.notes.notes.size()) + " notes from "
                        + std::to_string(part.sourceTracks) + (part.sourceTracks == 1 ? " MIDI track" : " MIDI tracks"));
    for (const auto& part : plan.audioParts)
        lines.push_back(shownName(part.name) + ": recording, " + minutesSeconds(part.seconds));
    return lines;
}

} // namespace detail

/**
 * Reads the folder and works out everything an import would do.
 * Input: the song (it must hold no parts) and the folder. Output: the plan; `refusal` says why when nothing may be
 * imported. Side effect: takes note ids from `idsFrom`, so call it on the real song only when importing.
 */
inline Plan buildPlan(ProjectState& idsFrom, const juce::File& folder) {
    Plan plan;
    if (detail::songHasParts(idsFrom)) return detail::refuse(plan, detail::songHasPartsRefusal());
    if (!folder.isDirectory())
        return detail::refuse(plan, "'" + folder.getFullPathName().toStdString() + "' is not a folder Tocco can open. "
                                    "Choose the folder that holds the exported audio and MIDI files.");
    const auto files = detail::stemFiles(folder);
    plan.fileCount = static_cast<int>(files.size());
    if (files.empty())
        return detail::refuse(plan, "'" + folder.getFileName().toStdString() + "' holds no audio or MIDI files. "
                                    "Choose the folder that holds the exported stems themselves, not the one above it.");
    if (!detail::readFiles(idsFrom, files, plan)) return plan;
    const size_t newTracks = plan.midiParts.size() + plan.audioParts.size();
    if (idsFrom.tracks.size() + newTracks > static_cast<size_t>(AudioEngine::kMaxTracks))
        return detail::refuse(plan, "This folder would make " + std::to_string(newTracks) + " tracks, and a song holds "
                                    + std::to_string(AudioEngine::kMaxTracks) + " at most, so nothing was imported. "
                                      "Take some files out of the folder and import it again.");
    return plan;
}

/** The same plan for a preview: it works on a copy, so the song is not changed in any way. */
inline Plan previewPlan(const ProjectState& project, const juce::File& folder) {
    Plan refused;
    if (detail::songHasParts(project)) return detail::refuse(refused, detail::songHasPartsRefusal());
    ProjectState scratch = project;   // an empty song, so this copy is small
    return buildPlan(scratch, folder);
}

/**
 * The short text a person confirms and an AI reads: one summary line, one line per part (16 at most), "and N more".
 * Input: a plan that was not refused. Output: text of at most kTextBudget characters. Pure.
 * WHY a hard budget: long file names could push 16 lines past 1 KB, so lines are dropped until the text fits.
 */
inline std::string describe(const Plan& plan) {
    const std::vector<std::string> lines = detail::partLines(plan);
    const std::string summary = detail::summaryLine(plan);
    for (size_t shown = std::min(lines.size(), static_cast<size_t>(kMaxPartLines));; --shown) {
        std::string text = summary;
        for (size_t i = 0; i < shown; ++i) text += "\n" + lines[i];
        if (shown < lines.size()) text += "\nand " + std::to_string(lines.size() - shown) + " more.";
        if (text.size() <= kTextBudget || shown == 0) return text;
    }
}

/**
 * What the AI tool answers. Input: describe()'s text, and whether this was only a preview. Output: under 1 KB. Pure.
 * A preview says in its first words that nothing changed, and in its last how to really import.
 */
inline std::string aiReply(const std::string& description, bool preview) {
    if (!preview) return "Imported, as one Undo step. " + description;
    return "Preview, nothing has changed yet. Importing would give: " + description
         + "\nCall import_stems_folder again with preview=false to import.";
}

/**
 * Brings a whole stems folder into an empty song, as one Undo step.
 * Input: the folder, and the engine when one is running (so it hears the new tempo at once).
 * Output: true and a result message (the same text as the preview), or false, the song exactly as it was, and an
 * error message that says why and what to do.
 * Side effects: copies the recordings into the song's own folder (the same way every import does).
 */
class ImportStemsFolderCommand : public DescriptiveCommand {
public:
    explicit ImportStemsFolderCommand(std::string folderPath, AudioEngine* engine = nullptr)
        : mFolderPath(std::move(folderPath)), mEngine(engine) {}

    bool execute(ProjectState& project) override {
        mBefore = project;   // an empty song, so this copy is small; it is what Undo and a failure put back
        const Plan plan = buildPlan(project, juce::File(juce::String::fromUTF8(mFolderPath.c_str())));
        mErrorMsg = plan.refusal;
        if (plan.refusal.empty() && adoptClock(project, plan) && addMidiParts(project, plan)
            && addAudioParts(project, plan)) {
            mResultMessage = describe(plan);
            return true;
        }
        putBack(project);
        return false;
    }

    bool undo(ProjectState& project) override {
        putBack(project);
        return true;
    }

    std::string getName() const override { return "Import a Stems Folder"; }
    std::string getResultMessage() const override { return mResultMessage; }

private:
    /** The song exactly as it was before the import, and the engine told its old tempo again. */
    void putBack(ProjectState& project) {
        project = mBefore;
        tellEngine(project);
    }

    void tellEngine(const ProjectState& project) {
        if (!mEngine) return;
        mEngine->setBpm(project.bpm);
        mEngine->setTempoMap(project.tempoMap);
    }

    /**
     * Step 1: the song takes the folder's beat. With no MIDI file there is no beat to take, so the song keeps its own.
     * The grid is empty here, so nothing has to be rescaled. An empty song's own tempo and time-signature changes are
     * replaced: two clocks at once is exactly the drift this import exists to end.
     */
    bool adoptClock(ProjectState& project, const Plan& plan) {
        if (!plan.hasMidiClock) return true;
        project.bpm = plan.tempoSteps.front().second;
        project.timeSignatureNumerator = plan.numerator;
        project.timeSignatureDenominator = plan.denominator;
        project.timeSignatureMap.events.clear();
        project.tempoMap.events.clear();
        ImportMidiFileCommand::writeTempoMap(project, plan.tempoSteps);
        tellEngine(project);
        return true;
    }

    /** Marks a region as brought in by this door: who made it, and (for muted drums) that it is a reading copy. */
    static void markAsStems(Region& region) {
        region.serviceId = song_feel::kStemsFolderService;
        region.capabilityName = kStemsCapability;
    }

    /** Adds one empty track through the ordinary Add Track command. Output: the track, or nullptr with the error set. */
    Track* addTrack(ProjectState& project, const std::string& name, TrackType type) {
        AddTrackCommand add("", name, type);
        if (!add.execute(project)) {
            mErrorMsg = add.getErrorMessage() + " Nothing was imported.";
            return nullptr;
        }
        return findTrack(project, add.getCreatedId());
    }

    /** Step 2: one muted track per instrument, its notes at beat 0. Drums get a drum-kit sound so their feel can be read. */
    bool addMidiParts(ProjectState& project, const Plan& plan) {
        for (const auto& part : plan.midiParts) {
            Track* track = addTrack(project, part.name, TrackType::Midi);
            if (!track) return false;
            track->isMuted = !kStemsMidiPlays;
            if (part.notes.channel == 10) track->sfzPath = kDefaultDrumKitSfz;
            Region region = ImportMidiFileCommand::regionFromTrackData(
                "rgn_" + std::to_string(project.nextRegionId++), part.name, 0.0,
                ImportMidiFileCommand::calculateMaxLen(part.notes), part.notes);
            markAsStems(region);
            track->regions.push_back(std::move(region));
        }
        return true;
    }

    /**
     * Step 3: one track per recording, at beat 0, on its own clock (kOwnClockPolicy): never stretched, its length its
     * true seconds. The file name may not transpose it either: every stem is already in the song's key.
     */
    bool addAudioParts(ProjectState& project, const Plan& plan) {
        for (const auto& part : plan.audioParts) {
            Track* track = addTrack(project, part.name, TrackType::Audio);
            if (!track) return false;
            ImportAudioFileCommand place(track->id, part.file.getFullPathName().toStdString(), 0.0, "", 0.0, kOwnClockPolicy);
            if (!place.execute(project)) {
                mErrorMsg = "'" + part.file.getFileName().toStdString() + "' could not be brought in, so nothing was "
                            "imported: " + place.getErrorMessage();
                return false;
            }
            Region* region = findRegion(project, place.getCreatedId()).second;
            if (!region) { mErrorMsg = "Tocco lost track of '" + part.name + "' while importing it. Nothing was imported; try again."; return false; }
            region->name = part.name;
            region->transposeSemitones = 0;
            markAsStems(*region);
        }
        return true;
    }

    std::string mFolderPath;
    AudioEngine* mEngine{nullptr};
    ProjectState mBefore;
    std::string mResultMessage;
};

} // namespace stems_folder
} // namespace MusiqueBox
