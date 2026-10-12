#include <engine/MediaAdmission.h>
#include <engine/ResourceReport.h>
#include <engine/JobQueue.h>
#include <algorithm>
#include <mutex>
#include <thread>

namespace MusiqueBox {

namespace {

MediaAdmission refuse(const char* code, std::string sentence, uint64_t needed = 0) {
    MediaAdmission out;
    out.code = code;
    out.sentence = std::move(sentence);
    out.neededBytes = needed;
    return out;
}

std::string minutesOf(int64_t frames, double rate) {
    if (rate <= 0.0) return "an unknown length";
    const auto seconds = static_cast<int64_t>(static_cast<double>(frames) / rate);
    return std::to_string(seconds / 60) + ":" + (seconds % 60 < 10 ? "0" : "") + std::to_string(seconds % 60);
}

/** The header's own claims: is there audio, and is its shape one Tocco can hold? */
MediaAdmission checkShape(const juce::AudioFormatReader& reader, const std::string& name,
                          const std::string& forWhat, const WholeDecodeLimits& limits) {
    if (reader.lengthInSamples <= 0 || reader.sampleRate <= 0.0)
        return refuse("media_empty", name + " contains no audio, so Tocco cannot " + forWhat + ".");
    if (reader.numChannels == 0 || static_cast<int64_t>(reader.numChannels) > limits.maxChannels)
        return refuse("media_too_many_channels", name + " says it has " + std::to_string(reader.numChannels)
            + " channels; Tocco reads up to " + std::to_string(limits.maxChannels)
            + ", so it cannot " + forWhat + ". The file may be damaged.");
    if (reader.lengthInSamples > limits.maxFrames)
        return refuse("media_too_long", name + " is " + minutesOf(reader.lengthInSamples, reader.sampleRate)
            + " long, more than Tocco can load whole, so it cannot " + forWhat
            + ". Use a shorter piece of it.");
    return {};
}

} // namespace

bool looksTruncated(const juce::AudioFormatReader& reader, int64_t fileBytes) {
    const auto format = reader.getFormatName();
    const bool uncompressed = format.containsIgnoreCase("WAV") || format.containsIgnoreCase("AIFF");
    if (!uncompressed || reader.bitsPerSample == 0 || fileBytes < 0) return false;
    const auto frameBytes = estimateFloatBufferBytes(reader.lengthInSamples, reader.numChannels);
    if (!frameBytes) return false;
    // Float bytes are 4 per sample; the file's are bitsPerSample/8 per sample.
    const uint64_t audioBytes = *frameBytes / sizeof(float) * (reader.bitsPerSample / 8u);
    return static_cast<uint64_t>(fileBytes) < audioBytes;
}

MediaAdmission admitWholeDecode(const juce::AudioFormatReader* reader, const juce::File& file,
                                const std::string& forWhat, const WholeDecodeLimits& limits) {
    const std::string name = "'" + file.getFileName().toStdString() + "'";
    if (reader == nullptr)
        return refuse("media_unreadable", name + " could not be read as audio, so Tocco cannot " + forWhat + ".");
    if (auto shape = checkShape(*reader, name, forWhat, limits); !shape.admitted()) return shape;
    if (looksTruncated(*reader, file.getSize()))
        return refuse("media_truncated", name + " is cut short: it says it holds "
            + minutesOf(reader->lengthInSamples, reader->sampleRate)
            + " of audio but the file is too small for that, so Tocco cannot " + forWhat
            + ". It may be an unfinished copy or download -- copy it again.");
    const auto one = estimateFloatBufferBytes(reader->lengthInSamples, reader->numChannels);
    const auto copies = static_cast<uint64_t>(std::max(1, limits.copiesHeld));
    if (!one || *one > UINT64_MAX / copies)
        return refuse("media_too_long", name + " is too large to load, so Tocco cannot " + forWhat + ".");
    const uint64_t need = *one * copies;
    if (limits.commitAvailable && need + limits.commitReserveBytes > *limits.commitAvailable)
        return refuse("media_low_memory", "To " + forWhat + ", Tocco needs " + formatBytesForPerson(need)
            + " of memory for " + name + " and this computer has " + formatBytesForPerson(*limits.commitAvailable)
            + " free, so it stopped before starting rather than risk a freeze. Close other programs"
              " and try again, or use a shorter piece of the recording.", need);
    MediaAdmission ok;
    ok.neededBytes = need;
    return ok;
}

namespace {
// Test seams (see the header). Guarded: a job thread reads them while a test sets them.
std::mutex gSeamLock;
std::function<std::optional<uint64_t>()> gCommitProbe;
MemoryWaitTimes gWaitTimes;

std::optional<uint64_t> commitAvailableNow() {
    std::function<std::optional<uint64_t>()> probe;
    {
        std::lock_guard<std::mutex> lock(gSeamLock);
        probe = gCommitProbe;
    }
    return probe ? probe() : measureProcessMemory().commitAvailable;
}

MemoryWaitTimes waitTimesNow() {
    std::lock_guard<std::mutex> lock(gSeamLock);
    return gWaitTimes;
}

/** The short line the Jobs drawer shows while the job waits. */
std::string waitingLine(const MediaAdmission& door, const WholeDecodeLimits& limits) {
    return "Waiting for memory: needs " + formatBytesForPerson(door.neededBytes) + " plus a "
        + formatBytesForPerson(limits.commitReserveBytes) + " margin; "
        + (limits.commitAvailable ? formatBytesForPerson(*limits.commitAvailable) : std::string("unknown"))
        + " free. Close other programs, or Cancel.";
}

/** Sleep one poll in short slices so a Cancel is seen promptly. True = stop now. */
bool sleepOnePollOrStop(std::chrono::milliseconds poll) {
    const auto until = std::chrono::steady_clock::now() + poll;
    for (auto now = std::chrono::steady_clock::now(); now < until; now = std::chrono::steady_clock::now()) {
        if (JobQueue::currentJobShouldStop()) return true;
        std::this_thread::sleep_for(std::min<std::chrono::steady_clock::duration>(until - now, std::chrono::milliseconds(20)));
    }
    return JobQueue::currentJobShouldStop();
}
} // namespace

WholeDecodeLimits wholeDecodeLimitsNow(int copiesHeld) {
    WholeDecodeLimits limits;
    limits.copiesHeld = copiesHeld;
    limits.commitAvailable = commitAvailableNow();
    limits.commitReserveBytes = ResourceBudget{}.commitReserveBytes;
    return limits;
}

MediaAdmission admitWholeDecodeOrWait(const juce::AudioFormatReader* reader, const juce::File& file,
                                      const std::string& forWhat, int copiesHeld) {
    const auto times = waitTimesNow();
    const auto giveUpAt = std::chrono::steady_clock::now() + times.giveUpAfter;
    for (;;) {
        const auto limits = wholeDecodeLimitsNow(copiesHeld);
        auto door = admitWholeDecode(reader, file, forWhat, limits);
        if (door.code != "media_low_memory" || !JobQueue::onJobWorker()) {
            JobQueue::noteCurrentJobWaiting({});
            return door;
        }
        if (std::chrono::steady_clock::now() >= giveUpAt) {
            JobQueue::noteCurrentJobWaiting({});
            door.sentence = "Tocco waited " + std::to_string(times.giveUpAfter.count() / 1000)
                + " s for memory, then stopped. " + door.sentence;
            return door;
        }
        JobQueue::noteCurrentJobWaiting(waitingLine(door, limits));
        if (sleepOnePollOrStop(times.poll)) {
            JobQueue::noteCurrentJobWaiting({});
            return refuse("media_cancelled", "Cancelled while waiting for memory; nothing was changed.");
        }
    }
}

void setCommitProbeForTests(std::function<std::optional<uint64_t>()> probe) {
    std::lock_guard<std::mutex> lock(gSeamLock);
    gCommitProbe = std::move(probe);
}

void setMemoryWaitTimesForTests(MemoryWaitTimes times) {
    std::lock_guard<std::mutex> lock(gSeamLock);
    gWaitTimes = times;
}

std::string storageRefusal(const juce::File& destination, uint64_t bytes, uint64_t spare) {
    const auto folder = destination.isDirectory() ? destination : destination.getParentDirectory();
    const auto free = folder.getBytesFreeOnVolume();
    if (free <= 0) return {}; // the disk would not say: unknown never refuses
    if (bytes + spare <= static_cast<uint64_t>(free)) return {};
    return "'" + destination.getFileName().toStdString() + "' needs about " + formatBytesForPerson(bytes)
        + " and the disk it goes on has " + formatBytesForPerson(static_cast<uint64_t>(free))
        + " free, so Tocco did not start writing it. Free some space or choose another drive.";
}

} // namespace MusiqueBox
