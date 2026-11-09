#include <engine/TimingAnalysisJobs.h>
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in
#include <engine/MediaAdmission.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <algorithm>

namespace MusiqueBox {

namespace {

/** Open a recording for reading, or say in a sentence why it cannot be. */
std::unique_ptr<juce::AudioFormatReader> openRecording(const juce::File& file, juce::AudioFormatManager& formats, std::string& error) {
    if (!file.existsAsFile()) {
        error = "The recording '" + file.getFileName().toStdString() + "' is missing from disk, so it cannot be analysed. "
                "The take is unchanged.";
        return nullptr;
    }
    MusiqueBox::registerToccoFormats(formats);
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if (reader == nullptr || reader->lengthInSamples <= 0 || reader->sampleRate <= 0.0) {
        error = "The recording '" + file.getFileName().toStdString() + "' could not be read as audio. The take is unchanged.";
        return nullptr;
    }
    return reader;
}

/** Decode a whole recording into `out`. False with a sentence a person can act on. */
bool decodeRecording(const std::string& filePath, juce::AudioBuffer<float>& out, double& rate, std::string& error) {
    try {
        juce::AudioFormatManager formats;
        auto reader = openRecording(juce::File(filePath), formats, error);
        if (reader == nullptr) return false;
        if (static_cast<double>(reader->lengthInSamples) / reader->sampleRate > kTimingAnalysisMaxSeconds) {
            error = "The recording is longer than 20 minutes; timing analysis stops there rather than use gigabytes of memory.";
            return false;
        }
        // F53 s3: a cut-short file or a machine without room is named before allocating.
        if (const auto door = admitWholeDecodeOrWait(reader.get(), juce::File(filePath), "analyse its timing");
            !door.admitted()) {
            error = door.sentence + " The take is unchanged.";
            return false;
        }
        rate = reader->sampleRate;
        out.setSize(static_cast<int>(reader->numChannels), static_cast<int>(reader->lengthInSamples));
        if (!reader->read(&out, 0, out.getNumSamples(), 0, true, true)) {
            error = "Reading the recording stopped part-way. The take is unchanged.";
            return false;
        }
        return true;
    } catch (const std::exception& e) {
        error = std::string("Reading the recording failed: ") + e.what();
        return false;
    }
}

/** Write the outcome into the mailbox under its lock (nullptr = nobody is collecting). */
template <typename Mailbox, typename Fill>
void post(const std::shared_ptr<Mailbox>& box, bool ok, const std::string& error, Fill fill) {
    if (box == nullptr) return;
    std::lock_guard<std::mutex> lock(box->mutex);
    // A cancellation callback can win the lock just before the worker posts.
    if (ok && box->finished && !box->ok) return;
    if (ok) fill(*box); // publish only after the complete result was copied
    box->error = error;
    box->ok = ok;
    box->finished = true;
}

} // namespace

WaveformPeaks buildWaveformPeaks(const juce::AudioBuffer<float>& buffer, double sampleRate, int samplesPerBin) {
    WaveformPeaks peaks;
    peaks.sampleRate = sampleRate;
    peaks.lengthSamples = buffer.getNumSamples();
    peaks.samplesPerBin = std::max(1, samplesPerBin);
    const int bins = (buffer.getNumSamples() + peaks.samplesPerBin - 1) / peaks.samplesPerBin;
    peaks.mins.assign(static_cast<size_t>(bins), 0.0f);
    peaks.maxs.assign(static_cast<size_t>(bins), 0.0f);
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch) {
        const float* data = buffer.getReadPointer(ch);
        for (int i = 0; i < buffer.getNumSamples(); ++i) {
            const size_t b = static_cast<size_t>(i / peaks.samplesPerBin);
            peaks.mins[b] = std::min(peaks.mins[b], data[i]);
            peaks.maxs[b] = std::max(peaks.maxs[b], data[i]);
        }
    }
    return peaks;
}

std::string enqueueTransientAnalysis(const TransientJobInput& input, std::shared_ptr<TransientMailbox> mailbox) {
    if (mailbox) mailbox->input = input;
    // Exceptions and cancellation before the worker starts must finish the same
    // mailbox as an ordinary analysis refusal. No component is captured here.
    auto finishFailure = [mailbox](const Job& job) {
        if (job.status == JobStatus::Done) return;
        const auto reason = job.error.empty() ? "Transient analysis was cancelled or became stale. The take is unchanged." : job.error;
        post(mailbox, false, reason, [](TransientMailbox&) {});
    };
    auto work = [input, mailbox](std::function<bool()> isCancelled, std::function<void(float)> progress,
                                 std::string& outError, std::string& outResult) -> bool {
        juce::AudioBuffer<float> audio;
        double rate = 0.0;
        if (!decodeRecording(input.filePath, audio, rate, outError)) {
            post(mailbox, false, outError, [](TransientMailbox&) {});
            return false;
        }
        if (input.reversed) {
            const int begin = static_cast<int>(std::clamp<int64_t>(std::llround(input.sourceStartSeconds * rate), 0, audio.getNumSamples()));
            const int end = static_cast<int>(std::clamp<int64_t>(std::llround(input.sourceEndSeconds * rate), begin, audio.getNumSamples()));
            for (int c = 0; c < audio.getNumChannels(); ++c)
                std::reverse(audio.getWritePointer(c, begin), audio.getWritePointer(c, end));
        }
        progress(0.4f);
        TransientAnalysis analysis = detectTransients(audio, rate, input.sourceStartSeconds, input.sourceEndSeconds,
                                                      input.sensitivity, isCancelled);
        if (isCancelled()) {
            outError = "Transient detection was cancelled. The take is unchanged.";
            post(mailbox, false, outError, [](TransientMailbox&) {});
            return false;
        }
        outResult = transientAnalysisToJson(analysis);
        post(mailbox, true, {}, [&analysis](TransientMailbox& box) { box.analysis = analysis; });
        return true;
    };
    // Built as JSON, not glued from strings: an id is untrusted text and may hold a quote.
    juce::DynamicObject::Ptr ids = new juce::DynamicObject();
    ids->setProperty("region_id", juce::String(input.regionId));
    ids->setProperty("take_id", juce::String(input.takeId));
    const std::string payload = juce::JSON::toString(juce::var(ids.get()), true).toStdString();
    return JobQueue::getSharedJobQueue().enqueue("timing_transients", "Detect transients", 2, work, finishFailure, payload,
                                                  finishFailure, input.context);
}

std::string enqueueTimingWaveform(const std::string& filePath, std::shared_ptr<WaveformMailbox> mailbox) {
    auto work = [filePath, mailbox](std::function<bool()> isCancelled, std::function<void(float)>,
                                    std::string& outError, std::string&) -> bool {
        juce::AudioBuffer<float> audio;
        double rate = 0.0;
        if (!decodeRecording(filePath, audio, rate, outError) || isCancelled()) {
            if (outError.empty()) outError = "Loading the waveform was cancelled.";
            post(mailbox, false, outError, [](WaveformMailbox&) {});
            return false;
        }
        WaveformPeaks peaks = buildWaveformPeaks(audio, rate);
        post(mailbox, true, {}, [&peaks](WaveformMailbox& box) { box.peaks = std::move(peaks); });
        return true;
    };
    return JobQueue::getSharedJobQueue().enqueue("timing_waveform", "Load waveform for timing", 1, work);
}

} // namespace MusiqueBox
