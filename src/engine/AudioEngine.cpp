// Force recompile: R18 Sitting 3 sweepOrphanPassFiles
#include <engine/AudioEngine.h>
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in
#include <bitset>
#include <thread>
#include <engine/AudioStretcher.h>
#include <engine/SongPitchRender.h>
#include <engine/RegionStretchPlan.h>
#include <engine/JobQueue.h>
#include <engine/MediaAdmission.h>
#include <engine/SharedMediaShelf.h>
#include <engine/AllocationFaults.h>
#include <engine/AudioMeasurements.h>
#include <engine/MockPluginSupport.h>
#include <engine/ClapPluginFormat.h>
#include <engine/ClapHost.h>
#include <engine/PluginScan.h>
#include <engine/PluginParameters.h>
#include <engine/PluginBlockPlayHead.h>
#include <state/CommandVocabulary.h>
#include <state/PathUtils.h>
#include <state/TakeRecovery.h>
#include <common/RealTimeTripwire.h>
#include <common/AppLogger.h>
#include <common/AppPaths.h>
#include <common/SfzDocument.h>
#include <cmath>
#include <set>
#include <optional>

#include <fstream>
#include <filesystem>
#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <state/AutomationResolver.h>
#include <engine/AudioDeviceSettings.h>
#include <engine/MessageThreadWatch.h>
#include <common/SfzDependencies.h>
#include <map>
#include <mutex>

namespace MusiqueBox {

struct PrecomputedInsertIds {
    std::string hpFreqId;
    std::string hpQId;
    std::string peakFreqId;
    std::string peakQId;
    std::string peakGainId;
    std::string thresholdId;
    std::string ratioId;
    std::string attackId;
    std::string releaseId;
    std::string roomSizeId;
    std::string dampingId;
    std::string wetLevelId;
    std::string dryLevelId;
    std::string widthId;
    std::string delayMsId;
    std::string delayFeedbackId;
    std::string delayMixId;
    std::string chorusRateId;
    std::string chorusDepthId;
    std::string chorusMixId;
    std::string limiterCeilingId;
    std::string limiterReleaseId;
};

static struct PrecomputedInsertIdsInit {
    PrecomputedInsertIds ids[8];
    PrecomputedInsertIdsInit() {
        for (int idx = 0; idx < 8; ++idx) {
            std::string prefix = "insert_" + std::to_string(idx) + "_";
            ids[idx].hpFreqId = prefix + "hp_freq";
            ids[idx].hpQId = prefix + "hp_q";
            ids[idx].peakFreqId = prefix + "peak_freq";
            ids[idx].peakQId = prefix + "peak_q";
            ids[idx].peakGainId = prefix + "peak_gain";
            ids[idx].thresholdId = prefix + "threshold";
            ids[idx].ratioId = prefix + "ratio";
            ids[idx].attackId = prefix + "attack";
            ids[idx].releaseId = prefix + "release";
            ids[idx].roomSizeId = prefix + "room_size";
            ids[idx].dampingId = prefix + "damping";
            ids[idx].wetLevelId = prefix + "wet_level";
            ids[idx].dryLevelId = prefix + "dry_level";
            ids[idx].widthId = prefix + "width";
            ids[idx].delayMsId = prefix + "delay_ms";
            ids[idx].delayFeedbackId = prefix + "feedback";
            ids[idx].delayMixId = prefix + "mix";
            ids[idx].chorusRateId = prefix + "rate";
            ids[idx].chorusDepthId = prefix + "depth";
            ids[idx].chorusMixId = prefix + "mix";
            ids[idx].limiterCeilingId = prefix + "ceiling";
            ids[idx].limiterReleaseId = prefix + "release";
        }
    }
} gPrecomputedInsertIds;

inline void updateHighPassCoefficients(juce::dsp::IIR::Coefficients<float>& coeffs, float sampleRate, float frequency, float q) {
    q = std::max(q, 0.01f);
    float omega = 2.0f * juce::MathConstants<float>::pi * frequency / sampleRate;
    float cosOmega = std::cos(omega);
    float sinOmega = std::sin(omega);
    float alpha = sinOmega / (2.0f * q);
    
    float a0 = 1.0f + alpha;
    float b0 = (1.0f + cosOmega) / 2.0f;
    float b1 = -(1.0f + cosOmega);
    float b2 = (1.0f + cosOmega) / 2.0f;
    float a1 = -2.0f * cosOmega;
    float a2 = 1.0f - alpha;
    
    float* raw = coeffs.getRawCoefficients();
    raw[0] = b0 / a0;
    raw[1] = b1 / a0;
    raw[2] = b2 / a0;
    raw[3] = a1 / a0;
    raw[4] = a2 / a0;
}

inline void updatePeakFilterCoefficients(juce::dsp::IIR::Coefficients<float>& coeffs, float sampleRate, float frequency, float q, float gainDb) {
    q = std::max(q, 0.01f);
    float omega = 2.0f * juce::MathConstants<float>::pi * frequency / sampleRate;
    float alpha = std::sin(omega) / (2.0f * q);
    float A = std::pow(10.0f, gainDb / 40.0f);
    
    float a0 = 1.0f + alpha / A;
    float b0 = 1.0f + alpha * A;
    float b1 = -2.0f * std::cos(omega);
    float b2 = 1.0f - alpha * A;
    float a1 = -2.0f * std::cos(omega);
    float a2 = 1.0f - alpha / A;
    
    float* raw = coeffs.getRawCoefficients();
    raw[0] = b0 / a0;
    raw[1] = b1 / a0;
    raw[2] = b2 / a0;
    raw[3] = a1 / a0;
    raw[4] = a2 / a0;
}

// Copy filter coefficient values from src into dest IN PLACE, without touching
// any reference-counted pointer. Used on the audio thread so we never allocate
// or free an IIR::Coefficients object there (defect R2). Both objects are the
// same 2nd-order filter, so their raw arrays are the same length.
inline void copyRawCoefficients(juce::dsp::IIR::Coefficients<float>& dest,
                                const juce::dsp::IIR::Coefficients<float>& src) {
    const int n = juce::jmin(dest.coefficients.size(), src.coefficients.size());
    float* d = dest.getRawCoefficients();
    const float* s = src.coefficients.getRawDataPointer();
    for (int i = 0; i < n; ++i) d[i] = s[i];
}

// The mock plugin instances used to live here behind #ifdef TOCCO_TESTING.
// They now live in MockPluginSupport_testing.cpp, which only test binaries
// link, so the core library no longer has to be compiled twice.



namespace {
// F53 s2: the streaming threshold an engine starts with (64 MiB = about 2 min 55 s
// of 48 kHz stereo). Process-wide only so a test can reach the engines that
// OfflineRenderService builds for itself.
std::atomic<uint64_t> gStreamingThresholdForNewEngines{64ull * 1024ull * 1024ull};
} // namespace

AudioEngine::AudioEngine() {
    clearLiveFaderOverrides();   // F68: no control is held until the musician grabs one
    mStreamingThresholdBytes = gStreamingThresholdForNewEngines.load(std::memory_order_relaxed);
    // R30 s2 (A30-04): comparing two versions or two options while the song plays would mix them,
    // so starting one stops the song; while a take is being recorded it is refused instead, because
    // stopping the transport there would cut the take short. Loops and voices are auditioned over
    // the song on purpose and are not gated.
    mPreviews.setBeforeClaim([this](PreviewKind kind) -> std::string {
        if (kind != PreviewKind::Version && kind != PreviewKind::Comparison && kind != PreviewKind::Instrument) return {};
        if (isRecording()) return "Stop recording first, then compare. Comparing during a take would end it.";
        if (isPlaying()) setPlaying(false);
        return {};
    });
    // F48 s1: finished timing renders land here. `wake` is how a job on the worker
    // thread gets the message thread to install them; it is cleared in the
    // destructor, so a render that finishes after this engine is gone reaches nobody.
    mTimingInbox = std::make_shared<TimingRenderInbox>();
    mTimingInbox->wake = [this]() { installPreparedTimingRenders(); };
    // F53 s4: in the app a message thread picks results up, so stretches go to the job queue.
    mStretchInBackground = juce::JUCEApplicationBase::getInstance() != nullptr;
    auto logStep = [](const std::string& step) {
        juce::File logFile = getAppDataDirectory().getChildFile("logs").getChildFile("tocco_app.log");
        logFile.appendText(juce::Time::getCurrentTime().toString(true, true) + " [AudioEngine] " + step + "\n");
    };
    logStep("Step 1: registerBasicFormats");
    MusiqueBox::registerToccoFormats(mFormatManager);
    mCurrentInstrumentSnapshot.store(nullptr, std::memory_order_relaxed);
    for (int i = 0; i < kMaxTracks; ++i) {
        mTrackInstrumentSnapshots[i].store(nullptr, std::memory_order_relaxed);
        mLoadedSfzPaths[i] = "";
    }
    mPendingBpm.store(120.0, std::memory_order_relaxed);
    mPendingSampleRate.store(44100.0, std::memory_order_relaxed);
    mTimeConverter.setSampleRate(44100.0);
    mTimeConverter.setBpm(120.0);
    mLastEndBeat = -1.0;
    logStep("Step 2: make_unique AudioThreadCursors");
    mCursors = std::make_unique<AudioThreadCursors>();
    mLiveArps = std::make_unique<std::array<LiveArpeggiator, kMaxTracks>>();   // F67: made here, never on the audio thread
    for (int i = 0; i < kMaxVoices; ++i) {
        mVoices[i].trackIndex.store(-1, std::memory_order_relaxed);
        mVoices[i].pitch = -1;
        mVoices[i].envelopeState = 0;
        mVoices[i].amplitude = 0.0f;
        mVoices[i].velocity = 0.0f;
        mVoices[i].sampleData = nullptr;
        mVoices[i].instrumentSnapshot = nullptr;
    }
    for (int i = 0; i < kMaxTracks; ++i) {
        mInputPeaks[i].store(0.0f, std::memory_order_relaxed);
        mTrackPitchBend[i] = 0.0f;
        mTrackSustainPedal[i] = false;
        mCursors->synthPlayCursors[i].nextNoteIndex = -1;
        mCursors->synthPlayCursors[i].nextNoteOffSearchIndex = 0;
        mCursors->synthPlayCursors[i].nextControllerIndex = -1;
        mCursors->pluginPlayCursors[i].nextNoteIndex = -1;
        mCursors->pluginPlayCursors[i].nextNoteOffSearchIndex = 0;
        mCursors->pluginPlayCursors[i].nextControllerIndex = -1;
        mCursors->trackAutomationCursors[i].numCursors = 0;
    }
    logStep("Step 3: startRecordThread");
    mRecordThread.startThread();

    mMidiSnapshotHandler.publish(new EngineMidiState());
    mTrackSnapshotHandler.publish(new ProcessedTrackListState());
    mAudioSnapshotHandler.publish(new EngineAudioState());
    mRecordSnapshotHandler.publish(new EngineRecordState());
    mMasterInsertSnapshotHandler.publish(new ProcessedMasterInsertState());

    logStep("Step 4: addFormat VST3PluginFormat and ClapPluginFormat");
    // Initialize Plugin Format Manager
    mPluginFormatManager.addFormat(new juce::VST3PluginFormat());
    mPluginFormatManager.addFormat(new ClapPluginFormat());
    
    juce::File appDataDir = getAppDataDirectory();
    logStep("Step 5: load scanned_plugins.xml");
    try {
        juce::File scannedFile = appDataDir.getChildFile("scanned_plugins.xml");
        if (scannedFile.existsAsFile()) {
            if (auto xml = juce::XmlDocument::parse(scannedFile)) {
                mKnownPluginList.recreateFromXml(*xml);
            }
        }
    } catch (const std::exception& e) {
        logStep("EXCEPTIONAL ERROR in load scanned_plugins.xml: " + std::string(e.what()));
    } catch (...) {
        logStep("UNKNOWN EXCEPTIONAL ERROR in load scanned_plugins.xml");
    }
    
    logStep("Step 6: clean mock plugins");
    try {
        if (!MockPlugins::enabled()) {
            juce::Array<juce::PluginDescription> mockTypes;
            for (const auto& desc : mKnownPluginList.getTypes()) {
                if (desc.fileOrIdentifier.endsWith("_mock_identifier") || desc.name.startsWith("Mock ")) {
                    mockTypes.add(desc);
                }
            }
            for (const auto& desc : mockTypes) {
                mKnownPluginList.removeType(desc);
            }
        }
    } catch (const std::exception& e) {
        logStep("EXCEPTIONAL ERROR in clean mock plugins: " + std::string(e.what()));
    } catch (...) {
        logStep("UNKNOWN EXCEPTIONAL ERROR in clean mock plugins");
    }
    
    logStep("Step 7: loadQuarantineList");
    mQuarantinedPluginsCache = loadQuarantineList();
    mQuarantineCacheInitialized = true;

    // Quarantine check
    juce::File currentlyScanningFile = appDataDir.getChildFile("currently_scanning.txt");
    if (currentlyScanningFile.existsAsFile()) {
        juce::String crashedPath = currentlyScanningFile.loadFileAsString().trim();
        if (crashedPath.isNotEmpty()) {
            std::ostringstream oss; oss <<  "Warning: Detected crash during last scan of VST3: " << crashedPath.toStdString() << ". Quarantining.\n"; writeGlobalAppLog("App", oss.str());
            quarantinePlugin(crashedPath.toStdString());
        }
        currentlyScanningFile.deleteFile();
    }
    
    logStep("Step 8: registerAll MockPlugins");
    MockPlugins::registerAll(mKnownPluginList);
    
    logStep("Step 9: initializeDefaultInstrument");
    initializeDefaultInstrument();
    logStep("Step 10: AudioEngine constructor finished.");
}

AudioEngine::~AudioEngine() {
    cancelPluginScan();
    mReclaimAlive->store(false); // first: a queued reclaimSnapshots() must find the engine gone
    if (mTimingInbox) {
        std::lock_guard<std::mutex> lock(mTimingInbox->mutex);
        mTimingInbox->wake = nullptr;
    }
    // The worker must be off the thread before the thread is stopped, and before
    // this object's fields start being destroyed under it. Harmless if a take was
    // never started: removing a client that is not registered does nothing.
    mPassWriterPrepActive.store(false, std::memory_order_release);
    mRecordThread.removeTimeSliceClient(&mPassWriterPreparer);
    mRecordThread.stopThread(1000);
    processPluginActions();
    clearPluginsInternal();
    reclaimPlugins();
    
    for (auto& voice : mVoices) {
        if (voice.instrumentSnapshot != nullptr) {
            voice.instrumentSnapshot->refCount.fetch_sub(1, std::memory_order_release);
            voice.instrumentSnapshot = nullptr;
        }
    }

    // Clean up instrument snapshots
    if (auto* snapshot = mCurrentInstrumentSnapshot.exchange(nullptr, std::memory_order_relaxed)) {
        delete snapshot;
    }
    for (int i = 0; i < kMaxTracks; ++i) {
        if (auto* snapshot = mTrackInstrumentSnapshots[i].exchange(nullptr, std::memory_order_relaxed)) {
            delete snapshot;
        }
    }
    {
        const juce::ScopedLock sl(mRetiredInstrumentsLock);
        for (auto* snapshot : mRetiredInstruments) {
            delete snapshot;
        }
        mRetiredInstruments.clear();
    }
}

void AudioEngine::reclaimSnapshots() {
    if (auto* mm = juce::MessageManager::getInstanceWithoutCreating()) {
        if (!mm->isThisTheMessageThread() && !mIsOffline) {
            // F59 qualification: the call is queued, and the engine can be destroyed
            // before it runs (a closed song, a finished test). Ask the shared flag
            // first; calling into a destroyed engine was a 0xC0000005 crash.
            mm->callAsync([this, alive = mReclaimAlive]() { if (alive->load()) reclaimSnapshots(); });
            return;
        }
    }

    pollPluginScan();
    mMidiSnapshotHandler.reclaim();
    mTrackSnapshotHandler.reclaim();
    mAudioSnapshotHandler.reclaim();
    mRecordSnapshotHandler.reclaim();
    mReferenceSnapshotHandler.reclaim();
    mMasterInsertSnapshotHandler.reclaim();

    size_t r = mLogQueueReadIdx.load(std::memory_order_relaxed);
    size_t w = mLogQueueWriteIdx.load(std::memory_order_acquire);
    while (r < w) {
        const auto& evt = mLogQueue[r % kLogQueueSize];
        // R25 s2 rule 3: every sentence the audio thread wanted to say is written
        // here instead, on a thread that is allowed to touch a file.
        const std::string track(evt.trackId);
        switch (evt.kind) {
            case AudioEngineLogKind::RecordPassLimit:
                writeGlobalAppLog("AudioEngine", "ERROR: Recording reached cycle pass limit (" + std::to_string(evt.writersSize) + " passes). Stopping transport to prevent silent audio loss.");
                break;
            case AudioEngineLogKind::RecordGateOpened:
                writeGlobalAppLog("AudioEngine", "record: gate opened track=" + track
                                  + " inputChan=" + std::to_string(evt.valueA)
                                  + " of " + std::to_string(evt.valueB) + " input channel(s)");
                break;
            case AudioEngineLogKind::RecordDropout:
                writeGlobalAppLog("AudioEngine", "ERROR: recording writer overflow/dropout on track " + track
                                  + ", pass " + std::to_string(evt.passIdx) + " -- audio was lost");
                break;
            case AudioEngineLogKind::RecordPassUnderrun:
                writeGlobalAppLog("AudioEngine", "ERROR: cycle pass " + std::to_string(evt.passIdx)
                                  + " on track " + track + " began with no writer ready ("
                                  + std::to_string(evt.writersSize) + " prepared); that pass recorded nothing");
                break;
            case AudioEngineLogKind::RecordPassInfo:
                writeGlobalAppLog("AudioEngine", "processAudioRecording: track=" + track
                                  + " passIdx=" + std::to_string(evt.passIdx)
                                  + " writersReady=" + std::to_string(evt.writersSize));
                break;
            case AudioEngineLogKind::PluginCrashException:
            case AudioEngineLogKind::PluginCrashUnknown:
                // R25 s3 rule 1. The audio thread's whole job in a plugin crash was to
                // set isFailed, bypass the plugin and post this record. Everything that
                // touches a file, takes a mutex or builds a string happens here.
                handlePluginCrashReport(evt.valueA, evt.valueB, track,
                                        evt.kind == AudioEngineLogKind::PluginCrashUnknown);
                break;
            case AudioEngineLogKind::PdcDelayClamped:
                writeGlobalAppLog("AudioEngine", "ERROR: track " + track + " asked for "
                                  + std::to_string(evt.valueA) + " samples of delay compensation but only "
                                  + std::to_string(evt.valueB) + " were prepared; the track plays "
                                  + std::to_string(evt.valueB) + " samples late instead. Stop and start playback to re-prepare.");
                break;
            case AudioEngineLogKind::SidechainBlockTooLarge:
                writeGlobalAppLog("AudioEngine", "ERROR: track " + track + " received a block of "
                                  + std::to_string(evt.valueA) + " samples but its sidechain buffer holds "
                                  + std::to_string(evt.valueB) + "; sidechain feed skipped for that block.");
                break;
        }
        r++;
    }
    mLogQueueReadIdx.store(r, std::memory_order_release);

    if (mMidiInputQueueOverflow.exchange(false, std::memory_order_relaxed)) {
        std::ostringstream oss; oss <<  "Warning: MIDI input queue overflow, message dropped!\n"; writeGlobalAppLog("App", oss.str());
    }
    if (mRecordedMidiQueueOverflow.exchange(false, std::memory_order_relaxed)) {
        std::ostringstream oss; oss <<  "Warning: Recorded MIDI notes queue full, note dropped!\n"; writeGlobalAppLog("App", oss.str());
    }

    // A plugin may change its own latency while running -- a lookahead limiter
    // switching modes, say -- and nothing would call syncHostedPlugins for that.
    // This runs on the message thread's housekeeping pass and costs a walk of
    // containers this thread already owns.
    publishPdcLatencies();

    if (mPluginActionQueue.isEmpty()) {
        for (int t = 0; t < kMaxTracks; ++t) {
            const auto& mirror = mMainTrackMirrors[t];
            const auto& dsp = mTrackDsp[t];
            if (mirror.plugins.size() != static_cast<size_t>(dsp.numHostedPlugins)) {
                mMirrorDesyncCount.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }

    // Reclaim retired instrument snapshots whose refCount has reached 0 and sufficient time has passed
    uint64_t currentGen = mProcessBlockCount.load(std::memory_order_acquire);
    const juce::ScopedLock sl(mRetiredInstrumentsLock);
    mRetiredInstruments.erase(
        std::remove_if(mRetiredInstruments.begin(), mRetiredInstruments.end(),
                       [currentGen](InstrumentSnapshot* snapshot) {
                           if (snapshot == nullptr) return true;
                           if (snapshot->refCount.load(std::memory_order_acquire) == 0 &&
                               currentGen > snapshot->retiredGeneration + 1) {
                               delete snapshot;
                               return true;
                           }
                           return false;
                       }),
        mRetiredInstruments.end());
}

juce::File AudioEngine::getAppDataDirectory() {
    juce::File newDir = toccoApplicationDataDirectory();
    if (!newDir.exists()) {
        newDir.createDirectory();
    }
    return newDir;
}

int AudioEngine::getMockPluginLastProcessChannels(std::string_view name) {
    return MockPlugins::lastProcessChannels(name);
}

void AudioEngine::setMockPluginLastProcessChannels(std::string_view name, int channels) {
    MockPlugins::setLastProcessChannels(name, channels);
}

void AudioEngine::prepareToPlay(double sampleRate, int samplesPerBlock) {
    writeGlobalAppLog("prepareToPlay", "entry sr=" + std::to_string(sampleRate) + " block=" + std::to_string(samplesPerBlock));
    mAudioCallbackIsActive.store(true, std::memory_order_release);
    mPendingSampleRate.store(sampleRate, std::memory_order_relaxed);
    mSampleRate.store(sampleRate, std::memory_order_relaxed);
    mBlockSize.store(samplesPerBlock, std::memory_order_relaxed);
    // F73: the timing describes THIS device setting: a restart (a new rate or block
    // size) starts it again, and is itself not a late callback.
    mCallbackTiming.reset();
    mTimeConverter.setSampleRate(sampleRate);
    mTimeConverter.setBpm(mPendingBpm.load(std::memory_order_relaxed));
    // R23 sitting 1: the master loudness meter's filter coefficients depend on
    // the sample rate, so they are built here on the message thread. Nothing in
    // its audio-thread path allocates or resizes after this point.
    mMasterLoudness.prepare(sampleRate);
    // Preallocate for the widest output we support so the audio thread never
    // reallocates this buffer on a multi-channel device (defect R3).
    // Pre-allocate mTrackBuffer to maximum block size bounds (2048 samples) and channels
    int maxBlockSize = std::max(2048, samplesPerBlock);
    mTrackBuffer.setSize(kMaxOutputChannels, maxBlockSize);
    // F73: each strip's bus buffer is made with the rest of the strip (prepareStrip).

    // Pre-generate PCM buffers for high-click and low-click metronome samples (50ms duration)
    int clickSampleLength = static_cast<int>(sampleRate * 0.05);
    if (clickSampleLength > 0) {
        mHighClickBuffer.setSize(2, clickSampleLength);
        mLowClickBuffer.setSize(2, clickSampleLength);
        mHighClickBuffer.clear();
        mLowClickBuffer.clear();
        
        float highPhaseDelta = 2.0f * juce::MathConstants<float>::pi * 1200.0f / static_cast<float>(sampleRate);
        float lowPhaseDelta = 2.0f * juce::MathConstants<float>::pi * 800.0f / static_cast<float>(sampleRate);
        
        for (int s = 0; s < clickSampleLength; ++s) {
            float env = 1.0f - (static_cast<float>(s) / static_cast<float>(clickSampleLength));
            float highVal = std::sin(s * highPhaseDelta) * env * 0.4f;
            float lowVal = std::sin(s * lowPhaseDelta) * env * 0.4f;
            
            mHighClickBuffer.setSample(0, s, highVal);
            mHighClickBuffer.setSample(1, s, highVal);
            mLowClickBuffer.setSample(0, s, lowVal);
            mLowClickBuffer.setSample(1, s, lowVal);
        }
    }
    
    // Preallocate the per-block MIDI buffers so a dense MIDI burst never grows
    // their backing store on the audio thread (defect R4). clear() keeps
    // capacity, so this budget only has to cover the busiest single block.
    mTrackMidiBuffer.ensureSize(static_cast<size_t>(maxBlockSize) * 8 + 512);
    mIncomingMidiBuffer.ensureSize(static_cast<size_t>(maxBlockSize) * 8 + 512);
    mSliceMidiBuffer.ensureSize(static_cast<size_t>(maxBlockSize) * 8 + 512);
    mCycleSubMidiBefore.ensureSize(static_cast<size_t>(maxBlockSize) * 8 + 512);
    mCycleSubMidiAfter.ensureSize(static_cast<size_t>(maxBlockSize) * 8 + 512);
    mTestOscPhase = 0.0f;
    mNumRetireOverflow.store(0, std::memory_order_relaxed);
    std::fill(std::begin(mRetireOverflow), std::end(mRetireOverflow), nullptr);
    mWasRecording.store(false, std::memory_order_relaxed);
    
    for (int i = 0; i < kMaxTracks; ++i) {
        // F73: the strip itself is remade below, with its buffers, only if a track uses it.
        for (int p = 0; p < mTrackDsp[i].numHostedPlugins; ++p) {
            auto* inst = mTrackDsp[i].hostedPlugins[p].instance;
            if (inst != nullptr) {
                try {
                    inst->prepareToPlay(sampleRate, samplesPerBlock);
                } catch (const std::exception& e) {
                    std::ostringstream oss; oss <<  "Exception in prepareToPlay for plugin '" << mTrackDsp[i].hostedPlugins[p].id << "': " << e.what() << "\n"; writeGlobalAppLog("App", oss.str());
                } catch (...) {
                    std::ostringstream oss; oss <<  "Unknown exception in prepareToPlay for plugin '" << mTrackDsp[i].hostedPlugins[p].id << "'\n"; writeGlobalAppLog("App", oss.str());
                }
            }
        }
    }

    // The master bus is a strip like any other, and gets the same call, so the
    // two can never again be prepared differently.
    mMasterDsp.prepare(sampleRate, maxBlockSize);

    // R25 s3 rule 2. Both of these used to be grown from inside the render path:
    // the delay lines on the first block a plugin's latency changed, the sidechain
    // buffers on the first block any track played. They are allocated here instead,
    // from the same two numbers the rest of prepareToPlay is sized by -- the graph's
    // maximum latency as it stands, and the widest block the device declared.
    publishPdcLatencies();
    for (int i = 0; i < kMaxTracks; ++i) {
        // F73: a strip no track has used stays unmade; one in use is remade for this
        // device (the callback is stopped while a device starts, so nothing reads it).
        if (mStripPrepared[static_cast<size_t>(i)].sampleRate > 0.0) prepareStrip(i, sampleRate, maxBlockSize);
        mPdcClampReported[i].store(0, std::memory_order_relaxed);
        mSidechainOverrunReported[i].store(0, std::memory_order_relaxed);
    }
}

void AudioEngine::prepareStrip(int i, double sampleRate, int maxBlock) {
    // R20 s2: one call prepares every DSP object on the strip; slot buffers on demand.
    mTrackDsp[i].prepare(sampleRate, maxBlock, false);
    mBusBuffers[i].setSize(kMaxOutputChannels, maxBlock);
    mBusBuffers[i].clear();
    // R25 s3 rule 2: sized from the graph's latency as it stands and the widest block,
    // never grown from inside the render path.
    mTrackPdcDelayLines[i].prepare(static_cast<size_t>(std::max(0, getGraphMaxLatencySamples())));
    mTrackSidechainBuffers[i].setSize(kMaxOutputChannels, maxBlock, false, true, true);
    mTrackSidechainBuffers[i].clear();
    mStripPrepared[static_cast<size_t>(i)] = {sampleRate, maxBlock};
}

bool AudioEngine::ensureStripPrepared(int meterIndex) {
    if (meterIndex < 0 || meterIndex >= kMaxTracks) return false;
    // Only a strip never made is made here. One already made may be in the audio
    // thread's hands right now; it is remade only in prepareToPlay, when the callback is stopped.
    if (mStripPrepared[static_cast<size_t>(meterIndex)].sampleRate > 0.0) return true;
    double sr = mSampleRate.load(std::memory_order_relaxed);
    if (sr <= 0.0) sr = 44100.0;
    prepareStrip(meterIndex, sr, std::max(2048, mBlockSize.load(std::memory_order_relaxed)));
    return true;
}

int AudioEngine::getLoadedInstrumentCount() const {
    int n = 0;
    for (const auto& snapshot : mTrackInstrumentSnapshots)
        if (snapshot.load(std::memory_order_acquire) != nullptr) ++n;
    return n;
}

uint64_t AudioEngine::heldInstrumentBytes() const {
    // Strips share one decoded copy of an instrument (InstrumentShelf), so a recording is
    // counted once by its buffer, not once per strip that plays it.
    std::set<const juce::AudioBuffer<float>*> counted;
    uint64_t total = 0;
    for (const auto& slot : mTrackInstrumentSnapshots) {
        const auto* snapshot = slot.load(std::memory_order_acquire);
        if (snapshot == nullptr) continue;
        for (const auto& sound : snapshot->sounds)
            if (sound.buffer && counted.insert(sound.buffer.get()).second)
                total += estimateFloatBufferBytes(sound.buffer->getNumSamples(), sound.buffer->getNumChannels()).value_or(0);
    }
    return total;
}

int AudioEngine::getPreparedStripCount() const {
    return static_cast<int>(std::count_if(mStripPrepared.begin(), mStripPrepared.end(),
        [](const StripPrepared& s) { return s.sampleRate > 0.0; }));
}

void AudioEngine::releaseResources() {
    mAudioCallbackIsActive.store(false, std::memory_order_release);
    // F57 s3: the device stopped (unplugged, switched off, settings changed)
    // while a take was recording. Recording is switched off HERE, so a device
    // that comes back cannot add sound after a silent gap and pass it off as
    // one continuous take; the take is completed with what arrived, and labelled.
    if (mAudioTakeOpen.load(std::memory_order_acquire) && mIsRecording.load(std::memory_order_acquire)) {
        mIsRecording.store(false, std::memory_order_release);
        mTakeCutAtFrame.store(mCapturedSamplesThisTake.load(std::memory_order_acquire), std::memory_order_release);
        mTakeCutByDeviceForStop.store(true, std::memory_order_release);
        mTakeCutByDevice.store(true, std::memory_order_release);
        writeGlobalAppLog("AudioEngine", "record: the audio device stopped during a take; completing it with what arrived");
    }
}

void AudioEngine::processCalibration(const juce::AudioBuffer<float>& inputBuffer, juce::AudioBuffer<float>& outputBuffer, int numSamples, CalibState calib) {
    outputBuffer.clear();
    if (calib == CalibState::TriggerClick) {
        int clickLength = std::min(50, numSamples);
        double sr = mSampleRate.load(std::memory_order_relaxed);
        float phaseDelta = 2.0f * juce::MathConstants<float>::pi * 1000.0f / static_cast<float>(sr);
        float phase = 0.0f;
        for (int s = 0; s < clickLength; ++s) {
            float val = std::sin(phase) * 0.8f;
            for (int c = 0; c < outputBuffer.getNumChannels(); ++c) outputBuffer.setSample(c, s, val);
            phase += phaseDelta;
        }
        mCalibOutputSampleCounter.store(numSamples, std::memory_order_relaxed);
        mCalibInputSampleCounter.store(-1, std::memory_order_relaxed);
        mCalibState.store(CalibState::WaitingForInput, std::memory_order_release);
    } else if (calib == CalibState::WaitingForInput) {
        processCalibrationInput(inputBuffer, numSamples);
    }
}

void AudioEngine::processCalibrationInput(const juce::AudioBuffer<float>& inputBuffer, int numSamples) {
    int baseOutIdx = mCalibOutputSampleCounter.load(std::memory_order_relaxed);
    mCalibOutputSampleCounter.store(baseOutIdx + numSamples, std::memory_order_relaxed);
    if (baseOutIdx > static_cast<int>(mSampleRate.load(std::memory_order_relaxed) * 2.0)) {
        mCalibInputSampleCounter.store(-1, std::memory_order_relaxed);
        mCalibState.store(CalibState::Idle, std::memory_order_release);
    } else if (inputBuffer.getNumChannels() > 0 && inputBuffer.getNumSamples() > 0) {
        const float* inputData = inputBuffer.getReadPointer(0);
        float thresh = mCalibThreshold.load(std::memory_order_relaxed);
        for (int s = 0; s < numSamples; ++s) {
            if (std::abs(inputData[s]) >= thresh) {
                mCalibInputSampleCounter.store(baseOutIdx + s, std::memory_order_relaxed);
                mCalibState.store(CalibState::Idle, std::memory_order_release);
                break;
            }
        }
    }
}

void AudioEngine::processLiveMidi(juce::MidiBuffer& midiMessages, const ProcessedTrackListState& tracksState) {
    if (tracksState.tracks.empty()) return;
    
    for (const auto metadata : midiMessages) {
        auto msg = metadata.getMessage();
        int sourceDevice = -1, sourceChannel = 1;
        midiSourceForRoute(msg.getChannel(), sourceDevice, sourceChannel);
        
        for (int i = 0; i < static_cast<int>(tracksState.tracks.size()); ++i) {
            const auto& track = tracksState.tracks[i];
            if ((track.type == TrackType::Midi || track.type == TrackType::Drummer) && track.isArmed) {
                if (trackHasHostedInstrument(track.meterIndex)) continue;
                // F67: keys and the sustain pedal of an arpeggiated track go to its arpeggiator.
                const bool arpOwns = liveArpListens(track) && (msg.isNoteOnOrOff() || msg.isSustainPedalOn() || msg.isSustainPedalOff());
                bool matches = !arpOwns && midiTrackListens(track.inputChannel, track.midiChannel, sourceDevice, sourceChannel);
                if (matches) {
                    if (msg.isNoteOn()) {
                        triggerNoteOn(&tracksState, track.meterIndex, msg.getNoteNumber(), msg.getFloatVelocity(), metadata.samplePosition);
                    } else if (msg.isNoteOff()) {
                        triggerNoteOff(&tracksState, track.meterIndex, msg.getNoteNumber(), metadata.samplePosition);
                    } else if (msg.isController() || msg.isPitchWheel()) {
                        const bool bend = msg.isPitchWheel();
                        applyNativeController(track.meterIndex, bend ? 1 : 0, bend ? 0 : msg.getControllerNumber(),
                            bend ? (msg.getPitchWheelValue() - 8192) / 8192.0f : static_cast<float>(msg.getControllerValue()),
                            metadata.samplePosition, track.synthRelease);
                    }
                }
            }
        }
    }
}

int AudioEngine::resolveInputChannel(int configuredInputChannel, int totalInputChannels) {
    if (totalInputChannels <= 0) return 0; // Fallback to channel 0 in headless/no-device CI environments
    if (configuredInputChannel == -1) return 0; // Auto defaults to first active input
    if (configuredInputChannel >= 0 && configuredInputChannel < totalInputChannels) {
        return configuredInputChannel;
    }
    return -1; // Out of bounds or invalid (-2 MIDI bug)
}

int AudioEngine::getNumInputChannels() const {
    return mNumInputChannels.load(std::memory_order_relaxed);
}

void AudioEngine::observeInputs(const juce::AudioBuffer<float>& inputBuffer, int numSamples) {
    mNumInputChannels.store(inputBuffer.getNumChannels(), std::memory_order_relaxed);
    // F57 s1: each raw input's own level, held briefly like the track meters,
    // so "is anything coming in?" has an answer before anyone presses Record.
    const int inputs = std::min(inputBuffer.getNumChannels(), kMaxInputMeterChannels);
    for (int ch = 0; ch < kMaxInputMeterChannels; ++ch) {
        const float now = ch < inputs ? inputBuffer.getMagnitude(ch, 0, numSamples) : 0.0f;
        const float held = mRawInputPeaks[ch].load(std::memory_order_relaxed) * 0.82f;
        mRawInputPeaks[ch].store(std::max(now, held), std::memory_order_relaxed);
    }
    // F57 s1: the tuner hears its input whether or not anything is armed,
    // monitored or playing -- tuning happens before recording.
    const int tunerInput = mTunerInput.load(std::memory_order_acquire);
    if (tunerInput >= 0 && tunerInput < inputBuffer.getNumChannels()) {
        mTunerTap.write(inputBuffer.getReadPointer(tunerInput), numSamples);
    }
}

void AudioEngine::decayPeaks(const juce::AudioBuffer<float>& /*inputBuffer*/, int /*numSamples*/) {
    for (int idx = 0; idx < kMaxTracks; ++idx) {
        float peak = mInputPeaks[idx].load(std::memory_order_relaxed);
        mInputPeaks[idx].store(peak * 0.95f, std::memory_order_relaxed);
    }
}

uint64_t AudioEngine::getDropoutCount() const {
    return mDropoutCount.load(std::memory_order_relaxed);
}

void AudioEngine::resetDropoutCount() {
    mDropoutCount.store(0, std::memory_order_relaxed);
}

void AudioEngine::processAudioRecording(const juce::AudioBuffer<float>& inputBuffer, int numSamples) {
    if (mAudioRecordingFlushRequested.load(std::memory_order_acquire)) {
        mAudioRecordingFlushRequested.store(false, std::memory_order_release);
    }
    if (!mIsRecording.load(std::memory_order_relaxed)) return;
    if (inputBuffer.getNumChannels() > 0 && inputBuffer.getNumSamples() > 0) {
        mTotalRecordedSamplesThisSession.fetch_add(numSamples, std::memory_order_relaxed);
        const auto* recState = mRecordSnapshotHandler.updateAndGet();
        if (recState == nullptr) {
            recState = mRecordSnapshotHandler.get();
        }
        if (recState == nullptr) {
            recState = mRecordSnapshotHandler.getLatest();
        }
        if (recState != nullptr) {
            double currentPlayhead = mPlayheadBeats.load(std::memory_order_relaxed);
            double sr = mSampleRate.load(std::memory_order_relaxed);
            // F32c s1: a block is not a fixed number of beats. Both edges of the
            // punch window are resolved against the map at the playhead instead
            // of against one beats-per-sample scalar taken from beat 0.
            auto tempoView = mTimeConverter.audioView();
            int passIdx = mCurrentRecordPassIndex.load(std::memory_order_relaxed);
            int totalInputChannels = inputBuffer.getNumChannels();

            // F34c s2: post-roll. A punch that has been sung is over, and the
            // singer should not have to reach for Stop with a microphone in
            // their hand -- the transport carries on for `postRollBeats` past
            // punch-out so the last note rings, then stops itself. Only ever
            // stops a PUNCH: an ordinary take runs until someone stops it.
            if (mPunchEnabled.load(std::memory_order_relaxed)) {
                double punchOut = mPunchOutBeat.load(std::memory_order_relaxed);
                double punchIn = mPunchInBeat.load(std::memory_order_relaxed);
                double postRoll = std::max(0.0, mPostRollBeats.load(std::memory_order_relaxed));
                if (punchOut > punchIn && currentPlayhead >= punchOut + postRoll) {
                    mPunchPostRollComplete.store(true, std::memory_order_relaxed);
                    mIsRecording.store(false, std::memory_order_relaxed);
                    mIsPlaying.store(false, std::memory_order_relaxed);
                    return;
                }
            }

            // R30 s1: the most samples any armed track's writer accepted in this
            // block. Taken as a max, not a sum, so two armed tracks don't make
            // the recording clock run at double speed. One atomic add per block.
            int blockCaptured = 0;
            for (const auto& recTrack : recState->tracks) {
                // How many writers this track has ready. R25 s2 rule 4: the audio
                // thread asks this integer, never the vector -- the worker appends
                // to the vector while this runs.
                const int readyWriters = recTrack.readyWriterCount
                                       ? recTrack.readyWriterCount->load(std::memory_order_acquire)
                                       : 0;

                // Once per pass, not once per block. The old code posted this
                // record every block for every track: at 86 blocks a second it
                // filled the 128-entry ring in under two seconds, so a real event
                // -- a dropout, the pass limit -- was dropped for want of a slot,
                // and the message thread wrote the flood to disk. (It is why
                // tocco_app.log grows to hundreds of megabytes.) A routine log
                // that crowds out the alarms is worse than no routine log.
                if (recTrack.lastLoggedPass
                    && recTrack.lastLoggedPass->exchange(passIdx, std::memory_order_relaxed) != passIdx) {
                    postRecordLog(AudioEngineLogKind::RecordPassInfo, recTrack.trackId,
                                  passIdx, static_cast<size_t>(readyWriters));
                }

                if (passIdx >= kMaxRecordPasses) {
                    postRecordLog(AudioEngineLogKind::RecordPassLimit, recTrack.trackId,
                                  passIdx, static_cast<size_t>(readyWriters));
                    mRecordingLimitHit.store(true, std::memory_order_relaxed);
                    mIsRecording.store(false, std::memory_order_relaxed);
                    mIsPlaying.store(false, std::memory_order_relaxed);
                    break;
                }

                // R25 s2 rule 4. What stood here was a `while` loop that created
                // the pass's WAV file -- existence check, delete, directory create,
                // stream open, header write -- on the audio thread, at the moment
                // the transport wrapped. `preparePassWriters` builds it in advance
                // on `mRecordThread`, so all that is left here is asking whether it
                // is ready.
                //
                // If it is not, this pass records nothing and says so. Losing a
                // pass is bad; opening a file inside the callback is worse,
                // because that stalls every track including the ones that were
                // recording fine.
                if (passIdx >= readyWriters) {
                    // Counted once per pass, not once per block: a pass lasts
                    // hundreds of blocks, and "one pass was lost" is the fact.
                    if (recTrack.lastUnderrunPass
                        && recTrack.lastUnderrunPass->exchange(passIdx, std::memory_order_relaxed) != passIdx) {
                        mRecordPassUnderrunCount.fetch_add(1, std::memory_order_relaxed);
                        postRecordLog(AudioEngineLogKind::RecordPassUnderrun, recTrack.trackId,
                                      passIdx, static_cast<size_t>(readyWriters));
                    }
                    continue;
                }

                if (recTrack.writers[passIdx] != nullptr) {
                    bool punchActive = mPunchEnabled.load(std::memory_order_relaxed);
                    double punchIn = mPunchInBeat.load(std::memory_order_relaxed);
                    double punchOut = mPunchOutBeat.load(std::memory_order_relaxed);

                    int startSampleIndex = -1;
                    int numWriteSamples = 0;

                    // Which sample of THIS block a beat falls on. Asking the map
                    // for the seconds between here and there is the same question
                    // the MIDI scheduler asks, and it stays right across a tempo
                    // change; dividing by one beats-per-sample scalar did not.
                    auto sampleOfBeat = [&](double beat) {
                        return static_cast<int>(std::round(tempoView.beatsToSecondsSpan(currentPlayhead, beat) * sr));
                    };
                    double blockEndBeat = (sr > 0.0) ? tempoView.advanceBeats(currentPlayhead, numSamples)
                                                     : currentPlayhead;

                    if (punchActive) {
                        double blockStartBeat = currentPlayhead;
                        if (blockStartBeat < punchOut && blockEndBeat > punchIn) {
                            double effStart = std::max(blockStartBeat, punchIn);
                            double effEnd = std::min(blockEndBeat, punchOut);
                            startSampleIndex = std::max(0, sampleOfBeat(effStart));
                            int endSampleIndex = std::min(numSamples, sampleOfBeat(effEnd));
                            numWriteSamples = std::max(0, endSampleIndex - startSampleIndex);
                        }
                    } else {
                        if (currentPlayhead >= recTrack.startBeat || passIdx > 0) {
                            startSampleIndex = 0;
                            numWriteSamples = numSamples;
                        } else if (blockEndBeat >= recTrack.startBeat) {
                            startSampleIndex = std::clamp(sampleOfBeat(recTrack.startBeat), 0, numSamples);
                            numWriteSamples = numSamples - startSampleIndex;
                        }
                    }
                    
                    // F57 s3: a file the disk has refused takes nothing more --
                    // not a dropout every block; Stop reports it once.
                    if (recTrack.writers[passIdx]->diskFailed()) numWriteSamples = 0;
                    if (startSampleIndex >= 0 && startSampleIndex < numSamples && numWriteSamples > 0) {
                        int inputChan = resolveInputChannel(recTrack.inputChannel, totalInputChannels);
                        // F57 s3: the input this take records from no longer exists on
                        // the device. It keeps recording silence (timing kept), and the
                        // moment is remembered so Stop can say so. A device with NO
                        // inputs at all (headless, or none chosen) never had one to
                        // lose: Record already said so, and the take is silent.
                        if (totalInputChannels > 0
                            && (inputChan < 0 || inputChan + recTrack.channelCount > totalInputChannels)
                            && recTrack.inputLostAtFrame->load(std::memory_order_relaxed) < 0) {
                            recTrack.inputLostAtFrame->store(mCapturedSamplesThisTake.load(std::memory_order_relaxed),
                                                             std::memory_order_relaxed);
                        }

                        if (recTrack.gateLogged && !recTrack.gateLogged->load(std::memory_order_relaxed)) {
                            recTrack.gateLogged->store(true, std::memory_order_relaxed);
                            // R25 s2 rule 3. This used to build three std::strings
                            // and call writeGlobalAppLog, which takes a
                            // recursive_mutex and fopen/fputs/fflushes a file --
                            // on the callback. The numbers go on the queue; the
                            // message thread writes the sentence. The destination
                            // path is not carried: it is already in the log from
                            // startAudioRecording, and a path is a string.
                            postRecordLog(AudioEngineLogKind::RecordGateOpened, recTrack.trackId,
                                          passIdx, static_cast<size_t>(readyWriters),
                                          inputChan, totalInputChannels);
                        }

                        // F57 s1: one pointer per channel the take's file has --
                        // two for a stereo pair. Stack array: no allocation here.
                        const float* inputData[2] = {};
                        const int recChannels = recordChannelPointers(inputBuffer, inputChan,
                                                                      recTrack.channelCount,
                                                                      startSampleIndex, inputData);
                        juce::AudioBuffer<float> recBuf(const_cast<float**>(inputData), recChannels, numWriteSamples);
                        bool writeOk = false;
                        {
                            writeOk = recTrack.writers[passIdx]->writeFromBuffer(recBuf, 0, numWriteSamples);
                        }
                        if (writeOk) {
                            blockCaptured = std::max(blockCaptured, numWriteSamples);
                            // F57 s2: remember how loud the take got (no allocation:
                            // getMagnitude reads the pointers recBuf already holds).
                            float blockPeak = 0.0f;
                            for (int c = 0; c < recChannels; ++c) blockPeak = std::max(blockPeak, recBuf.getMagnitude(c, 0, numWriteSamples));
                            if (recTrack.peak && blockPeak > recTrack.peak->load(std::memory_order_relaxed)) {
                                recTrack.peak->store(blockPeak, std::memory_order_relaxed);
                            }
                        } else {
                            mDropoutCount.fetch_add(1, std::memory_order_relaxed);

                            // R25 s2 rule 3, and this was the worst of the pair: it
                            // fired exactly when the machine was already glitching,
                            // and a synchronous flushed disk write made the dropout
                            // it was reporting worse. Now it costs a ring slot.
                            postRecordLog(AudioEngineLogKind::RecordDropout, recTrack.trackId,
                                          passIdx, static_cast<size_t>(readyWriters));
                        }
                    }
                }
            }
            if (blockCaptured > 0) {
                mCapturedSamplesThisTake.fetch_add(blockCaptured, std::memory_order_relaxed);
            }
        }
    }
}

int AudioEngine::recordChannelPointers(const juce::AudioBuffer<float>& inputBuffer, int inputChan,
                                       int channelCount, int startSample, const float* out[2]) {
    // A take whose input vanished still writes, but silence: the file keeps its
    // timing and the loss shows as a flat line, never as the wrong input.
    static const float zeroBuf[8192] = { 0.0f };
    const int total = inputBuffer.getNumChannels();
    const int wanted = std::clamp(channelCount, 1, 2);
    for (int c = 0; c < wanted; ++c) {
        const int ch = inputChan + c;
        out[c] = (inputChan >= 0 && ch < total) ? inputBuffer.getReadPointer(ch) + startSample : zeroBuf;
    }
    return wanted;
}

void AudioEngine::accumulateInputMonitor(juce::AudioBuffer<float>& trackBuffer, const juce::AudioBuffer<float>& inputBuffer, int configuredInputChannel, int channelCount, int numSamples) {
    int totalChans = inputBuffer.getNumChannels();
    if (totalChans <= 0) return;
    int inputChan = resolveInputChannel(configuredInputChannel, totalChans);
    if (inputChan < 0 || inputChan >= totalChans) return;
    // Mono feeds both speakers; a stereo pair keeps its left and right apart,
    // so a stereo keyboard monitors as stereo rather than folded to the middle.
    const bool stereo = channelCount == 2 && inputChan + 1 < totalChans;
    int numChans = std::min(2, trackBuffer.getNumChannels());
    for (int c = 0; c < numChans; ++c) {
        const float* inputData = inputBuffer.getReadPointer(stereo ? inputChan + c : inputChan);
        float* destData = trackBuffer.getWritePointer(c);
        for (int s = 0; s < numSamples; ++s) {
            destData[s] += inputData[s];
        }
    }
}

void AudioEngine::updateTrackPeakMeter(const juce::AudioBuffer<float>& trackBuffer, int meterIdx, int numSamples) {
    float trackPeak = 0.0f;
    int numChans = std::min(2, trackBuffer.getNumChannels());
    for (int c = 0; c < numChans; ++c) {
        float chPeak = trackBuffer.getMagnitude(c, 0, numSamples);
        if (chPeak > trackPeak) trackPeak = chPeak;
    }
    float curPeak = mInputPeaks[meterIdx].load(std::memory_order_relaxed);
    float newPeak = std::max(trackPeak, curPeak * 0.82f);
    mInputPeaks[meterIdx].store(newPeak, std::memory_order_relaxed);
}

void AudioEngine::renderSingleTrack(const ProcessedTrackInfo& track, const ProcessedTrackListState& tracksState, const juce::AudioBuffer<float>& inputBuffer, juce::AudioBuffer<float>& outputBuffer, double startBeat, int numSamples, juce::AudioBuffer<float>& trackBuffer, bool anySoloed) {
    trackBuffer.clear(0, numSamples);
    
    int meterIdx = track.meterIndex;
    if (meterIdx < 0 || meterIdx >= kMaxTracks) return;
    auto& trackDsp = mTrackDsp[meterIdx];

    // F68: this function only RENDERS the strip (instrument/audio, effects, meter,
    // sidechain feed). Where the strip goes -- master, bus, sends -- and at what level
    // is decided once, in AudioEngineFader.cpp.
    juce::ignoreUnused(outputBuffer, anySoloed);
    bool hasHostedInstrument = false;
    juce::AudioPluginInstance* instrumentInstance = nullptr;
    int instrumentPluginIdx = -1;
    for (int p = 0; p < trackDsp.numHostedPlugins; ++p) {
        if (trackDsp.hostedPlugins[p].isInstrument && trackDsp.hostedPlugins[p].instance != nullptr) {
            if (!trackDsp.hostedPlugins[p].isFailed.load()) {
                hasHostedInstrument = true;
                instrumentInstance = trackDsp.hostedPlugins[p].instance;
                instrumentPluginIdx = p;
            }
            break;
        }
    }

    if (track.type == TrackType::Audio) {
        if (isPlaying()) {
            renderTrackAudioRegions(trackBuffer, track.id, startBeat, numSamples);
        }
        // F57 s1: armed is "will record"; monitorInput is "is heard". They were
        // one switch before, so arming a track always opened the speakers to it.
        if (track.isArmed && track.monitorInput && inputBuffer.getNumChannels() > 0) {
            accumulateInputMonitor(trackBuffer, inputBuffer, track.inputChannel, track.inputChannelCount, numSamples);
        }
    } else if (track.type == TrackType::Midi || track.type == TrackType::Drummer) {
        if (!hasHostedInstrument) {
            for (auto& voice : mVoices) {
                if (!track.ownsHostedInstrument && voice.pitch >= 0 && voice.envelopeState != 0 && voice.trackIndex.load(std::memory_order_relaxed) == track.meterIndex) {
                    voice.render(trackBuffer, numSamples);
                }
            }
            // F64: the patch's level trim, before the track's effects hear it.
            if (track.patchTrimGain != 1.0f) trackBuffer.applyGain(0, numSamples, track.patchTrimGain);
        } else {
            mTrackMidiBuffer.clear();
            if (mSendAllNotesOff.load(std::memory_order_relaxed)) {
                mTrackMidiBuffer.addEvent(juce::MidiMessage::controllerEvent(1, 120, 0), 0);
                mTrackMidiBuffer.addEvent(juce::MidiMessage::controllerEvent(1, 123, 0), 0);
            }
            double endBeat = mTimeConverter.audioView().advanceBeats(startBeat, numSamples); // R20 s1: follow the tempo map
            
            const auto* midiState = mMidiSnapshotHandler.get();
            if (isPlaying() && midiState != nullptr && mCursors != nullptr) {
                double sr = getSampleRate();
                const std::vector<EngineMidiNote>* noteList = nullptr;
                for (const auto& trackMidi : midiState->tracks) {
                    if (trackMidi.trackId == track.id) {
                        noteList = &trackMidi.notes;
                        break;
                    }
                }
                if (noteList != nullptr && !noteList->empty() && meterIdx >= 0 && meterIdx < kMaxTracks) {
                    auto& cursor = mCursors->pluginPlayCursors[meterIdx];
                    int listSize = static_cast<int>(noteList->size());

                    if (cursor.nextNoteIndex == -1) {
                        auto it = std::lower_bound(noteList->begin(), noteList->end(), startBeat, [](const EngineMidiNote& note, double beat) {
                            return note.startBeat < beat;
                        });
                        cursor.nextNoteIndex = static_cast<int>(std::distance(noteList->begin(), it));
                        cursor.nextNoteOffSearchIndex = 0;
                    }
                    cursor.nextNoteIndex = std::clamp(cursor.nextNoteIndex, 0, listSize);
                    cursor.nextNoteOffSearchIndex = std::clamp(cursor.nextNoteOffSearchIndex, 0, listSize);

                    while (cursor.nextNoteOffSearchIndex < cursor.nextNoteIndex && 
                           cursor.nextNoteOffSearchIndex < listSize &&
                           (*noteList)[cursor.nextNoteOffSearchIndex].endBeat < startBeat) {
                        cursor.nextNoteOffSearchIndex++;
                    }

                    int idx = cursor.nextNoteIndex;
                    while (idx < listSize) {
                        const auto& note = (*noteList)[idx];
                        if (note.startBeat >= endBeat) {
                            break;
                        }
                        if (note.startBeat >= startBeat && note.startBeat < endBeat) {
                            int offset = static_cast<int>(mTimeConverter.audioView().beatsToSecondsSpan(startBeat, note.startBeat) * sr);
                            int effectivePitch = std::clamp(note.pitch + (note.projectTransposeApplied ? 0 : mProjectTranspose.load(std::memory_order_relaxed)), 0, 127);
                            mTrackMidiBuffer.addEvent(juce::MidiMessage::noteOn(1, effectivePitch, note.velocity), std::clamp(offset, 0, numSamples - 1));
                        }
                        idx++;
                    }
                    cursor.nextNoteIndex = idx;

                    int safeMax = std::min(cursor.nextNoteIndex, listSize);
                    int newSearchStart = cursor.nextNoteOffSearchIndex;
                    for (int i = cursor.nextNoteOffSearchIndex; i < safeMax; ++i) {
                        const auto& note = (*noteList)[i];
                        if (note.endBeat >= startBeat && note.endBeat < endBeat) {
                            int offset = static_cast<int>(mTimeConverter.audioView().beatsToSecondsSpan(startBeat, note.endBeat) * sr);
                            int effectivePitch = std::clamp(note.pitch + (note.projectTransposeApplied ? 0 : mProjectTranspose.load(std::memory_order_relaxed)), 0, 127);
                            mTrackMidiBuffer.addEvent(juce::MidiMessage::noteOff(1, effectivePitch), std::clamp(offset, 0, numSamples - 1));
                            if (i == newSearchStart) {
                                newSearchStart = i + 1;
                            }
                        }
                    }
                    cursor.nextNoteOffSearchIndex = newSearchStart;
                }

                // Feed controller events to plugin MIDI buffer
                const std::vector<EngineMidiControllerEvent>* ctrlList = nullptr;
                for (const auto& trackMidi : midiState->tracks) {
                    if (trackMidi.trackId == track.id) {
                        ctrlList = &trackMidi.controllerEvents;
                        break;
                    }
                }
                if (ctrlList != nullptr && !ctrlList->empty() && meterIdx >= 0 && meterIdx < kMaxTracks) {
                    auto& cursor = mCursors->pluginPlayCursors[meterIdx];
                    int listSize = static_cast<int>(ctrlList->size());
                    
                    if (cursor.nextControllerIndex == -1) {
                        auto it = std::lower_bound(ctrlList->begin(), ctrlList->end(), startBeat, [](const EngineMidiControllerEvent& evt, double beat) {
                            return evt.beat < beat;
                        });
                        cursor.nextControllerIndex = static_cast<int>(std::distance(ctrlList->begin(), it));
                    }
                    cursor.nextControllerIndex = std::clamp(cursor.nextControllerIndex, 0, listSize);
                    
                    int idx = cursor.nextControllerIndex;
                    while (idx < listSize) {
                        const auto& evt = (*ctrlList)[idx];
                        if (evt.beat >= endBeat) break;
                        if (evt.beat >= startBeat && evt.beat < endBeat) {
                            int offset = static_cast<int>(mTimeConverter.audioView().beatsToSecondsSpan(startBeat, evt.beat) * sr);
                            int clampedOffset = std::clamp(offset, 0, numSamples - 1);
                            if (evt.type == 0) {
                                mTrackMidiBuffer.addEvent(juce::MidiMessage::controllerEvent(1, evt.num, static_cast<int>(evt.value)), clampedOffset);
                            } else if (evt.type == 1) {
                                int pbVal = static_cast<int>(std::round(8192.0f + evt.value * 8192.0f));
                                pbVal = std::clamp(pbVal, 0, 16383);
                                mTrackMidiBuffer.addEvent(juce::MidiMessage::pitchWheel(1, pbVal), clampedOffset);
                            }
                        }
                        idx++;
                    }
                    cursor.nextControllerIndex = idx;
                }
            }
            if (track.isArmed) {
                for (const auto metadata : mIncomingMidiBuffer) {
                    auto msg = metadata.getMessage();
                    int sourceDevice = -1, sourceChannel = 1;
                    midiSourceForRoute(msg.getChannel(), sourceDevice, sourceChannel);
                    if (midiTrackListens(track.inputChannel, track.midiChannel, sourceDevice, sourceChannel)) {
                        // The plugin gets the channel the player sent, not the route
                        // number -- a multi-timbral instrument sorts parts by it.
                        msg.setChannel(sourceChannel);
                        mTrackMidiBuffer.addEvent(msg, metadata.samplePosition);
                    }
                }
            }
        }
    }

    if (track.meterIndex >= 0 && track.meterIndex < kMaxTracks) {
        bool isPlaying = mIsPlaying.load(std::memory_order_relaxed);
        bool isTailSilent = (!isPlaying && mStoppedSamplesCounter > 441000);
        if (!isTailSilent || track.isArmed) {
            applyTrackDsp(mTrackDsp[track.meterIndex], track, trackBuffer, numSamples, startBeat, mTrackMidiBuffer);
        }
        // R25 s2 rules 1 and 2: the meter index is already in hand, and the
        // published integers cost an array read. The id-taking version walked a
        // std::map and a std::vector that the message thread mutates.
        int pdcDelay = getTrackPdcDelaySamplesForMeter(track.meterIndex);
        if (pdcDelay > 0) {
            // R25 s3 rule 2: the line was prepared in prepareToPlay, from the graph
            // maximum as it stood then. Adding a high-latency plugin mid-playback can
            // still ask for more than that, and the answer is to use the delay we have
            // and say so once -- not to grow a vector underneath the audio thread.
            auto& line = mTrackPdcDelayLines[track.meterIndex];
            const int capacity = static_cast<int>(line.capacity());
            int appliedDelay = pdcDelay;
            if (capacity <= 1) {
                appliedDelay = 0;
            } else if (appliedDelay >= capacity) {
                appliedDelay = capacity - 1;
            }
            if (appliedDelay != pdcDelay
                && mPdcClampReported[track.meterIndex].exchange(pdcDelay, std::memory_order_relaxed) != pdcDelay) {
                postRecordLog(AudioEngineLogKind::PdcDelayClamped, track.id, 0, 0, pdcDelay, appliedDelay);
            }
            mTrackPdcDelayLines[track.meterIndex].process(trackBuffer, numSamples, appliedDelay);
        }
        updateTrackPeakMeter(trackBuffer, track.meterIndex, numSamples);
        // R25 s3 rule 2: this buffer is sized once, in prepareToPlay, for the widest
        // output and the longest block the device declared. `setSize` here was a
        // heap allocation on the callback the first time any track played, and again
        // on any block longer than the last one.
        auto& scBuf = mTrackSidechainBuffers[track.meterIndex];
        const int channelsToFeed = std::min(trackBuffer.getNumChannels(), scBuf.getNumChannels());
        if (scBuf.getNumSamples() < numSamples) {
            // A block longer than prepareToPlay was told about. Feeding a short
            // sidechain would duck against stale audio, so the feed is skipped and
            // named rather than silently wrong.
            if (mSidechainOverrunReported[track.meterIndex].exchange(numSamples, std::memory_order_relaxed) != numSamples) {
                postRecordLog(AudioEngineLogKind::SidechainBlockTooLarge, track.id, 0, 0,
                              numSamples, scBuf.getNumSamples());
            }
        } else {
            for (int ch = 0; ch < channelsToFeed; ++ch) {
                scBuf.copyFrom(ch, 0, trackBuffer, ch, 0, numSamples);
            }
        }
    }
}

void AudioEngine::processBlock(const juce::AudioBuffer<float>& inputBuffer, juce::AudioBuffer<float>& outputBuffer, juce::MidiBuffer& midiMessages) {
    const int64_t timingStart = CallbackTiming::now(); // F73: before anything else the block does
    double startMs = juce::Time::getMillisecondCounterHiRes();
    ScopedRealTimeTripwire tripwire;
    // R25 s2 rule 5: take the published tempo table once, here. Everything
    // below reads that one table, so the tempo cannot change underneath the
    // block -- and nothing on this path takes the TimeConverter lock again.
    mTimeConverter.adoptTempoForBlock();
    juce::ScopedNoDenormals nd;
    mLastProcessBlockTime.store(juce::Time::getMillisecondCounter(), std::memory_order_relaxed);
    
    mProcessBlockCount.fetch_add(1, std::memory_order_release);

    if (mMidiRecordingFlushRequested.load(std::memory_order_acquire)) {
        flushActiveMidiNotes();
        mMidiRecordingFlushRequested.store(false, std::memory_order_release);
    }

    if (auto* mm = juce::MessageManager::getInstanceWithoutCreating()) {
        if (mIsOffline || mm->isThisTheMessageThread()) {
            updatePluginAutomationParametersMessageThread(mPlayheadBeats.load(std::memory_order_relaxed));
        }
    }

    int totalSamples = outputBuffer.getNumSamples();
    int prepBlockSize = mBlockSize.load(std::memory_order_relaxed);
    if (prepBlockSize <= 0) prepBlockSize = 512; // fallback

    if (totalSamples <= prepBlockSize) {
        processBlockInternal(inputBuffer, outputBuffer, midiMessages);
    } else {
        int numInputChannels = inputBuffer.getNumChannels();
        int numOutputChannels = outputBuffer.getNumChannels();
        
        int samplesProcessed = 0;
        while (samplesProcessed < totalSamples) {
            int sliceSamples = std::min(prepBlockSize, totalSamples - samplesProcessed);
            // Why: 31 is the upper bound on physical channel arrays in Tocco's fixed-size DSP matrices.
            // Exceeding 31 channels indicates an invalid bus configuration rather than a dynamic resize requirement.
            int inputChans = std::min(numInputChannels, 31);
            juce::AudioBuffer<float> inputSlice;
            if (inputChans > 0 && inputBuffer.getArrayOfReadPointers() != nullptr) {
                inputSlice.setDataToReferTo(const_cast<float**>(inputBuffer.getArrayOfReadPointers()), inputChans, samplesProcessed, sliceSamples);
            }
            // Why: Clamped to 31 matching inputChans to enforce hardware/DSP channel matrix bounds and prevent buffer overflow.
            int outputChans = std::min(numOutputChannels, 31);
            juce::AudioBuffer<float> outputSlice;
            if (outputChans > 0 && outputBuffer.getArrayOfWritePointers() != nullptr) {
                outputSlice.setDataToReferTo(outputBuffer.getArrayOfWritePointers(), outputChans, samplesProcessed, sliceSamples);
            }
            
            mSliceMidiBuffer.clear();
            mSliceMidiBuffer.addEvents(midiMessages, samplesProcessed, sliceSamples, -samplesProcessed);
            
            processBlockInternal(inputSlice, outputSlice, mSliceMidiBuffer);
            
            samplesProcessed += sliceSamples;
        }
    }

    double endMs = juce::Time::getMillisecondCounterHiRes();
    double timeSpent = (endMs - startMs) * 0.001;
    double sr = mSampleRate.load(std::memory_order_relaxed);
    if (sr > 0.0) {
        double blockDuration = static_cast<double>(totalSamples) / sr;
        if (blockDuration > 0.0) {
            double usage = timeSpent / blockDuration;
            double currentLoad = mCpuLoad.load(std::memory_order_relaxed);
            mCpuLoad.store(currentLoad * 0.9 + usage * 0.1, std::memory_order_relaxed);
        }
    }
    // F73: only the device's blocks are timed; an export runs as fast as it can and is never "late".
    if (!mIsOffline) mCallbackTiming.recordBlock(timingStart, totalSamples, sr);
}

void AudioEngine::processBlockInternal(const juce::AudioBuffer<float>& inputBuffer, juce::AudioBuffer<float>& outputBuffer, juce::MidiBuffer& midiMessages) {
    double latchedBpm = mPendingBpm.load(std::memory_order_relaxed);
    double latchedSampleRate = mPendingSampleRate.load(std::memory_order_relaxed);
    mTimeConverter.setBpm(latchedBpm);
    mTimeConverter.setSampleRate(latchedSampleRate);
    mSampleRate.store(latchedSampleRate, std::memory_order_relaxed);

    int numSamples = outputBuffer.getNumSamples();
    
    if (mClearVoicesRequested.exchange(false, std::memory_order_acq_rel)) {
        clearVoicesInternal();
        // F67: Stop / New / Open. The voices are already cut; the live arpeggios also
        // forget every held key and latch, so no chord picks up again on its own.
        silenceLiveArpeggios(nullptr, true);
    }
    
    mIncomingMidiBuffer.clear();
    mIncomingMidiBuffer.addEvents(midiMessages, 0, numSamples, 0);

    // F57 s1: every block, playing or stopped. Levels, the tuner and the
    // device's input count used to be read only while playing -- but people
    // check levels and tune with the transport stopped, and a stereo pair on
    // inputs 3 + 4 was refused until Play had been pressed once.
    observeInputs(inputBuffer, numSamples);

    processRetireOverflow();
    processPluginActions();

    auto calib = mCalibState.load(std::memory_order_acquire);
    if (calib != CalibState::Idle) {
        processCalibration(inputBuffer, outputBuffer, numSamples, calib);
        return;
    }
    
    const auto* tracksState = mTrackSnapshotHandler.updateAndGet();
    const auto* midiState = mMidiSnapshotHandler.updateAndGet();
    if (mReleaseLiveArpsRequested.exchange(false, std::memory_order_acq_rel)) {
        silenceLiveArpeggios(tracksState, true);   // F67: a MIDI device went away
    }
    const auto* audioState = mAudioSnapshotHandler.updateAndGet();
    const auto* recState = mRecordSnapshotHandler.updateAndGet();
    mReferenceSnapshotHandler.updateAndGet();  // R25 s3 rule 2: adopted here, read in renderReferenceTrack
    juce::ignoreUnused(audioState, recState);

    if (mIsRecording.load(std::memory_order_relaxed)) {
        processAudioRecording(inputBuffer, numSamples);
    }

    if (mAudioRecordingFlushRequested.load(std::memory_order_acquire)) {
        mAudioRecordingFlushRequested.store(false, std::memory_order_release);
    }

    uint64_t currentGen = midiState != nullptr ? midiState->generation : 0;
    if (currentGen != mLastMidiGeneration) {
        mLastMidiGeneration = currentGen;
        if (mCursors != nullptr) {
            for (int i = 0; i < kMaxTracks; ++i) {
                mCursors->synthPlayCursors[i].nextNoteIndex = -1;
                mCursors->synthPlayCursors[i].nextNoteOffSearchIndex = 0;
                mCursors->synthPlayCursors[i].nextControllerIndex = -1;
                mCursors->pluginPlayCursors[i].nextNoteIndex = -1;
                mCursors->pluginPlayCursors[i].nextNoteOffSearchIndex = 0;
                mCursors->pluginPlayCursors[i].nextControllerIndex = -1;
                mCursors->trackAutomationCursors[i].numCursors = 0;
            }
        }
    }

    bool isPlaying = mIsPlaying.load(std::memory_order_relaxed);
    if (isPlaying) {
        mStoppedSamplesCounter = 0;
    } else {
        mStoppedSamplesCounter += numSamples;
    }

    outputBuffer.clear();

    if (!isPlaying) {
        const double stoppedBeat = mPlayheadBeats.load(std::memory_order_relaxed);
        if (tracksState != nullptr) {
            processLiveMidi(midiMessages, *tracksState);
            processMidiInputQueue(*tracksState);
            // F67: stopped, a live arpeggio keeps its own clock at the tempo where the song stands.
            const double here = mPlayheadBeats.load(std::memory_order_relaxed);
            const double blockBeats = mTimeConverter.audioView().advanceBeats(here, numSamples) - here;
            runLiveArpeggios(midiMessages, *tracksState, 0.0, blockBeats, numSamples, false);
        }

        mLastEndBeat = -1.0;
        for (int idx = 0; idx < kMaxTracks; ++idx) {
            float peak = mInputPeaks[idx].load(std::memory_order_relaxed);
            mInputPeaks[idx].store(peak * 0.82f, std::memory_order_relaxed);
        }
        
        if (tracksState != nullptr) {
            renderAndMixTracks(*tracksState, inputBuffer, outputBuffer, stoppedBeat, numSamples);
        }
        
        // F33c s1 rule 7: the master chain runs here too, so live monitoring
        // hears the limiter Sowily put on his mix instead of only playback.
        applyMasterMonitorStage(outputBuffer, numSamples, stoppedBeat);
        
        // Same finishing pass as the normal path below — one copy, so the
        // stopped-transport case can never drift from the playing case again.
        finishMasterOutput(outputBuffer, numSamples);
        return;
    }

    double startBeat = mPlayheadBeats.load(std::memory_order_relaxed);
    
    // Check cycle wrap
    bool cycleEnabled = mCycleEnabled.load(std::memory_order_relaxed);
    double cycleStart = mCycleStartBeat.load(std::memory_order_relaxed);
    double cycleEnd = mCycleEndBeat.load(std::memory_order_relaxed);

    if (cycleEnabled && (cycleEnd - cycleStart) >= 0.25) {
        // Enable-past-end check: if playhead is at or past cycleEnd, jump back to cycleStart
        if (startBeat >= cycleEnd) {
            mPlayheadBeats.store(cycleStart, std::memory_order_relaxed);
            mTransportSeconds.store(mTimeConverter.audioView().beatsToSeconds(cycleStart), std::memory_order_relaxed);
            startBeat = cycleStart;
            mLastEndBeat = cycleStart;
            clearVoicesInternal();
            if (mCursors != nullptr) {
                for (int i = 0; i < kMaxTracks; ++i) {
                    mCursors->synthPlayCursors[i].nextNoteIndex = -1;
                    mCursors->synthPlayCursors[i].nextNoteOffSearchIndex = 0;
                    mCursors->synthPlayCursors[i].nextControllerIndex = -1;
                    mCursors->pluginPlayCursors[i].nextNoteIndex = -1;
                    mCursors->pluginPlayCursors[i].nextNoteOffSearchIndex = 0;
                    mCursors->pluginPlayCursors[i].nextControllerIndex = -1;
                    mCursors->trackAutomationCursors[i].numCursors = 0;
                }
            }
        }

        // R20 s1: the block length in beats depends on where the playhead is.
        double blockBeats = mTimeConverter.audioView().advanceBeats(startBeat, numSamples) - startBeat;
        // Why: Split block only when startBeat + blockBeats strictly exceeds cycleEnd
        if (startBeat + blockBeats > cycleEnd) {
            int samplesBeforeWrap = std::clamp(static_cast<int>(mTimeConverter.audioView().beatsToSamples(cycleEnd - startBeat)), 0, numSamples);

            // Guard against degenerate wrap to prevent zero-sample split infinite recursion loop
            if (samplesBeforeWrap >= numSamples) {
                samplesBeforeWrap = numSamples - 1;
            }

            int samplesAfterWrap = numSamples - samplesBeforeWrap;

            if (samplesBeforeWrap > 0) {
                juce::AudioBuffer<float> subInBefore;
                if (inputBuffer.getNumChannels() > 0 && inputBuffer.getArrayOfReadPointers() != nullptr) {
                    subInBefore.setDataToReferTo(const_cast<float**>(inputBuffer.getArrayOfReadPointers()), inputBuffer.getNumChannels(), 0, samplesBeforeWrap);
                }
                juce::AudioBuffer<float> subOutBefore;
                if (outputBuffer.getNumChannels() > 0 && outputBuffer.getArrayOfWritePointers() != nullptr) {
                    subOutBefore.setDataToReferTo(outputBuffer.getArrayOfWritePointers(), outputBuffer.getNumChannels(), 0, samplesBeforeWrap);
                }
                mCycleSubMidiBefore.clear();
                mCycleSubMidiBefore.addEvents(midiMessages, 0, samplesBeforeWrap, 0);

                processBlockInternal(subInBefore, subOutBefore, mCycleSubMidiBefore);
            }

            // Perform transport wrap to cycleStart
            mPlayheadBeats.store(cycleStart, std::memory_order_relaxed);
            mTransportSeconds.store(mTimeConverter.audioView().beatsToSeconds(cycleStart), std::memory_order_relaxed);
            mLastEndBeat = -1.0;

            if (mIsRecording.load(std::memory_order_relaxed)) {
                int prevPass = mCurrentRecordPassIndex.fetch_add(1, std::memory_order_relaxed);
                for (int t = 0; t < kMaxTracks; ++t) {
                    for (int p = 0; p < 128; ++p) {
                        if (mActiveRecordingNotes[t][p].active) {
                            double noteStart = mActiveRecordingNotes[t][p].startBeat;
                            float vel = mActiveRecordingNotes[t][p].velocity;
                            double len = cycleEnd - noteStart;
                            if (len > 0.0) {
                                QueuedRecordedMidiNote qNote;
                                qNote.trackMeterIndex = t;
                                qNote.pitch = p;
                                qNote.startBeat = noteStart;
                                qNote.lengthBeats = len;
                                qNote.velocity = vel;
                                qNote.passIndex = prevPass;
                                mRecordedMidiNotesQueue.push(qNote);
                            }
                            mActiveRecordingNotes[t][p].startBeat = cycleStart;
                        }
                    }
                }
            }

            // Turn off sounding notes across loop point to prevent stuck notes
            clearVoicesInternal();
            if (mCursors != nullptr) {
                for (int i = 0; i < kMaxTracks; ++i) {
                    mCursors->synthPlayCursors[i].nextNoteIndex = -1;
                    mCursors->synthPlayCursors[i].nextNoteOffSearchIndex = 0;
                    mCursors->synthPlayCursors[i].nextControllerIndex = -1;
                    mCursors->pluginPlayCursors[i].nextNoteIndex = -1;
                    mCursors->pluginPlayCursors[i].nextNoteOffSearchIndex = 0;
                    mCursors->pluginPlayCursors[i].nextControllerIndex = -1;
                    mCursors->trackAutomationCursors[i].numCursors = 0;
                }
            }

            if (samplesAfterWrap > 0) {
                juce::AudioBuffer<float> subInAfter;
                if (inputBuffer.getNumChannels() > 0 && inputBuffer.getArrayOfReadPointers() != nullptr) {
                    subInAfter.setDataToReferTo(const_cast<float**>(inputBuffer.getArrayOfReadPointers()), inputBuffer.getNumChannels(), samplesBeforeWrap, samplesAfterWrap);
                }
                juce::AudioBuffer<float> subOutAfter;
                if (outputBuffer.getNumChannels() > 0 && outputBuffer.getArrayOfWritePointers() != nullptr) {
                    subOutAfter.setDataToReferTo(outputBuffer.getArrayOfWritePointers(), outputBuffer.getNumChannels(), samplesBeforeWrap, samplesAfterWrap);
                }
                mCycleSubMidiAfter.clear();
                mCycleSubMidiAfter.addEvents(midiMessages, samplesBeforeWrap, samplesAfterWrap, -samplesBeforeWrap);

                processBlockInternal(subInAfter, subOutAfter, mCycleSubMidiAfter);
            }
            return;
        }
    }

    if (tracksState != nullptr) {
        processLiveMidi(midiMessages, *tracksState);
        processMidiInputQueue(*tracksState);
    }

    if (std::abs(startBeat - mLastEndBeat) > 0.0001) {
        clearVoicesInternal();
        if (mCursors != nullptr) {
            for (int i = 0; i < kMaxTracks; ++i) {
                mCursors->synthPlayCursors[i].nextNoteIndex = -1;
                mCursors->synthPlayCursors[i].nextNoteOffSearchIndex = 0;
                mCursors->synthPlayCursors[i].nextControllerIndex = -1;
                mCursors->pluginPlayCursors[i].nextNoteIndex = -1;
                mCursors->pluginPlayCursors[i].nextNoteOffSearchIndex = 0;
                mCursors->pluginPlayCursors[i].nextControllerIndex = -1;
                mCursors->trackAutomationCursors[i].numCursors = 0;
            }
        }
    }
    
    double endBeat = mTimeConverter.audioView().advanceBeats(startBeat, numSamples); // R20 s1: follow the tempo map
    silenceVoicesOfMissingTracks(tracksState);
    if (tracksState != nullptr) {
        runLiveArpeggios(midiMessages, *tracksState, startBeat, endBeat, numSamples, true);   // F67: on the song's grid
    }
    if (midiState != nullptr) {
        processMidiNotes(midiState, startBeat, endBeat, numSamples);
    }
    
    renderTestOscillator(outputBuffer, numSamples);
    decayPeaks(inputBuffer, numSamples);
    if (tracksState != nullptr) {
        renderAndMixTracks(*tracksState, inputBuffer, outputBuffer, startBeat, numSamples);
    }
    mPlayheadBeats.store(endBeat, std::memory_order_relaxed);
    mTransportSeconds.store(mTransportSeconds.load(std::memory_order_relaxed) + numSamples / mTimeConverter.getSampleRate(), std::memory_order_relaxed);
    mLastEndBeat = endBeat;

    applyMasterMonitorStage(outputBuffer, numSamples, startBeat);
    // F68 s1: the click is a monitor, not part of the mix. It joins AFTER the master
    // effects, fader, meters, Dim and Mono, so a master limiter never squashes it, the
    // master fader never turns it down, and the loudness readout never counts it.
    renderMetronomeClick(outputBuffer, numSamples, startBeat, endBeat);
    
    finishMasterOutput(outputBuffer, numSamples);
}

/**
 * The last thing that happens to the master buffer: soft-clip, clip detect,
 * peak metering, and short-term loudness.
 *
 * Why this is a function. Until R23 these forty lines existed TWICE, once in
 * the transport-stopped early-return path and once at the end of the normal
 * path, byte for byte. R23 added the loudness meter to the second copy only,
 * so the mixer's LUFS readout stayed blank unless the transport was rolling —
 * a bug that existed purely because the code was written twice. One copy now,
 * called from both places, so a future addition cannot land on one path and
 * miss the other.
 *
 * Audio thread: allocation-free and lock-free (CONVENTIONS.md §1).
 */
bool AudioEngine::renderReferenceTrack(juce::AudioBuffer<float>& outputBuffer, int numSamples,
                                       double startBeat) noexcept {
    // SAFE ON THE AUDIO THREAD (R25 s3 rule 2): a pointer read of a snapshot the
    // message thread published, with no lock and nothing allocated. Returns false
    // when no reference track is loaded, and leaves the output untouched.
    const auto* reference = mReferenceSnapshotHandler.get();
    if (reference == nullptr) return false;
    const int refLen = reference->buffer.getNumSamples();
    const int refCh = reference->buffer.getNumChannels();
    if (refLen <= 0 || refCh <= 0) return false;

    // THE POSITION COMES FROM THE TRANSPORT, NOT FROM A COUNTER OF ITS OWN.
    //
    // It used to be a free-running counter that advanced by numSamples every
    // block the reference was audible, and reset only when a file was loaded.
    // So the reference was never at the same point in the song as the mix: it
    // started wherever it had got to, ran on while the transport was stopped,
    // and drifted by exactly however long A/B had been switched off. Sowily found
    // this in about a minute -- the whole purpose of an A/B is to hear the SAME
    // BAR two ways, and it could not do that even once.
    //
    // Reading it from startBeat instead makes the reference a function of where
    // the playhead is, so it is aligned by construction, survives a seek, and
    // needs no reset.
    //
    // THE REFERENCE IS INDEXED IN ITS OWN SAMPLE RATE, NOT THE ENGINE'S.
    //
    // Sowily's own material is what found this: his mix and his Mixea master are
    // both 48 kHz while the engine here runs at 44.1 kHz. Indexing a 48 kHz file
    // one sample per 44.1 kHz output sample plays it about 8 % slow -- a
    // semitone and a half flat -- and, worse, puts the read position 8 % adrift,
    // growing with the song: twenty-five seconds out by the five-minute mark. It
    // would have looked aligned in a test written at 44.1 kHz and been wrong on
    // every real file he owns.
    //
    // So: seconds of song time -> the reference's OWN samples for the position,
    // and a per-output-sample step of refRate/engineRate with linear
    // interpolation for the pitch.
    const auto tempo = mTimeConverter.audioView();
    const double seconds = tempo.beatsToSeconds(startBeat);
    const double engineRate = getSampleRate() > 0.0 ? getSampleRate() : 44100.0;
    const double refRate = reference->sampleRate > 0 ? static_cast<double>(reference->sampleRate) : engineRate;
    const double step = refRate / engineRate;

    double readPos = seconds * refRate;
    if (readPos < 0.0) readPos = 0.0;
    readPos = std::fmod(readPos, static_cast<double>(refLen));

    const float refGain = juce::Decibels::decibelsToGain(mReferenceTrackGainDb.load(std::memory_order_relaxed));
    const int numCh = outputBuffer.getNumChannels();

    outputBuffer.clear();
    for (int s = 0; s < numSamples; ++s) {
        const double pos = std::fmod(readPos + step * static_cast<double>(s), static_cast<double>(refLen));
        const int i0 = static_cast<int>(pos);
        const int i1 = (i0 + 1) % refLen;
        const float frac = static_cast<float>(pos - static_cast<double>(i0));
        for (int c = 0; c < numCh; ++c) {
            const int rc = c % refCh;
            const float a = reference->buffer.getSample(rc, i0);
            const float b = reference->buffer.getSample(rc, i1);
            outputBuffer.setSample(c, s, (a + (b - a) * frac) * refGain);
        }
    }
    const int rPosInt = static_cast<int>(readPos);
    // Kept for observability only -- nothing reads it back to decide where to
    // play from any more.
    mReferenceTrackReadPosition.store(static_cast<double>((rPosInt + numSamples) % refLen), std::memory_order_relaxed);
    return true;
}

/**
 * Everything that happens to the summed mix before the finishing pass: the
 * master insert chain, then the reference-track swap or the master fader, then
 * mute, dim and mono.
 *
 * WHY THIS IS A FUNCTION (F33c s1 rule 7). These thirty lines existed twice --
 * once in the transport-stopped path and once in the playing path -- and the
 * playing copy had `processMasterInserts` in front of it while the stopped copy
 * did not. So a limiter on the master was audible during playback and silently
 * absent while Sowily monitored a live input through it. Writing the stage twice
 * is what made that possible; it is written once now, and the two paths differ
 * only in the beat they pass in.
 *
 * Audio thread: dim and mono are monitor-only and are skipped for an offline
 * engine, which is why an export never carries them.
 */
void AudioEngine::applyMasterMonitorStage(juce::AudioBuffer<float>& outputBuffer, int numSamples, double startBeat) {
    processMasterInserts(outputBuffer, numSamples, startBeat);

    // A REFERENCE IS HEARD ONLY WHILE THE TRANSPORT RUNS, like everything else.
    // Without the isPlaying half, loading a reference started it playing out of
    // a stopped transport and there was no way to stop it except toggling A/B --
    // Sowily hit exactly that: "I loaded it and it started playing... how can I
    // stop it, too?". The stopped path calls this function as well (F33c s1
    // rule 7 merged the two), which is why the flag alone was not enough.
    const bool hearingReference = mReferenceTrackActive.load(std::memory_order_relaxed)
                               && mIsPlaying.load(std::memory_order_relaxed);
    if (hearingReference) renderReferenceTrack(outputBuffer, numSamples, startBeat);
    else applyMasterFader(outputBuffer, numSamples, startBeat);

    if (mMasterMuted.load(std::memory_order_relaxed)) outputBuffer.clear();
    // F68 s1: the meters read HERE -- the mix an export contains (or the reference
    // while A/B is on). Dim and Mono below change only what the speakers get.
    measureMasterTap(outputBuffer, numSamples);
    if (mMasterMuted.load(std::memory_order_relaxed)) return;
    if (mMasterDimmed.load(std::memory_order_relaxed) && !mIsOffline)
        outputBuffer.applyGain(juce::Decibels::decibelsToGain(-20.0f));
    if (mMasterMono.load(std::memory_order_relaxed) && !mIsOffline && outputBuffer.getNumChannels() >= 2)
        sumOutputToMono(outputBuffer, numSamples);
}

/**
 * F68 s2: the master fader. Without a master "volume" lane this is the plain fader;
 * with one, the master runs through the SAME fader stage a track does -- the same
 * resolver, the same split ramp -- so a master fade lands where it is drawn.
 * Audio thread: the lanes come from the published master snapshot (no copy).
 */
void AudioEngine::applyMasterFader(juce::AudioBuffer<float>& buffer, int numSamples, double startBeat) {
    const auto* state = mMasterInsertSnapshotHandler.updateAndGet();
    const float faderDb = mMasterVolumeDb.load(std::memory_order_relaxed);
    if (state == nullptr || !hasAutomationLane(state->asTrack.automationLanes, "volume")) {
        buffer.applyGain(0, numSamples, juce::Decibels::decibelsToGain(faderDb));
        return;
    }
    // The fader stage ADDS into its destination; the master works in place, so the
    // summed mix is moved to the scratch track buffer first.
    for (int c = 0; c < buffer.getNumChannels() && c < mTrackBuffer.getNumChannels(); ++c)
        mTrackBuffer.copyFrom(c, 0, buffer, c, 0, numSamples);
    buffer.clear(0, numSamples);
    mixThroughFader(buffer, mTrackBuffer, state->asTrack, FaderTap{0.0f, false}, startBeat, numSamples);
}

/** Both channels become their own average. Kept separate so the stage above
    stays inside the 25-line limit (CONVENTIONS.md 3). */
void AudioEngine::sumOutputToMono(juce::AudioBuffer<float>& outputBuffer, int numSamples) noexcept {
    float* left = outputBuffer.getWritePointer(0);
    float* right = outputBuffer.getWritePointer(1);
    for (int s = 0; s < numSamples; ++s) {
        const float monoVal = 0.5f * (left[s] + right[s]);
        left[s] = monoVal;
        right[s] = monoVal;
    }
}

/** F68 s1: the master meters, loudness and clip light, read at the mix (see
    applyMasterMonitorStage). Before F68 they read the very end of the chain, so
    Dim lowered the "loudness" by 20 dB and the click counted as programme. */
void AudioEngine::measureMasterTap(const juce::AudioBuffer<float>& outputBuffer, int numSamples) noexcept {
    const int numChannels = outputBuffer.getNumChannels();
    for (int chan = 0; chan < numChannels; ++chan)
        if (outputBuffer.getMagnitude(chan, 0, numSamples) >= 0.999f) mMasterClipped.store(true, std::memory_order_relaxed);

    const float masterPeakL = (numChannels > 0) ? outputBuffer.getMagnitude(0, 0, numSamples) : 0.0f;
    const float masterPeakR = (numChannels > 1) ? outputBuffer.getMagnitude(1, 0, numSamples) : masterPeakL;
    const float masterPeak = std::max(masterPeakL, masterPeakR);
    auto decay = [](std::atomic<float>& meter, float peak, float keep) {
        meter.store(std::max(peak, meter.load(std::memory_order_relaxed) * keep), std::memory_order_relaxed);
    };
    decay(mMasterOutputPeak, masterPeak, 0.95f);
    decay(mMasterOutputPeakL, masterPeakL, 0.95f);
    decay(mMasterOutputPeakR, masterPeakR, 0.95f);
    decay(mMasterOutputPeakHoldL, masterPeakL, 0.98f);
    decay(mMasterOutputPeakHoldR, masterPeakR, 0.98f);
    // R23 sitting 1: short-term loudness of the same signal the peak meter reads.
    mMasterLoudness.processBlock(outputBuffer, numSamples);
}

/** The very last step: hold any true over at full scale (the clip light was set at the tap). */
void AudioEngine::finishMasterOutput(juce::AudioBuffer<float>& outputBuffer, int numSamples) noexcept {
    for (int chan = 0; mClampFinalOutput && chan < outputBuffer.getNumChannels(); ++chan) {
        float* channelData = outputBuffer.getWritePointer(chan);
        // Everything within full scale passes untouched; only a true over is held at the
        // ceiling. This used to bend everything past 0.8 through tanh (2026-09-28).
        for (int s = 0; s < numSamples; ++s) channelData[s] = std::clamp(channelData[s], -1.0f, 1.0f);
    }
    mSendAllNotesOff.store(false, std::memory_order_relaxed);
}

void AudioEngine::renderTestOscillator(juce::AudioBuffer<float>& buffer, int numSamples) {
    float freq = mTestOscFrequency.load(std::memory_order_relaxed);
    if (freq <= 0.0f) return;
    double sr = mSampleRate.load(std::memory_order_relaxed);
    float phaseDelta = 2.0f * juce::MathConstants<float>::pi * freq / static_cast<float>(sr);
    int numChannels = buffer.getNumChannels();
    for (int sample = 0; sample < numSamples; ++sample) {
        float value = std::sin(mTestOscPhase) * 0.2f;
        for (int chan = 0; chan < numChannels; ++chan) {
            buffer.setSample(chan, sample, value);
        }
        mTestOscPhase += phaseDelta;
        if (mTestOscPhase >= 2.0f * juce::MathConstants<float>::pi) {
            mTestOscPhase -= 2.0f * juce::MathConstants<float>::pi;
        }
    }
}

void AudioEngine::setTimeSignature(int numerator, int denominator) {
    if (numerator > 0) mTimeSignatureNumerator.store(numerator, std::memory_order_relaxed);
    if (denominator > 0) mTimeSignatureDenominator.store(denominator, std::memory_order_relaxed);
}

void AudioEngine::renderMetronomeClick(juce::AudioBuffer<float>& buffer, int numSamples, double startBeat, double endBeat) {
    // Count-in is a recording interval, not another name for "negative beats".
    // The old test only clicked before beat zero, so recording at bar 20 silently
    // rewound four beats and then appeared to jump into recording with no cue.
    // Keep it on the first pass: a cycle wrap must not replay the count-in.
    bool isCountIn = mIsRecording.load(std::memory_order_relaxed)
                  && mCurrentRecordPassIndex.load(std::memory_order_relaxed) == 0
                  && mCountInEnabled.load(std::memory_order_relaxed)
                  && startBeat < mCountInEndBeat.load(std::memory_order_relaxed);
    if (!mMetronomeEnabled.load(std::memory_order_relaxed) && !isCountIn) return;
    if (numSamples <= 0) return;
    
    // R25 s2: the value, not the event. The event owns a std::string id, and
    // building one here allocated on the audio thread twice a block.
    auto tsEvt = mTimeConverter.audioView().timeSignatureValueAtBeat(startBeat);
    int num = tsEvt.numerator;
    int den = tsEvt.denominator;
    double measureBeats = calculateBeatsPerMeasure(num, den);

    double candidateBeat = std::ceil(startBeat);
    if (std::abs(startBeat - std::round(startBeat)) < 1e-4) {
        candidateBeat = std::round(startBeat);
    }
    double nextBeat = candidateBeat;
    // Only suppress candidateBeat if the immediately preceding block was contiguous and already covered/clicked candidateBeat
    if (mLastEndBeat >= 0.0 && std::abs(mLastEndBeat - startBeat) < 1e-4 && mLastEndBeat >= candidateBeat - 1e-4) {
        nextBeat = std::floor(startBeat) + 1.0;
    }

    if (startBeat <= nextBeat && endBeat > nextBeat) {
        mMetronomeClickOffset = std::clamp(static_cast<int>(mTimeConverter.audioView().beatsToSecondsSpan(startBeat, nextBeat) * getSampleRate()), 0, std::max(0, numSamples - 1));
        mMetronomeClickActive = true;
        mMetronomeClickSampleCount = 0;
        
        auto activeTsEvt = mTimeConverter.audioView().timeSignatureValueAtBeat(nextBeat);
        double activeMeasureBeats = calculateBeatsPerMeasure(activeTsEvt.numerator, activeTsEvt.denominator);
        double relBeat = nextBeat - activeTsEvt.startBeat;
        double rem = std::fmod(relBeat, activeMeasureBeats);
        bool isDownbeat = (std::abs(rem) < 1e-4) || (std::abs(rem - activeMeasureBeats) < 1e-4);
        mMetronomeClickPitch = isDownbeat ? 1200.0f : 800.0f;
    }
    
    if (mMetronomeClickActive) {
        int startS = mMetronomeClickOffset;
        mMetronomeClickOffset = 0;
        
        bool isHigh = (mMetronomeClickPitch.load(std::memory_order_relaxed) > 1000.0f);
        const auto& srcClickBuf = isHigh ? mHighClickBuffer : mLowClickBuffer;
        int clickLength = srcClickBuf.getNumSamples();
        
        if (clickLength > 0 && srcClickBuf.getNumChannels() > 0) {
            for (int s = startS; s < numSamples; ++s) {
                if (mMetronomeClickSampleCount >= clickLength) {
                    mMetronomeClickActive = false;
                    break;
                }
                
                int clickIdx = mMetronomeClickSampleCount;
                int channelsToCopy = std::min(buffer.getNumChannels(), srcClickBuf.getNumChannels());
                for (int c = 0; c < channelsToCopy; ++c) {
                    buffer.addSample(c, s, srcClickBuf.getSample(c, clickIdx));
                }
                
                mMetronomeClickSampleCount++;
            }
        }
    }
}

void AudioEngine::updateMidiNotes(const std::vector<EngineMidiNote>& notes, const std::vector<EngineMidiControllerEvent>& controllers) {
    auto* newState = new EngineMidiState();
    newState->notes = notes;
    newState->generation = ++mMidiGeneration;
    
    std::map<std::string, std::vector<EngineMidiNote>> groups;
    for (const auto& note : notes) {
        groups[note.trackId].push_back(note);
    }
    
    std::map<std::string, std::vector<EngineMidiControllerEvent>> ctrlGroups;
    for (const auto& ctrl : controllers) {
        ctrlGroups[ctrl.trackId].push_back(ctrl);
    }
    
    std::vector<std::string> trackIds;
    auto addTrackId = [&](const std::string& id) {
        if (std::find(trackIds.begin(), trackIds.end(), id) == trackIds.end()) {
            trackIds.push_back(id);
        }
    };
    for (const auto& pair : groups) addTrackId(pair.first);
    for (const auto& pair : ctrlGroups) addTrackId(pair.first);
    
    for (const auto& tid : trackIds) {
        auto notesVec = groups[tid];
        std::sort(notesVec.begin(), notesVec.end(), [](const EngineMidiNote& a, const EngineMidiNote& b) {
            if (a.startBeat != b.startBeat) return a.startBeat < b.startBeat;
            return a.endBeat < b.endBeat;
        });
        
        auto ctrlsVec = ctrlGroups[tid];
        std::stable_sort(ctrlsVec.begin(), ctrlsVec.end(), [](const EngineMidiControllerEvent& a, const EngineMidiControllerEvent& b) {
            return a.beat < b.beat;
        });
        
        std::vector<NativeMidiEvent> nativeEvents;
        nativeEvents.reserve(notesVec.size() * 2 + ctrlsVec.size());
        for (size_t i = 0; i < ctrlsVec.size(); ++i)
            nativeEvents.push_back({ctrlsVec[i].beat, NativeMidiEvent::Kind::Controller, i});
        for (size_t i = 0; i < notesVec.size(); ++i) {
            nativeEvents.push_back({notesVec[i].startBeat, NativeMidiEvent::Kind::NoteOn, i});
            nativeEvents.push_back({notesVec[i].endBeat, NativeMidiEvent::Kind::NoteOff, i});
        }
        std::stable_sort(nativeEvents.begin(), nativeEvents.end(), [](const auto& a, const auto& b) {
            if (a.beat != b.beat) return a.beat < b.beat;
            return a.kind < b.kind;
        });
        newState->tracks.push_back({ tid, std::move(notesVec), std::move(ctrlsVec), std::move(nativeEvents) });
    }
    
    mMidiSnapshotHandler.publish(newState);
}

void AudioEngine::clearVoices() {
    mClearVoicesRequested.store(true, std::memory_order_release);
}

void AudioEngine::clearVoicesInternal() {
    double sr = mSampleRate.load(std::memory_order_relaxed);
    if (sr <= 0.0) sr = 44100.0;
    float fastRelease = 0.005f; // 5 ms fade-out to prevent clicks
    for (auto& voice : mVoices) {
        voice.sustainHeld = false;
        if (voice.pitch >= 0 && voice.envelopeState != 0) {
            voice.stop(sr, fastRelease, 0);
            voice.envelopeState = 4; // Force Release state immediately
            voice.stopSampleOffset = -1;
        }
    }
    for (int i = 0; i < kMaxTracks; ++i) {
        mTrackPitchBend[i] = 0.0f;
        mTrackSustainPedal[i] = false;
    }
    // F67: the arpeggios' notes were among the voices just cut; their phrases restart.
    if (mLiveArps) for (auto& arp : *mLiveArps) arp.voicesCut();
    mSendAllNotesOff.store(true, std::memory_order_relaxed);
}

bool AudioEngine::trackHasHostedInstrument(int meterIndex) const {
    if (meterIndex >= 0 && meterIndex < kMaxTracks) {
        const auto& trackDsp = mTrackDsp[meterIndex];
        for (int p = 0; p < trackDsp.numHostedPlugins; ++p) {
            if (trackDsp.hostedPlugins[p].isInstrument && trackDsp.hostedPlugins[p].instance != nullptr) {
                return true;
            }
        }
    }
    return false;
}

/** F73: silences every voice whose track is no longer in the song, and lets go of its
    instrument. Inputs: this block's track list (null = no tracks). Side effects: those
    voices stop at once. Audio thread; no lock, no allocation.
    WHY. A voice renders only when its own track is processed (renderTrackSynth). A note
    still sounding when its song closed -- held, or in its release -- belongs to a track
    that is gone, so it was never rendered again: it never fell silent and kept its
    instrument's recordings alive (~575 MiB after closing the 64-track qualification song,
    with 0 instruments loaded). Had a new track taken its strip, it would have sounded there. */
void AudioEngine::silenceVoicesOfMissingTracks(const ProcessedTrackListState* tracksState) {
    std::bitset<kMaxTracks> present;
    if (tracksState != nullptr)
        for (const auto& track : tracksState->tracks)
            if (track.meterIndex >= 0 && track.meterIndex < kMaxTracks) present.set(static_cast<size_t>(track.meterIndex));
    for (auto& voice : mVoices) {
        if (voice.envelopeState == 0 && voice.instrumentSnapshot == nullptr) continue;
        const int index = voice.trackIndex.load(std::memory_order_relaxed);
        if (index >= 0 && index < kMaxTracks && present.test(static_cast<size_t>(index))) continue;
        voice.silenceNow();
    }
}

void AudioEngine::processMidiNotes(const EngineMidiState* midiState, double startBeat, double endBeat, int numSamples) {
    double sr = mSampleRate.load(std::memory_order_relaxed);
    const auto* tracksState = mTrackSnapshotHandler.get();
    if (tracksState == nullptr || tracksState->tracks.empty() || midiState == nullptr || mCursors == nullptr || numSamples <= 0) {
        return;
    }

    for (const auto& track : tracksState->tracks) {
        int meterIdx = track.meterIndex;
        if (meterIdx < 0 || meterIdx >= kMaxTracks) continue;
        if (track.ownsHostedInstrument || trackHasHostedInstrument(meterIdx)) continue;

        // Process controller events for this track
        const TrackMidiNotes* trackMidiState = nullptr;
        for (const auto& tm : midiState->tracks) {
            if (tm.trackId == track.id) {
                trackMidiState = &tm;
                break;
            }
        }
        if (trackMidiState == nullptr) continue;

        int safeMeterIdx = std::clamp(meterIdx, 0, kMaxTracks - 1);

        // One immutable chronological schedule prevents a later panic/pedal
        // event from being applied before an earlier onset in this block.
        const auto& events = trackMidiState->nativeEvents;
        auto& cursor = mCursors->synthPlayCursors[safeMeterIdx];
        const int listSize = static_cast<int>(events.size());
        if (cursor.nextControllerIndex == -1) {
            const auto it = std::lower_bound(events.begin(), events.end(), startBeat,
                [](const NativeMidiEvent& event, double beat) { return event.beat < beat; });
            cursor.nextControllerIndex = static_cast<int>(std::distance(events.begin(), it));
        }
        int idx = std::clamp(cursor.nextControllerIndex, 0, listSize);
        while (idx < listSize && events[idx].beat < endBeat) {
            const auto& event = events[idx++];
            if (event.beat < startBeat) continue;
            const int offset = std::clamp(static_cast<int>(
                mTimeConverter.audioView().beatsToSecondsSpan(startBeat, event.beat) * sr), 0, numSamples - 1);
            if (event.kind == NativeMidiEvent::Kind::Controller) {
                const auto& controller = trackMidiState->controllerEvents[event.sourceIndex];
                applyNativeController(safeMeterIdx, controller.type, controller.num,
                    controller.value, offset, track.synthRelease);
            } else {
                const auto& note = trackMidiState->notes[event.sourceIndex];
                const int pitch = std::clamp(note.pitch + (note.projectTransposeApplied ? 0 : mProjectTranspose.load(std::memory_order_relaxed)), 0, 127);
                if (event.kind == NativeMidiEvent::Kind::NoteOn)
                    triggerNoteOn(tracksState, safeMeterIdx, pitch, note.velocity, offset, note.pitchOffsetCents);
                else
                    triggerNoteOff(tracksState, safeMeterIdx, pitch, offset);
            }
        }
        cursor.nextControllerIndex = idx;
    }
}

int AudioEngine::stealVoice() const {
    int bestStealIndex = -1;
    float lowestAmp = 999.0f;
    for (int i = 0; i < kMaxVoices; ++i) {
        float score = mVoices[i].amplitude;
        if (mVoices[i].envelopeState == 4) score -= 10.0f;
        if (score < lowestAmp) {
            lowestAmp = score;
            bestStealIndex = i;
        }
    }
    return bestStealIndex;
}

void AudioEngine::triggerNoteOn(const ProcessedTrackListState* tracksState, int trackMeterIndex, int pitch, float velocity, int offset, double pitchOffsetCents) {
    double sr = mSampleRate.load(std::memory_order_relaxed);
    float a = mAttack.load(std::memory_order_relaxed);
    float d = mDecay.load(std::memory_order_relaxed);
    float s = mSustain.load(std::memory_order_relaxed);
    float r = mRelease.load(std::memory_order_relaxed);
    int ws = mWaveShape.load(std::memory_order_relaxed);
    bool ownRecordings = false;
    if (tracksState != nullptr) {
        for (const auto& t : tracksState->tracks) {
            if (t.meterIndex == trackMeterIndex) {
                a = t.synthAttack; d = t.synthDecay; s = t.synthSustain; r = t.synthRelease;
                ws = t.synthWaveShape;
                ownRecordings = t.ownsSampledInstrument;
                if (t.ownsHostedInstrument) return; // MIDI belongs to the plugin, including a missing placeholder.
                break;
            }
        }
    }
    for (auto& voice : mVoices) {
        if (voice.pitch == pitch && voice.trackIndex.load(std::memory_order_relaxed) == trackMeterIndex) voice.stop(sr, r, offset);
    }
    if (ws == 4) {
        // F64: a track whose own instrument did not load has no snapshot of its own, and
        // sampledSnapshotFor would hand it the built-in piano's -- a stand-in. Silence.
        const bool ownMissing = trackMeterIndex < 0 || trackMeterIndex >= kMaxTracks
            || mTrackInstrumentSnapshots[trackMeterIndex].load(std::memory_order_acquire) == nullptr;
        if (ownRecordings && ownMissing) return;
        if (triggerSampledNote(trackMeterIndex, pitch, velocity, offset, a, d, s, r, pitchOffsetCents)) return;
        // F64: a track with its own instrument file that did not load, or a key none of
        // its recordings answers, stays silent -- a sine wave under a violin's name is
        // a substitute nobody asked for. Only the built-in Default Piano keeps the old
        // fallback for keys it cannot match.
        if (ownRecordings) return;
        ws = 0;
    }
    for (auto& voice : mVoices) {
        if (voice.pitch == -1 || voice.envelopeState == 0) {
            voice.trackIndex.store(trackMeterIndex, std::memory_order_relaxed);
            voice.start(pitch, velocity, sr, offset, a, d, s, r, ws, pitchOffsetCents);
            return;
        }
    }
    int stealIdx = stealVoice();
    if (stealIdx >= 0) {
        mVoices[stealIdx].trackIndex.store(trackMeterIndex, std::memory_order_relaxed);
        mVoices[stealIdx].start(pitch, velocity, sr, offset, a, d, s, r, ws, pitchOffsetCents);
    }
}

void AudioEngine::triggerNoteOff(const ProcessedTrackListState* tracksState, int trackMeterIndex, int pitch, int offset) {
    double sr = mSampleRate.load(std::memory_order_relaxed);
    float r = mRelease.load(std::memory_order_relaxed);
    
    if (tracksState != nullptr) {
        for (const auto& t : tracksState->tracks) {
            if (t.meterIndex == trackMeterIndex) {
                r = t.synthRelease;
                break;
            }
        }
    }
    
    const bool pedalDown = trackMeterIndex >= 0 && trackMeterIndex < kMaxTracks && mTrackSustainPedal[trackMeterIndex];
    float releasedVelocity = -1.0f;
    double releasedCents = 0.0;
    for (auto& voice : mVoices) {
        if (voice.pitch != pitch || voice.trackIndex.load(std::memory_order_relaxed) != trackMeterIndex) continue;
        // A release recording or a one-shot hit is not held by the key, so
        // letting the key go is not news to it.
        if (voice.isReleaseTail || voice.loopMode == SfzLoopMode::OneShot) continue;
        if (pedalDown) { voice.sustainHeld = true; continue; }
        if (voice.sampleData != nullptr && voice.envelopeState != 4 && voice.envelopeState != 0) {
            releasedVelocity = voice.velocity;
            releasedCents = voice.pitchOffsetCents;
        }
        voice.stop(sr, r, offset);
    }
    // Started after the loop, so the loop above cannot mistake them for the note just let go.
    if (releasedVelocity >= 0.0f)
        triggerReleaseRecordings(trackMeterIndex, pitch, releasedVelocity, offset,
                                 kReleaseRecordingAttack, r, releasedCents);
}

/** Pedal release releases held voices; CC120/123 silences the addressed track.
 * A track-local reset does not silence another track or allocate on the callback. */
void AudioEngine::applyNativeController(int trackIndex, int type, int number, float value, int offset, float release) {
    if (trackIndex < 0 || trackIndex >= kMaxTracks) return;
    if (type == 1) { mTrackPitchBend[trackIndex] = std::clamp(value, -1.0f, 1.0f); return; }
    if (type != 0 || (number != 64 && number != 120 && number != 123)) return;
    const bool allOff = number == 120 || number == 123;
    const bool down = !allOff && value >= 64;
    mTrackSustainPedal[trackIndex] = down;
    if (down) return;
    const double rate = mSampleRate.load(std::memory_order_relaxed);
    // One release recording per key the pedal lets go, however many layers it held.
    std::array<float, 128> releasedVelocity;
    releasedVelocity.fill(-1.0f);
    for (auto& voice : mVoices)
        if (voice.trackIndex.load(std::memory_order_relaxed) == trackIndex && (allOff || voice.sustainHeld)) {
            if (!allOff && voice.sustainHeld && voice.pitch >= 0 && voice.pitch < 128 && voice.sampleData != nullptr)
                releasedVelocity[static_cast<size_t>(voice.pitch)] = voice.velocity;
            voice.sustainHeld = false;
            voice.stop(rate, allOff ? 0.005f : release, offset);
        }
    for (int key = 0; key < 128; ++key)   // "all notes off" means silence: no release sounds
        if (releasedVelocity[static_cast<size_t>(key)] >= 0.0f)
            triggerReleaseRecordings(trackIndex, key, releasedVelocity[static_cast<size_t>(key)], offset,
                                     kReleaseRecordingAttack, release, 0.0);
}

bool AudioEngine::isPitchActive(int pitch) const {
    for (const auto& voice : mVoices) {
        if (voice.pitch == pitch && voice.amplitude > 0.001f) {
            return true;
        }
    }
    return false;
}

void AudioEngine::setPlaying(bool play) {
    // R30 s2 (A30-04): the song and an audition (loop, voice, version, comparison)
    // are never heard together. This is the one door every Play, Stop, Record and
    // Undo of those passes through, so the button, Space and the agent all get
    // it. Before the flag flips, so there is no block where both are audible.
    mPreviews.stopAll();
    mIsPlaying.store(play, std::memory_order_relaxed);
    if (!play) {
        clearVoices();
    } else {
        double beat = mPlayheadBeats.load(std::memory_order_relaxed);
        if (mMetronomeEnabled.load(std::memory_order_relaxed) && std::abs(beat - std::round(beat)) < 0.001) {
            int num = mTimeSignatureNumerator.load(std::memory_order_relaxed);
            int den = mTimeSignatureDenominator.load(std::memory_order_relaxed);
            double measureBeats = calculateBeatsPerMeasure(num, den);
            double roundedBeat = std::round(beat);
            double rem = std::fmod(roundedBeat, measureBeats);
            bool isDownbeat = (std::abs(rem) < 1e-4) || (std::abs(rem - measureBeats) < 1e-4);
            mMetronomeClickActive = true;
            mMetronomeClickSampleCount = 0;
            mMetronomeClickPitch = isDownbeat ? 1200.0f : 800.0f;
            mMetronomeClickOffset = 0;
        }
    }
}

void AudioEngine::setRecording(bool record) {
    if (!record && mIsRecording.load(std::memory_order_relaxed))
        mRecordingEndBeat.store(getPlayheadBeats(), std::memory_order_relaxed);
    mIsRecording.store(record, std::memory_order_release);
    if (record) {
        startMidiRecording();
    }
}

void AudioEngine::setBpm(double bpm) {
    mPendingBpm.store(bpm, std::memory_order_relaxed);
    // Editors and offline preparation use the converter before another audio
    // block has had a chance to latch mPendingBpm. The converter's default BPM
    // is atomic, so publish it here as well; the audio block still latches the
    // same value at its boundary.
    mTimeConverter.setBpm(bpm);
}

void AudioEngine::setPlayheadBeats(double beats) {
    mPlayheadBeats.store(beats, std::memory_order_relaxed);
    mTransportSeconds.store(mTimeConverter.beatsToSeconds(beats), std::memory_order_relaxed);
}

void AudioEngine::setTestOscillatorFrequency(float hz) {
    mTestOscFrequency.store(hz, std::memory_order_relaxed);
}

ProcessedInsert AudioEngine::processInsertEffect(const InsertEffect& fx, double sr) {
    ProcessedInsert pi;
    pi.id = fx.id; pi.type = fx.type; pi.parameters = fx.parameters;
    pi.idHash = 14695981039346656037ULL ^ static_cast<uint64_t>(fx.type);
    for (unsigned char c : fx.id) pi.idHash = (pi.idHash ^ c) * 1099511628211ULL;
    pi.isBypassed = fx.isBypassed || (fx.parameters.count("bypassed") && fx.parameters.at("bypassed") > 0.5f);
    
    if (fx.type == EffectType::EQ) {
        pi.eqHpFreq = fx.parameters.count("hp_freq") ? fx.parameters.at("hp_freq") : 20.0f;
        pi.eqHpQ = fx.parameters.count("hp_q") ? fx.parameters.at("hp_q") : 0.707f;
        pi.eqLowFreq = fx.parameters.count("low_freq") ? fx.parameters.at("low_freq") : 100.0f;
        pi.eqLowGain = fx.parameters.count("low_gain") ? fx.parameters.at("low_gain") : fx.eqLowGain;
        pi.eqPeakFreq = fx.parameters.count("peak_freq") ? fx.parameters.at("peak_freq") : 1000.0f;
        pi.eqPeakQ = fx.parameters.count("peak_q") ? fx.parameters.at("peak_q") : 0.707f;
        pi.eqPeakGain = fx.parameters.count("peak_gain") ? fx.parameters.at("peak_gain") : 0.0f;
        pi.eqHighFreq = fx.parameters.count("high_freq") ? fx.parameters.at("high_freq") : 6000.0f;
        pi.eqHighGain = fx.parameters.count("high_gain") ? fx.parameters.at("high_gain") : fx.eqHighGain;
        pi.eqLpFreq = fx.parameters.count("lp_freq") ? fx.parameters.at("lp_freq") : 20000.0f;
        pi.eqLpQ = fx.parameters.count("lp_q") ? fx.parameters.at("lp_q") : 0.707f;
        
        pi.hpCoefficients = juce::dsp::IIR::Coefficients<float>::makeHighPass(sr, pi.eqHpFreq, pi.eqHpQ);
        pi.peakCoefficients = juce::dsp::IIR::Coefficients<float>::makePeakFilter(sr, pi.eqPeakFreq, pi.eqPeakQ, std::pow(10.0f, pi.eqPeakGain / 20.0f));
    } else if (fx.type == EffectType::Compressor) {
        pi.compThreshold = fx.parameters.count("threshold") ? fx.parameters.at("threshold") : 0.0f;
        pi.compRatio = fx.parameters.count("ratio") ? fx.parameters.at("ratio") : 2.0f;
        pi.compAttack = fx.parameters.count("attack") ? fx.parameters.at("attack") : 20.0f;
        pi.compRelease = fx.parameters.count("release") ? fx.parameters.at("release") : 250.0f;
        pi.compMakeupGain = fx.parameters.count("makeup_gain") ? fx.parameters.at("makeup_gain") : 0.0f;
    } else if (fx.type == EffectType::Reverb) {
        pi.reverbRoomSize = fx.parameters.count("room_size") ? fx.parameters.at("room_size") : 0.5f;
        pi.reverbDamping = fx.parameters.count("damping") ? fx.parameters.at("damping") : 0.5f;
        pi.reverbWetLevel = fx.parameters.count("wet_level") ? fx.parameters.at("wet_level") : 0.3f;
        pi.reverbDryLevel = fx.parameters.count("dry_level") ? fx.parameters.at("dry_level") : 0.7f;
        pi.reverbWidth = fx.parameters.count("width") ? fx.parameters.at("width") : 1.0f;
    } else if (fx.type == EffectType::Delay) {
        pi.delayMs = fx.parameters.count("delay_ms") ? fx.parameters.at("delay_ms") : fx.delayMs;
        pi.delayFeedback = fx.parameters.count("feedback") ? fx.parameters.at("feedback") : fx.delayFeedback;
        pi.delayMix = fx.parameters.count("mix") ? fx.parameters.at("mix") : fx.delayMix;
        pi.delaySync = fx.parameters.count("sync") ? fx.parameters.at("sync") : 0.0f;
        pi.delaySyncBeats = fx.parameters.count("sync_beats") ? fx.parameters.at("sync_beats") : 1.0f;
    } else if (fx.type == EffectType::Chorus) {
        pi.chorusRate = fx.parameters.count("rate") ? fx.parameters.at("rate") : fx.chorusRate;
        pi.chorusDepth = fx.parameters.count("depth") ? fx.parameters.at("depth") : fx.chorusDepth;
        pi.chorusMix = fx.parameters.count("mix") ? fx.parameters.at("mix") : fx.chorusMix;
    } else if (fx.type == EffectType::Limiter) {
        pi.limiterCeiling = fx.parameters.count("ceiling") ? fx.parameters.at("ceiling") : fx.limiterCeiling;
        pi.limiterRelease = fx.parameters.count("release") ? fx.parameters.at("release") : fx.limiterRelease;
    } else if (fx.type == EffectType::AmpSim) {
        pi.ampGain = fx.parameters.count("gain") ? fx.parameters.at("gain") : 3.0f;
        pi.ampBass = fx.parameters.count("bass") ? fx.parameters.at("bass") : 0.0f;
        pi.ampMid = fx.parameters.count("mid") ? fx.parameters.at("mid") : 0.0f;
        pi.ampTreble = fx.parameters.count("treble") ? fx.parameters.at("treble") : 0.0f;
        pi.ampPresence = fx.parameters.count("presence") ? fx.parameters.at("presence") : 0.0f;
        pi.ampMaster = fx.parameters.count("master") ? fx.parameters.at("master") : 1.0f;
        pi.ampCabSim = fx.parameters.count("cab_sim") ? fx.parameters.at("cab_sim") : 1.0f;
        pi.ampModel = fx.parameters.count("amp_model") ? fx.parameters.at("amp_model") : 0.0f;
        pi.ampCabModel = fx.parameters.count("cab_model") ? fx.parameters.at("cab_model") : -1.0f;
        pi.ampMic = fx.parameters.count("mic_position") ? fx.parameters.at("mic_position") : 0.0f;
        pi.ampInputGain = fx.parameters.count("input_gain") ? fx.parameters.at("input_gain") : 0.0f;
    } else if (fx.type == EffectType::Pedalboard) {
        pi.pedalParams.overdriveEnable = fx.parameters.count("overdrive_enable") ? fx.parameters.at("overdrive_enable") : 0.0f;
        pi.pedalParams.overdriveDrive = fx.parameters.count("overdrive_drive") ? fx.parameters.at("overdrive_drive") : 3.0f;
        pi.pedalParams.overdriveTone = fx.parameters.count("overdrive_tone") ? fx.parameters.at("overdrive_tone") : 0.0f;
        pi.pedalParams.overdriveLevel = fx.parameters.count("overdrive_level") ? fx.parameters.at("overdrive_level") : 1.0f;
        pi.pedalParams.fuzzEnable = fx.parameters.count("fuzz_enable") ? fx.parameters.at("fuzz_enable") : 0.0f;
        pi.pedalParams.fuzzFuzz = fx.parameters.count("fuzz_fuzz") ? fx.parameters.at("fuzz_fuzz") : 5.0f;
        pi.pedalParams.fuzzTone = fx.parameters.count("fuzz_tone") ? fx.parameters.at("fuzz_tone") : 0.0f;
        pi.pedalParams.fuzzLevel = fx.parameters.count("fuzz_level") ? fx.parameters.at("fuzz_level") : 1.0f;
        pi.pedalParams.phaserEnable = fx.parameters.count("phaser_enable") ? fx.parameters.at("phaser_enable") : 0.0f;
        pi.pedalParams.phaserRate = fx.parameters.count("phaser_rate") ? fx.parameters.at("phaser_rate") : 1.0f;
        pi.pedalParams.phaserDepth = fx.parameters.count("phaser_depth") ? fx.parameters.at("phaser_depth") : 0.5f;
        pi.pedalParams.phaserFeedback = fx.parameters.count("phaser_feedback") ? fx.parameters.at("phaser_feedback") : 0.3f;
        pi.pedalParams.flangerEnable = fx.parameters.count("flanger_enable") ? fx.parameters.at("flanger_enable") : 0.0f;
        pi.pedalParams.flangerRate = fx.parameters.count("flanger_rate") ? fx.parameters.at("flanger_rate") : 0.5f;
        pi.pedalParams.flangerDepth = fx.parameters.count("flanger_depth") ? fx.parameters.at("flanger_depth") : 3.0f;
        pi.pedalParams.flangerFeedback = fx.parameters.count("flanger_feedback") ? fx.parameters.at("flanger_feedback") : 0.4f;
        pi.pedalParams.tremoloEnable = fx.parameters.count("tremolo_enable") ? fx.parameters.at("tremolo_enable") : 0.0f;
        pi.pedalParams.tremoloRate = fx.parameters.count("tremolo_rate") ? fx.parameters.at("tremolo_rate") : 4.0f;
        pi.pedalParams.tremoloDepth = fx.parameters.count("tremolo_depth") ? fx.parameters.at("tremolo_depth") : 0.5f;
        pi.pedalParams.autowahEnable = fx.parameters.count("autowah_enable") ? fx.parameters.at("autowah_enable") : 0.0f;
        pi.pedalParams.autowahSens = fx.parameters.count("autowah_sens") ? fx.parameters.at("autowah_sens") : 0.5f;
        pi.pedalParams.autowahFreq = fx.parameters.count("autowah_freq") ? fx.parameters.at("autowah_freq") : 1000.0f;
        pi.pedalParams.gateEnable = fx.parameters.count("gate_enable") ? fx.parameters.at("gate_enable") : 0.0f;
        pi.pedalParams.gateThreshold = fx.parameters.count("gate_threshold") ? fx.parameters.at("gate_threshold") : -45.0f;
        pi.pedalParams.gateRelease = fx.parameters.count("gate_release") ? fx.parameters.at("gate_release") : 100.0f;
    } else if (fx.type == EffectType::Gate) {
        pi.gateThreshold = fx.parameters.count("threshold") ? fx.parameters.at("threshold") : -45.0f;
        pi.gateAttack = fx.parameters.count("attack") ? fx.parameters.at("attack") : 1.0f;
        pi.gateHold = fx.parameters.count("hold") ? fx.parameters.at("hold") : 20.0f;
        pi.gateRelease = fx.parameters.count("release") ? fx.parameters.at("release") : 100.0f;
        pi.gateRange = fx.parameters.count("range") ? fx.parameters.at("range") : -80.0f;
    } else if (fx.type == EffectType::DeEsser) {
        pi.deesserFreq = fx.parameters.count("freq") ? fx.parameters.at("freq") : 6500.0f;
        pi.deesserThreshold = fx.parameters.count("threshold") ? fx.parameters.at("threshold") : -20.0f;
        pi.deesserAmount = fx.parameters.count("amount") ? fx.parameters.at("amount") : 50.0f;
    } else if (fx.type == EffectType::Saturation) {
        pi.satDrive = fx.parameters.count("drive") ? fx.parameters.at("drive") : 3.0f;
        pi.satWarmth = fx.parameters.count("warmth") ? fx.parameters.at("warmth") : 0.0f;
        pi.satMix = fx.parameters.count("mix") ? fx.parameters.at("mix") : 1.0f;
    } else if (fx.type == EffectType::StereoWidth) {
        pi.stereoWidthPercent = fx.parameters.count("width") ? fx.parameters.at("width") : 100.0f;
    } else if (fx.type == EffectType::PitchShift) {
        pi.pitchSemitones = fx.parameters.count("semitones") ? fx.parameters.at("semitones") : 0.0f;
        pi.pitchCents = fx.parameters.count("cents") ? fx.parameters.at("cents") : 0.0f;
    } else if (fx.type == EffectType::ModulationDelay) {
        pi.modDelayMs = fx.parameters.count("delay_ms") ? fx.parameters.at("delay_ms") : 250.0f;
        pi.modDelayRate = fx.parameters.count("rate") ? fx.parameters.at("rate") : 1.0f;
        pi.modDelayDepth = fx.parameters.count("depth") ? fx.parameters.at("depth") : 3.0f;
        pi.modDelayFeedback = fx.parameters.count("feedback") ? fx.parameters.at("feedback") : 0.4f;
        pi.modDelayMix = fx.parameters.count("mix") ? fx.parameters.at("mix") : 0.33f;
    }
    pi.sidechainTrackId = fx.sidechainTrackId;
    return pi;
}



bool AudioEngine::updateTracks(const std::vector<EngineTrackInfo>& tracks, const std::vector<EngineVcaGroup>& vcaGroups, std::string* outInstrumentWarnings) {
    auto* newSnapshot = new ProcessedTrackListState();
    for (const auto& vca : vcaGroups) {
        newSnapshot->vcaGroups.push_back({ vca.id, vca.volumeDb, vca.isMuted, vca.isSoloed });
    }
    double sr = mSampleRate.load(std::memory_order_relaxed);
    if (sr <= 0.0) sr = 44100.0;
    
    // R28 s7: see the header. A failed instrument load is a warning, not a failed update.
    std::string instrumentWarnings;

    for (auto t : tracks) {
        if (!t.missingFrozenRef.empty()) {   // F68 s3: said on every sync, like a missing instrument
            const std::string why = "Frozen audio not found for track " + t.id + " (" + t.missingFrozenRef
                + "): the track plays live from its instrument and effects. Freeze it again, or unfreeze it.";
            writeGlobalAppLog("App", "Warning: " + why + "\n");
            instrumentWarnings += (instrumentWarnings.empty() ? "" : "\n") + why;
        }
        int oldMeterIdx = getMeterIndexForTrack(t.id);
        if (t.meterIndex < 0 || t.meterIndex >= kMaxTracks) {
            t.meterIndex = getOrCreateMeterIndex(t.id);
        } else {
            mTrackMeterMap[t.id] = t.meterIndex;
        }
        int newMeterIdx = t.meterIndex;
        // F73: the strip's buffers exist before the snapshot that names it is published.
        ensureStripPrepared(newMeterIdx);
        if (oldMeterIdx >= 0 && newMeterIdx >= 0 && oldMeterIdx != newMeterIdx) {
            for (auto& voice : mVoices) {
                if (voice.trackIndex.load(std::memory_order_relaxed) == oldMeterIdx) {
                    voice.trackIndex.store(newMeterIdx, std::memory_order_relaxed);
                }
            }
        }
        int idx = t.meterIndex;
        if (idx >= 0 && idx < kMaxTracks) {
            if (t.sfzPath != mLoadedSfzPaths[idx]) {
                if (!t.sfzPath.empty()) {
                    std::string errorMsg;
                    if (loadSFZFileForTrack(idx, t.sfzPath, &errorMsg)) {
                        mLoadedSfzPaths[idx] = t.sfzPath;
                    } else {
                        // This track loses its instrument and goes silent; the engine is still updated.
                        // (Until F64 it was NOT silent: notes fell through to a sine wave. See triggerNoteOn.)
                        std::string fullErr = "Failed to load SFZ for track " + t.id + " (" + t.sfzPath + "): " + errorMsg;
                        std::ostringstream oss; oss <<  "Warning: " << fullErr << "\n"; writeGlobalAppLog("App", oss.str());
                        if (!instrumentWarnings.empty()) instrumentWarnings += "\n";
                        instrumentWarnings += fullErr;
                        mLoadedSfzPaths[idx] = "";
                        swapTrackInstrumentSnapshot(idx, {});
                    }
                } else {
                    mLoadedSfzPaths[idx] = "";
                    swapTrackInstrumentSnapshot(idx, {});
                }
            }
            // F65: the song names an instrument whose file is not there. Said on every
            // sync, like a failed load above, so each render that comes out silent says why.
            if (!t.unfoundSfzRef.empty()) {
                const std::string fullErr = "Instrument file not found for track " + t.id + " (" + t.unfoundSfzRef + "): the track is silent";
                std::ostringstream oss; oss << "Warning: " << fullErr << "\n"; writeGlobalAppLog("App", oss.str());
                if (!instrumentWarnings.empty()) instrumentWarnings += "\n";
                instrumentWarnings += fullErr;
            }
        }

        ProcessedTrackInfo pt{
            t.id, t.type, t.isArmed, t.isMuted, t.isSoloed, t.volumeDb, t.pan, t.meterIndex, {},
            t.synthAttack, t.synthDecay, t.synthSustain, t.synthRelease, t.synthWaveShape, {},
            t.inputChannel, t.outputTrackId, {}, t.vcaGroup, t.automationMode,
            t.inputChannelCount, t.monitorInput, t.midiChannel
        };
        // F64: the patch's measured level, applied where the instrument meets its
        // effects; and whether this track plays its OWN recordings, so a missing or
        // unmapped one is heard as silence, never as a stand-in synth.
        pt.patchTrimGain = juce::Decibels::decibelsToGain(std::clamp(t.patchTrimDb, -24.0f, 24.0f));
        pt.ownsSampledInstrument = !t.sfzPath.empty() || !t.unfoundSfzRef.empty();
        pt.ownsHostedInstrument = std::any_of(t.inserts.begin(), t.inserts.end(),
            [](const InsertEffect& fx) { return fx.type == EffectType::VstPlugin && fx.isInstrument; });
        pt.arpeggiator = t.arpeggiator;   // F67
        // F65: a drummer track plays its kit's recordings through the sampled path like
        // any instrument. Until F65 this line replaced them with a pitched hum per "kit".
        for (const auto& send : t.sends) {
            pt.sends.push_back({ send.targetTrackId, send.sendLevelDb, send.isPreFader, send.isBypassed });
        }
        for (const auto& fx : t.inserts) {
            pt.inserts.push_back(processInsertEffect(fx, sr));
        }
        const int maxBlock = std::max(2048, mBlockSize.load(std::memory_order_relaxed));
        if (idx >= 0 && idx < kMaxTracks) {
            for (size_t s = 0; s < pt.inserts.size() && s < TrackDsp::kMaxPluginsPerTrack; ++s)
                mTrackDsp[idx].ensureSlotPrepared(static_cast<int>(s), sr, maxBlock);
        }
        for (const auto& lane : t.automationLanes) {
            auto parsed = parseAutomationLane(lane);
            if (!parsed.insertId.empty()) {
                for (size_t s = 0; s < pt.inserts.size(); ++s)
                    if (pt.inserts[s].id == parsed.insertId) { parsed.insertIndex = static_cast<int>(s); break; }
            }
            pt.automationLanes.push_back(std::move(parsed));
        }
        newSnapshot->tracks.push_back(pt);
    }
    // R25 s3 rule 2. The sidechain compressor used to resolve its source track by
    // walking mTrackMeterMap from the audio thread -- the same race sitting 2 closed
    // on the PDC path, left open on this one. Every track in this update now has its
    // meter index, so the lookup happens here, once, and the audio thread reads an
    // integer out of the snapshot it is already holding.
    for (auto& pt : newSnapshot->tracks) {
        for (auto& insert : pt.inserts) {
            insert.sidechainMeterIndex = insert.sidechainTrackId.empty()
                                       ? -1
                                       : getMeterIndexForTrack(insert.sidechainTrackId);
        }
    }
    mTrackSnapshotHandler.publish(newSnapshot);
    publishPdcLatencies();
    if (!instrumentWarnings.empty() && outInstrumentWarnings) {
        *outInstrumentWarnings = instrumentWarnings;
    }
    mLastInstrumentWarnings = instrumentWarnings;   // F64: an offline render reads this after its sync
    return true;
}

int AudioEngine::getOrCreateMeterIndex(const std::string& trackId) {
    auto it = mTrackMeterMap.find(trackId);
    if (it != mTrackMeterMap.end()) {
        return it->second;
    }
    
    std::vector<bool> usedIndices(kMaxTracks, false);
    for (const auto& pair : mTrackMeterMap) {
        if (pair.second >= 0 && pair.second < kMaxTracks) {
            usedIndices[pair.second] = true;
        }
    }
    
    for (int i = 0; i < kMaxTracks; ++i) {
        if (!usedIndices[i]) {
            mTrackMeterMap[trackId] = i;
            mInputPeaks[i].store(0.0f, std::memory_order_relaxed);
            return i;
        }
    }
    return -1;
}

int AudioEngine::routeForMidiSource(int deviceIndex, int channel) {
    if (deviceIndex < 0) return kComputerKeyboardRoute;
    std::lock_guard<std::mutex> lock(mMidiRouteLock);
    for (int r = 2; r <= 16; ++r) {
        if (mMidiRoutes[static_cast<size_t>(r)].device.load(std::memory_order_relaxed) == deviceIndex
            && mMidiRoutes[static_cast<size_t>(r)].channel.load(std::memory_order_relaxed) == channel) return r;
    }
    // A new pair takes the next slot round-robin. Re-using a slot while one of
    // its old messages is still queued could misroute that one note; it needs
    // more than fifteen device/channel pairs in play at once.
    const int r = mNextMidiRoute;
    mNextMidiRoute = r == 16 ? 2 : r + 1;
    mMidiRoutes[static_cast<size_t>(r)].device.store(deviceIndex, std::memory_order_release);
    mMidiRoutes[static_cast<size_t>(r)].channel.store(channel, std::memory_order_release);
    return r;
}

void AudioEngine::midiSourceForRoute(int route, int& deviceIndex, int& channel) const {
    if (route <= kComputerKeyboardRoute || route > 16) { deviceIndex = -1; channel = 1; return; }
    deviceIndex = mMidiRoutes[static_cast<size_t>(route)].device.load(std::memory_order_acquire);
    channel = mMidiRoutes[static_cast<size_t>(route)].channel.load(std::memory_order_acquire);
}

void AudioEngine::setTunerReferenceHz(double hz) {
    mTunerReferenceHz.store(std::clamp(hz, kTunerMinReferenceHz, kTunerMaxReferenceHz), std::memory_order_relaxed);
}

void AudioEngine::setDeviceNames(const DeviceNames& names) {
    std::lock_guard<std::mutex> lock(mDeviceNamesLock);
    mDeviceNames = names;
}

AudioEngine::DeviceNames AudioEngine::getDeviceNames() const {
    std::lock_guard<std::mutex> lock(mDeviceNamesLock);
    return mDeviceNames;
}

RecordDeviceFacts AudioEngine::getRecordDeviceFacts() const {
    const DeviceNames names = getDeviceNames();
    RecordDeviceFacts facts;
    facts.deviceOpen = names.open;
    facts.inputDeviceName = names.inputDeviceName;
    facts.outputDeviceName = names.outputDeviceName;
    // No open device means no inputs, whatever the last callback left behind.
    facts.inputCount = names.open ? getNumInputChannels() : 0;
    facts.sampleRate = getSampleRate();
    facts.blockSize = getBlockSize();
    for (int ch = 0; ch < std::min(facts.inputCount, kMaxInputMeterChannels); ++ch) {
        facts.inputPeaks.push_back(getInputChannelPeak(ch));
    }
    return facts;
}

float AudioEngine::getInputChannelPeak(int channel) const {
    if (channel < 0 || channel >= kMaxInputMeterChannels) return 0.0f;
    if (channel >= mNumInputChannels.load(std::memory_order_relaxed)) return 0.0f;
    return mRawInputPeaks[channel].load(std::memory_order_relaxed);
}

float AudioEngine::getTrackInputPeak(int meterIndex) const {
    if (meterIndex >= 0 && meterIndex < kMaxTracks) {
        return mInputPeaks[meterIndex].load(std::memory_order_relaxed);
    }
    return 0.0f;
}

int AudioEngine::getMeterIndexForTrack(std::string_view trackId) const {
    for (const auto& pair : mTrackMeterMap) {
        if (pair.first == trackId) {
            return pair.second;
        }
    }
    return -1;
}

std::shared_ptr<AudioEngine::RecordWriterInterface>
AudioEngine::makePassWriter(const std::string& basePath, int passNumber, std::string& outPath, int channelCount) {
    juce::File baseFile(basePath);
    const juce::String name = baseFile.getFileNameWithoutExtension()
                            + "_pass_" + juce::String(passNumber)
                            + baseFile.getFileExtension();
    juce::File passFile = baseFile.getParentDirectory().getChildFile(name);
    outPath = passFile.getFullPathName().toStdString();

    if (passFile.existsAsFile()) passFile.deleteFile();
    if (!passFile.getParentDirectory().exists()) passFile.getParentDirectory().createDirectory();

    auto stream = std::make_unique<juce::FileOutputStream>(passFile);
    if (!stream || !stream->openedOk()) {
        writeGlobalAppLog("AudioEngine", "ERROR: could not open cycle pass file: " + outPath);
        return nullptr;
    }
    double sr = mSampleRate.load(std::memory_order_relaxed);
    if (sr <= 0.0) sr = 44100.0;
    juce::WavAudioFormat wavFormat;
    auto* writer = wavFormat.createWriterFor(stream.release(), sr,
                                             static_cast<unsigned int>(std::clamp(channelCount, 1, 2)), 16, {}, 0);
    if (writer == nullptr) {
        writeGlobalAppLog("AudioEngine", "ERROR: could not create WAV writer for cycle pass file: " + outPath);
        return nullptr;
    }
    return makeRecordWriter(writer);
}

std::shared_ptr<AudioEngine::RecordWriterInterface> AudioEngine::makeRecordWriter(juce::AudioFormatWriter* formatWriter) {
    return std::make_shared<FileWriterWrapper>(std::make_unique<RecordFileWriter>(
        std::unique_ptr<juce::AudioFormatWriter>(formatWriter), mRecordThread, kRecordFifoSamples));
}

int AudioEngine::preparePassWriters() {
    if (!mPassWriterPrepActive.load(std::memory_order_acquire)) return 50;
    std::lock_guard<std::mutex> lock(mPassWriterPrepLock);
    // Checked again under the lock: stop clears the flag, and the writers it is
    // about to flush must not gain a new sibling behind its back.
    if (!mPassWriterPrepActive.load(std::memory_order_acquire)) return 50;

    const auto* recState = mRecordSnapshotHandler.getLatest();
    if (recState == nullptr) return 50;

    // One pass in play, one ready: the rollover is the only moment that cannot
    // wait, so the writer for the next pass exists before the wrap arrives.
    const int inPlay = mCurrentRecordPassIndex.load(std::memory_order_relaxed);
    const int wanted = std::min(inPlay + 2, kMaxRecordPasses);

    bool built = false;
    for (const auto& track : recState->tracks) {
        if (!track.readyWriterCount || track.filePaths.empty()) continue;
        while (static_cast<int>(track.writers.size()) < wanted
               && static_cast<int>(track.writers.size()) < static_cast<int>(track.writers.capacity())) {
            std::string path;
            auto writer = makePassWriter(track.filePaths[0],
                                         static_cast<int>(track.writers.size()) + 1, path,
                                         track.channelCount);
            track.filePaths.push_back(path);
            track.writers.push_back(writer);
            // Published LAST, with release: the audio thread that sees this count
            // sees the two vector entries behind it.
            track.readyWriterCount->store(static_cast<int>(track.writers.size()),
                                          std::memory_order_release);
            built = true;
        }
    }
    // Just built one: come straight back, in case another track is also short.
    // Otherwise idle politely -- a cycle pass lasts seconds.
    return built ? 1 : 20;
}

AudioEngine::RecordStartResult AudioEngine::startAudioRecording(const std::map<std::string, RecordingFileInfo>& recordingInfo, double startBeat) {
    RecordStartResult result;
    result.success = true;

    mTotalRecordedSamplesThisSession.store(0, std::memory_order_release);
    mCapturedSamplesThisTake.store(0, std::memory_order_release);
    mCurrentRecordPassIndex.store(0, std::memory_order_release);
    // F57 s3: a device stop belongs to the take it cut, never to the next one.
    mTakeCutByDevice.store(false, std::memory_order_release);
    mTakeCutByDeviceForStop.store(false, std::memory_order_release);
    mTakeCutAtFrame.store(0, std::memory_order_release);
    std::vector<RecordingTrack> tempWriters;
    std::vector<EngineRecordTrackInfo> activeTracks;
    
    double sampleRate = mSampleRate.load(std::memory_order_relaxed);
    if (sampleRate <= 0.0) sampleRate = 44100.0;
    
    for (const auto& [trackId, info] : recordingInfo) {
        writeGlobalAppLog("AudioEngine", "startAudioRecording: track=" + trackId + " path=" + info.filePath);
        RecordStartResult::TrackResult tr;
        tr.trackId = trackId;
        tr.destPath = info.filePath;
        tr.inputChannel = info.inputChannel;
        tr.attemptedCount = kMaxRecordPasses;
        tr.writersCreated = 0;

        EngineRecordTrackInfo recTrack;
        recTrack.trackId = trackId;
        recTrack.inputChannel = info.inputChannel;
        recTrack.channelCount = std::clamp(info.channelCount, 1, 2);
        recTrack.startBeat = startBeat;

        juce::File baseFile(info.filePath);
        std::string stem = baseFile.getFileNameWithoutExtension().toStdString();
        std::string ext = baseFile.getFileExtension().toStdString();

        std::string passPath = info.filePath;
        juce::File file(passPath);
        if (file.isSymbolicLink() || file.getParentDirectory().isSymbolicLink()) {
            writeGlobalAppLog("AudioEngine", "ERROR: Refusing recording path: symbolic link detected at " + passPath);
            tr.error = "Security Violation (SEC2): Symbolic link detected at " + passPath;
            tr.success = false;
            result.success = false;
            result.errorString = tr.error;
            result.trackResults.push_back(tr);
            continue;
        }

        if (!file.getParentDirectory().exists()) {
            file.getParentDirectory().createDirectory();
        }
        if (file.existsAsFile()) {
            if (!file.deleteFile()) {
                writeGlobalAppLog("AudioEngine", "ERROR: Failed to delete pre-existing recording file: " + passPath);
            } else {
                writeGlobalAppLog("AudioEngine", "record: deleted pre-existing file: " + passPath);
            }
        }
        
        auto fileStream = std::make_unique<juce::FileOutputStream>(file);
        if (!fileStream || !fileStream->openedOk()) {
            writeGlobalAppLog("AudioEngine", "ERROR: Failed to open output stream for recording file: " + passPath);
            tr.error = "Failed to open output stream for " + passPath;
            tr.success = false;
            result.success = false;
            result.errorString = tr.error;
            result.trackResults.push_back(tr);
            continue;
        }

        juce::WavAudioFormat wavFormat;
        double targetSr = sampleRate > 0.0 ? sampleRate : 44100.0;
        auto writer = wavFormat.createWriterFor(fileStream.release(), targetSr,
                                                static_cast<unsigned int>(recTrack.channelCount), 16, {}, 0);
        if (writer == nullptr) {
            writeGlobalAppLog("AudioEngine", "ERROR: Failed to create WAV writer for recording file: " + passPath);
            tr.error = "Failed to create WAV writer for " + passPath;
            tr.success = false;
            result.success = false;
            result.errorString = tr.error;
            result.trackResults.push_back(tr);
            continue;
        }

        // R25 s2: the audio thread only fills a ring; F57 s3: the writer that
        // drains it notices a refused disk write (see FileWriterWrapper).
        std::shared_ptr<RecordWriterInterface> writerPtr = makeRecordWriter(writer);
        recTrack.writers.push_back(writerPtr);
        recTrack.filePaths.push_back(passPath);
        recTrack.readyWriterCount->store(1, std::memory_order_release);
        tr.writersCreated = 1;
        tr.attemptedCount = 1;

        tempWriters.push_back({
            trackId,
            info.inputChannel,
            writerPtr,
            passPath,
            startBeat,
            recTrack.channelCount
        });

        tr.success = true;
        activeTracks.push_back(recTrack);
        result.trackResults.push_back(tr);
    }
    
    if (recordingInfo.empty()) {
        result.success = false;
        result.errorString = "ERROR: No armed audio tracks configured for recording";
    }

    if (result.success) {
        mCurrentWriters = std::move(tempWriters);
        EngineRecordState* newState = new EngineRecordState();
        newState->tracks = activeTracks;

        // R25 s2 rule 4. The pass vectors are given their full capacity HERE,
        // before anyone can see them, and never grow past it. That is what lets
        // the worker append a pass while the audio thread is reading an earlier
        // one: no reallocation means the elements never move. Reserving on
        // `activeTracks` instead would be wasted -- copying a vector copies its
        // size, not its capacity.
        for (auto& track : newState->tracks) {
            track.writers.reserve(kMaxRecordPasses);
            track.filePaths.reserve(kMaxRecordPasses);
        }

        if (!mRecordSnapshotHandler.publish(newState)) {
            writeGlobalAppLog("AudioEngine", "ERROR: Failed to publish record snapshot (snapshot queue full)");
            result.success = false;
            result.errorString = "ERROR: Failed to publish record snapshot (snapshot queue full)";
        }
    }

    mRecordPassUnderrunCount.store(0, std::memory_order_relaxed);

    if (result.success) {
        // The worker starts only once there is something published for it to
        // read, and it is what creates every pass after the first.
        mPassWriterPrepActive.store(true, std::memory_order_release);
        mRecordThread.addTimeSliceClient(&mPassWriterPreparer);
        // Build pass 2 now rather than at the first slice: the first cycle can be
        // short, and a pass that is late is a pass that recorded nothing.
        preparePassWriters();
        mAudioTakeOpen.store(true, std::memory_order_release);   // F57 s2
    }
    return result;
}

void AudioEngine::stopAudioRecording(std::vector<RecordedAudioFile>& recordedFiles) {
    setRecording(false);
    mLastStopLosses.clear();   // F57 s3: losses belong to the Stop that found them
    // F57 s2: a take is completed exactly once. A second Stop (Space then R, or
    // the agent and the window together) used to find the audio thread's old
    // record snapshot still current and hand back the same files again -- two
    // regions for one take. Whoever claims the open take completes it.
    if (!mAudioTakeOpen.exchange(false, std::memory_order_acq_rel)) return;

    // R25 s2 rule 4: retire the pass-writer worker FIRST, and in this order. The
    // flag stops it starting new work; `removeTimeSliceClient` does not return
    // until any slice already running has finished. Only then is it safe to walk
    // the writers below -- otherwise the worker could append pass N+1 to a vector
    // this function is in the middle of copying.
    mPassWriterPrepActive.store(false, std::memory_order_release);
    mRecordThread.removeTimeSliceClient(&mPassWriterPreparer);

    writeGlobalAppLog("AudioEngine", "stopAudioRecording: ENTRY");
    
    if (mAudioCallbackIsActive.load(std::memory_order_acquire)) {
        mAudioRecordingFlushRequested.store(true, std::memory_order_release);
        const uint32_t flushDeadline = juce::Time::getMillisecondCounter() + 250;
        while (juce::Time::getMillisecondCounter() < flushDeadline && mAudioRecordingFlushRequested.load(std::memory_order_acquire)) {
            juce::Thread::sleep(1);
        }
        if (mAudioRecordingFlushRequested.load(std::memory_order_acquire)) {
            mAudioRecordingFlushRequested.store(false, std::memory_order_release);
        }
    }
    uint64_t dropouts = getDropoutCount();
    if (dropouts > 0) {
        double sr = mSampleRate.load(std::memory_order_relaxed);
        if (sr <= 0.0) sr = 44100.0;
        int dropoutMs = static_cast<int>(std::round(dropouts * 512.0 * 1000.0 / sr));
        writeGlobalAppLog("AudioEngine", "ERROR: recording had " + std::to_string(dropoutMs) + " ms of dropouts");
        resetDropoutCount();
    }
    int totalPasses = mCurrentRecordPassIndex.load(std::memory_order_acquire) + 1;
    
    // Take an explicit copy of recTracks before publishing new state or calling reclaim()
    std::vector<EngineRecordTrackInfo> recTracks;
    if (const auto* recStatePtr = mRecordSnapshotHandler.get()) {
        recTracks = recStatePtr->tracks;
    } else if (const auto* recStatePtr = mRecordSnapshotHandler.getLatest()) {
        recTracks = recStatePtr->tracks;
    }
    if (recTracks.empty() && !mCurrentWriters.empty()) {
        for (const auto& cw : mCurrentWriters) {
            EngineRecordTrackInfo info;
            info.trackId = cw.trackId;
            info.inputChannel = cw.inputChannel;
            info.channelCount = cw.channelCount;
            info.filePaths.push_back(cw.filePath);
            info.startBeat = cw.startBeat;
            info.writers.push_back(cw.writer);
            recTracks.push_back(info);
        }
    }

    mRecordSnapshotHandler.publish(new EngineRecordState());
    mCurrentWriters.clear();

    const auto deadline = juce::Time::getMillisecondCounter() + 250;

    if (!recTracks.empty()) {
        double cycleStart = mCycleStartBeat.load(std::memory_order_relaxed);
        // Read once, off the atomics the record gate used, so the placement below
        // cannot disagree with the window the samples were actually written to.
        bool punchOnAtStop = mPunchEnabled.load(std::memory_order_relaxed);
        double punchInAtStop = mPunchInBeat.load(std::memory_order_relaxed);
        const bool cutByDevice = mTakeCutByDeviceForStop.exchange(false, std::memory_order_acq_rel);
        double sr = mSampleRate.load(std::memory_order_relaxed);
        if (sr <= 0.0) sr = 44100.0;

        // Finish every writer first: drain its ring, close the file (the WAV
        // header is rewritten), and keep what each says happened (F57 s3).
        std::vector<std::vector<RecordFileWriter::Outcome>> outcomes(recTracks.size());
        for (size_t t = 0; t < recTracks.size(); ++t) {
            for (auto& w : recTracks[t].writers) {
                outcomes[t].push_back(w ? w->finish() : RecordFileWriter::Outcome{});
                w.reset();
            }
            recTracks[t].writers.clear();
        }

        auto now = juce::Time::getMillisecondCounter();
        if (now < deadline) {
            juce::Thread::sleep(std::min(50, static_cast<int>(deadline - now)));
        }

        for (size_t t = 0; t < recTracks.size(); ++t) {
            const auto& recTrack = recTracks[t];
            for (size_t p = 0; p < recTrack.filePaths.size(); ++p) {
                juce::File wavFile(recTrack.filePaths[p]);
                if (static_cast<int>(p) >= totalPasses) {
                    // A spare pass built ahead of a cycle that never came.
                    if (wavFile.existsAsFile()) {
                        writeGlobalAppLog("AudioEngine", "record: deleting unneeded pass file: " + recTrack.filePaths[p]);
                        wavFile.deleteFile();
                    }
                    continue;
                }
                const auto outcome = p < outcomes[t].size() ? outcomes[t][p] : RecordFileWriter::Outcome{};
                if (outcome.diskFailed) {
                    // The header may claim sound the disk never took (the stream's
                    // own buffer was lost with the failed write): make it claim
                    // only what is really there. In place -- the disk may be full.
                    const std::string fix = reconcileWavHeaderInPlace(wavFile);
                    if (!fix.empty()) writeGlobalAppLog("AudioEngine", "ERROR: " + fix);
                }
                // F34c s1 rule 5. What a pass file HOLDS decides where it goes.
                // Under punch the writer only ever accepted samples inside the
                // punch window, so every pass -- the first one included -- begins
                // at punch-in, not at the beat the transport was at when recording
                // armed and not at the cycle start.
                double passStart = punchOnAtStop ? punchInAtStop
                                                 : ((p == 0) ? recTrack.startBeat : cycleStart);
                // F57 s2: plugin latency only. The calibrated manual offset is
                // applied once, at commit, with the device latency.
                const int totalRecCompSamples = getTrackInsertLatencySamples(recTrack.trackId);
                if (totalRecCompSamples != 0) {
                    // F32c s1: seconds of latency, converted where the pass starts.
                    passStart = mTimeConverter.advanceBeats(passStart, -static_cast<int64_t>(totalRecCompSamples));
                }
                collectTakeFile(recTrack, p, passStart, takeInterruption(recTrack, outcome, cutByDevice, sr), recordedFiles);
            }
            // F57 s3: the take is finished; it is no longer "still recording".
            if (!recTrack.filePaths.empty()) removeTakeMarker(juce::File(recTrack.filePaths[0]));
        }
    }
    mCurrentWriters.clear();
}

std::string AudioEngine::takeInterruption(const EngineRecordTrackInfo& track, const RecordFileWriter::Outcome& outcome,
                                          bool cutByDevice, double sampleRate) const {
    // Most specific first: a refused disk explains the end of THIS file exactly.
    if (outcome.diskFailed) {
        return "the disk stopped accepting the recording at "
             + minutesSeconds(static_cast<double>(outcome.framesOnDisk) / sampleRate)
             + " (disk full, or permission to the folder was lost)";
    }
    if (cutByDevice) {
        return "the audio device stopped at "
             + minutesSeconds(static_cast<double>(mTakeCutAtFrame.load(std::memory_order_acquire)) / sampleRate);
    }
    const int64_t lostAt = track.inputLostAtFrame ? track.inputLostAtFrame->load(std::memory_order_acquire) : -1;
    if (lostAt >= 0) {
        return "its input disappeared from the audio device at " + minutesSeconds(static_cast<double>(lostAt) / sampleRate)
             + "; from there the take is silence";
    }
    return {};
}

void AudioEngine::collectTakeFile(const EngineRecordTrackInfo& track, size_t pass, double passStart,
                                  const std::string& interruption, std::vector<RecordedAudioFile>& recordedFiles) {
    const std::string& path = track.filePaths[pass];
    juce::File wavFile(path);
    if (!wavFile.existsAsFile()) {
        if (!interruption.empty()) mLastStopLosses.push_back({track.trackId, interruption + "; no file was written"});
        return;
    }
    const WavLayout layout = scanWav(wavFile);
    juce::AudioFormatManager fm;
    MusiqueBox::registerToccoFormats(fm);
    std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(wavFile));
    const int64_t length = reader ? reader->lengthInSamples : 0;
    writeGlobalAppLog("AudioEngine", "stopAudioRecording: path=" + path + " frames=" + std::to_string(length)
                      + " onDisk=" + std::to_string(layout.framesOnDisk));
    if (reader != nullptr && length > 0) {
        recordedFiles.push_back({track.trackId, path, passStart,
                                 static_cast<double>(length) / reader->sampleRate, static_cast<int>(pass),
                                 track.peak ? track.peak->load(std::memory_order_relaxed) : -1.0f, interruption});
        return;
    }
    reader.reset();   // release the file before deleting or keeping it
    if (layout.ok && layout.framesOnDisk == 0) {
        // Truly empty (Stop before the record point, or a refused disk from the
        // first frame): nothing to keep. Say why if it was not a normal stop.
        wavFile.deleteFile();
        if (!interruption.empty()) mLastStopLosses.push_back({track.trackId, interruption + "; nothing reached the disk"});
        return;
    }
    // Sound is on disk but the file cannot be read back. Never delete it.
    mLastStopLosses.push_back({track.trackId, "the take could not be read back, so it was not added; the file is kept at " + path});
    writeGlobalAppLog("AudioEngine", "ERROR: unreadable take kept on disk: " + path);
}

void AudioEngine::startMidiRecording() {
    // Clear active recording notes array (100% allocation-free)
    for (int t = 0; t < kMaxTracks; ++t) {
        for (int p = 0; p < 128; ++p) {
            mActiveRecordingNotes[t][p] = { -1.0, 0.0f, false };
        }
    }
    
    // Drain handoff queue (consumer = message thread, safe to drain here)
    QueuedRecordedMidiNote dummyNote;
    while (mRecordedMidiNotesQueue.pop(dummyNote)) {}
}

void AudioEngine::stopMidiRecording(std::vector<RecordedMidiNote>& recordedNotes) {
    setRecording(false);
    
    if (mAudioCallbackIsActive.load(std::memory_order_acquire)) {
        mMidiRecordingFlushRequested.store(true, std::memory_order_release);
        int timeout = 100; // max 100ms
        while (timeout > 0 && mMidiRecordingFlushRequested.load(std::memory_order_acquire)) {
            juce::Thread::sleep(1);
            timeout--;
        }
        if (mMidiRecordingFlushRequested.load(std::memory_order_acquire)) {
            mMidiRecordingFlushRequested.store(false, std::memory_order_release);
            if (mStopCallback) {
                mStopCallback();
            }
            mAudioCallbackIsActive.store(false, std::memory_order_release);
            drainUnconsumedMidiInput();
            flushActiveMidiNotes();
        }
    } else {
        drainUnconsumedMidiInput();
        flushActiveMidiNotes();
    }
    
    // Pop all finished notes from queue
    QueuedRecordedMidiNote note;
    while (mRecordedMidiNotesQueue.pop(note)) {
        std::string trackId = "";
        const auto* tracksState = mTrackSnapshotHandler.getLatest();
        if (tracksState != nullptr) {
            for (const auto& track : tracksState->tracks) {
                if (track.meterIndex == note.trackMeterIndex) {
                    trackId = track.id;
                    break;
                }
            }
        }
        if (!trackId.empty()) {
            recordedNotes.push_back({ trackId, note.pitch, note.startBeat, note.lengthBeats, note.velocity, note.passIndex, note.pitchOffsetCents });
        }
    }
}

void AudioEngine::recordIncomingMidiMessage(const juce::MidiMessage& message, int deviceIndex, double pitchOffsetCents) {
    if (message.getRawDataSize() > 8) return;
    double currentBeat = getPlayheadBeats();
    LiveMidiMessage liveMsg{ message, deviceIndex, currentBeat, pitchOffsetCents };
    // Protect push using critical section so multiple MIDI devices can concurrently push safely
    const juce::ScopedLock sl(mMidiInputQueueLock);
    if (!mMidiInputQueue.push(liveMsg)) {
        mMidiInputQueueOverflow.store(true, std::memory_order_relaxed);
    }
}

void AudioEngine::setDeviceLatency(int inputLatency, int outputLatency) {
    mInputLatency.store(inputLatency, std::memory_order_relaxed);
    mOutputLatency.store(outputLatency, std::memory_order_relaxed);
}

void AudioEngine::startLatencyCalibration() {
    mCalibInputSampleCounter.store(-1, std::memory_order_relaxed);
    mCalibOutputSampleCounter.store(0, std::memory_order_relaxed);
    mCalibState.store(CalibState::TriggerClick, std::memory_order_release);
}

std::shared_ptr<juce::AudioBuffer<float>> AudioEngine::getAudioBuffer(const std::string& filePath) const {
    auto* state = mAudioSnapshotHandler.getLatest();
    if (state != nullptr) {
        auto it = state->fileBuffers.find(filePath);
        if (it != state->fileBuffers.end()) return it->second;
    }
    return nullptr;
}

double AudioEngine::getFileSampleRate(const std::string& filePath) const {
    auto* state = mAudioSnapshotHandler.getLatest();
    if (state != nullptr) {
        auto it = state->fileSampleRates.find(filePath);
        if (it != state->fileSampleRates.end()) return it->second;
    }
    return getSampleRate();
}

namespace {
/** S-4 caps, now with words: "" when the header's shape can be played, otherwise the
    sentence. 600,000,000 frames is about 3.5 hours at 48 kHz; 64 channels is the most
    Tocco reads. Beyond either the file is almost certainly damaged, not long. */
std::string playbackShapeRefusal(const juce::AudioFormatReader& reader, const juce::File& file) {
    const std::string name = "'" + file.getFileName().toStdString() + "'";
    if (reader.numChannels == 0 || reader.numChannels > 64)
        return name + " says it has " + std::to_string(reader.numChannels)
            + " channels; Tocco plays up to 64, so it is not playing. The file may be damaged.";
    // A zero-length file is NOT refused: a take being recorded starts as one, and it
    // loaded (empty) before this sitting too.
    if (reader.lengthInSamples > 600000000)
        return name + " says it is longer than Tocco plays (about 3.5 hours at 48 kHz),"
            " so it is not playing. The file may be damaged; if it is real, use a shorter piece of it.";
    return {};
}

/** What one region's tempo asks of its file: nothing (plays at native speed), a
    stretch (named by `cacheKey`), or a plan that cannot be made. One function, used
    by the stretch loop AND by the "can this file stream?" question, so the two
    cannot disagree (the 09-28 lesson: a second copy of these questions drifted). */
/** A file's version on disk: its size and modified time. A stretch key ends with it,
    so a recording replaced at the same path is never played from an old stretch. */
std::string fileRevisionOf(const juce::File& file) {
    return std::to_string(file.getSize()) + "@" + std::to_string(file.getLastModificationTime().toMilliseconds());
}

/** F53 s4: the piece of a long file one stretch is made from, read from disk on the
    job's worker -- only that piece, never the whole file. Refuses (null + why) when
    the file changed since the stretch was asked for, or memory is short (the job
    then WAITS for room first, like every job that loads audio). */
std::shared_ptr<const juce::AudioBuffer<float>> readStretchSource(const std::string& path, const std::string& revision,
                                                                  int64_t start, int64_t frames, std::string& whyNot, int copies = 2) {
    juce::File file(path);
    if (!juce::File::isAbsolutePath(path)) file = juce::File::getCurrentWorkingDirectory().getChildFile(path);
    const std::string name = file.getFileName().toStdString();
    if (fileRevisionOf(file) != revision) {
        whyNot = name + " changed on disk while its tempo stretch waited, so that stretch was not made.";
        return nullptr;
    }
    juce::AudioFormatManager formats;
    MusiqueBox::registerToccoFormats(formats);
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if (reader == nullptr) { whyNot = name + " could not be read to stretch it."; return nullptr; }
    // Reverse fitting also holds a reversed input window while making output.
    if (auto door = admitWholeDecodeOrWait(reader.get(), file, "stretch it to the song's tempo", copies); !door.admitted()) {
        whyNot = door.sentence;
        return nullptr;
    }
    start = std::clamp<int64_t>(start, 0, reader->lengthInSamples);
    frames = std::clamp<int64_t>(frames, 0, reader->lengthInSamples - start);
    if (frames <= 0) { whyNot = name + " has no audio where this region starts."; return nullptr; }
    auto piece = std::make_shared<juce::AudioBuffer<float>>(static_cast<int>(reader->numChannels), static_cast<int>(frames));
    if (!reader->read(piece.get(), 0, static_cast<int>(frames), start, true, true)) {
        whyNot = name + " stopped reading part way, so its tempo stretch was not made.";
        return nullptr;
    }
    return piece;
}

struct RegionStretchNeed {
    enum class Kind { Native, Stretch, Unplayable } kind = Kind::Native;
    RegionSourceWindow window;
    RegionStretchPlan plan;
    double semitones = 0.0;
    std::string cacheKey;
};

RegionStretchNeed regionStretchNeed(const AudioEngine::EngineAudioRegion& region, const TimeConverter& time,
                                    double bpm, double semitones, double fileSR, int fileSamples,
                                    const std::string& revision) {
    RegionStretchNeed need;
    need.semitones = semitones;
    const bool capturedClock = !region.capturedTempoMap.events.empty();
    const bool nativeTiming = !capturedClock && (region.loopBpmPolicy == "ignore" || region.loopOriginalBpm <= 0.0);
    if (!region.reversed && nativeTiming && semitones == 0 && region.pitchChanges.empty()) return need;
    const double targetDurationSec = time.beatsToSecondsSpan(region.startBeat, region.startBeat + region.lengthBeats);
    if (targetDurationSec <= 0.0) return need;
    // R29: MEASURE THE REGION'S CLIP WINDOW, NOT THE WHOLE FILE. Measuring the whole
    // file fitted a punched take into its shorter window: the head played about twice
    // as fast and the piece after the cut fell silent. A cut must cut. A LOOPING region
    // keeps the whole-file measurement: it tiles its file, so nothing was cut.
    const double sourceBpm = region.loopOriginalBpm > 0.0 ? region.loopOriginalBpm : time.getTempoMap().getBpmAtBeat(region.startBeat, bpm);
    if (region.loopEnabled && !region.reversed) need.window.numSamples = fileSamples;
    else need.window = regionSourceWindow(region.clipStartBeat,
        (region.loopEnabled || (region.reversed && !region.songLoopOwner.empty())) && region.loopLengthBeats > 0.0 ? region.loopLengthBeats : region.lengthBeats,
        sourceBpm, fileSR, fileSamples);
    if (nativeTiming && !region.reversed && !region.loopEnabled)
        need.window.numSamples = static_cast<int>(std::min<double>(fileSamples - need.window.startSample,
            std::max(0.0, std::round(targetDurationSec * fileSR))));
    if (need.window.numSamples <= 0) return need;
    const double fitLength = region.reversed && (region.loopEnabled || !region.songLoopOwner.empty()) && region.loopLengthBeats > 0.0
        ? region.loopLengthBeats : region.lengthBeats;
    if (capturedClock) {
        const double first = region.capturedTempoMap.beatsToSeconds(region.clipStartBeat, sourceBpm) * fileSR;
        const double last = region.capturedTempoMap.beatsToSeconds(region.clipStartBeat + fitLength, sourceBpm) * fileSR;
        if (!std::isfinite(first + last) || first < 0 || last > 500000000) { need.kind = RegionStretchNeed::Kind::Unplayable; return need; }
        need.window.startSample = std::clamp(int(std::round(first)), 0, fileSamples);
        need.window.numSamples = std::clamp(int(std::round(last)) - need.window.startSample, 0, fileSamples - need.window.startSample);
        need.plan = planCapturedStretch(time.getTempoMap(), bpm, region.startBeat, fitLength,
            region.capturedTempoMap, region.clipStartBeat, fileSR, need.window.numSamples);
    } else need.plan = planRegionStretch(time.getTempoMap(), bpm, region.startBeat, fitLength, fileSR, need.window.numSamples);
    if (need.plan.segments.empty()) { need.kind = RegionStretchNeed::Kind::Unplayable; return need; }
    if (nativeTiming)
        need.plan.segments = {{need.window.numSamples, need.window.numSamples}};
    if (!region.reversed && region.pitchChanges.empty() && need.plan.isNative(semitones)) return need;
    need.kind = RegionStretchNeed::Kind::Stretch;
    // R29: the clip window is part of the identity (two pieces of one punched take
    // differ only in where they start). F53 s4 (Q6): so is the file's VERSION -- a
    // streamed file has no decoded buffer to tell two recordings apart by.
    const std::string mapSig = juce::String(region.startBeat, 2).toStdString() + "_" + juce::String(region.lengthBeats, 2).toStdString()
        + "_" + juce::String(targetDurationSec, 4).toStdString()
        + "_" + std::to_string(need.window.startSample) + "_" + std::to_string(need.window.numSamples);
    char keyBuf[128];
    std::snprintf(keyBuf, sizeof(keyBuf), ":%.4f:%.2f:%s", need.plan.ratio, semitones, mapSig.c_str());
    need.cacheKey = region.filePath + keyBuf + need.plan.cacheIdentity() + "@" + revision + (region.reversed ? "|reverse" : "");
    need.cacheKey += songPitchIdentity(region.pitchChanges);
    return need;
}

/** A decoded buffer seen as a file, so buildWaveformOverview can summarise audio
    already in memory. F53 s4 (Q6): a file switching from held to streamed used to be
    read from disk AGAIN, whole, on the message thread, just to draw its waveform --
    right before the copy in memory was let go. Run 12's control p95 rose 116 -> 128 ms
    (max 177) while seven files switched. */
class DecodedBufferReader : public juce::AudioFormatReader {
public:
    DecodedBufferReader(const juce::AudioBuffer<float>& buffer, double rate)
        : juce::AudioFormatReader(nullptr, "decoded buffer"), mBuffer(buffer) {
        sampleRate = rate;
        bitsPerSample = 32;
        usesFloatingPointData = true;
        lengthInSamples = buffer.getNumSamples();
        numChannels = static_cast<unsigned int>(buffer.getNumChannels());
    }
    bool readSamples(int* const* dest, int numDest, int destOffset, juce::int64 start, int num) override {
        for (int c = 0; c < numDest; ++c) {
            if (dest[c] == nullptr) continue;
            auto* out = reinterpret_cast<float*>(dest[c]) + destOffset;
            if (c >= mBuffer.getNumChannels()) { std::fill(out, out + num, 0.0f); continue; }
            std::copy_n(mBuffer.getReadPointer(c, static_cast<int>(start)), num, out);
        }
        return true;
    }
private:
    const juce::AudioBuffer<float>& mBuffer;
};

/** F73: an export's read-ahead window (see updateAudioRegions). */
constexpr double kExportWindowSeconds = 0.5;

/** F73: the most regions that sound at one moment. Each may hold a read-ahead window,
    so the decoded-audio budget (which covers windows too: F53 envelope, row 1) keeps
    room for that many before it decodes files whole. Ends sort before starts at the
    same beat, so regions laid end to end count once. */
size_t peakSimultaneousRegions(const std::vector<AudioEngine::EngineAudioRegion>& regions) {
    std::vector<std::pair<double, int>> edges;
    edges.reserve(regions.size() * 2);
    for (const auto& r : regions) {
        edges.emplace_back(r.startBeat, +1);
        edges.emplace_back(r.startBeat + std::max(0.0, r.lengthBeats), -1);
    }
    std::sort(edges.begin(), edges.end());
    int now = 0, peak = 0;
    for (const auto& [beat, step] : edges) peak = std::max(peak, now += step);
    return static_cast<size_t>(peak);
}
} // namespace

void AudioEngine::updateAudioRegions(const std::vector<EngineAudioRegion>& regions) {
    // F73: what this sync's stretches are measured against (stretchDiskThresholdFor): the copies
    // regions play from memory, counted once here rather than once per stretch.
    mStretchBytesHeadingForMemory = 0;
    {
        juce::ScopedLock sl(mStretchCacheLock);
        mDerivedBytesAtSyncStart = derivedBytesInMemoryLocked();
    }
    const auto* active = mAudioSnapshotHandler.getLatest();
    auto* newSnapshot = new EngineAudioState();
    
    if (active != nullptr) {
        newSnapshot->fileBuffers = active->fileBuffers;
        newSnapshot->fileSampleRates = active->fileSampleRates;
        newSnapshot->fileRevisions = active->fileRevisions;
    }
    
    std::set<std::string> referencedFiles;
    for (const auto& r : regions) {
        referencedFiles.insert(r.filePath);
    }
    std::map<std::string, std::string> revisionNow; // path -> the version on disk at this sync
    // F53 s4 (Q6): stretches already made for regions of a file that will stream,
    // held here from the moment they are found so nothing can evict them before the
    // stretch loop hands them to the snapshot.
    // F53 s4: a made stretch is either in memory or on disk (DiskRender).
    struct MadeStretch {
        std::string key;
        std::shared_ptr<juce::AudioBuffer<float>> buffer;
        std::shared_ptr<DiskRender> disk;
    };
    std::map<std::string, MadeStretch> readyStretches;
    const double syncBpm = getBpm();
    const double projectSemitones = static_cast<double>(mProjectTranspose.load(std::memory_order_relaxed));

    // F53 s4: a stretch not made yet is made FROM THE DISK by its job (only the region's
    // piece is read), and meanwhile the preview plays through a window -- so it no
    // longer keeps the whole file decoded. Only where there are jobs: an export and a
    // headless engine stretch on the spot, from the decoded file.
    const bool stretchesFromDisk = mStretchInBackground && !mIsOffline;
    // F53 s4 (Q6): may this file be read from disk as it plays instead of held whole?
    // Yes when every region on it either plays it straight (native speed) or plays a
    // tempo stretch that is ALREADY MADE (or, see above, one its job will make from disk). The stretch is made from the whole file, so
    // while one is still being prepared -- or could not be -- the file stays decoded
    // (the varispeed preview plays from it). Loops and timing edits read the whole take.
    // Before this, one stretched region kept its whole 5-minute file decoded for good:
    // seven files, 769 MB, in the qualification run.
    // F73: each file's regions, found once per sync. canStream used to walk EVERY region for
    // every file -- 255 files x 1,000 regions on each edit of the biggest qualified song.
    std::unordered_map<std::string, std::vector<const EngineAudioRegion*>> regionsByFile;
    for (const auto& r : regions) regionsByFile[r.filePath].push_back(&r);
    static const std::vector<const EngineAudioRegion*> kNoRegions;
    auto canStream = [&](const std::string& path, double fileSR, int fileSamples, const std::string& revision) {
        std::map<std::string, MadeStretch> found;
        juce::ScopedLock sl(mStretchCacheLock);
        const auto group = regionsByFile.find(path);
        for (const auto* regionOnFile : group != regionsByFile.end() ? group->second : kNoRegions) {
            const auto& r = *regionOnFile;
            if (r.loopEnabled || r.timingMap.isActive()) return false;
            const double semitones = static_cast<double>(r.transposeSemitones) + (r.projectTransposeApplied ? 0 : projectSemitones);
            const auto need = regionStretchNeed(r, mTimeConverter, syncBpm, semitones, fileSR, fileSamples, revision);
            if (need.kind == RegionStretchNeed::Kind::Native) continue;
            if (need.kind == RegionStretchNeed::Kind::Unplayable) return false;
            MadeStretch made{need.cacheKey, nullptr, findDiskStretchLocked(r.regionId, need.cacheKey)};
            if (!made.disk) { // not on disk: made and held in memory?
                if (auto c = mStretchedBufferCache.find(need.cacheKey); c != mStretchedBufferCache.end()) made.buffer = c->second;
                if (auto p = mStretchInUse.find(r.regionId); !made.buffer && p != mStretchInUse.end() && p->second.first == need.cacheKey)
                    made.buffer = p->second.second;
                if (!made.buffer) made.buffer = SharedMediaShelf::instance().findDerived(need.cacheKey, nullptr);
                if (!made.buffer && stretchesFromDisk) continue; // made from disk; the preview streams
                if (!made.buffer) return false;
            }
            found[r.regionId] = std::move(made);
        }
        for (auto& [id, stretch] : found) readyStretches[id] = std::move(stretch);
        return true;
    };
    // A long file already decoded (by this engine, or on the shared shelf) that could
    // stream now: it is read from the disk instead. Without the shelf half, the
    // buffer an old snapshot still holds would be borrowed straight back each sync.
    auto wouldStreamInstead = [&](const std::string& path, const std::shared_ptr<juce::AudioBuffer<float>>& decoded,
                                  double fileSR, const std::string& revision) {
        if (!decoded) return false;
        const auto bytes = estimateFloatBufferBytes(decoded->getNumSamples(), decoded->getNumChannels());
        if (!bytes || *bytes < mStreamingThresholdBytes || !canStream(path, fileSR, decoded->getNumSamples(), revision))
            return false;
        // Its waveform is summarised from the copy in memory now, so adoptStreamedFile
        // finds it ready instead of reading the whole file from disk again.
        auto& entry = mOverviews[path];
        if (entry.revision != revision || entry.overview == nullptr) {
            DecodedBufferReader reader(*decoded, fileSR);
            std::string why;
            auto overview = buildWaveformOverview(reader, why);
            entry.revision = revision;
            entry.overview = overview.numFrames > 0 ? std::make_shared<const WaveformOverview>(std::move(overview)) : nullptr;
        }
        return true;
    };

    // F73: the decoded-audio budget covers read-ahead windows too. Windows shrink when
    // many regions sound at once (chooseWindowSeconds), and whole decodes may use only
    // what is left after one window for each of them.
    const size_t peak = peakSimultaneousRegions(regions);
    // An export fills each window itself, block by block, waiting for the disk: a window
    // need only hold one block and a read chunk, so half a second is plenty. Playback's
    // windows are seconds long because a reader thread has to stay ahead of the device.
    mActiveWindowSeconds = mIsOffline ? std::min(kExportWindowSeconds, mStreamWindowSeconds) : chooseWindowSeconds(peak);
    const uint64_t windowReserve = static_cast<uint64_t>(peak) * MediaStream::awakeBytesFor(mActiveWindowSeconds, 48000.0, 2);
    // F73: sampled instruments are decoded audio too, held whole. The 64-track song's
    // 16 instruments (617 MiB) sat beside up to 768 MiB of whole decodes: 2.07 GB, over
    // the 2 GiB target. Whole decodes now get what windows AND instruments leave; the
    // rest streams, as F53's long files do.
    const uint64_t reserved = windowReserve + heldInstrumentBytes();
    const uint64_t decodeAllowance = mDecodedBudgetBytes > reserved ? mDecodedBudgetBytes - reserved : 0;
    // Whole decodes kept so far this sync, in path order. A file already decoded stays
    // decoded only while it fits -- a song built track by track would otherwise keep
    // the decodes it made while it was small -- or when it cannot stream at all.
    uint64_t keptDecoded = 0;
    auto keepsWithinAllowance = [&](const std::string& p, const std::shared_ptr<juce::AudioBuffer<float>>& b,
                                    double sr, const std::string& rev) {
        const uint64_t bytes = estimateFloatBufferBytes(b->getNumSamples(), b->getNumChannels()).value_or(0);
        if (keptDecoded + bytes > decodeAllowance && canStream(p, sr, b->getNumSamples(), rev)) return false;
        keptDecoded += bytes;
        return true;
    };
    for (const auto& path : referencedFiles) {
        juce::File file(path);
        if (!juce::File::isAbsolutePath(path)) {
            file = juce::File::getCurrentWorkingDirectory().getChildFile(path);
        }
        // F53 s2: a decoded buffer belongs to one VERSION of the file. Same path,
        // different size or time = a different recording; decode it again.
        const std::string revision = fileRevisionOf(file);
        revisionNow[path] = revision;
        auto have = newSnapshot->fileBuffers.find(path);
        if (have != newSnapshot->fileBuffers.end()) {
            auto rev = newSnapshot->fileRevisions.find(path);
            const bool sameVersion = rev == newSnapshot->fileRevisions.end() || rev->second == revision;
            // F53 s4 (Q6): a long file held only so its stretches could be made lets go
            // once they are made -- it falls through below and streams.
            if (sameVersion && !wouldStreamInstead(path, have->second, newSnapshot->fileSampleRates[path], revision)
                && keepsWithinAllowance(path, have->second, newSnapshot->fileSampleRates[path], revision)) continue;
            newSnapshot->fileBuffers.erase(have); // the old version stays alive in the old snapshot
            newSnapshot->fileRevisions.erase(path);
        }
        // Put one decoded version of this file in the new snapshot, and clear any
        // earlier "this file is not playing" sentence for it.
        auto adoptDecoded = [&](const std::shared_ptr<juce::AudioBuffer<float>>& buffer, double sampleRate) {
            newSnapshot->fileBuffers[path] = buffer;
            newSnapshot->fileSampleRates[path] = sampleRate;
            newSnapshot->fileRevisions[path] = revision;
            juce::ScopedLock sl(mStretchCacheLock);
            mMediaRefusals.erase(path);
        };
        {
            // S-4: Reject UNC paths in the engine. F53 s3: every early exit here used to
            // be a bare `continue` -- the region just played nothing and nobody said why.
            // Each now leaves a sentence the agent and the memory report can read.
            juce::String fullPath = file.getFullPathName();
            if (fullPath.startsWith("\\\\") || fullPath.startsWith("//")) {
                noteMediaRefusal(path, "'" + file.getFileName().toStdString() + "' is on a network path;"
                    " Tocco plays audio only from this computer's own drives, so it is not playing."
                    " Copy it into the song's folder.");
                continue;
            }

            // F53 s4 (Q4): another engine may already hold THIS version of the file --
            // an export borrows what the live song decoded instead of decoding it again.
            if (auto shared = SharedMediaShelf::instance().findDecoded(path, revision);
                shared.buffer && !wouldStreamInstead(path, shared.buffer, shared.sampleRate, revision)
                && keepsWithinAllowance(path, shared.buffer, shared.sampleRate, revision)) {
                adoptDecoded(shared.buffer, shared.sampleRate);
                continue;
            }

            std::unique_ptr<juce::AudioFormatReader> reader(mFormatManager.createReaderFor(file));
            if (reader == nullptr && file.existsAsFile()) {
                // A file that is missing is the relink flow's business; one that is THERE
                // but will not open as audio is said here.
                noteMediaRefusal(path, "'" + file.getFileName().toStdString()
                    + "' could not be read as audio, so it is not playing. The file may be damaged.");
            }
            if (reader != nullptr) {
                if (auto why = playbackShapeRefusal(*reader, file); !why.empty()) {
                    noteMediaRefusal(path, why);
                    continue;
                }
                // F53 s2/s3: work out the cost BEFORE allocating, and refuse a file
                // that would leave the machine without its commit reserve. Refused is
                // named and visible; the old path let bad_alloc -- or Windows -- decide.
                const auto need = estimateFloatBufferBytes(reader->lengthInSamples, reader->numChannels);
                if (!need) continue; // unreachable after playbackShapeRefusal; kept as the arithmetic's own guard
                // F53 s2: a long file every region plays straight through is not
                // decoded at all -- each region gets a read-ahead window instead.
                // F73: so is a SHORT one once decoding it would take the song past the
                // decoded-audio budget. 255 one-minute files are each small, and together
                // asked for ~5.6 GB decoded; now files decode until the allowance is used
                // and the rest stream.
                const bool overBudget = keptDecoded + *need > decodeAllowance;
                if ((*need >= mStreamingThresholdBytes || overBudget)
                    && canStream(path, reader->sampleRate, static_cast<int>(reader->lengthInSamples), revision)) {
                    adoptStreamedFile(path, *reader, revision, *newSnapshot);
                    continue;
                }
                if (auto refusal = mediaAdmissionRefusal(file, *need); !refusal.empty()) {
                    noteMediaRefusal(path, refusal);
                    continue;
                }
                
                try {
                    failInjectedAllocation(); // tests only: Windows saying no after admission said yes
                    auto buffer = std::make_shared<juce::AudioBuffer<float>>(
                        static_cast<int>(reader->numChannels),
                        static_cast<int>(reader->lengthInSamples)
                    );
                    reader->read(buffer.get(), 0, static_cast<int>(reader->lengthInSamples), 0, true, true);
                    adoptDecoded(buffer, reader->sampleRate);
                    keptDecoded += *need;
                    SharedMediaShelf::instance().offerDecoded(path, revision, buffer, reader->sampleRate);
                } catch (const std::bad_alloc&) {
                    // Safe recovery if memory allocation fails (S-4)
                    juce::ScopedLock sl(mStretchCacheLock);
                    mLastMediaRefusal = mMediaRefusals[path] = "Tocco ran out of memory loading "
                        + file.getFileName().toStdString() + ", so it is not playing.";
                    continue;
                }
            }
        }
    }
    
    for (auto it = newSnapshot->fileBuffers.begin(); it != newSnapshot->fileBuffers.end();) {
        if (referencedFiles.find(it->first) == referencedFiles.end()) {
            newSnapshot->fileSampleRates.erase(it->first);
            newSnapshot->fileRevisions.erase(it->first);
            it = newSnapshot->fileBuffers.erase(it);
        } else {
            ++it;
        }
    }
    
    newSnapshot->regions = regions;
    {
        juce::ScopedLock sl(mStretchCacheLock);
        for (auto it = mMediaRefusals.begin(); it != mMediaRefusals.end();)
            it = referencedFiles.count(it->first) ? std::next(it) : mMediaRefusals.erase(it);
        if (mMediaRefusals.empty()) mLastMediaRefusal.clear();
    }
    pruneEvictedDerived();

    // Offline stretching for regions with tempo stretching required
    const double currentBpm = syncBpm; // the same reading canStream used
    {
        juce::ScopedLock sl(mStretchCacheLock);
        std::set<std::string> activeRegionIds;
        decltype(mStretchInUse) inUseNow; // F53 s4: the pins this sync keeps
        decltype(mDiskInUse) diskInUseNow; // F53 s4: the same, for stretches on disk
        mRegionStretchFailure.clear();     // F53 s4: refilled below for regions whose stretch failed
        // A region now plays a stretch waiting on disk: the snapshot, its status and
        // its pin say so, and other engines (an export) may borrow it.
        auto playFromDisk = [&](const std::string& regionId, const std::string& key, const std::shared_ptr<DiskRender>& disk) {
            newSnapshot->diskStretches[regionId] = disk;
            mRegionStretchStatuses[regionId] = StretchStatus::Ready;
            diskInUseNow[regionId] = {key, disk};
            SharedMediaShelf::instance().offerOnDisk(key, disk);
        };

        for (const auto& region : regions) {
            activeRegionIds.insert(region.regionId);
            auto fbIt = newSnapshot->fileBuffers.find(region.filePath);
            // F53 s4 (Q6): a streamed file's stretched region plays the stretch it
            // already has (found by canStream above); the file itself is not in memory.
            if (auto made = readyStretches.find(region.regionId);
                made != readyStretches.end() && newSnapshot->streamedLengths.count(region.filePath) != 0) {
                retireTiming(region.regionId);
                const auto& stretch = made->second;
                mDerivedSourceFile[stretch.key] = region.filePath;
                if (stretch.disk) { playFromDisk(region.regionId, stretch.key, stretch.disk); continue; }
                newSnapshot->stretchedBuffers[region.regionId] = stretch.buffer;
                mRegionStretchStatuses[region.regionId] = StretchStatus::Ready;
                inUseNow[region.regionId] = {stretch.key, stretch.buffer};
                SharedMediaShelf::instance().offerDerived(stretch.key, nullptr, stretch.buffer);
                continue;
            }
            if (auto streamed = newSnapshot->streamedLengths.find(region.filePath);
                streamed != newSnapshot->streamedLengths.end() && fbIt == newSnapshot->fileBuffers.end()) {
                // F53 s4: its stretch is not made yet (canStream let the file stream anyway).
                retireTiming(region.regionId); // a streamed file has no timing edits (canStream)
                const double fileSR = newSnapshot->fileSampleRates[region.filePath];
                const auto need = regionStretchNeed(region, mTimeConverter, currentBpm,
                                                    static_cast<double>(region.transposeSemitones) + (region.projectTransposeApplied ? 0 : projectSemitones),
                                                    fileSR, static_cast<int>(streamed->second), revisionNow[region.filePath]);
                if (need.kind != RegionStretchNeed::Kind::Stretch) {
                    mRegionStretchStatuses[region.regionId] = need.kind == RegionStretchNeed::Kind::Unplayable
                        ? StretchStatus::Failed : StretchStatus::None;
                    continue;
                }
                mDerivedSourceFile[need.cacheKey] = region.filePath;
                if (auto disk = findDiskStretchLocked(region.regionId, need.cacheKey)) {
                    playFromDisk(region.regionId, need.cacheKey, disk);
                } else if (mTimingFailedKeys.count(need.cacheKey)) {
                    mRegionStretchStatuses[region.regionId] = StretchStatus::Failed; // the preview keeps playing
                } else {
                    const std::string path = region.filePath, revision = revisionNow[region.filePath];
                    const int64_t start = need.window.startSample, frames = need.window.numSamples;
                    const int copies = (region.reversed ? 3 : 2) + (region.pitchChanges.empty() ? 0 : 3);
                    scheduleTempoStretch(region.regionId, need.cacheKey,
                        [path, revision, start, frames, copies](std::string& why) { return readStretchSource(path, revision, start, frames, why, copies); },
                        fileSR > 0.0 ? static_cast<double>(frames) / fileSR : 0.0, fileSR, need.plan.segments,
                        need.semitones, 0, stretchDiskThresholdFor(region, static_cast<uint64_t>(frames) * 2u * sizeof(float)),
                        region.reversed, region.pitchChanges);
                    mRegionStretchStatuses[region.regionId] = StretchStatus::Pending;
                }
                continue;
            }
            if (fbIt == newSnapshot->fileBuffers.end() || fbIt->second == nullptr) {
                mRegionStretchStatuses[region.regionId] = StretchStatus::None;
                if (region.timingMap.isActive()) {
                    setRegionTiming(region.regionId, StretchStatus::Failed,
                                    "The recording for this take could not be loaded, so its timing edits cannot play.");
                }
                continue;
            }

            // F48 s1: a take with timing edits is played from its timing render, not
            // from the whole-region stretch below. When the render is refused (a
            // broken map, a changed recording) this returns false and the region
            // falls through to the ordinary path: it plays unedited, and says why.
            if (region.timingMap.isActive()
                && resolveTimingRegion(region, fbIt->second, newSnapshot->fileSampleRates[region.filePath], *newSnapshot)) {
                continue;
            }
            // F48 s4: a FIRST edit still being prepared plays the take AS RECORDED meanwhile --
            // the file itself, no stretch. It used to fall through to the whole-region tempo
            // fit below, which squeezed the whole take into the edited length (the wrong
            // sound) and did so right here on the calling thread: a 3-minute take froze the
            // message thread for 2.2 s on the first edit (workload, stage-4 notes §4).
            if (auto st = mRegionTimingStatuses.find(region.regionId);
                region.timingMap.isActive() && st != mRegionTimingStatuses.end() && st->second == StretchStatus::Pending) {
                mRegionStretchStatuses[region.regionId] = StretchStatus::None;
                continue;
            }
            if (!region.timingMap.isActive()) retireTiming(region.regionId);

            const double fileSR = newSnapshot->fileSampleRates[region.filePath];
            const double semitones = static_cast<double>(region.transposeSemitones) + (region.projectTransposeApplied ? 0 : projectSemitones);
            // The measurements (clip window, plan, key) live in regionStretchNeed, shared
            // with canStream so the two can never disagree about what a region needs.
            const auto need = regionStretchNeed(region, mTimeConverter, currentBpm, semitones, fileSR,
                                                fbIt->second->getNumSamples(), revisionNow[region.filePath]);
            if (need.kind != RegionStretchNeed::Kind::Stretch) {
                mRegionStretchStatuses[region.regionId] = need.kind == RegionStretchNeed::Kind::Unplayable
                    ? StretchStatus::Failed : StretchStatus::None;
                continue;
            }
            const auto& sourceWindow = need.window;
            const auto& segmentSampleCounts = need.plan.segments;
            const std::string& cacheKey = need.cacheKey;
            mDerivedSourceFile[cacheKey] = region.filePath;
            if (auto disk = findDiskStretchLocked(region.regionId, cacheKey)) {
                playFromDisk(region.regionId, cacheKey, disk);
                continue;
            }

            auto cacheIt = mStretchedBufferCache.find(cacheKey);
            auto pinned = mStretchInUse.find(region.regionId);
            // F53 s4 (Q4): a stretch another engine made from this very buffer (an export
            // finds the live song's) is borrowed, not made again.
            std::shared_ptr<juce::AudioBuffer<float>> shared;
            if (cacheIt == mStretchedBufferCache.end() || cacheIt->second == nullptr)
                shared = SharedMediaShelf::instance().findDerived(cacheKey, fbIt->second);
            if (shared != nullptr) {
                newSnapshot->stretchedBuffers[region.regionId] = shared;
                mRegionStretchStatuses[region.regionId] = StretchStatus::Ready;
                inUseNow[region.regionId] = {cacheKey, shared};
            } else if (cacheIt != mStretchedBufferCache.end() && cacheIt->second != nullptr) {
                newSnapshot->stretchedBuffers[region.regionId] = cacheIt->second;
                mRegionStretchStatuses[region.regionId] = StretchStatus::Ready;
                inUseNow[region.regionId] = {cacheKey, cacheIt->second};

                auto lruIt = std::find(mStretchedCacheLruKeys.begin(), mStretchedCacheLruKeys.end(), cacheKey);
                if (lruIt != mStretchedCacheLruKeys.end()) {
                    mStretchedCacheLruKeys.erase(lruIt);
                }
                mStretchedCacheLruKeys.push_back(cacheKey);
            } else if (pinned != mStretchInUse.end() && pinned->second.first == cacheKey && pinned->second.second) {
                // F53 s4: evicted from the spare cache but this region is still playing it:
                // keep it (pinned), never make it again.
                newSnapshot->stretchedBuffers[region.regionId] = pinned->second.second;
                mRegionStretchStatuses[region.regionId] = StretchStatus::Ready;
                inUseNow[region.regionId] = pinned->second;
            } else if (mTimingFailedKeys.count(cacheKey)) {
                // A background stretch of exactly this already failed: the varispeed
                // fallback plays and the status says so; it is not retried every sync.
                mRegionStretchStatuses[region.regionId] = StretchStatus::Failed;
                mRegionStretchFailure[region.regionId] = mTimingFailedKeys[cacheKey]; // and WHY, in words
            } else if (mStretchInBackground && !mIsOffline) {
                // F53 s4: prepared off the message thread; the varispeed preview plays meanwhile.
                std::shared_ptr<const juce::AudioBuffer<float>> decoded = fbIt->second;
                scheduleTempoStretch(region.regionId, cacheKey, [decoded](std::string&) { return decoded; },
                                     fileSR > 0.0 ? static_cast<double>(decoded->getNumSamples()) / fileSR : 0.0,
                                     fileSR, segmentSampleCounts, semitones, static_cast<int>(sourceWindow.startSample),
                                     stretchDiskThresholdFor(region, static_cast<uint64_t>(sourceWindow.numSamples)
                                         * static_cast<uint64_t>(decoded->getNumChannels()) * sizeof(float)),
                                     region.reversed, region.pitchChanges);
                mRegionStretchStatuses[region.regionId] = StretchStatus::Pending;
            } else {
                auto stretched = AudioStretcher::stretchAndTransposeBufferForRegionSegmented(*(fbIt->second), fileSR, segmentSampleCounts, semitones, sourceWindow.startSample, region.reversed);
                applySongPitchChanges(stretched, fileSR, region.pitchChanges);
                const uint64_t stretchedBytes = stretched == nullptr ? 0
                    : static_cast<uint64_t>(stretched->getNumChannels()) * static_cast<uint64_t>(stretched->getNumSamples()) * sizeof(float);
                std::shared_ptr<DiskRender> disk;
                if (stretched != nullptr && stretchBelongsOnDisk(region, stretchedBytes))
                    disk = moveStretchToDiskLocked(*stretched, fileSR);
                if (disk != nullptr) {
                    storeDiskStretchLocked(cacheKey, disk);
                    playFromDisk(region.regionId, cacheKey, disk);
                    continue;
                }
                if (stretched != nullptr) {
                    storeDerived(cacheKey, stretched);
                    newSnapshot->stretchedBuffers[region.regionId] = stretched;
                    mRegionStretchStatuses[region.regionId] = StretchStatus::Ready;
                    inUseNow[region.regionId] = {cacheKey, stretched};
                } else {
                    mRegionStretchStatuses[region.regionId] = StretchStatus::Failed;
                }
            }
            // Whatever this region now plays is offered to other engines (weakly: the shelf
            // never keeps it alive), so an export started now finds it.
            if (auto used = inUseNow.find(region.regionId); used != inUseNow.end())
                SharedMediaShelf::instance().offerDerived(used->second.first, fbIt->second, used->second.second);
        }

        for (auto stIt = mRegionStretchStatuses.begin(); stIt != mRegionStretchStatuses.end(); ) {
            if (activeRegionIds.find(stIt->first) == activeRegionIds.end()) {
                stIt = mRegionStretchStatuses.erase(stIt);
            } else {
                ++stIt;
            }
        }
        forgetTimingRegions(activeRegionIds);
        mStretchInUse.swap(inUseNow); // a region that stopped playing a stretch releases its pin
        mDiskInUse.swap(diskInUseNow);
        dropDerivedOfUnusedFilesLocked(referencedFiles);
        trimDiskSparesLocked(); // what a region stopped playing is a spare now
    }

    attachRegionStreams(*newSnapshot);

    // R25 s3 rule 2: every map lookup the render loop used to do per region, per
    // track, per block happens once here instead, on the thread that owns the maps.
    // Nothing mutates this snapshot after publication, so the pointers stay good for
    // as long as the audio thread holds it.
    newSnapshot->resolvedRegions.assign(newSnapshot->regions.size(), ResolvedRegionAudio{});
    for (size_t i = 0; i < newSnapshot->regions.size(); ++i) {
        const auto& region = newSnapshot->regions[i];
        auto& resolved = newSnapshot->resolvedRegions[i];
        auto stretchedIt = newSnapshot->stretchedBuffers.find(region.regionId);
        auto streamIt = newSnapshot->regionStreams.find(region.regionId);
        if (streamIt != newSnapshot->regionStreams.end() && streamIt->second != nullptr) {
            resolved.stream = streamIt->second.get();
        } else if (stretchedIt != newSnapshot->stretchedBuffers.end() && stretchedIt->second != nullptr) {
            resolved.buffer = stretchedIt->second.get();
            resolved.hasStretched = true;
        } else {
            auto fileIt = newSnapshot->fileBuffers.find(region.filePath);
            if (fileIt != newSnapshot->fileBuffers.end()) {
                resolved.buffer = fileIt->second.get();
            }
        }
        auto rateIt = newSnapshot->fileSampleRates.find(region.filePath);
        if (rateIt != newSnapshot->fileSampleRates.end() && rateIt->second > 0.0) {
            resolved.fileSampleRate = rateIt->second;
        }
        // F53 s4: the window reads the region's stretch, not its recording.
        if (auto disk = newSnapshot->diskStretches.find(region.regionId);
            resolved.stream != nullptr && disk != newSnapshot->diskStretches.end()) {
            resolved.hasStretched = true;
            resolved.fileSampleRate = disk->second->sampleRate();
        }
    }

    mAudioSnapshotHandler.publish(newSnapshot);
    updateStreamCues(); // F53 s2: regions moved or files changed -> new cue points
}

namespace {
/** A repeated passage reports the least-ready cycle, not just its first one. */
StretchStatus songRegionStatus(const AudioEngine::EngineAudioState* snapshot,
    const std::map<std::string, StretchStatus>& statuses, const std::string& id) {
    auto found = statuses.find(id);
    auto result = found == statuses.end() ? StretchStatus::None : found->second;
    if (!snapshot || result == StretchStatus::Failed) return result;
    for (const auto& region : snapshot->regions) {
        if (region.songLoopOwner != id) continue;
        const auto part = statuses.find(region.regionId);
        if (part == statuses.end()) continue;
        if (part->second == StretchStatus::Failed) return StretchStatus::Failed;
        if (part->second == StretchStatus::Pending || result == StretchStatus::None) result = part->second;
    }
    return result;
}
}

StretchStatus AudioEngine::getRegionStretchStatus(const std::string& regionId) const {
    juce::ScopedLock sl(mStretchCacheLock);
    return songRegionStatus(mAudioSnapshotHandler.getLatest(), mRegionStretchStatuses, regionId);
}

std::string AudioEngine::getRegionStretchStatusMessage(const std::string& regionId, double currentBpm) const {
    StretchStatus st = getRegionStretchStatus(regionId);
    auto message = getStretchStatusMessage(st, currentBpm > 0.0 ? currentBpm : getBpm());
    const auto* snapshot = mAudioSnapshotHandler.getLatest();
    if (snapshot) for (const auto& region : snapshot->regions) {
        if (region.regionId != regionId || !region.reversed) continue;
        if (st == StretchStatus::Pending) message = "Preparing reverse (playing forward preview)";
        if (st == StretchStatus::Failed) message = "Reverse preparation failed (playing forward preview)";
        if (st == StretchStatus::Ready) message = "Reverse ready";
        break;
    }
    // F53 s4: "Stretch failed" alone hid WHY (out of memory, an unreadable piece...).
    if (st == StretchStatus::Failed) {
        juce::ScopedLock sl(mStretchCacheLock);
        if (auto why = mRegionStretchFailure.find(regionId); why != mRegionStretchFailure.end() && !why->second.empty())
            message += ": " + why->second;
    }
    return message;
}

void AudioEngine::setRegionStretchStatus(const std::string& regionId, StretchStatus status) {
    juce::ScopedLock sl(mStretchCacheLock);
    mRegionStretchStatuses[regionId] = status;
}

// ============================================================================
// F53: ROOM FOR THE SONG -- byte-bounded derived cache, media admission, counters
// ============================================================================

namespace {
uint64_t bufferBytes(const juce::AudioBuffer<float>& b) {
    return static_cast<uint64_t>(b.getNumChannels()) * static_cast<uint64_t>(b.getNumSamples()) * sizeof(float);
}
} // namespace

uint64_t AudioEngine::derivedCacheBytesLocked() const {
    uint64_t total = 0;
    for (const auto& [key, buf] : mStretchedBufferCache)
        if (buf) total += bufferBytes(*buf);
    return total;
}

void AudioEngine::storeDerived(const std::string& key, std::shared_ptr<juce::AudioBuffer<float>> buffer) {
    auto lru = std::find(mStretchedCacheLruKeys.begin(), mStretchedCacheLruKeys.end(), key);
    if (lru != mStretchedCacheLruKeys.end()) mStretchedCacheLruKeys.erase(lru);
    mStretchedBufferCache[key] = std::move(buffer);
    mStretchedCacheLruKeys.push_back(key);
    // Oldest first, never the one just stored: a single render bigger than the
    // whole budget still plays, it just leaves nothing else cached beside it.
    while (mStretchedCacheLruKeys.size() > 1 && derivedCacheBytesLocked() > mDerivedCacheBudgetBytes) {
        auto evicted = mStretchedBufferCache.find(mStretchedCacheLruKeys.front());
        if (evicted != mStretchedBufferCache.end()) {
            mEvictedDerived.push_back(evicted->second);
            mStretchedBufferCache.erase(evicted);
        }
        mStretchedCacheLruKeys.erase(mStretchedCacheLruKeys.begin());
    }
}

/* F53 s4 (Q9): the cache keeps spare renders -- the stretch from before a tempo nudge,
   the timing render from before an edit -- so Undo is instant. But a spare of a file
   no region plays any more is wanted by nobody: after the qualification run closed
   its song, 243 MB of them stayed. A render whose file is unknown (it finished after
   its song closed) goes too. A buffer a playing snapshot still holds is moved to
   mEvictedDerived, so it is reported "held" until playback lets go, like any eviction. */
void AudioEngine::dropDerivedOfUnusedFilesLocked(const std::set<std::string>& referencedFiles) {
    for (auto it = mDerivedSourceFile.begin(); it != mDerivedSourceFile.end();)
        it = referencedFiles.count(it->second) ? std::next(it) : mDerivedSourceFile.erase(it);
    for (auto it = mStretchedBufferCache.begin(); it != mStretchedBufferCache.end();) {
        if (mDerivedSourceFile.count(it->first)) { ++it; continue; }
        if (it->second) mEvictedDerived.push_back(it->second);
        auto lru = std::find(mStretchedCacheLruKeys.begin(), mStretchedCacheLruKeys.end(), it->first);
        if (lru != mStretchedCacheLruKeys.end()) mStretchedCacheLruKeys.erase(lru);
        it = mStretchedBufferCache.erase(it);
    }
    // F53 s4: the same for stretches on disk. A file a window still reads is deleted
    // when that window closes (DiskRender is held by it).
    for (auto it = mDiskStretches.begin(); it != mDiskStretches.end();) {
        if (mDerivedSourceFile.count(it->first)) { ++it; continue; }
        mDiskStretchLru.erase(std::remove(mDiskStretchLru.begin(), mDiskStretchLru.end(), it->first), mDiskStretchLru.end());
        it = mDiskStretches.erase(it);
    }
}

// ---------------------------------------------------------------------------
// F53 s4: finished tempo stretches kept on disk (DiskRender.h)
// ---------------------------------------------------------------------------

uint64_t AudioEngine::derivedBytesInMemoryLocked() const {
    // The copies regions are PLAYING from memory, each buffer once. Spares in the cache are
    // not counted: the cache evicts them to make room (its budget governs spares), so they
    // must never send a playing copy to disk while an unused one stays in memory.
    std::set<const juce::AudioBuffer<float>*> counted;
    uint64_t total = 0;
    for (const auto& [id, inUse] : mStretchInUse)
        if (inUse.second && counted.insert(inUse.second.get()).second)
            total += estimateFloatBufferBytes(inUse.second->getNumSamples(), inUse.second->getNumChannels()).value_or(0);
    return total;
}

uint64_t AudioEngine::stretchDiskThresholdFor(const EngineAudioRegion& region, uint64_t expectedBytes) {
    // F73: a stretch under 64 MiB was always kept in memory, and a song a region plays keeps
    // its stretches past the cache budget -- so 256 one-minute regions made after a tempo
    // edit held ~5 GB in memory between them (the 64-track run went to 3.6 GB). Now, once the
    // copies regions play from memory and those heading there this sync would pass the derived
    // budget, a new one goes to disk whatever its size and plays through a window.
    // `expectedBytes` is an estimate (the source piece's length; a slower tempo makes it longer).
    if (region.loopEnabled) return UINT64_MAX;   // a loop tiles its stretch, which a window cannot
    if (mDerivedBytesAtSyncStart + mStretchBytesHeadingForMemory + expectedBytes > mDerivedCacheBudgetBytes) return 0;
    mStretchBytesHeadingForMemory += expectedBytes;
    return mDiskRenderThresholdBytes;
}

bool AudioEngine::stretchBelongsOnDisk(const EngineAudioRegion& region, uint64_t bytes) const {
    // An export is transient and reads its audio as fast as it can: it keeps its own
    // renders in memory. A loop tiles its stretch, which a window cannot do.
    // F73: or once it would take the copies played from memory past their budget (stretchDiskThresholdFor).
    return !mIsOffline && !region.loopEnabled
        && (bytes >= mDiskRenderThresholdBytes || derivedBytesInMemoryLocked() + bytes > mDerivedCacheBudgetBytes);
}

std::shared_ptr<DiskRender> AudioEngine::moveStretchToDiskLocked(const juce::AudioBuffer<float>& stretched,
                                                                  double sampleRate) {
    std::string why;
    auto disk = DiskRender::keepOnDisk(stretched, sampleRate, why);
    if (disk == nullptr) {
        ++mDiskRenderFailures;
        mLastDiskRenderFailure = why;
    }
    return disk;
}

std::shared_ptr<DiskRender> AudioEngine::findDiskStretchLocked(const std::string& regionId, const std::string& key) {
    if (auto pin = mDiskInUse.find(regionId); pin != mDiskInUse.end() && pin->second.first == key) return pin->second.second;
    if (auto have = mDiskStretches.find(key); have != mDiskStretches.end()) {
        mDiskStretchLru.erase(std::remove(mDiskStretchLru.begin(), mDiskStretchLru.end(), key), mDiskStretchLru.end());
        mDiskStretchLru.push_back(key);
        return have->second;
    }
    // Another engine's (an export finds the live song's); kept here while this engine uses it.
    if (auto shared = SharedMediaShelf::instance().findOnDisk(key)) {
        storeDiskStretchLocked(key, shared);
        return shared;
    }
    return nullptr;
}

void AudioEngine::storeDiskStretchLocked(const std::string& key, std::shared_ptr<DiskRender> render) {
    if (!render) return;
    mDiskStretches[key] = std::move(render);
    mDiskStretchLru.erase(std::remove(mDiskStretchLru.begin(), mDiskStretchLru.end(), key), mDiskStretchLru.end());
    mDiskStretchLru.push_back(key);
    // Not trimmed here: a stretch just finished is not played by anyone YET, and must
    // not be taken for a spare. The sync that hands it to its region trims after.
}

void AudioEngine::trimDiskSparesLocked() {
    std::set<std::string> playing;
    for (const auto& [regionId, pin] : mDiskInUse) playing.insert(pin.first);
    auto spareBytes = [&] {
        uint64_t total = 0;
        for (const auto& [key, render] : mDiskStretches)
            if (render && !playing.count(key)) total += render->bytesOnDisk();
        return total;
    };
    // Oldest first. Called after a sync, when every stretch a region plays is pinned.
    for (size_t i = 0; i < mDiskStretchLru.size() && spareBytes() > mDiskSpareBudgetBytes;) {
        const std::string key = mDiskStretchLru[i];
        if (playing.count(key)) { ++i; continue; }
        mDiskStretches.erase(key);
        mDiskStretchLru.erase(mDiskStretchLru.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

void AudioEngine::setDerivedCacheBudgetBytes(uint64_t bytes) {
    juce::ScopedLock sl(mStretchCacheLock);
    mDerivedCacheBudgetBytes = bytes;
}

uint64_t AudioEngine::getDerivedCacheBudgetBytes() const {
    juce::ScopedLock sl(mStretchCacheLock);
    return mDerivedCacheBudgetBytes;
}

void AudioEngine::setCommitAvailableProbeForTesting(std::function<std::optional<uint64_t>()> probe) {
    juce::ScopedLock sl(mStretchCacheLock);
    mCommitAvailableProbe = std::move(probe);
}

std::string AudioEngine::getMediaRefusal(const std::string& filePath) const {
    juce::ScopedLock sl(mStretchCacheLock);
    auto it = mMediaRefusals.find(filePath);
    return it == mMediaRefusals.end() ? std::string() : it->second;
}

void AudioEngine::noteMediaRefusal(const std::string& path, const std::string& sentence) {
    juce::ScopedLock sl(mStretchCacheLock);
    mMediaRefusals[path] = sentence;
    mLastMediaRefusal = sentence;
}

std::string AudioEngine::mediaAdmissionRefusal(const juce::File& file, uint64_t neededBytes) const {
    std::function<std::optional<uint64_t>()> probe;
    {
        juce::ScopedLock sl(mStretchCacheLock);
        probe = mCommitAvailableProbe;
    }
    const auto available = probe ? probe() : measureProcessMemory().commitAvailable;
    if (!available) return {}; // unknown never refuses: a failed query is not "0 free"
    const uint64_t reserve = ResourceBudget{}.commitReserveBytes;
    if (neededBytes + reserve <= *available) return {};
    return file.getFileName().toStdString() + " needs " + formatBytesForPerson(neededBytes)
        + " of memory to play and this computer has " + formatBytesForPerson(*available)
        + " free, so Tocco left it silent instead of risking a freeze. Close other programs,"
          " or freeze or shorten tracks, then reopen the song.";
}

EngineMemoryCounters AudioEngine::getMemoryCounters() const {
    EngineMemoryCounters c;
    std::set<const juce::AudioBuffer<float>*> counted;
    if (const auto* state = mAudioSnapshotHandler.getLatest()) {
        for (const auto& [path, buf] : state->fileBuffers) {
            if (!buf || !counted.insert(buf.get()).second) continue;
            c.decodedMediaBytes += bufferBytes(*buf);
            ++c.decodedFiles;
        }
        for (const auto& region : state->regions)
            // A stretched region on a streamed file (Q6) is in neither: it plays a render,
            // which the derived-cache lines report. Counting it here would put it on the
            // "loaded into memory" line, beside no file.
            if (state->fileBuffers.count(region.filePath) != 0
                || (state->regionStreams.count(region.regionId) != 0 && state->diskStretches.count(region.regionId) == 0))
                ++c.regionsReferencingMedia;
        countStreams(*state, c);
    }
    c.streamFellBehind += mRetiredFellBehind;
    c.streamJumpWaits += mRetiredJumpWaits;
    juce::ScopedLock sl(mStretchCacheLock);
    for (const auto& [key, buf] : mStretchedBufferCache) {
        if (!buf || !counted.insert(buf.get()).second) continue;
        c.derivedCacheBytes += bufferBytes(*buf);
        ++c.derivedCacheEntries;
    }
    c.derivedCacheBudget = mDerivedCacheBudgetBytes;
    for (const auto& [key, render] : mDiskStretches) {
        if (!render) continue;
        c.derivedOnDiskBytes += render->bytesOnDisk();
        ++c.derivedOnDiskEntries;
    }
    c.diskRenderFailures = mDiskRenderFailures;
    c.lastDiskRenderFailure = mLastDiskRenderFailure;
    // Left the cache but a snapshot still plays it: NOT reclaimed yet.
    for (const auto& weak : mEvictedDerived)
        if (auto buf = weak.lock(); buf && counted.insert(buf.get()).second) c.heldAfterEvictionBytes += bufferBytes(*buf);
    c.retiredSnapshotsPending = mAudioSnapshotHandler.getRetireQueueSize();
    c.leakedSnapshots = mAudioSnapshotHandler.getNumLeakedSnapshots();
    c.mediaRefusals = mMediaRefusals.size();
    c.lastRefusal = mLastMediaRefusal;
    return c;
}

// ---------------------------------------------------------------------------
// F53 s2: long audio is streamed through read-ahead windows (MediaStream.h)
// ---------------------------------------------------------------------------

void AudioEngine::setStreamingThresholdBytes(uint64_t bytes) { mStreamingThresholdBytes = bytes; }

void AudioEngine::setStreamWindowSeconds(double seconds) {
    // Under 50 ms the reader would be racing every block; over a minute the window
    // stops saving memory. Either end is a mistake, not a setting.
    mStreamWindowSeconds = std::clamp(seconds, 0.05, 60.0);
    mActiveWindowSeconds = mStreamWindowSeconds;
}

double AudioEngine::chooseWindowSeconds(size_t simultaneousRegions) const {
    // Windows may take at most half the decoded-audio budget. Halving from the chosen
    // length (4 s) down to 1 s: 255 one-minute tracks at once get 2-s windows (~365 MB)
    // instead of 4-s ones (~630 MB). Never under 1 s by this rule -- below that the
    // reader would refill hundreds of windows several times a second.
    // (Stated for 48 kHz stereo, the common case; the reserve is arithmetic, not a measurement.)
    double seconds = mStreamWindowSeconds;
    const uint64_t half = mDecodedBudgetBytes / 2;
    while (seconds > 1.0
           && static_cast<uint64_t>(simultaneousRegions) * MediaStream::awakeBytesFor(seconds, 48000.0, 2) > half)
        seconds = std::max(1.0, seconds / 2.0);
    return seconds;
}

void AudioEngine::setStreamingThresholdForNewEngines(uint64_t bytes) {
    gStreamingThresholdForNewEngines.store(bytes, std::memory_order_relaxed);
}

uint64_t AudioEngine::getStreamingThresholdForNewEngines() {
    return gStreamingThresholdForNewEngines.load(std::memory_order_relaxed);
}

void AudioEngine::setMediaReadAheadThreadEnabledForTesting(bool enabled) { mReadAheadThreadEnabled = enabled; }

bool AudioEngine::regionPlaysAtNativeSpeed(const EngineAudioRegion& r, double fileSR, int fileSamples) const {
    // The SAME questions the stretch loop in updateAudioRegions asks, in its order,
    // answering "is anything stretched?". A tempo STAMP is not a stretch: a song
    // dropped in with no tempo in its name is stamped with the song's own tempo
    // ("already matches") and plays at native speed. The first rule here treated
    // every stamp as a stretch, so Sowily's own 3-minute song never streamed --
    // found by reading his live app, 2026-09-28.
    // F53 s4 (Q6): the questions now live in regionStretchNeed, which the stretch loop
    // itself calls -- one copy, so this cannot drift from what the loop does.
    const double semitones = static_cast<double>(r.transposeSemitones)
        + (r.projectTransposeApplied ? 0 : static_cast<double>(mProjectTranspose.load(std::memory_order_relaxed)));
    return regionStretchNeed(r, mTimeConverter, getBpm(), semitones, fileSR, fileSamples, {}).kind
        == RegionStretchNeed::Kind::Native;
}

void AudioEngine::adoptStreamedFile(const std::string& path, juce::AudioFormatReader& reader,
                                    const std::string& revision, EngineAudioState& snapshot) {
    snapshot.fileSampleRates[path] = reader.sampleRate;
    snapshot.streamedLengths[path] = reader.lengthInSamples;
    mStreamedRevisions[path] = revision;
    auto& entry = mOverviews[path];
    if (entry.revision != revision || entry.overview == nullptr) {
        // Reads the file once, in chunks, to summarise it -- the same disk work the
        // old whole decode did, without keeping the audio.
        std::string why;
        auto overview = buildWaveformOverview(reader, why);
        entry.revision = revision;
        entry.overview = overview.numFrames > 0 ? std::make_shared<const WaveformOverview>(std::move(overview)) : nullptr;
    }
    snapshot.overviews[path] = entry.overview;
    juce::ScopedLock sl(mStretchCacheLock);
    mMediaRefusals.erase(path);
}

void AudioEngine::attachRegionStreams(EngineAudioState& snapshot) {
    std::set<std::string> live;
    for (const auto& region : snapshot.regions) {
        // F53 s4: a region whose stretch waits on disk reads THAT file through its window.
        std::shared_ptr<DiskRender> stretch;
        if (auto d = snapshot.diskStretches.find(region.regionId); d != snapshot.diskStretches.end()) stretch = d->second;
        if (!stretch && snapshot.streamedLengths.count(region.filePath) == 0) continue;
        // F53 s4 (Q6): a stretched region plays its stretch, not the file; a window
        // for it would be memory read for nothing (and would win in resolvedRegions).
        if (!stretch && snapshot.stretchedBuffers.count(region.regionId) != 0) continue;
        const std::string path = stretch ? stretch->file().getFullPathName().toStdString() : region.filePath;
        const std::string revision = stretch ? std::string("stretch") : mStreamedRevisions[region.filePath];
        const double rate = stretch ? stretch->sampleRate() : snapshot.fileSampleRates[region.filePath];
        auto& entry = mRegionStreams[region.regionId];
        // Keep a live window across edits: re-opening it would cost a disk read
        // and a gap. Open a new one only for a different file, a changed file, or
        // one that stopped reading (it may read again now). A new stretch is a new file.
        // F73: and one sized for a different song (the song grew past what its windows
        // can afford, or shrank back): a song built track by track would otherwise keep
        // its first tracks' big windows for good.
        if (!entry.stream || entry.path != path || entry.revision != revision || entry.stream->hasFailed()
            || entry.windowSeconds != mActiveWindowSeconds) {
            retireStream(entry.stream);
            entry = {path, revision, openRegionStream(region, path, rate, stretch), mActiveWindowSeconds};
        }
        live.insert(region.regionId);
        if (entry.stream) snapshot.regionStreams[region.regionId] = entry.stream;
    }
    for (auto it = mRegionStreams.begin(); it != mRegionStreams.end();) {
        if (live.count(it->first) != 0) { ++it; continue; }
        retireStream(it->second.stream); // old snapshots still hold it until the audio thread lets go
        it = mRegionStreams.erase(it);
    }
    for (auto it = mOverviews.begin(); it != mOverviews.end();)
        it = snapshot.streamedLengths.count(it->first) ? std::next(it) : mOverviews.erase(it);
    for (auto it = mStreamedRevisions.begin(); it != mStreamedRevisions.end();)
        it = snapshot.streamedLengths.count(it->first) ? std::next(it) : mStreamedRevisions.erase(it);
}

std::shared_ptr<MediaStream> AudioEngine::openRegionStream(const EngineAudioRegion& region, const std::string& path,
                                                           double fileSR, std::shared_ptr<DiskRender> stretch) {
    juce::File file(path);
    if (!juce::File::isAbsolutePath(path))
        file = juce::File::getCurrentWorkingDirectory().getChildFile(path);
    // An export must wait for the disk rather than write silence: offline engines block.
    const auto mode = mIsOffline ? MediaStream::Mode::Blocking : MediaStream::Mode::RealTime;
    // F53 s4 (Q5): a region playback will not reach soon opens with no window; the
    // reader sets one aside when playback comes near. Opening a hundred regions no
    // longer reads a hundred windows here, on the message thread.
    // F73: an export opens every stream parked; prepareStreamsForOfflineBlock wakes each
    // as the render reaches it and lets it go after.
    const bool parked = mode == MediaStream::Mode::Blocking
        || !timelineReachesSoon(region.startBeat, region.startBeat + region.lengthBeats, timelineNow());
    const bool stretched = stretch != nullptr;
    std::string why;
    auto stream = MediaStream::open(mFormatManager, file, mActiveWindowSeconds,   // F73: sized for the song
                                    firstFrameFor(region, fileSR, stretched), mode, why, parked);
    if (stream == nullptr) {
        juce::ScopedLock sl(mStretchCacheLock);
        mLastMediaRefusal = mMediaRefusals[region.filePath] = why;
        return nullptr;
    }
    if (mode == MediaStream::Mode::RealTime) setStreamWakeSpan(*stream, region, fileSR, stretched);
    // Before anyone else can hold the window: it keeps its stretch file alive until closed.
    if (stretch) stream->holdWhileOpen(std::move(stretch));
    if (mode == MediaStream::Mode::RealTime && mReadAheadThreadEnabled) {
        if (!mStreamService) mStreamService = std::make_unique<MediaStreamService>([this] { return timelineNow(); });
        mStreamService->add(stream);
    }
    return stream;
}

TimelineNow AudioEngine::timelineNow() const {
    TimelineNow now;
    now.playheadBeat = getPlayheadBeats();
    // Ask the tempo map (not the audio view: that one is the audio thread's alone).
    now.aheadBeats = mTimeConverter.advanceSeconds(now.playheadBeat, kWakeHorizonSeconds) - now.playheadBeat;
    now.cycling = isCycleEnabled();
    now.cycleStartBeat = getCycleStartBeat();
    now.cycleEndBeat = getCycleEndBeat();
    return now;
}

void AudioEngine::setStreamWakeSpan(MediaStream& stream, const EngineAudioRegion& region, double fileSR,
                                    bool stretched) const {
    // Woken early, a window fills from where playback will ENTER the region: the cycle
    // wrap point when it has one, else where the region begins.
    const int64_t cue = cueFrameFor(region, fileSR, stretched);
    const int64_t wake = cue >= 0 ? cue : frameAtBeat(region, fileSR, region.startBeat, stretched);
    stream.setWakeSpan(region.startBeat, region.startBeat + region.lengthBeats, wake);
}

int64_t AudioEngine::firstFrameFor(const EngineAudioRegion& region, double fileSR, bool stretched) const {
    // Where the region's audio begins in the file -- or, when the playhead is
    // already inside the region, where it will be read from first. Only a starting
    // guess: if it is off, the first block is a jump and the window moves.
    return frameAtBeat(region, fileSR, getPlayheadBeats(), stretched);
}

int64_t AudioEngine::frameAtBeat(const EngineAudioRegion& region, double fileSR, double beat, bool stretched) const {
    const auto view = mTimeConverter.audioView();
    const double fileBpm = region.loopOriginalBpm > 0.0 ? region.loopOriginalBpm : view.bpmAtBeat(region.startBeat);
    // Same expression as renderRegionFrom's clip start, so the two cannot disagree. A
    // stretch was built from the clip window, so it begins where the region begins
    // (clipStartFileSamplesFor says the same) and is laid out in timeline seconds.
    double frames = (!stretched && fileBpm > 0.0) ? region.clipStartBeat * (60.0 / fileBpm) * fileSR : 0.0;
    if (!stretched && !region.capturedTempoMap.events.empty())
        frames = region.capturedTempoMap.beatsToSeconds(region.clipStartBeat, fileBpm) * fileSR;
    // A region played from its recording at another tempo (the preview while its stretch
    // is made) walks the file faster or slower -- regionBlockFor's ratio, the same way.
    const double regionBpm = view.bpmAtBeat(region.startBeat);
    const double speed = (!stretched && region.capturedTempoMap.events.empty() && region.loopBpmPolicy != "ignore"
        && region.loopOriginalBpm > 0.0 && regionBpm > 10.0) ? regionBpm / region.loopOriginalBpm : 1.0;
    if (beat > region.startBeat && beat < region.startBeat + region.lengthBeats)
        frames += view.beatsToSecondsSpan(region.startBeat, beat) * fileSR * speed;
    return static_cast<int64_t>(std::floor(std::max(0.0, frames)));
}

int64_t AudioEngine::cueFrameFor(const EngineAudioRegion& region, double fileSR, bool stretched) const {
    // Where playback will jump back INTO this region. With a cycle: the cycle start
    // when the region spans it, the region's own start when it begins inside the
    // cycle, nowhere otherwise. Without one: its start (playing it again).
    const double cs = getCycleStartBeat();
    const double ce = getCycleEndBeat();
    const double end = region.startBeat + region.lengthBeats;
    if (isCycleEnabled() && ce - cs >= 0.25) { // processBlock ignores shorter cycles
        if (region.startBeat <= cs && cs < end) return frameAtBeat(region, fileSR, cs, stretched);
        if (cs < region.startBeat && region.startBeat < ce) return frameAtBeat(region, fileSR, region.startBeat, stretched);
        return -1;
    }
    return frameAtBeat(region, fileSR, region.startBeat, stretched);
}

void AudioEngine::updateStreamCues() {
    // Reads the published snapshot (immutable); each stream takes its cue atomically.
    const auto* state = mAudioSnapshotHandler.getLatest();
    if (state == nullptr || state->resolvedRegions.size() != state->regions.size()) return;
    for (size_t i = 0; i < state->regions.size(); ++i) {
        const auto& resolved = state->resolvedRegions[i];
        if (resolved.stream == nullptr) continue;
        const double fileSR = resolved.fileSampleRate > 0.0 ? resolved.fileSampleRate : getSampleRate();
        resolved.stream->setCuePoint(cueFrameFor(state->regions[i], fileSR, resolved.hasStretched));
        if (!mIsOffline) setStreamWakeSpan(*resolved.stream, state->regions[i], fileSR, resolved.hasStretched);
    }
}

void AudioEngine::retireStream(const std::shared_ptr<MediaStream>& stream) {
    if (!stream) return;
    // Its dropouts happened; closing the window must not make them disappear.
    mRetiredFellBehind += stream->fellBehindCount();
    mRetiredJumpWaits += stream->jumpWaitCount();
}

void AudioEngine::countStreams(const EngineAudioState& state, EngineMemoryCounters& c) {
    for (const auto& [regionId, stream] : state.regionStreams) {
        if (!stream) continue;
        if (state.diskStretches.count(regionId) != 0) ++c.diskStretchRegions; // reads its stretch, not its file
        else ++c.streamingRegions;
        c.streamWindowBytes += stream->bytes();
        c.streamFellBehind += stream->fellBehindCount();
        c.streamJumpWaits += stream->jumpWaitCount();
        if (stream->hasFailed()) {
            ++c.streamFailures;
            c.lastStreamFailure = stream->failureReason();
        }
    }
    c.streamedFiles = state.streamedLengths.size();
    for (const auto& [path, overview] : state.overviews)
        if (overview) c.waveformOverviewBytes += overview->bytes();
}

std::shared_ptr<const WaveformOverview> AudioEngine::getWaveformOverview(const std::string& filePath) const {
    const auto* state = mAudioSnapshotHandler.getLatest();
    if (state == nullptr) return nullptr;
    auto it = state->overviews.find(filePath);
    return it != state->overviews.end() ? it->second : nullptr;
}

int64_t AudioEngine::getAudioFileLengthFrames(const std::string& filePath) const {
    const auto* state = mAudioSnapshotHandler.getLatest();
    if (state == nullptr) return -1;
    if (auto it = state->fileBuffers.find(filePath); it != state->fileBuffers.end() && it->second)
        return it->second->getNumSamples();
    if (auto it = state->streamedLengths.find(filePath); it != state->streamedLengths.end()) return it->second;
    return -1;
}

std::string AudioEngine::getStreamFailure() const {
    const auto* state = mAudioSnapshotHandler.getLatest();
    if (state == nullptr) return {};
    for (const auto& [regionId, stream] : state->regionStreams)
        if (stream && stream->hasFailed()) return stream->failureReason();
    return {};
}

size_t AudioEngine::serviceMediaStreamsForTesting() {
    const auto* state = mAudioSnapshotHandler.getLatest();
    if (state == nullptr) return 0;
    size_t steps = 0;
    // One look ahead (Q5), then the reader's work -- what one pass of the real thread does.
    const TimelineNow now = timelineNow();
    for (const auto& [regionId, stream] : state->regionStreams)
        if (stream) stream->planAhead(now);
    for (const auto& [regionId, stream] : state->regionStreams)
        while (stream && stream->service()) ++steps;
    return steps;
}

void AudioEngine::setUnderrunProbe(std::function<int()> probe) {
    juce::ScopedLock sl(mStretchCacheLock);
    mUnderrunProbe = std::move(probe);
}

ResourceReport AudioEngine::buildResourceReport() const {
    ResourceReport r;
    r.process = measureProcessMemory();
    r.engine = getMemoryCounters();
    r.sampleRate = getSampleRate();
    r.blockSize = getBlockSize();
    std::function<int()> probe;
    {
        juce::ScopedLock sl(mStretchCacheLock);
        probe = mUnderrunProbe;
    }
    r.underruns = probe ? probe() : -1;
    // F73: say what that count counts. The device is asked only on the message thread.
    if (mDeviceManager != nullptr && juce::MessageManager::existsAndIsCurrentThread())
        r.deviceDropoutCountMeans = describeAudioDevice(mDeviceManager).dropoutCountMeans;
    r.callback = mCallbackTiming.snapshot();
    r.messageThread = messageThreadWatch().snapshot();
    r.engine.preparedStrips = static_cast<size_t>(getPreparedStripCount());
    r.engine.loadedInstruments = static_cast<size_t>(getLoadedInstrumentCount());
    r.engine.instrumentBytes = heldInstrumentBytes();
    return r;
}

void AudioEngine::pruneEvictedDerived() {
    juce::ScopedLock sl(mStretchCacheLock);
    mEvictedDerived.erase(std::remove_if(mEvictedDerived.begin(), mEvictedDerived.end(),
        [](const std::weak_ptr<juce::AudioBuffer<float>>& w) { return w.expired(); }), mEvictedDerived.end());
}

void AudioEngine::clearStretchCache() {
    juce::ScopedLock sl(mStretchCacheLock);
    for (const auto& [key, buf] : mStretchedBufferCache) mEvictedDerived.push_back(buf);
    mStretchedBufferCache.clear();
    mStretchedCacheLruKeys.clear();
    mDiskStretches.clear(); // a stretch still playing is held by its region and window
    mDiskStretchLru.clear();
    mRegionStretchStatuses.clear();
}

// ============================================================================
// F48 s1: TIMING RENDERS
//
// The lifecycle of one timing edit, start to sound:
//   updateAudioRegions -> resolveTimingRegion: works out the render this region
//     needs (its KEY). Cached -> play it. Offline engine -> render it right now.
//     Otherwise -> scheduleTimingRender puts it on the JobQueue, and the region
//     keeps playing whatever it played last (or plays unedited if it never had
//     an edit), with status Pending.
//   the job finishes on the worker -> result goes in mTimingInbox -> the live
//     app is woken on the message thread -> installPreparedTimingRenders caches
//     it and republishes. A region plays a render only if its key is the one it
//     wants NOW, so a render of an edit that has since moved can never win.
// ============================================================================

StretchStatus AudioEngine::getRegionTimingStatus(const std::string& regionId) const {
    juce::ScopedLock sl(mStretchCacheLock);
    return songRegionStatus(mAudioSnapshotHandler.getLatest(), mRegionTimingStatuses, regionId);
}

namespace {
/** Timing may retain an older derivative; its direction is not the new request. */
AudioEngine::RegionPlaybackReadout timingPlaybackReadout(const AudioEngine& engine,
    const std::string& id, StretchStatus status, bool reversed, bool rendered, StretchStatus stretch) {
    AudioEngine::RegionPlaybackReadout result; result.status = status;
    if (status == StretchStatus::Ready) {
        result.message = reversed ? "Reverse and timing are ready; playing the reversed edited version."
                                  : "Timing: the edited version is playing.";
        return result;
    }
    result.preview = status == StretchStatus::Pending && rendered ? "previous_version"
        : rendered && stretch == StretchStatus::Ready ? (reversed ? "reverse_without_timing" : "tempo_fit_without_timing") : "forward";
    const std::string playing = result.preview == "previous_version" ? "the previous rendered version"
        : result.preview == "reverse_without_timing" ? "a reversed preview without the requested timing edit"
        : result.preview == "tempo_fit_without_timing" ? "a tempo-fit preview without the requested timing edit" : "a forward preview";
    result.message = std::string(status == StretchStatus::Pending ? "Preparing the requested edit; playing " : "Timing preparation failed; playing ")
        + playing + ".";
    if (status == StretchStatus::Failed) result.message += " " + engine.getRegionTimingMessage(id);
    return result;
}
} // namespace

AudioEngine::RegionPlaybackReadout AudioEngine::getRegionPlaybackReadout(const std::string& id, bool reverseRequested) const {
    const auto* snapshot = mAudioSnapshotHandler.getLatest();
    if (!snapshot) return {StretchStatus::None, "unavailable", "Playback status is unavailable until the song updates."};
    const auto region = std::find_if(snapshot->regions.begin(), snapshot->regions.end(),
        [&](const auto& item) { return item.regionId == id; });
    if (region == snapshot->regions.end()) return {StretchStatus::None, "unavailable", "This region has no prepared playback state."};
    if (region->reversed != reverseRequested)
        return {StretchStatus::Pending, "previous_region", "Reverse setting changed; the previous region state plays until the song updates."};
    const auto timing = getRegionTimingStatus(id), stretch = getRegionStretchStatus(id);
    const bool rendered = snapshot->stretchedBuffers.count(id) || snapshot->diskStretches.count(id);
    if (timing != StretchStatus::None) return timingPlaybackReadout(*this, id, timing, region->reversed, rendered, stretch);
    if (stretch != StretchStatus::None)
        return {stretch, stretch == StretchStatus::Ready ? "none" : "forward", getRegionStretchStatusMessage(id)};
    if (reverseRequested) return {StretchStatus::None, "unprepared", "Reverse requested; no reversed version is ready. The source may be unavailable."};
    return {StretchStatus::None, "none", "Timing: this take plays exactly as recorded."};
}

std::string AudioEngine::getRegionTimingMessage(const std::string& regionId) const {
    juce::ScopedLock sl(mStretchCacheLock);
    auto it = mRegionTimingMessages.find(regionId);
    return it == mRegionTimingMessages.end() ? std::string() : it->second;
}

size_t AudioEngine::getTimingRendersInFlight() const {
    juce::ScopedLock sl(mStretchCacheLock);
    size_t n = 0;
    for (const auto& [regionId, job] : mTimingJobs) if (!job.second.empty()) ++n;
    return n;
}

std::shared_ptr<juce::AudioBuffer<float>> AudioEngine::getRegionPreparedBuffer(const std::string& regionId) const {
    const auto* latest = mAudioSnapshotHandler.getLatest();
    if (latest == nullptr) return nullptr;
    auto it = latest->stretchedBuffers.find(regionId);
    return it == latest->stretchedBuffers.end() ? nullptr : it->second;
}

void AudioEngine::setRegionTiming(const std::string& regionId, StretchStatus status, std::string message) {
    mRegionTimingStatuses[regionId] = status;
    if (message.empty()) mRegionTimingMessages.erase(regionId);
    else mRegionTimingMessages[regionId] = std::move(message);
}

/** A region that no longer has timing edits (reset, or its take changed): forget
    what it last played, so a NEW edit later never starts from an old edit's audio. */
void AudioEngine::retireTiming(const std::string& regionId) {
    setRegionTiming(regionId, StretchStatus::None, {});
    mTimingLastPlayed.erase(regionId);
    mTimingWantedKey.erase(regionId);
    if (auto job = mTimingJobs.find(regionId); job != mTimingJobs.end()) {
        if (!job->second.second.empty()) JobQueue::getSharedJobQueue().cancelJob(job->second.second);
        mTimingJobs.erase(job);
    }
}

void AudioEngine::forgetTimingRegions(const std::set<std::string>& activeRegionIds) {
    auto prune = [&activeRegionIds](auto& map) {
        for (auto it = map.begin(); it != map.end();) {
            it = activeRegionIds.count(it->first) ? std::next(it) : map.erase(it);
        }
    };
    prune(mRegionTimingStatuses);
    prune(mRegionTimingMessages);
    prune(mTimingWantedKey);
    prune(mTimingLastPlayed);
    for (auto it = mTimingJobs.begin(); it != mTimingJobs.end();) {
        if (activeRegionIds.count(it->first)) { ++it; continue; }
        if (!it->second.second.empty()) JobQueue::getSharedJobQueue().cancelJob(it->second.second);
        it = mTimingJobs.erase(it);
    }
}

/** A content hash of a decoded recording, remembered per file for as long as that
    exact buffer is loaded. It is the "source hash" in the cache key: two files at
    the same path with different audio must never share a render. FNV-1a over the
    samples; ~70 ms for a 3-minute stereo take, once per load, not per edit. */
uint64_t AudioEngine::timingSourceHash(const std::string& filePath, const std::shared_ptr<juce::AudioBuffer<float>>& buffer) {
    auto& memo = mTimingSourceHashes[filePath];
    if (auto held = memo.buffer.lock(); held == buffer && memo.hash != 0) return memo.hash;
    uint64_t h = 1469598103934665603ULL;
    for (int c = 0; c < buffer->getNumChannels(); ++c) {
        const auto* bytes = reinterpret_cast<const unsigned char*>(buffer->getReadPointer(c));
        const size_t n = static_cast<size_t>(buffer->getNumSamples()) * sizeof(float);
        for (size_t i = 0; i < n; ++i) { h ^= bytes[i]; h *= 1099511628211ULL; }
    }
    memo = {buffer, h == 0 ? 1 : h};
    return memo.hash;
}

/** Build the render request for a region, or return a refusal sentence (request untouched). */
std::string AudioEngine::buildTimingRequestKey(const EngineAudioRegion& region, const std::shared_ptr<juce::AudioBuffer<float>>& fileBuf,
                                               double fileSR, TimingRenderRequest& out) {
    const auto& map = region.timingMap;
    if (map.sourceLengthSamples != fileBuf->getNumSamples() || std::abs(map.sourceSampleRate - fileSR) > 0.5) {
        return "The recording under this take is not the one its timing edits were made against (it now holds "
               + std::to_string(fileBuf->getNumSamples()) + " samples at " + juce::String(fileSR, 0).toStdString()
               + " Hz, the edits expect " + std::to_string(map.sourceLengthSamples) + "). The take plays unedited.";
    }
    const TempoMap tempo = mTimeConverter.getTempoMap();
    const double bpm = getBpm();
    const auto frame = timingFrameWithMap(timingFrameFor(region.startBeat, region.lengthBeats, region.clipStartBeat,
                                                         region.loopOriginalBpm, region.loopEnabled, tempo, bpm, &region.capturedTempoMap), map);
    if (auto check = validateTimingMap(map, frame, tempo, bpm); !check.ok) return check.reason;
    out.segments = buildTimingSegments(map, frame, tempo, bpm, fileSR);
    if (out.segments.empty()) return "This take's timing edits produce no audio to play.";
    out.source = fileBuf;
    out.fileRate = fileSR;
    out.semitones = static_cast<double>(region.transposeSemitones) + (region.projectTransposeApplied ? 0 : static_cast<double>(mProjectTranspose.load(std::memory_order_relaxed)));
    out.pitchChanges = region.pitchChanges;
    char key[256];
    std::snprintf(key, sizeof(key), "timing|%016llx|%lld|%.3f|%016llx|%.4f|%s",
                  static_cast<unsigned long long>(timingSourceHash(region.filePath, fileBuf)),
                  static_cast<long long>(fileBuf->getNumSamples()), fileSR,
                  static_cast<unsigned long long>(timingFingerprint(map, tempo, region.startBeat, bpm)),
                  out.semitones, region.filePath.c_str());
    out.cacheKey = key;
    out.cacheKey += songPitchIdentity(out.pitchChanges);
    out.reversed = region.reversed;
    out.shortWindow = region.timingShortWindow;
    if (out.shortWindow) out.cacheKey += "|short-window";
    if (out.reversed) out.cacheKey += "|reverse";
    return {};
}

bool AudioEngine::resolveTimingRegion(const EngineAudioRegion& region, const std::shared_ptr<juce::AudioBuffer<float>>& fileBuf,
                                      double fileSR, EngineAudioState& snapshot) {
    const std::string& id = region.regionId;
    TimingRenderRequest request;
    const auto refusal = buildTimingRequestKey(region, fileBuf, fileSR, request);
    if (refusal.empty()) mDerivedSourceFile[request.cacheKey] = region.filePath;
    if (!refusal.empty()) {
        setRegionTiming(id, StretchStatus::Failed, refusal);
        mTimingLastPlayed.erase(id);
        // F48 s4: a render still being prepared for what this region wanted a moment ago
        // (say, before a tempo change that pushed a part past 2x) is wanted by nobody now.
        cancelUnwantedTimingJob(id, {});
        return false;
    }
    mTimingWantedKey[id] = request.cacheKey;
    if (auto failed = mTimingFailedKeys.find(request.cacheKey); failed != mTimingFailedKeys.end()) {
        setRegionTiming(id, StretchStatus::Failed, failed->second + " The take plays unedited.");
        cancelUnwantedTimingJob(id, request.cacheKey);
        return false;
    }
    if (mStretchedBufferCache.find(request.cacheKey) == mStretchedBufferCache.end()) {
        // F53 s4 (Q4): the live song's render of this very take, if it holds one.
        if (auto shared = SharedMediaShelf::instance().findDerived(request.cacheKey, fileBuf))
            storeTimingRender(request.cacheKey, shared);
    }
    if (mIsOffline && mStretchedBufferCache.find(request.cacheKey) == mStretchedBufferCache.end()) {
        // An export is not a preview: it waits for the edit rather than rendering
        // the take as it was recorded.
        auto result = renderTimingMap(request);
        if (!result.buffer) { setRegionTiming(id, StretchStatus::Failed, result.error); return false; }
        storeTimingRender(request.cacheKey, result.buffer);
    }
    if (auto hit = mStretchedBufferCache.find(request.cacheKey); hit != mStretchedBufferCache.end() && hit->second) {
        SharedMediaShelf::instance().offerDerived(request.cacheKey, fileBuf, hit->second);
        snapshot.stretchedBuffers[id] = hit->second;
        mTimingLastPlayed[id] = hit->second;
        setRegionTiming(id, StretchStatus::Ready, {});
        cancelUnwantedTimingJob(id, request.cacheKey);
        return true;
    }
    scheduleTimingRender(request, id);
    setRegionTiming(id, StretchStatus::Pending, "Preparing the timing edit...");
    auto previous = mTimingLastPlayed.find(id);
    if (previous == mTimingLastPlayed.end()) return false; // never edited before: plays as recorded meanwhile
    snapshot.stretchedBuffers[id] = previous->second;      // keeps playing the last version it had
    return true;
}

/** F48 s4: the region already has what it wants (Undo went back to a version that is
    still cached), so a render still being prepared for a newer edit is wanted by
    nobody. Before this, it ran to the end, was cached, and republished the engine
    for nothing -- on a 3-minute take, seconds of the one shared worker. */
void AudioEngine::cancelUnwantedTimingJob(const std::string& regionId, const std::string& wantedKey) {
    auto job = mTimingJobs.find(regionId);
    if (job == mTimingJobs.end() || job->second.second.empty() || job->second.first == wantedKey) return;
    JobQueue::getSharedJobQueue().cancelJob(job->second.second);
    job->second.second.clear();
}

void AudioEngine::storeTimingRender(const std::string& key, std::shared_ptr<juce::AudioBuffer<float>> buffer) {
    storeDerived(key, std::move(buffer));
}

/** Hand a finished render to the message thread, if the engine is still there. */
void AudioEngine::postTimingResult(const std::weak_ptr<TimingRenderInbox>& weak, const std::string& key,
                      TimingRenderResult result, std::shared_ptr<DiskRender> onDisk, std::string diskRefusal) {
    auto inbox = weak.lock();
    if (!inbox) return;
    {
        std::lock_guard<std::mutex> lock(inbox->mutex);
        if (onDisk) inbox->readyOnDisk.emplace_back(key, std::move(onDisk));
        else if (result.buffer) inbox->ready.emplace_back(key, result.buffer);
        else inbox->failed.emplace_back(key, result.error, result.cancelled);
        if (!diskRefusal.empty()) inbox->diskRefusals.push_back(std::move(diskRefusal));
    }
    if (juce::JUCEApplicationBase::getInstance() == nullptr) return; // headless: the test installs
    juce::MessageManager::callAsync([weak]() {
        auto alive = weak.lock();
        if (!alive) return;
        std::function<void()> wake;
        { std::lock_guard<std::mutex> lock(alive->mutex); wake = alive->wake; }
        if (wake) wake();
    });
}

void AudioEngine::scheduleTimingRender(const TimingRenderRequest& request, const std::string& regionId) {
    auto& slot = mTimingJobs[regionId];
    if (slot.first == request.cacheKey && !slot.second.empty()) return; // already being prepared
    // The region wants a different edit now: the old render is cancelled, and even
    // if it finishes first it is only cached, never played (resolveTimingRegion).
    if (!slot.second.empty()) JobQueue::getSharedJobQueue().cancelJob(slot.second);
    std::weak_ptr<TimingRenderInbox> weak = mTimingInbox;
    auto work = [request, weak](std::function<bool()> isCancelled, std::function<void(float)> progress,
                                std::string& outError, std::string& outRef) {
        TimingRenderResult result = renderTimingMap(request, isCancelled, progress);
        outError = result.error;
        outRef = request.cacheKey;
        const bool ok = result.buffer != nullptr;
        postTimingResult(weak, request.cacheKey, std::move(result));
        return ok;
    };
    const int costSec = std::max(1, static_cast<int>(request.segments.back().outStart / std::max(1.0, request.fileRate) / 20.0));
    slot = {request.cacheKey, JobQueue::getSharedJobQueue().enqueue("timing_render", "Preparing a timing edit", costSec, work)};
}

/** F53 s4: one tempo stretch as a job. The file buffer is shared (held until the job
    ends); the result goes through the same inbox as a timing render, is cached under
    `cacheKey`, and the next sync finds it. A newer tempo for the same region cancels
    an older job that has not started (a running stretch cannot stop part way). */
void AudioEngine::scheduleTempoStretch(const std::string& regionId, const std::string& cacheKey, StretchSource source,
                                       double seconds, double fileSR, std::vector<std::pair<int, int>> segments,
                                       double semitones, int startSample, uint64_t diskThresholdBytes, bool reversed,
                                       std::vector<std::pair<double, double>> pitchChanges) {
    auto& slot = mStretchJobs[regionId];
    if (slot.first == cacheKey && !slot.second.empty()) {
        // Already being prepared -- unless that job ended without a result (cancelled
        // from the Jobs drawer before it ran): then it is asked for again below.
        Job job;
        const bool live = JobQueue::getSharedJobQueue().getJob(slot.second, job)
            && (job.status == JobStatus::Queued || job.status == JobStatus::Running);
        if (live) return;
        slot.second.clear();
    }
    if (!slot.second.empty()) JobQueue::getSharedJobQueue().cancelJob(slot.second);
    std::weak_ptr<TimingRenderInbox> weak = mTimingInbox;
    auto work = [cacheKey, source, fileSR, segments, semitones, startSample, diskThresholdBytes, reversed, pitchChanges, weak](
                    std::function<bool()> isCancelled, std::function<void(float)>, std::string& outError, std::string&) {
        // No resultRef: the result goes to the engine through the inbox. A job's resultRef is
        // treated by Save as a media file to carry into the song folder, and this cache key
        // BEGINS with the audio file's path -- so Save tried to copy "take.wav:0.9231:..." and
        // refused (found by the MCP E2E, 2026-09-29).
        TimingRenderResult result;
        std::string whyNoSource;
        std::shared_ptr<const juce::AudioBuffer<float>> input;
        try {
            input = isCancelled() ? nullptr : source(whyNoSource); // may wait for memory (checks Cancel)
            if (isCancelled()) { result.cancelled = true; result.error = "Cancelled."; }
            else if (input) {
            // F53 s4: caught HERE, not by the job queue: an exception would skip
            // postTimingResult below, the engine would never hear back, and the region
            // would sit Pending while every edit asked for the same stretch again.
                failInjectedAllocation(); // tests only: Windows refusing the stretch's memory
                result.buffer = AudioStretcher::stretchAndTransposeBufferForRegionSegmented(*input, fileSR, segments, semitones, startSample, reversed);
                applySongPitchChanges(result.buffer, fileSR, pitchChanges);
            }
        } catch (const std::bad_alloc&) {
            result.error = "Tocco ran out of memory fitting this region to the song tempo, so it plays its quick "
                           "preview instead. Close other programs, then change the tempo to try again.";
        } catch (const std::exception& error) {
            result.error = std::string("Audio preparation failed: ") + error.what();
        }
        input.reset(); // a piece read from disk goes before the result is written out
        if (!result.buffer && !result.cancelled && result.error.empty())
            result.error = whyNoSource.empty() ? "The tempo stretch could not be made." : whyNoSource;
        if (isCancelled()) { result.buffer.reset(); result.cancelled = true; result.error = "Cancelled."; }
        outError = result.error;
        const bool ok = result.buffer != nullptr;
        // F53 s4: a long one is written to disk HERE, on the worker, and its memory let go
        // when this job ends. If the disk refuses, it is kept in memory as before.
        std::shared_ptr<DiskRender> onDisk;
        std::string diskRefusal;
        if (ok && static_cast<uint64_t>(result.buffer->getNumChannels()) * static_cast<uint64_t>(result.buffer->getNumSamples())
                          * sizeof(float) >= diskThresholdBytes) {
            onDisk = DiskRender::keepOnDisk(*result.buffer, fileSR, diskRefusal);
            if (onDisk) result.buffer.reset();
        }
        const bool cancelled = isCancelled();
        if (cancelled) {
            result.buffer.reset(); onDisk.reset(); result.cancelled = true; result.error = "Cancelled.";
            outError = result.error;
        }
        postTimingResult(weak, cacheKey, std::move(result), std::move(onDisk), std::move(diskRefusal));
        return ok && !cancelled;
    };
    const int costSec = std::max(1, static_cast<int>(seconds / 20.0));
    slot = {cacheKey, JobQueue::getSharedJobQueue().enqueue("tempo_stretch", "Stretching audio to the song tempo", costSec, work)};
}

size_t AudioEngine::installPreparedTimingRenders() {
    decltype(TimingRenderInbox::ready) ready;
    decltype(TimingRenderInbox::failed) failed;
    decltype(TimingRenderInbox::readyOnDisk) readyOnDisk;
    decltype(TimingRenderInbox::diskRefusals) diskRefusals;
    {
        std::lock_guard<std::mutex> lock(mTimingInbox->mutex);
        ready.swap(mTimingInbox->ready);
        failed.swap(mTimingInbox->failed);
        readyOnDisk.swap(mTimingInbox->readyOnDisk);
        diskRefusals.swap(mTimingInbox->diskRefusals);
    }
    if (ready.empty() && failed.empty() && readyOnDisk.empty()) return 0;
    {
        juce::ScopedLock sl(mStretchCacheLock);
        std::set<std::string> finished;
        for (auto& [key, buffer] : ready) { storeTimingRender(key, buffer); finished.insert(key); }
        for (auto& [key, render] : readyOnDisk) { storeDiskStretchLocked(key, render); finished.insert(key); }
        for (auto& why : diskRefusals) { ++mDiskRenderFailures; mLastDiskRenderFailure = why; }
        for (auto& [key, reason, cancelled] : failed) {
            finished.insert(key);
            if (!cancelled) mTimingFailedKeys[key] = reason; // a cancelled edit may be wanted again
        }
        for (auto& [regionId, job] : mTimingJobs) if (finished.count(job.first)) job.second.clear();
        for (auto& [regionId, job] : mStretchJobs) if (finished.count(job.first)) job.second.clear();
    }
    const auto* latest = mAudioSnapshotHandler.getLatest();
    if (latest != nullptr) {
        const std::vector<EngineAudioRegion> regions = latest->regions;
        updateAudioRegions(regions);
    }
    return ready.size() + failed.size() + readyOnDisk.size();
}

std::string AudioEngine::getArmedMidiTrackId(const ProcessedTrackListState& tracksState) const {
    for (const auto& track : tracksState.tracks) {
        if ((track.type == TrackType::Midi || track.type == TrackType::Drummer) && track.isArmed) {
            return track.id;
        }
    }
    return "";
}

namespace {

inline float calculateFadeGain(const AudioEngine::EngineAudioRegion& region, double elapsed) {
    if (!region.songLoopOwner.empty()) elapsed += region.startBeat - region.songLoopStartBeat;
    const double length = region.songLoopOwner.empty() ? region.lengthBeats : region.songLoopLengthBeats;
    float fadeGain = 1.0f;
    if (region.fadeInBeats > 0.0 && elapsed < region.fadeInBeats) {
        double t = std::clamp(elapsed / region.fadeInBeats, 0.0, 1.0);
        if (region.crossfadeShape == "linear") {
            fadeGain = static_cast<float>(t);
        } else {
            fadeGain = static_cast<float>(std::sin(t * (juce::MathConstants<double>::pi * 0.5)));
        }
    }
    if (region.fadeOutBeats > 0.0 && (length - elapsed) < region.fadeOutBeats) {
        double dist = length - elapsed;
        double t = std::clamp(dist / region.fadeOutBeats, 0.0, 1.0);
        float outGain = 1.0f;
        if (region.crossfadeShape == "linear") {
            outGain = static_cast<float>(t);
        } else {
            outGain = static_cast<float>(std::sin(t * (juce::MathConstants<double>::pi * 0.5)));
        }
        fadeGain = std::min(fadeGain, outGain);
    }
    return fadeGain;
}

inline long long getLoopLengthSamples(const AudioEngine::EngineAudioRegion& region, int fileLen, double ratio, const TimeConverter& tc) {
    if (!region.loopEnabled) return 0;
    if (region.loopLengthBeats > 0.0) {
        return static_cast<long long>(tc.beatsToSamples(region.loopLengthBeats));
    }
    return static_cast<long long>(std::round(fileLen / ratio));
}

inline long long getWrappedOffset(long long playheadSample, long long s, long long startSample, bool loopEnabled, long long loopLen) {
    long long offset = (playheadSample + s) - startSample;
    if (loopEnabled && loopLen > 0) {
        offset = offset % loopLen;
        if (offset < 0) offset += loopLen;
    }
    return offset;
}

inline void getFileIndices(long long offset, double ratio, bool loopEnabled, int fileLen, int& idx, int& nextIdx, float& frac) {
    double fileIdx = offset * ratio;
    idx = static_cast<int>(std::floor(fileIdx));
    if (loopEnabled && fileLen > 0) {
        idx = idx % fileLen;
        if (idx < 0) idx += fileLen;
    }
    nextIdx = (loopEnabled && fileLen > 0) ? ((idx + 1) % fileLen) : (idx + 1);
    frac = static_cast<float>(fileIdx - std::floor(fileIdx));
}

} // namespace

void AudioEngine::renderTrackAudioRegions(juce::AudioBuffer<float>& trackBuffer, std::string_view trackId, double startBeat, int numSamples) {
    const auto* audioState = mAudioSnapshotHandler.get();
    if (audioState == nullptr) return;
    double sr = mSampleRate.load(std::memory_order_relaxed);
    long long playheadSample = static_cast<long long>(mTimeConverter.audioView().beatsToSamples(startBeat));
    
    // R25 s3 rule 2: the region's buffer and its sample rate were resolved when this
    // snapshot was published. Three map lookups per region per block became an index.
    if (audioState->resolvedRegions.size() != audioState->regions.size()) return;

    for (size_t regionIdx = 0; regionIdx < audioState->regions.size(); ++regionIdx) {
        const auto& region = audioState->regions[regionIdx];
        if (region.trackId != trackId) continue;

        const auto& resolved = audioState->resolvedRegions[regionIdx];
        const juce::AudioBuffer<float>* targetBuf = resolved.buffer;
        if (targetBuf == nullptr && resolved.stream == nullptr) continue;
        const bool hasStretched = resolved.hasStretched;
        const RegionBlock rb = regionBlockFor(region, resolved, sr, playheadSample, numSamples);
        const double ratio = rb.ratio;
        const double regionBpm = rb.regionBpm;
        const long long startSample = rb.regionStartSample;
        const long long startBlock = rb.startBlock;
        const long long endBlock = rb.endBlock;

        if (startBlock < endBlock) {
            RegionSampleSource source;
            if (resolved.stream != nullptr) {
                source.stream = resolved.stream;
                source.channels = resolved.stream->numChannels();
                source.length = static_cast<int>(resolved.stream->lengthFrames());
            } else {
                source.buffer = targetBuf;
                source.channels = targetBuf->getNumChannels();
                source.length = targetBuf->getNumSamples();
            }
            renderRegionFrom(trackBuffer, source, ratio, startSample, playheadSample, startBlock, endBlock, region, sr, regionBpm, startBeat, hasStretched);
        }
    }
}

AudioEngine::RegionBlock AudioEngine::regionBlockFor(const EngineAudioRegion& region, const ResolvedRegionAudio& resolved,
                                                     double sr, long long playheadSample, int numSamples) const {
    RegionBlock rb;
    const auto view = mTimeConverter.audioView();
    const double fileSR = resolved.fileSampleRate > 0.0 ? resolved.fileSampleRate : sr;
    // F32c s2: a loop that follows the song follows the tempo IN FORCE WHERE
    // IT SITS, not the tempo of bar 1. getBpm() is the project scalar; under
    // a tempo map it is only right for the song's first section.
    rb.regionBpm = view.bpmAtBeat(region.startBeat);
    rb.ratio = resolved.hasStretched ? (fileSR / sr) : ((region.capturedTempoMap.events.empty() && region.loopBpmPolicy != "ignore" && region.loopOriginalBpm > 0.0 && rb.regionBpm > 10.0) ?
        (fileSR / sr) * (rb.regionBpm / region.loopOriginalBpm) : (fileSR / sr));
    rb.regionStartSample = static_cast<long long>(view.beatsToSamples(region.startBeat));
    const long long endSample = static_cast<long long>(view.beatsToSamples(region.startBeat + region.lengthBeats));
    rb.startBlock = std::max(0LL, rb.regionStartSample - playheadSample);
    rb.endBlock = std::min(static_cast<long long>(numSamples), endSample - playheadSample);
    return rb;
}

AudioEngine::FileTempo AudioEngine::fileTempoFor(const EngineAudioRegion& region, double ratio, double sr,
                                                 double regionBpm, bool hasStretched) {
    // The file's own tempo -- its stamp when it carries one, otherwise the song's
    // tempo where this region sits. A recording HAS one tempo; the map decides
    // only which one an unstamped file is assumed to have been played at.
    FileTempo t{ratio * sr, regionBpm};
    if (!hasStretched && region.capturedTempoMap.events.empty() && region.loopOriginalBpm > 0.0 && regionBpm > 10.0) {
        if (region.loopBpmPolicy != "ignore") t.sampleRate = ratio * sr * (region.loopOriginalBpm / regionBpm);
        t.bpm = region.loopOriginalBpm;
    }
    return t;
}

double AudioEngine::clipStartFileSamplesFor(const EngineAudioRegion& region, const FileTempo& tempo, bool hasStretched) {
    // How far into the file the region starts, in the file's own samples.
    //
    // R29: a STRETCHED buffer for a non-looping region was built from that region's
    // clip window and already begins where the region begins, so offsetting into it
    // again would skip the same distance twice -- which for the piece after a punch
    // landed past the end of a buffer and played nothing at all. A LOOPING region's
    // stretched buffer is still the whole file (it tiles rather than showing a
    // window), so that one is still offset into.
    const bool bufferStartsAtClip = hasStretched && (!region.loopEnabled || region.reversed);
    const double fileBpm = tempo.bpm;
    const double fileSR = tempo.sampleRate;
    if (!bufferStartsAtClip && !region.capturedTempoMap.events.empty())
        return region.capturedTempoMap.beatsToSeconds(region.clipStartBeat, fileBpm) * fileSR;
    return (!bufferStartsAtClip && fileBpm > 0.0 && region.clipStartBeat != 0.0)
        ? region.clipStartBeat * (60.0 / fileBpm) * fileSR : 0.0;
}

std::pair<int64_t, int64_t> AudioEngine::streamSpanForBlock(double clipStartFileSamples, double ratio,
                                                            long long playheadSample, long long regionStartSample,
                                                            long long startBlock, long long endBlock) {
    // A streamed region never loops, so its file position only grows across the
    // block: the first and last samples bound it (+2 covers the interpolation
    // neighbour of the last one).
    const auto at = [&](long long s) {
        return static_cast<int64_t>(std::floor(clipStartFileSamples
            + static_cast<double>((playheadSample + s) - regionStartSample) * ratio));
    };
    return {at(startBlock), at(endBlock - 1) + 2};
}

void AudioEngine::prepareStreamsForOfflineBlock(double startBeat, int numSamples) {
    // Export only: fill every streamed region's window for the block about to be
    // rendered, waiting for the disk. Runs BEFORE processBlock and outside it, so
    // the audio path itself never reads a file (R25 s3 gate). If a window still
    // misses, the render counts the silent block and the export refuses to finish.
    const auto* state = mAudioSnapshotHandler.getLatest();
    if (state == nullptr || state->resolvedRegions.size() != state->regions.size()) return;
    const double sr = mSampleRate.load(std::memory_order_relaxed);
    const long long playheadSample = static_cast<long long>(mTimeConverter.audioView().beatsToSamples(startBeat));
    for (size_t i = 0; i < state->regions.size(); ++i) {
        const auto& resolved = state->resolvedRegions[i];
        if (resolved.stream == nullptr) continue;
        const auto& region = state->regions[i];
        const RegionBlock rb = regionBlockFor(region, resolved, sr, playheadSample, numSamples);
        if (rb.startBlock >= rb.endBlock) {
            // F73: not in this block. One that began earlier has ended: its window goes.
            if (region.startBeat < startBeat) resolved.stream->releaseAfterExportPassed();
            continue;
        }
        const auto tempo = fileTempoFor(region, rb.ratio, sr, rb.regionBpm, resolved.hasStretched);
        const auto span = streamSpanForBlock(clipStartFileSamplesFor(region, tempo, resolved.hasStretched), rb.ratio,
                                             playheadSample, rb.regionStartSample, rb.startBlock, rb.endBlock);
        resolved.stream->fillNow(span.first, span.second);
    }
}

void AudioEngine::renderTrackRegionsForTesting(juce::AudioBuffer<float>& buffer, std::string_view trackId,
                                               double startBeat, int numSamples) {
    renderTrackAudioRegions(buffer, trackId, startBeat, numSamples);
}

void AudioEngine::renderRegionSamples(juce::AudioBuffer<float>& trackBuffer, const juce::AudioBuffer<float>& fileBuf, double ratio, long long regionStartSample, long long playheadSample, long long startBlock, long long endBlock, const EngineAudioRegion& region, double sr, double regionBpm, double startBeat, bool hasStretched) {
    RegionSampleSource source;
    source.buffer = &fileBuf;
    source.channels = fileBuf.getNumChannels();
    source.length = fileBuf.getNumSamples();
    renderRegionFrom(trackBuffer, source, ratio, regionStartSample, playheadSample, startBlock, endBlock, region, sr, regionBpm, startBeat, hasStretched);
}

void AudioEngine::renderRegionFrom(juce::AudioBuffer<float>& trackBuffer, const RegionSampleSource& fileBuf, double ratio, long long regionStartSample, long long playheadSample, long long startBlock, long long endBlock, const EngineAudioRegion& region, double sr, double regionBpm, double startBeat, bool hasStretched) {
    const int fileLen = fileBuf.length;
    const auto tempoView = mTimeConverter.audioView();
    const FileTempo fileTempo = fileTempoFor(region, ratio, sr, regionBpm, hasStretched);
    const double fileSR = fileTempo.sampleRate;
    const double fileBpm = fileTempo.bpm;

    // F32c s2: THE WALK IS IN SAMPLES, NOT IN BEATS.
    //
    // playheadSample and regionStartSample both came from beatsToSamples, which
    // asks the tempo map, so the distance between them is real elapsed time
    // however the tempo moved in between. And when this region was stretched,
    // the buffer was built by splitting it at every tempo event and stretching
    // each piece to the seconds the MAP gives it -- so the buffer is laid out in
    // timeline seconds, and walking it in timeline samples reads it the way it
    // was written. The old walk added one constant beats-per-sample to a beat
    // number, which made playback wronger the more carefully the stretch had
    // been built.
    long long loopLenSamples = 0;
    if (region.loopEnabled) {
        double loopBeats = region.loopLengthBeats;
        if (loopBeats <= 0.0) {
            loopBeats = (fileSR > 0.0 && fileBpm > 0.0)
                ? (static_cast<double>(fileLen) / fileSR) * fileBpm / 60.0
                : region.lengthBeats;
        }
        loopLenSamples = static_cast<long long>(std::llround(
            tempoView.beatsToSecondsSpan(region.startBeat, region.startBeat + loopBeats) * sr));
    }

    const double clipStartFileSamples = clipStartFileSamplesFor(region, fileTempo, hasStretched);

    // The fades want elapsed BEATS. Both ends of the block are resolved on the
    // map once and interpolated across it: a block is 512 samples, and no tempo
    // ramp moves far enough inside 11 ms for a fade curve to notice -- whereas
    // asking the map per sample would put an integral walk in the inner loop.
    double blockStartBeat = tempoView.advanceBeats(startBeat, startBlock);
    double blockEndBeat = tempoView.advanceBeats(startBeat, endBlock);
    double beatsPerBlockSample = (endBlock > startBlock)
        ? (blockEndBeat - blockStartBeat) / static_cast<double>(endBlock - startBlock) : 0.0;

    // F53 s2: a streamed region reads only the frames this block spans. Not ready
    // = this block is silence; the stream has already counted why.
    // F53 s4 (Q5): endBlock() after the last sample is read, on every path, so the
    // reader may let the window go once playback has moved away from it.
    if (fileBuf.stream != nullptr) {
        const auto span = streamSpanForBlock(clipStartFileSamples, ratio, playheadSample, regionStartSample,
                                             startBlock, endBlock);
        if (fileBuf.stream->prepareRange(span.first, span.second) != MediaStream::Fetch::Ready) {
            fileBuf.stream->endBlock();
            return;
        }
    }
    renderRegionSamplesFrom(trackBuffer, fileBuf, ratio, clipStartFileSamples, loopLenSamples, regionStartSample,
                            playheadSample, startBlock, endBlock, region, blockStartBeat, beatsPerBlockSample);
    if (fileBuf.stream != nullptr) fileBuf.stream->endBlock();
}

void AudioEngine::renderRegionSamplesFrom(juce::AudioBuffer<float>& trackBuffer, const RegionSampleSource& fileBuf,
                                          double ratio, double clipStartFileSamples, long long loopLenSamples,
                                          long long regionStartSample, long long playheadSample, long long startBlock,
                                          long long endBlock, const EngineAudioRegion& region, double blockStartBeat,
                                          double beatsPerBlockSample) {
    const int fileNumChans = fileBuf.channels;
    const int fileLen = fileBuf.length;

    for (long long s = startBlock; s < endBlock; ++s) {
        long long offset = (playheadSample + s) - regionStartSample;
        if (loopLenSamples > 0) {
            offset %= loopLenSamples;
            if (offset < 0) offset += loopLenSamples;
        }

        double fileIdx = clipStartFileSamples + static_cast<double>(offset) * ratio;

        int idx = static_cast<int>(std::floor(fileIdx));
        int nextIdx = idx + 1;

        if (region.loopEnabled && fileLen > 0) {
            idx = idx % fileLen;
            if (idx < 0) idx += fileLen;
            nextIdx = (idx + 1) % fileLen;
        }

        float frac = static_cast<float>(fileIdx - std::floor(fileIdx));

        if (idx >= 0 && idx < fileLen) {
            double beat = blockStartBeat + static_cast<double>(s - startBlock) * beatsPerBlockSample;
            // Unity: a region at gain 1 plays its file's samples. A hidden 1.5x lived
            // here from 2026-08-18 ("output gain boost", 7cd4cbb) and, with the output
            // clipper, made mastered songs sound distorted next to Windows Media Player.
            float gain = region.gain * calculateFadeGain(region, beat - region.startBeat);
            for (int c = 0; c < trackBuffer.getNumChannels(); ++c) {
                float srcVal = 0.0f;
                if (fileNumChans > 0) {
                    int srcChan = c % fileNumChans;
                    float s1 = fileBuf.get(srcChan, idx);
                    float s2 = (nextIdx >= 0 && nextIdx < fileLen) ? fileBuf.get(srcChan, nextIdx) : 0.0f;
                    srcVal = (s1 + frac * (s2 - s1)) * gain;
                }
                if (s >= 0 && s < trackBuffer.getNumSamples()) {
                    trackBuffer.addSample(c, static_cast<int>(s), srcVal);
                }
            }
        }
    }
}

void AudioEngine::renderTrackSynth(juce::AudioBuffer<float>& trackBuffer, int trackMeterIndex, int numSamples) {
    if (trackMeterIndex < 0 || trackMeterIndex >= kMaxTracks) return;
    
    double sr = mSampleRate.load(std::memory_order_relaxed);
    if (sr <= 0.0) sr = 44100.0;
    for (auto& voice : mVoices) {
        if (voice.pitch >= 0 && voice.envelopeState != 0 && voice.trackIndex.load(std::memory_order_relaxed) == trackMeterIndex) {
            voice.updatePitch(sr, mTrackPitchBend[trackMeterIndex]);
            voice.render(trackBuffer, numSamples);
        }
    }
}

static bool automationIdMatches(const ProcessedAutomationLane& lane, std::string_view requested) {
    if (lane.parameterId == requested) return true;
    // The established DSP code asks with insert_N_param while the public lane
    // namespace is fx_N:param. Processed lanes carry the normalized tuple, so
    // both spellings meet here without allocating a translated string.
    if (!lane.isInsert || requested.rfind("insert_", 0) != 0) return false;
    size_t numberStart = 7;
    size_t separator = requested.find('_', numberStart);
    if (separator == std::string_view::npos) return false;
    int index = 0;
    for (size_t i = numberStart; i < separator; ++i) {
        if (requested[i] < '0' || requested[i] > '9') return false;
        index = index * 10 + (requested[i] - '0');
    }
    return lane.insertIndex == index && lane.insertParamName == requested.substr(separator + 1);
}

bool AudioEngine::hasAutomationLane(const std::vector<ProcessedAutomationLane>& lanes, std::string_view parameterId) const {
    for (const auto& lane : lanes) {
        if (automationIdMatches(lane, parameterId) && !lane.points.empty()) {
            return true;
        }
    }
    return false;
}

// F68 s2: all three of these answer through state/AutomationResolver.h, the one
// interpolation rule the GUI and the agent use too. They used to be three private
// copies of it (plus a cursor walk that was a fourth).
float AudioEngine::getInterpolatedAutomationValue(const std::vector<ProcessedAutomationLane>& lanes, std::string_view parameterId, double beat, float defaultValue) const {
    for (const auto& lane : lanes)
        if (automationIdMatches(lane, parameterId)) return automation::valueAt(lane.points, beat, defaultValue);
    return defaultValue;
}

float AudioEngine::getInterpolatedAutomationValue(const std::vector<AutomationLane>& lanes, std::string_view parameterId, double beat, float defaultValue) const {
    for (const auto& lane : lanes)
        if (lane.parameterId == parameterId) return automation::valueAt(lane.points, beat, defaultValue);
    return defaultValue;
}

/** Kept as a name for the DSP callers; a binary search per call is cheap and needs no
    per-track cursor state that a seek or a cycle wrap could leave stale. */
float AudioEngine::getInterpolatedAutomationValueWithCursor(
    const std::vector<ProcessedAutomationLane>& lanes, std::string_view parameterId,
    double beat, float defaultValue, int /*trackMeterIndex*/) const {
    return getInterpolatedAutomationValue(lanes, parameterId, beat, defaultValue);
}

void AudioEngine::updatePluginAutomationParametersMessageThread(double beat) {
    const auto* tracksState = mTrackSnapshotHandler.getLatest();
    if (tracksState == nullptr) return;
    
    for (const auto& track : tracksState->tracks) {
        int meterIdx = track.meterIndex;
        if (meterIdx < 0 || meterIdx >= kMaxTracks) continue;
        
        auto& mirror = mMainTrackMirrors[meterIdx];
        for (auto& hp : mirror.plugins) {
            if (hp.instance != nullptr) {
                // If the plugin has failed on the audio thread, bypass parameter updates
                if (isPluginFailedForTrack(track.id)) continue;
                
                for (const auto& lane : track.automationLanes) {
                    if (lane.isPlugin && lane.pluginId == hp.id) {
                        int paramIdx = lane.pluginParamIndex;
                        if (paramIdx >= 0 && paramIdx < hp.instance->getParameters().size()) {
                            float val = getInterpolatedAutomationValue(track.automationLanes, lane.parameterId, beat, hp.instance->getParameters()[paramIdx]->getDefaultValue());
                            hp.instance->getParameters()[paramIdx]->setValue(val);
                        }
                    }
                }
            }
        }
    }
}

bool AudioEngine::capturePluginState(const std::string& trackId, InsertEffect& effect, std::string& error) {
    if (effect.type != EffectType::VstPlugin || !effect.pluginUnavailableReason.empty()) return true;
    auto* instance = getPluginInstance(trackId, effect.id);
    if (!instance) return true;
    try {
        juce::MemoryBlock state; instance->getStateInformation(state);
        if (state.getSize() == 0 || state.getSize() > 16u * 1024u * 1024u) {
            error = "Plugin '" + effect.pluginName + "' returned empty state or exceeded 16 MiB."; return false;
        }
        effect.stateBase64 = juce::Base64::toBase64(state.getData(), state.getSize()).toStdString();
        effect.parameters = capturedPluginParameters(*instance);
        const auto index = getMeterIndexForTrack(trackId);
        auto* mirror = trackId == "master" ? &mMasterPluginMirror : (index >= 0 && index < kMaxTracks ? &mMainTrackMirrors[index] : nullptr);
        if (mirror) for (auto& item : mirror->plugins) if (item.instance == instance) item.savedState = effect.stateBase64;
        return true;
    } catch (const std::exception& e) { error = "Cannot save plugin '" + effect.pluginName + "': " + e.what(); }
    catch (...) { error = "Cannot save plugin '" + effect.pluginName + "': unknown plugin exception."; }
    return false;
}

bool AudioEngine::capturePluginStates(ProjectState& project, std::string& error) {
    for (auto& track : project.tracks) for (auto& effect : track.inserts)
        if (!capturePluginState(track.id, effect, error)) return false;
    for (auto& effect : project.masterInserts)
        if (!capturePluginState("master", effect, error)) return false;
    return true;
}

bool AudioEngine::isPluginFailedForTrack(const std::string& trackId) const {
    int meterIdx = getMeterIndexForTrack(trackId);
    if (meterIdx < 0 || meterIdx >= kMaxTracks) return false;
    
    const auto& dsp = mTrackDsp[meterIdx];
    for (int p = 0; p < dsp.numHostedPlugins; ++p) {
        if (dsp.hostedPlugins[p].isFailed.load()) {
            return true;
        }
    }
    return false;
}

void AudioEngine::quarantinePlugin(const std::string& pathOrIdentifier) {
    if (pathOrIdentifier.empty()) return;
    if (std::find(mQuarantinedPluginsCache.begin(), mQuarantinedPluginsCache.end(), pathOrIdentifier) == mQuarantinedPluginsCache.end()) {
        mQuarantinedPluginsCache.push_back(pathOrIdentifier);
        juce::File appDataDir = getAppDataDirectory();
        juce::File quarantineFile = appDataDir.getChildFile("quarantine_plugins.txt");
        quarantineFile.appendText(juce::String(pathOrIdentifier) + "\n");
    }
}

namespace {

inline bool sanitizeAudioBlock(juce::dsp::AudioBlock<float>& block, int numSamples) noexcept {
    bool hadNonFinite = false;
    const size_t numCh = block.getNumChannels();
    for (size_t ch = 0; ch < numCh; ++ch) {
        float* ptr = block.getChannelPointer(ch);
        for (int s = 0; s < numSamples; ++s) {
            const float v = ptr[s];
            if (!std::isfinite(v)) { ptr[s] = 0.0f; hadNonFinite = true; }
            else if (std::abs(v) < 1e-20f) { ptr[s] = 0.0f; }
        }
    }
    return hadNonFinite;
}

inline float blockPeakAbs(const juce::dsp::AudioBlock<float>& block, int numSamples) noexcept {
    float peak = 0.0f;
    for (size_t ch = 0; ch < block.getNumChannels(); ++ch) {
        const float* ptr = block.getChannelPointer(ch);
        for (int s = 0; s < numSamples; ++s) peak = std::max(peak, std::abs(ptr[s]));
    }
    return peak;
}

inline void applyBlockGain(juce::dsp::AudioBlock<float>& block, int numSamples, float gain) noexcept {
    if (std::abs(gain - 1.0f) < 1e-4f) return;
    for (size_t ch = 0; ch < block.getNumChannels(); ++ch) {
        float* ptr = block.getChannelPointer(ch);
        for (int s = 0; s < numSamples; ++s) ptr[s] *= gain;
    }
}

inline void updateSlotReverb(SlotDsp& slot, float room, float damp, float wet, float dry, float width) {
    auto& c = slot.dspCache;
    if (room == c.lastRoomSize && damp == c.lastDamping && wet == c.lastWetLevel &&
        dry == c.lastDryLevel && width == c.lastWidth) return;
    c.lastRoomSize = room; c.lastDamping = damp; c.lastWetLevel = wet; c.lastDryLevel = dry; c.lastWidth = width;
    juce::Reverb::Parameters p;
    p.roomSize = room; p.damping = damp; p.wetLevel = wet; p.dryLevel = dry; p.width = width;
    slot.reverb.setParameters(p);
}

inline void updateSlotCompressor(SlotDsp& slot, float thresh, float ratio, float attack, float release) {
    auto& c = slot.dspCache;
    if (thresh == c.lastThreshold && ratio == c.lastRatio && attack == c.lastAttack && release == c.lastRelease) return;
    c.lastThreshold = thresh; c.lastRatio = ratio; c.lastAttack = attack; c.lastRelease = release;
    slot.compressor.setThreshold(thresh);
    slot.compressor.setRatio(std::max(1.0f, ratio));
    slot.compressor.setAttack(attack);
    slot.compressor.setRelease(release);
}

} // namespace

float AudioEngine::resolveSlotParam(const std::vector<ProcessedAutomationLane>& lanes,
                                    int slotIdx, std::string_view fxId,
                                    std::string_view param, float fallback, double beat) const {
    for (const auto& lane : lanes) {
        if (!lane.isInsert || lane.insertParamName != param || lane.points.empty()) continue;
        const bool idMatch = !lane.insertId.empty() && !fxId.empty() && lane.insertId == fxId;
        const bool idxMatch = (lane.insertId.empty() || fxId.empty()) && lane.insertIndex == slotIdx;
        if (idMatch || idxMatch)
            return automation::valueAt(lane.points, beat, fallback);
    }
    return fallback;
}

namespace {
/** F70: the amp voice's settings for this block, read through automation like every knob.
    `cab_model` -1 (absent) means the voice's own cabinet; `cab_sim` off still means no cabinet,
    so the one switch an older song or preset used keeps its meaning. */
template <typename Param>
rig::AmpSettings ampVoiceSettings(int model, const ProcessedInsert& fx, Param&& p) {
    rig::AmpSettings s;
    s.model = static_cast<rig::AmpModel>(model);
    s.inputGainDb = std::clamp(p("input_gain", fx.ampInputGain), -12.0f, 12.0f);
    s.gain = std::clamp(p("gain", fx.ampGain), 0.0f, 10.0f);
    s.bassDb = std::clamp(p("bass", fx.ampBass), -12.0f, 12.0f);
    s.midDb = std::clamp(p("mid", fx.ampMid), -12.0f, 12.0f);
    s.trebleDb = std::clamp(p("treble", fx.ampTreble), -12.0f, 12.0f);
    s.presenceDb = std::clamp(p("presence", fx.ampPresence), -12.0f, 12.0f);
    s.output = std::clamp(p("master", fx.ampMaster), 0.0f, 2.0f);
    const int cab = static_cast<int>(std::lround(p("cab_model", fx.ampCabModel)));
    s.cab = (cab < 0 || cab >= rig::kCabModelCount) ? rig::voiceSpec(s.model).defaultCab : static_cast<rig::CabModel>(cab);
    if (p("cab_sim", fx.ampCabSim) < 0.5f) s.cab = rig::CabModel::None;
    s.micPosition = std::clamp(p("mic_position", fx.ampMic), 0.0f, 1.0f);
    return s;
}
} // namespace

void AudioEngine::processSlotCoreEffect(SlotDsp& slot, int slotIdx, const ProcessedInsert& fx,
                                        const std::vector<ProcessedAutomationLane>& lanes,
                                        juce::dsp::ProcessContextReplacing<float>& ctx,
                                        int numSamples, double beat, double sr, float& outGrDb) {
    auto p = [&](std::string_view name, float def) { return resolveSlotParam(lanes, slotIdx, fx.id, name, def, beat); };
    if (fx.type == EffectType::EQ) {
        slot.eq.setParams(p("hp_freq", fx.eqHpFreq), p("hp_q", fx.eqHpQ), p("low_freq", fx.eqLowFreq), p("low_gain", fx.eqLowGain),
                          p("peak_freq", fx.eqPeakFreq), p("peak_q", fx.eqPeakQ), p("peak_gain", fx.eqPeakGain),
                          p("high_freq", fx.eqHighFreq), p("high_gain", fx.eqHighGain), p("lp_freq", fx.eqLpFreq), p("lp_q", fx.eqLpQ), sr);
        slot.eq.process(ctx);
    } else if (fx.type == EffectType::Compressor) {
        const float thresh = p("threshold", fx.compThreshold), ratio = std::max(1.0f, p("ratio", fx.compRatio));
        const float attack = p("attack", fx.compAttack), release = p("release", fx.compRelease), makeup = p("makeup_gain", fx.compMakeupGain);
        if (!fx.sidechainTrackId.empty()) {
            const int scIdx = fx.sidechainMeterIndex;
            const juce::AudioBuffer<float>* scBuf = (scIdx >= 0 && scIdx < kMaxTracks) ? &mTrackSidechainBuffers[scIdx] : nullptr;
            slot.sidechainComp.process(ctx.getOutputBlock(), scBuf, numSamples, sr, thresh, ratio, attack, release, makeup);
            outGrDb = slot.sidechainComp.lastGainReductionDb;
        } else {
            updateSlotCompressor(slot, thresh, ratio, attack, release);
            const float inPeak = blockPeakAbs(ctx.getOutputBlock(), numSamples);
            slot.compressor.process(ctx);
            const float outPeak = blockPeakAbs(ctx.getOutputBlock(), numSamples);
            outGrDb = (inPeak > 1e-5f && outPeak < inPeak) ? (juce::Decibels::gainToDecibels(inPeak) - juce::Decibels::gainToDecibels(std::max(1e-5f, outPeak))) : 0.0f;
            applyBlockGain(ctx.getOutputBlock(), numSamples, juce::Decibels::decibelsToGain(std::clamp(makeup, -12.0f, 24.0f)));
        }
    } else if (fx.type == EffectType::Reverb && slot.buffersPrepared) {
        updateSlotReverb(slot, p("room_size", fx.reverbRoomSize), p("damping", fx.reverbDamping),
                         p("wet_level", fx.reverbWetLevel), p("dry_level", fx.reverbDryLevel), p("width", fx.reverbWidth));
        slot.reverb.process(ctx);
    }
}

void AudioEngine::processSlotTimeAndDynEffect(SlotDsp& slot, int slotIdx, const ProcessedInsert& fx,
                                              const std::vector<ProcessedAutomationLane>& lanes,
                                              juce::dsp::ProcessContextReplacing<float>& ctx,
                                              double beat, float& outGrDb) {
    auto p = [&](std::string_view name, float def) { return resolveSlotParam(lanes, slotIdx, fx.id, name, def, beat); };
    if (fx.type == EffectType::Delay && slot.buffersPrepared) {
        float delayMs = p("delay_ms", fx.delayMs);
        if (p("sync", fx.delaySync) >= 0.5f) {
            const double syncBeats = std::max(0.01, static_cast<double>(p("sync_beats", fx.delaySyncBeats)));
            const double spanSec = mTimeConverter.audioView().beatsToSecondsSpan(beat, beat + syncBeats);
            delayMs = std::clamp(static_cast<float>(spanSec * 1000.0), 1.0f, 2000.0f);
        }
        slot.delay.process(ctx, delayMs, p("feedback", fx.delayFeedback), p("mix", fx.delayMix));
    } else if (fx.type == EffectType::Chorus && slot.buffersPrepared) {
        slot.chorus.process(ctx, p("rate", fx.chorusRate), p("depth", fx.chorusDepth), p("mix", fx.chorusMix));
    } else if (fx.type == EffectType::Limiter) {
        slot.limiter.process(ctx, p("ceiling", fx.limiterCeiling), p("release", fx.limiterRelease));
        outGrDb = slot.limiter.lastGainReductionDb();
    } else if (fx.type == EffectType::Gate) {
        slot.gate.process(ctx, p("threshold", fx.gateThreshold), p("release", fx.gateRelease),
                          p("attack", fx.gateAttack), p("hold", fx.gateHold), p("range", fx.gateRange));
        outGrDb = slot.gate.lastGainReductionDb();
    } else if (fx.type == EffectType::DeEsser) {
        slot.deEsser.process(ctx, p("freq", fx.deesserFreq), p("threshold", fx.deesserThreshold), p("amount", fx.deesserAmount));
        outGrDb = slot.deEsser.lastGainReductionDb();
    }
}

void AudioEngine::processSlotCharacterEffect(SlotDsp& slot, int slotIdx, const ProcessedInsert& fx,
                                             const std::vector<ProcessedAutomationLane>& lanes,
                                             juce::dsp::ProcessContextReplacing<float>& ctx, double beat) {
    auto p = [&](std::string_view name, float def) { return resolveSlotParam(lanes, slotIdx, fx.id, name, def, beat); };
    if (fx.type == EffectType::Saturation) {
        slot.saturation.process(ctx, p("drive", fx.satDrive), p("warmth", fx.satWarmth), p("mix", fx.satMix));
    } else if (fx.type == EffectType::StereoWidth) {
        slot.stereoWidth.process(ctx, p("width", fx.stereoWidthPercent));
    } else if (fx.type == EffectType::PitchShift && slot.buffersPrepared) {
        slot.pitchShift.process(ctx, p("semitones", fx.pitchSemitones), p("cents", fx.pitchCents));
    } else if (fx.type == EffectType::ModulationDelay && slot.buffersPrepared) {
        slot.modDelay.process(ctx, p("delay_ms", fx.modDelayMs), p("rate", fx.modDelayRate),
                              p("depth", fx.modDelayDepth), p("feedback", fx.modDelayFeedback), p("mix", fx.modDelayMix));
    } else if (fx.type == EffectType::AmpSim) {
        const int model = static_cast<int>(std::lround(p("amp_model", fx.ampModel)));
        if (model <= 0 || model >= rig::kAmpModelCount)
            slot.ampSim.process(ctx, p("gain", fx.ampGain), p("bass", fx.ampBass), p("mid", fx.ampMid),
                                p("treble", fx.ampTreble), p("presence", fx.ampPresence), p("master", fx.ampMaster), p("cab_sim", fx.ampCabSim));
        else
            slot.ampSim.processVoice(ctx, ampVoiceSettings(model, fx, p));
    } else if (fx.type == EffectType::Pedalboard && slot.buffersPrepared) {
        auto ped = fx.pedalParams;
        ped.overdriveEnable = p("overdrive_enable", ped.overdriveEnable); ped.overdriveDrive = p("overdrive_drive", ped.overdriveDrive);
        ped.overdriveTone = p("overdrive_tone", ped.overdriveTone); ped.overdriveLevel = p("overdrive_level", ped.overdriveLevel);
        ped.fuzzEnable = p("fuzz_enable", ped.fuzzEnable); ped.fuzzFuzz = p("fuzz_fuzz", ped.fuzzFuzz);
        ped.fuzzTone = p("fuzz_tone", ped.fuzzTone); ped.fuzzLevel = p("fuzz_level", ped.fuzzLevel);
        ped.phaserEnable = p("phaser_enable", ped.phaserEnable); ped.phaserRate = p("phaser_rate", ped.phaserRate);
        ped.phaserDepth = p("phaser_depth", ped.phaserDepth); ped.phaserFeedback = p("phaser_feedback", ped.phaserFeedback);
        ped.flangerEnable = p("flanger_enable", ped.flangerEnable); ped.flangerRate = p("flanger_rate", ped.flangerRate);
        ped.flangerDepth = p("flanger_depth", ped.flangerDepth); ped.flangerFeedback = p("flanger_feedback", ped.flangerFeedback);
        ped.tremoloEnable = p("tremolo_enable", ped.tremoloEnable); ped.tremoloRate = p("tremolo_rate", ped.tremoloRate);
        ped.tremoloDepth = p("tremolo_depth", ped.tremoloDepth); ped.autowahEnable = p("autowah_enable", ped.autowahEnable);
        ped.autowahSens = p("autowah_sens", ped.autowahSens); ped.autowahFreq = p("autowah_freq", ped.autowahFreq);
        ped.gateEnable = p("gate_enable", ped.gateEnable); ped.gateThreshold = p("gate_threshold", ped.gateThreshold);
        ped.gateRelease = p("gate_release", ped.gateRelease);
        slot.pedalboard.process(ctx, ped);
    }
}

void AudioEngine::processBuiltInInsertSlot(TrackDsp& dsp, int slotIdx, const ProcessedInsert& fx,
                                           const std::vector<ProcessedAutomationLane>& lanes,
                                           juce::dsp::ProcessContextReplacing<float>& ctx,
                                           int numSamples, double startBeat, double sr) {
    auto& slot = dsp.slots[slotIdx]; slot.bindSlotIfChanged(fx.idHash, fx.type);
    float grDb = 0.0f;
    processSlotCoreEffect(slot, slotIdx, fx, lanes, ctx, numSamples, startBeat, sr, grDb);
    processSlotTimeAndDynEffect(slot, slotIdx, fx, lanes, ctx, startBeat, grDb);
    processSlotCharacterEffect(slot, slotIdx, fx, lanes, ctx, startBeat);
    dsp.slotGainReductionDb[static_cast<size_t>(slotIdx)].store(grDb, std::memory_order_relaxed);
}

float AudioEngine::getInsertGainReductionDb(const std::string& trackId, const std::string& insertId) const {
    if (trackId.empty() || trackId == "master") {
        const auto* masterState = mMasterInsertSnapshotHandler.getLatest();
        if (masterState == nullptr) return 0.0f;
        for (size_t s = 0; s < masterState->inserts.size() && s < TrackDsp::kMaxPluginsPerTrack; ++s)
            if (masterState->inserts[s].id == insertId)
                return mMasterDsp.slotGainReductionDb[s].load(std::memory_order_relaxed);
        return 0.0f;
    }
    const int meterIdx = getMeterIndexForTrack(trackId);
    const auto* tracksState = mTrackSnapshotHandler.getLatest();
    if (meterIdx < 0 || meterIdx >= kMaxTracks || tracksState == nullptr) return 0.0f;
    for (const auto& t : tracksState->tracks) {
        if (t.id != trackId) continue;
        for (size_t s = 0; s < t.inserts.size() && s < TrackDsp::kMaxPluginsPerTrack; ++s)
            if (t.inserts[s].id == insertId)
                return mTrackDsp[meterIdx].slotGainReductionDb[s].load(std::memory_order_relaxed);
    }
    return 0.0f;
}

// `buffer` is a shared scratch buffer sized for the worst case; `numSamples` is how much of it is live this block.
// Processing past `numSamples` means processing last block's leftovers - silent, and it advances every filter and compressor four times too fast.
/** Invoke one hosted processor; failures are reported without allocating on the audio thread. */
void AudioEngine::invokeHostedInsert(TrackDsp& dsp, int index, const ProcessedTrackInfo& track,
                                    juce::AudioBuffer<float>& audio, const juce::MidiBuffer& midi, double beat) {
    auto& hosted = dsp.hostedPlugins[index];
    auto& instance = *hosted.instance;
    auto reason = AudioEngineLogKind::PluginCrashUnknown;
    try {
        const bool playing = mIsPlaying.load(std::memory_order_relaxed);
        const double position = playing ? beat : mPlayheadBeats.load(std::memory_order_relaxed);
        PluginBlockPlayHead playhead(instance, position, mTimeConverter.audioView().bpmAtBeat(position),
                                    playing, mIsRecording.load(std::memory_order_relaxed));
        instance.processBlock(audio, const_cast<juce::MidiBuffer&>(midi));
        if (!clapProcessingFailed(&instance)) return;
    } catch (const std::exception&) {
        reason = AudioEngineLogKind::PluginCrashException;
    } catch (...) { reason = AudioEngineLogKind::PluginCrashUnknown; }
    hosted.isFailed.store(true);
    mPluginProcessingFailure.store(true, std::memory_order_relaxed);
    postRecordLog(reason, track.id, 0, 0, track.meterIndex, index);
}

/** Process only the live samples using the strip's preallocated plugin scratch space. */
void AudioEngine::processHostedInsert(TrackDsp& dsp, int index, const ProcessedTrackInfo& track,
                                     juce::AudioBuffer<float>& buffer, int samples, double beat,
                                     const juce::MidiBuffer& midi) {
    auto& hosted = dsp.hostedPlugins[index];
    auto* instance = hosted.instance;
    if (!instance || hosted.isFailed.load() || hosted.isBypassed.load()) return;
    const int inputs = instance->getTotalNumInputChannels(), outputs = instance->getTotalNumOutputChannels();
    const int channels = std::min(std::max(inputs, outputs), 32);
    if (channels <= 0) return;
    auto& scratch = dsp.pluginScratchBuffer;
    jassert(scratch.getNumSamples() >= samples && scratch.getNumChannels() >= channels);
    scratch.clear(0, samples);
    for (int c = 0; c < std::min({inputs, buffer.getNumChannels(), channels}); ++c)
        scratch.copyFrom(c, 0, buffer.getReadPointer(c), samples);
    juce::AudioBuffer<float> audio(scratch.getArrayOfWritePointers(), channels, samples);
    invokeHostedInsert(dsp, index, track, audio, midi, beat);
    if (!hosted.isFailed.load())
        for (int c = 0; c < std::min({outputs, buffer.getNumChannels(), channels}); ++c)
            buffer.copyFrom(c, 0, audio.getReadPointer(c), samples);
}

/** Instruments generate the source first; every effect then follows its saved slot order.
    Called for tracks, buses and master, live and offline. No allocation or blocking. */
void AudioEngine::applyTrackDsp(TrackDsp& dsp, const ProcessedTrackInfo& track, juce::AudioBuffer<float>& buffer,
                              int numSamples, double startBeat, const juce::MidiBuffer& midiMessages) {
    for (int p = 0; p < dsp.numHostedPlugins; ++p)
        if (dsp.hostedPlugins[p].isInstrument)
            processHostedInsert(dsp, p, track, buffer, numSamples, startBeat, midiMessages);
    applyOrderedInserts(dsp, track, buffer, numSamples, startBeat, midiMessages);
}

/** Apply one shared chain in snapshot order, resolving hosted effects by stable ID, never load order. */
void AudioEngine::applyOrderedInserts(TrackDsp& dsp, const ProcessedTrackInfo& track, juce::AudioBuffer<float>& buffer,
                                    int samples, double beat, const juce::MidiBuffer& midi) {
    if (buffer.getNumChannels() == 0) return;
    double sr = mSampleRate.load(std::memory_order_relaxed);
    if (sr <= 0.0) sr = 44100.0;
    juce::dsp::AudioBlock<float> block(buffer.getArrayOfWritePointers(), std::min(2, buffer.getNumChannels()), 0, samples);
    juce::dsp::ProcessContextReplacing<float> ctx(block);
    sanitizeAudioBlock(block, samples);
    for (auto& meter : dsp.slotGainReductionDb) meter.store(0.0f, std::memory_order_relaxed);
    const auto limit = std::min<size_t>(track.inserts.size(), TrackDsp::kMaxPluginsPerTrack);
    for (size_t i = 0; i < limit; ++i) {
        const auto& fx = track.inserts[i];
        if (fx.isBypassed) continue;
        if (fx.type == EffectType::VstPlugin) {
            for (int p = 0; p < dsp.numHostedPlugins; ++p)
                if (!dsp.hostedPlugins[p].isInstrument && fx.id == dsp.hostedPlugins[p].id)
                    processHostedInsert(dsp, p, track, buffer, samples, beat, midi);
        } else {
            processBuiltInInsertSlot(dsp, static_cast<int>(i), fx, track.automationLanes, ctx, samples, beat, sr);
            if (sanitizeAudioBlock(block, samples)) dsp.slots[i].resetState();
        }
    }
}

void AudioEngine::renderAudioRegions(juce::AudioBuffer<float>& outputBuffer, double startBeat, int numSamples) {
    const auto* tracksState = mTrackSnapshotHandler.get();
    if (tracksState == nullptr) return;
    int reqChannels = std::min(outputBuffer.getNumChannels(), kMaxOutputChannels);
    jassert(mTrackBuffer.getNumChannels() >= reqChannels && mTrackBuffer.getNumSamples() >= numSamples);
    for (const auto& track : tracksState->tracks) {
        if (track.type == TrackType::Audio) {
            mTrackBuffer.clear(0, numSamples);
            renderTrackAudioRegions(mTrackBuffer, track.id, startBeat, numSamples);
            if (!track.isMuted) {
                mixThroughFader(outputBuffer, mTrackBuffer, track, FaderTap{0.0f, true}, startBeat, numSamples);
            }
        }
    }
}

bool AudioEngine::isAudioCallbackActive() const {
    auto now = juce::Time::getMillisecondCounter();
    auto last = mLastProcessBlockTime.load(std::memory_order_relaxed);
    return mAudioCallbackIsActive.load(std::memory_order_acquire) && (now - last) < 500;
}

// --- VST3 Plugin Hosting Implementations ---

std::unique_ptr<juce::AudioPluginInstance> AudioEngine::createPluginInstance(const juce::PluginDescription& desc, juce::String& errorMsg) {
    // Returns nullptr for real plugins, and always in the shipped build.
    if (auto mock = MockPlugins::create(desc)) return mock;
    double sr = getSampleRate();
    if (sr <= 0.0) sr = 44100.0;
    int bs = mBlockSize.load(std::memory_order_relaxed);
    if (bs <= 0) bs = 512;
    return mPluginFormatManager.createPluginInstance(desc, sr, bs, errorMsg);
}

std::vector<std::string> AudioEngine::loadQuarantineList() {
    std::vector<std::string> list;
    juce::File appDataDir = getAppDataDirectory();
    juce::File quarantineFile = appDataDir.getChildFile("quarantine_plugins.txt");
    if (quarantineFile.existsAsFile()) {
        juce::StringArray lines;
        quarantineFile.readLines(lines);
        for (const auto& line : lines) {
            std::string trimmed = line.trim().toStdString();
            if (!trimmed.empty()) {
                list.push_back(trimmed);
            }
        }
    }
    return list;
}

// ===========================================================================
// User-managed plugin folders and exclusions
// ===========================================================================
//
// A plugin scan only walks each format's standard system locations. Two things
// the user could not do before: point Tocco at a folder those locations miss,
// and get rid of a plugin they don't want listed.
//
// Both are stored the same way quarantine already is -- one entry per line in
// a text file under the app data directory -- so there is one persistence
// habit in this file rather than two.
//
// Why exclusion is a stored list and not just KnownPluginList::removeType:
// removeType only edits memory, so the next "Scan All Plugins" would bring the
// plugin straight back and the Remove button would look broken. A button that
// silently undoes itself is worse than no button at all.

/** Read one path per line from a list file in app data. Blank lines dropped.
    Side effects: none. Returns an empty list if the file is absent -- that is
    the normal first-run state, not an error. */
static std::vector<std::string> readPluginListFile(const juce::File& listFile) {
    std::vector<std::string> list;
    try {
        if (!listFile.existsAsFile()) return list;
        juce::StringArray lines;
        listFile.readLines(lines);
        for (const auto& line : lines) {
            std::string trimmed = line.trim().toStdString();
            if (!trimmed.empty()) list.push_back(trimmed);
        }
    } catch (const std::exception& e) {
        writeGlobalAppLog("App", std::string("Failed reading plugin list file: ") + e.what() + "\n");
    }
    return list;
}

/** Write one entry per line. Returns false if the write failed, so a caller
    never reports success for a setting that did not reach the disk.
    Side effects: replaces the file's contents. */
static bool writePluginListFile(const juce::File& listFile, const std::vector<std::string>& list) {
    try {
        juce::String body;
        for (const auto& entry : list) body << juce::String(entry) << "\n";
        listFile.getParentDirectory().createDirectory();
        return listFile.replaceWithText(body);
    } catch (const std::exception& e) {
        writeGlobalAppLog("App", std::string("Failed writing plugin list file: ") + e.what() + "\n");
        return false;
    }
}

std::vector<std::string> AudioEngine::loadPluginSearchFolders() {
    return readPluginListFile(getAppDataDirectory().getChildFile("plugin_folders.txt"));
}

std::vector<std::string> AudioEngine::getPluginSearchFolders() const {
    return loadPluginSearchFolders();
}

/** Reject a folder we cannot scan, and say why in the user's words.
    Returns true when `path` is safe to store. Side effects: none. */
static bool validatePluginFolder(const std::string& path, std::string& outError) {
    if (path.empty()) { outError = "No folder was chosen."; return false; }

    // A newline would split one path across two lines of the list file and
    // corrupt every entry after it. Windows paths cannot contain one, so
    // anything that does is malformed input, not a real folder.
    if (path.find('\n') != std::string::npos || path.find('\r') != std::string::npos) {
        outError = "That folder path contains a line break and cannot be stored.";
        return false;
    }

    juce::File folder{juce::String(path)};
    if (!folder.isDirectory()) {
        outError = "That folder does not exist (or is not a folder): " + path;
        return false;
    }

    // Scanning a whole drive walks every file on it and would hang Tocco for
    // minutes with no way to stop. Ask for the plugin folder, not the disk.
    if (folder.getParentDirectory() == folder) {
        outError = "Choose the folder your plugins are in, not a whole drive -- "
                   "scanning an entire drive would take a very long time.";
        return false;
    }
    return true;
}

bool AudioEngine::addPluginSearchFolder(const std::string& path, std::string& outError) {
    outError.clear();
    if (!validatePluginFolder(path, outError)) return false;

    std::vector<std::string> folders = loadPluginSearchFolders();
    juce::File incoming{juce::String(path)};
    for (const auto& existing : folders) {
        if (juce::File{juce::String(existing)} == incoming) {
            outError = "That folder is already in the list.";
            return false;
        }
    }
    folders.push_back(incoming.getFullPathName().toStdString());

    juce::File listFile = getAppDataDirectory().getChildFile("plugin_folders.txt");
    if (!writePluginListFile(listFile, folders)) {
        outError = "Could not save the folder list to disk.";
        return false;
    }
    return true;
}

bool AudioEngine::removePluginSearchFolder(const std::string& path) {
    std::vector<std::string> folders = loadPluginSearchFolders();
    juce::File target{juce::String(path)};
    auto it = std::remove_if(folders.begin(), folders.end(), [&](const std::string& e) {
        return juce::File{juce::String(e)} == target || e == path;
    });
    if (it == folders.end()) return false; // nothing matched; report honestly
    folders.erase(it, folders.end());
    return writePluginListFile(getAppDataDirectory().getChildFile("plugin_folders.txt"), folders);
}

std::vector<std::string> AudioEngine::loadExcludedPlugins() {
    return readPluginListFile(getAppDataDirectory().getChildFile("excluded_plugins.txt"));
}

std::vector<std::string> AudioEngine::getExcludedPluginsList() const {
    if (!mExcludedCacheInitialized) {
        mExcludedPluginsCache = loadExcludedPlugins();
        mExcludedCacheInitialized = true;
    }
    return mExcludedPluginsCache;
}

// Threading contract: Message thread only.
bool AudioEngine::isPluginExcluded(const std::string& pathOrIdentifier) const {
    const auto& list = getExcludedPluginsList();
    return std::find(list.begin(), list.end(), pathOrIdentifier) != list.end();
}

/** Hide a plugin from the list and from future scans. Side effects: writes
    excluded_plugins.txt, drops the type from the in-memory known list, and
    refreshes the cache. Returns false if it was already excluded. */
bool AudioEngine::excludePlugin(const std::string& pathOrIdentifier) {
    if (pathOrIdentifier.empty()) return false;
    std::vector<std::string> list = loadExcludedPlugins();
    if (std::find(list.begin(), list.end(), pathOrIdentifier) != list.end()) return false;
    list.push_back(pathOrIdentifier);
    if (!writePluginListFile(getAppDataDirectory().getChildFile("excluded_plugins.txt"), list)) return false;

    // Drop it from the live list too, so the user sees it go now rather than
    // after a restart. The stored list is what makes that survive a rescan.
    for (const auto& desc : mKnownPluginList.getTypes()) {
        if (desc.fileOrIdentifier.toStdString() == pathOrIdentifier) {
            mKnownPluginList.removeType(desc);
            break;
        }
    }
    mExcludedPluginsCache = list;
    mExcludedCacheInitialized = true;
    return true;
}

/** Let an excluded plugin come back. It reappears after the next scan, which
    is why the UI says so. Side effects: writes excluded_plugins.txt. */
bool AudioEngine::unexcludePlugin(const std::string& pathOrIdentifier) {
    std::vector<std::string> list = loadExcludedPlugins();
    auto it = std::remove(list.begin(), list.end(), pathOrIdentifier);
    if (it == list.end()) return false;
    list.erase(it, list.end());
    if (!writePluginListFile(getAppDataDirectory().getChildFile("excluded_plugins.txt"), list)) return false;
    mExcludedPluginsCache = list;
    mExcludedCacheInitialized = true;
    return true;
}

// Threading contract: Message thread only.
bool AudioEngine::isPluginQuarantined(const std::string& pathOrIdentifier) const {
    if (!mQuarantineCacheInitialized) {
        mQuarantinedPluginsCache = loadQuarantineList();
        mQuarantineCacheInitialized = true;
    }
    
    return std::find(mQuarantinedPluginsCache.begin(), mQuarantinedPluginsCache.end(), pathOrIdentifier) != mQuarantinedPluginsCache.end();
}

/** Match every supplied identity field and refuse ambiguity in multi-plugin libraries. */
static std::optional<juce::PluginDescription> selectedPluginDescription(const juce::KnownPluginList& known,
    const std::string& name, const std::string& path) {
    if (name.empty() && path.empty()) return {};
    std::optional<juce::PluginDescription> selected;
    for (const auto& description : known.getTypes()) {
        if (!path.empty() && description.fileOrIdentifier.toStdString() != path) continue;
        if (!name.empty() && description.name.toStdString() != name) continue;
        if (selected) return {};
        selected = description;
    }
    return selected;
}

bool AudioEngine::validatePlugin(const std::string& name, const std::string& path, std::string& outErrorMsg) const {
    const auto selected = selectedPluginDescription(mKnownPluginList, name, path);
    if (!selected) {
        outErrorMsg = "Security Violation (SEC1): Project contains un-scanned plugin: '" 
                    + name + "' (" + path + "). Load rejected: identity is missing, mismatched or ambiguous.";
        return false;
    }
    const auto matchedPath = selected->fileOrIdentifier.toStdString();
    if (isPluginQuarantined(matchedPath)) {
        outErrorMsg = "Security Violation (SEC1): Project contains quarantined plugin: '" 
                    + name + "' (" + matchedPath + "). Load rejected.";
        return false;
    }

    return true;
}

void AudioEngine::writePluginError(const std::string& pluginName, const std::string& errorMessage) {
    juce::File appDataDir = getAppDataDirectory();
    juce::File logFile = appDataDir.getChildFile("plugin_errors.log");
    juce::String logLine = juce::Time::getCurrentTime().toString(true, true) + " - " + pluginName + ": " + errorMessage + "\n";
    logFile.appendText(logLine);
}

void AudioEngine::handlePluginCrashReport(int meterIndex, int pluginIndex, const std::string& trackId, bool unknownException) {
    if (meterIndex < 0 || meterIndex >= kMaxTracks) return;
    if (pluginIndex < 0 || pluginIndex >= TrackDsp::kMaxPluginsPerTrack) return;

    // The audio thread posted two indices because it could not copy a name. They
    // are resolved against the MIRROR, not against mTrackDsp: the mirror is the
    // message thread's own copy, so reading it here races with nothing, while the
    // strip the audio thread is using is being read by the audio thread. A plugin
    // removed between the crash and this drain leaves no entry, and an unnamed
    // plugin must not be quarantined by an empty path.
    const auto& mirror = mMainTrackMirrors[meterIndex].plugins;
    std::string pluginName;
    std::string pluginPath;
    if (static_cast<size_t>(pluginIndex) < mirror.size()) {
        pluginName = mirror[pluginIndex].name;
        pluginPath = mirror[pluginIndex].pluginPath;
    }
    if (pluginName.empty()) {
        pluginName = "(a plugin no longer loaded on track " + trackId + ")";
    }

    writePluginError(pluginName, unknownException
                     ? std::string("Failed during audio playback (plugin error or unknown exception).")
                     : std::string("Crashed during audio playback (threw std::exception)."));
    if (!pluginPath.empty()) {
        quarantinePlugin(pluginPath);
    }
    setEngineStatusMessage("Plugin '" + pluginName + "' crashed during playback and was removed from graph.");
    mPluginCrashReportCount.fetch_add(1, std::memory_order_relaxed);
}

std::string AudioEngine::getPluginHostingPolicyStatement() {
    return "Tocco plugin hosting policy: On Windows, Tocco hosts VST3 (.vst3) and CLAP (.clap) plugins. "
           "AudioUnit (.component) is a macOS-only architecture and is unavailable on Windows. "
           "VST2 is a legacy format requiring a Steinberg license that Tocco does not hold.";
}

bool AudioEngine::clearPluginQuarantine(const std::string& pathOrIdentifier) {
    juce::File appDataDir = getAppDataDirectory();
    juce::File quarantineFile = appDataDir.getChildFile("quarantine_plugins.txt");
    if (!quarantineFile.existsAsFile()) {
        mQuarantinedPluginsCache.clear();
        mQuarantineCacheInitialized = true;
        return true;
    }

    juce::StringArray lines;
    quarantineFile.readLines(lines);
    juce::StringArray remainingLines;
    for (const auto& line : lines) {
        std::string trimmed = line.trim().toStdString();
        if (trimmed == pathOrIdentifier || (pathOrIdentifier.empty() && !trimmed.empty())) {
            continue;
        }
        if (!trimmed.empty()) remainingLines.add(juce::String(trimmed));
    }

    quarantineFile.deleteFile();
    for (const auto& l : remainingLines) {
        quarantineFile.appendText(l + "\n");
    }

    mQuarantinedPluginsCache = loadQuarantineList();
    mQuarantineCacheInitialized = true;
    return true;
}

bool AudioEngine::rescanPlugin(const std::string& pathOrIdentifier, std::string& outErrorMsg) {
    const juce::File file{juce::String(pathOrIdentifier)};
    if (!file.exists() || !file.hasFileExtension("vst3;clap")) {
        outErrorMsg = "Plugin rescan refused: the VST3/CLAP file or bundle is missing."; return false;
    }
    if (!mPluginScanJob.empty()) { outErrorMsg = "A plugin scan is already running."; return false; }
    clearPluginQuarantine(pathOrIdentifier);
    queuePluginScan(juce::StringArray{file.getFullPathName()}, false);
    return !mPluginScanJob.empty();
}

std::vector<std::string> AudioEngine::getQuarantinedPluginsList() const {
    return loadQuarantineList();
}

int AudioEngine::performSinglePluginScan(const juce::String& pluginPath, const juce::String& outputXmlPath) {
    if (MockPlugins::enabled() && (pluginPath.contains("mock_scan_crash") || pluginPath.contains("MockScanCrash"))) {
        std::cerr << "Mock scan crash triggered!" << std::endl;
        std::abort();
    }
    juce::File pluginFile(pluginPath);
    if (!pluginFile.exists() || pluginFile.isSymbolicLink()) return 11;

    juce::OwnedArray<juce::PluginDescription> foundTypes;
    try {
        if (pluginFile.hasFileExtension(".vst3")) {
            juce::VST3PluginFormat vst3Format;
            vst3Format.findAllTypesForFile(foundTypes, pluginFile.getFullPathName());
        } else if (pluginFile.hasFileExtension(".clap")) {
            ClapPluginFormat clapFormat;
            clapFormat.findAllTypesForFile(foundTypes, pluginFile.getFullPathName());
        }
    } catch (...) {
        return 12;
    }

    if (foundTypes.isEmpty()) return 13;
    juce::KnownPluginList list;
    for (auto* d : foundTypes) {
        if (pluginFile.isDirectory()) d->fileOrIdentifier = pluginFile.getFullPathName();
        list.addType(*d);
    }

    if (auto xml = list.createXml()) {
        return juce::File(outputXmlPath).replaceWithText(xml->toString()) ? 0 : 14;
    }
    return 1;
}

std::string AudioEngine::getEngineStatusMessage() const {
    std::lock_guard<std::mutex> lock(mEngineStatusMutex);
    return mEngineStatusMessage;
}

void AudioEngine::setEngineStatusMessage(const std::string& msg) {
    std::lock_guard<std::mutex> lock(mEngineStatusMutex);
    mEngineStatusMessage = msg;
}

void AudioEngine::clearEngineStatusMessage() {
    std::lock_guard<std::mutex> lock(mEngineStatusMutex);
    mEngineStatusMessage.clear();
}

void AudioEngine::startPluginScan() {
    if (!mPluginScanJob.empty()) return;
    juce::VST3PluginFormat vst; ClapPluginFormat clap;
    auto roots = vst.getDefaultLocationsToSearch(); roots.addPath(clap.getDefaultLocationsToSearch());
    for (const auto& path : loadPluginSearchFolders()) roots.add(juce::File(juce::String(path)));
    juce::StringArray paths;
    for (int i = 0; i < roots.getNumPaths(); ++i) paths.add(roots[i].getFullPathName());
    queuePluginScan(paths, true);
}

void AudioEngine::queuePluginScan(const juce::StringArray& paths, bool folders) {
    juce::StringArray excluded;
    for (const auto& path : loadExcludedPlugins()) excluded.add(juce::String(path));
    for (const auto& path : loadQuarantineList()) excluded.add(juce::String(path));
    const auto executable = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    mPluginScanJob = JobQueue::getSharedJobQueue().enqueue("plugin_scan", "Scan installed plugins", 120,
        [paths, folders, excluded, executable](auto cancelled, auto, std::string& error, std::string& result) {
            return scanPluginCandidates(paths, folders, excluded, executable, cancelled, error, result);
        });
    setScanStatus(mPluginScanJob.empty() ? "idle" : "scanning");
}

void AudioEngine::cancelPluginScan() {
    if (!mPluginScanJob.empty()) JobQueue::getSharedJobQueue().cancelJob(mPluginScanJob);
}

void AudioEngine::pollPluginScan() {
    if (mPluginScanJob.empty()) return;
    Job job; if (!JobQueue::getSharedJobQueue().getJob(mPluginScanJob, job)) return;
    if (job.status == JobStatus::Queued || job.status == JobStatus::Running) return;
    mPluginScanJob.clear();
    if (job.status != JobStatus::Done) { setScanStatus("idle"); setEngineStatusMessage("Plugin scan: " + job.error); return; }
    auto result = juce::JSON::parse(juce::String(job.resultRef));
    auto xml = juce::XmlDocument::parse(result.getProperty("xml", "").toString());
    if (!xml) { setScanStatus("idle"); setEngineStatusMessage("Plugin scan returned invalid descriptors."); return; }
    juce::KnownPluginList discovered; discovered.recreateFromXml(*xml);
    for (const auto& d : discovered.getTypes()) mKnownPluginList.addType(d);
    const auto failures = result.getProperty("failures", {});
    if (auto* array = failures.getArray()) for (const auto& failure : *array) {
        quarantinePlugin(failure.getProperty("path", "").toString().toStdString());
        setEngineStatusMessage(failure.getProperty("reason", "").toString().toStdString());
    }
    const auto file = getAppDataDirectory().getChildFile("scanned_plugins.xml");
    if (!file.replaceWithText(mKnownPluginList.createXml()->toString())) setEngineStatusMessage("Cannot save plugin scan cache.");
    setScanStatus("completed");
}

juce::Array<juce::var> AudioEngine::getScannedPluginsVar() const {
    juce::Array<juce::var> arr;
    for (const auto& desc : mKnownPluginList.getTypes()) {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("name", desc.name);
        obj->setProperty("path", desc.fileOrIdentifier);
        obj->setProperty("is_instrument", desc.isInstrument);
        obj->setProperty("format", desc.pluginFormatName);
        obj->setProperty("category", desc.category);
        obj->setProperty("manufacturer", desc.manufacturerName);
        obj->setProperty("version", desc.version);
        arr.add(juce::var(obj.get()));
    }
    return arr;
}

bool AudioEngine::queuePluginAction(const PluginAction& action) {
    return mPluginActionQueue.push(action);
}

void AudioEngine::processPluginActions() {
    PluginAction action{};
    while (mPluginActionQueue.pop(action)) {
        if (action.type == PluginAction::Type::Add) {
            TrackDsp* targetDsp = action.trackMeterIndex == -2 ? &mMasterDsp
                : (action.trackMeterIndex >= 0 && action.trackMeterIndex < kMaxTracks
                    ? &mTrackDsp[action.trackMeterIndex] : nullptr);
            if (targetDsp != nullptr) {
                auto& dsp = *targetDsp;
                if (dsp.numHostedPlugins < TrackDsp::kMaxPluginsPerTrack) {
                    auto& hp = dsp.hostedPlugins[dsp.numHostedPlugins];
                    std::strncpy(hp.id, action.pluginId, sizeof(hp.id) - 1);
                    std::strncpy(hp.automationPrefix, action.automationPrefix, sizeof(hp.automationPrefix) - 1);
                    hp.instance = action.instance;
                    hp.isInstrument = action.isInstrument;
                    hp.isBypassed.store(action.isBypassed);
                    dsp.numHostedPlugins++;
                } else {
                    retirePluginInstance(action.instance);
                }
            } else {
                retirePluginInstance(action.instance);
            }
        } else if (action.type == PluginAction::Type::Remove) {
            TrackDsp* targetDsp = action.trackMeterIndex == -2 ? &mMasterDsp
                : (action.trackMeterIndex >= 0 && action.trackMeterIndex < kMaxTracks
                    ? &mTrackDsp[action.trackMeterIndex] : nullptr);
            if (targetDsp != nullptr) {
                auto& dsp = *targetDsp;
                int foundIdx = -1;
                if (action.pluginId[0] == '\0') {
                    foundIdx = action.pluginIndex;
                } else {
                    for (int i = 0; i < dsp.numHostedPlugins; ++i) {
                        if (std::strcmp(dsp.hostedPlugins[i].id, action.pluginId) == 0) {
                            foundIdx = i;
                            break;
                        }
                    }
                }
                if (foundIdx >= 0 && foundIdx < dsp.numHostedPlugins) {
                    auto* retired = dsp.hostedPlugins[foundIdx].instance;
                    retirePluginInstance(retired);
                    for (int i = foundIdx; i < dsp.numHostedPlugins - 1; ++i) {
                        dsp.hostedPlugins[i] = dsp.hostedPlugins[i + 1];
                    }
                    dsp.numHostedPlugins--;
                    dsp.hostedPlugins[dsp.numHostedPlugins] = {};
                }
            }
        } else if (action.type == PluginAction::Type::SetParameter) {
            // SetParameter is now executed on the message thread in syncHostedPlugins to avoid threading issues.
        } else if (action.type == PluginAction::Type::ClearAll) {
            for (int t = 0; t < kMaxTracks; ++t) {
                auto& dsp = mTrackDsp[t];
                for (int p = 0; p < dsp.numHostedPlugins; ++p) {
                    retirePluginInstance(dsp.hostedPlugins[p].instance);
                }
                dsp.numHostedPlugins = 0;
                std::fill(std::begin(dsp.hostedPlugins), std::end(dsp.hostedPlugins), HostedPlugin{});
            }
            for (int p = 0; p < mMasterDsp.numHostedPlugins; ++p)
                retirePluginInstance(mMasterDsp.hostedPlugins[p].instance);
            mMasterDsp.numHostedPlugins = 0;
            std::fill(std::begin(mMasterDsp.hostedPlugins),
                      std::end(mMasterDsp.hostedPlugins), HostedPlugin{});
        }
    }
}

/** Deletes a hosted plugin instance on the window's (message) thread.
    Inputs: an instance nothing else uses any more (ownership passes here). Side effects:
    off the message thread, the delete is posted there and happens shortly after; on it,
    or with no message thread to post to, it happens now.
    WHY. A VST3 instance flushes parameter changes to its controller from a timer that
    runs on the message thread, and JUCE warns that stopping a timer from another thread
    can return while its callback is still running. Offline engines (previews, exports,
    freezes) live on job threads, so deleting their instances there let the destructor
    run while the message thread was inside the flush: F73 caught it as a 0xC0000005 in
    one sampler E2E run in five (dump: render job in ~VST3PluginInstanceHeadless, message
    thread in EditControllerParameterDispatcher::flush into sfizz). On the message thread
    the delete and the timer can never overlap. The pending message owns the instance, so
    even a message that is discarded unrun at shutdown deletes it there. */
static void deleteHostedPluginOnMessageThread(juce::AudioPluginInstance* instance) {
    if (instance == nullptr) return;
    std::shared_ptr<juce::AudioPluginInstance> owned(instance);
    auto* mm = juce::MessageManager::getInstanceWithoutCreating();
    if (mm == nullptr || mm->isThisTheMessageThread()) return;   // `owned` deletes it here
    juce::MessageManager::callAsync([owned]() mutable { owned.reset(); });
}

// Owns a freshly made instance until the engine's mirror takes it; whatever way the
// load fails (refused, thrown, queue full), the instance is deleted on the message thread.
struct MessageThreadPluginDelete {
    void operator()(juce::AudioPluginInstance* instance) const { deleteHostedPluginOnMessageThread(instance); }
};
using HostedPluginOwner = std::unique_ptr<juce::AudioPluginInstance, MessageThreadPluginDelete>;

void AudioEngine::reclaimPlugins() {
    juce::AudioPluginInstance* retired = nullptr;
    while (mRetireQueue.pop(retired)) {
        if (retired != nullptr) {
            if (mIsEditorOpen && mIsEditorOpen(retired)) {
                mDeferredRetireList.push_back(retired);
            } else {
                deleteHostedPluginOnMessageThread(retired);
            }
        }
    }
    for (auto it = mDeferredRetireList.begin(); it != mDeferredRetireList.end(); ) {
        if (*it != nullptr) {
            if (mIsEditorOpen && mIsEditorOpen(*it)) {
                ++it;
            } else {
                deleteHostedPluginOnMessageThread(*it);
                it = mDeferredRetireList.erase(it);
            }
        } else {
            it = mDeferredRetireList.erase(it);
        }
    }
}

void AudioEngine::clearPluginsInternal() {
    mPluginProcessingFailure.store(false, std::memory_order_relaxed);
    for (int t = 0; t < kMaxTracks; ++t) {
        auto& dsp = mTrackDsp[t];
        dsp.numHostedPlugins = 0;
        std::fill(std::begin(dsp.hostedPlugins), std::end(dsp.hostedPlugins), HostedPlugin{});
        
        for (auto& hp : mMainTrackMirrors[t].plugins) {
            deleteHostedPluginOnMessageThread(hp.instance);
        }
        mMainTrackMirrors[t].plugins.clear();
    }
    mMasterDsp.numHostedPlugins = 0;
    std::fill(std::begin(mMasterDsp.hostedPlugins), std::end(mMasterDsp.hostedPlugins), HostedPlugin{});
    for (auto& hp : mMasterPluginMirror.plugins)
        deleteHostedPluginOnMessageThread(hp.instance);
    mMasterPluginMirror.plugins.clear();
}

bool AudioEngine::syncMasterHostedPlugins(const std::vector<InsertEffect>& inserts) {
    std::vector<std::string> activeIds;
    for (const auto& fx : inserts)
        if (fx.type == EffectType::VstPlugin) activeIds.push_back(fx.id);
    for (int p = static_cast<int>(mMasterPluginMirror.plugins.size()) - 1; p >= 0; --p) {
        const auto& loaded = mMasterPluginMirror.plugins[p];
        const auto match = std::find_if(inserts.begin(), inserts.end(), [&](const auto& fx) {
            return fx.id == loaded.id && fx.pluginPath == loaded.pluginPath
                && (fx.pluginName.empty() || fx.pluginName == loaded.name)
                && fx.stateBase64 == loaded.savedState && fx.pluginUnavailableReason.empty();
        });
        if (std::find(activeIds.begin(), activeIds.end(),
                      mMasterPluginMirror.plugins[p].id) != activeIds.end() && match != inserts.end())
            continue;
        PluginAction action{};
        action.type = PluginAction::Type::Remove;
        action.trackMeterIndex = -2;
        action.pluginIndex = p;
        std::strncpy(action.pluginId, mMasterPluginMirror.plugins[p].id.c_str(), sizeof(action.pluginId) - 1);
        if (!mPluginActionQueue.push(action)) return false;
        mMasterPluginMirror.plugins.erase(mMasterPluginMirror.plugins.begin() + p);
    }
    for (const auto& fx : inserts) {
        if (fx.type != EffectType::VstPlugin) continue;
        if (!fx.pluginUnavailableReason.empty()) continue;
        try {
        const auto loaded = std::find_if(mMasterPluginMirror.plugins.begin(),
            mMasterPluginMirror.plugins.end(), [&](const MainPluginMirror& plugin) {
                return plugin.id == fx.id;
            });
        if (loaded != mMasterPluginMirror.plugins.end()) {
            loaded->isBypassed = fx.isBypassed;
            for (int p = 0; p < mMasterDsp.numHostedPlugins; ++p)
                if (std::strcmp(mMasterDsp.hostedPlugins[p].id, fx.id.c_str()) == 0)
                    mMasterDsp.hostedPlugins[p].isBypassed.store(fx.isBypassed);
            if (loaded->instance != nullptr) {
                applySavedPluginParameters(*loaded->instance, fx.parameters, true);
            }
            continue;
        }
        const auto description = selectedPluginDescription(mKnownPluginList, fx.pluginName, fx.pluginPath);
        if (!description
            || isPluginQuarantined(description->fileOrIdentifier.toStdString()))
            continue;
        juce::String error;
        HostedPluginOwner instance(createPluginInstance(*description, error).release());
        if (!instance) continue;
        instance->disableNonMainBuses();
        instance->setNonRealtime(mIsOffline);
        instance->prepareToPlay(mSampleRate.load(std::memory_order_relaxed),
                                mBlockSize.load(std::memory_order_relaxed));
        if (!fx.stateBase64.empty()) {
            juce::MemoryOutputStream decoded;
            if (juce::Base64::convertFromBase64(decoded, fx.stateBase64))
                instance->setStateInformation(decoded.getData(), static_cast<int>(decoded.getDataSize()));
            else throw std::runtime_error("Plugin saved state is corrupt Base64; refusing a default sound.");
        }
        applySavedPluginParameters(*instance, fx.parameters, true);
        PluginAction action{};
        action.type = PluginAction::Type::Add;
        action.trackMeterIndex = -2;
        std::strncpy(action.pluginId, fx.id.c_str(), sizeof(action.pluginId) - 1);
        action.instance = instance.get();
        action.isInstrument = fx.isInstrument;
        action.isBypassed = fx.isBypassed;
        if (!mPluginActionQueue.push(action)) return false;
        mMasterPluginMirror.plugins.push_back({fx.id, fx.isInstrument, fx.isBypassed,
                                               false, instance.release(), fx.pluginName, fx.pluginPath, fx.stateBase64});
        } catch (const std::exception& error) {
            setEngineStatusMessage("Master plugin '" + fx.pluginName + "' failed to load: " + error.what());
        } catch (...) { setEngineStatusMessage("Master plugin '" + fx.pluginName + "' failed to load."); }
    }
    publishPdcLatencies();
    return true;
}

bool AudioEngine::syncHostedPlugins(const std::vector<EngineTrackInfo>& tracks) {
    reclaimPlugins();
    
    // Clean up tracks from mTrackMeterMap that are no longer active
    std::vector<std::string> activeTrackIds;
    for (const auto& t : tracks) {
        activeTrackIds.push_back(t.id);
    }
    
    for (auto it = mTrackMeterMap.begin(); it != mTrackMeterMap.end(); ) {
        if (std::find(activeTrackIds.begin(), activeTrackIds.end(), it->first) == activeTrackIds.end()) {
            it = mTrackMeterMap.erase(it);
        } else {
            ++it;
        }
    }

    // Create a set of active meter indices to detect deleted tracks
    std::vector<bool> activeMeterIndices(kMaxTracks, false);
    for (const auto& t : tracks) {
        int meterIdx = getOrCreateMeterIndex(t.id);
        if (meterIdx >= 0 && meterIdx < kMaxTracks) {
            activeMeterIndices[meterIdx] = true;
        } else if (meterIdx < 0) {
            return false;
        }
    }
    
    // Clean up plugins on inactive track mirrors (deleted tracks)
    for (int meterIdx = 0; meterIdx < kMaxTracks; ++meterIdx) {
        if (!activeMeterIndices[meterIdx]) {
            // F73: and its sampled instrument. Only plugins were let go, so closing a song
            // (or deleting a track) kept every instrument it had loaded in memory until
            // the strip was used again -- the 16-track run kept ~270 MB after closing.
            // Retired like any swap: freed once the audio thread has let go of it.
            if (!mLoadedSfzPaths[meterIdx].empty()
                || mTrackInstrumentSnapshots[meterIdx].load(std::memory_order_acquire) != nullptr) {
                mLoadedSfzPaths[meterIdx].clear();
                swapTrackInstrumentSnapshot(meterIdx, {});
            }
            auto& mirror = mMainTrackMirrors[meterIdx];
            for (int p = static_cast<int>(mirror.plugins.size()) - 1; p >= 0; --p) {
                PluginAction action{};
                action.type = PluginAction::Type::Remove;
                action.trackMeterIndex = meterIdx;
                action.pluginIndex = p;
                std::strncpy(action.pluginId, mirror.plugins[p].id.c_str(), sizeof(action.pluginId) - 1);
                action.pluginId[sizeof(action.pluginId) - 1] = '\0';
                if (!mPluginActionQueue.push(action)) {
                    return false;
                }
                mirror.plugins.erase(mirror.plugins.begin() + p);
            }
        }
    }
    
    for (const auto& t : tracks) {
        int meterIdx = getOrCreateMeterIndex(t.id);
        if (meterIdx < 0 || meterIdx >= kMaxTracks) return false;
        
        std::vector<std::string> activeVstIds;
        for (const auto& fx : t.inserts) {
            if (fx.type == EffectType::VstPlugin) {
                activeVstIds.push_back(fx.id);
            }
        }
        
        auto& mirror = mMainTrackMirrors[meterIdx];
        for (int p = static_cast<int>(mirror.plugins.size()) - 1; p >= 0; --p) {
            std::string loadedId = mirror.plugins[p].id;
            const auto match = std::find_if(t.inserts.begin(), t.inserts.end(), [&](const auto& fx) {
                return fx.id == loadedId && fx.pluginPath == mirror.plugins[p].pluginPath
                    && (fx.pluginName.empty() || fx.pluginName == mirror.plugins[p].name)
                    && fx.stateBase64 == mirror.plugins[p].savedState && fx.pluginUnavailableReason.empty();
            });
            if (std::find(activeVstIds.begin(), activeVstIds.end(), loadedId) == activeVstIds.end() || match == t.inserts.end()) {
                PluginAction action{};
                action.type = PluginAction::Type::Remove;
                action.trackMeterIndex = meterIdx;
                action.pluginIndex = p;
                std::strncpy(action.pluginId, loadedId.c_str(), sizeof(action.pluginId) - 1);
                action.pluginId[sizeof(action.pluginId) - 1] = '\0';
                if (!mPluginActionQueue.push(action)) {
                    return false;
                }
                
                mirror.plugins.erase(mirror.plugins.begin() + p);
            }
        }
        
        for (const auto& fx : t.inserts) {
            if (fx.type != EffectType::VstPlugin) continue;
            if (!fx.pluginUnavailableReason.empty()) continue;
            
            int loadedIdx = -1;
            for (size_t p = 0; p < mirror.plugins.size(); ++p) {
                if (mirror.plugins[p].id == fx.id) {
                    loadedIdx = static_cast<int>(p);
                    break;
                }
            }
            
            if (loadedIdx == -1) {
                if (mirror.plugins.size() >= TrackDsp::kMaxPluginsPerTrack) {
                    std::ostringstream oss; oss <<  "Error: Cannot load VST plugin '" << fx.pluginName << "' on track '" << t.id
                              << "' because it exceeds the limit of " << TrackDsp::kMaxPluginsPerTrack << " VST plugins.\n"; writeGlobalAppLog("App", oss.str());
                    continue; // Skip instantiation!
                }
                
                const auto description = selectedPluginDescription(mKnownPluginList, fx.pluginName, fx.pluginPath);
                if (!description || isPluginQuarantined(description->fileOrIdentifier.toStdString())) {
                    std::ostringstream oss; oss <<  "Security Violation (SEC1): Plugin rejected at instantiation time: '" 
                              << fx.pluginName << "' (" << fx.pluginPath << ")\n"; writeGlobalAppLog("App", oss.str());
                    continue; // Skip instantiation
                }
                const auto desc = *description;
                
                juce::String errorMsg;
                HostedPluginOwner instance;
                try {
                    instance.reset(createPluginInstance(desc, errorMsg).release());
                    if (instance != nullptr) {
                        instance->disableNonMainBuses();
                        instance->setNonRealtime(mIsOffline);
                        int numInputChannels = instance->getTotalNumInputChannels();
                        int numOutputChannels = instance->getTotalNumOutputChannels();
                        int maxChannels = std::max(numInputChannels, numOutputChannels);
                        if (maxChannels <= 0 || maxChannels > 32) {
                            writePluginError(fx.pluginName, "Plugin rejected: channel count (" + std::to_string(maxChannels) + ") is invalid or exceeds 32.");
                            std::ostringstream oss; oss <<  "Error: Plugin '" << fx.pluginName << "' rejected because its max channel count (" << maxChannels << ") is invalid or exceeds 32.\n"; writeGlobalAppLog("App", oss.str());
                            instance = nullptr;
                        }
                    }

                    if (instance != nullptr) {
                        // Prepare the plugin for the engine's current rate/block size
                        // here on the message thread, before the audio thread installs
                        // and drives it. createPluginInstance only sets play-config
                        // details, which does not satisfy JUCE's
                        // prepareToPlay-before-processBlock contract (defect D5).
                        instance->prepareToPlay(mSampleRate.load(std::memory_order_relaxed),
                                                mBlockSize.load(std::memory_order_relaxed));
                        if (!fx.stateBase64.empty()) {
                            juce::MemoryOutputStream out;
                            if (juce::Base64::convertFromBase64(out, fx.stateBase64)) {
                                instance->setStateInformation(out.getData(), static_cast<int>(out.getDataSize()));
                            } else throw std::runtime_error("Plugin saved state is corrupt Base64; refusing a default sound.");
                        }
                        applySavedPluginParameters(*instance, fx.parameters, false);
                        PluginAction action{};
                        action.type = PluginAction::Type::Add;
                        action.trackMeterIndex = meterIdx;
                        std::strncpy(action.pluginId, fx.id.c_str(), sizeof(action.pluginId) - 1);
                        action.pluginId[sizeof(action.pluginId) - 1] = '\0';
                        std::string prefix = "plugin_" + fx.id + "_";
                        std::strncpy(action.automationPrefix, prefix.c_str(), sizeof(action.automationPrefix) - 1);
                        action.automationPrefix[sizeof(action.automationPrefix) - 1] = '\0';
                        action.instance = instance.get();
                        action.isInstrument = fx.isInstrument;
                        action.isBypassed = fx.isBypassed;
                        if (!mPluginActionQueue.push(action)) {
                            return false;   // `instance` deletes it on the message thread
                        }
                        mirror.plugins.push_back({fx.id, fx.isInstrument, false, false, instance.release(),
                                                  fx.pluginName, fx.pluginPath, fx.stateBase64});
                    } else if (errorMsg.isNotEmpty()) {
                        writePluginError(fx.pluginName, "Failed to instantiate: " + errorMsg.toStdString());
                        std::ostringstream oss; oss <<  "Error: Failed to instantiate plugin '" << fx.pluginName << "': " << errorMsg.toStdString() << "\n"; writeGlobalAppLog("App", oss.str());
                    }
                } catch (const std::exception& e) {
                    writePluginError(fx.pluginName, std::string("Exception caught during initialization: ") + e.what());
                    std::ostringstream oss; oss <<  "Exception caught during initialization of '" << fx.pluginName << "': " << e.what() << "\n"; writeGlobalAppLog("App", oss.str());
                    quarantinePlugin(desc.fileOrIdentifier.toStdString());
                } catch (...) {
                    writePluginError(fx.pluginName, "Unknown exception caught during initialization.");
                    std::ostringstream oss; oss <<  "Unknown exception caught during initialization of '" << fx.pluginName << "'\n"; writeGlobalAppLog("App", oss.str());
                    quarantinePlugin(desc.fileOrIdentifier.toStdString());
                }
            } else {
                if (meterIdx >= 0 && meterIdx < kMaxTracks) {
                    for (int p = 0; p < mTrackDsp[meterIdx].numHostedPlugins; ++p) {
                        if (std::strcmp(mTrackDsp[meterIdx].hostedPlugins[p].id, fx.id.c_str()) == 0) {
                            mTrackDsp[meterIdx].hostedPlugins[p].isBypassed.store(fx.isBypassed);
                            break;
                        }
                    }
                }
                auto* existingInst = mirror.plugins[loadedIdx].instance;
                if (existingInst != nullptr) {
                    try {
                        applySavedPluginParameters(*existingInst, fx.parameters, true);
                    } catch (const std::exception& e) {
                        writePluginError(fx.pluginName, std::string("Exception applying parameters: ") + e.what());
                        if (!fx.pluginPath.empty()) {
                            quarantinePlugin(fx.pluginPath);
                        }
                        if (meterIdx >= 0 && meterIdx < kMaxTracks && loadedIdx < mTrackDsp[meterIdx].numHostedPlugins) {
                            mTrackDsp[meterIdx].hostedPlugins[loadedIdx].isFailed.store(true);
                        }
                    } catch (...) {
                        writePluginError(fx.pluginName, "Unknown exception applying parameters.");
                        if (!fx.pluginPath.empty()) {
                            quarantinePlugin(fx.pluginPath);
                        }
                        if (meterIdx >= 0 && meterIdx < kMaxTracks && loadedIdx < mTrackDsp[meterIdx].numHostedPlugins) {
                            mTrackDsp[meterIdx].hostedPlugins[loadedIdx].isFailed.store(true);
                        }
                    }
                }
            }
        }
    }
    reclaimPlugins();
    // The mirrors just changed, so the numbers the audio thread reads must too.
    publishPdcLatencies();
    return true;
}

bool AudioEngine::isPluginMirrorLoaded(const std::string& trackId, const std::string& pluginId) const {
    int meterIdx = getMeterIndexForTrack(trackId);
    if (meterIdx < 0 || meterIdx >= kMaxTracks) return false;
    
    for (const auto& hp : mMainTrackMirrors[meterIdx].plugins) {
        if (hp.id == pluginId) {
            return hp.instance != nullptr;
        }
    }
    return false;
}

juce::AudioPluginInstance* AudioEngine::getPluginInstance(const std::string& trackId, const std::string& pluginId) const {
    if (trackId == "master" || trackId.empty()) {
        for (const auto& hp : mMasterPluginMirror.plugins) if (hp.id == pluginId) return hp.instance;
        return nullptr;
    }
    int meterIdx = getMeterIndexForTrack(trackId);
    if (meterIdx < 0 || meterIdx >= kMaxTracks) return nullptr;
    
    for (const auto& hp : mMainTrackMirrors[meterIdx].plugins) {
        if (hp.id == pluginId) {
            return hp.instance;
        }
    }
    return nullptr;
}

int AudioEngine::getTrackInsertLatencySamples(const std::string& trackId) const {
    if (trackId.empty()) return 0;
    int meterIdx = getMeterIndexForTrack(trackId);
    if (meterIdx < 0 || meterIdx >= kMaxTracks) return 0;
    int totalLatency = 0;
    for (const auto& hp : mMainTrackMirrors[meterIdx].plugins) {
        if (hp.instance != nullptr && !hp.isBypassed && !hp.isFailed) {
            totalLatency += hp.instance->getLatencySamples();
        }
    }
    return totalLatency;
}

int AudioEngine::getMasterInsertLatencySamples() const {
    int latency = 0;
    for (const auto& plugin : mMasterPluginMirror.plugins)
        if (plugin.instance != nullptr && !plugin.isBypassed && !plugin.isFailed)
            latency += plugin.instance->getLatencySamples();
    return latency;
}

int AudioEngine::getGraphMaxLatencySamples() const {
    int maxTrackLat = 0;
    for (int i = 0; i < kMaxTracks; ++i) {
        int trkLat = 0;
        for (const auto& hp : mMainTrackMirrors[i].plugins) {
            if (hp.instance != nullptr && !hp.isBypassed && !hp.isFailed) {
                trkLat += hp.instance->getLatencySamples();
            }
        }
        maxTrackLat = std::max(maxTrackLat, trkLat);
    }
    return maxTrackLat + getMasterInsertLatencySamples();
}

void AudioEngine::publishPdcLatencies() {
    int graphMax = 0;
    for (int i = 0; i < kMaxTracks; ++i) {
        int trackLatency = 0;
        for (const auto& hp : mMainTrackMirrors[i].plugins) {
            if (hp.instance != nullptr && !hp.isBypassed && !hp.isFailed) {
                trackLatency += hp.instance->getLatencySamples();
            }
        }
        mPublishedTrackLatency[i].store(trackLatency, std::memory_order_relaxed);
        graphMax = std::max(graphMax, trackLatency);
    }

    // "master" is a track id that no track has, so it has no meter index and its
    // latency cannot live in the array above. It gets its own integer.
    const int masterLatency = getMasterInsertLatencySamples();
    mPublishedMasterLatency.store(masterLatency, std::memory_order_relaxed);

    // Published last: a reader that sees a stale graph maximum with fresh track
    // latencies computes a delay that is too small, which is a smaller error than
    // the other way round and lasts one block either way.
    mPublishedGraphMaxLatency.store(graphMax + masterLatency, std::memory_order_release);
}

int AudioEngine::getTrackPdcDelaySamplesForMeter(int meterIndex) const {
    if (meterIndex < 0 || meterIndex >= kMaxTracks) return 0;
    const int graphMax = mPublishedGraphMaxLatency.load(std::memory_order_acquire);
    const int trackLatency = mPublishedTrackLatency[meterIndex].load(std::memory_order_relaxed)
                           + mPublishedMasterLatency.load(std::memory_order_relaxed);
    return std::max(0, graphMax - trackLatency);
}

int AudioEngine::getTrackPdcDelaySamples(const std::string& trackId) const {
    if (trackId.empty() || trackId == "master") return 0;
    int trkLat = getTrackInsertLatencySamples(trackId) + getMasterInsertLatencySamples();
    int graphMax = getGraphMaxLatencySamples();
    return std::max(0, graphMax - trkLat);
}

int AudioEngine::getTotalLatencySamples(const std::string& trackId) const {
    if (!trackId.empty()) {
        return getTrackInsertLatencySamples(trackId) + getMasterInsertLatencySamples();
    }
    return getGraphMaxLatencySamples();
}

InstrumentSnapshot* AudioEngine::sampledSnapshotFor(int trackIndex) const {
    InstrumentSnapshot* snapshot = nullptr;
    if (trackIndex >= 0 && trackIndex < kMaxTracks) {
        snapshot = mTrackInstrumentSnapshots[trackIndex].load(std::memory_order_acquire);
    }
    if (snapshot == nullptr) {
        snapshot = mCurrentInstrumentSnapshot.load(std::memory_order_acquire);
    }
    return snapshot;
}

float AudioEngine::nextRoundRobinDraw(InstrumentSnapshot& snapshot) {
    // xorshift32: a fixed-cost, allocation-free dice roll for lorand/hirand.
    // Seeded the same in every new instrument, so an offline render is repeatable,
    // and kept per instrument, so other tracks' notes never move this one's takes (N23).
    uint32_t x = snapshot.rollSeed.load(std::memory_order_relaxed);
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    snapshot.rollSeed.store(x, std::memory_order_relaxed);
    return static_cast<float>(x >> 8) / 16777216.0f;   // [0, 1)
}

/** How many matching recordings one press actually plays. F64 stage 1
 *  decision: ONE, the first in the file, as the player always has.
 *  The SFZ standard sounds every match together, but the shipped drum kit
 *  puts open, half-open and long-open hi-hats on the same key 46 (and
 *  stacks toms on 41/45/48/53); obeying it would play up to three at once,
 *  louder and smeared, on a kit Sowily has already approved. The matching
 *  above still filters by chance and by turn, so round robin works. Raise
 *  this only with an instrument that is meant to layer, and listen. */
static constexpr int kLayersPlayedPerPress = 1;
static_assert(kLayersPlayedPerPress <= kMaxLayersPerNote);

/** True when `sound` is one of the recordings this press (or release) plays. */
static bool soundAnswersPress(const SampledInstrumentSound& sound, int pitch, int velInt,
                              float draw, uint32_t press, bool releasing) {
    if (sound.buffer == nullptr || sound.releaseTrigger != releasing) return false;
    if (pitch < sound.loNote || pitch > sound.hiNote) return false;
    if (velInt < sound.loVel || velInt > sound.hiVel) return false;
    // hirand=1 includes the very top, so every draw lands in some region.
    if (draw < sound.loRand || (draw >= sound.hiRand && sound.hiRand < 1.0f)) return false;
    return static_cast<int>(press % static_cast<uint32_t>(sound.seqLength)) + 1 == sound.seqPosition;
}

int AudioEngine::matchSampledLayers(InstrumentSnapshot& snapshot, int pitch, float velocity, bool releasing,
                                    const SampledInstrumentSound* (&out)[kMaxLayersPerNote]) {
    if (pitch < 0 || pitch > 127) return 0;
    const int velInt = static_cast<int>(std::round(velocity * 127.0f));
    const float draw = nextRoundRobinDraw(snapshot);
    // A release belongs to the press it ends, so it reads the count without advancing it.
    auto& presses = snapshot.pressesPerKey[static_cast<size_t>(pitch)];
    const uint32_t press = releasing ? presses.load(std::memory_order_relaxed) - 1u
                                     : presses.fetch_add(1u, std::memory_order_relaxed);
    int count = 0;
    for (const auto& sound : snapshot.sounds) {
        if (count == kLayersPlayedPerPress) break;
        if (soundAnswersPress(sound, pitch, velInt, draw, press, releasing)) out[count++] = &sound;
    }
    return count;
}

bool AudioEngine::startSampledVoice(int trackIndex, int pitch, float velocity, int offset, float a, float d, float s, float r,
                                    const SampledInstrumentSound& sound, InstrumentSnapshot* snapshot, double pitchOffsetCents) {
    int index = -1;
    for (int i = 0; i < kMaxVoices && index < 0; ++i)
        if (mVoices[i].pitch == -1 || mVoices[i].envelopeState == 0) index = i;
    if (index < 0) index = stealVoice();
    if (index < 0) return false;
    // The voice owns one reference to the instrument until it falls silent, so
    // the instrument cannot be freed under a sounding note.
    snapshot->refCount.fetch_add(1, std::memory_order_relaxed);
    mVoices[index].trackIndex.store(trackIndex, std::memory_order_relaxed);
    mVoices[index].startSample(pitch, velocity, mSampleRate.load(std::memory_order_relaxed), offset,
                               a, d, s, r, sound, snapshot, pitchOffsetCents);
    return true;
}

bool AudioEngine::triggerSampledNote(int trackIndex, int pitch, float velocity, int offset, float a, float d, float s, float r, double pitchOffsetCents) {
    InstrumentSnapshot* snapshot = sampledSnapshotFor(trackIndex);
    if (snapshot == nullptr) return false;
    const SampledInstrumentSound* layers[kMaxLayersPerNote] = {};
    const int count = matchSampledLayers(*snapshot, pitch, velocity, false, layers);
    bool started = false;
    // kLayersPlayedPerPress decides how many of the matches sound; see its comment.
    for (int i = 0; i < count; ++i)
        started = startSampledVoice(trackIndex, pitch, velocity, offset, a, d, s, r,
                                    *layers[i], snapshot, pitchOffsetCents) || started;
    return started;
}

void AudioEngine::triggerReleaseRecordings(int trackIndex, int pitch, float velocity, int offset,
                                           float attack, float release, double pitchOffsetCents) {
    InstrumentSnapshot* snapshot = sampledSnapshotFor(trackIndex);
    if (snapshot == nullptr || !snapshot->hasReleaseRecordings) return;
    const SampledInstrumentSound* layers[kMaxLayersPerNote] = {};
    const int count = matchSampledLayers(*snapshot, pitch, velocity, true, layers);
    // Full level straight away (sustain 1) and no key will let it go: a
    // release recording plays to its own end, which is the sound of the key.
    for (int i = 0; i < count; ++i)
        startSampledVoice(trackIndex, pitch, velocity, offset, attack, 0.001f, 1.0f, release,
                          *layers[i], snapshot, pitchOffsetCents);
}

static void generatePianoSample(int midiNote, double sampleRate, juce::AudioBuffer<float>& buffer) {
    juce::ScopedNoDenormals noDenormals;
    int numSamples = buffer.getNumSamples();
    if (numSamples <= 0 || buffer.getNumChannels() <= 0) return;
    float f0 = 440.0f * std::pow(2.0f, (static_cast<float>(midiNote) - 69.0f) / 12.0f);
    buffer.clear();
    float* channelData = buffer.getWritePointer(0);
    if (channelData == nullptr) return;
    
    double phaseAcc = 0.0;
    double phaseInc = (2.0 * juce::MathConstants<double>::pi * static_cast<double>(f0)) / sampleRate;
    double decayFactor = std::exp(-1.0 / sampleRate);
    double currentEnv = 0.95;

    for (int s = 0; s < numSamples; ++s) {
        channelData[s] = static_cast<float>((std::sin(phaseAcc) + 0.3 * std::sin(2.0 * phaseAcc)) * currentEnv);
        phaseAcc += phaseInc;
        if (phaseAcc >= 2.0 * juce::MathConstants<double>::pi) {
            phaseAcc -= 2.0 * juce::MathConstants<double>::pi;
        }
        currentEnv *= decayFactor;
    }
}

void AudioEngine::initializeDefaultInstrument() {
    static const auto cachedSounds = []() {
        std::vector<int> notes = {36, 48, 60, 72, 84, 96};
        std::vector<int> loNotes = {0, 43, 55, 67, 79, 91};
        std::vector<int> hiNotes = {42, 54, 66, 78, 90, 127};
        double sr = 44100.0;
        int samplesToRender = static_cast<int>(sr * 1.5);
        std::vector<SampledInstrumentSound> sounds;
        for (size_t i = 0; i < notes.size(); ++i) {
            SampledInstrumentSound sound;
            sound.rootNote = notes[i]; sound.loNote = loNotes[i]; sound.hiNote = hiNotes[i]; sound.sampleRate = sr;
            sound.buffer = std::make_shared<juce::AudioBuffer<float>>();
            sound.buffer->setSize(1, samplesToRender);
            generatePianoSample(notes[i], sr, *sound.buffer);
            sounds.push_back(sound);
        }
        return sounds;
    }();

    swapInstrumentSnapshot(cachedSounds);
}

void AudioEngine::swapInstrumentSnapshot(std::vector<SampledInstrumentSound> newSounds) {
    InstrumentSnapshot* newSnapshot = new InstrumentSnapshot();
    newSnapshot->sounds = std::move(newSounds);
    // Worked out once here, so a key release on the audio thread can skip
    // the search when the instrument has no release recordings at all.
    for (const auto& sound : newSnapshot->sounds)
        newSnapshot->hasReleaseRecordings = newSnapshot->hasReleaseRecordings || sound.releaseTrigger;
    newSnapshot->refCount.store(0, std::memory_order_relaxed);
    newSnapshot->retiredGeneration = 0;
    InstrumentSnapshot* oldSnapshot = mCurrentInstrumentSnapshot.exchange(newSnapshot, std::memory_order_acq_rel);
    if (oldSnapshot != nullptr) {
        oldSnapshot->retiredGeneration = mProcessBlockCount.load(std::memory_order_acquire);
        const juce::ScopedLock sl(mRetiredInstrumentsLock);
        mRetiredInstruments.push_back(oldSnapshot);
    }
}

void AudioEngine::retirePluginInstance(juce::AudioPluginInstance* instance) {
    if (instance == nullptr) return;
    if (!mRetireQueue.push(instance)) {
        int idx = mNumRetireOverflow.load(std::memory_order_relaxed);
        if (idx < 64) {
            mRetireOverflow[idx] = instance;
            mNumRetireOverflow.store(idx + 1, std::memory_order_release);
        } else {
            // Real-time safety hazard: NEVER call delete on the audio thread to avoid priority inversion / locks.
            // We must leak the instance here as a last-resort recovery rather than blocking/crashing.
        }
    }
}

void AudioEngine::processRetireOverflow() {
    int idx = mNumRetireOverflow.load(std::memory_order_acquire);
    if (idx == 0) return;
    int remaining = 0;
    for (int i = 0; i < idx; ++i) {
        if (mRetireQueue.push(mRetireOverflow[i])) {
            mRetireOverflow[i] = nullptr;
        } else {
            mRetireOverflow[remaining++] = mRetireOverflow[i];
        }
    }
    mNumRetireOverflow.store(remaining, std::memory_order_release);
}

/** Records any MIDI that arrived but was never consumed by the audio callback.
    Inputs: none (reads the pending input queue and the latest track snapshot).
    Output: none.
    Side effects: moves queued messages into mActiveRecordingNotes, which
    flushActiveMidiNotes() then turns into finished notes.

    Incoming MIDI is only parked in a queue; the audio callback is what normally
    drains it. When no sound card could be opened, or the device stopped before it
    flushed, nothing ever pops that queue and every note the player actually played
    is silently discarded. Called only from stop paths that have already
    established no callback is servicing us, so there is no second consumer.

    Deliberately does not go through processMidiInputQueue(): that checks
    isRecording(), which stopMidiRecording() has already cleared by this point, so
    it would pop the messages and drop them on the floor. */
void AudioEngine::drainUnconsumedMidiInput() {
    const auto* tracksState = mTrackSnapshotHandler.getLatest();
    if (tracksState == nullptr) return;

    LiveMidiMessage msg;
    while (mMidiInputQueue.pop(msg)) {
        recordIncomingMidiMessageInternal(msg.message, msg.deviceIndex, msg.beat, *tracksState);
    }
}

void AudioEngine::flushActiveMidiNotes() {
    double currentBeat = getPlayheadBeats();
    int currentPass = mCurrentRecordPassIndex.load(std::memory_order_relaxed);
    for (int trackIdx = 0; trackIdx < kMaxTracks; ++trackIdx) {
        for (int pitch = 0; pitch < 128; ++pitch) {
            auto& activeNote = mActiveRecordingNotes[trackIdx][pitch];
            if (activeNote.active) {
                QueuedRecordedMidiNote note{ trackIdx, pitch, activeNote.startBeat, std::max(0.05, currentBeat - activeNote.startBeat), activeNote.velocity, currentPass };
                if (!mRecordedMidiNotesQueue.push(note)) {
                    mRecordedMidiQueueOverflow.store(true, std::memory_order_relaxed);
                }
                activeNote.active = false;
            }
        }
    }
}

void AudioEngine::processMidiInputQueue(const ProcessedTrackListState& tracksState) {
    LiveMidiMessage msg;
    bool isRec = isRecording();
    
    if (!isRec && mWasRecording.load(std::memory_order_relaxed)) {
        flushActiveMidiNotes();
    }
    mWasRecording.store(isRec, std::memory_order_relaxed);

    while (mMidiInputQueue.pop(msg)) {
        if (isRec) {
            recordIncomingMidiMessageInternal(msg.message, msg.deviceIndex, msg.beat, tracksState, msg.pitchOffsetCents);
        }
    }
}

void AudioEngine::recordIncomingMidiMessageInternal(const juce::MidiMessage& message, int deviceIndex, double currentBeat, const ProcessedTrackListState& tracksState, double pitchOffsetCents) {
    int currentPass = mCurrentRecordPassIndex.load(std::memory_order_relaxed);
    // Audio already holds its writer shut until RecordingTrack::startBeat. MIDI
    // used to accept notes during the count-in, so touching a key early made its
    // region begin before the audio take and made placement depend on the exact
    // moment of that touch. One boundary now governs both recording types.
    if (currentPass == 0
        && currentBeat < mRecordingStartBeat.load(std::memory_order_relaxed)) {
        return;
    }
    if (message.isNoteOn()) {
        for (const auto& track : tracksState.tracks) {
            if ((track.type == TrackType::Midi || track.type == TrackType::Drummer) && track.isArmed) {
                if (midiTrackListens(track.inputChannel, track.midiChannel, deviceIndex, message.getChannel())) {
                    int trackIdx = track.meterIndex;
                    int pitch = message.getNoteNumber();
                    if (trackIdx >= 0 && trackIdx < kMaxTracks && pitch >= 0 && pitch < 128) {
                        mActiveRecordingNotes[trackIdx][pitch] = { currentBeat, message.getFloatVelocity(), true, pitchOffsetCents };
                    }
                }
            }
        }
    } else if (message.isNoteOff()) {
        for (const auto& track : tracksState.tracks) {
            if ((track.type == TrackType::Midi || track.type == TrackType::Drummer) && track.isArmed) {
                if (midiTrackListens(track.inputChannel, track.midiChannel, deviceIndex, message.getChannel())) {
                    int trackIdx = track.meterIndex;
                    int pitch = message.getNoteNumber();
                    if (trackIdx >= 0 && trackIdx < kMaxTracks && pitch >= 0 && pitch < 128) {
                        auto& activeNote = mActiveRecordingNotes[trackIdx][pitch];
                        if (activeNote.active) {
                            QueuedRecordedMidiNote note{ trackIdx, pitch, activeNote.startBeat, std::max(0.05, currentBeat - activeNote.startBeat), activeNote.velocity, currentPass, activeNote.pitchOffsetCents };
                            if (!mRecordedMidiNotesQueue.push(note)) {
                                mRecordedMidiQueueOverflow.store(true, std::memory_order_relaxed);
                            }
                            activeNote.active = false;
                        }
                    }
                }
            }
        }
    }
}



juce::File AudioEngine::resolveSFZSampleFile(const std::string& sampleVal, const juce::File& parentDir) {
    if (sampleVal.empty()) return {};
    juce::File sampleFile = parentDir.getChildFile(sampleVal);
    if (!sampleFile.existsAsFile() || sampleFile.isSymbolicLink()) return {};
    if (!sampleFile.isAChildOf(parentDir) && sampleFile.getParentDirectory().getFullPathName() != parentDir.getFullPathName()) return {};
    return sampleFile;
}

std::unique_ptr<juce::AudioFormatReader> AudioEngine::createSFZAudioReader(const juce::File& file, juce::AudioFormatManager& formatManager) {
    return std::unique_ptr<juce::AudioFormatReader>(formatManager.createReaderFor(file));
}

/** Reads one recording into memory, counted against the 600 MB budget.
 *  Message thread; allocates. Sets `sound.buffer` and `sound.sampleRate`. */
bool AudioEngine::readSFZSampleBuffer(const juce::File& sampleFile, SampledInstrumentSound& sound, std::string& outErrorMsg,
                                      size_t& accumulatedBytes, juce::AudioFormatManager& formatManager,
                                      std::vector<PendingSfzDecode>& pending) {
    auto reader = createSFZAudioReader(sampleFile, formatManager);
    if (reader == nullptr) {
        outErrorMsg = "Failed to create audio reader for: " + sampleFile.getFileName().toStdString();
        return false;
    }
    if (reader->lengthInSamples > INT_MAX || reader->lengthInSamples < 0) {
        outErrorMsg = "Sample length exceeds INT_MAX or is negative.";
        return false;
    }
    const uint64_t byteCost = static_cast<uint64_t>(reader->lengthInSamples) * reader->numChannels * sizeof(float);
    if (accumulatedBytes + byteCost > 600 * 1024 * 1024) { outErrorMsg = "Memory limit (600MB) exceeded."; return false; }
    // Two channels at most: the player has a left side and a right side.
    const int channels = reader->numChannels > 1 ? 2 : 1;
    try {
        sound.buffer = std::make_shared<juce::AudioBuffer<float>>(channels, static_cast<int>(reader->lengthInSamples));
    } catch (const std::bad_alloc&) {
        outErrorMsg = "Failed to allocate memory buffer.";
        return false;
    }
    accumulatedBytes += byteCost;
    sound.sampleRate = reader->sampleRate;
    // The decode is queued, not done here: every check above (and the budget) stays
    // in file order; only the filling of already-allocated buffers runs in parallel.
    pending.push_back({std::move(reader), sound.buffer});
    return true;
}

/**
 * F64 (2026-10-13): fill every queued recording, a few at a time.
 *
 * WHY: the 415 MB distorted guitar took 10 s to load in the Debug build against
 * the 5 s F22/F23 promise (which was set FOR the unoptimised build) -- one file
 * decoded after another on one thread. Each recording has its own reader (its
 * own open file and decoder) and its own buffer, so they share nothing and can be
 * decoded side by side. Workers take the next index from one atomic counter.
 * Side effects: fills each buffer; the right channel too (F64: before, only the
 * left was read, so stereo instruments played as the left microphone alone).
 * Blocks the calling (message) thread until all are done, as the old loop did.
 */
static bool decodeSfzSamples(std::vector<PendingSfzDecode>& pending, std::string& outErrorMsg) {
    auto decodeOne = [](PendingSfzDecode& job) {
        const int channels = job.buffer->getNumChannels();
        job.reader->read(job.buffer.get(), 0, job.buffer->getNumSamples(), 0, true, channels > 1);
    };
    // A failure anywhere -- a decoder throwing, memory running out -- must come back as
    // the ordinary "this instrument could not be loaded" answer. An exception escaping
    // a thread, or a std::thread destroyed while still running, ends the whole program
    // (independent re-review finding 3, 2026-10-13). So every worker catches, the first
    // failure is kept, the others stop taking work, and all are joined before return.
    std::atomic<size_t> next{0};
    std::mutex failureLock;
    std::string failure;
    auto work = [&] {
        try {
            for (size_t i; (i = next.fetch_add(1)) < pending.size();) decodeOne(pending[i]);
        } catch (const std::exception& e) {
            const std::lock_guard<std::mutex> hold(failureLock);
            if (failure.empty()) failure = e.what();
            next.store(pending.size());
        } catch (...) {
            const std::lock_guard<std::mutex> hold(failureLock);
            if (failure.empty()) failure = "unknown error";
            next.store(pending.size());
        }
    };
    const size_t workers = std::min<size_t>(std::clamp(std::thread::hardware_concurrency(), 1u, 4u), pending.size());
    std::vector<std::thread> pool;
    try {
        for (size_t w = 1; w < workers; ++w) pool.emplace_back(work);
    } catch (...) {
        // Could not start another thread: fine, fewer workers share the list.
    }
    work();   // this thread decodes too
    for (auto& t : pool) t.join();
    if (failure.empty()) return true;
    outErrorMsg = "Failed to decode a recording: " + failure;
    return false;
}

/** Fits the file's loop points inside the recording. A loop that cannot fit
 *  plays once instead, and the load report says which sample and why. */
static void fitSfzLoop(const SfzRegionSettings& set, SampledInstrumentSound& sound, std::vector<std::string>& warnings) {
    sound.loopMode = set.loopMode;
    if (set.loopMode != SfzLoopMode::LoopContinuous && set.loopMode != SfzLoopMode::LoopSustain) return;
    const long long last = static_cast<long long>(sound.buffer->getNumSamples()) - 1;
    const long long end = std::min(set.loopEnd, last);
    if (set.loopStart < 0 || end <= set.loopStart) {
        warnings.push_back("'" + set.sample + "': its loop does not fit inside the recording; it plays once");
        sound.loopMode = SfzLoopMode::NoLoop;
        return;
    }
    if (end < set.loopEnd)
        warnings.push_back("'" + set.sample + "': loop_end is past the end of the recording; the last frame is used");
    sound.loopStart = static_cast<int>(set.loopStart);
    sound.loopEnd = static_cast<int>(end);
}

/** Copies the checked settings onto a sound whose recording is loaded. */
static void applySfzSettings(const SfzRegionSettings& set, SampledInstrumentSound& sound, std::vector<std::string>& warnings) {
    sound.loNote = set.loKey; sound.hiNote = set.hiKey; sound.rootNote = set.rootKey;
    sound.loVel = set.loVel; sound.hiVel = set.hiVel;
    sound.tuneCents = set.tuneCents; sound.gain = set.gain;
    sound.releaseTrigger = set.releaseTrigger;
    sound.loRand = set.loRand; sound.hiRand = set.hiRand;
    sound.seqLength = set.seqLength; sound.seqPosition = set.seqPosition;
    if (set.seqPosition > set.seqLength)
        warnings.push_back("'" + set.sample + "': seq_position is beyond seq_length, so it never plays");
    sound.fileRelease = set.ampegRelease;
    const long long last = std::max(0LL, static_cast<long long>(sound.buffer->getNumSamples()) - 1);
    sound.startOffset = static_cast<int>(std::clamp(set.offset, 0LL, last));
    fitSfzLoop(set, sound, warnings);
}

bool AudioEngine::loadSFZRegion(const SfzRegionSpec& region, const std::string& defaultPath, const juce::File& parentDir,
                                SampledInstrumentSound& sound, SfzLoadReport& report, std::string& outErrorMsg,
                                size_t& accumulatedBytes, juce::AudioFormatManager& formatManager,
                                std::vector<PendingSfzDecode>& pending) {
    SfzRegionSettings settings;
    if (!readSfzRegionSettings(region.opcodes, defaultPath, settings, report.notUsed, report.warnings, outErrorMsg))
        return false;
    const juce::File sampleFile = resolveSFZSampleFile(settings.sample, parentDir);
    if (sampleFile == juce::File{}) {
        outErrorMsg = "Sample file not resolved: " + settings.sample;
        return false;
    }
    if (!readSFZSampleBuffer(sampleFile, sound, outErrorMsg, accumulatedBytes, formatManager, pending)) return false;
    applySfzSettings(settings, sound, report.warnings);
    return true;
}

/** Says, in the app log, what the instrument file asked for that the player
 *  does not do -- so a skipped setting is a line someone can read, not a
 *  silent difference in sound. */
static void logSfzLoadReport(const std::string& sfzFilePath, size_t regions, const SfzLoadReport& report) {
    std::cout << "[SFZ] Loaded " << regions << " regions for file: " << sfzFilePath << std::endl;
    const std::string name = juce::File(sfzFilePath).getFileName().toStdString();
    if (!report.notUsed.empty()) {
        std::string names;
        for (const auto& n : report.notUsed) names += (names.empty() ? "" : ", ") + n;
        writeGlobalAppLog("AudioEngine", "SFZ '" + name + "': settings the player does not use: " + names);
    }
    const size_t shown = std::min<size_t>(report.warnings.size(), 8);
    for (size_t i = 0; i < shown; ++i) writeGlobalAppLog("AudioEngine", "SFZ '" + name + "': " + report.warnings[i]);
    if (report.warnings.size() > shown)
        writeGlobalAppLog("AudioEngine", "SFZ '" + name + "': and " + std::to_string(report.warnings.size() - shown) + " more");
}

bool AudioEngine::loadSFZFile(const std::string& sfzFilePath) {
    std::vector<SampledInstrumentSound> newInstrument;
    std::string errorMsg;
    if (!validateAndParseSFZ(sfzFilePath, newInstrument, errorMsg)) {
        return false;
    }
    swapInstrumentSnapshot(std::move(newInstrument));
    return true;
}

const std::vector<SampledInstrumentSound>& AudioEngine::getCurrentInstrument() const {
    static const std::vector<SampledInstrumentSound> empty;
    auto* snapshot = mCurrentInstrumentSnapshot.load(std::memory_order_acquire);
    if (snapshot != nullptr) return snapshot->sounds;
    return empty;
}

void AudioEngine::swapTrackInstrumentSnapshot(int trackIndex, std::vector<SampledInstrumentSound> newSounds) {
    if (trackIndex < 0 || trackIndex >= kMaxTracks) return;
    InstrumentSnapshot* newSnapshot = nullptr;
    if (!newSounds.empty()) {
        newSnapshot = new InstrumentSnapshot();
        newSnapshot->sounds = std::move(newSounds);
        // Worked out once here, so a key release on the audio thread can skip
        // the search when the instrument has no release recordings at all.
        for (const auto& sound : newSnapshot->sounds)
            newSnapshot->hasReleaseRecordings = newSnapshot->hasReleaseRecordings || sound.releaseTrigger;
        newSnapshot->refCount.store(0, std::memory_order_relaxed);
        newSnapshot->retiredGeneration = 0;
    }
    InstrumentSnapshot* oldSnapshot = mTrackInstrumentSnapshots[trackIndex].exchange(newSnapshot, std::memory_order_acq_rel);
    if (oldSnapshot != nullptr) {
        oldSnapshot->retiredGeneration = mProcessBlockCount.load(std::memory_order_acquire);
        const juce::ScopedLock sl(mRetiredInstrumentsLock);
        mRetiredInstruments.push_back(oldSnapshot);
    }
}

namespace {

/** F73: one copy of an instrument's recordings, however many tracks -- or engines (an
 *  export builds its own) -- play it.
 *
 *  WHY. Each track decoded its instrument's samples itself, so the same piano on two
 *  tracks cost twice, and every export decoded the song's instruments again beside the
 *  live ones. The 64-track run (Q2, 2026-10-24) reached 3.4 GB this way.
 *
 *  HOW. The shelf keeps only WEAK references to the decoded buffers: it never keeps an
 *  instrument alive. A buffer is shared while some track's snapshot still holds it; when
 *  the last one lets go, the memory goes. An entry is reused only if the .sfz and every
 *  sample it names have the same size and time as when they were decoded.
 *  Message thread and job threads: one mutex. Never the audio thread. The method names are
 *  unique on purpose: tools/check_rt_callgraph.py links calls by name, and a method called
 *  `find` was taken for every map lookup on the audio path. */
class InstrumentShelf {
public:
    static InstrumentShelf& instance() { static InstrumentShelf shelf; return shelf; }

    bool borrowInstrument(const std::string& path, std::vector<SampledInstrumentSound>& out) {
        const auto revision = revisionOf(path);
        std::lock_guard<std::mutex> g(mLock);
        auto it = mEntries.find(path);
        if (it == mEntries.end() || revision.empty() || it->second.revision != revision) return false;
        std::vector<SampledInstrumentSound> sounds = it->second.shape;
        for (size_t i = 0; i < sounds.size(); ++i)
            if (!(sounds[i].buffer = it->second.buffers[i].lock())) { mEntries.erase(it); return false; }
        out = std::move(sounds);
        return true;
    }

    void rememberInstrument(const std::string& path, const std::vector<SampledInstrumentSound>& sounds) {
        Entry entry{revisionOf(path), sounds, {}};
        if (entry.revision.empty()) return;
        for (auto& sound : entry.shape) {
            entry.buffers.push_back(sound.buffer);
            sound.buffer.reset();   // the shape holds no audio; the weak list points at it
        }
        std::lock_guard<std::mutex> g(mLock);
        pruneExpired();
        mEntries[path] = std::move(entry);
    }

private:
    struct Entry {
        std::string revision;
        std::vector<SampledInstrumentSound> shape;
        std::vector<std::weak_ptr<juce::AudioBuffer<float>>> buffers;
    };

    /** size@time of the .sfz and of every sample it names; "" when that cannot be read. */
    static std::string revisionOf(const std::string& path) {
        const juce::File sfz(path);
        std::vector<SfzSampleDependency> deps;
        std::string error;
        if (!sfz.existsAsFile() || !collectSfzSampleDependencies(sfz, deps, error)) return {};
        std::string revision = std::to_string(sfz.getSize()) + "@" + std::to_string(sfz.getLastModificationTime().toMilliseconds());
        for (const auto& d : deps)
            revision += "|" + std::to_string(d.source.getSize()) + "@" + std::to_string(d.source.getLastModificationTime().toMilliseconds());
        return revision;
    }

    void pruneExpired() {
        for (auto it = mEntries.begin(); it != mEntries.end();) {
            const bool gone = std::any_of(it->second.buffers.begin(), it->second.buffers.end(),
                                          [](const auto& w) { return w.expired(); });
            it = gone ? mEntries.erase(it) : std::next(it);
        }
    }

    std::mutex mLock;
    std::map<std::string, Entry> mEntries;
};

} // namespace

bool AudioEngine::loadSFZFileForTrack(int trackIndex, const std::string& sfzFilePath, std::string* outErrorMsg) {
    if (trackIndex < 0 || trackIndex >= kMaxTracks) return false;
    std::vector<SampledInstrumentSound> sounds;
    // F73: an instrument another track or engine already holds is shared, not decoded again.
    if (InstrumentShelf::instance().borrowInstrument(sfzFilePath, sounds)) {
        swapTrackInstrumentSnapshot(trackIndex, std::move(sounds));
        return true;
    }
    std::string errorMsg;
    if (!validateAndParseSFZ(sfzFilePath, sounds, errorMsg)) {
        if (outErrorMsg) *outErrorMsg = errorMsg;
        return false;
    }
    InstrumentShelf::instance().rememberInstrument(sfzFilePath, sounds);
    swapTrackInstrumentSnapshot(trackIndex, std::move(sounds));
    return true;
}

bool AudioEngine::validateAndParseSFZ(const std::string& sfzFilePath, std::vector<SampledInstrumentSound>& outSounds, std::string& outErrorMsg) {
    juce::File sfzFile(sfzFilePath);
    if (!sfzFile.existsAsFile()) { outErrorMsg = "SFZ file does not exist: '" + sfzFilePath + "'."; return false; }
    if (sfzFile.getSize() > 16 * 1024 * 1024) { outErrorMsg = "SFZ file exceeds 16 MiB: '" + sfzFilePath + "'."; return false; }
    // R28 stage 7, Sowily's decision 2026-09-10: no wall-clock budget here -- it
    // measured how busy the machine was, not how large the instrument was. The
    // guards are things that do not move: at most 128 regions and at most 600 MB
    // of decoded samples. A deterministic input always gets the same answer.
    const SfzDocument doc = parseSfzText(sfzFile.loadFileAsString().toStdString());
    SfzLoadReport report;
    report.warnings = doc.warnings;
    std::vector<SampledInstrumentSound> loadedSounds;
    size_t totalBytes = 0;
    juce::AudioFormatManager formatManager;
    MusiqueBox::registerToccoFormats(formatManager);
    std::vector<PendingSfzDecode> pending;   // F64: decoded together after every check passed
    for (const auto& region : doc.regions) {
        if (loadedSounds.size() >= 128) { outErrorMsg = "Region limit (128) exceeded."; return false; }
        SampledInstrumentSound sound;
        if (!loadSFZRegion(region, doc.defaultPath, sfzFile.getParentDirectory(), sound, report,
                           outErrorMsg, totalBytes, formatManager, pending)) {
            if (outErrorMsg.empty()) outErrorMsg = "Failed to parse region line.";
            return false;
        }
        loadedSounds.push_back(std::move(sound));
    }
    if (!decodeSfzSamples(pending, outErrorMsg)) return false;
    if (loadedSounds.empty()) { outErrorMsg = "No valid regions found in '" + sfzFilePath + "'."; return false; }
    logSfzLoadReport(sfzFilePath, loadedSounds.size(), report);
    outSounds = std::move(loadedSounds);
    return true;
}

void AudioEngine::auditionVoice(const std::string& voiceId, int note, float velocity) {
    writeGlobalAppLog("AUDITION_VOICE", "voiceId=" + voiceId + " note=" + std::to_string(note) + " vel=" + std::to_string(velocity));
    triggerSampledNote(0, note, velocity, 0, 0.01f, 0.2f, 0.8f, 0.3f, 0.0);
}

int AudioEngine::sweepOrphanPassFiles(const juce::File& directory, std::vector<std::string>* outRemovedPaths) {
    if (!directory.isDirectory()) return 0;
    juce::Array<juce::File> files;
    directory.findChildFiles(files, juce::File::findFiles, true, "*_pass_*.wav");
    int count = 0;
    for (const auto& file : files) {
        if (file.getSize() <= 104) {
            juce::String fileName = file.getFileName();
            int passIdxPos = fileName.lastIndexOf("_pass_");
            if (passIdxPos > 0) {
                juce::String stem = fileName.substring(0, passIdxPos);
                juce::File parentTake = file.getParentDirectory().getChildFile(stem + ".wav");
                if (parentTake.existsAsFile()) {
                    std::string pathStr = file.getFullPathName().toStdString();
                    if (file.deleteFile()) {
                        count++;
                        writeGlobalAppLog("AudioEngine", "sweepOrphanPassFiles: removed zero-audio orphan " + pathStr);
                        if (outRemovedPaths) outRemovedPaths->push_back(pathStr);
                    }
                }
            }
        }
    }
    return count;
}

/**
 * Publish the master insert chain in the form the audio thread reads it
 * (F39c sitting 1). Message thread only.
 *
 * WHY THE CONVERSION MOVED HERE. processMasterInserts used to take a
 * juce::CriticalSection, copy the whole vector of InsertEffects, and then run
 * processInsertEffect over every entry -- which copies a std::map of parameters
 * per insert and allocates a pair of IIR coefficient objects for an EQ. A lock
 * and three kinds of heap allocation, on the audio thread, every block, against
 * CONVENTIONS.md section 1. Every TRACK has published its inserts pre-processed
 * since long before this; the master does the same now, and that is also what
 * lets both share one insert switch: they hand it the same kind of thing.
 */
void AudioEngine::updateMasterInserts(const std::vector<InsertEffect>& inserts,
                                      const std::vector<AutomationLane>& automationLanes) {
    double sr = mSampleRate.load(std::memory_order_relaxed);
    if (sr <= 0.0) sr = 44100.0;

    syncMasterHostedPlugins(inserts);
    auto* snapshot = new ProcessedMasterInsertState();
    snapshot->inserts.reserve(inserts.size());
    const int maxBlock = std::max(2048, mBlockSize.load(std::memory_order_relaxed));
    for (size_t s = 0; s < inserts.size(); ++s) {
        snapshot->inserts.push_back(processInsertEffect(inserts[s], sr));
        if (s < TrackDsp::kMaxPluginsPerTrack)
            mMasterDsp.ensureSlotPrepared(static_cast<int>(s), sr, maxBlock);
    }
    snapshot->automationLanes.reserve(automationLanes.size());
    for (const auto& lane : automationLanes) {
        auto parsed = parseAutomationLane(lane);
        if (!parsed.insertId.empty()) {
            for (size_t s = 0; s < snapshot->inserts.size(); ++s)
                if (snapshot->inserts[s].id == parsed.insertId) { parsed.insertIndex = static_cast<int>(s); break; }
        }
        snapshot->automationLanes.push_back(std::move(parsed));
    }
    // A master compressor can duck against a track the same way a track one
    // can, and the meter index has to be resolved HERE -- the audio thread must
    // not walk mTrackMeterMap (R25 s3 rule 2).
    for (auto& insert : snapshot->inserts) {
        insert.sidechainMeterIndex = insert.sidechainTrackId.empty()
                                   ? -1
                                   : getMeterIndexForTrack(insert.sidechainTrackId);
    }

    snapshot->asTrack.id = "master";
    snapshot->asTrack.meterIndex = -1;
    snapshot->asTrack.inserts = snapshot->inserts;
    snapshot->asTrack.automationLanes = snapshot->automationLanes;
    mMasterInsertSnapshotHandler.publish(snapshot);
    mHasMasterInserts.store(!inserts.empty(), std::memory_order_release);
}

/**
 * The master bus insert chain, run through the SAME switch a track runs through
 * (F39c sitting 1, clauses 1 and 2).
 *
 * The eight effects F39 added -- Gate, De-Esser, Saturation, Stereo Width,
 * Pitch Shift, Modulation Delay, Amp Simulator and Pedalboard -- process here
 * now. They did not before: this function had its own if-chain that classified
 * six types and let the other eight fall through into nothing.
 *
 * F39c sitting 2 publishes the master's own lanes in the same immutable
 * snapshot as its insert chain, so the audio thread observes one coherent view.
 *
 * Audio thread: allocates nothing, takes no lock.
 */
void AudioEngine::processMasterInserts(juce::AudioBuffer<float>& buffer, int numSamples, double startBeat) {
    if (!mHasMasterInserts.load(std::memory_order_relaxed)) return;
    if (buffer.getNumChannels() == 0 || numSamples <= 0) return;

    const auto* state = mMasterInsertSnapshotHandler.updateAndGet();
    if (state == nullptr || state->inserts.empty()) return;

    double sr = mSampleRate.load(std::memory_order_relaxed);
    if (sr <= 0.0) sr = 44100.0;

    static juce::MidiBuffer emptyMidi;   // never given events, so never allocates
    applyTrackDsp(mMasterDsp, state->asTrack, buffer, numSamples, startBeat, emptyMidi);
}

bool AudioEngine::loadReferenceTrack(const std::string& filePath, std::string* outError) {
    juce::File file(filePath);
    if (!file.existsAsFile()) {
        if (outError) *outError = "Reference track file does not exist: '" + filePath + "'";
        return false;
    }
    std::unique_ptr<juce::AudioFormatReader> reader(mFormatManager.createReaderFor(file));
    if (!reader) {
        if (outError) *outError = "Unsupported audio format for reference track: '" + filePath + "'";
        return false;
    }
    // The same caps and the same catch the region loader has had since S-4. A header
    // declaring two billion samples is a memory attack, not a song (R21 s2 item 5).
    const juce::int64 maxSamples = 600000000;
    const unsigned int maxChannels = 64;
    if (reader->lengthInSamples > maxSamples || reader->numChannels > maxChannels) {
        if (outError) {
            *outError = "Reference track '" + filePath + "' declares "
                      + std::to_string(reader->lengthInSamples) + " samples across "
                      + std::to_string(reader->numChannels) + " channels, over the limit of "
                      + std::to_string(maxSamples) + " samples and " + std::to_string(maxChannels) + " channels.";
        }
        return false;
    }

    // R25 s3 rule 2. The buffer used to be a member the audio thread read under a
    // lock that this function held while it read a whole file off disk -- an audio
    // callback landing during a reference-track load waited on a disk read. It is
    // built here in full and published; the audio thread adopts it between blocks.
    auto* loaded = new ReferenceTrackData();
    try {
        loaded->buffer.setSize(2, static_cast<int>(reader->lengthInSamples));
    } catch (const std::bad_alloc&) {
        delete loaded;
        if (outError) *outError = "Not enough memory to load reference track '" + filePath + "'.";
        return false;
    }
    loaded->buffer.clear();
    reader->read(&loaded->buffer, 0, static_cast<int>(reader->lengthInSamples), 0, true, true);
    loaded->sampleRate = static_cast<int>(reader->sampleRate);
    mReferenceSnapshotHandler.publish(loaded);
    mReferenceTrackReadPosition.store(0.0, std::memory_order_relaxed);
    mLoadedReferencePath = filePath;
    return true;
}

bool AudioEngine::matchReferenceTrackLoudness(ProjectState& project, double startBeat, double endBeat) {
    const auto* reference = mReferenceSnapshotHandler.getLatest();
    if (reference == nullptr || reference->buffer.getNumSamples() == 0) return false;

    RenderRangeToBufferCommand renderCmd(startBeat, endBeat, 44100);
    if (!renderCmd.execute(project)) return false;

    AudioMeasurements mixMeas = AudioMeasurementCalculator::compute(renderCmd.getBuffer(), 44100, endBeat - startBeat);
    AudioMeasurements refMeas = AudioMeasurementCalculator::compute(reference->buffer, reference->sampleRate, 0.0);

    if (mixMeas.silent || refMeas.silent) return false;

    float deltaGainDb = mixMeas.rmsDbFS - refMeas.rmsDbFS;
    project.referenceTrackGainDb = deltaGainDb;
    project.referenceTrackMatched = true;
    setReferenceTrackGainDb(deltaGainDb);
    return true;
}

} // namespace MusiqueBox
