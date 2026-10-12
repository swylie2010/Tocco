#pragma once
#include <juce_audio_basics/juce_audio_basics.h>
#include <signalsmith-stretch.h>
#include <engine/SourceWindowTransform.h>
#include <engine/PitchStretchConfig.h>
#include <algorithm>
#include <vector>
#include <atomic>
#include <cmath>
#include <string>

namespace MusiqueBox {

enum class StretchStatus {
    None,
    Ready,
    Pending,
    Failed
};

inline std::string getStretchStatusMessage(StretchStatus status, double currentBpm = 0.0, double originalBpm = 0.0) {
    int targetBpmInt = static_cast<int>(std::round(currentBpm));
    switch (status) {
        case StretchStatus::Ready:
            return "Stretched to " + std::to_string(targetBpmInt) + " BPM";
        case StretchStatus::Pending:
            return "Stretching to " + std::to_string(targetBpmInt) + " BPM… (playing varispeed preview)";
        case StretchStatus::Failed:
            return "Stretch failed (playing varispeed fallback)";
        case StretchStatus::None:
        default:
            return "";
    }
}

/** Which part of its file a region actually shows, in that file's own samples.

    R29. A region is a WINDOW onto a file, not the file: `clipStartBeat` says how
    far in it begins and `lengthBeats` says how much of it is on show. Everything
    that shortens a region -- a punch, a trim, a split -- moves one of those two
    and leaves the file alone.

    WHY THIS EXISTS AS ITS OWN FUNCTION: the tempo-fit stretch used to measure the
    material with `getNumSamples()`, the whole decoded file, and then fit that into
    the shorter window. Cutting a take therefore played it about twice as fast and
    read the piece after the cut from past the end of its own buffer, which is
    silence. Both symptoms are one wrong length, so there is now one function that
    answers what the length is, and the stretch and the reader both ask it. */
struct RegionSourceWindow {
    int startSample{0};
    int numSamples{0};
};

/** Resolve a region's clip window against a decoded file.

    @param clipStartBeat   how far into the material the region starts, in the beats
                           of `fileBpm` -- the same reading `renderRegionSamples`
                           takes, so the stretch and the playback agree.
    @param lengthBeats     how much material the region shows, in those same beats.
    @param fileBpm         the file's own tempo. Zero or less means the file carries
                           no tempo, so no beat can be turned into a sample and the
                           whole file is the window.
    @param fileSR          the file's sample rate.
    @param fileTotalSamples length of the decoded file. The window is clamped inside
                           it: a region longer than its material shows what there is.
    @returns the window. `numSamples` is 0 when the region starts past the end of
             its own file, which callers must treat as "nothing to play". */
inline RegionSourceWindow regionSourceWindow(double clipStartBeat, double lengthBeats,
                                             double fileBpm, double fileSR, int fileTotalSamples) {
    RegionSourceWindow window;
    if (fileTotalSamples <= 0) return window;
    if (fileBpm <= 0.0 || fileSR <= 0.0 || lengthBeats <= 0.0) {
        window.numSamples = fileTotalSamples;
        return window;
    }
    const double secondsPerBeat = 60.0 / fileBpm;
    const double startSamples = std::max(0.0, clipStartBeat) * secondsPerBeat * fileSR;
    window.startSample = static_cast<int>(std::min(std::round(startSamples),
                                                   static_cast<double>(fileTotalSamples)));
    const double windowSamples = lengthBeats * secondsPerBeat * fileSR;
    const int available = fileTotalSamples - window.startSample;
    window.numSamples = static_cast<int>(std::min(std::round(windowSamples),
                                                  static_cast<double>(available)));
    window.numSamples = std::max(0, window.numSamples);
    return window;
}

enum class KeyMatchStatus {
    Matched,
    NoKeyData,
    ModeMismatch,
    TempoTooFar
};

inline std::string getLoopMode(const std::string& key) {
    if (key.empty()) return "";
    if (key.back() == 'm' || key.back() == 'M') return "minor";
    return "major";
}

inline double calculateKeyTransposeSemitones(const std::string& loopKey, const std::string& projRoot, const std::string& projScale = "") {
    juce::ignoreUnused(projScale);
    if (loopKey.empty() || projRoot.empty()) return 0.0;

    auto getRootIndex = [](const std::string& k) -> int {
        if (k.empty()) return -1;
        std::string root = "";
        root += k[0];
        if (k.length() > 1 && (k[1] == '#' || k[1] == 'b')) {
            root += k[1];
        }
        if (root == "C") return 0;
        if (root == "C#" || root == "Db") return 1;
        if (root == "D") return 2;
        if (root == "D#" || root == "Eb") return 3;
        if (root == "E") return 4;
        if (root == "F") return 5;
        if (root == "F#" || root == "Gb") return 6;
        if (root == "G") return 7;
        if (root == "G#" || root == "Ab") return 8;
        if (root == "A") return 9;
        if (root == "A#" || root == "Bb") return 10;
        if (root == "B") return 11;
        return -1;
    };

    int loopRootIdx = getRootIndex(loopKey);
    int projRootIdx = getRootIndex(projRoot);
    if (loopRootIdx < 0 || projRootIdx < 0) return 0.0;

    int diff = projRootIdx - loopRootIdx;
    while (diff > 5) diff -= 12;
    while (diff < -6) diff += 12;
    return static_cast<double>(diff);
}

inline std::string detectKeyFromFilename(const std::string& filename) {
    size_t bpmPos = filename.find("BPM");
    if (bpmPos != std::string::npos) {
        size_t keyStart = filename.find('_', bpmPos);
        if (keyStart != std::string::npos && keyStart + 1 < filename.length()) {
            std::string sub = filename.substr(keyStart + 1);
            size_t endPos = sub.find_first_of("_.- ");
            std::string keyCandidate = (endPos != std::string::npos) ? sub.substr(0, endPos) : sub;
            if (!keyCandidate.empty() && (keyCandidate[0] >= 'A' && keyCandidate[0] <= 'G')) {
                return keyCandidate;
            }
        }
    }
    return "";
}

/**
 * Reads a decimal number out of a filename fragment. A fragment that is not a number
 * means "this filename does not state a BPM", which is the ordinary case, not an error.
 */
inline bool tryParseDouble(const std::string& text, double& outValue) {
    if (text.empty()) return false;
    try {
        size_t consumed = 0;
        const double value = std::stod(text, &consumed);
        if (consumed != text.size()) return false;
        outValue = value;
        return true;
    } catch (const std::invalid_argument&) {
        return false;
    } catch (const std::out_of_range&) {
        return false;
    }
}

/**
 * The tempo a filename claims, or 0 when it claims none.
 *
 * Lives here rather than in CommandVocabulary.h (F47 stage 2) because preview,
 * insertion and the agent must reach the SAME parser, and CommandVocabulary pulls
 * in the whole engine. detectKeyFromFilename is directly above it for the same
 * reason: these two are the pack-annotation fallbacks and they belong together.
 */
inline double detectBpmFromFilename(const std::string& name) {
    std::string lowerName = name;
    for (auto& c : lowerName) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    
    // Pattern 1: find digits followed by "bpm" or " bpm" or "_bpm"
    size_t bpmPos = lowerName.find("bpm");
    if (bpmPos != std::string::npos) {
        // Look backwards for digits
        size_t idx = bpmPos;
        while (idx > 0 && (lowerName[idx - 1] == ' ' || lowerName[idx - 1] == '_' || lowerName[idx - 1] == '-')) {
            --idx;
        }
        size_t digitEnd = idx;
        while (idx > 0 && std::isdigit(static_cast<unsigned char>(lowerName[idx - 1]))) {
            --idx;
        }
        if (digitEnd > idx) {
            double val = 0.0;
            if (tryParseDouble(lowerName.substr(idx, digitEnd - idx), val) && val >= 10.0 && val <= 999.0) {
                return val;
            }
        }
        
        // Pattern 2: "bpm" followed by digits (e.g. "bpm120", "bpm_120")
        idx = bpmPos + 3;
        while (idx < lowerName.size() && (lowerName[idx] == ' ' || lowerName[idx] == '_' || lowerName[idx] == '-')) {
            ++idx;
        }
        size_t digitStart = idx;
        while (idx < lowerName.size() && std::isdigit(static_cast<unsigned char>(lowerName[idx]))) {
            ++idx;
        }
        if (idx > digitStart) {
            double val = 0.0;
            if (tryParseDouble(lowerName.substr(digitStart, idx - digitStart), val) && val >= 10.0 && val <= 999.0) {
                return val;
            }
        }
    }
    
    // Pattern 3: Standalone number surrounded by delimiters (Realistic BPM range: 50 to 220)
    std::string delimiters = " _-.";
    size_t start = 0;
    size_t end = lowerName.find_first_of(delimiters);
    while (end != std::string::npos || start < lowerName.size()) {
        std::size_t len = (end == std::string::npos) ? (lowerName.size() - start) : (end - start);
        std::string token = lowerName.substr(start, len);
        if (!token.empty()) {
            bool allDigits = true;
            for (char c : token) {
                if (!std::isdigit(static_cast<unsigned char>(c))) {
                    allDigits = false;
                    break;
                }
            }
            if (allDigits) {
                double val = 0.0;
                if (tryParseDouble(token, val) && val >= 50.0 && val <= 220.0) {
                    return val;
                }
            }
        }
        if (end == std::string::npos) break;
        start = end + 1;
        end = lowerName.find_first_of(delimiters, start);
    }
    return 0.0;
}

inline KeyMatchStatus evaluateLoopMatch(const std::string& loopKey, double loopBpm, const std::string& projRoot, const std::string& projScale, double projBpm, std::string& outMessage) {
    if (loopBpm > 0.0 && projBpm > 0.0) {
        double ratio = projBpm / loopBpm;
        if (ratio < 0.25 || ratio > 4.0) {
            outMessage = "not matched — tempo too far";
            return KeyMatchStatus::TempoTooFar;
        }
    }
    if (loopKey.empty() || projRoot.empty()) {
        outMessage = "not matched — no key data";
        return KeyMatchStatus::NoKeyData;
    }

    std::string lMode = getLoopMode(loopKey);
    std::string pScale = projScale;
    for (auto& c : pScale) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (!lMode.empty() && !pScale.empty() && lMode != pScale) {
        outMessage = "not matched — mode mismatch (" + lMode + " vs " + pScale + ")";
        return KeyMatchStatus::ModeMismatch;
    }

    double semitones = calculateKeyTransposeSemitones(loopKey, projRoot, projScale);
    int semitonesInt = static_cast<int>(std::round(semitones));
    outMessage = std::string("matched (") + (semitonesInt >= 0 ? "+" : "") + std::to_string(semitonesInt) + " st)";
    return KeyMatchStatus::Matched;
}

class AudioStretcher {
public:
    static inline std::atomic<int> sStretchCallCount{0};

    static void resetCallCount() {
        sStretchCallCount.store(0);
    }

    static int getCallCount() {
        return sStretchCallCount.load();
    }

    static std::shared_ptr<juce::AudioBuffer<float>> stretchAndTransposeBufferForRegion(
        const juce::AudioBuffer<float>& sourceBuf,
        double fileSR,
        double ratio,
        double semitones)
    {
        if (sourceBuf.getNumSamples() == 0 || sourceBuf.getNumChannels() == 0) {
            return nullptr;
        }

        double clampedRatio = std::clamp(ratio, 0.25, 4.0);

        if (std::abs(clampedRatio - 1.0) < 1e-4 && std::abs(semitones) < 1e-4) {
            return std::make_shared<juce::AudioBuffer<float>>(sourceBuf);
        }

        sStretchCallCount.fetch_add(1);

        int numChans = sourceBuf.getNumChannels();
        int inputSamples = sourceBuf.getNumSamples();
        int outputSamples = static_cast<int>(std::round(inputSamples / clampedRatio));

        if (outputSamples <= 0) {
            return std::make_shared<juce::AudioBuffer<float>>(sourceBuf);
        }

        signalsmith::stretch::SignalsmithStretch<float> stretcher;
        stretcher.presetDefault(numChans, fileSR);
        if (std::abs(semitones) >= 1e-4) {
            stretcher.setTransposeSemitones(semitones);
        }

        auto outputBuf = std::make_shared<juce::AudioBuffer<float>>(numChans, outputSamples);
        outputBuf->clear();

        std::vector<const float*> inputPointers(numChans);
        std::vector<float*> outputPointers(numChans);
        for (int c = 0; c < numChans; ++c) {
            inputPointers[c] = sourceBuf.getReadPointer(c);
            outputPointers[c] = outputBuf->getWritePointer(c);
        }

        stretcher.process(inputPointers, inputSamples, outputPointers, outputSamples);
        return outputBuf;
    }

    /** Stretch one region's worth of `sourceBuf`, segment by segment.

        `inputStartSample` (R29) is where the region's material begins in the file.
        It defaults to 0 because most callers hand over a whole file, but a region
        that was trimmed, split or punched shows a window that starts later, and
        reading from 0 for one of those plays the wrong part of the take. */
    static std::shared_ptr<juce::AudioBuffer<float>> stretchAndTransposeBufferForRegionSegmented(
        const juce::AudioBuffer<float>& sourceBuf,
        double fileSR,
        const std::vector<std::pair<int, int>>& segmentSampleCounts,
        double semitones,
        int inputStartSample = 0, bool reversed = false)
    {
        if (reversed) {
            int64_t frames = 0;
            for (const auto& segment : segmentSampleCounts) frames += segment.first;
            if (frames <= 0 || frames > sourceBuf.getNumSamples()) return nullptr;
            auto window = reversedSourceWindow(sourceBuf, inputStartSample, static_cast<int>(frames));
            if (!window) return nullptr;
            const bool unchangedRate = std::all_of(segmentSampleCounts.begin(), segmentSampleCounts.end(),
                [](const auto& segment) { return segment.first == segment.second; });
            if (unchangedRate && std::abs(semitones) < 1e-4) return window;
            return stretchAndTransposeBufferForRegionSegmented(*window, fileSR, segmentSampleCounts, semitones);
        }
        if (sourceBuf.getNumSamples() == 0 || sourceBuf.getNumChannels() == 0 || segmentSampleCounts.empty()) {
            return nullptr;
        }
        if (inputStartSample < 0 || inputStartSample >= sourceBuf.getNumSamples()) {
            return nullptr;
        }

        sStretchCallCount.fetch_add(1);

        int numChans = sourceBuf.getNumChannels();
        long long totalOutputSamples = 0;
        for (const auto& seg : segmentSampleCounts) {
            totalOutputSamples += seg.second;
        }

        if (totalOutputSamples <= 0 || totalOutputSamples > 500000000LL) {
            return nullptr;
        }
        
        int totalOutputSamplesInt = static_cast<int>(totalOutputSamples);

        signalsmith::stretch::SignalsmithStretch<float> stretcher;
        if (std::abs(semitones) >= 1e-4) configurePitchStretch(stretcher, numChans, fileSR);
        else stretcher.presetDefault(numChans, fileSR);
        if (std::abs(semitones) >= 1e-4) {
            stretcher.setTransposeSemitones(semitones);
        }

        auto outputBuf = std::make_shared<juce::AudioBuffer<float>>(numChans, totalOutputSamplesInt);
        outputBuf->clear();

        int inOffset = inputStartSample;
        int outOffset = 0;

        for (const auto& seg : segmentSampleCounts) {
            int inLen = std::min(seg.first, sourceBuf.getNumSamples() - inOffset);
            int outLen = seg.second;
            if (inLen <= 0 || outLen <= 0) continue;

            std::vector<const float*> inputPointers(numChans);
            std::vector<float*> outputPointers(numChans);
            for (int c = 0; c < numChans; ++c) {
                inputPointers[c] = sourceBuf.getReadPointer(c, inOffset);
                outputPointers[c] = outputBuf->getWritePointer(c, outOffset);
            }

            // Complete-buffer processing pre-rolls and flushes the vocoder,
            // aligning each segment to its own beat range. The old continuous
            // `process` path exposed a different delay after a tempo-map joint
            // than it did under a flat map. Very short sections still use the
            // streaming path when Signalsmith cannot pre-roll them.
            if (!stretcher.exact(inputPointers, inLen, outputPointers, outLen))
                stretcher.process(inputPointers, inLen, outputPointers, outLen);
            inOffset += inLen;
            outOffset += outLen;
        }

        return outputBuf;
    }

    static std::shared_ptr<juce::AudioBuffer<float>> stretchBufferForRegion(
        const juce::AudioBuffer<float>& sourceBuf,
        double fileSR,
        double ratio)
    {
        return stretchAndTransposeBufferForRegion(sourceBuf, fileSR, ratio, 0.0);
    }
};

} // namespace MusiqueBox

