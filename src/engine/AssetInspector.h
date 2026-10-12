/**
 * AssetInspector.h — One place that opens an audio asset and says what is in it.
 *
 * R23 sitting 3, rules 3 and 4. Before this, two surfaces disagreed about what
 * "check this file" meant: `VerifyAssetCommand` opened the file and measured it,
 * while `AuditProjectAssetsCommand` called `existsAsFile()` and nothing else — so
 * "Check Project Audio" printed the default-initialised measurement struct,
 * `peak -120.0 dBFS, pitch Unpitched`, as if it had been measured, for every file
 * that merely existed.
 *
 * Rule 21 (single source of honesty): both surfaces now call the one function
 * here, so the GUI, the agent and the checker cannot drift apart about whether a
 * file contradicts what the project believes about it.
 *
 * A contradiction is a disagreement between the AUDIO and a BELIEF the project
 * already holds. Every belief in `AssetExpectation` is optional, and an absent
 * belief is never a contradiction — Tocco does not invent an expectation in order
 * to find something wrong with a file.
 */
#pragma once

#include <string>
#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include "engine/AudioMeasurements.h"

namespace MusiqueBox {

/** What the project believes about a file, so the audio can be allowed to
    disagree with it. Every field is optional; zero/empty means "not claimed". */
struct AssetExpectation {
    /** The region's own length converted to seconds, or 0 when unknown. A file
        far shorter than the region playing it is the audible defect this catches:
        the region draws four bars and two of them are silence. */
    double expectedSeconds{0.0};

    /** The tempo written in the file's NAME, or 0 when the name says nothing.
        Filled by `bpmFromFilename`, never guessed. */
    double namedBpm{0.0};

    /** True when the caller wants the (expensive) tempo analysis to run at all.
        The audit only asks for it when there is a named tempo to contradict. */
    bool checkTempo{false};
};

/** What was found. `opened` false means nothing below it was measured. */
struct AssetInspection {
    bool opened{false};
    bool valid{true};
    std::string contradictionReason;  // empty while valid
    std::string failureReason;        // why the file could not be read at all
    AudioMeasurements measurements;

    // Only populated when the caller asked for tempo AND the analyser produced a
    // confidence it could actually compute (R23 s2 rule 1). `tempoMeasured` false
    // means the two numbers below carry no meaning.
    bool tempoMeasured{false};
    double measuredBpm{0.0};
    float measuredBpmConfidence{0.0f};
};

class AssetInspector {
public:
    /** How much measuring the caller's question actually needs.

        R27 sitting 2. Every caller used to get all four measuring passes, and the
        pitch pass is the expensive one. The loop browser calls this once per file
        for 129 files to decide a single yes/no that never mentions a pitch — a
        hundred seconds per GUI test, and a window frozen at every launch of Tocco.

        `BrowserVerdict` is NOT a relaxed check. It runs every rule below, on the
        same samples, with the same arithmetic, and reaches the same verdict; it
        just declines to measure things no rule in it reads. The one rule that can
        read a pitch — a file named "drums" that turns out to be a pure tone —
        still does, and §checkPureToneDrums escalates to the full pass for exactly
        those files, and only once the flatness has already said "pure tone".

        Anything that PRINTS a measurement — `listen`, `verify_range`, the agent's
        `verify_asset`, the project audit — keeps `Full`. Rule 21: this must not
        make a number disappear from a place that shows it. */
    enum class Depth {
        Full,           ///< every pass; what a surface that reports measurements needs
        BrowserVerdict  ///< only the passes a valid/not-valid verdict actually reads
    };

    /** Opens the file, measures it, and compares the measurements against
        whatever the caller claims to already believe. Never throws: an
        unreadable file comes back with `opened == false` and a reason. */
    static AssetInspection inspect(const juce::File& file,
                                   const AssetExpectation& expect = {},
                                   Depth depth = Depth::Full);

    /** Below this spectral flatness a signal is a pure tone. Named here because
        two places read it — the rule that refuses a pure-tone drum loop, and the
        decision in `inspect` about whether that rule can still need a pitch
        reading. If those two ever disagreed, a browser verdict would differ from
        a full one, which is the single way this optimisation could lie. */
    static constexpr float kPureToneFlatnessCeiling = 0.03f;

    /** The tempo written into a filename — `Pop_Drums_70BPM_Am.wav` → 70.0,
        `loop_120bpm.wav` → 120.0. Returns 0 when the name names no tempo, which
        is the common case and is not a defect. */
    static double bpmFromFilename(const std::string& fileName);

    /** Below this tempo confidence Tocco does not contradict a filename. A tempo
        it is unsure of is an unknown, not a disagreement — the same principle
        `kTonalCentreConfidenceFloor` states for pitch (R23 s2 rule 3). Chosen at
        0.30 because s2 measured a genuinely wandering take at 0.0586 and a steady
        one at 0.9488: the floor sits well clear of the wandering case, so an
        accusation requires a reading much nearer the steady end than the vague. */
    static constexpr float kTempoConfidenceFloor = 0.30f;

    /** How far the measured tempo may sit from the named one before it is called
        a contradiction, as a fraction. 4% covers rounding in a filename
        (`128BPM` for 127.9) without covering a genuinely different tempo. */
    static constexpr double kTempoTolerance = 0.04;

    /** How far a file's length may sit from the region's length before it is
        called a contradiction, as a fraction of the expected length. */
    static constexpr double kDurationTolerance = 0.15;
};

} // namespace MusiqueBox
