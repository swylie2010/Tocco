/*
==============================================================================
    OfflineRenderService.h - Unified Offline Rendering Engine Service
    Author: Antigravity / Fable
    
    Provides a single, sample-accurate offline rendering service for Tocco.
    Handles rendering beat ranges to buffer or file, managed progress &
    cancellation, atomic temp-file replacement (R18 s3), and track/plugin
    latency calculation.
==============================================================================
*/

#pragma once

#include <string>
#include <vector>
#include <memory>
#include <functional>
#include <algorithm>
#include <cmath>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include "engine/AudioEngine.h"
#include "state/StateModels.h"

namespace MusiqueBox {

struct OfflineRenderParams {
    double startBeat{0.0};
    double endBeat{4.0};
    int sampleRate{44100};
    std::string targetTrackOrBusId; // Soloes/isolates this track/bus if set
    std::vector<std::string> targetTrackIds; // Soloes/isolates these tracks if set
    // R36: targetTrackOrBusId is one stem of a set that must add up to the mix. A track stem
    // keeps the buses its sound passes through but not its sends; a bus stem holds what the
    // sends put into that bus. See isolateStem().
    bool stemIsolation{false};
    bool includeMasterChain{true};
    // Freeze tap: selected track after its inserts, before its fader, pan,
    // volume/pan automation, VCA, sends and output routing.
    bool renderTargetPreFader{false};
    // F68 s3: keep samples beyond full scale (no final clamp). Only a freeze asks for
    // it -- its file is float and the track's fader may still turn it down.
    bool keepOverFullScale{false};
    std::function<bool()> isCancelled{nullptr};
    std::function<void(float)> onProgress{nullptr};
};

struct OfflineRenderResult {
    bool success{false};
    std::string errorMessage;
    juce::AudioBuffer<float> buffer;
    int sampleRate{44100};
    int64_t numSamples{0};
    double startBeat{0.0};
    double endBeat{4.0};
    float peakMagnitude{0.0f};
    int latencySamples{0};
    /** F64: one sentence per instrument that could not be loaded. Its track was SILENT
     *  in this render (never a stand-in synth); a caller that presents the result as
     *  an instrument's sound -- a preview, a clip -- must treat this as a failure. */
    std::vector<std::string> instrumentWarnings;
};

struct FreezeRenderResult {
    bool success{false};
    std::string errorMessage;
    std::string filePath;
};

struct StemExportParams {
    double startBeat{0.0};
    double endBeat{4.0};
    int sampleRate{44100};
    std::string destinationFolder;
    std::string format{"wav"}; // "wav", "mp3", "aac", "m4a"
    int bitDepth{16};
    int bitrateKbps{192};
    bool includeMasterChain{false}; // Stems rendered BEFORE master chain unless requested
    std::vector<std::string> selectedTrackIds; // empty = export all non-muted tracks
    std::function<bool()> isCancelled{nullptr};
    std::function<void(float)> onProgress{nullptr};
};

struct StemExportResult {
    bool success{false};
    std::string errorMessage;
    std::vector<std::string> exportedFilePaths;
    int numTracksExported{0};
};

/** F53 s3: where rendered audio goes, one block at a time. Each call returns ""
    to carry on, or a sentence that stops the render. `begin` is told the length
    and rate before any audio is made, so it can refuse (budget, disk) or open a
    file; `write` receives `count` frames of `block` starting at `start`. */
struct RenderSink {
    std::function<std::string(int64_t frames, int sampleRate)> begin;
    std::function<std::string(const juce::AudioBuffer<float>& block, int start, int count)> write;
};

class OfflineRenderService {
public:
    /** Render into memory. Refused before allocating when the song would not
        fit ResourceBudget::offlineWorkingBytes (F53 s3). */    static OfflineRenderResult renderToBuffer(const ProjectState& project, const OfflineRenderParams& params);

    /** The one render loop. Everything else is a sink. The result carries no
        buffer; `numSamples` and `peakMagnitude` describe what was delivered. */
    static OfflineRenderResult renderToSink(const ProjectState& project, const OfflineRenderParams& params,
                                            const RenderSink& sink);

    /** Render to a file, writing each block as it is made (F53 s3): memory stays
        flat however long the song is. Refused before writing when the disk has
        no room. The result carries no buffer. */
    static OfflineRenderResult renderToFile(const ProjectState& project,
                                            const OfflineRenderParams& params,
                                            const std::string& filePath,
                                            int bitDepth = 16,
                                            const std::string& format = "wav",
                                            int bitrateKbps = 192,
                                            bool keepRenderedAudio = false);
    // keepRenderedAudio: also hand back the whole song in `buffer` (Publish
    // measures its loudness). That copy is held to the same budget as
    // renderToBuffer; every other export leaves it false.

    static StemExportResult exportStems(const ProjectState& project, const StemExportParams& params);

    /** F72 stage 3 test seam: the `failAtBlock`-th audio block any export writes after this call
        fails as a full disk does, or throws std::bad_alloc as running out of memory does. Once,
        then disarmed. 0 disarms. The shipped app never calls it. */
    static void setExportFaultForTests(int failAtBlock, bool throwBadAlloc = false);

private:
    /** Renders each track's stem into `stage` under a unique name. False with the reason in `result`. */
    static bool renderStemsInto(const ProjectState& project, const StemExportParams& params,
                                const std::vector<const Track*>& tracks, const juce::File& stage,
                                std::vector<juce::String>& names, StemExportResult& result);
public:

    /** F68 s3: how long a frozen render runs -- the last region's end plus a tail of
        kFreezeTailSeconds, so reverb and delay ring out in the frozen audio exactly as
        they did live. The frozen region on the timeline uses the same number. */
    static constexpr double kFreezeTailSeconds = 10.0;
    static double freezeEndBeat(const ProjectState& project, const Track& track);

    static FreezeRenderResult renderFreezeGeneration(
        const ProjectState& project,
        const std::string& trackId,
        std::function<bool()> isCancelled = {},
        std::function<void(float)> onProgress = {});
};

} // namespace MusiqueBox
