/* ---------------------------------------------------------------------------
   F53 s2 -- MediaStream: the read-ahead window for long audio. The handshake
   between the audio thread and the background reader is described at the top
   of MediaStream.h; the comments here say why each step is in the order it is.
   --------------------------------------------------------------------------- */

#include "MediaStream.h"
#include "AllocationFaults.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace MusiqueBox {

namespace {

constexpr int64_t kMinWindowFrames = 4096;
constexpr int64_t kMaxWindowFrames = int64_t{1} << 22; // ~87 s at 48 kHz: plenty, and bounded
constexpr int kMaxChunkFrames = 16384;
constexpr int kMaxChannels = 64;

std::atomic<int64_t> gLive{0};
std::atomic<int64_t> gOpened{0};
std::atomic<int64_t> gAwakeBytes{0}; // F73: every stream's window memory, together

/** The smallest power of two at least `frames`, kept inside the window bounds.
    A power of two lets a frame find its slot with a mask instead of a division. */
int64_t windowCapacityFor(double seconds, double sampleRate, int64_t fileLength) {
    // A window longer than the file would only hold silence past its end.
    const double wanted = std::min(std::ceil(std::max(0.0, seconds) * sampleRate), static_cast<double>(fileLength));
    int64_t cap = kMinWindowFrames;
    while (cap < kMaxWindowFrames && static_cast<double>(cap) < wanted) cap <<= 1;
    return cap;
}

/** Why a reader cannot be streamed, or "" when it can. */
std::string readerRefusal(const juce::AudioFormatReader* reader, const juce::File& file) {
    const std::string name = file.getFileName().toStdString();
    if (reader == nullptr) return name + " could not be opened as audio.";
    if (reader->numChannels < 1 || reader->numChannels > static_cast<unsigned>(kMaxChannels))
        return name + " has " + std::to_string(reader->numChannels) + " channels; Tocco plays 1 to 64.";
    if (reader->lengthInSamples <= 0) return name + " contains no audio.";
    if (!(reader->sampleRate > 0.0)) return name + " does not say its sample rate.";
    return {};
}

} // namespace

namespace {
// F73: one place for a window's pieces, so the memory reserved for windows (awakeBytesFor)
// and the memory a window takes (setAsideBuffers) are the same arithmetic.
int chunkFramesFor(int64_t ring) { return static_cast<int>(std::min<int64_t>(kMaxChunkFrames, ring / 4)); }
int64_t cueFramesFor(int64_t ring, double sampleRate) {
    // The cue holds up to one second -- far longer than the reader needs to refill the
    // main window after a jump -- and never more than half the window.
    return std::min<int64_t>(ring / 2, static_cast<int64_t>(std::ceil(sampleRate)));
}
uint64_t heldBytes(int64_t ring, int chunk, int64_t cue, int channels) {
    // The ring, the read chunk, and TWO cue slots (the cue is double-buffered).
    return static_cast<uint64_t>(std::max(1, channels)) * static_cast<uint64_t>(ring + chunk + 2 * cue) * sizeof(float);
}
} // namespace

uint64_t MediaStream::awakeBytesFor(double windowSeconds, double sampleRate, int channels) {
    const int64_t ring = windowCapacityFor(windowSeconds, sampleRate, kMaxWindowFrames);
    return heldBytes(ring, chunkFramesFor(ring), cueFramesFor(ring, sampleRate), channels);
}

// ---------------------------------------------------------------------------
// Waveform overview
// ---------------------------------------------------------------------------

void WaveformOverview::minMax(int64_t start, int64_t end, float& lo, float& hi) const {
    lo = 0.0f;
    hi = 0.0f;
    start = std::max<int64_t>(start, 0);
    end = std::min(end, numFrames);
    if (end <= start || bucketFrames <= 0 || mins.empty()) return;
    const size_t first = static_cast<size_t>(start / bucketFrames);
    const size_t last = std::min(mins.size() - 1, static_cast<size_t>((end - 1) / bucketFrames));
    for (size_t b = first; b <= last; ++b) {
        lo = std::min(lo, mins[b]);
        hi = std::max(hi, maxs[b]);
    }
}

WaveformOverview buildWaveformOverview(juce::AudioFormatReader& reader, std::string& whyNot) {
    WaveformOverview out;
    const int64_t length = reader.lengthInSamples;
    const int chunkFrames = out.bucketFrames * 1024; // whole buckets per read
    try {
        const size_t buckets = static_cast<size_t>((length + out.bucketFrames - 1) / out.bucketFrames);
        out.mins.assign(buckets, 0.0f);
        out.maxs.assign(buckets, 0.0f);
        juce::AudioBuffer<float> chunk(static_cast<int>(reader.numChannels), chunkFrames);
        for (int64_t pos = 0; pos < length; pos += chunkFrames) {
            const int n = static_cast<int>(std::min<int64_t>(chunkFrames, length - pos));
            if (!reader.read(&chunk, 0, n, pos, true, true)) {
                whyNot = "Tocco could not read the waveform past " + std::to_string(pos) + " samples.";
                return {};
            }
            const float* src = chunk.getReadPointer(0);
            for (int i = 0; i < n; ++i) {
                const size_t b = static_cast<size_t>((pos + i) / out.bucketFrames);
                out.mins[b] = std::min(out.mins[b], src[i]);
                out.maxs[b] = std::max(out.maxs[b], src[i]);
            }
        }
    } catch (const std::exception& e) {
        whyNot = std::string("Tocco could not summarise the waveform: ") + e.what();
        return {};
    }
    out.numFrames = length;
    return out;
}

bool timelineReachesSoon(double startBeat, double endBeat, const TimelineNow& now) {
    const double ahead = std::max(0.0, now.aheadBeats);
    const double p = now.playheadBeat;
    const double cs = now.cycleStartBeat;
    const double ce = now.cycleEndBeat;
    // processBlock ignores cycles shorter than a quarter beat, and past the cycle's
    // end playback carries straight on: neither wraps.
    const bool wraps = now.cycling && ce - cs >= 0.25 && p < ce;
    // Under the playhead, or just ahead of it -- but a wrapping cycle turns back at its
    // end, so a region that starts there or later is never reached straight ahead.
    if (p < endBeat && p >= startBeat - ahead && (!wraps || startBeat < ce)) return true;
    if (!wraps) return false;
    const double entry = std::max(startBeat, cs); // where the next pass meets the region
    if (entry >= ce || endBeat <= cs) return false; // outside the cycle: a wrap never reaches it
    return (ce - p) + (entry - cs) <= ahead;
}

// ---------------------------------------------------------------------------
// MediaStream -- opening (message thread)
// ---------------------------------------------------------------------------

MediaStream::MediaStream() { gLive.fetch_add(1, std::memory_order_relaxed); }
MediaStream::~MediaStream() {
    gLive.fetch_sub(1, std::memory_order_relaxed);
    gAwakeBytes.fetch_sub(static_cast<int64_t>(mBytes.load(std::memory_order_relaxed)), std::memory_order_relaxed);
}
int64_t MediaStream::liveCount() noexcept { return gLive.load(std::memory_order_relaxed); }
int64_t MediaStream::openedCount() noexcept { return gOpened.load(std::memory_order_relaxed); }
int64_t MediaStream::awakeBytesNow() noexcept { return gAwakeBytes.load(std::memory_order_relaxed); }

std::shared_ptr<MediaStream> MediaStream::open(juce::AudioFormatManager& formats, const juce::File& file,
                                               double windowSeconds, int64_t firstFrame, Mode mode,
                                               std::string& whyNot, bool startParked) {
    std::unique_ptr<juce::AudioFormatReader> reader;
    try {
        reader.reset(formats.createReaderFor(file));
    } catch (const std::exception& e) {
        whyNot = file.getFileName().toStdString() + " could not be opened: " + e.what();
        return nullptr;
    }
    return open(std::move(reader), file.getFullPathName().toStdString(), windowSeconds, firstFrame, mode, whyNot,
                startParked);
}

std::shared_ptr<MediaStream> MediaStream::open(std::unique_ptr<juce::AudioFormatReader> reader, const std::string& path,
                                               double windowSeconds, int64_t firstFrame, Mode mode,
                                               std::string& whyNot, bool startParked) {
    if (whyNot = readerRefusal(reader.get(), juce::File(path)); !whyNot.empty()) return nullptr;

    std::shared_ptr<MediaStream> s(new MediaStream());
    s->mMode = mode;
    s->mPath = path;
    s->mChannels = static_cast<int>(reader->numChannels);
    s->mLength = reader->lengthInSamples;
    s->mSampleRate = reader->sampleRate;
    s->mCapacity = windowCapacityFor(windowSeconds, reader->sampleRate, reader->lengthInSamples);
    s->mMask = s->mCapacity - 1;
    s->mChunkFrames = chunkFramesFor(s->mCapacity);
    s->mCueCapacity = cueFramesFor(s->mCapacity, s->mSampleRate);
    s->mReader = std::move(reader);
    gOpened.fetch_add(1, std::memory_order_relaxed);
    const int64_t start = std::clamp<int64_t>(firstFrame, 0, s->mLength);
    s->mWinStart.store(start);
    s->mWinEnd.store(start);
    s->mReadPos.store(start);
    if (startParked) {
        // A region playback will not reach soon: its file is open (so a bad file is
        // refused now, by name), but no memory is set aside until it is wanted.
        // F73: an export's streams start parked too; fillNow wakes each as the render arrives.
        s->mParked.store(true, std::memory_order_release);
        return s;
    }
    // Every byte the audio thread will ever touch is set aside HERE, off it.
    if (!s->setAsideBuffers(whyNot)) return nullptr;
    // Fill the first window now, while nothing is waiting on it, so the region's
    // first block is Ready instead of a jump the listener would hear as a gap.
    while (s->readAhead()) {}
    if (s->hasFailed()) { whyNot = s->failureReason(); return nullptr; }
    return s;
}

bool MediaStream::setAsideBuffers(std::string& whyNot) {
    try {
        failInjectedAllocation(); // tests only: the window's memory refused by Windows
        mRing.assign(static_cast<size_t>(mChannels), std::vector<float>(static_cast<size_t>(mCapacity), 0.0f));
        mChunk.setSize(mChannels, mChunkFrames);
        for (auto& slot : mCue)
            slot.assign(static_cast<size_t>(mChannels), std::vector<float>(static_cast<size_t>(mCueCapacity), 0.0f));
    } catch (const std::bad_alloc&) {
        // A refusal part-way leaves the earlier pieces allocated and uncounted: let go.
        std::vector<std::vector<float>>().swap(mRing);
        for (auto& slot : mCue) std::vector<std::vector<float>>().swap(slot);
        mChunk = juce::AudioBuffer<float>();
        whyNot = "Tocco ran out of memory setting up playback of " + juce::File(mPath).getFileName().toStdString() + ".";
        return false;
    }
    const uint64_t held = heldBytes(mCapacity, mChunkFrames, mCueCapacity, mChannels);
    gAwakeBytes.fetch_add(static_cast<int64_t>(held) - static_cast<int64_t>(mBytes.exchange(held, std::memory_order_relaxed)),
                          std::memory_order_relaxed);
    return true;
}

// ---------------------------------------------------------------------------
// MediaStream -- audio thread
// ---------------------------------------------------------------------------

MediaStream::Fetch MediaStream::prepareRange(int64_t first, int64_t endExclusive) noexcept {
    // A new block: let go of last block's cue slot (if any) so the reader may reuse it.
    mReadingCue = -1;
    if (mAudioCueSlot.load(std::memory_order_relaxed) != -1) mAudioCueSlot.store(-1, std::memory_order_seq_cst);
    // Q5: hold the window for this block BEFORE looking whether it is there (see the
    // handshake at the top of MediaStream.h). Released by endBlock().
    mAudioHolds.store(true, std::memory_order_seq_cst);
    if (mFailed.load(std::memory_order_acquire)) return Fetch::Failed;
    first = std::max<int64_t>(first, 0);
    endExclusive = std::min(endExclusive, mLength);
    if (endExclusive <= first) return Fetch::Ready; // nothing of the file is in this block
    mAsks.fetch_add(1, std::memory_order_relaxed);
    if (mParked.load(std::memory_order_seq_cst)) {
        // The window was let go while playback was far away (or never set aside).
        // Ask for it back at this very frame -- again each block, so the reader wakes
        // it where playback IS, not where it was. Silence until then, like a seek.
        mLastServedEnd = endExclusive;
        mReadPos.store(first, std::memory_order_relaxed);
        mRequestPos.store(first, std::memory_order_relaxed);
        mRequestGen.store(mRequestGen.load(std::memory_order_relaxed) + 1, std::memory_order_release);
        mCatchingUp = false;
        countSilentBlock();
        return Fetch::Waiting;
    }
    if (endExclusive - first > mCapacity) {
        // Cannot fit, ever: never guess. Counted as a silent block so an export
        // that hits it refuses to finish; the audio thread may not build a sentence.
        mCatchingUp = true;
        countSilentBlock();
        return Fetch::Failed;
    }
    // Both modes run the same lock-free check. In Blocking (export) mode the
    // window was already filled for this block by fillNow(), outside the audio path.

    // Playback that simply carries on from the last block. Running dry while doing
    // that is the disk's fault; running dry after a jump is not.
    const bool continuous = mLastServedEnd >= 0 && first >= mLastServedEnd - 2 && first <= mLastServedEnd + 8;
    const uint64_t gen = mRequestGen.load(std::memory_order_relaxed);
    if (mServedGen.load(std::memory_order_acquire) != gen) { // a jump is still filling
        if (!continuous) mCatchingUp = false; // a new seek during a catch-up is a seek
        mLastServedEnd = endExclusive;
        return serveFromCueOrWait(first, endExclusive);
    }
    const int64_t end = mWinEnd.load(std::memory_order_acquire);
    const int64_t readPos = mReadPos.load(std::memory_order_relaxed);
    // Backwards is always a jump: the reader may already be overwriting frames
    // below readPos. Far ahead is a jump too: reading the gap would be wasted work.
    if (first < readPos || first > end + mCapacity / 4) {
        mLastServedEnd = endExclusive;
        return requestJump(first, endExclusive, continuous && first >= readPos);
    }
    mReadPos.store(first, std::memory_order_release);
    mLastServedEnd = endExclusive;
    // F73: the window may start past the jump point (the cue serves the start: see
    // windowStartAfterJump), so a block below the window's start comes from the cue --
    // its ring slots were never written.
    if (first < mWinStart.load(std::memory_order_acquire)) return serveFromCueOrWait(first, endExclusive);
    if (endExclusive <= end) {
        mCatchingUp = false;
        return Fetch::Ready;
    }
    if (continuous) mCatchingUp = true;
    return serveFromCueOrWait(first, endExclusive);
}

void MediaStream::countSilentBlock() noexcept {
    (mCatchingUp ? mFellBehind : mJumpWaits).fetch_add(1, std::memory_order_relaxed);
}

MediaStream::Fetch MediaStream::requestJump(int64_t first, int64_t endExclusive, bool catchingUp) noexcept {
    // readPos and the position go out BEFORE the generation, so a reader that sees
    // the new generation also sees where it is meant to start.
    mReadPos.store(first, std::memory_order_relaxed);
    mRequestPos.store(first, std::memory_order_relaxed);
    mRequestGen.store(mRequestGen.load(std::memory_order_relaxed) + 1, std::memory_order_release);
    mCatchingUp = catchingUp;
    return serveFromCueOrWait(first, endExclusive);
}

MediaStream::Fetch MediaStream::serveFromCueOrWait(int64_t first, int64_t endExclusive) noexcept {
    // The window cannot serve this block. A cycle wrap lands on the cue point, and
    // the cue was read in advance -- so the jump plays now, not a block later.
    if (tryCue(first, endExclusive)) return Fetch::Ready;
    countSilentBlock();
    return Fetch::Waiting;
}

bool MediaStream::tryCue(int64_t first, int64_t endExclusive) noexcept {
    const int slot = mCuePublished.load(std::memory_order_seq_cst);
    if (slot < 0) return false;
    // Claim the slot, THEN check it is still the published one. The reader checks
    // the claim before writing any slot, so between the two of us one always sees
    // the other: the audio thread never reads a slot being rewritten.
    mAudioCueSlot.store(slot, std::memory_order_seq_cst);
    if (mCuePublished.load(std::memory_order_seq_cst) != slot) {
        mAudioCueSlot.store(-1, std::memory_order_seq_cst);
        return false;
    }
    // Read where the slot starts only now: it cannot change while we hold it.
    const int64_t start = mCueStart[slot].load(std::memory_order_acquire);
    const int64_t len = mCueLen[slot].load(std::memory_order_acquire);
    if (first < start || endExclusive > start + len) return false; // keep the claim; harmless
    mReadingCue = slot;
    mReadingCueStart = start;
    return true;
}

bool MediaStream::fillNow(int64_t first, int64_t endExclusive) {
    // Blocking mode only: one thread does everything, and no reader thread visits
    // this stream, so the window can be moved without the generation handshake.
    if (mMode != Mode::Blocking || hasFailed()) return false;
    first = std::max<int64_t>(first, 0);
    endExclusive = std::min(endExclusive, mLength);
    if (endExclusive <= first) return true;
    if (mParked.load(std::memory_order_acquire)) {   // F73: the render has reached this region
        std::string why;
        if (!setAsideBuffers(why)) { fail(why); return false; }
        mWinStart.store(first, std::memory_order_relaxed);
        mWinEnd.store(first, std::memory_order_relaxed);
        mReadPos.store(first, std::memory_order_relaxed);
        mParked.store(false, std::memory_order_release);
    }
    if (endExclusive - first > mCapacity) {
        fail(juce::File(mPath).getFileName().toStdString() + " needs a larger read-ahead window than Tocco set aside.");
        return false;
    }
    const int64_t end = mWinEnd.load(std::memory_order_relaxed);
    if (first < mReadPos.load(std::memory_order_relaxed) || first > end) {
        mWinStart.store(first, std::memory_order_relaxed);
        mWinEnd.store(first, std::memory_order_relaxed);
    }
    mReadPos.store(first, std::memory_order_relaxed);
    while (mWinEnd.load(std::memory_order_relaxed) < endExclusive) {
        if (readAhead()) continue;
        // An export must not continue on silence. A read error has already said
        // why; if the window stopped filling for any other reason, say so here --
        // otherwise the export would finish "successfully" with a hole in it
        // (found by planting a broken read-ahead, 2026-09-28).
        if (!hasFailed())
            fail(juce::File(mPath).getFileName().toStdString() + " stopped filling at sample "
                 + std::to_string(mWinEnd.load(std::memory_order_relaxed)) + ".");
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// MediaStream -- background reader
// ---------------------------------------------------------------------------

bool MediaStream::service() {
    if (mFailed.load(std::memory_order_acquire)) return false;
    if (mParked.load(std::memory_order_acquire)) {
        // Parked: nothing to fill -- unless the audio thread has asked for it back.
        if (mRequestGen.load(std::memory_order_acquire) == mServingGen) return false;
        takeBackWindow(mRequestPos.load(std::memory_order_relaxed));
        return true; // the jump itself is answered on the next pass, as any jump is
    }
    if (resetIfJumped()) return true;   // a jump first: something is waiting on it
    if (fillCueIfWanted()) return true; // then the cue, before playback reaches the wrap
    return readAhead();
}

void MediaStream::planAhead(const TimelineNow& now) {
    if (mMode != Mode::RealTime || mFailed.load(std::memory_order_acquire)) return;
    const double end = mSpanEnd.load(std::memory_order_acquire);
    const double start = mSpanStart.load(std::memory_order_relaxed);
    // No span told yet = the engine has not said where this region is: keep it.
    const bool wanted = !(end > start) || timelineReachesSoon(start, end, now);
    const int64_t asks = mAsks.load(std::memory_order_relaxed);
    const bool readSinceLastLook = asks != mAsksAtLastLook;
    mAsksAtLastLook = asks;
    if (mParked.load(std::memory_order_acquire)) {
        if (wanted) takeBackWindow(mWakeFrame.load(std::memory_order_relaxed));
        mFarAtLastLook = false;
        return;
    }
    // Far on two looks in a row and not read in between: nobody is playing it.
    if (!wanted && mFarAtLastLook && !readSinceLastLook) letGoOfWindow();
    mFarAtLastLook = !wanted;
}

bool MediaStream::releaseAfterExportPassed() {
    // One thread renders an export, so nothing is reading this window between blocks.
    if (mMode != Mode::Blocking || mParked.load(std::memory_order_acquire)) return false;
    return letGoOfWindow();
}

bool MediaStream::letGoOfWindow() {
    // Raise the flag, THEN look at the audio thread's; it does the same the other
    // way round. If it is inside a block, back off and try at the next look.
    mParked.store(true, std::memory_order_seq_cst);
    if (mAudioHolds.load(std::memory_order_seq_cst)) {
        mParked.store(false, std::memory_order_seq_cst);
        return false;
    }
    // From here the audio thread reads nothing of this stream until it is awake again.
    mCuePublished.store(-1, std::memory_order_seq_cst);
    for (auto& start : mCueStart) start.store(-1, std::memory_order_relaxed);
    std::vector<std::vector<float>>().swap(mRing); // swap: clear() alone keeps the memory
    for (auto& slot : mCue) std::vector<std::vector<float>>().swap(slot);
    mChunk = juce::AudioBuffer<float>();
    gAwakeBytes.fetch_sub(static_cast<int64_t>(mBytes.exchange(0, std::memory_order_relaxed)), std::memory_order_relaxed);
    return true;
}

void MediaStream::takeBackWindow(int64_t frame) {
    std::string why;
    if (!setAsideBuffers(why)) { fail(why); return; }
    const int64_t pos = std::clamp<int64_t>(frame, 0, mLength);
    mWinStart.store(pos, std::memory_order_relaxed);
    mWinEnd.store(pos, std::memory_order_relaxed);
    // The audio thread writes readPos when it asks for the window back. Take the
    // position only if it has not: a request it made meanwhile wins, and is answered
    // as a jump on the next pass.
    int64_t seen = mReadPos.load(std::memory_order_acquire);
    if (mRequestGen.load(std::memory_order_acquire) == mServingGen)
        mReadPos.compare_exchange_strong(seen, pos, std::memory_order_acq_rel);
    mParked.store(false, std::memory_order_seq_cst); // last: every buffer is in place
}

bool MediaStream::fillCueIfWanted() {
    const int64_t want = mCueWanted.load(std::memory_order_acquire);
    const int published = mCuePublished.load(std::memory_order_seq_cst);
    if (want < 0 || want >= mLength) {
        // No cue wanted: withdraw it. Nothing is freed, so a block reading it is safe.
        if (published >= 0) mCuePublished.store(-1, std::memory_order_seq_cst);
        return false;
    }
    if (published >= 0 && mCueStart[published].load(std::memory_order_relaxed) == want) return false; // ready
    const int slot = published == 0 ? 1 : 0;
    if (mAudioCueSlot.load(std::memory_order_seq_cst) == slot) return false; // in use this block; next pass
    const int64_t n = std::min(mCueCapacity, mLength - want);
    for (int64_t done = 0; done < n;) {
        const int piece = static_cast<int>(std::min<int64_t>(n - done, mChunk.getNumSamples()));
        try {
            if (!mReader->read(&mChunk, 0, piece, want + done, true, true)) return false; // try again next pass
        } catch (const std::exception&) {
            return false; // the cue is an optimisation; the main window reports read failures
        }
        for (int c = 0; c < mChannels; ++c)
            std::memcpy(mCue[slot][static_cast<size_t>(c)].data() + done, mChunk.getReadPointer(c),
                        static_cast<size_t>(piece) * sizeof(float));
        done += piece;
    }
    mCueStart[slot].store(want, std::memory_order_relaxed);
    mCueLen[slot].store(n, std::memory_order_relaxed);
    mCuePublished.store(slot, std::memory_order_seq_cst); // publish only once every float is in place
    return true;
}

/** F73: where the window starts again after a jump to `pos`. Reader thread.
    WHY. A cycle wrap lands on the cue point, and the cue already holds up to a second
    from there. Starting the window AT the jump made the reader read that second again
    before it could get ahead of the cue: for the 255-track song every wrap needed ~3,000
    reads inside the cue's second, it did not finish, and blocks went silent (final-3,
    57,713 blocks behind the disk, in bursts a minute apart). Started near the cue's END,
    the window needs a chunk or two per stream in that second. It starts kStraddleFrames
    before the end, so a block that runs off the cue's end is whole in the window. */
static int64_t windowStartAfterJump(int64_t pos, int64_t cueStart, int64_t cueLen) {
    constexpr int64_t kStraddleFrames = 8192;   // more than any device block
    if (cueStart < 0 || pos < cueStart || pos >= cueStart + cueLen) return pos;   // no cue here
    return std::max(pos, cueStart + cueLen - std::min(cueLen / 2, kStraddleFrames));
}

bool MediaStream::resetIfJumped() {
    const uint64_t gen = mRequestGen.load(std::memory_order_acquire);
    if (gen == mServingGen) return false;
    const int64_t pos = std::clamp<int64_t>(mRequestPos.load(std::memory_order_relaxed), 0, mLength);
    // The reader is the only writer of the cue, so its published slot cannot change here.
    const int slot = mCuePublished.load(std::memory_order_seq_cst);
    const int64_t from = slot < 0 ? pos
        : windowStartAfterJump(pos, mCueStart[slot].load(std::memory_order_relaxed), mCueLen[slot].load(std::memory_order_relaxed));
    // Empty the window at the new place first, THEN answer. The audio thread reads
    // nothing until it sees its generation answered, so it never sees a half-built
    // window, and nothing old is ever mistaken for the new position.
    mWinStart.store(from, std::memory_order_relaxed);
    mWinEnd.store(from, std::memory_order_relaxed);
    mServingGen = gen;
    mServedGen.store(gen, std::memory_order_release);
    return true;
}

bool MediaStream::readAhead() {
    const int64_t end = mWinEnd.load(std::memory_order_relaxed);
    const int64_t limit = std::min(mLength, mReadPos.load(std::memory_order_acquire) + mCapacity);
    if (end >= limit) return false; // full, or at the end of the file
    const int n = static_cast<int>(std::min<int64_t>(limit - end, mChunk.getNumSamples()));
    const int64_t newEnd = end + n;
    // The slots about to be overwritten hold frames a whole window below newEnd --
    // all below readPos, which the audio thread has promised not to go back to.
    mWinStart.store(std::max(mWinStart.load(std::memory_order_relaxed), newEnd - mCapacity), std::memory_order_release);
    if (!readChunkInto(end, n)) return false;
    mWinEnd.store(newEnd, std::memory_order_release); // publish only once the floats are in place
    return true;
}

bool MediaStream::readChunkInto(int64_t first, int n) {
    try {
        if (!mReader->read(&mChunk, 0, n, first, true, true)) {
            fail(juce::File(mPath).getFileName().toStdString() + " could not be read at sample "
                 + std::to_string(first) + " (was it moved, shortened or deleted?).");
            return false;
        }
    } catch (const std::exception& e) {
        fail(juce::File(mPath).getFileName().toStdString() + " stopped reading: " + e.what());
        return false;
    }
    const size_t at = static_cast<size_t>(first & mMask);
    const size_t head = std::min(static_cast<size_t>(n), static_cast<size_t>(mCapacity) - at);
    for (int c = 0; c < mChannels; ++c) {
        const float* src = mChunk.getReadPointer(c);
        std::memcpy(mRing[static_cast<size_t>(c)].data() + at, src, head * sizeof(float));
        std::memcpy(mRing[static_cast<size_t>(c)].data(), src + head, (static_cast<size_t>(n) - head) * sizeof(float));
    }
    return true;
}

void MediaStream::fail(const std::string& why) {
    {
        std::lock_guard<std::mutex> g(mReasonLock);
        mFailure = why;
    }
    mFailed.store(true, std::memory_order_release);
}

std::string MediaStream::failureReason() const {
    std::lock_guard<std::mutex> g(mReasonLock);
    return mFailure;
}

// ---------------------------------------------------------------------------
// MediaStreamService
// ---------------------------------------------------------------------------

MediaStreamService::MediaStreamService(std::function<TimelineNow()> now)
    : juce::Thread("Tocco media read-ahead"), mNow(std::move(now)) {}

MediaStreamService::~MediaStreamService() {
    stopThread(2000);
}

void MediaStreamService::add(const std::shared_ptr<MediaStream>& stream) {
    if (stream == nullptr) return;
    {
        std::lock_guard<std::mutex> g(mLock);
        mStreams.push_back(stream);
    }
    if (!isThreadRunning()) startThread(juce::Thread::Priority::high);
}

std::vector<std::shared_ptr<MediaStream>> MediaStreamService::liveStreams() {
    std::lock_guard<std::mutex> g(mLock);
    std::vector<std::shared_ptr<MediaStream>> live;
    std::vector<std::weak_ptr<MediaStream>> kept;
    live.reserve(mStreams.size());
    kept.reserve(mStreams.size());
    // A stream whose song snapshot has been reclaimed is gone: forget it here.
    for (const auto& w : mStreams) {
        if (auto s = w.lock()) {
            live.push_back(std::move(s));
            kept.push_back(w);
        }
    }
    mStreams.swap(kept);
    return live;
}

void MediaStreamService::run() {
    double lastLookMs = -1.0e9;
    while (!threadShouldExit()) {
        bool busy = false;
        auto streams = liveStreams();
        // Q5: every 100 ms, park what playback will not reach soon and wake what it will.
        if (const double t = juce::Time::getMillisecondCounterHiRes(); mNow && t - lastLookMs >= 100.0) {
            lastLookMs = t;
            const TimelineNow now = mNow();
            for (const auto& s : streams) s->planAhead(now);
        }
        for (const auto& s : streams) busy = s->service() || busy;
        // Nothing to do: look again in 2 ms. A window holds seconds, so this is
        // hundreds of times faster than any stream can drain.
        if (!busy) wait(2);
    }
}

} // namespace MusiqueBox
