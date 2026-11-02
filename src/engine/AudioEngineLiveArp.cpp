/**
 * AudioEngineLiveArp.cpp
 * F67 stage 2: the AudioEngine's side of the live arpeggiator.
 *
 * Each block, every armed MIDI track with its arpeggiator on hands its keys and sustain
 * pedal to its LiveArpeggiator (engine/LiveArpeggiator.h) instead of to the voices, and
 * plays the notes the arpeggiator gives back at their exact samples. Everything here runs
 * on the AUDIO THREAD: fixed arrays only, no allocation, no locks, no files.
 *
 * Kept out of AudioEngine.cpp (already 7000+ lines) so this responsibility can be read
 * on its own. It touches the engine only through triggerNoteOn/Off.
 */
#include "AudioEngine.h"

namespace MusiqueBox {

bool AudioEngine::liveArpListens(const ProcessedTrackInfo& track) const {
    return track.type == TrackType::Midi && track.isArmed && track.arpeggiator.enabled
        && !trackHasHostedInstrument(track.meterIndex);   // a hosted plugin gets raw MIDI (named limit)
}

void AudioEngine::feedLiveArpeggio(LiveArpeggiator& arp, const ProcessedTrackInfo& track, const juce::MidiBuffer& midiMessages) {
    for (const auto metadata : midiMessages) {
        const auto msg = metadata.getMessage();
        int sourceDevice = -1, sourceChannel = 1;
        midiSourceForRoute(msg.getChannel(), sourceDevice, sourceChannel);
        if (!midiTrackListens(track.inputChannel, track.midiChannel, sourceDevice, sourceChannel)) continue;
        const int at = std::max(0, metadata.samplePosition);
        if (msg.isNoteOn()) arp.keyDown(msg.getNoteNumber(), msg.getFloatVelocity(), at, mLiveArpEvents);
        else if (msg.isNoteOff()) arp.keyUp(msg.getNoteNumber(), at, mLiveArpEvents);
        else if (msg.isSustainPedalOn()) arp.pedal(true, at, mLiveArpEvents);
        else if (msg.isSustainPedalOff()) arp.pedal(false, at, mLiveArpEvents);
    }
}

void AudioEngine::playLiveArpEvents(const ProcessedTrackListState& tracksState, int meterIndex) {
    for (int i = 0; i < mLiveArpEvents.count; ++i) {
        const auto& e = mLiveArpEvents.events[static_cast<size_t>(i)];
        if (e.on) triggerNoteOn(&tracksState, meterIndex, e.pitch, e.velocity, e.sampleOffset, e.cents);
        else triggerNoteOff(&tracksState, meterIndex, e.pitch, e.sampleOffset);
    }
    if (mLiveArpEvents.dropped > 0) mLiveArpOverloads.fetch_add(1, std::memory_order_relaxed);
    mLiveArpEvents.clear();
}

void AudioEngine::runLiveArpeggios(const juce::MidiBuffer& midiMessages, const ProcessedTrackListState& tracksState,
                                   double startBeat, double endBeat, int numSamples, bool songClock) {
    if (!mLiveArps) return;
    mLiveArpEvents.clear();
    for (const auto& track : tracksState.tracks) {
        const int idx = track.meterIndex;
        if (idx < 0 || idx >= kMaxTracks) continue;
        auto& arp = (*mLiveArps)[static_cast<size_t>(idx)];
        if (!liveArpListens(track)) {
            // Disarmed, switched off or changed instrument: nothing may keep sounding from it.
            if (arp.busy()) { arp.releaseAll(0, mLiveArpEvents); arp.hardReset(); playLiveArpEvents(tracksState, idx); }
            continue;
        }
        arp.beginBlock(track.arpeggiator, {startBeat, endBeat, numSamples, songClock});
        feedLiveArpeggio(arp, track, midiMessages);
        arp.finishBlock(mLiveArpEvents);
        playLiveArpEvents(tracksState, idx);
    }
}

void AudioEngine::silenceLiveArpeggios(const ProcessedTrackListState* tracksState, bool hard) {
    if (!mLiveArps) return;
    mLiveArpEvents.clear();
    for (int idx = 0; idx < kMaxTracks; ++idx) {
        auto& arp = (*mLiveArps)[static_cast<size_t>(idx)];
        if (tracksState != nullptr) { arp.releaseAll(0, mLiveArpEvents); playLiveArpEvents(*tracksState, idx); }
        else arp.voicesCut();   // the caller has just cut every voice
        if (hard) arp.hardReset();
    }
}

} // namespace MusiqueBox
