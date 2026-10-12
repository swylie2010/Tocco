/**
 * AuditionFile.h -- R30 stage 2 (A30-05): measure the file that is PLAYED, not the buffer that made it.
 * =============================================================================
 * THE FAULT THIS REPLACES. A comparison used to render a floating-point buffer, measure THAT, and then hand
 * the same buffer to a 16-bit (comparison) or 24-bit (version) WAV writer. Those writers clamp at full scale,
 * so a render that peaked +3 dBFS reported "+3 dBFS" while the file a person actually heard was flat-topped at
 * 0. The measurement described a sound nobody was given. On long ranges the level pass also looked at only
 * every Nth sample, so its peak could miss the real one.
 *
 * THE CONTRACT NOW
 *   1. The file keeps the integer format each audition has always had: 16-bit for a comparison (Sowily's F50 A/B
 *      listening-aid scripts read exactly that with Python's `wave`, which cannot open float files) and 24-bit
 *      for a version audition. If a render exceeds full scale, ONE common gain (commonAuditionGain) is applied
 *      to every side BEFORE writing, so the file does not clip -- and it is applied to the very buffer that is
 *      then played, so what is played is what is written.
 *   2. The file is read back and measured from the DECODED samples, exactly (no skipping), with its SHA-256,
 *      rate, frame count and channel count. Those numbers describe those exact samples.
 *   3. Nothing is silently clipped, normalised or re-levelled. The raw render-stage measures are kept beside the
 *      file's, and an over-range render is REPORTED (raw peak, `source_overload`, the gain that was applied, in
 *      words and numbers). The gain is one number for all sides, so relative level is preserved exactly, and it
 *      is 1.0 -- the sound is left completely alone -- whenever nothing exceeds full scale.
 * =============================================================================
 */
#pragma once

#include <engine/AudioMeasurements.h>

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include <cstdint>
#include <string>

namespace MusiqueBox {

/** Where the protective gain lands when an audition has to be brought under full scale: just below it. */
inline constexpr double kAuditionCeiling = 0.98;

/** What the decoded audition file holds. Every number describes the samples read back from the file. */
struct AuditionFileMeasure {
    std::string sha256;                  // of the file's bytes
    int sampleRate{0};
    std::int64_t frames{0};
    int channels{0};
    int bitsPerSample{0};                // as stored
    bool floatingPoint{false};
    double peakLinear{0.0};              // exact sample peak of the decoded samples (1.0 = full scale)
    std::int64_t overRangeSamples{0};    // decoded samples with |x| > 1.0 (an integer file cannot hold one)
    bool sourceOverload{false};          // true only if the FILE has a sample above full scale
    AudioMeasurements measured;          // exact level, loudness and true peak of the same decoded samples

    juce::var toVar() const;
};

/** Exact sample peak (1.0 = full scale) over every channel and every sample of `buffer`. */
double auditionBufferPeak(const juce::AudioBuffer<float>& buffer);

/**
 * The ONE gain every side of a comparison is written with so that none clips. 1.0 whenever nothing exceeds full
 * scale -- no change is made to a sound that did not need one. Otherwise kAuditionCeiling divided by the loudest
 * peak among ALL sides, which keeps every side's level relative to the others exactly.
 */
double commonAuditionGain(double peakA, double peakB = 0.0);

/**
 * Scales `buffer` by `gain` IN PLACE (so the buffer that is played is the one that is written), writes it as
 * integer PCM (`bitsPerSample` 16 or 24; temp name, then rename), reads the file back, and measures the decoded
 * samples into `info`. False, with a sentence in `error`, if any step failed; a failed write leaves no file.
 */
bool writeAuditionFile(const juce::File& file, juce::AudioBuffer<float>& buffer, int sampleRate, int bitsPerSample,
                       double gain, AuditionFileMeasure& info, std::string& error);

/** Reads `file` back and measures the decoded samples. False, with a sentence, if it cannot be decoded. */
bool measureAuditionFile(const juce::File& file, AuditionFileMeasure& out, std::string& error);

} // namespace MusiqueBox
