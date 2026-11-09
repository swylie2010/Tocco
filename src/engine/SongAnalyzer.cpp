/**
 * SongAnalyzer.cpp — In-DAW MIR Listening & Song Analysis Implementation
 */
#include "engine/SongAnalyzer.h"
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in
#include "engine/MeasurementMethods.h"
#include "engine/MediaAdmission.h"
#define _USE_MATH_DEFINES
#include <cmath>
#include <algorithm>
#include <array>
#include <numeric>
#include <iostream>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace MusiqueBox {

const double SongAnalyzer::KrumhanslMajorProfile[12] = {
    6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88
};

const double SongAnalyzer::KrumhanslMinorProfile[12] = {
    6.33, 2.68, 3.52, 5.38, 2.60, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17
};

const char* SongAnalyzer::KeyNames[12] = {
    "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
};

namespace {

bool cancelled(std::atomic<bool>* token, const std::function<bool()>& check = {}) {
    return (token != nullptr && token->load()) || (check && check());
}

double estimateEnvelopeTempo(const std::vector<double>& envelope,
                             double framesPerSecond,
                             float* confidence = nullptr) {
    if (confidence) *confidence = 0.0f;
    if (envelope.size() < 4 || framesPerSecond <= 0.0) return 0.0;
    double zeroLag = std::inner_product(envelope.begin(), envelope.end(), envelope.begin(), 0.0);
    int minLag = std::max(1, static_cast<int>(std::floor(60.0 * framesPerSecond / 200.0)));
    int maxLag = std::min(static_cast<int>(envelope.size()) - 1,
                          static_cast<int>(std::ceil(60.0 * framesPerSecond / 60.0)));
    double best = -1.0;
    int bestLag = 0;
    for (int lag = minLag; lag <= maxLag; ++lag) {
        double corr = 0.0;
        for (size_t i = 0; i + static_cast<size_t>(lag) < envelope.size(); ++i)
            corr += envelope[i] * envelope[i + static_cast<size_t>(lag)];
        if (corr > best) { best = corr; bestLag = lag; }
    }
    if (bestLag == 0 || zeroLag <= 1.0e-9) return 0.0;
    if (confidence) *confidence = static_cast<float>(std::clamp(best / zeroLag, 0.0, 1.0));
    return std::clamp(60.0 * framesPerSecond / bestLag, 60.0, 200.0);
}

std::array<double, 12> chromaForRange(const std::vector<float>& mono,
                                      int startSample,
                                      int endSample,
                                      double sampleRate,
                                      std::atomic<bool>* cancelToken,
                                      const std::function<bool()>& cancelCheck) {
    std::array<double, 12> chroma{};
    const int length = endSample - startSample;
    if (length < 64 || sampleRate <= 0.0) return chroma;
    const int stride = std::max(1, length / 4096);
    for (int midi = 48; midi <= 95; ++midi) {
        if (cancelled(cancelToken, cancelCheck)) return {};
        const double frequency = 440.0 * std::pow(2.0, (midi - 69.0) / 12.0);
        if (frequency < 200.0 || frequency > 2000.0) continue;
        double real = 0.0, imag = 0.0;
        for (int n = 0; n < length; n += stride) {
            const double phase = 2.0 * M_PI * frequency * n / sampleRate;
            const double sample = mono[static_cast<size_t>(startSample + n)];
            real += sample * std::cos(phase);
            imag -= sample * std::sin(phase);
        }
        chroma[static_cast<size_t>((midi % 12 + 12) % 12)] += std::hypot(real, imag);
    }
    return chroma;
}

double frameFeature(const std::vector<float>& mono, int start, int end) {
    if (end <= start + 1) return 0.0;
    double energy = 0.0, difference = 0.0;
    for (int i = start + 1; i < end; ++i) {
        const double value = mono[static_cast<size_t>(i)];
        energy += value * value;
        difference += std::abs(value - mono[static_cast<size_t>(i - 1)]);
    }
    const double count = static_cast<double>(end - start - 1);
    return std::sqrt(energy / count) + difference / count;
}

inline double computePearsonCorrelation(const double* x, const double* y, int n) {
    if (n <= 0) return 0.0;
    double sumX = 0.0, sumY = 0.0;
    for (int i = 0; i < n; ++i) {
        sumX += x[i];
        sumY += y[i];
    }
    double meanX = sumX / n;
    double meanY = sumY / n;

    double num = 0.0, denomX = 0.0, denomY = 0.0;
    for (int i = 0; i < n; ++i) {
        double dx = x[i] - meanX;
        double dy = y[i] - meanY;
        num += dx * dy;
        denomX += dx * dx;
        denomY += dy * dy;
    }
    double denom = std::sqrt(denomX * denomY);
    if (denom <= 1e-9) return 0.0;
    return num / denom;
}

} // namespace

SongAnalysisData SongAnalyzer::analyzeAudioBuffer(const juce::AudioBuffer<float>& buffer,
                                                  double sampleRate,
                                                  std::atomic<bool>* cancelToken,
                                                  std::function<void(float)> progressCb,
                                                  std::function<bool()> cancelCheck) {
    SongAnalysisData result;
    int numChannels = buffer.getNumChannels();
    int numSamples = buffer.getNumSamples();
    if (numChannels == 0 || numSamples == 0 || sampleRate <= 0.0) {
        result.hasAnalysis = false;
        return result;
    }

    if (progressCb) progressCb(0.05f);
    if (cancelled(cancelToken, cancelCheck)) return result;

    // Convert to mono float vector
    std::vector<float> mono(static_cast<size_t>(numSamples), 0.0f);
    for (int ch = 0; ch < numChannels; ++ch) {
        const float* ptr = buffer.getReadPointer(ch);
        for (int i = 0; i < numSamples; ++i) {
            mono[static_cast<size_t>(i)] += ptr[i] / static_cast<float>(numChannels);
        }
    }

    double totalSec = static_cast<double>(numSamples) / sampleRate;

    // 1. Envelope Autocorrelation Tempo Estimation (matching F42 measure.py)
    int frameSize = static_cast<int>(sampleRate * 0.02); // 20 ms
    int hopSize = static_cast<int>(sampleRate * 0.01);   // 10 ms
    if (frameSize < 1) frameSize = 1;
    if (hopSize < 1) hopSize = 1;

    std::vector<double> envelope;
    for (int i = 0; i + frameSize <= numSamples; i += hopSize) {
        double sumSq = 0.0;
        for (int j = 0; j < frameSize; ++j) {
            float s = mono[static_cast<size_t>(i + j)];
            sumSq += static_cast<double>(s * s);
        }
        envelope.push_back(std::sqrt(sumSq / frameSize));
    }

    double detectedBpm = 120.0;
    // R23 s2 rule 1: no starting guess. Until a peak is actually found there is no
    // confidence, and 0.5f was a number nobody measured sitting where one belonged.
    float bpmConf = 0.0f;
    bool bpmConfMeasured = false;

    if (!envelope.empty()) {
        double envMean = 0.0;
        for (double v : envelope) envMean += v;
        envMean /= static_cast<double>(envelope.size());
        for (double& v : envelope) v -= envMean;

        detectedBpm = estimateEnvelopeTempo(envelope, sampleRate / hopSize, &bpmConf);
        if (detectedBpm > 0.0) {
            detectedBpm = std::round(detectedBpm * 10.0) / 10.0;
            bpmConfMeasured = true;
        } else {
            detectedBpm = 120.0;
        }
    }

    result.detectedBpm = detectedBpm;
    result.bpmConfidence = bpmConf;
    result.bpmConfidenceMeasured = bpmConfMeasured;
    result.bpmMethod = MeasurementMethods::kTempoAutocorrelationOnsetEnvelopeLabel;

    if (progressCb) progressCb(0.35f);
    if (cancelled(cancelToken, cancelCheck)) return result;

    // Track tempo in overlapping local windows. A constant song emits one
    // event; a song that accelerates emits only material changes.
    double beatSec = 60.0 / detectedBpm;
    double barBeats = 4.0;
    double barSec = barBeats * beatSec;
    int numBars = std::max(1, static_cast<int>(std::floor(totalSec / barSec)));

    const int tempoWindowFrames = std::max(200, static_cast<int>(8.0 * sampleRate / hopSize));
    const int tempoHopFrames = std::max(100, tempoWindowFrames / 2);
    for (int begin = 0, eventIndex = 0; begin < static_cast<int>(envelope.size()); begin += tempoHopFrames) {
        if (cancelled(cancelToken, cancelCheck)) return result;
        const int end = std::min(static_cast<int>(envelope.size()), begin + tempoWindowFrames);
        std::vector<double> local(envelope.begin() + begin, envelope.begin() + end);
        float localConfidence = 0.0f;
        double localBpm = estimateEnvelopeTempo(local, sampleRate / hopSize, &localConfidence);
        if (localBpm <= 0.0) localBpm = detectedBpm;
        localBpm = std::round(localBpm * 10.0) / 10.0;
        if (result.detectedTempoEvents.empty() ||
            std::abs(localBpm - result.detectedTempoEvents.back().bpm) >= 2.0) {
            TempoEvent ev;
            ev.id = "tempo_ev_" + std::to_string(++eventIndex);
            TempoMap trackedTempo;
            trackedTempo.events = result.detectedTempoEvents;
            trackedTempo.sortEvents();
            ev.startBeat = trackedTempo.secondsToBeats(begin * hopSize / sampleRate, detectedBpm);
            ev.bpm = localBpm;
            ev.curveType = TempoCurveType::LinearRamp;
            result.detectedTempoEvents.push_back(ev);
        }
        if (end == static_cast<int>(envelope.size())) break;
    }
    if (result.detectedTempoEvents.empty()) {
        TempoEvent ev;
        ev.id = "tempo_ev_1";
        ev.startBeat = 0.0;
        ev.bpm = detectedBpm;
        ev.curveType = TempoCurveType::Step;
        result.detectedTempoEvents.push_back(ev);
    }

    // 2. Krumhansl-Schmuckler Chromagram Key Estimation
    double chroma[12] = {0.0};
    int nFft = std::min(numSamples, static_cast<int>(sampleRate * 4.0)); // use up to 4s for key estimate
    if (nFft > 0) {
        // Discrete FFT / DFT bin mapping for 12 pitch classes (55 Hz to 1760 Hz)
        for (int k = 1; k < nFft / 2; ++k) {
            double freq = (static_cast<double>(k) * sampleRate) / static_cast<double>(nFft);
            if (freq >= 55.0 && freq <= 1760.0) {
                double real = 0.0, imag = 0.0;
                int step = std::max(1, nFft / 1024);
                for (int n = 0; n < nFft; n += step) {
                    double angle = -2.0 * M_PI * k * n / nFft;
                    double val = static_cast<double>(mono[static_cast<size_t>(n)]);
                    real += val * std::cos(angle);
                    imag += val * std::sin(angle);
                }
                double mag = std::sqrt(real * real + imag * imag);
                double midiNote = 69.0 + 12.0 * std::log2(freq / 440.0);
                int pc = (static_cast<int>(std::round(midiNote)) % 12 + 12) % 12;
                chroma[pc] += mag;
            }
        }
    }

    double bestCorr = -1.0;
    std::string bestKey = "C";
    std::string bestMode = "major";

    for (int i = 0; i < 12; ++i) {
        double rotatedChroma[12];
        for (int j = 0; j < 12; ++j) {
            rotatedChroma[j] = chroma[(j + i) % 12];
        }

        double majCorr = computePearsonCorrelation(rotatedChroma, KrumhanslMajorProfile, 12);
        double minCorr = computePearsonCorrelation(rotatedChroma, KrumhanslMinorProfile, 12);

        if (majCorr > bestCorr) {
            bestCorr = majCorr;
            bestKey = KeyNames[i];
            bestMode = "major";
        }
        if (minCorr > bestCorr) {
            bestCorr = minCorr;
            bestKey = KeyNames[i];
            bestMode = "minor";
        }
    }

    result.detectedKeyRoot = bestKey;
    result.detectedKeyMode = bestMode;
    result.keyConfidence = static_cast<float>(std::max(0.0, std::min(1.0, bestCorr)));
    result.keyMethod = MeasurementMethods::kKeyKrumhanslSchmucklerChromaLabel;

    if (progressCb) progressCb(0.70f);
    if (cancelled(cancelToken, cancelCheck)) return result;

    // 3. Audio-derived Chromagram Triad Chord Estimation per bar
    int barSamples = static_cast<int>(sampleRate * barSec);
    for (int bar = 0; bar < numBars; ++bar) {
        int startSample = bar * barSamples;
        int endSample = std::min(numSamples, (bar + 1) * barSamples);
        const auto barChroma = chromaForRange(mono, startSample, endSample, sampleRate,
                                              cancelToken, cancelCheck);

        // Match against 12 major and 12 minor triad profiles. Scored into one flat
        // array so the RUNNER-UP is available: the winner alone cannot say whether it
        // won by a mile or by a hair, and that difference is the whole confidence.
        double templateScore[24];
        for (int r = 0; r < 12; ++r) {
            // Major triad: root, +4, +7
            templateScore[r] = barChroma[r] + barChroma[(r + 4) % 12] + barChroma[(r + 7) % 12];
            // Minor triad: root, +3, +7
            templateScore[r + 12] = barChroma[r] + barChroma[(r + 3) % 12] + barChroma[(r + 7) % 12];
        }

        int bestIdx = 0;
        for (int i = 1; i < 24; ++i) {
            if (templateScore[i] > templateScore[bestIdx]) bestIdx = i;
        }
        double runnerUp = -1.0;
        for (int i = 0; i < 24; ++i) {
            if (i != bestIdx && templateScore[i] > runnerUp) runnerUp = templateScore[i];
        }

        DetectedChordMarker chord;
        chord.beat = static_cast<double>(bar) * barBeats;
        chord.timeSec = chord.beat * beatSec;

        if (templateScore[bestIdx] > 0.0) {
            chord.chord = (bestIdx < 12) ? std::string(KeyNames[bestIdx])
                                         : std::string(KeyNames[bestIdx - 12]) + "m";
            // R23 s2 rule 1: MEASURED. The margin between the best-matching triad and
            // the runner-up, as a fraction of the best score. A bar whose chroma fits
            // two chords equally well scores near zero; a bar with one clear winner
            // scores high. Before R23 every chord in every bar was stamped 0.88f,
            // including bars where the top two templates were indistinguishable.
            chord.confidence = static_cast<float>(std::clamp(
                (templateScore[bestIdx] - runnerUp) / templateScore[bestIdx], 0.0, 1.0));
            chord.confidenceMeasured = true;
        } else {
            // No energy in this bar, so no template matched anything. Naming the song's
            // key here - which is what this code used to fall back to - would put a
            // chord on screen that the audio does not contain.
            chord.chord.clear();
            chord.confidence = 0.0f;
            chord.confidenceMeasured = false;
        }
        result.detectedChords.push_back(chord);
    }

    // 4. Audio-derived novelty segmentation. Boundaries are local peaks in a
    // one-second feature combining RMS and sample-to-sample movement.
    const int sectionFrame = std::max(1, static_cast<int>(sampleRate));
    std::vector<double> features;
    for (int start = 0; start < numSamples; start += sectionFrame)
        features.push_back(frameFeature(mono, start, std::min(numSamples, start + sectionFrame)));
    std::vector<double> novelty;
    for (size_t i = 1; i < features.size(); ++i)
        novelty.push_back(std::abs(features[i] - features[i - 1]));
    double medianNovelty = 0.0;
    if (!novelty.empty()) {
        auto sorted = novelty;
        std::sort(sorted.begin(), sorted.end());
        medianNovelty = sorted[sorted.size() / 2];
    }
    std::vector<double> boundaries{0.0};
    for (size_t i = 0; i < novelty.size(); ++i) {
        const double left = i == 0 ? 0.0 : novelty[i - 1];
        const double right = i + 1 == novelty.size() ? 0.0 : novelty[i + 1];
        const double threshold = std::max(1.0e-5, medianNovelty * 4.0);
        if (novelty[i] >= threshold && novelty[i] >= left && novelty[i] >= right &&
            static_cast<double>(i + 1) - boundaries.back() >= 2.0)
            boundaries.push_back(static_cast<double>(i + 1));
    }
    for (size_t s = 0; s < boundaries.size(); ++s) {
        SectionMarker sec;
        sec.id = "sec_" + std::to_string(s + 1);
        sec.name = "Section " + std::to_string(s + 1);
        sec.timeSec = boundaries[s];
        TempoMap trackedTempo;
        trackedTempo.events = result.detectedTempoEvents;
        trackedTempo.sortEvents();
        sec.beat = trackedTempo.secondsToBeats(sec.timeSec, detectedBpm);
        result.sectionMarkers.push_back(sec);
    }
    result.sectionMethod = MeasurementMethods::kStructureNoveltyRmsMovement1sLabel;

    result.hasAnalysis = true;

    if (progressCb) progressCb(1.0f);
    return result;
}

SongAnalysisData SongAnalyzer::analyzeAudioFile(const std::string& filePath,
                                                std::atomic<bool>* cancelToken,
                                                std::function<void(float)> progressCb,
                                                std::function<bool()> cancelCheck,
                                                std::string* whyNot) {
    SongAnalysisData result;
    result.sourceFilePath = filePath;

    // No analysis is an honest answer only if the caller can learn WHY (F53 s3).
    auto noAnalysis = [&](std::string sentence) {
        result.hasAnalysis = false;
        if (whyNot) *whyNot = std::move(sentence);
        return result;
    };
    juce::File file(filePath);
    if (!file.existsAsFile())
        return noAnalysis("'" + file.getFileName().toStdString() + "' is not there any more, so Tocco cannot analyse it.");

    juce::AudioFormatManager formatManager;
    MusiqueBox::registerToccoFormats(formatManager);

    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));
    // The door also answers a null reader ("could not be read as audio").
    if (const auto door = admitWholeDecodeOrWait(reader.get(), file, "analyse it");
        !door.admitted())
        return noAnalysis(door.sentence);

    int numChannels = static_cast<int>(reader->numChannels);
    int numSamples = static_cast<int>(reader->lengthInSamples);
    double sampleRate = reader->sampleRate;

    juce::AudioBuffer<float> buffer(numChannels, numSamples);
    if (!reader->read(&buffer, 0, numSamples, 0, true, true))
        return noAnalysis("'" + file.getFileName().toStdString() + "' could not be read to the end, so Tocco did not analyse it.");

    result = analyzeAudioBuffer(buffer, sampleRate, cancelToken, progressCb, cancelCheck);
    result.sourceFilePath = filePath;
    return result;
}

juce::var SongAnalyzer::toVar(const SongAnalysisData& data) {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("hasAnalysis", data.hasAnalysis);
    obj->setProperty("sourceFilePath", juce::String(data.sourceFilePath));
    obj->setProperty("detectedBpm", data.detectedBpm);
    obj->setProperty("bpmConfidence", data.bpmConfidence);
    obj->setProperty("detectedKeyRoot", juce::String(data.detectedKeyRoot));
    obj->setProperty("detectedKeyMode", juce::String(data.detectedKeyMode));
    obj->setProperty("keyConfidence", data.keyConfidence);
    obj->setProperty("bpmConfidenceMeasured", data.bpmConfidenceMeasured);
    obj->setProperty("bpmMethod", juce::String(data.bpmMethod));
    obj->setProperty("keyMethod", juce::String(data.keyMethod));
    obj->setProperty("sectionMethod", juce::String(data.sectionMethod));

    juce::Array<juce::var> tempoArr;
    // N36: events are found in time order but placed using a tempo still being worked out, so two
    // could come out reversed (beat 160, then 149). A reader expects them in song order.
    auto tempoInOrder = data.detectedTempoEvents;
    std::stable_sort(tempoInOrder.begin(), tempoInOrder.end(),
                     [](const TempoEvent& a, const TempoEvent& b) { return a.startBeat < b.startBeat; });
    for (const auto& ev : tempoInOrder) {
        juce::DynamicObject::Ptr evObj = new juce::DynamicObject();
        evObj->setProperty("id", juce::String(ev.id));
        evObj->setProperty("startBeat", ev.startBeat);
        evObj->setProperty("bpm", ev.bpm);
        evObj->setProperty("curveType", juce::String(tempoCurveTypeToString(ev.curveType)));
        tempoArr.add(juce::var(evObj.get()));
    }
    obj->setProperty("detectedTempoEvents", tempoArr);

    juce::Array<juce::var> chordArr;
    for (const auto& c : data.detectedChords) {
        juce::DynamicObject::Ptr cObj = new juce::DynamicObject();
        cObj->setProperty("timeSec", c.timeSec);
        cObj->setProperty("beat", c.beat);
        cObj->setProperty("chord", juce::String(c.chord));
        cObj->setProperty("confidence", c.confidence);
        cObj->setProperty("confidenceMeasured", c.confidenceMeasured);
        chordArr.add(juce::var(cObj.get()));
    }
    obj->setProperty("detectedChords", chordArr);

    juce::Array<juce::var> secArr;
    for (const auto& s : data.sectionMarkers) {
        juce::DynamicObject::Ptr sObj = new juce::DynamicObject();
        sObj->setProperty("id", juce::String(s.id));
        sObj->setProperty("name", juce::String(s.name));
        sObj->setProperty("timeSec", s.timeSec);
        sObj->setProperty("beat", s.beat);
        secArr.add(juce::var(sObj.get()));
    }
    obj->setProperty("sectionMarkers", secArr);

    return juce::var(obj.get());
}

SongAnalysisData SongAnalyzer::fromVar(const juce::var& v) {
    SongAnalysisData data;
    if (!v.isObject()) return data;

    data.hasAnalysis = v.getProperty("hasAnalysis", false);
    data.sourceFilePath = v.getProperty("sourceFilePath", "").toString().toStdString();
    data.detectedBpm = v.getProperty("detectedBpm", 120.0);
    data.bpmConfidence = static_cast<float>(v.getProperty("bpmConfidence", 1.0));
    data.detectedKeyRoot = v.getProperty("detectedKeyRoot", "C").toString().toStdString();
    data.detectedKeyMode = v.getProperty("detectedKeyMode", "major").toString().toStdString();
    data.keyConfidence = static_cast<float>(v.getProperty("keyConfidence", 1.0));
    data.bpmConfidenceMeasured = v.getProperty("bpmConfidenceMeasured", false);
    data.bpmMethod = v.getProperty("bpmMethod", "").toString().toStdString();
    data.keyMethod = v.getProperty("keyMethod", "").toString().toStdString();
    data.sectionMethod = v.getProperty("sectionMethod", "").toString().toStdString();

    if (v.hasProperty("detectedTempoEvents") && v.getProperty("detectedTempoEvents", juce::var()).isArray()) {
        auto* arr = v.getProperty("detectedTempoEvents", juce::var()).getArray();
        for (const auto& item : *arr) {
            TempoEvent ev;
            ev.id = item.getProperty("id", "").toString().toStdString();
            ev.startBeat = item.getProperty("startBeat", 0.0);
            ev.bpm = item.getProperty("bpm", 120.0);
            ev.curveType = tempoCurveTypeFromString(item.getProperty("curveType", "step").toString().toStdString());
            data.detectedTempoEvents.push_back(ev);
        }
    }

    if (v.hasProperty("detectedChords") && v.getProperty("detectedChords", juce::var()).isArray()) {
        auto* arr = v.getProperty("detectedChords", juce::var()).getArray();
        for (const auto& item : *arr) {
            DetectedChordMarker c;
            c.timeSec = item.getProperty("timeSec", 0.0);
            c.beat = item.getProperty("beat", 0.0);
            c.chord = item.getProperty("chord", "").toString().toStdString();
            c.confidence = static_cast<float>(item.getProperty("confidence", 1.0));
            c.confidenceMeasured = item.getProperty("confidenceMeasured", false);
            data.detectedChords.push_back(c);
        }
    }

    if (v.hasProperty("sectionMarkers") && v.getProperty("sectionMarkers", juce::var()).isArray()) {
        auto* arr = v.getProperty("sectionMarkers", juce::var()).getArray();
        for (const auto& item : *arr) {
            SectionMarker s;
            s.id = item.getProperty("id", "").toString().toStdString();
            s.name = item.getProperty("name", "").toString().toStdString();
            s.timeSec = item.getProperty("timeSec", 0.0);
            s.beat = item.getProperty("beat", 0.0);
            data.sectionMarkers.push_back(s);
        }
    }

    return data;
}

std::string SongAnalyzer::toJson(const SongAnalysisData& data) {
    return juce::JSON::toString(toVar(data)).toStdString();
}

SongAnalysisData SongAnalyzer::fromJson(const std::string& jsonString) {
    auto parsed = juce::JSON::parse(jsonString);
    return fromVar(parsed);
}

} // namespace MusiqueBox
