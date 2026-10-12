/**
 * RecordFileWriter -- gets a take from the audio thread onto disk, and notices
 * when the disk says no (F57 stage 3).
 *
 * WHY IT EXISTS: since R25, takes went to disk through JUCE's
 * AudioFormatWriter::ThreadedWriter: the audio thread copies each block into a
 * ring buffer, a background thread writes the ring to the file. That background
 * write ignores whether it worked. A full disk, or a folder whose permission was
 * taken away mid-take, therefore lost the rest of the take silently -- and Stop
 * then reported a complete recording. This class is the same ring and the same
 * background thread, with the one difference that matters: every write's result
 * is checked, the first failure is remembered with how many frames had reached
 * disk, and nothing more is written after it.
 *
 * HOW IT FITS: AudioEngine makes one per take file (`makeRecordWriter`), keeps it
 * in its record snapshot, and on the audio thread calls pushFromAudioThread() -- no allocation,
 * no lock, no file handle, exactly like the writer it replaces. Stop calls
 * finish(), which drains what is left, closes the file (JUCE rewrites the WAV
 * header on close) and returns what happened. The engine turns a failure into a
 * sentence: "the disk stopped accepting the recording at 0:42".
 *
 * THREADS: pushFromAudioThread() = audio thread only (the single producer). The time slice and
 * finish() = the consumer; finish() first takes the slice off the thread (JUCE
 * waits for a running slice to end), so the two never drain at once.
 */
#pragma once
#include <juce_audio_formats/juce_audio_formats.h>
#include <atomic>
#include <cstdint>
#include <memory>

namespace MusiqueBox {

/** Tests only: the disk "fills up" after this many frames of any take (-1 = off,
    which is all the shipping app ever sees). One relaxed atomic read per write. */
std::atomic<int64_t>& injectedRecordDiskLimitFrames();

struct ScopedRecordDiskLimit {
    explicit ScopedRecordDiskLimit(int64_t frames) { injectedRecordDiskLimitFrames().store(frames); }
    ~ScopedRecordDiskLimit() { injectedRecordDiskLimitFrames().store(-1); }
    ScopedRecordDiskLimit(const ScopedRecordDiskLimit&) = delete;
    ScopedRecordDiskLimit& operator=(const ScopedRecordDiskLimit&) = delete;
};

class RecordFileWriter : private juce::TimeSliceClient {
public:
    /** What finish() found. */
    struct Outcome {
        int64_t framesOnDisk{0};   // frames the file's writer accepted
        bool diskFailed{false};    // a write was refused; framesOnDisk is where it stopped
    };

    /** Takes ownership of `writer` and starts draining on `thread`. */
    RecordFileWriter(std::unique_ptr<juce::AudioFormatWriter> writer, juce::TimeSliceThread& thread, int fifoFrames);
    ~RecordFileWriter() override;

    /** Audio thread. Copies `numFrames` of `channels` (one pointer per file
        channel) into the ring. False ONLY when the ring is full -- the dropout
        the engine already counts. After a disk failure it accepts and discards:
        the failure is reported once, at Stop, not as a dropout every block. */
    bool pushFromAudioThread(const float* const* channels, int numFrames) noexcept;

    /** Any thread. True once the disk has refused a write. */
    bool diskFailed() const noexcept { return mDiskFailed.load(std::memory_order_acquire); }

    /** Message thread, once. Drains, closes the file, reports. Later calls
        return the same outcome. */
    Outcome finish();

private:
    int useTimeSlice() override;
    /** Writes up to `maxFrames` from the ring. Returns frames written. */
    int drain(int maxFrames);
    /** Writes one contiguous piece of the ring, honouring the test disk limit. */
    bool writePiece(int start, int count);

    std::unique_ptr<juce::AudioFormatWriter> mWriter;
    juce::TimeSliceThread& mThread;
    juce::AbstractFifo mFifo;
    juce::AudioBuffer<float> mRing;
    std::atomic<bool> mDiskFailed{false};
    int64_t mFramesOnDisk{0};          // consumer side only
    bool mFinished{false};
    Outcome mOutcome;
};

} // namespace MusiqueBox
