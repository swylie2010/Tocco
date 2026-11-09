#include "engine/StemSeparator.h"
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in
#include "agent/ServiceRegistry.h"
#include "agent/GuestServiceClient.h"
#include "engine/MediaAdmission.h"
#include <cmath>
#include <algorithm>
#include <array>
#include <numeric>
#include <thread>
#include <vector>

namespace MusiqueBox {

std::string StemSeparator::validateBandSplitRegistration() {
    return ServiceRegistry::getInstance().validateCapabilityRequest("stem_separator", "separate_stems");
}

std::string StemSeparator::resultLabel(bool usedBandSplit, const std::string& modelName) {
    if (usedBandSplit)
        return "Frequency-band split (not source separation)";
    return "Source separation — " + (modelName.empty() ? std::string("local model") : modelName);
}

namespace {

constexpr const char* requiredStemNames[] = {"vocals", "drums", "bass", "other"};

struct StagingDirectoryGuard {
    explicit StagingDirectoryGuard(juce::File directory) : dir(std::move(directory)) {}
    ~StagingDirectoryGuard() { if (armed && dir.exists()) dir.deleteRecursively(); }
    void release() { armed = false; }
    juce::File dir;
    bool armed{true};
};

struct SeparationGeneration {
    std::string id;
    juce::File staging;
    juce::File published;
};

bool createGeneration(const juce::File& root, SeparationGeneration& generation,
                      std::string& refusal) {
    if (!root.exists() && !root.createDirectory()) {
        refusal = "Could not create separation output root: "
            + root.getFullPathName().toStdString();
        return false;
    }
    generation.id = "sep_" + juce::Uuid().toString().toStdString();
    generation.published = root.getChildFile(generation.id);
    generation.staging = root.getChildFile("." + generation.id + ".staging");
    if (generation.published.exists() || generation.staging.exists()
        || !generation.staging.createDirectory()) {
        refusal = "Could not create a fresh separation staging directory";
        return false;
    }
    return true;
}

bool validateStemWave(const juce::File& file, const juce::File& containingDirectory,
                      std::string& refusal) {
    if (!file.existsAsFile() || !file.isAChildOf(containingDirectory)) {
        refusal = "Stem output is missing or outside its generation: "
            + file.getFullPathName().toStdString();
        return false;
    }
    juce::AudioFormatManager formats;
    MusiqueBox::registerToccoFormats(formats);
    auto reader = std::unique_ptr<juce::AudioFormatReader>(formats.createReaderFor(file));
    if (!reader || reader->numChannels == 0 || reader->sampleRate <= 0.0
        || reader->lengthInSamples <= 0) {
        refusal = "Stem output could not be reopened as non-empty audio: "
            + file.getFullPathName().toStdString();
        return false;
    }
    return true;
}

bool publishGeneration(const SeparationGeneration& generation,
                       const std::map<std::string, juce::File>& stagedFiles,
                       std::map<std::string, juce::File>& publishedFiles,
                       std::string& refusal) {
    for (const auto* name : requiredStemNames) {
        const auto found = stagedFiles.find(name);
        if (found == stagedFiles.end()
            || !validateStemWave(found->second, generation.staging, refusal))
            return false;
    }
    if (!generation.staging.moveFileTo(generation.published)) {
        refusal = "Could not atomically publish the completed separation generation";
        return false;
    }
    for (const auto* name : requiredStemNames)
        publishedFiles[name] = generation.published.getChildFile(
            stagedFiles.at(name).getFileName());
    return true;
}

/* F53 s4 (Q10) -- THE SPLIT WORKS IN CHUNKS.
   WHY: the split used to hold the whole mix, four whole bands, four more copies of
   them, and a whole "remainder" per band -- ~880 MiB for one 5-minute take. Its
   filters only ever look one sample back, so the same arithmetic can run a chunk
   at a time if each channel carries its filter memory from chunk to chunk. The
   buffer split and the file split both run THIS kernel, so they cannot drift. */
constexpr int kSplitChunkFrames = 16384; // ~0.34 s at 48 kHz; also how often Cancel is seen
constexpr size_t kBandCount = 4;
// Kernel order. Not requiredStemNames' order: this is the order results were always filled in.
constexpr const char* bandNames[kBandCount] = {"bass", "drums", "vocals", "other"};

struct BandCoefficients {
    float alphaBass, alphaLow, alphaHigh;
};

BandCoefficients coefficientsFor(double sampleRate) {
    // Bass: 1st-order low-pass at 250 Hz. Vocals: band-pass 300-3400 Hz.
    const float dt = 1.0f / static_cast<float>(sampleRate > 0 ? sampleRate : 44100.0);
    const auto alpha = [dt](float cutoffHz) { return dt / ((1.0f / (2.0f * 3.14159265f * cutoffHz)) + dt); };
    return {alpha(250.0f), alpha(300.0f), alpha(3400.0f)};
}

/** One channel's filter memory, carried across chunk edges. */
struct ChannelMemory {
    float lastBass{0.0f}, lastLow{0.0f}, lastHigh{0.0f};
    float previousHighPassed{0.0f}; // the drum band's "sample before", mix minus bass
    bool atStart{true};
};

/** Running Pearson sums of one band against the rest of the mix (mix - band), so the
    band's confidence needs neither the whole song nor a remainder copy. */
struct CorrelationSums {
    double n{0}, a{0}, b{0}, ab{0}, aa{0}, bb{0};
    void add(double x, double y) { n += 1; a += x; b += y; ab += x * y; aa += x * x; bb += y * y; }
    float correlation() const {
        if (n <= 0) return 0.0f;
        const double cov = ab - a * b / n, varA = aa - a * a / n, varB = bb - b * b / n;
        const double den = std::sqrt(std::max(0.0, varA) * std::max(0.0, varB));
        return den < 1e-9 ? 0.0f : static_cast<float>(cov / den);
    }
};

struct BandSplitter {
    BandCoefficients k;
    std::vector<ChannelMemory> memory;                       // per channel
    std::array<std::vector<CorrelationSums>, kBandCount> sums; // [band][channel]

    BandSplitter(double sampleRate, int channels) : k(coefficientsFor(sampleRate)), memory(static_cast<size_t>(channels)) {
        for (auto& perBand : sums) perBand.resize(static_cast<size_t>(channels));
    }

    /** Splits frames [0, count) of `mix` into out[band] at [outStart, outStart + count). */
    void run(const juce::AudioBuffer<float>& mix, int count,
             std::array<juce::AudioBuffer<float>*, kBandCount> out, int outStart) {
        for (int ch = 0; ch < mix.getNumChannels(); ++ch) {
            const float* in = mix.getReadPointer(ch);
            std::array<float*, kBandCount> o{};
            for (size_t b = 0; b < kBandCount; ++b) o[b] = out[b]->getWritePointer(ch, outStart);
            auto& m = memory[static_cast<size_t>(ch)];
            for (int i = 0; i < count; ++i)
                splitOne(in[i], m, o, i, static_cast<size_t>(ch));
        }
    }

    float confidence(size_t band) const {
        float sum = 0.0f;
        for (const auto& s : sums[band]) sum += s.correlation();
        const float correlation = sums[band].empty() ? 0.0f : sum / static_cast<float>(sums[band].size());
        return std::clamp(1.0f - std::abs(correlation), 0.0f, 1.0f);
    }

private:
    void splitOne(float sample, ChannelMemory& m, std::array<float*, kBandCount>& o, int i, size_t ch) {
        m.lastBass += k.alphaBass * (sample - m.lastBass);
        m.lastLow += k.alphaLow * (sample - m.lastLow);
        m.lastHigh += k.alphaHigh * ((sample - m.lastLow) - m.lastHigh);
        const float highPassed = sample - m.lastBass;
        const float transient = m.atStart ? 0.0f : std::abs(highPassed - m.previousHighPassed);
        const float drums = highPassed * std::min(1.0f, transient * 4.0f);
        const float bands[kBandCount] = {m.lastBass, drums, m.lastHigh,
                                         sample - (m.lastBass + m.lastHigh + drums * 0.5f)};
        for (size_t b = 0; b < kBandCount; ++b) {
            o[b][i] = bands[b];
            sums[b][ch].add(bands[b], static_cast<double>(sample) - bands[b]);
        }
        m.previousHighPassed = highPassed;
        m.atStart = false;
    }
};

void labelBandSplit(StemSeparationResult& result, const BandSplitter& splitter) {
    float confidenceSum = 0.0f;
    for (size_t b = 0; b < kBandCount; ++b) {
        result.perStemConfidence[bandNames[b]] = splitter.confidence(b);
        confidenceSum += result.perStemConfidence[bandNames[b]];
    }
    result.confidence = confidenceSum / static_cast<float>(kBandCount);
    // F46: the correlation-to-remainder values are diagnostics, not a calibrated
    // separation-quality claim. Do not display them as confidence.
    result.qualityAvailable = false;
    result.qualityBasis = "No known-isolated fixture calibration is available for this result";
    result.usedBandSplit = true;
    result.method = "frequency_band_split";
    result.displayLabel = StemSeparator::resultLabel(true);
}

} // namespace

float StemSeparator::calculateCorrelation(const float* signalA, const float* signalB, int numSamples) {
    if (!signalA || !signalB || numSamples <= 0) return 0.0f;

    double meanA = 0.0;
    double meanB = 0.0;
    for (int i = 0; i < numSamples; ++i) {
        meanA += signalA[i];
        meanB += signalB[i];
    }
    meanA /= numSamples;
    meanB /= numSamples;

    double num = 0.0;
    double denA = 0.0;
    double denB = 0.0;

    for (int i = 0; i < numSamples; ++i) {
        double diffA = signalA[i] - meanA;
        double diffB = signalB[i] - meanB;
        num += diffA * diffB;
        denA += diffA * diffA;
        denB += diffB * diffB;
    }

    double den = std::sqrt(denA * denB);
    if (den < 1e-9) return 0.0f;

    return static_cast<float>(num / den);
}

float StemSeparator::calculateBufferCorrelation(const juce::AudioBuffer<float>& bufA,
                                                 const juce::AudioBuffer<float>& bufB) {
    int numCh = std::min(bufA.getNumChannels(), bufB.getNumChannels());
    int numSamples = std::min(bufA.getNumSamples(), bufB.getNumSamples());
    if (numCh <= 0 || numSamples <= 0) return 0.0f;

    float sumCorr = 0.0f;
    for (int ch = 0; ch < numCh; ++ch) {
        sumCorr += calculateCorrelation(bufA.getReadPointer(ch), bufB.getReadPointer(ch), numSamples);
    }
    return sumCorr / numCh;
}

SeparationQualityReport StemSeparator::measureKnownSourceQuality(
        const juce::AudioBuffer<float>& estimate,
        const juce::AudioBuffer<float>& isolatedTruth,
        const std::vector<juce::AudioBuffer<float>>& interferingSources) {
    SeparationQualityReport report;
    report.sourceCorrelation = std::abs(calculateBufferCorrelation(estimate, isolatedTruth));
    report.crossLeakage = 0.0f;
    for (const auto& source : interferingSources)
        report.crossLeakage = std::max(report.crossLeakage,
            std::abs(calculateBufferCorrelation(estimate, source)));
    report.score = std::clamp(report.sourceCorrelation - report.crossLeakage, 0.0f, 1.0f);
    return report;
}

StemSeparationResult StemSeparator::separateAudioBuffer(const juce::AudioBuffer<float>& inputBuffer,
                                                         double sampleRate,
                                                         std::function<bool()> isCancelled) {
    StemSeparationResult result;

    std::string refusal = validateBandSplitRegistration();
    if (!refusal.empty()) {
        result.success = false;
        result.refusalReason = refusal;
        result.confidence = 0.0f;
        return result;
    }

    int numCh = inputBuffer.getNumChannels();
    int numSamples = inputBuffer.getNumSamples();
    if (numCh <= 0 || numSamples <= 0) {
        result.success = false;
        result.refusalReason = "Empty audio buffer";
        return result;
    }

    // The caller already holds the whole mix, so the bands are whole buffers too;
    // they are built in place and MOVED into the result (never copied).
    std::array<juce::AudioBuffer<float>, kBandCount> bands;
    std::array<juce::AudioBuffer<float>*, kBandCount> out{};
    for (size_t b = 0; b < kBandCount; ++b) {
        bands[b].setSize(numCh, numSamples);
        out[b] = &bands[b];
    }
    BandSplitter splitter(sampleRate, numCh);
    juce::AudioBuffer<float> chunk;
    for (int start = 0; start < numSamples; start += kSplitChunkFrames) {
        if (isCancelled && isCancelled()) {
            result.refusalReason = "Frequency-band split was cancelled";
            return result;
        }
        const int count = std::min(kSplitChunkFrames, numSamples - start);
        // A view onto the caller's samples, not a copy.
        chunk.setDataToReferTo(const_cast<float* const*>(inputBuffer.getArrayOfReadPointers()), numCh, start, count);
        splitter.run(chunk, count, out, start);
    }
    for (size_t b = 0; b < kBandCount; ++b)
        result.stems[bandNames[b]] = std::move(bands[b]);
    labelBandSplit(result, splitter);
    result.success = true;
    return result;
}

StemSeparationResult StemSeparator::separateAudioFileViaService(
        ProjectState& project,
        const juce::File& inputFile,
        const juce::File& outputDir,
        std::function<bool()> isCancelled,
        std::function<void(float)> reportProgress) {
    StemSeparationResult result;
    const std::string registration = ServiceRegistry::getInstance()
        .validateCapabilityRequest("stem_separator", "separate_stems");
    if (!registration.empty()) {
        result.refusalReason = registration;
        return result;
    }
    juce::File executable;
    const std::string executableError = ServiceRegistry::getInstance()
        .resolveServiceExecutable("stem_separator", executable);
    if (!executableError.empty()) {
        result.refusalReason = executableError;
        return result; // A missing guest never silently becomes a band split.
    }
    if (!inputFile.existsAsFile()) {
        result.refusalReason = "Input audio file does not exist: "
            + inputFile.getFullPathName().toStdString();
        return result;
    }
    SeparationGeneration generation;
    if (!createGeneration(outputDir, generation, result.refusalReason))
        return result;
    StagingDirectoryGuard stagingGuard(generation.staging);

    ServiceDefinition service;
    ServiceRegistry::getInstance().findService("stem_separator", service);
    GuestServiceClient client(project, "stem_separator", false);
    client.startGuest();
    if (!client.waitForHandshake(5000)) {
        result.refusalReason = "Stem separator guest failed to complete its handshake: "
            + executable.getFullPathName().toStdString();
        return result;
    }
    result.observedHandshake = true;

    const juce::File manifest = generation.staging.getChildFile(
        "separation_result_" + generation.id + ".json");
    juce::DynamicObject::Ptr payload = new juce::DynamicObject();
    payload->setProperty("input_path", inputFile.getFullPathName());
    payload->setProperty("output_dir", generation.staging.getFullPathName());
    payload->setProperty("manifest_path", manifest.getFullPathName());
    const std::string jobId = client.submitCapabilityJob(
        "stem_separator", "separate_stems", {}, 0.0, 0.0, juce::var(payload.get()));
    if (jobId.empty()) {
        result.refusalReason = "Stem separator guest refused the separate_stems job";
        return result;
    }

    const auto started = juce::Time::getMillisecondCounterHiRes();
    bool cancelSent = false;
    GuestJob terminal;
    bool haveTerminal = false;
    while (!haveTerminal) {
        if (!cancelSent && isCancelled && isCancelled()) {
            cancelSent = true;
            client.cancelJob(jobId);
        }
        for (const auto& job : client.getJobs()) {
            if (job.jobId != jobId) continue;
            if (job.progress > 0.0f) result.observedProgress = true;
            if (reportProgress) reportProgress(std::clamp(job.progress, 0.0f, 1.0f));
            if (job.status == "ok" || job.status == "error" || job.status == "cancelled") {
                terminal = job;
                haveTerminal = true;
            }
            break;
        }
        if (haveTerminal) break;
        if (juce::Time::getMillisecondCounterHiRes() - started > service.timeoutMs) {
            client.cancelJob(jobId);
            result.refusalReason = "Stem separator guest timed out after "
                + std::to_string(service.timeoutMs) + " ms";
            return result;
        }
        if (!client.isGuestAlive()) {
            result.refusalReason = "Stem separator guest died mid-job and was quarantined";
            return result;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    result.observedTerminalResult = true;
    if (terminal.status == "cancelled") {
        result.refusalReason = "Stem separation was cancelled; no tracks were committed";
        return result;
    }
    if (terminal.status == "error") {
        const bool allowedFallback = terminal.errorReason.rfind("MODEL_UNAVAILABLE:", 0) == 0
            || terminal.errorReason.rfind("RUNTIME_UNAVAILABLE:", 0) == 0;
        if (!allowedFallback) {
            result.refusalReason = terminal.errorReason.empty()
                ? "Stem separator guest failed" : terminal.errorReason;
            return result;
        }
        generation.staging.deleteRecursively();
        result = separateAudioFile(inputFile, outputDir, 44100.0, isCancelled);
        result.fallbackReason = terminal.errorReason;
        result.observedHandshake = true;
        result.observedProgress = true;
        result.observedTerminalResult = true;
        return result;
    }

    const juce::var parsed = juce::JSON::parse(manifest);
    auto* root = parsed.getDynamicObject();
    if (!root) {
        result.refusalReason = "Stem separator guest returned a malformed result manifest";
        return result;
    }
    result.usedBandSplit = false;
    result.method = root->getProperty("algorithm").toString().toStdString();
    result.modelName = root->getProperty("model").toString().toStdString();
    result.modelVersion = root->getProperty("model_version").toString().toStdString();
    result.license = root->getProperty("license").toString().toStdString();
    result.displayLabel = resultLabel(false, result.modelName);
    result.observedHandshake = true;
    result.observedTerminalResult = true;
    if (auto* quality = root->getProperty("quality").getDynamicObject()) {
        result.qualityAvailable = static_cast<bool>(quality->getProperty("available"));
        result.qualityBasis = quality->getProperty("basis").toString().toStdString();
        if (result.qualityAvailable)
            result.confidence = static_cast<float>(quality->getProperty("score"));
    }
    std::map<std::string, juce::File> stagedFiles;
    if (auto* stems = root->getProperty("stems").getDynamicObject()) {
        for (const auto& name : requiredStemNames) {
            const juce::File file(stems->getProperty(name).toString());
            if (!file.existsAsFile() || !file.isAChildOf(generation.staging)) {
                result.refusalReason = "Stem separator guest returned missing or out-of-project stem '"
                    + std::string(name) + "'";
                return result;
            }
            stagedFiles[name] = file;
        }
    }
    if (stagedFiles.size() != 4) {
        result.refusalReason = "Stem separator guest did not return all four stems";
        return result;
    }
    if (isCancelled && isCancelled()) {
        result.refusalReason = "Stem separation was cancelled; no files were published";
        return result;
    }
    if (!publishGeneration(generation, stagedFiles, result.stemFiles, result.refusalReason))
        return result;
    stagingGuard.release();
    result.success = true;
    return result;
}

StemSeparationResult StemSeparator::separateAudioFile(const juce::File& inputFile,
                                                       const juce::File& outputDir,
                                                       double sampleRate,
                                                       std::function<bool()> isCancelled,
                                                       StemSeparationWriteHooks writeHooks) {
    if (!inputFile.existsAsFile()) {
        StemSeparationResult res;
        res.success = false;
        res.refusalReason = "Input audio file does not exist: " + inputFile.getFullPathName().toStdString();
        return res;
    }

    juce::AudioFormatManager formatManager;
    MusiqueBox::registerToccoFormats(formatManager);
    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(inputFile));
    if (!reader) {
        StemSeparationResult res;
        res.success = false;
        res.refusalReason = "Failed to decode audio format for file: " + inputFile.getFullPathName().toStdString();
        return res;
    }

    if (isCancelled && isCancelled()) {
        StemSeparationResult res;
        res.refusalReason = "Frequency-band split was cancelled";
        return res;
    }

    // F53 s3 asked for room for six copies of the song here. Since s4 (Q10) the split
    // holds one chunk, so memory is not asked about (an unknown figure never refuses);
    // the door still refuses a broken, empty, cut-short or over-wide file by name.
    const auto door = admitWholeDecode(reader.get(), inputFile, "split it into bands", WholeDecodeLimits{});
    if (!door.admitted()) {
        StemSeparationResult res;
        res.refusalReason = door.sentence;
        return res;
    }
    const int numChannels = static_cast<int>(reader->numChannels);
    const int64_t totalFrames = reader->lengthInSamples;
    // Four 16-bit stems, each as long as the mix.
    const auto stemBytes = 4ull * static_cast<uint64_t>(totalFrames) * static_cast<uint64_t>(numChannels) * 2ull;
    if (auto why = storageRefusal(outputDir, stemBytes, kStorageSpareBytes); !why.empty()) {
        StemSeparationResult res;
        res.refusalReason = why;
        return res;
    }

    const double fileSampleRate = reader->sampleRate > 0 ? reader->sampleRate : sampleRate;
    StemSeparationResult result;
    SeparationGeneration generation;
    if (!createGeneration(outputDir, generation, result.refusalReason))
        return result;
    StagingDirectoryGuard stagingGuard(generation.staging);

    // Open all four writers first (in the published order, asking the test hook before each).
    juce::WavAudioFormat wavFormat;
    std::map<std::string, std::unique_ptr<juce::AudioFormatWriter>> writers;
    std::map<std::string, juce::File> stagedFiles;
    size_t stemIndex = 0;
    for (const auto* stemName : requiredStemNames) {
        if (writeHooks.allowWrite && !writeHooks.allowWrite(stemName, stemIndex)) {
            result.refusalReason = "Could not create writer for stem '" + std::string(stemName) + "'";
            return result;
        }
        const juce::File stemFile = generation.staging.getChildFile(std::string(stemName) + ".wav");
        std::unique_ptr<juce::OutputStream> outStream(stemFile.createOutputStream());
        if (!outStream) {
            result.refusalReason = "Could not open fresh stem output: " + stemFile.getFullPathName().toStdString();
            return result;
        }
        writers[stemName].reset(wavFormat.createWriterFor(outStream.get(), fileSampleRate,
                                                          static_cast<unsigned int>(numChannels), 16, {}, 0));
        if (!writers[stemName]) {
            result.refusalReason = "Could not create writer for stem '" + std::string(stemName) + "'";
            return result;
        }
        outStream.release(); // the writer owns it now
        stagedFiles[stemName] = stemFile;
        ++stemIndex;
    }

    // Read, split and write one chunk at a time.
    BandSplitter splitter(fileSampleRate, numChannels);
    juce::AudioBuffer<float> mix(numChannels, kSplitChunkFrames);
    std::array<juce::AudioBuffer<float>, kBandCount> bandChunks;
    std::array<juce::AudioBuffer<float>*, kBandCount> out{};
    for (size_t b = 0; b < kBandCount; ++b) {
        bandChunks[b].setSize(numChannels, kSplitChunkFrames);
        out[b] = &bandChunks[b];
    }
    for (int64_t start = 0; start < totalFrames; start += kSplitChunkFrames) {
        if (isCancelled && isCancelled()) {
            result.refusalReason = "Frequency-band split was cancelled";
            return result;
        }
        const int count = static_cast<int>(std::min<int64_t>(kSplitChunkFrames, totalFrames - start));
        if (!reader->read(&mix, 0, count, start, true, true)) {
            result.refusalReason = "'" + inputFile.getFileName().toStdString()
                + "' could not be read to the end, so Tocco did not split it.";
            return result;
        }
        splitter.run(mix, count, out, 0);
        for (size_t b = 0; b < kBandCount; ++b) {
            if (!writers.at(bandNames[b])->writeFromAudioSampleBuffer(bandChunks[b], 0, count)) {
                result.refusalReason = "Could not write complete stem '" + std::string(bandNames[b]) + "'";
                return result;
            }
        }
    }

    // Close each file (flushes it), reopen it to prove it is whole, then tell the hook.
    stemIndex = 0;
    for (const auto* stemName : requiredStemNames) {
        writers.at(stemName).reset();
        if (!validateStemWave(stagedFiles.at(stemName), generation.staging, result.refusalReason))
            return result;
        if (writeHooks.afterWrite) writeHooks.afterWrite(stemName, stemIndex);
        ++stemIndex;
    }
    labelBandSplit(result, splitter);
    if (isCancelled && isCancelled()) {
        result.success = false;
        result.refusalReason = "Frequency-band split was cancelled; no files were published";
        return result;
    }
    result.stemFiles.clear();
    if (!publishGeneration(generation, stagedFiles, result.stemFiles, result.refusalReason)) {
        result.success = false;
        return result;
    }
    stagingGuard.release();
    result.success = true;
    return result;
}

} // namespace MusiqueBox
