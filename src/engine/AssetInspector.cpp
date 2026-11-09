#include "engine/AssetInspector.h"
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in
#include "engine/SongAnalyzer.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <memory>

namespace MusiqueBox {

namespace {

std::string toLower(const std::string& s) {
    std::string out = s;
    for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string twoDecimals(double v) {
    return juce::String(v, 2).toStdString();
}

/** Reads the whole file into `buf`. Returns false with a reason on any failure —
    including the two silent ones the old code let through, a zero sample rate and
    an empty file, which would otherwise have been "measured" as -120 dBFS. */
bool readWholeFile(const juce::File& file, juce::AudioBuffer<float>& buf, double& sampleRateOut, std::string& reasonOut) {
    juce::AudioFormatManager mgr;
    MusiqueBox::registerToccoFormats(mgr);
    std::unique_ptr<juce::AudioFormatReader> reader(mgr.createReaderFor(file));
    if (!reader || reader->sampleRate <= 0.0 || reader->lengthInSamples == 0) {
        reasonOut = "Failed to open or read audio asset: '" + file.getFullPathName().toStdString() + "'.";
        return false;
    }
    int numSamples = static_cast<int>(reader->lengthInSamples);
    buf.setSize(static_cast<int>(reader->numChannels), numSamples);
    reader->read(&buf, 0, numSamples, 0, true, true);
    sampleRateOut = reader->sampleRate;
    return true;
}

/** A tempo Tocco is sure enough of to argue with a filename about. Octave
    relatives count as agreement on purpose: this analyser's known failure mode is
    halving or doubling the beat (round 28 measured it on two of four loops), and
    an accusation caused by our own octave error would be Tocco lying about the
    file rather than about itself. */
bool tempoAgreesWithName(double measured, double named) {
    for (double candidate : {named, named * 0.5, named * 2.0}) {
        if (std::abs(measured - candidate) <= candidate * AssetInspector::kTempoTolerance) return true;
    }
    return false;
}

void checkSilence(AssetInspection& out) {
    if (!out.measurements.silent) return;
    out.valid = false;
    out.contradictionReason = "Asset audio is silent (peak " + std::to_string(out.measurements.peakDbFS) + " dBFS).";
}

/** True when the pure-tone rule below can possibly apply to this file at all.
    Only these files can need a spectral or a pitch reading for their verdict. */
bool isDrumNamed(const std::string& lowerName) {
    return lowerName.find("drum") != std::string::npos
        || lowerName.find("percussion") != std::string::npos;
}

void checkPureToneDrums(AssetInspection& out, const std::string& lowerName) {
    if (!isDrumNamed(lowerName)) return;
    if (out.measurements.spectralFlatness >= AssetInspector::kPureToneFlatnessCeiling
        || out.measurements.unpitched) return;
    out.valid = false;
    out.contradictionReason = "Asset labelled as drums/percussion contains a pure tone (spectral flatness " +
                              std::to_string(out.measurements.spectralFlatness) + " < 0.03).";
}

void checkNamedTempo(AssetInspection& out, const AssetExpectation& expect) {
    if (!out.tempoMeasured || expect.namedBpm <= 0.0) return;
    if (out.measuredBpmConfidence < AssetInspector::kTempoConfidenceFloor) return;
    if (tempoAgreesWithName(out.measuredBpm, expect.namedBpm)) return;
    out.valid = false;
    out.contradictionReason = "Filename says " + twoDecimals(expect.namedBpm) + " BPM but the audio measures " +
                              twoDecimals(out.measuredBpm) + " BPM (tempo confidence " +
                              twoDecimals(out.measuredBpmConfidence) + ").";
}

/** Only a file too SHORT for the region is a contradiction. A region playing two
    bars of a four-bar file is an ordinary trim; a region playing four bars of a
    two-bar file is two bars of silence Sowily never asked for. */
void checkDuration(AssetInspection& out, const AssetExpectation& expect) {
    if (expect.expectedSeconds <= 0.0) return;
    double actual = out.measurements.durationSeconds;
    if (actual >= expect.expectedSeconds * (1.0 - AssetInspector::kDurationTolerance)) return;
    out.valid = false;
    out.contradictionReason = "The region asks for " + twoDecimals(expect.expectedSeconds) +
                              " s of this file but the file is only " + twoDecimals(actual) + " s long.";
}

/** Runs the full MIR pass only when a tempo was actually claimed. Analysis is far
    more expensive than a measurement, and an audit sweep runs over every take in
    the project. */
void measureTempoIfClaimed(AssetInspection& out, const juce::AudioBuffer<float>& buf, double sampleRate, const AssetExpectation& expect) {
    if (!expect.checkTempo || expect.namedBpm <= 0.0) return;
    SongAnalysisData analysis = SongAnalyzer::analyzeAudioBuffer(buf, sampleRate);
    if (!analysis.hasAnalysis || !analysis.bpmConfidenceMeasured) return;
    out.tempoMeasured = true;
    out.measuredBpm = analysis.detectedBpm;
    out.measuredBpmConfidence = analysis.bpmConfidence;
}

} // namespace

double AssetInspector::bpmFromFilename(const std::string& fileName) {
    std::string lower = toLower(fileName);
    size_t at = lower.find("bpm");
    if (at == std::string::npos) return 0.0;
    // Walk left off "bpm" over the digits (and one decimal point) that precede it.
    size_t end = at;
    size_t start = end;
    while (start > 0) {
        char c = lower[start - 1];
        if (!std::isdigit(static_cast<unsigned char>(c)) && c != '.') break;
        --start;
    }
    if (start == end) return 0.0;
    double value = std::atof(lower.substr(start, end - start).c_str());
    return (value > 20.0 && value < 400.0) ? value : 0.0;
}

/** The measuring passes a browser verdict needs for this file, and nothing else.

    Every rule but one reads only level and duration figures. The exception is the
    pure-tone drum rule, which reads `spectralFlatness` and `unpitched` — so a file
    whose name cannot trigger that rule needs neither pass, and one whose name can
    needs the FFT. The pitch pass is escalated to separately, by the caller, only
    once the flatness has already said "pure tone", because that is the only state
    in which `unpitched` can change the answer. */
static MeasurementStages stagesForVerdict(const std::string& lowerName) {
    return isDrumNamed(lowerName)
        ? (MeasurementStages::Level | MeasurementStages::Spectral)
        : MeasurementStages::Level;
}

AssetInspection AssetInspector::inspect(const juce::File& file, const AssetExpectation& expect, Depth depth) {
    AssetInspection out;
    if (!file.existsAsFile()) {
        out.failureReason = "File not found on disk";
        out.valid = false;
        out.contradictionReason = out.failureReason;
        return out;
    }

    juce::AudioBuffer<float> buf;
    double sampleRate = 0.0;
    try {
        if (!readWholeFile(file, buf, sampleRate, out.failureReason)) {
            out.valid = false;
            out.contradictionReason = out.failureReason;
            return out;
        }
    } catch (const std::exception& e) {
        out.failureReason = std::string("Failed to read audio asset: ") + e.what();
        out.valid = false;
        out.contradictionReason = out.failureReason;
        return out;
    }

    out.opened = true;
    const std::string lowerName = toLower(file.getFileName().toStdString());

    if (depth == Depth::Full) {
        out.measurements = AudioMeasurementCalculator::compute(buf, sampleRate, 4.0);
    } else {
        out.measurements = AudioMeasurementCalculator::compute(
            buf, sampleRate, 4.0, "equal_temperament", nullptr, 262144, stagesForVerdict(lowerName));

        // The only rule that can read a pitch is the pure-tone drum rule, and it
        // reads one only after the flatness has already said "pure tone". So the
        // full pass is paid for exactly when the answer could otherwise differ,
        // and not once otherwise.
        if (isDrumNamed(lowerName)
            && out.measurements.spectralFlatness < kPureToneFlatnessCeiling) {
            out.measurements = AudioMeasurementCalculator::compute(buf, sampleRate, 4.0);
        }
    }

    measureTempoIfClaimed(out, buf, sampleRate, expect);

    // Order is deliberate: silence is the loudest fact about a file and must be
    // the reason reported, even when the length also disagrees.
    checkSilence(out);
    if (!out.valid) return out;
    checkPureToneDrums(out, lowerName);
    if (!out.valid) return out;
    checkNamedTempo(out, expect);
    if (!out.valid) return out;
    checkDuration(out, expect);
    return out;
}

} // namespace MusiqueBox
