/**
 * PitchAnalyzer.cpp — YIN Monophonic Pitch Analysis & Note Segmentation Implementation
 */
#include "PitchAnalyzer.h"
#include <engine/PitchStretchConfig.h>
#include <signalsmith-stretch.h>
#include <common/AppLogger.h>
#include <numeric>
#include <engine/JobQueue.h>
#include <stdexcept>
#include <chrono>

namespace MusiqueBox {

juce::var PitchProfile::toVar() const {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("regionId", juce::String(regionId));
    obj->setProperty("takeId", juce::String(takeId));
    obj->setProperty("sampleRate", sampleRate);

    juce::Array<juce::var> framesArr;
    for (const auto& f : frames) {
        juce::DynamicObject::Ptr fObj = new juce::DynamicObject();
        fObj->setProperty("timeSec", f.timeSec);
        fObj->setProperty("f0Hz", f.f0Hz);
        fObj->setProperty("confidence", f.confidence);
        framesArr.add(juce::var(fObj.get()));
    }
    obj->setProperty("frames", framesArr);

    juce::Array<juce::var> notesArr;
    for (const auto& n : noteEvents) {
        juce::DynamicObject::Ptr nObj = new juce::DynamicObject();
        nObj->setProperty("startSec", n.startSec);
        nObj->setProperty("durationSec", n.durationSec);
        nObj->setProperty("medianF0Hz", n.medianF0Hz);
        nObj->setProperty("targetPitch", n.targetPitch);
        nObj->setProperty("targetF0Hz", n.targetF0Hz);
        nObj->setProperty("offsetCents", n.offsetCents);
        notesArr.add(juce::var(nObj.get()));
    }
    obj->setProperty("noteEvents", notesArr);

    return juce::var(obj.get());
}

PitchProfile PitchProfile::fromVar(const juce::var& v) {
    PitchProfile profile;
    if (!v.isObject()) return profile;

    auto* obj = v.getDynamicObject();
    if (!obj) return profile;

    profile.regionId = obj->getProperty("regionId").toString().toStdString();
    profile.takeId = obj->getProperty("takeId").toString().toStdString();
    profile.sampleRate = static_cast<double>(obj->getProperty("sampleRate"));

    if (auto* fArr = obj->getProperty("frames").getArray()) {
        for (int i = 0; i < fArr->size(); ++i) {
            if (auto* fObj = fArr->getReference(i).getDynamicObject()) {
                PitchFrame frame;
                frame.timeSec = static_cast<double>(fObj->getProperty("timeSec"));
                frame.f0Hz = static_cast<float>(static_cast<double>(fObj->getProperty("f0Hz")));
                frame.confidence = static_cast<float>(static_cast<double>(fObj->getProperty("confidence")));
                profile.frames.push_back(frame);
            }
        }
    }

    if (auto* nArr = obj->getProperty("noteEvents").getArray()) {
        for (int i = 0; i < nArr->size(); ++i) {
            if (auto* nObj = nArr->getReference(i).getDynamicObject()) {
                PitchNoteEvent note;
                note.startSec = static_cast<double>(nObj->getProperty("startSec"));
                note.durationSec = static_cast<double>(nObj->getProperty("durationSec"));
                note.medianF0Hz = static_cast<double>(nObj->getProperty("medianF0Hz"));
                note.targetPitch = static_cast<int>(nObj->getProperty("targetPitch"));
                note.targetF0Hz = static_cast<double>(nObj->getProperty("targetF0Hz"));
                note.offsetCents = static_cast<double>(nObj->getProperty("offsetCents"));
                profile.noteEvents.push_back(note);
            }
        }
    }

    return profile;
}

std::string PitchProfile::toJsonString() const {
    return juce::JSON::toString(toVar(), false).toStdString();
}

PitchProfile PitchProfile::fromJsonString(const std::string& json) {
    auto parsed = juce::JSON::parse(juce::String(json));
    return fromVar(parsed);
}

PitchProfile PitchAnalyzer::analyzeBuffer(const juce::AudioBuffer<float>& buffer,
                                          double sampleRate,
                                          const std::string& regionId,
                                          const std::string& takeId,
                                          const std::string& tuningKey,
                                          Options options) {
    PitchProfile profile;
    profile.regionId = regionId;
    profile.takeId = takeId;
    profile.sampleRate = sampleRate;

    if (buffer.getNumSamples() <= 0 || sampleRate <= 0.0) {
        return profile;
    }

    int totalSamples = buffer.getNumSamples();
    int frameSize = options.frameSize;
    int hopSize = options.hopSize;
    int numChannels = buffer.getNumChannels();

    int tauMin = std::max(1, static_cast<int>(std::floor(sampleRate / options.maxFrequency)));
    int tauMax = std::min(frameSize / 2, static_cast<int>(std::ceil(sampleRate / options.minFrequency)));

    std::vector<float> monoChannel(totalSamples, 0.0f);
    for (int ch = 0; ch < numChannels; ++ch) {
        const float* readPtr = buffer.getReadPointer(ch);
        for (int i = 0; i < totalSamples; ++i) {
            monoChannel[i] += readPtr[i] / static_cast<float>(numChannels);
        }
    }

    std::vector<float> d(tauMax + 1, 0.0f);
    std::vector<float> dPrime(tauMax + 1, 0.0f);

    const auto analysisDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    for (int samplePos = 0; samplePos < totalSamples; samplePos += hopSize) {
        if (std::chrono::steady_clock::now() >= analysisDeadline)
            throw std::runtime_error("Pitch analysis exceeded 120 seconds; choose a shorter source clip.");
        if (JobQueue::currentJobShouldStop()) throw std::runtime_error("Pitch analysis cancelled.");
        double frameTimeSec = static_cast<double>(samplePos) / sampleRate;

        // Step 1 & 2: Calculate difference function d(tau)
        std::fill(d.begin(), d.end(), 0.0f);
        for (int tau = tauMin; tau <= tauMax; ++tau) {
            float sumDiff = 0.0f;
            int count = frameSize - tau;
            for (int j = 0; j < count; ++j) {
                int index = samplePos + j;
                int indexShift = index + tau;
                float s1 = (index < totalSamples) ? monoChannel[index] : 0.0f;
                float s2 = (indexShift < totalSamples) ? monoChannel[indexShift] : 0.0f;
                float diff = s1 - s2;
                sumDiff += diff * diff;
            }
            d[tau] = sumDiff;
        }

        // Step 3: Cumulative mean normalized difference function dPrime(tau)
        dPrime[0] = 1.0f;
        float runningSum = 0.0f;
        for (int tau = 1; tau <= tauMax; ++tau) {
            runningSum += d[tau];
            if (runningSum > 1e-9f && tau >= tauMin) {
                dPrime[tau] = d[tau] / (runningSum / static_cast<float>(tau));
            } else {
                dPrime[tau] = 1.0f;
            }
        }

        // Step 4: Absolute threshold dip selection
        int selectedTau = -1;
        for (int tau = tauMin; tau <= tauMax; ++tau) {
            if (dPrime[tau] < options.threshold) {
                while (tau + 1 <= tauMax && dPrime[tau + 1] < dPrime[tau]) {
                    tau++;
                }
                selectedTau = tau;
                break;
            }
        }

        if (selectedTau == -1) {
            // Find global minimum if no threshold dip
            float minVal = 1e9f;
            for (int tau = tauMin; tau <= tauMax; ++tau) {
                if (dPrime[tau] < minVal) {
                    minVal = dPrime[tau];
                    selectedTau = tau;
                }
            }
        }

        // Step 5: Parabolic interpolation around selectedTau
        float f0 = 0.0f;
        float confidence = 0.0f;

        if (selectedTau > tauMin && selectedTau < tauMax) {
            float s0 = dPrime[selectedTau - 1];
            float s1 = dPrime[selectedTau];
            float s2 = dPrime[selectedTau + 1];

            float denom = (2.0f * s1 - s0 - s2);
            float delta = 0.0f;
            if (std::abs(denom) > 1e-9f) {
                delta = (s2 - s0) / (2.0f * denom);
            }

            float refinedTau = static_cast<float>(selectedTau) + delta;
            float interpolatedDPrime = s1 - 0.25f * (s2 - s0) * delta;
            confidence = std::max(0.0f, std::min(1.0f, 1.0f - interpolatedDPrime));

            if (confidence >= options.confidenceFloor && refinedTau > 0.0f) {
                f0 = static_cast<float>(sampleRate) / refinedTau;
                if (f0 < options.minFrequency || f0 > options.maxFrequency) {
                    f0 = 0.0f;
                    confidence = 0.0f;
                }
            } else {
                f0 = 0.0f;
            }
        }

        PitchFrame frame;
        frame.timeSec = frameTimeSec;
        frame.f0Hz = f0;
        frame.confidence = confidence;
        profile.frames.push_back(frame);
    }

    profile.noteEvents = segmentNotes(profile.frames, sampleRate, hopSize, tuningKey, options.confidenceFloor);
    return profile;
}

namespace {
/** Each voiced frame's pitch (MIDI) averaged over the voiced frames within `radius` of it, so a
 *  vibrato swing evens out while a move to another note stays. Unvoiced frames get NaN. */
std::vector<double> smoothedMidi(const std::vector<PitchFrame>& frames, size_t radius, float floor) {
    std::vector<double> raw(frames.size(), std::nan("")), out(frames.size(), std::nan(""));
    for (size_t k = 0; k < frames.size(); ++k)
        if (frames[k].f0Hz > 0.0f && frames[k].confidence >= floor) raw[k] = 12.0 * std::log2(frames[k].f0Hz / 440.0);
    for (size_t k = 0; k < frames.size(); ++k) {
        if (std::isnan(raw[k])) continue;
        double sum = 0; int n = 0;
        for (size_t j = k > radius ? k - radius : 0; j <= std::min(frames.size() - 1, k + radius); ++j)
            if (!std::isnan(raw[j])) { sum += raw[j]; ++n; }
        out[k] = sum / n;
    }
    return out;
}

/** True when smoothed frames [at, at + hold) are all voiced and all at least 3/4 semitone from
 *  `averageMidi` on the same side: the singer has moved to another note. Side effects: none. */
bool movedAndHeld(const std::vector<double>& smooth, size_t at, size_t hold, double averageMidi) {
    if (at + hold > smooth.size()) return false;
    int side = 0;
    for (size_t k = at; k < at + hold; ++k) {
        if (std::isnan(smooth[k])) return false;
        const double away = smooth[k] - averageMidi;
        const int thisSide = away >= 0.75 ? 1 : away <= -0.75 ? -1 : 0;
        if (thisSide == 0 || (side != 0 && thisSide != side)) return false;
        side = thisSide;
    }
    return true;
}
} // namespace

std::vector<PitchNoteEvent> PitchAnalyzer::segmentNotes(const std::vector<PitchFrame>& frames,
                                                         double sampleRate,
                                                         int hopSize,
                                                         const std::string& tuningKey,
                                                         float confidenceFloor) {
    std::vector<PitchNoteEvent> notes;
    if (frames.empty() || sampleRate <= 0.0) return notes;

    double frameDurationSec = static_cast<double>(hopSize) / sampleRate;
    const size_t hold = static_cast<size_t>(std::max(1.0, std::ceil(0.08 / frameDurationSec)));
    const size_t radius = static_cast<size_t>(std::max(1.0, std::ceil(0.1 / frameDurationSec)));
    const size_t minimumSplit = 2 * radius;
    const auto smooth = smoothedMidi(frames, radius, confidenceFloor);

    size_t i = 0;
    while (i < frames.size()) {
        if (frames[i].f0Hz <= 0.0f || frames[i].confidence < confidenceFloor) {
            i++;
            continue;
        }

        size_t startIdx = i;
        std::vector<double> voicedFrequencies;

        // Hearing H1 follow-up: a note also ends where the pitch moves and stays moved, not only at
        // silence. Before, a phrase sung without a breath came back as ONE note at its middle
        // pitch, so the AI read one long note where the singer sang several, and tune_take pulled
        // the whole phrase toward that one pitch. Rule: at least 3/4 of a semitone from this
        // note's average, held for 80 ms, measured on pitch smoothed over 0.2 s so that vibrato
        // (about 6 swings a second) evens out. A note must be 0.2 s long before it can split, so
        // a very fast legato run can still read as fewer notes than were sung.
        double midiSum = 0;
        while (i < frames.size() && frames[i].f0Hz > 0.0f && frames[i].confidence >= confidenceFloor) {
            const size_t sung = i - startIdx;
            if (sung >= minimumSplit && movedAndHeld(smooth, i, hold, midiSum / static_cast<double>(sung))) break;
            voicedFrequencies.push_back(static_cast<double>(frames[i].f0Hz));
            midiSum += smooth[i];
            i++;
        }

        if (voicedFrequencies.empty()) continue;

        std::sort(voicedFrequencies.begin(), voicedFrequencies.end());
        double medianF0 = 0.0;
        size_t n = voicedFrequencies.size();
        if (n % 2 == 0) {
            medianF0 = (voicedFrequencies[n / 2 - 1] + voicedFrequencies[n / 2]) * 0.5;
        } else {
            medianF0 = voicedFrequencies[n / 2];
        }

        if (medianF0 <= 0.0) continue;

        double exactMidi = 69.0 + 12.0 * std::log2(medianF0 / 440.0);
        
        TuningDefinition tDef = getTuningByKey(tuningKey);
        int targetPitch = static_cast<int>(std::round(exactMidi));
        double targetF0 = 440.0 * std::pow(2.0, (targetPitch - 69.0) / 12.0);
        double tuningOffsetCents = 0.0;

        if (!tDef.cents.empty()) {
            double medianCentsFromA4 = 1200.0 * std::log2(medianF0 / 440.0);
            double octavesFromA4 = std::floor(medianCentsFromA4 / 1200.0);
            double centsInOctave = medianCentsFromA4 - octavesFromA4 * 1200.0;
            if (centsInOctave < 0.0) centsInOctave += 1200.0;

            double bestDiff = 1e9;
            double chosenCentsInOctave = 0.0;

            for (size_t idx = 0; idx < tDef.cents.size(); ++idx) {
                double diff = std::abs(centsInOctave - tDef.cents[idx]);
                if (diff > 600.0) diff = 1200.0 - diff;
                if (diff < bestDiff) {
                    bestDiff = diff;
                    chosenCentsInOctave = tDef.cents[idx];
                }
            }

            double chosenTargetCents = octavesFromA4 * 1200.0 + chosenCentsInOctave;
            if (centsInOctave > 600.0 && chosenCentsInOctave < 300.0) {
                chosenTargetCents += 1200.0;
            } else if (centsInOctave < 300.0 && chosenCentsInOctave > 900.0) {
                chosenTargetCents -= 1200.0;
            }
            targetF0 = 440.0 * std::pow(2.0, chosenTargetCents / 1200.0);
            double nearestMidi = 69.0 + chosenTargetCents / 100.0;
            targetPitch = static_cast<int>(std::round(nearestMidi));
            tuningOffsetCents = getCentsOffsetForPitchAndTuning(targetPitch, tuningKey);
        }

        double offsetCents = 1200.0 * std::log2(medianF0 / targetF0);

        PitchNoteEvent note;
        note.startSec = frames[startIdx].timeSec;
        note.durationSec = static_cast<double>(i - startIdx) * frameDurationSec;
        note.medianF0Hz = medianF0;
        note.targetPitch = targetPitch;
        note.targetF0Hz = targetF0;
        note.offsetCents = offsetCents;

        notes.push_back(note);
    }

    return notes;
}

std::shared_ptr<juce::AudioBuffer<float>> PitchAnalyzer::tuneAudioBuffer(
    const juce::AudioBuffer<float>& sourceBuf,
    double sampleRate,
    const PitchProfile& profile,
    float strengthPct,
    const std::string& tuningKey,
    float transitionMs)
{
    if (sourceBuf.getNumSamples() == 0 || sourceBuf.getNumChannels() == 0 || sampleRate <= 0.0) {
        return std::make_shared<juce::AudioBuffer<float>>(sourceBuf);
    }

    if (strengthPct <= 0.001f || profile.noteEvents.empty()) {
        return std::make_shared<juce::AudioBuffer<float>>(sourceBuf);
    }

    int numChannels = sourceBuf.getNumChannels();
    int totalSamples = sourceBuf.getNumSamples();

    std::vector<float> sampleSemitones(totalSamples, 0.0f);
    std::vector<float> wet(totalSamples, 0.0f);
    float alpha = std::clamp(strengthPct / 100.0f, 0.0f, 1.0f);

    for (const auto& note : profile.noteEvents) {
        int startSample = std::clamp(static_cast<int>(std::round(note.startSec * sampleRate)), 0, totalSamples);
        int endSample = std::clamp(static_cast<int>(std::round((note.startSec + note.durationSec) * sampleRate)), 0, totalSamples);

        double targetShiftCents = alpha * (-note.offsetCents);
        float semitones = static_cast<float>(targetShiftCents / 100.0);

        for (int s = startSample; s < endSample; ++s) {
            sampleSemitones[s] = semitones;
            const double edge = std::min(s - startSample, endSample - 1 - s);
            wet[s] = static_cast<float>(std::clamp(edge / (sampleRate * 0.005), 0.0, 1.0));
        }
    }

    int transitionSamples = static_cast<int>(std::round((transitionMs / 1000.0f) * sampleRate));
    if (transitionSamples > 1 && totalSamples > transitionSamples) {
        std::vector<float> smoothedSemitones = sampleSemitones;
        for (int i = 1; i < totalSamples; ++i) {
            float diff = sampleSemitones[i] - smoothedSemitones[i - 1];
            float maxStep = 1.0f / static_cast<float>(transitionSamples);
            if (std::abs(diff) > maxStep) {
                smoothedSemitones[i] = smoothedSemitones[i - 1] + (diff > 0.0f ? maxStep : -maxStep);
            }
        }
        sampleSemitones = smoothedSemitones;
    }

    // Process using fine 128-sample blocks to preserve 20ms transition smoothing
    const int blockSize = 128;
    signalsmith::stretch::SignalsmithStretch<float> stretcher;
    configurePitchStretch(stretcher, numChannels, sampleRate);

    int inputLatency = stretcher.inputLatency();
    int outputLatency = stretcher.outputLatency();

    int paddedInputLength = totalSamples + inputLatency + outputLatency + blockSize;
    juce::AudioBuffer<float> paddedInput(numChannels, paddedInputLength);
    paddedInput.clear();
    for (int c = 0; c < numChannels; ++c) {
        paddedInput.copyFrom(c, 0, sourceBuf, c, 0, totalSamples);
    }

    int latencyOffset = inputLatency + outputLatency;

    juce::AudioBuffer<float> processedOutput(numChannels, paddedInputLength + latencyOffset);
    processedOutput.clear();

    std::vector<const float*> inPtrs(numChannels);
    std::vector<float*> outPtrs(numChannels);

    const auto renderDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    for (int samplePos = 0; samplePos < paddedInputLength; samplePos += blockSize) {
        if (std::chrono::steady_clock::now() >= renderDeadline)
            throw std::runtime_error("Pitch render exceeded 120 seconds; choose a shorter source clip.");
        if (JobQueue::currentJobShouldStop()) throw std::runtime_error("Pitch rendering cancelled.");
        int curBlockSize = std::min(blockSize, paddedInputLength - samplePos);

        int srcIndex = std::clamp(samplePos - inputLatency, 0, totalSamples - 1);
        float semitones = sampleSemitones[srcIndex];

        stretcher.setTransposeSemitones(semitones);

        for (int c = 0; c < numChannels; ++c) {
            inPtrs[c] = paddedInput.getReadPointer(c, samplePos);
            outPtrs[c] = processedOutput.getWritePointer(c, samplePos);
        }

        stretcher.process(inPtrs, curBlockSize, outPtrs, curBlockSize);
    }

    for (int c = 0; c < numChannels; ++c) {
        outPtrs[c] = processedOutput.getWritePointer(c, paddedInputLength);
    }
    stretcher.flush(outPtrs, latencyOffset);

    auto outputBuf = std::make_shared<juce::AudioBuffer<float>>(numChannels, totalSamples);
    for (int c = 0; c < numChannels; ++c) {
        outputBuf->copyFrom(c, 0, processedOutput, c, latencyOffset, totalSamples);
        for (int s = 0; s < totalSamples; ++s) {
            const float original = sourceBuf.getSample(c, s);
            outputBuf->setSample(c, s, original + wet[s] * (outputBuf->getSample(c, s) - original));
        }
    }

    return outputBuf;
}

} // namespace MusiqueBox
