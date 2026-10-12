#pragma once
/*
==============================================================================
    SfzRegionSettings -- the numbers Tocco's sample player needs from one
    region of an .sfz file, read from the text SfzDocument collected
    (F64 stage 1).

    HOW IT FITS
    -----------
    SfzDocument says "this region has lokey=c4 tune=-34 loop_mode=...".
    This file turns that into checked numbers. AudioEngine copies them onto
    the SampledInstrumentSound it builds, and the audio thread only ever
    reads those plain numbers -- never text.

    HONOURED vs RECORDED vs NOT USED
    --------------------------------
    *  Honoured: the player obeys it (pitch, tuning, level, loops, which
       recording plays, release recordings, round-robin variations).
    *  Recorded: read and kept so the instrument manifest can show it, but
       the TRACK's own envelope still shapes the note, because that is what
       every sound Sowily has already approved was heard with (ampeg_*).
    *  Not used: reported by name in the load log, never silently dropped.
==============================================================================
*/
#include <map>
#include <set>
#include <string>
#include <vector>

namespace MusiqueBox {

/** How a region behaves when it reaches its end, or when the key is let go. */
enum class SfzLoopMode {
    NoLoop,          ///< play once; the key release fades it
    OneShot,         ///< play once to the end; letting go of the key does nothing
    LoopContinuous,  ///< repeat loop_start..loop_end for as long as the note sounds
    LoopSustain      ///< repeat while the key is held, then play on to the end
};

/** The checked numbers for one region. Defaults are the SFZ standard's. */
struct SfzRegionSettings {
    std::string sample;           ///< path relative to the .sfz, default_path applied
    int loKey{0}, hiKey{127}, rootKey{60};
    int loVel{0}, hiVel{127};
    double tuneCents{0.0};        ///< tune + transpose * 100
    float gain{1.0f};             ///< from volume (dB) as a plain multiplier
    SfzLoopMode loopMode{SfzLoopMode::NoLoop};
    long long loopStart{-1}, loopEnd{-1};   ///< frames; -1 = not given
    long long offset{0};          ///< frames to skip at the start
    bool releaseTrigger{false};   ///< plays when the key is let GO
    float loRand{0.0f}, hiRand{1.0f};       ///< round-robin by chance
    int seqLength{1}, seqPosition{1};       ///< round-robin in turn
    float ampegRelease{-1.0f};    ///< recorded only; -1 = the file did not say
};

/** What one instrument load found that the player did not do, for the log. */
struct SfzLoadReport {
    std::set<std::string> notUsed;       ///< setting names, each listed once
    std::vector<std::string> warnings;   ///< sentences a person can act on
};

/** Converts one region's settings.
 *  Inputs: the merged settings, the file's default_path.
 *  Output: the settings, or false with `error` naming the bad value (a
 *  region that cannot be placed on the keyboard must refuse, not guess).
 *  Side effects: adds the names of settings it does not use to `notUsed`,
 *  and fixable oddities to `warnings`. Allocates; message thread only. */
bool readSfzRegionSettings(const std::map<std::string, std::string>& opcodes,
                           const std::string& defaultPath,
                           SfzRegionSettings& out,
                           std::set<std::string>& notUsed,
                           std::vector<std::string>& warnings,
                           std::string& error);

/** "c4" -> 60, "f#3" -> 54, "eb2" -> 39, "61" -> 61, "-5" -> 0 (numbers
 *  are clamped onto the keyboard). Returns -1 when the text is neither a
 *  number nor a note name. Middle C is c4 = 60, as the SFZ standard says. */
int parseSfzKey(const std::string& text);

} // namespace MusiqueBox
