/**
 * LiveArpeggiator.h
 * F67 stage 2: arpeggiating keys as they are played, on the audio thread.
 *
 * Written chords in a region are arpeggiated before playback (state/ArpeggiatorExpand.h).
 * Keys played live cannot be known in advance, so the engine runs this instead, one per
 * track, with the SAME step rules and the SAME pattern core (buildArpSequence):
 *   - while the song plays, steps sit on the song's beat grid; a chord that lands within a
 *     quarter-step after a grid line starts at once (it is late by that much, no more),
 *     anything later waits for the next line;
 *   - while stopped, steps run on the track's own clock, starting at the first key;
 *   - gate, octaves, mode, latch, sustain pedal as in the plan (§2.8).
 *
 * The engine calls beginBlock(), then keyDown/keyUp/pedal at each key's sample, then
 * finishBlock(). Every call appends note on/off events to a fixed-size LiveArpEvents the
 * engine plays at once. Nothing here allocates, locks or touches a file: the audio thread's
 * tripwire (RealTimeTripwire.h) aborts a test build that tries.
 *
 * Safety: hardReset() (Stop, New, Open, a MIDI device lost) forgets every key and latch;
 * releaseAll() turns off every note this track's arpeggio is sounding. A held chord can
 * therefore never keep sounding after Stop.
 */
#pragma once
#include <array>
#include <bitset>
#include <cmath>
#include <limits>
#include <state/ArpeggiatorModel.h>

namespace MusiqueBox {

/** One note on/off for the engine to play, at a sample inside the current block. */
struct LiveArpEvent {
    int pitch{60};
    float velocity{0.0f};
    float cents{0.0f};
    int sampleOffset{0};
    bool on{false};
};

/** The events one track produced in one block. Fixed size: overflow is counted, not grown. */
struct LiveArpEvents {
    static constexpr int kCapacity = 64;
    std::array<LiveArpEvent, kCapacity> events{};
    int count{0};
    int dropped{0};   // steps that did not fit; the engine reports this as event overload
    void push(const LiveArpEvent& e) { if (count < kCapacity) events[static_cast<size_t>(count++)] = e; else ++dropped; }
    void clear() { count = 0; dropped = 0; }
};

/** Where this block sits in time, for one track. */
struct LiveArpBlock {
    double startBeat{0.0};   // song beats while playing; while stopped only endBeat - startBeat
    double endBeat{0.0};     // matters (the block's length in beats at the current tempo)
    int numSamples{1};
    bool songClock{false};   // true = the song is playing: steps are on the song's grid
};

class LiveArpeggiator {
public:
    /** Start a block. Settings are the track's current ones; a change of clock (play/stop)
     *  or a jump in the song restarts the phrase from the current moment. */
    void beginBlock(const ArpeggiatorSettings& settings, const LiveArpBlock& block) {
        const bool jumped = block.songClock && std::abs(block.startBeat - mLastEnd) > 1e-6;
        // A new clock (Play/Stop) or a jump: the phrase restarts, and any note still sounding
        // was timed on the old clock, so it is released at the start of this block.
        if (block.songClock != mBlock.songClock || jumped) { mPhrase = false; mReleaseSounding = true; }
        mSettings = settings;
        mBlock = block;
        if (!block.songClock) {   // stopped: the track's own clock carries on from the last block
            mBlock.startBeat = mFreeBeat;
            mBlock.endBeat = mFreeBeat + (block.endBeat - block.startBeat);
        }
        mCursor = 0;
    }

    /** Run the arpeggio up to `sample` within the block, emitting what falls before it. */
    void advanceTo(int sample, LiveArpEvents& out) {
        if (mReleaseSounding) { mReleaseSounding = false; releaseAll(0, out); }
        const double until = beatAt(sample);
        for (int guard = 0; guard < 4 * LiveArpEvents::kCapacity; ++guard) {
            const double tOff = earliestOff(), tStep = mPhrase ? mNextStep : kNever;
            if (!mPhrase && hasHeld()) { startPhrase(beatAt(mCursor)); continue; }
            const double t = std::min(tOff, tStep);
            if (t >= until) break;
            if (tOff <= tStep) releaseDue(tOff, out);
            else playStep(t, out);
        }
        mCursor = sample;
    }

    void keyDown(int pitch, float velocity, int sample, LiveArpEvents& out) {
        advanceTo(sample, out);
        mPedalHeld.reset(static_cast<size_t>(pitch & 127));
        if (mKeys.count == 0) mLatched.count = 0;   // a new chord after all keys were up replaces the latch
        mKeys.hold(pitch, velocity, beatAt(sample));
    }

    void keyUp(int pitch, int sample, LiveArpEvents& out) {
        advanceTo(sample, out);
        if (mPedalDown) { mPedalHeld.set(static_cast<size_t>(pitch & 127)); return; }   // the pedal keeps it held
        mKeys.letGo(pitch);
    }

    /** Sustain pedal: while down, keys let go stay held; lifting it lets them go. */
    void pedal(bool down, int sample, LiveArpEvents& out) {
        advanceTo(sample, out);
        mPedalDown = down;
        if (down) return;
        for (int p = 0; p < 128; ++p)
            if (mPedalHeld.test(static_cast<size_t>(p))) mKeys.letGo(p);
        mPedalHeld.reset();
    }

    /** End the block: play what is left in it and remember where it ended. */
    void finishBlock(LiveArpEvents& out) {
        advanceTo(mBlock.numSamples, out);
        mLastEnd = mBlock.endBeat;
        if (!mBlock.songClock) mFreeBeat = mBlock.endBeat;
    }

    /** Turn off every note this arpeggio is sounding (at `sample`). Keys stay held. */
    void releaseAll(int sample, LiveArpEvents& out) {
        for (auto& s : mSounding)
            if (s.active) { out.push({s.pitch, 0.0f, 0.0f, sample, false}); s.active = false; }
        mPhrase = false;
    }

    /** Forget everything: keys, latch, pedal, phrase. Used with releaseAll on Stop/New/Open/device loss. */
    void hardReset() {
        mKeys.count = 0;
        mLatched.count = 0;
        mPedalHeld.reset();
        mPedalDown = false;
        mPhrase = false;
        for (auto& s : mSounding) s.active = false;
    }

    /** The voices were cut by the engine (a jump or a loop): nothing sounds; keys stay held. */
    void voicesCut() { for (auto& s : mSounding) s.active = false; mPhrase = false; }

    bool busy() const { return mKeys.count > 0 || mLatched.count > 0 || anySounding(); }
    bool anySounding() const { for (const auto& s : mSounding) if (s.active) return true; return false; }
    int heldCount() const { return mKeys.count; }

private:
    static constexpr double kNever = std::numeric_limits<double>::infinity();
    struct Sounding { int pitch{0}; double offBeat{0.0}; bool active{false}; };

    double stepBeats() const { return arpRateBeats(mSettings.rate); }
    double beatAt(int sample) const {
        return mBlock.startBeat + (mBlock.endBeat - mBlock.startBeat) * static_cast<double>(sample) / std::max(1, mBlock.numSamples);
    }
    int sampleAt(double beat) const {
        const double span = mBlock.endBeat - mBlock.startBeat;
        const double s = span > 0.0 ? (beat - mBlock.startBeat) / span * mBlock.numSamples : 0.0;
        return std::clamp(static_cast<int>(std::floor(s)), 0, std::max(0, mBlock.numSamples - 1));
    }
    bool hasHeld() const { return mKeys.count > 0 || (mSettings.latch && mLatched.count > 0); }
    const ArpHeldSet& held() const { return mKeys.count > 0 ? mKeys : mLatched; }

    double earliestOff() const {
        double t = kNever;
        for (const auto& s : mSounding) if (s.active) t = std::min(t, s.offBeat);
        return t;
    }

    /** A phrase begins at `now`: on the grid line just passed if within a quarter-step, else the next. */
    void startPhrase(double now) {
        const double r = stepBeats();
        mPhrase = true;
        mStepIndex = 0;
        if (!mBlock.songClock) { mGrid = mNextStep = now; return; }
        const double line = std::floor(now / r + 1e-9) * r;
        const bool justPassed = now - line <= r / 4.0 + 1e-9;
        mGrid = justPassed ? line : line + r;
        mNextStep = justPassed ? now : mGrid;
    }

    void releaseDue(double t, LiveArpEvents& out) {
        for (auto& s : mSounding)
            if (s.active && s.offBeat <= t) { out.push({s.pitch, 0.0f, 0.0f, sampleAt(t), false}); s.active = false; }
    }

    void playStep(double t, LiveArpEvents& out) {
        if (mKeys.count > 0) mLatched = mKeys;
        if (!hasHeld()) { mPhrase = false; return; }   // keys gone: the phrase ends here
        ArpSequence seq{};
        const int len = buildArpSequence(held(), mSettings.mode, mSettings.octaves, seq);
        const auto& note = seq[static_cast<size_t>(mStepIndex % len)];
        sound(note, t, out);
        ++mStepIndex;
        mGrid += stepBeats();
        mNextStep = mGrid;
    }

    void sound(const ArpStepNote& note, double t, LiveArpEvents& out) {
        Sounding* slot = &mSounding[0];
        for (auto& s : mSounding) if (!s.active) { slot = &s; break; }
        if (slot->active) out.push({slot->pitch, 0.0f, 0.0f, sampleAt(t), false});   // all busy: end the oldest first
        out.push({note.pitch, note.velocity, note.cents, sampleAt(t), true});
        *slot = {note.pitch, t + mSettings.gate * stepBeats(), true};
    }

    ArpeggiatorSettings mSettings;
    LiveArpBlock mBlock;
    int mCursor{0};
    double mLastEnd{0.0};
    double mFreeBeat{0.0};   // the track's own clock while the song is stopped
    ArpHeldSet mKeys, mLatched;
    std::bitset<128> mPedalHeld;
    bool mPedalDown{false};
    bool mPhrase{false};
    bool mReleaseSounding{false};
    long long mStepIndex{0};
    double mGrid{0.0}, mNextStep{0.0};
    std::array<Sounding, 8> mSounding{};
};

} // namespace MusiqueBox
