#pragma once
/* ---------------------------------------------------------------------------
   F53 s2 -- Room for the Song: long audio is READ AHEAD, not held whole.

   WHY THIS EXISTS. Tocco used to decode every audio file a song uses into RAM
   before it could play a note of it. Ten five-minute stereo songs at 48 kHz are
   about 1.15 GB that way. A long file is now played through a small rolling
   WINDOW: a background reader keeps the next few seconds of the file ready, and
   the audio thread copies samples out of that window. Short files and loops
   still decode whole, because for them the window would cost more than it saves.

   HOW THE PIECES TALK.
   - MediaStream: one window onto one file, for one region. It owns its own file
     reader -- no two players share a read cursor.
   - MediaStreamService: one background thread that visits every live stream and
     tops its window up. Streams are held weakly, so a stream whose song snapshot
     has gone simply stops being visited.
   - The audio thread only ever calls prepareRange() and sampleAt(). Those take no
     lock, allocate nothing and touch no file: they read and write atomics and
     copy floats out of memory that was set aside when the stream was opened.
   - Offline work (export, freeze) opens its streams in BLOCKING mode: before
     each block the export calls fillNow() for it, waiting for the disk, OUTSIDE
     the audio path. The audio path itself never reads a file in any mode (the
     R25 s3 real-time gate checks exactly that). A block that still found its
     window empty is counted, and the export refuses to call itself finished.

   THE HANDSHAKE (single producer = background reader, single consumer = audio).
   - The window is the file frames [winStart, winEnd). Frame f lives in ring slot
     f & mask. Only the reader moves winStart/winEnd.
   - The audio thread publishes readPos, the first frame it still needs. Within
     one "generation" readPos only moves FORWARD, so the reader can overwrite
     every slot below it without racing the audio thread.
   - Any move backwards, or too far forwards, is a JUMP: the audio thread asks for
     a new generation at the new position and plays silence until the reader has
     emptied the window, refilled it from there, and answered with that
     generation. It never reads a window that is being rebuilt.

   F53 s4 (Q5) -- ONLY THE WINDOWS PLAYBACK WILL REACH SOON HOLD MEMORY.
   A window belongs to a REGION, so a hundred regions over ten files held a
   hundred windows (~286 MB) although only the few under the playhead were ever
   read. Now the engine tells each stream where its region lies on the song
   (setWakeSpan) and the reader asks, every 100 ms, whether playback will reach
   it within kWakeHorizonSeconds -- counting through a cycle wrap. A stream that
   is not wanted and that the audio thread has not read since the last look
   LETS GO of its window, read chunk and cue ("parked"); it keeps its file open.
   It takes them back when playback comes near, or at once if the audio thread
   asks (that block is silence, counted as a jump wait -- like any seek).
   Freeing memory the audio thread may be reading is the danger, so:
   - The audio thread raises mAudioHolds before it looks at anything and lowers
     it in endBlock(), after its last sampleAt() for the block.
   - The reader raises mParked, THEN looks at mAudioHolds; the audio thread
     raises mAudioHolds, THEN looks at mParked (all seq_cst). One of the two
     always sees the other: either the reader backs off, or the audio thread
     plays silence and asks for the window back. Neither reads freed memory.
   --------------------------------------------------------------------------- */

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <juce_audio_formats/juce_audio_formats.h>

namespace MusiqueBox {

/** The smallest and largest sample of channel 0 per bucket of frames: enough to
    draw a region's waveform without holding the file. */
struct WaveformOverview {
    int bucketFrames{64};
    int64_t numFrames{0};
    std::vector<float> mins;
    std::vector<float> maxs;

    /** Lowest and highest sample across file frames [start, end). Frames outside
        the file are ignored; an empty span gives 0 and 0. */
    void minMax(int64_t start, int64_t end, float& lo, float& hi) const;

    /** Bytes this overview holds. */
    uint64_t bytes() const { return (mins.size() + maxs.size()) * sizeof(float); }
};

/** Read a whole file in chunks and summarise it. Message or worker thread only.
    Empty (numFrames 0) when the file cannot be read; `whyNot` then says why. */
WaveformOverview buildWaveformOverview(juce::AudioFormatReader& reader, std::string& whyNot);

/** Where the song is right now, in beats: enough to tell which regions playback
    will reach soon. Read from the engine's atomics, on the reader thread. */
struct TimelineNow {
    double playheadBeat{0.0};
    /** How many beats the next kWakeHorizonSeconds cover from the playhead, asked of
        the tempo map (a scalar BPM would be wrong on a song that changes tempo). */
    double aheadBeats{6.0};
    bool cycling{false};
    double cycleStartBeat{0.0};
    double cycleEndBeat{0.0};
};

/** How far ahead a window is taken back before playback reaches its region. The
    reader looks every 100 ms and a window fills in milliseconds, so three seconds
    leaves a wide margin; the cost is only the few regions inside it. */
constexpr double kWakeHorizonSeconds = 3.0;

/** Is the playhead inside [startBeat, endBeat) now, or will playback get there
    within `now.aheadBeats` -- straight ahead, or after the cycle wraps back? */
bool timelineReachesSoon(double startBeat, double endBeat, const TimelineNow& now);

class MediaStream {
public:
    enum class Mode { RealTime, Blocking };
    enum class Fetch { Ready, Waiting, Failed };

    /** Open `file` with its own reader and set aside a window of at least
        `windowSeconds`. The window starts filling at `firstFrame`. Returns null
        and sets `whyNot` when the file cannot be opened. Never on the audio thread.
        `startParked` (real-time only): open the file but set no memory aside yet --
        for a region playback will not reach soon. */
    static std::shared_ptr<MediaStream> open(juce::AudioFormatManager& formats, const juce::File& file,
                                             double windowSeconds, int64_t firstFrame, Mode mode,
                                             std::string& whyNot, bool startParked = false);
    /** The same, for a reader already made. `path` names the file in messages. */
    static std::shared_ptr<MediaStream> open(std::unique_ptr<juce::AudioFormatReader> reader, const std::string& path,
                                             double windowSeconds, int64_t firstFrame, Mode mode,
                                             std::string& whyNot, bool startParked = false);
    ~MediaStream();

    /** F73: the memory one awake window of `windowSeconds` takes for a file at this rate
        and channel count -- the main ring (rounded up to a power of two, as open() does)
        plus the cue -- for a file long enough to fill it. Pure arithmetic. */
    static uint64_t awakeBytesFor(double windowSeconds, double sampleRate, int channels);

    /** Streams alive right now, and ever opened, in this process. They let a test
        see that the window path was really taken and really let go. */
    static int64_t liveCount() noexcept;
    static int64_t openedCount() noexcept;
    /** F73: bytes of window memory every stream in this process holds right now. */
    static int64_t awakeBytesNow() noexcept;

    // ---- audio thread (or the offline render thread in Blocking mode) --------

    /** Make file frames [first, endExclusive) readable with sampleAt(). Ready =
        go ahead; Waiting = play silence this block (the window is being filled);
        Failed = this file can no longer be read. Lock-free and allocation-free in
        EVERY mode -- it never reads the file. */
    Fetch prepareRange(int64_t first, int64_t endExclusive) noexcept;

    /** Call after the last sampleAt() of every block that called prepareRange(),
        whatever it returned: until then the reader may not let go of the window. */
    void endBlock() noexcept {
        mReadingCue = -1;
        if (mAudioCueSlot.load(std::memory_order_relaxed) != -1) mAudioCueSlot.store(-1, std::memory_order_seq_cst);
        mAudioHolds.store(false, std::memory_order_seq_cst);
    }

    /** Blocking (export) mode only, and never on the audio thread: read frames
        [first, endExclusive) into the window now, waiting for the disk, so the
        next prepareRange() for them is Ready. False = the stream has failed, and
        failureReason() says why by the file's name. */
    bool fillNow(int64_t first, int64_t endExclusive);
    /** F73, export only: the render has passed this region, so let its window go.
        A parked export stream takes its window back in fillNow when the render arrives.
        Until F73 every export stream held a window from the start: an hour-long song of
        1,000 regions asked for ~2 GB at once (probe 3). Returns whether memory was freed. */
    bool releaseAfterExportPassed();

    /** One sample from the window. Only valid for frames inside the range the
        last prepareRange() call returned Ready for. */
    float sampleAt(int channel, int64_t frame) const noexcept {
        if (mReadingCue >= 0) // this block is served from the cue (see setCuePoint)
            return mCue[static_cast<size_t>(mReadingCue)][static_cast<size_t>(channel)]
                       [static_cast<size_t>(frame - mReadingCueStart)];
        return mRing[static_cast<size_t>(channel)][static_cast<size_t>(frame & mMask)];
    }

    /** Where playback will jump back to in this file -- the cycle start, or where
        the region begins inside the cycle; -1 for nowhere. The reader keeps the
        first stretch of audio from there (up to 1 s) in a separate CUE buffer, so
        the jump back plays at once while the main window refills behind it,
        instead of a silent block at every cycle wrap. Any thread but the audio one. */
    void setCuePoint(int64_t frame) noexcept { mCueWanted.store(frame, std::memory_order_release); }

    /** Where this stream's region lies on the song, in beats, and the file frame to
        fill from when the window is taken back before playback arrives (its cue
        point, or where the region begins). Until this is called the stream never
        parks. Any thread but the audio one. */
    void setWakeSpan(double startBeat, double endBeat, int64_t wakeFrame) noexcept {
        mWakeFrame.store(wakeFrame, std::memory_order_relaxed);
        mSpanStart.store(startBeat, std::memory_order_relaxed);
        mSpanEnd.store(endBeat, std::memory_order_release);
    }

    // ---- background reader ---------------------------------------------------

    /** Do one bounded piece of work: answer a jump, or read one chunk ahead.
        Returns true when it did something (so the service should come straight
        back), false when the window is full or the stream has failed. */
    bool service();

    /** Park or wake this stream for where the song is now (see Q5 at the top).
        Parks only on the SECOND look in a row that finds it far away with no read
        in between, so a region just played is never parked mid-block. Reader only;
        real-time streams only. */
    void planAhead(const TimelineNow& now);

    /** True while the stream holds no window (let go, or opened without one). */
    bool isParked() const noexcept { return mParked.load(std::memory_order_acquire); }

    // ---- anywhere (atomics / immutable after open) ---------------------------

    int numChannels() const noexcept { return mChannels; }
    int64_t lengthFrames() const noexcept { return mLength; }
    double sampleRate() const noexcept { return mSampleRate; }
    const std::string& path() const noexcept { return mPath; }
    /** Keep `owner` alive for as long as this window exists, and let it go only AFTER
        the file is closed. A tempo stretch kept on disk (DiskRender) deletes its file
        when its last holder lets go; the window must be one of those holders, and
        Windows will not delete a file that is still open. Call before sharing. */
    void holdWhileOpen(std::shared_ptr<const void> owner) { mOwner = std::move(owner); }
    /** Bytes set aside right now for the window, the read chunk and the cue (0 while parked). */
    uint64_t bytes() const noexcept { return mBytes.load(std::memory_order_relaxed); }
    /** Blocks played as silence because playback moving FORWARD found the window
        not ready -- the disk fell behind. A real dropout. */
    int64_t fellBehindCount() const noexcept { return mFellBehind.load(std::memory_order_relaxed); }
    /** Blocks played as silence while a jump (seek, cycle wrap) waited for its
        fresh window. Expected, brief, and not the disk's fault. */
    int64_t jumpWaitCount() const noexcept { return mJumpWaits.load(std::memory_order_relaxed); }
    bool hasFailed() const noexcept { return mFailed.load(std::memory_order_acquire); }
    /** Why the stream failed ("" while healthy). Read only after hasFailed(). */
    std::string failureReason() const;

private:
    MediaStream();
    bool resetIfJumped();
    bool readAhead();
    bool readChunkInto(int64_t first, int n);
    void fail(const std::string& why);
    Fetch requestJump(int64_t first, int64_t endExclusive, bool catchingUp) noexcept;
    /** Audio thread: the window cannot serve this block. Serve it from the cue if
        the cue holds it (Ready), else count the silent block (Waiting). */
    Fetch serveFromCueOrWait(int64_t first, int64_t endExclusive) noexcept;
    bool tryCue(int64_t first, int64_t endExclusive) noexcept;
    void countSilentBlock() noexcept;
    bool fillCueIfWanted(); // reader
    /** Set aside the window, read chunk and cue. False (and whyNot) if out of memory. */
    bool setAsideBuffers(std::string& whyNot);
    /** Reader: let go of the buffers, unless the audio thread holds this block. */
    bool letGoOfWindow();
    /** Reader: set the buffers aside again and start filling at `frame`. */
    void takeBackWindow(int64_t frame);

    // Declared FIRST so it is destroyed LAST: the reader below closes the file before
    // the owner (and with it, perhaps, the file) goes.
    std::shared_ptr<const void> mOwner;
    std::unique_ptr<juce::AudioFormatReader> mReader;
    std::vector<std::vector<float>> mRing;
    juce::AudioBuffer<float> mChunk;
    std::string mPath;
    Mode mMode{Mode::RealTime};
    int mChannels{0};
    int64_t mLength{0};
    int64_t mMask{0};
    int64_t mCapacity{0};
    int mChunkFrames{0};
    double mSampleRate{0.0};
    std::atomic<uint64_t> mBytes{0};

    // F53 s4 (Q5): parking. See the top of this file for the handshake.
    std::atomic<bool> mAudioHolds{false};    // audio thread: inside a block
    std::atomic<bool> mParked{false};        // reader: no buffers set aside
    std::atomic<int64_t> mAsks{0};           // audio thread: blocks that asked for frames
    std::atomic<double> mSpanStart{0.0};     // engine: the region on the song, in beats
    std::atomic<double> mSpanEnd{0.0};       // (end <= start = no span: never park)
    std::atomic<int64_t> mWakeFrame{0};      // engine: where to fill from when woken early
    int64_t mAsksAtLastLook{-1};             // reader only
    bool mFarAtLastLook{false};              // reader only

    // Written by the audio thread.
    std::atomic<uint64_t> mRequestGen{0};
    std::atomic<int64_t> mRequestPos{0};
    std::atomic<int64_t> mReadPos{0};
    std::atomic<int64_t> mFellBehind{0};
    std::atomic<int64_t> mJumpWaits{0};
    int64_t mLastServedEnd{-1}; // audio thread only: where the last asked-for range ended
    bool mCatchingUp{false};    // audio thread only: the current wait began by falling behind

    // Written by the background reader.
    uint64_t mServingGen{0}; // reader only
    std::atomic<uint64_t> mServedGen{0};
    std::atomic<int64_t> mWinStart{0};
    std::atomic<int64_t> mWinEnd{0};
    std::atomic<bool> mFailed{false};
    mutable std::mutex mReasonLock; // never taken on the audio thread
    std::string mFailure;

    // The cue: two slots, so the reader always writes the one the audio thread is
    // not using. Handshake: the reader only writes an UNPUBLISHED slot that the
    // audio thread has not claimed; the audio thread claims a slot, then checks it
    // is still the published one (both sides seq_cst, so one always sees the other).
    std::vector<std::vector<float>> mCue[2];  // [slot][channel][frame]
    int64_t mCueCapacity{0};
    std::atomic<int64_t> mCueWanted{-1};      // written by the engine
    std::atomic<int> mCuePublished{-1};       // written by the reader
    std::atomic<int64_t> mCueStart[2]{{-1}, {-1}};
    std::atomic<int64_t> mCueLen[2]{{0}, {0}};
    std::atomic<int> mAudioCueSlot{-1};       // written by the audio thread
    int mReadingCue{-1};                      // audio thread: slot serving this block
    int64_t mReadingCueStart{0};              // audio thread
};

/** The one background thread that keeps every real-time stream's window full. */
class MediaStreamService : private juce::Thread {
public:
    /** `now` says where the song is; the thread asks it every 100 ms and parks or
        wakes every stream for the answer. Without it, no stream is ever parked. */
    explicit MediaStreamService(std::function<TimelineNow()> now = {});
    ~MediaStreamService() override;

    /** Start visiting `stream`. Starts the thread on first use. Not the audio thread. */
    void add(const std::shared_ptr<MediaStream>& stream);

private:
    void run() override;
    std::vector<std::shared_ptr<MediaStream>> liveStreams();

    std::mutex mLock; // reader thread and message thread only
    std::vector<std::weak_ptr<MediaStream>> mStreams;
    std::function<TimelineNow()> mNow;
};

} // namespace MusiqueBox
