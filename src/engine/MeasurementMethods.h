// GENERATED FILE - DO NOT EDIT BY HAND.
//
// Source of truth:  assets/measurement_methods.json
// Generator:        tools/gen_measurement_methods.py
//
// Editing this file by hand will be undone the next time the generator runs, and
// test_r23_sitting2_confidence_is_computed.cpp will fail in the meantime because it
// reads the JSON off disk and compares it to what is compiled in here. If a label
// is wrong, fix assets/measurement_methods.json and re-run the generator.
//
// R23 sitting 2, rule 5: one definition, both sides. The C++ and Python analysers
// measure some of the same things, and when each named its own method they drifted
// until both computed round(duration / 32.0) under two different names, one of which
// described an algorithm neither implemented.
#pragma once

#include <array>
#include <cstddef>

namespace MusiqueBox {
namespace MeasurementMethods {

inline constexpr int kTableVersion = 1;

// peak_sample_magnitude: The largest absolute sample value in the buffer. NOT true peak: it cannot see a peak that occurs between two samples.
inline constexpr const char* kPeakSampleMagnitudeId = "peak_sample_magnitude";
inline constexpr const char* kPeakSampleMagnitudeLabel = "sample peak magnitude";
inline constexpr const char* kPeakSampleMagnitudeUnit = "dBFS";

// rms_unweighted_amplitude: sqrt(mean(x^2)) over the whole buffer, converted to dB. No frequency weighting and no gating, so it is not loudness and must never be labelled LUFS.
inline constexpr const char* kRmsUnweightedAmplitudeId = "rms_unweighted_amplitude";
inline constexpr const char* kRmsUnweightedAmplitudeLabel = "unweighted RMS amplitude";
inline constexpr const char* kRmsUnweightedAmplitudeUnit = "dBFS";

// loudness_bs1770_gated: K-weighting, 400 ms blocks at 75% overlap, absolute gate at -70 LKFS and relative gate at -10 LU, with the -0.691 dB offset.
inline constexpr const char* kLoudnessBs1770GatedId = "loudness_bs1770_gated";
inline constexpr const char* kLoudnessBs1770GatedLabel = "ITU-R BS.1770-4 gated";
inline constexpr const char* kLoudnessBs1770GatedUnit = "LUFS";

// true_peak_oversampled_4x: Peak of the signal reconstructed at 4x the sample rate through the Annex 2 polyphase filter, so inter-sample peaks are visible.
inline constexpr const char* kTruePeakOversampled4xId = "true_peak_oversampled_4x";
inline constexpr const char* kTruePeakOversampled4xLabel = "4x oversampled true peak (ITU-R BS.1770-4 Annex 2)";
inline constexpr const char* kTruePeakOversampled4xUnit = "dBTP";

// pitch_yin_average_f0: Per-frame YIN f0 estimates, averaged with each frame weighted by its own YIN confidence.
// confidence: The YIN aperiodicity-derived confidence of the frames that contributed, averaged. Below 0.45 the measurement is marked confidenceLow and the tonal centre reads 'Unpitched'.
inline constexpr const char* kPitchYinAverageF0Id = "pitch_yin_average_f0";
inline constexpr const char* kPitchYinAverageF0Label = "YIN / pitch-class average f0";
inline constexpr const char* kPitchYinAverageF0Unit = "Hz";

// tempo_autocorrelation_onset_envelope: RMS energy envelope over 20 ms frames at 10 ms hop, mean-removed, autocorrelated; the lag with the strongest correlation inside 60-200 BPM is taken as the beat period.
// confidence: The chosen autocorrelation peak divided by the largest autocorrelation value at any lag. 1.0 means the period chosen IS the strongest periodicity in the signal; a passage with no steady period spreads its energy across lags and scores low. This is a ratio of measured quantities and cannot be satisfied by a constant.
inline constexpr const char* kTempoAutocorrelationOnsetEnvelopeId = "tempo_autocorrelation_onset_envelope";
inline constexpr const char* kTempoAutocorrelationOnsetEnvelopeLabel = "autocorrelation of the onset-energy envelope";
inline constexpr const char* kTempoAutocorrelationOnsetEnvelopeUnit = "BPM";

// key_krumhansl_schmuckler_chroma: 12-bin chroma profile correlated against the Krumhansl-Schmuckler major and minor key profiles at all 12 rotations; the best correlation wins.
// confidence: The winning correlation coefficient itself, clamped to [0, 1]. It is a correlation, so a chroma that fits no key profile scores near zero.
inline constexpr const char* kKeyKrumhanslSchmucklerChromaId = "key_krumhansl_schmuckler_chroma";
inline constexpr const char* kKeyKrumhanslSchmucklerChromaLabel = "krumhansl_schmuckler_chroma";

// chord_template_match_chroma: Per-bar chroma correlated against 24 triad templates (12 major, 12 minor); the best-matching template names the chord.
// confidence: The margin between the best template score and the runner-up, divided by the best score. A bar whose chroma fits two chords equally well scores near zero; a bar with one clear winner scores high. Reported as absent when the bar has no energy to match.
inline constexpr const char* kChordTemplateMatchChromaId = "chord_template_match_chroma";
inline constexpr const char* kChordTemplateMatchChromaLabel = "chroma template match against major and minor triads";

// energy_rms_frames: The signal is framed, each frame's RMS is taken, and the reported mean and standard deviation are statistics OF THOSE FRAME VALUES - not of the raw samples, which is a different quantity with a different meaning.
inline constexpr const char* kEnergyRmsFramesId = "energy_rms_frames";
inline constexpr const char* kEnergyRmsFramesLabel = "RMS over 20 ms frames at 10 ms hop";
inline constexpr const char* kEnergyRmsFramesUnit = "linear amplitude";

// structure_fixed_division_32s: round(duration_seconds / 32.0), clamped to at least 1. Nothing in the audio is examined. This is a placeholder for segmentation, and the label says so, because the previous label ('novelty_segmentation') named an algorithm that appears in neither implementation.
inline constexpr const char* kStructureFixedDivision32sId = "structure_fixed_division_32s";
inline constexpr const char* kStructureFixedDivision32sLabel = "fixed division: one section per 32 seconds, no content analysis";
inline constexpr const char* kStructureFixedDivision32sUnit = "sections";

// structure_novelty_rms_movement_1s: One-second frames combine RMS energy with mean absolute sample-to-sample movement. Local peaks in the frame-to-frame feature difference, above four times the median novelty and at least two seconds apart, become section boundaries.
inline constexpr const char* kStructureNoveltyRmsMovement1sId = "structure_novelty_rms_movement_1s";
inline constexpr const char* kStructureNoveltyRmsMovement1sLabel = "audio novelty: one-second RMS plus spectral movement";
inline constexpr const char* kStructureNoveltyRmsMovement1sUnit = "sections";

struct Entry {
    const char* id;
    const char* label;
};

inline constexpr std::array<Entry, 11> kAll = {{
    Entry{"peak_sample_magnitude", "sample peak magnitude"},
    Entry{"rms_unweighted_amplitude", "unweighted RMS amplitude"},
    Entry{"loudness_bs1770_gated", "ITU-R BS.1770-4 gated"},
    Entry{"true_peak_oversampled_4x", "4x oversampled true peak (ITU-R BS.1770-4 Annex 2)"},
    Entry{"pitch_yin_average_f0", "YIN / pitch-class average f0"},
    Entry{"tempo_autocorrelation_onset_envelope", "autocorrelation of the onset-energy envelope"},
    Entry{"key_krumhansl_schmuckler_chroma", "krumhansl_schmuckler_chroma"},
    Entry{"chord_template_match_chroma", "chroma template match against major and minor triads"},
    Entry{"energy_rms_frames", "RMS over 20 ms frames at 10 ms hop"},
    Entry{"structure_fixed_division_32s", "fixed division: one section per 32 seconds, no content analysis"},
    Entry{"structure_novelty_rms_movement_1s", "audio novelty: one-second RMS plus spectral movement"},
}};

} // namespace MeasurementMethods
} // namespace MusiqueBox
