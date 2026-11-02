#pragma once
/* ---------------------------------------------------------------------------
   F73 -- writes `.live/shadow_state.json` on its own thread, not the window's.

   WHY THIS EXISTS. The shadow-state file is a sidecar for readers OUTSIDE the
   app (an agent's own `get_shadow_state` builds its answer live, it never reads
   this file). Turning the whole song into that text cost ~150 ms on the 64-track
   qualification song, and it ran on the window's thread within a second of any
   change -- so a musician's mute, arriving just after the previous one, waited
   behind it: every 7th mute took ~280 ms instead of ~20 (F73 final-2, latency.csv;
   the profile named "shadow: serialise").

   HOW. The window copies what the text is made from (the song is plain values,
   so the copy is independent of the live song) and hands it here. This thread
   turns it into text, compares it with what it last wrote, and writes it through
   a temporary file. Only the LATEST hand-over is kept: if the window hands over
   twice while one is being written, the older waiting copy is simply replaced --
   the file only ever needs to say the newest truth.

   WHAT IT DOES NOT DO. It never writes the autosave (that file decides whether
   Tocco offers crash recovery, so it stays ordered with saving, on the window's
   thread). Failures are logged at most every 5 s, as before.

   RETRIES. Replacing a file fails on Windows while any other program holds it
   open (a virus scanner, an agent mid-read). Each write is tried up to 5 times
   within ~300 ms before it waits for the next change -- the window's old code
   simply tried again 5 s later. A failure says which step failed and what the
   system said (`lastFailure()`, and the app log at most every 5 s).
   --------------------------------------------------------------------------- */

#include <common/AppLogger.h>
#include <shadow/ShadowState.h>
#include <juce_core/juce_core.h>
#include <atomic>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace MusiqueBox {

// Everything serializeProject needs, copied on the window's thread.
struct ShadowStateInputs {
    ProjectState project;
    double manualLatencyMs{0.0};
    int inputLatency{0};
    int outputLatency{0};
    std::string activeTrackId;
    std::string activeRegionId;
    std::map<std::string, std::vector<float>> geometries;
    std::string scanStatus;
    ScannedPluginList scannedPlugins;
    uint64_t mirrorDesyncCount{0};
    juce::File liveDir;   // the song's `.live` folder, already checked not to be a link
};

class ShadowStateWriter : private juce::Thread {
public:
    ShadowStateWriter() : juce::Thread("Tocco shadow state") { startThread(); }

    // Waits for a write in progress (each is well under a second) rather than
    // abandoning it half-written; the temporary file means a stop never leaves a
    // half file in place of the real one either way.
    ~ShadowStateWriter() override {
        signalThreadShouldExit();
        mWake.signal();
        stopThread(kStopTimeoutMs);
    }

    ShadowStateWriter(const ShadowStateWriter&) = delete;
    ShadowStateWriter& operator=(const ShadowStateWriter&) = delete;

    /** Hand over the newest inputs. Inputs: a copy the caller no longer needs.
        Side effects: replaces any copy still waiting; wakes the writer. Never blocks
        on a write (the lock only guards the hand-over slot). */
    void submit(ShadowStateInputs inputs) {
        {
            std::lock_guard<std::mutex> lock(mSlotLock);
            mPending = std::move(inputs);
        }
        mWake.signal();
    }

    /** How many times the file was actually rewritten (content changed). For tests. */
    uint64_t writesCompleted() const { return mWrites.load(std::memory_order_acquire); }

    /** Why the most recent write gave up (empty after a good write). For tests and reports. */
    std::string lastFailure() const {
        std::lock_guard<std::mutex> lock(mSlotLock);
        return mLastFailure;
    }

    /** Waits up to `timeoutMs` until nothing is waiting or being written. For tests. */
    bool waitUntilIdleForTest(int timeoutMs) const {
        const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(timeoutMs);
        while (juce::Time::getMillisecondCounter() < deadline) {
            {
                // Both read under the slot lock: the writer sets busy in the same locked
                // step that takes the job, so "not busy and nothing waiting" can never be
                // seen in the instant between the two (reading busy first, outside the
                // lock, did see it -- the Debug suite caught that).
                std::lock_guard<std::mutex> lock(mSlotLock);
                if (!mBusy.load(std::memory_order_acquire) && !mPending) return true;
            }
            juce::Thread::sleep(5);
        }
        return false;
    }

private:
    static constexpr int kStopTimeoutMs = 5000;
    static constexpr int kWakeCheckMs = 500;   // how often an idle writer checks it should stop
    static constexpr int kAttempts = 5;        // 20+40+80+160 ms of waiting at most: ~300 ms
    static constexpr int kFirstRetryMs = 20;

    void run() override {
        while (!threadShouldExit()) {
            mWake.wait(kWakeCheckMs);
            std::optional<ShadowStateInputs> job;
            {
                std::lock_guard<std::mutex> lock(mSlotLock);
                job.swap(mPending);
                // Busy is set while the slot is held, so an idle check (which reads both
                // under the same lock) never sees "nothing waiting" in the instant between
                // taking the job and starting it.
                if (job) mBusy.store(true, std::memory_order_release);
            }
            if (!job) continue;
            writeOne(*job);
            mBusy.store(false, std::memory_order_release);
        }
    }

    void writeOne(const ShadowStateInputs& in) {
        const std::string json = serializeProject(in.project, 0.0, false, false, in.manualLatencyMs,
            in.inputLatency, in.outputLatency, in.activeTrackId, in.activeRegionId, in.geometries,
            in.scanStatus, in.scannedPlugins, in.mirrorDesyncCount);
        // Unchanged since the last write to THIS folder: nothing to do (a song switch
        // changes the folder, and the new folder must get its file even if the text matches).
        if (json == mLastWritten && in.liveDir == mLastFolder) return;
        const juce::File destFile = in.liveDir.getChildFile("shadow_state.json");
        const juce::File tempFile = in.liveDir.getChildFile("shadow_state.tmp");
        if (destFile.isSymbolicLink() || tempFile.isSymbolicLink()) {
            writeGlobalAppLog("App", "Security Violation (SEC4): shadow_state files are symbolic links. Skipping shadow state write.\n");
            return;
        }
        // Windows refuses to replace a file another program has open for a moment (a
        // virus scanner, a reader mid-read). Off the window's thread a short wait costs
        // nobody anything, so try again a few times before giving up until the next change.
        std::string failure;
        for (int attempt = 0; attempt < kAttempts; ++attempt) {
            if (attempt > 0) {
                if (threadShouldExit()) break;
                juce::Thread::sleep(kFirstRetryMs << (attempt - 1));
            }
            failure = writeThroughTemp(json, tempFile, destFile);
            if (failure.empty()) break;
        }
        {
            std::lock_guard<std::mutex> lock(mSlotLock);
            mLastFailure = failure;
        }
        if (!failure.empty()) { logFailureAtMostEvery5s(failure); return; }
        mLastWritten = json;
        mLastFolder = in.liveDir;
        mWrites.fetch_add(1, std::memory_order_acq_rel);
    }

    /** One attempt: write `json` to `tempFile`, then move it over `destFile`.
        Outputs: empty when the real file now holds `json`, else which step failed and
        what the system said. Side effects: replaces both files.
        The move is one rename that replaces the old file in a single step, so a reader
        always finds either the old file or the new one (JUCE's moveFileTo deletes the old
        file first, leaving a moment with no file at all). */
    static std::string writeThroughTemp(const std::string& json, const juce::File& tempFile, const juce::File& destFile) {
        if (tempFile.existsAsFile()) tempFile.deleteFile();
        {
            juce::FileOutputStream out(tempFile);
            if (!out.openedOk()) return "could not open " + tempFile.getFullPathName().toStdString()
                                        + ": " + out.getStatus().getErrorMessage().trim().toStdString();
            if (!out.write(json.data(), json.size())) return "could not write " + tempFile.getFullPathName().toStdString();
            out.flush();
        }
        std::error_code ec;
        std::filesystem::rename(std::filesystem::path(tempFile.getFullPathName().toWideCharPointer()),
                                std::filesystem::path(destFile.getFullPathName().toWideCharPointer()), ec);
        if (ec) return "could not replace " + destFile.getFullPathName().toStdString() + ": " + ec.message();
        return {};
    }

    void logFailureAtMostEvery5s(const std::string& why) {
        const juce::int64 nowMs = juce::Time::currentTimeMillis();
        if (nowMs - mLastErrorLogMs <= 5000) return;
        mLastErrorLogMs = nowMs;
        writeGlobalAppLog("writeShadowState", "Failed to write shadow_state.json (" + why + ")");
    }

    mutable std::mutex mSlotLock;
    std::optional<ShadowStateInputs> mPending;   // guarded by mSlotLock
    std::string mLastFailure;                    // guarded by mSlotLock
    juce::WaitableEvent mWake;
    std::atomic<bool> mBusy{false};
    std::atomic<uint64_t> mWrites{0};
    // Writer thread only:
    std::string mLastWritten;
    juce::File mLastFolder;
    juce::int64 mLastErrorLogMs{0};
};

} // namespace MusiqueBox
