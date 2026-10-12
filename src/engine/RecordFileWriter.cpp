/**
 * RecordFileWriter -- see RecordFileWriter.h for why this exists and how it fits.
 */
#include "RecordFileWriter.h"
#include <algorithm>

namespace MusiqueBox {

std::atomic<int64_t>& injectedRecordDiskLimitFrames() {
    static std::atomic<int64_t> limit{-1};
    return limit;
}

RecordFileWriter::RecordFileWriter(std::unique_ptr<juce::AudioFormatWriter> writer,
                                   juce::TimeSliceThread& thread, int fifoFrames)
    : mWriter(std::move(writer)), mThread(thread), mFifo(fifoFrames),
      mRing(static_cast<int>(mWriter ? mWriter->getNumChannels() : 1), fifoFrames) {
    mThread.addTimeSliceClient(this);
}

RecordFileWriter::~RecordFileWriter() {
    finish();
}

bool RecordFileWriter::pushFromAudioThread(const float* const* channels, int numFrames) noexcept {
    if (numFrames <= 0 || diskFailed()) return true;
    int start1, size1, start2, size2;
    mFifo.prepareToWrite(numFrames, start1, size1, start2, size2);
    if (size1 + size2 < numFrames) return false;   // the disk is behind: a dropout
    for (int c = 0; c < mRing.getNumChannels(); ++c) {
        mRing.copyFrom(c, start1, channels[c], size1);
        if (size2 > 0) mRing.copyFrom(c, start2, channels[c] + size1, size2);
    }
    mFifo.finishedWrite(size1 + size2);
    mThread.notify();
    return true;
}

int RecordFileWriter::useTimeSlice() {
    // A quarter of the ring per slice, as JUCE's ThreadedWriter did: big enough
    // to keep up, small enough that one slow write cannot hold the thread long
    // (the same thread builds the next cycle pass's file).
    return drain(mFifo.getTotalSize() / 4) > 0 ? 0 : 10;
}

int RecordFileWriter::drain(int maxFrames) {
    int start1, size1, start2, size2;
    mFifo.prepareToRead(maxFrames, start1, size1, start2, size2);
    const int taken = size1 + size2;
    if (taken <= 0) return 0;
    // After a failure the frames are still taken out of the ring (so the audio
    // thread never sees it fill up), but they are not written anywhere.
    if (!diskFailed() && writePiece(start1, size1) && size2 > 0) writePiece(start2, size2);
    mFifo.finishedRead(taken);
    return taken;
}

bool RecordFileWriter::writePiece(int start, int count) {
    // Tests only: pretend the disk fills after `limit` frames -- write what fits,
    // then fail exactly as a real full disk would make the WAV writer fail.
    const int64_t limit = injectedRecordDiskLimitFrames().load(std::memory_order_relaxed);
    const int fits = limit < 0 ? count : static_cast<int>(std::clamp<int64_t>(limit - mFramesOnDisk, 0, count));
    bool ok = fits == 0 || mWriter->writeFromAudioSampleBuffer(mRing, start, fits);
    if (ok) mFramesOnDisk += fits;
    if (!ok || fits < count) {
        mDiskFailed.store(true, std::memory_order_release);
        return false;
    }
    return true;
}

RecordFileWriter::Outcome RecordFileWriter::finish() {
    if (mFinished) return mOutcome;
    mFinished = true;
    // Off the background thread first: JUCE waits for a slice already running,
    // so from here on this is the only reader of the ring.
    mThread.removeTimeSliceClient(this);
    while (drain(mFifo.getTotalSize()) > 0) {}
    mOutcome.framesOnDisk = mFramesOnDisk;
    mOutcome.diskFailed = diskFailed();
    mWriter.reset();   // the WAV writer rewrites its header as it closes
    return mOutcome;
}

} // namespace MusiqueBox
