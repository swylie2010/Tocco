/**
 * AudioEngineFader.cpp -- F68 s1: how every track leaves its channel strip.
 * =============================================================================
 * THE SHAPE. A track's sound can leave its strip three ways: to the master, to a
 * bus it is routed to, and through a send. Before F68 each way did its own
 * arithmetic, and two of them were wrong: a track routed to a bus lost its pan and
 * its volume/pan automation, and a post-fader send ignored the automation, so a
 * fade on a vocal did not fade its reverb. Now there is ONE fader stage
 * (mixThroughFader) and every way out goes through it:
 *
 *     master  = fader stage with pan           (FaderTap{0 dB, pan})
 *     bus out = fader stage with pan           (same tap, other destination)
 *     post-fader send = fader stage, no pan, + the send level
 *     pre-fader send  = the strip's signal x the send level (no fader at all)
 *
 * The fader stage reads volume and pan from the ONE automation resolver
 * (state/AutomationResolver.h) in every automation mode, unless the musician is
 * holding that control right now (a live override, set from the message thread).
 * Inside an audio block the gain is a straight line between the values at every
 * automation point that falls inside the block, so a step lands on its own sample.
 *
 * SOLO (plan §2 rule 7). While any track or VCA group is soloed, a track is heard
 * if it is soloed (itself or by its group) and not muted. A bus is heard if it is
 * soloed, or if a heard track reaches it by its output or an active send -- solo a
 * vocal and you still hear its reverb return.
 *
 * Audio thread: no allocation, no lock (CONVENTIONS §1). Everything here reads the
 * published snapshot and fixed-size arrays.
 */
#include <engine/AudioEngine.h>

#include <state/AutomationResolver.h>
#include <state/MixRules.h>

#include <cmath>

namespace MusiqueBox {

namespace {

/** The volume and pan lanes of a processed track, found once per block. */
struct FaderLanes {
    const std::vector<AutomationPoint>* volume{nullptr};
    const std::vector<AutomationPoint>* pan{nullptr};
};

FaderLanes faderLanesOf(const std::vector<ProcessedAutomationLane>& lanes) {
    FaderLanes found;
    for (const auto& lane : lanes) {
        if (lane.points.empty()) continue;
        if (lane.parameterId == "volume") found.volume = &lane.points;
        else if (lane.parameterId == "pan") found.pan = &lane.points;
    }
    return found;
}

/** The earliest automation point of either lane inside (beat, limit), else limit. */
double nextFaderPoint(const FaderLanes& lanes, double beat, double limit) {
    double next = limit;
    if (lanes.volume) next = std::min(next, automation::nextPointBeat(*lanes.volume, beat, limit));
    if (lanes.pan) next = std::min(next, automation::nextPointBeat(*lanes.pan, beat, limit));
    return next;
}

/** Left and right gains for one moment of the fader. */
struct ChannelGains { float left{1.0f}; float right{1.0f}; };

} // namespace

/** VCA level and the mute/solo a VCA group adds to a track (state/MixRules.h, shared with the agent). */
AudioEngine::MixFacts AudioEngine::mixFactsFor(const ProcessedTrackInfo& track,
                                               const ProcessedTrackListState& state) const noexcept {
    const auto facts = mix::factsFor(track, state.vcaGroups);
    return {facts.muted, facts.soloed, facts.vcaDb};
}

/** True while any track is soloed, itself or through its VCA group. */
bool AudioEngine::soloIsActive(const ProcessedTrackListState& state) const noexcept {
    return mix::soloActive(state.tracks, state.vcaGroups);
}

/** The fader's channel gains at `beat`. Side::Before reads the value arriving at a step. */
static ChannelGains gainsAt(const ProcessedTrackInfo& track, const FaderLanes& lanes, float liveVolDb,
                            float livePan, double beat, automation::Side side, float extraDb,
                            bool applyPan, int destChannels) {
    const float volDb = !std::isnan(liveVolDb) ? liveVolDb
        : (lanes.volume ? automation::valueAt(*lanes.volume, beat, track.volumeDb, side) : track.volumeDb);
    const float pan = !applyPan ? 0.0f
        : (!std::isnan(livePan) ? livePan
           : (lanes.pan ? automation::valueAt(*lanes.pan, beat, track.pan, side) : track.pan));
    const float gain = std::pow(10.0f, (volDb + extraDb) / 20.0f);
    // Bus buffers are allocated wider than stereo; pan still means channel 0 vs channel 1.
    if (destChannels < 2) return {gain, gain};
    return {gain * std::clamp(1.0f - pan, 0.0f, 1.0f), gain * std::clamp(1.0f + pan, 0.0f, 1.0f)};
}

/** Adds `src` to `dest` over samples [from, to) with each channel's gain moving
    in a straight line from `a` (at `from`) towards `b` (at `to`). Channel 0 is left;
    every later channel takes the right gain -- bus buffers are wider than stereo, and
    while track buffers are stereo only channel 1 ever carries sound. */
static void addRamp(juce::AudioBuffer<float>& dest, const juce::AudioBuffer<float>& src,
                    int from, int to, ChannelGains a, ChannelGains b) {
    const int length = to - from;
    if (length <= 0) return;
    for (int c = 0; c < dest.getNumChannels() && c < src.getNumChannels(); ++c) {
        const float g0 = c == 0 ? a.left : a.right;
        const float g1 = c == 0 ? b.left : b.right;
        const float step = (g1 - g0) / static_cast<float>(length);
        const float* in = src.getReadPointer(c);
        float* out = dest.getWritePointer(c);
        for (int s = from; s < to; ++s) out[s] += in[s] * (g0 + step * static_cast<float>(s - from));
    }
}

/**
 * The one fader stage (see the file header). Splits the block at every volume or
 * pan point inside it; each piece is a straight-line ramp between the values the
 * resolver gives at its two ends, so a step is exact to the sample.
 */
void AudioEngine::mixThroughFader(juce::AudioBuffer<float>& dest, const juce::AudioBuffer<float>& src,
                                  const ProcessedTrackInfo& track, FaderTap tap,
                                  double startBeat, int numSamples) {
    const int n = std::min(dest.getNumSamples(), numSamples);
    const auto lanes = faderLanesOf(track.automationLanes);
    const auto live = liveFaderOverride(track.meterIndex);
    const auto view = mTimeConverter.audioView();
    const double endBeat = view.advanceBeats(startBeat, n);
    const double sr = getSampleRate() > 0.0 ? getSampleRate() : 44100.0;
    const int channels = dest.getNumChannels();
    auto gains = [&](double beat, automation::Side side) {
        return gainsAt(track, lanes, live.volumeDb, live.pan, beat, side, tap.extraDb, tap.applyPan, channels);
    };
    double segBeat = startBeat;
    int segSample = 0;
    ChannelGains from = gains(startBeat, automation::Side::After);
    if (!mIsPlaying.load(std::memory_order_relaxed)) {
        addRamp(dest, src, 0, n, from, from);
        return;
    }
    while (segSample < n) {
        const double nextBeat = nextFaderPoint(lanes, segBeat, endBeat);
        const bool last = nextBeat >= endBeat;
        const int nextSample = last ? n
            : std::clamp(static_cast<int>(std::lround(view.beatsToSecondsSpan(startBeat, nextBeat) * sr)), segSample, n);
        addRamp(dest, src, segSample, nextSample, from, gains(last ? endBeat : nextBeat, automation::Side::Before));
        if (last) break;
        from = gains(nextBeat, automation::Side::After);
        segBeat = nextBeat;
        segSample = nextSample;
    }
}

/** A pre-fader send: the strip's signal times the send level, no fader, no pan. */
static void addPreFaderSend(juce::AudioBuffer<float>& bus, const juce::AudioBuffer<float>& src,
                            float sendDb, int channels, int numSamples) {
    const float gain = juce::Decibels::decibelsToGain(sendDb);
    for (int c = 0; c < channels; ++c) bus.addFrom(c, 0, src, c, 0, numSamples, gain);
}

/** Feeds every active send of a heard track into its bus, and marks that bus as fed. */
void AudioEngine::feedSends(const ProcessedTrackInfo& track, const ProcessedTrackListState& state,
                            const juce::AudioBuffer<float>& trackBuffer, float vcaDb, double startBeat,
                            int numSamples, std::array<bool, kMaxTracks>& busFed) {
    for (const auto& send : track.sends) {
        if (send.isBypassed) continue;
        const auto* bus = busTrackById(state, send.targetTrackId);
        if (bus == nullptr) continue;
        auto& busBuf = mBusBuffers[bus->meterIndex];
        if (send.isPreFader)
            addPreFaderSend(busBuf, trackBuffer, send.sendLevelDb, std::min(busBuf.getNumChannels(), trackBuffer.getNumChannels()), numSamples);
        else
            mixThroughFader(busBuf, trackBuffer, track, FaderTap{send.sendLevelDb + vcaDb, false}, startBeat, numSamples);
        busFed[static_cast<size_t>(bus->meterIndex)] = true;
    }
}

/** The bus track `id` names, if it exists and is a bus with a meter slot. */
const ProcessedTrackInfo* AudioEngine::busTrackById(const ProcessedTrackListState& state,
                                                    const std::string& id) const noexcept {
    if (id.empty() || id == "master") return nullptr;
    for (const auto& candidate : state.tracks)
        if (candidate.id == id)
            return (candidate.type == TrackType::Bus && candidate.meterIndex >= 0
                    && candidate.meterIndex < kMaxTracks) ? &candidate : nullptr;
    return nullptr;
}

/** Sends a heard track's strip to its output: its bus if it names one, else the master. */
void AudioEngine::routeTrackOutput(const ProcessedTrackInfo& track, const ProcessedTrackListState& state,
                                   juce::AudioBuffer<float>& master, float vcaDb, double startBeat,
                                   int numSamples, std::array<bool, kMaxTracks>& busFed) {
    const auto* bus = busTrackById(state, track.outputTrackId);
    auto& dest = bus != nullptr ? mBusBuffers[bus->meterIndex] : master;
    mixThroughFader(dest, mTrackBuffer, track, FaderTap{vcaDb, true}, startBeat, numSamples);
    if (bus != nullptr) busFed[static_cast<size_t>(bus->meterIndex)] = true;
}

/** Renders each source track and sends it on its way (step 1 of the mix). */
void AudioEngine::mixSourceTracks(const ProcessedTrackListState& state, const juce::AudioBuffer<float>& input,
                                  juce::AudioBuffer<float>& output, double startBeat, int numSamples,
                                  bool soloActive, std::array<bool, kMaxTracks>& busFed) {
    for (const auto& track : state.tracks) {
        if (track.type == TrackType::Bus) continue;
        renderSingleTrack(track, state, input, output, startBeat, numSamples, mTrackBuffer, soloActive);
        const auto facts = mixFactsFor(track, state);
        if (facts.muted || (soloActive && !facts.soloed)) continue;
        feedSends(track, state, mTrackBuffer, facts.vcaDb, startBeat, numSamples, busFed);
        routeTrackOutput(track, state, output, facts.vcaDb, startBeat, numSamples, busFed);
    }
}

/**
 * How many buses a bus passes through before the master: 0 = straight to the master, 1 = into
 * a bus that goes to the master, and so on. A chain that never reaches the master (A -> B -> A)
 * answers 0, so those buses play to the master rather than going silent.
 */
template <typename FindBus>
static int busHopsToMaster(const ProcessedTrackListState& state, const ProcessedTrackInfo& bus,
                           const FindBus& findBus) noexcept {
    int hops = 0;
    for (const auto* next = findBus(bus.outputTrackId); next != nullptr; next = findBus(next->outputTrackId)) {
        if (++hops > static_cast<int>(state.tracks.size())) return 0;   // a loop
    }
    return hops;
}

/**
 * Runs each bus's effects over what reached it and sends the heard ones on: into the bus it
 * names, else the master. Buses furthest from the master go first, so a bus has received
 * everything routed into it before its own effects run.
 */
void AudioEngine::mixBusTracks(const ProcessedTrackListState& state, juce::AudioBuffer<float>& output,
                               double startBeat, int numSamples, bool soloActive,
                               const std::array<bool, kMaxTracks>& sourcesFed) {
    static juce::MidiBuffer sEmptyMidi;   // never given events, so it never allocates
    auto busFed = sourcesFed;             // plus what buses feed into the buses after them
    const auto findBus = [&](const std::string& id) { return busTrackById(state, id); };
    std::array<int, kMaxTracks> hops{};
    int deepest = 0;
    for (const auto& track : state.tracks) {
        if (track.type != TrackType::Bus || track.meterIndex < 0 || track.meterIndex >= kMaxTracks) continue;
        hops[static_cast<size_t>(track.meterIndex)] = busHopsToMaster(state, track, findBus);
        deepest = std::max(deepest, hops[static_cast<size_t>(track.meterIndex)]);
    }
    for (int depth = deepest; depth >= 0; --depth) {
        for (const auto& track : state.tracks) {
            if (track.type != TrackType::Bus || track.meterIndex < 0 || track.meterIndex >= kMaxTracks) continue;
            if (hops[static_cast<size_t>(track.meterIndex)] != depth) continue;
            auto& busInput = mBusBuffers[track.meterIndex];
            applyTrackDsp(mTrackDsp[track.meterIndex], track, busInput, numSamples, startBeat, sEmptyMidi);
            updateTrackPeakMeter(busInput, track.meterIndex, numSamples);
            const auto facts = mixFactsFor(track, state);
            const bool fed = busFed[static_cast<size_t>(track.meterIndex)];
            if (facts.muted || (soloActive && !facts.soloed && !fed)) continue;
            const auto* next = depth > 0 ? busTrackById(state, track.outputTrackId) : nullptr;
            auto& dest = next != nullptr ? mBusBuffers[next->meterIndex] : output;
            mixThroughFader(dest, busInput, track, FaderTap{facts.vcaDb, true}, startBeat, numSamples);
            if (next != nullptr) busFed[static_cast<size_t>(next->meterIndex)] = true;
        }
    }
}

void AudioEngine::renderAndMixTracks(const ProcessedTrackListState& tracksState, const juce::AudioBuffer<float>& inputBuffer,
                                     juce::AudioBuffer<float>& outputBuffer, double startBeat, int numSamples) {
    if (tracksState.tracks.empty()) {
        for (auto& voice : mVoices)
            if (voice.pitch >= 0 && voice.envelopeState != 0) voice.render(outputBuffer, numSamples);
        if (isPlaying()) renderTrackAudioRegions(outputBuffer, "", startBeat, numSamples);
        return;
    }
    jassert(mTrackBuffer.getNumSamples() >= numSamples);
    for (const auto& track : tracksState.tracks)
        if (track.type == TrackType::Bus && track.meterIndex >= 0 && track.meterIndex < kMaxTracks)
            mBusBuffers[track.meterIndex].clear(0, numSamples);
    const bool soloActive = soloIsActive(tracksState);
    std::array<bool, kMaxTracks> busFed{};
    mixSourceTracks(tracksState, inputBuffer, outputBuffer, startBeat, numSamples, soloActive, busFed);
    mixBusTracks(tracksState, outputBuffer, startBeat, numSamples, soloActive, busFed);
}

/** The control the musician is holding on this strip right now, if any (NaN = none). */
AudioEngine::LiveFader AudioEngine::liveFaderOverride(int meterIndex) const noexcept {
    if (meterIndex < 0 || meterIndex >= kMaxTracks) return {};
    return {mLiveVolumeDb[static_cast<size_t>(meterIndex)].load(std::memory_order_relaxed),
            mLivePan[static_cast<size_t>(meterIndex)].load(std::memory_order_relaxed)};
}

void AudioEngine::setLiveFaderOverride(const std::string& trackId, const std::string& parameterId, float value) {
    const int meter = getMeterIndexForTrack(trackId);
    if (meter < 0 || meter >= kMaxTracks) return;
    auto& slot = parameterId == "pan" ? mLivePan[static_cast<size_t>(meter)] : mLiveVolumeDb[static_cast<size_t>(meter)];
    if (parameterId == "pan" || parameterId == "volume") slot.store(value, std::memory_order_relaxed);
}

void AudioEngine::clearLiveFaderOverrides() {
    for (auto& v : mLiveVolumeDb) v.store(std::nanf(""), std::memory_order_relaxed);
    for (auto& p : mLivePan) p.store(std::nanf(""), std::memory_order_relaxed);
}

} // namespace MusiqueBox
