/**
 * AudioMeasurements.cpp — Honest Perception & Audio Analysis Implementation
 */
#include "engine/AudioMeasurements.h"
#include "engine/MeasurementMethods.h"
#include <sstream>
#include <iomanip>
#include <numeric>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace MusiqueBox {

AudioMeasurements AudioMeasurementCalculator::compute(const juce::AudioBuffer<float>& buffer,
                                                      double sampleRate,
                                                      double durationBeats,
                                                      const std::string& tuningKey,
                                                      std::atomic<bool>* cancelToken,
                                                      int maxSamplesToProcess,
                                                      MeasurementStages stages) {
    AudioMeasurements m;
    int numChannels = buffer.getNumChannels();
    int numSamples = buffer.getNumSamples();
    m.durationSamples = numSamples;
    m.durationBeats = durationBeats;
    m.durationSeconds = (sampleRate > 0.0) ? (numSamples / sampleRate) : 0.0;

    if (numChannels == 0 || numSamples == 0) {
        return m;
    }

    if (cancelToken && cancelToken->load()) {
        return m;
    }

    int step = 1;
    if (maxSamplesToProcess > 0 && numSamples > maxSamplesToProcess) {
        step = std::max(1, static_cast<int>(std::ceil(static_cast<double>(numSamples) / maxSamplesToProcess)));
    }

    float maxPeak = 0.0f;
    double sumSquares = 0.0;
    uint64_t clipCount = 0;
    int sampledCount = 0;

    for (int ch = 0; ch < numChannels; ++ch) {
        const float* ptr = buffer.getReadPointer(ch);
        for (int i = 0; i < numSamples; i += step) {
            float val = std::abs(ptr[i]);
            if (val > maxPeak) maxPeak = val;
            sumSquares += static_cast<double>(val) * static_cast<double>(val);
            if (val >= 0.999f) {
                clipCount += step;
            }
            if (ch == 0) sampledCount++;
        }
    }

    m.clippingCount = std::min(clipCount, static_cast<uint64_t>(numSamples * numChannels));
    double totalValues = static_cast<double>(numChannels) * static_cast<double>(sampledCount);
    double rmsVal = std::sqrt(sumSquares / std::max(1.0, totalValues));

    m.peakDbFS = (maxPeak > 1e-6f) ? static_cast<float>(20.0 * std::log10(maxPeak)) : -120.0f;
    m.rmsDbFS = (rmsVal > 1e-6f) ? static_cast<float>(20.0 * std::log10(rmsVal)) : -120.0f;
    m.silent = (m.peakDbFS < -90.0f || maxPeak < 0.00003f);

    // R23 sitting 1: integrated loudness and true peak, from the real
    // BS.1770-4 definition. Deliberately computed over the *undecimated*
    // buffer: `step` above decimates to bound the cost of pitch and FFT work,
    // and a decimated signal has a different sample rate, which would put the
    // K-weighting filter at the wrong corner frequencies and the interpolator
    // at the wrong phases. A cheaper wrong number is what this milestone exists
    // to delete.
    if (!wants(stages, MeasurementStages::Loudness)) {
        m.loudnessMeasured = false;
        m.loudnessUnmeasuredReason = "Loudness was not asked for by this measurement pass.";
    } else {
        LoudnessResult lr = LoudnessMeter::measure(buffer, sampleRate, cancelToken);
        m.loudnessMeasured = lr.measured;
        m.integratedLufs = static_cast<float>(lr.integratedLufs);
        m.gatedBlockCount = lr.gatedBlockCount;
        m.loudnessUnmeasuredReason = lr.unmeasuredReason;
        m.truePeakMeasured = lr.truePeakMeasured;
        m.truePeakDbTP = static_cast<float>(lr.truePeakDbTP);
        m.truePeakOversampleFactor = lr.oversampleFactor;
    }

    if (m.silent || (cancelToken && cancelToken->load())) {
        m.pitchHz = 0.0f;
        m.pitchConfidence = 0.0f;
        m.confidenceLow = true;
        m.unpitched = true;
        m.tonalCentre = "Unpitched";
        m.spectralCentroid = 0.0f;
        m.spectralFlatness = 0.0f;
        // Silence is a measured answer for both passes, not a skipped one: the
        // level pass looked at every sample and there was nothing there.
        m.pitchMeasured = wants(stages, MeasurementStages::Pitch);
        m.spectralMeasured = wants(stages, MeasurementStages::Spectral);
        return m;
    }

    // A caller that wants neither of the two expensive passes is done: the level
    // figures above are the whole of what it asked for.
    if (!wants(stages, MeasurementStages::Pitch) && !wants(stages, MeasurementStages::Spectral)) {
        return m;
    }

    if (wants(stages, MeasurementStages::Pitch)) {
        m.pitchMeasured = true;
        // Monophonic pitch analysis & log-domain pitch-class histogram
        PitchProfile profile;
        if (step > 1) {
            int decSamples = numSamples / step;
            juce::AudioBuffer<float> decBuf(1, decSamples);
            const float* src = buffer.getReadPointer(0);
            float* dst = decBuf.getWritePointer(0);
            for (int i = 0; i < decSamples; ++i) {
                dst[i] = src[i * step];
            }
            profile = PitchAnalyzer::analyzeBuffer(decBuf, sampleRate / static_cast<double>(step), "render", "take", tuningKey);
        } else {
            profile = PitchAnalyzer::analyzeBuffer(buffer, sampleRate, "render", "take", tuningKey);
        }
        if (cancelToken && cancelToken->load()) {
            return m;
        }

        double histogram[12] = {0.0};
        double binF0Sum[12] = {0.0};
        double totalWeight = 0.0;
        int voicedCount = 0;

        for (const auto& frame : profile.frames) {
            if (frame.confidence >= 0.3f && frame.f0Hz > 20.0f) {
                double midiNoteFloat = 69.0 + 12.0 * std::log2(static_cast<double>(frame.f0Hz) / 440.0);
                int pitchClass = (static_cast<int>(std::round(midiNoteFloat)) % 12 + 12) % 12;
                double weight = static_cast<double>(frame.confidence);
                histogram[pitchClass] += weight;
                binF0Sum[pitchClass] += frame.f0Hz * weight;
                totalWeight += weight;
                voicedCount++;
            }
        }

        int maxBin = -1;
        double maxWeight = 0.0;
        for (int pc = 0; pc < 12; ++pc) {
            if (histogram[pc] > maxWeight) {
                maxWeight = histogram[pc];
                maxBin = pc;
            }
        }

        if (voicedCount >= 2 && totalWeight > 1e-4 && maxBin >= 0) {
            double maxRatio = maxWeight / totalWeight;
            m.pitchConfidence = static_cast<float>(maxRatio);
            m.confidenceLow = (m.pitchConfidence < kTonalCentreConfidenceFloor);
            m.unpitched = m.confidenceLow;
            if (!m.unpitched) {
                m.tonalCentre = pitchClassToName(maxBin);
                m.pitchHz = (histogram[maxBin] > 0.0) ? static_cast<float>(binF0Sum[maxBin] / histogram[maxBin]) : 0.0f;
            } else {
                m.tonalCentre = "Unpitched";
                m.pitchHz = 0.0f;
            }
        } else {
            m.pitchHz = 0.0f;
            m.pitchConfidence = 0.0f;
            m.confidenceLow = true;
            m.unpitched = true;
            m.tonalCentre = "Unpitched";
        }
    }

    if (wants(stages, MeasurementStages::Spectral)) {
        m.spectralMeasured = true;
        // Spectral Analysis (Centroid & Flatness via Windowed juce::dsp::FFT)
        const int fftSize = 1024;
        int numBins = fftSize / 2;
        std::vector<double> avgMag(numBins, 0.0);
        int frameBlocks = 0;

        juce::dsp::FFT fft(10); // 2^10 = 1024
        std::vector<float> fftData(fftSize * 2, 0.0f);
        int hop = (fftSize / 2) * step;

        for (int offset = 0; offset + fftSize <= numSamples; offset += hop) {
            if (cancelToken && cancelToken->load()) {
                return m;
            }

            std::fill(fftData.begin(), fftData.end(), 0.0f);
            for (int i = 0; i < fftSize; ++i) {
                float sampleVal = buffer.getSample(0, offset + i);
                float window = 0.5f * (1.0f - std::cos(2.0f * static_cast<float>(M_PI) * i / (fftSize - 1))); // Hann window
                fftData[i] = sampleVal * window;
            }

            fft.performFrequencyOnlyForwardTransform(fftData.data());

            for (int k = 0; k < numBins; ++k) {
                avgMag[k] += static_cast<double>(fftData[k]);
            }
            frameBlocks++;
        }

        if (frameBlocks > 0) {
            double binWidth = (sampleRate > 0.0) ? (sampleRate / fftSize) : 43.066;
            double weightedFreqSum = 0.0;
            double totalMagSum = 0.0;
            double logMagSum = 0.0;
            double linMagSum = 0.0;
            const double eps = 1e-7;

            for (int k = 0; k < numBins; ++k) {
                double mag = avgMag[k] / frameBlocks;
                double freq = k * binWidth;
                weightedFreqSum += freq * mag;
                totalMagSum += mag;
                logMagSum += std::log(mag + eps);
                linMagSum += (mag + eps);
            }

            if (totalMagSum > eps) {
                m.spectralCentroid = static_cast<float>(weightedFreqSum / totalMagSum);
            } else {
                m.spectralCentroid = 0.0f;
            }

            double geomMean = std::exp(logMagSum / numBins);
            double arithMean = linMagSum / numBins;
            m.spectralFlatness = static_cast<float>(geomMean / std::max(eps, arithMean));
            m.spectralFlatness = std::clamp(m.spectralFlatness, 0.0f, 1.0f);
        } else {
            m.spectralCentroid = 0.0f;
            m.spectralFlatness = 0.0f;
        }
    }

    return m;
}

std::string AudioMeasurements::describe(double startBeat, double endBeat, const std::string& targetName) const {
    std::ostringstream ss;
    ss << std::fixed << std::setprecision(1);
    // R32 bug 4: these are quarter-note BEATS. Calling them "bars" told an AI an 8-bar part was 32 bars.
    ss << "beats " << startBeat << "-" << endBeat << " (" << targetName << "): ";
    if (silent) {
        ss << "silent (peak " << peakDbFS << " dBFS)";
        return ss.str();
    }
    ss << "peak " << peakDbFS << " dBFS, RMS " << rmsDbFS << " dBFS, ";
    if (loudnessMeasured) {
        ss << "integrated " << integratedLufs << " LUFS, ";
    } else {
        ss << "integrated loudness not measured, ";
    }
    if (truePeakMeasured) {
        ss << "true peak " << truePeakDbTP << " dBTP, ";
    }
    ss << clippingCount << " clipped samples, ";
    if (!unpitched) {
        ss << "tonal centre " << tonalCentre << " (" << pitchHz << " Hz), ";
    } else {
        // R32: not "unpitched" -- the reader follows one note at a time and could not name one.
        ss << "pitch not identified (several notes at once, or noise), ";
    }
    ss << "spectral flatness " << std::setprecision(3) << spectralFlatness;
    return ss.str();
}

juce::var AudioMeasurements::toVar() const {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("peak_dbfs", peakDbFS);
    obj->setProperty("peak_unit", "dBFS");
    obj->setProperty("peak_method", MeasurementMethods::kPeakSampleMagnitudeLabel);

    obj->setProperty("rms_dbfs", rmsDbFS);
    obj->setProperty("rms_unit", "dBFS");
    obj->setProperty("rms_method", MeasurementMethods::kRmsUnweightedAmplitudeLabel);

    // Integrated loudness. When it could not be measured the field is ABSENT
    // and a reason is given instead — a reader that looks for `integrated_lufs`
    // and does not find it has been told the truth, whereas a reader handed a
    // default of -14.0 has been told a lie that looks like knowledge.
    obj->setProperty("loudness_measured", loudnessMeasured);
    if (loudnessMeasured) {
        obj->setProperty("integrated_lufs", integratedLufs);
        obj->setProperty("integrated_lufs_unit", "LUFS");
        obj->setProperty("integrated_lufs_method", LoudnessMeter::integratedMethodLabel());
        obj->setProperty("integrated_lufs_gated_blocks", gatedBlockCount);
    } else if (!loudnessUnmeasuredReason.empty()) {
        obj->setProperty("integrated_lufs_unmeasured_reason", juce::String(loudnessUnmeasuredReason));
    }

    // True peak is a different measurement from sample peak above, and carries
    // its own unit (dBTP) and its oversampling factor so the two can never be
    // read as the same number.
    obj->setProperty("true_peak_measured", truePeakMeasured);
    if (truePeakMeasured) {
        obj->setProperty("true_peak_dbtp", truePeakDbTP);
        obj->setProperty("true_peak_unit", "dBTP");
        obj->setProperty("true_peak_method", LoudnessMeter::truePeakMethodLabel());
        obj->setProperty("true_peak_oversample_factor", truePeakOversampleFactor);
    }

    obj->setProperty("silent", silent);
    obj->setProperty("clipping_count", static_cast<int64_t>(clippingCount));
    obj->setProperty("duration_samples", durationSamples);
    obj->setProperty("duration_beats", durationBeats);
    obj->setProperty("duration_seconds", durationSeconds);

    obj->setProperty("pitch_hz", pitchHz);
    obj->setProperty("pitch_unit", "Hz");
    obj->setProperty("pitch_method", MeasurementMethods::kPitchYinAverageF0Label);

    obj->setProperty("pitch_confidence", pitchConfidence);
    obj->setProperty("pitch_confidence_method", "dominant pitch-class weight ratio");

    obj->setProperty("confidence_low", confidenceLow);
    // R32 (2026-11-04 retest): on clearly tonal piano + lead this said "unpitched: true",
    // "tonal_centre: Unpitched" -- a claim about the MUSIC an AI will trust, when it is only
    // the pitch reader (one note at a time) declining to answer. Silence is still "Unpitched";
    // a sound it could not read is "not identified", with the reason and where to look instead.
    const bool notIdentified = unpitched && !silent;
    obj->setProperty("unpitched", unpitched && !notIdentified);
    obj->setProperty("pitch_status", silent ? "silent" : (notIdentified ? "not_identified" : "identified"));
    obj->setProperty("tonal_centre", notIdentified ? juce::String("Not identified") : juce::String(tonalCentre));
    if (notIdentified)
        obj->setProperty("pitch_note", "The pitch reader follows one note at a time; chords, several "
                                       "instruments at once or noise are not analysed. For harmony, read the "
                                       "notes (get_selected_musical_context).");
    obj->setProperty("tonal_centre_method", "log-domain pitch-class histogram");

    obj->setProperty("spectral_centroid", spectralCentroid);
    obj->setProperty("spectral_centroid_unit", "Hz");
    obj->setProperty("spectral_centroid_method", "FFT magnitude-weighted mean frequency");

    obj->setProperty("spectral_flatness", spectralFlatness);
    obj->setProperty("spectral_flatness_unit", "ratio [0..1]");
    obj->setProperty("spectral_flatness_method", "FFT geometric / arithmetic mean magnitude");
    return juce::var(obj.get());
}

std::string AudioMeasurements::toJsonString() const {
    return juce::JSON::toString(toVar()).toStdString();
}

AudioMeasurements AudioMeasurements::fromVar(const juce::var& v) {
    AudioMeasurements m;
    auto* obj = v.getDynamicObject();
    if (!obj) return m;
    if (obj->hasProperty("peak_dbfs")) m.peakDbFS = static_cast<float>(obj->getProperty("peak_dbfs"));
    if (obj->hasProperty("rms_dbfs")) m.rmsDbFS = static_cast<float>(obj->getProperty("rms_dbfs"));
    if (obj->hasProperty("silent")) m.silent = static_cast<bool>(obj->getProperty("silent"));
    if (obj->hasProperty("clipping_count")) m.clippingCount = static_cast<uint64_t>(static_cast<int64_t>(obj->getProperty("clipping_count")));
    if (obj->hasProperty("duration_samples")) m.durationSamples = static_cast<int64_t>(obj->getProperty("duration_samples"));
    if (obj->hasProperty("duration_beats")) m.durationBeats = static_cast<double>(obj->getProperty("duration_beats"));
    if (obj->hasProperty("duration_seconds")) m.durationSeconds = static_cast<double>(obj->getProperty("duration_seconds"));
    if (obj->hasProperty("pitch_hz")) m.pitchHz = static_cast<float>(obj->getProperty("pitch_hz"));
    if (obj->hasProperty("pitch_confidence")) m.pitchConfidence = static_cast<float>(obj->getProperty("pitch_confidence"));
    if (obj->hasProperty("confidence_low")) m.confidenceLow = static_cast<bool>(obj->getProperty("confidence_low"));
    if (obj->hasProperty("unpitched")) m.unpitched = static_cast<bool>(obj->getProperty("unpitched"));
    if (obj->hasProperty("tonal_centre")) m.tonalCentre = obj->getProperty("tonal_centre").toString().toStdString();
    // R32: "not identified" is written for an AI to read; inside Tocco it keeps its old meaning.
    if (obj->getProperty("pitch_status").toString() == "not_identified") {
        m.unpitched = true;
        m.tonalCentre = "Unpitched";
    }
    if (obj->hasProperty("spectral_centroid")) m.spectralCentroid = static_cast<float>(obj->getProperty("spectral_centroid"));
    if (obj->hasProperty("spectral_flatness")) m.spectralFlatness = static_cast<float>(obj->getProperty("spectral_flatness"));
    if (obj->hasProperty("loudness_measured")) m.loudnessMeasured = static_cast<bool>(obj->getProperty("loudness_measured"));
    if (obj->hasProperty("integrated_lufs")) m.integratedLufs = static_cast<float>(obj->getProperty("integrated_lufs"));
    if (obj->hasProperty("integrated_lufs_gated_blocks")) m.gatedBlockCount = static_cast<int>(obj->getProperty("integrated_lufs_gated_blocks"));
    if (obj->hasProperty("integrated_lufs_unmeasured_reason")) m.loudnessUnmeasuredReason = obj->getProperty("integrated_lufs_unmeasured_reason").toString().toStdString();
    if (obj->hasProperty("true_peak_measured")) m.truePeakMeasured = static_cast<bool>(obj->getProperty("true_peak_measured"));
    if (obj->hasProperty("true_peak_dbtp")) m.truePeakDbTP = static_cast<float>(obj->getProperty("true_peak_dbtp"));
    if (obj->hasProperty("true_peak_oversample_factor")) m.truePeakOversampleFactor = static_cast<int>(obj->getProperty("true_peak_oversample_factor"));
    return m;
}

AudioMeasurements AudioMeasurements::fromJsonString(const std::string& json) {
    juce::var parsed = juce::JSON::parse(json);
    return fromVar(parsed);
}

} // namespace MusiqueBox
