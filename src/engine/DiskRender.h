#pragma once
/* ---------------------------------------------------------------------------
   F53 s4 -- Room for the Song: a finished tempo stretch waits on DISK, not in RAM.

   WHY THIS EXISTS. When a clip plays at a tempo other than the one it was
   recorded at, Tocco makes a stretched copy of it and plays that. The copy was
   held whole in memory: in the qualification run, eight 5-minute stretched
   clips held 751 MB -- the largest thing left in the engine once long files
   started streaming. Sowily's decision (2026-09-30): keep them on disk while the
   song is open (about the same size in temporary disk space), deleted after.

   WHAT ONE OF THESE IS. One "generation" of one render, written once, never
   changed: a 32-bit float WAV under the process's own folder. A render at a new
   tempo is a NEW generation with a new name, so a file being played is never
   rewritten underneath its reader. It is played like any long file, through a
   MediaStream window (MediaStream::holdWhileOpen keeps this object alive for
   as long as the window can read the file).

   WHO DELETES THE FILE. The last holder. The engine's cache, the region that
   plays it and every read-ahead window hold a shared_ptr; when the last one
   lets go, the destructor deletes the file. A file Windows will not let go of
   yet (another program reading it) is remembered and tried again at the next
   sweep. A folder left by a Tocco that crashed is swept at the next start --
   but never the folder of a Tocco that is still running (Tocco and its test
   copy can run side by side).

   WHERE. %TEMP%/Tocco/renders/<process id>/. Tests point the root somewhere
   private with setRootForTesting (tests must not fill his disk: 2026-09-28).
   --------------------------------------------------------------------------- */

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

namespace MusiqueBox {

class DiskRender {
public:
    /** Write `audio` to a new file of this process's own, and return its owner. Null
        when it could not be written; `whyNot` then says why in a sentence (the
        caller keeps the audio in memory instead). Refuses when writing would leave
        less than the free-space reserve on the drive. Never on the audio thread. */
    static std::shared_ptr<DiskRender> keepOnDisk(const juce::AudioBuffer<float>& audio, double sampleRate,
                                             std::string& whyNot);
    ~DiskRender();
    DiskRender(const DiskRender&) = delete;
    DiskRender& operator=(const DiskRender&) = delete;

    const juce::File& file() const noexcept { return mFile; }
    double sampleRate() const noexcept { return mSampleRate; }
    int64_t lengthFrames() const noexcept { return mLength; }
    int numChannels() const noexcept { return mChannels; }
    /** The size of the file as written. */
    uint64_t bytesOnDisk() const noexcept { return mBytes; }

    /** %TEMP%/Tocco/renders (or the test root). */
    static juce::File root();
    /** This process's own folder under root(). */
    static juce::File folder();
    /** Tests only: put every folder under `root`. An empty File restores the default. */
    static void setRootForTesting(const juce::File& root);
    /** Tests only: pretend the drive has this many bytes free (-1 = ask the drive). */
    static void setFreeSpaceForTesting(int64_t bytes);
    /** Keep at least this much of the drive free (2 GiB). */
    static constexpr uint64_t kFreeSpaceReserveBytes = 2ull * 1024ull * 1024ull * 1024ull;

    /** Delete what earlier Tocco runs left behind: the folders of processes that are no
        longer running, and files this process could not delete when they were let go.
        Returns how many files it deleted. Message thread (or any, not the audio one). */
    static int sweepLeftovers();

    /** Renders alive in this process right now (a test sees they were let go). */
    static int64_t liveCount() noexcept;

private:
    DiskRender() = default;
    juce::File mFile;
    double mSampleRate{0.0};
    int64_t mLength{0};
    int mChannels{0};
    uint64_t mBytes{0};
};

} // namespace MusiqueBox
