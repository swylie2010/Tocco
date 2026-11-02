#pragma once

/*
==============================================================================
    LoopPreparation.h -- the ONE place a loop's key and tempo are resolved.

    F47 stage 2, spec section 2.2: "Preview and insertion share key/tempo/timebase
    settings and the same audio preparation path. Display stretching/unknown-key
    states from common status functions. Never play an untransposed preview and
    insert a differently pitched file without saying so."

    THE DEFECT THIS EXISTS TO CLOSE
    -------------------------------
    Before this file, three different pieces of code answered "what key is this
    loop in?" and they did not agree:

      * `LoopBrowserPanel::previewLoop` read `key` out of `loops_index.json`.
      * `ImportAudioFileCommand::execute` called `detectKeyFromFilename` -- its
        `loopKey` constructor parameter existed but NOT ONE call site in the tree
        ever passed it, so the branch that would have used it had never run in any
        process this program has ever started.
      * Nothing at all answered it for the agent, which could not see the library.

    For the 128 loops shipped up to F47 the first two agreed by accident, because
    those filenames are machine-generated and spell the key out ("Pop_Bass_110BPM_Bm").
    Externally sourced content is named after its creator and its source. The
    moment such a loop lands, the browser transposes the preview by the index key
    and the insert transposes the file by nothing -- Sowily hears one pitch and
    gets another, with no sentence anywhere admitting it.

    Tempo had the same split: preview divided by `project.bpm`, the scalar, while
    the insert asked `project.tempoMap.getBpmAtBeat(startBeat, project.bpm)`. In a
    song with a tempo change those are different numbers by construction.

    SO: everything below is computed once, by `prepareLoop`, and both surfaces read
    the result. This is CONVENTIONS.md section 8 (Rule 21) applied to a loop.

    THREADING
    ---------
    `prepareLoop` does arithmetic and string building only. The overload that
    resolves annotation from disk (`prepareLoopFile`) reads one small JSON file and
    must not be called from the audio thread.
==============================================================================
*/

#include <engine/AudioStretcher.h>
#include <state/LoopLibrary.h>
#include <state/LoopFolderRegistry.h>
#include <state/StateModels.h>

#include <cmath>
#include <optional>
#include <string>

namespace MusiqueBox {

/** The settings preview and insertion both use, and the sentence they both say. */
struct LoopPreparation {
    /** The loop's own tempo as the pack annotates it. 0 means the pack does not claim one. */
    double sourceBpm{0.0};
    /** The song's tempo AT THE BEAT the loop lands on -- not the project scalar. */
    double targetBpm{0.0};
    /** targetBpm / sourceBpm, clamped to what the stretcher will actually do. */
    double ratio{1.0};
    /** How far to move the pitch, in semitones. */
    double semitones{0.0};
    /** The key that was used, after resolution. Empty means nothing was known. */
    std::string key;
    bool keyKnown{false};
    bool freeTime{false};
    bool fixedPitch{false};
    /** True when the audio will be time-stretched rather than played as recorded. */
    bool stretching{false};
    bool transposing{false};
    /** True when the requested ratio was outside the stretcher's range and was
        clamped. The sound will NOT land on the requested musical span; saying so
        is the difference between a limit and a lie. */
    bool tempoOutOfRange{false};
    /** The one sentence both surfaces show. */
    std::string statusLine;
};

namespace detail {

/** "+2" / "-3" / "0", because a bare "2" reads as a quantity rather than a move. */
inline std::string signedSemitones(double semitones) {
    const int n = static_cast<int>(std::lround(semitones));
    return (n > 0 ? "+" : "") + std::to_string(n);
}

inline std::string roundedBpm(double bpm) {
    return std::to_string(static_cast<int>(std::lround(bpm)));
}

}  // namespace detail

/**
 * The sentence the browser prints under the list and the insert reports back.
 *
 * ONE function, called by every surface that states it (Rule 21). The GUI and the
 * agent cannot drift apart about whether a loop was stretched or transposed,
 * because there is only one place the words are written.
 *
 * It always says something about BOTH tempo and key, including "unknown", because
 * section 2.2's failure is silence: a preview that was transposed and an insert
 * that was not is only a disaster when nobody says which happened.
 */
inline std::string loopPreparationStatusLine(const LoopPreparation& p,
                                             const std::string& projectKeyRoot) {
    std::string tempoPart;
    if (p.sourceBpm <= 0.0) {
        tempoPart = "tempo unknown - plays at its recorded speed";
    } else if (p.tempoOutOfRange) {
        tempoPart = "tempo too far (" + detail::roundedBpm(p.sourceBpm) + " vs "
                  + detail::roundedBpm(p.targetBpm) + " BPM) - NOT matched to the song";
    } else if (p.stretching) {
        tempoPart = "stretched " + detail::roundedBpm(p.sourceBpm) + " -> "
                  + detail::roundedBpm(p.targetBpm) + " BPM";
    } else {
        tempoPart = "already at " + detail::roundedBpm(p.targetBpm) + " BPM - no stretch";
    }

    std::string keyPart;
    if (!p.keyKnown) {
        keyPart = "key unknown - not transposed";
    } else if (!p.transposing) {
        keyPart = "key " + p.key + " - no transpose";
    } else {
        keyPart = "transposed " + detail::signedSemitones(p.semitones) + " st ("
                + p.key + " -> " + projectKeyRoot + ")";
    }

    return tempoPart + "; " + keyPart + ".";
}

/** What somebody claims about a loop: its key, its tempo, or neither. */
struct LoopAnnotation {
    std::string key;    ///< "" means "no claim", never "C".
    double bpm{0.0};    ///< 0 means "no claim", never 120.
    bool freeTime{false};
    bool fixedPitch{false};
};

/**
 * Find a file's complete annotation in its adjacent index, or the nearest
 * registered ancestor index. An explicit nearer index always owns the claim.
 *
 * Returns no asset when the file is not indexed, which is the honest
 * answer for a recording, a render or any file a person dragged in from elsewhere.
 *
 * Reads bounded indexes and registered roots. Never call from the audio thread.
 */
inline std::optional<LoopAsset> lookupLibraryAsset(const juce::File& file) {
    // The closest explicit index owns the claim, including an invalid or empty
    // index. Only registered roots may supply metadata above the file's folder.
    const auto read = [&](const juce::File& root) -> std::optional<LoopAsset> {
        const auto library = LoopLibrary::scan(root, false);
        for (const auto& asset : library.entries())
            if (juce::File(asset.absolutePath) == file) return asset;
        return std::nullopt;
    };
    if (file.getParentDirectory().getChildFile("loops_index.json").existsAsFile())
        return read(file.getParentDirectory());
    auto roots = LoopFolderRegistry::libraryFolders();
    roots.push_back(LoopFolderRegistry::starterFolder());
    roots.erase(std::remove_if(roots.begin(), roots.end(), [&](const juce::File& root) {
        return !file.isAChildOf(root) || root == file.getParentDirectory();
    }), roots.end());
    std::sort(roots.begin(), roots.end(), [](const juce::File& a, const juce::File& b) {
        return a.getFullPathName().length() > b.getFullPathName().length();
    });
    for (const auto& root : roots) {
        if (!root.getChildFile("loops_index.json").existsAsFile()) continue;
        return read(root);
    }
    return std::nullopt;
}

/** Musical policy from the shared lookup; absent metadata makes no claim. */
inline LoopAnnotation lookupPackAnnotation(const juce::File& file) {
    LoopAnnotation ann;
    if (const auto a = lookupLibraryAsset(file)) {
        ann.key = a->key;
        ann.bpm = a->bpm;
        ann.freeTime = a->freeTime;
        ann.fixedPitch = a->fixedPitch;
    }
    return ann;
}

/**
 * The whole answer. ONE precedence rule, written down once:
 *
 *     what the caller explicitly asked for
 *       beats what the pack annotates
 *         beats what the filename looks like.
 *
 * An explicit request is somebody deciding; an annotation is somebody's recorded
 * claim about the recording; a filename is a guess made by reading characters. It
 * was the last of those three that this program used for insertion, while the
 * browser used the second for preview -- which is the whole defect.
 *
 * @param stem     The filename without its extension, for the last-resort guess.
 * @param atBeat   Where on the timeline this is going. The song's tempo is read
 *                 THERE, so a loop landing in a 90 BPM section of a 120 BPM song is
 *                 prepared against 90 by the preview AND by the insert.
 */
inline LoopPreparation prepareLoop(const std::string& stem,
                                   const LoopAnnotation& requested,
                                   const LoopAnnotation& annotated,
                                   const ProjectState& project,
                                   double atBeat) {
    LoopPreparation p;
    p.freeTime = annotated.freeTime || requested.freeTime;
    p.fixedPitch = annotated.fixedPitch || requested.fixedPitch;

    p.key = !requested.key.empty() ? requested.key : annotated.key;
    if (!p.fixedPitch && (p.key.empty() || p.key == "null"))
        p.key = detectKeyFromFilename(stem);
    p.keyKnown = !p.fixedPitch && !p.key.empty() && !project.keyRoot.empty();

    p.sourceBpm = requested.bpm > 0.0 ? requested.bpm
                : (annotated.bpm > 0.0 ? annotated.bpm : detectBpmFromFilename(stem));
    p.targetBpm = project.tempoMap.getBpmAtBeat(atBeat, project.bpm);
    if (p.freeTime) p.sourceBpm = 0;

    if (p.sourceBpm > 0.0 && p.targetBpm > 0.0) {
        const double raw = p.targetBpm / p.sourceBpm;
        // The stretcher clamps to this range itself. Computing the clamp HERE is
        // what lets the status line admit it; a clamp that happens silently inside
        // the DSP is a musical span the user asked for and did not get.
        p.ratio = std::clamp(raw, 0.25, 4.0);
        p.tempoOutOfRange = (std::abs(raw - p.ratio) > 1e-9);
    }
    p.stretching = std::abs(p.ratio - 1.0) > 1e-4;

    if (p.keyKnown)
        p.semitones = calculateKeyTransposeSemitones(p.key, project.keyRoot, project.keyScale);
    p.transposing = std::abs(p.semitones) > 1e-4;

    p.statusLine = loopPreparationStatusLine(p, project.keyRoot);
    return p;
}

/**
 * The same answer for a file on disk, looking its annotation up in the pack.
 *
 * WHY it reads the folder rather than taking the annotation as arguments: the
 * alternative is threading a key and a tempo through four construction sites,
 * which is a third way to answer the question rather than one. A caller that
 * already holds a `LoopAsset` should use `prepareLoopAsset` and skip the read.
 *
 * Does file I/O. Never call from the audio thread.
 */
inline LoopPreparation prepareLoopFile(const juce::File& file,
                                       const ProjectState& project,
                                       double atBeat,
                                       const LoopAnnotation& requested = {}) {
    return prepareLoop(file.getFileNameWithoutExtension().toStdString(),
                       requested, lookupPackAnnotation(file), project, atBeat);
}

/** The same answer for a library entry a caller already holds -- no disk read. */
inline LoopPreparation prepareLoopAsset(const LoopAsset& asset,
                                        const ProjectState& project,
                                        double atBeat,
                                        const LoopAnnotation& requested = {}) {
    // The stem, not the whole filename: detectKeyFromFilename's fallback reads what
    // follows "BPM_", and an extension would become part of that answer.
    std::string stem = asset.filename;
    const size_t dot = stem.find_last_of('.');
    if (dot != std::string::npos) stem = stem.substr(0, dot);
    return prepareLoop(stem, requested, LoopAnnotation{asset.key, asset.bpm, asset.freeTime, asset.fixedPitch}, project, atBeat);
}

}  // namespace MusiqueBox
