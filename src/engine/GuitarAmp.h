/**
 * GuitarAmp.h -- F70: the guitar and bass amp voices and speaker cabinets inside AmpSim.
 * ======================================================================================
 * WHAT IT IS. Before F70 the AmpSim effect was one amp with one fixed "cab" (two filters).
 * A guitarist needs to choose: a clean amp, one just starting to break up, a high-gain amp;
 * a bassist needs clean, warm and driven. This file is those six VOICES plus five speaker
 * CABINETS. AmpSimulator (AudioEngine.h) owns one GuitarAmpVoice and hands it the block when
 * the insert's `amp_model` is anything but Classic -- songs saved before F70 have no
 * `amp_model` and keep the old single amp exactly.
 *
 * HOW ONE VOICE SOUNDS THE WAY IT DOES (in signal order):
 *   input gain -> high-pass (how tight the lows are before distortion) -> a mid "push" (what
 *   distorts first) -> low-pass (keeps fizz out of the clipper) -> 1 or 2 soft-clipping stages
 *   -> tone stack (bass / mid / treble / presence) -> cabinet -> output level.
 * The Driven Bass voice splits at 220 Hz first and keeps the lows CLEAN, then adds them back,
 * because a bass that distorts its fundamental loses the note. That is the only parallel
 * path in a rig, and it is inside this voice: nothing can feed back.
 *
 * CABINETS ARE FILTER MODELS, NOT RECORDINGS. Each is a few standard filters shaped like the
 * published behaviour of that speaker layout (a low resonance bump, a mid dip, a presence peak,
 * a steep top-end roll-off). They are named by layout ("4x12 closed back") and never by a
 * brand or as "measured" -- no impulse response of any real cabinet is used or claimed.
 *
 * ALIASING WITHOUT LATENCY. Clipping makes harmonics above the top of the audio band that fold
 * back as harsh, unmusical tones. Oversampling cures that but delays the sound, and a player
 * monitoring through the rig feels every millisecond. So each clipper uses first-order
 * "antiderivative anti-aliasing" (ADAA): it outputs the AVERAGE of tanh over the step between
 * two samples instead of tanh at one point. Cost: half a sample (0.011 ms at 44.1 kHz).
 *
 * LEVELS. Each clipper is followed by an auto-level: a reference DI signal (0.25 peak) comes out
 * at the same level whatever the gain knob says, so "gain" changes the CHARACTER and "output"
 * the volume. The per-voice makeup was measured on the F70 dry phrases (real direct guitar and
 * bass recordings) so every voice sits near -18 dBFS RMS at its defaults; see the F70 notes.
 *
 * Thread use: prepare() on the message thread; process() on the audio thread -- fixed arrays,
 * no allocation, no locks. Coefficients are rebuilt only when a setting changes.
 */
#pragma once
#include <engine/BiquadMath.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace MusiqueBox::rig {

/** Stored in the insert as `amp_model` (a whole number). Never renumber: songs keep the number. */
enum class AmpModel : int { Classic = 0, GuitarClean, GuitarEdge, GuitarHighGain, BassClean, BassWarm, BassDriven };
inline constexpr int kAmpModelCount = 7;

/** Stored as `cab_model`. Never renumber. */
enum class CabModel : int { None = 0, Open1x12, Closed2x12, Closed4x12, Bass1x15, Bass4x10 };
inline constexpr int kCabModelCount = 6;

/** The words a person sees for each amp_model number (menus, the agent, the rig window). */
inline const char* ampModelName(int model) {
    static const char* const names[kAmpModelCount] = {
        "Classic (before F70)", "Guitar - Clean", "Guitar - Edge of Breakup", "Guitar - High Gain",
        "Bass - Clean", "Bass - Warm", "Bass - Driven"};
    return names[std::clamp(model, 0, kAmpModelCount - 1)];
}

inline const char* cabModelName(int cab) {
    static const char* const names[kCabModelCount] = {
        "No cabinet (direct)", "1x12 open back", "2x12 closed back", "4x12 closed back",
        "Bass 1x15", "Bass 4x10"};
    return names[std::clamp(cab, 0, kCabModelCount - 1)];
}

/** Everything that makes one voice itself. Frequencies in Hz, levels in dB. */
struct VoiceSpec {
    float inputHpHz, pushHz, pushDb, preLpHz;  // before the clipper
    float driveMinDb, driveMaxDb;              // gain knob 0 -> min, 10 -> max
    int stages;                                // 1 or 2 clipping stages
    float bias;                                // asymmetry: adds the even harmonics of a tube
    float interLpHz;                           // between two stages (0 = one stage)
    float bassHz, midHz, midQ, trebleHz, presenceHz;  // tone stack centres
    float splitHz, lowBlend;                   // Driven Bass: lows below splitHz stay clean
    float makeupDb;                            // measured: puts the voice near -18 dBFS RMS
    CabModel defaultCab;
};

inline const VoiceSpec& voiceSpec(AmpModel model) {
    static const VoiceSpec specs[kAmpModelCount] = {
        // Classic is handled by the old AmpSimulator code; this row is never used to process.
        {70, 1000, 0, 9000, 0, 18, 1, 0.10f, 0, 120, 650, 0.8f, 2800, 5000, 0, 0, 2.0f, CabModel::Open1x12},
        {70, 1000, 0, 9000, 0, 18, 1, 0.10f, 0, 120, 650, 0.8f, 2800, 5000, 0, 0, 2.0f, CabModel::Open1x12},
        {90, 900, 4, 8000, 6, 30, 1, 0.25f, 0, 110, 800, 0.9f, 2500, 4500, 0, 0, -0.6f, CabModel::Closed2x12},
        {160, 1100, 6, 6500, 20, 46, 2, 0.30f, 5500, 100, 550, 0.7f, 2200, 4000, 0, 0, -13.7f, CabModel::Closed4x12},
        {30, 500, 0, 10000, -3, 12, 1, 0.05f, 0, 70, 500, 0.7f, 3000, 6000, 0, 0, -2.4f, CabModel::Bass4x10},
        {30, 400, 2, 4500, 3, 20, 1, 0.35f, 0, 80, 450, 0.7f, 2500, 5000, 0, 0, -1.7f, CabModel::Bass1x15},
        {30, 900, 4, 6000, 14, 40, 2, 0.20f, 4500, 80, 700, 0.8f, 2500, 4500, 220, 3.0f, -10.7f, CabModel::Bass4x10},
    };
    return specs[std::clamp(static_cast<int>(model), 0, kAmpModelCount - 1)];
}

/** True for the three bass voices -- used to say which family a rig belongs to. */
inline bool isBassModel(int model) { return model >= static_cast<int>(AmpModel::BassClean); }

/** One cabinet filter: 'H' high-pass, 'L' low-pass, 'P' peak (gainDb), with its Q. */
struct CabSection { char kind; float freq, q, gainDb; };
struct CabSpec { std::array<CabSection, 6> sections; int count; };

inline const CabSpec& cabSpec(CabModel cab) {
    static const CabSpec specs[kCabModelCount] = {
        {{}, 0},
        {{{{'H', 75, 0.9f, 0}, {'P', 110, 1.2f, 2.5f}, {'P', 2200, 1.5f, 2.0f}, {'L', 5200, 0.8f, 0}, {'L', 6500, 0.6f, 0}}}, 5},
        {{{{'H', 85, 1.1f, 0}, {'P', 120, 1.0f, 3.0f}, {'P', 450, 1.5f, -2.0f}, {'P', 2600, 1.4f, 3.0f}, {'L', 4800, 0.8f, 0}, {'L', 6000, 0.6f, 0}}}, 6},
        {{{{'H', 80, 1.3f, 0}, {'P', 105, 1.0f, 3.5f}, {'P', 400, 1.2f, -3.5f}, {'P', 3000, 1.5f, 4.0f}, {'L', 4500, 0.9f, 0}, {'L', 5500, 0.6f, 0}}}, 6},
        {{{{'H', 40, 1.0f, 0}, {'P', 70, 1.0f, 3.0f}, {'P', 800, 1.0f, -2.0f}, {'L', 3000, 0.8f, 0}, {'L', 4000, 0.6f, 0}}}, 5},
        {{{{'H', 45, 1.1f, 0}, {'P', 90, 1.0f, 2.0f}, {'P', 2500, 1.3f, 2.5f}, {'L', 5000, 0.8f, 0}, {'L', 6500, 0.6f, 0}}}, 5},
    };
    return specs[std::clamp(static_cast<int>(cab), 0, kCabModelCount - 1)];
}

/** log(cosh(u)) without overflow for large |u| -- the antiderivative of tanh. */
inline double logCosh(double u) {
    const double a = std::abs(u);
    return a + std::log1p(std::exp(-2.0 * a)) - 0.6931471805599453;
}

/** One soft-clipping stage, tanh(x + bias) - tanh(bias), with first-order ADAA (see top). */
struct AdaaClipper {
    double prev{0.0};
    void reset() { prev = 0.0; }
    float process(float xIn, float bias) {
        const double x = xIn, b = bias, tb = std::tanh(b);
        const double dx = x - prev;
        double y;
        if (std::abs(dx) < 1e-5) y = std::tanh(0.5 * (x + prev) + b) - tb;   // too close to divide
        else y = ((logCosh(x + b) - tb * x) - (logCosh(prev + b) - tb * prev)) / dx;
        prev = x;
        return static_cast<float>(y);
    }
};

/** What one block of the amp is asked to do (already clamped by the caller). */
struct AmpSettings {
    AmpModel model{AmpModel::GuitarClean};
    float inputGainDb{0.0f}, gain{5.0f}, bassDb{0.0f}, midDb{0.0f}, trebleDb{0.0f}, presenceDb{0.0f};
    float output{1.0f};               // linear, 0..2
    CabModel cab{CabModel::Open1x12};
    float micPosition{0.0f};          // 0 = speaker centre (brightest) .. 1 = edge (darkest)
    bool operator==(const AmpSettings&) const = default;
};

/** One amp voice + cabinet for up to two channels. See the file header for the signal order. */
class GuitarAmpVoice {
public:
    void prepare(double sampleRate) { mSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0; mHaveCoeffs = false; reset(); }

    void reset() {
        for (auto& ch : mCh) ch = Channel{};
    }

    /** Processes `numSamples` of `numChannels` (1 or 2) channel pointers in place. */
    void process(float* const* channels, int numChannels, int numSamples, const AmpSettings& s) {
        if (!mHaveCoeffs || !(s == mLast)) rebuild(s);
        const int chans = std::min(numChannels, 2);
        for (int c = 0; c < chans; ++c) {
            float* data = channels[c];
            for (int i = 0; i < numSamples; ++i) data[i] = processSample(data[i], mCh[c]);
        }
    }

private:
    struct Channel {
        std::array<biquad::State, 3> pre{};
        std::array<biquad::State, 3> split{};   // low A, low B, high
        biquad::State inter{};
        std::array<biquad::State, 4> tone{};
        std::array<biquad::State, 6> cab{};
        AdaaClipper stage1{}, stage2{};
    };

    float processSample(float x, Channel& ch) const {
        x *= mInputGain;
        for (int k = 0; k < 3; ++k) x = biquad::filterSample(x, mPre[k], ch.pre[k]);
        float low = 0.0f;
        if (mSplit) {
            low = biquad::filterSample(biquad::filterSample(x, mSplitLow, ch.split[0]), mSplitLow, ch.split[1]);
            x = biquad::filterSample(x, mSplitHigh, ch.split[2]);
        }
        float y = ch.stage1.process(x * mDrive, mSpec.bias) * mAutoLevel;
        if (mSpec.stages == 2)
            y = ch.stage2.process(biquad::filterSample(y, mInter, ch.inter) * 4.0f, mSpec.bias * 0.5f);
        if (mSplit) y = y * 0.5f + mSpec.lowBlend * low;
        for (int k = 0; k < 4; ++k) y = biquad::filterSample(y, mTone[k], ch.tone[k]);
        for (int k = 0; k < mCabCount; ++k) y = biquad::filterSample(y, mCab[k], ch.cab[k]);
        return y * mOutputGain;
    }

    float hz(float f) const { return std::min(f, static_cast<float>(mSampleRate * 0.45)); }

    void rebuild(const AmpSettings& s) {
        mLast = s; mHaveCoeffs = true;
        mSpec = voiceSpec(s.model);
        mInputGain = std::pow(10.0f, s.inputGainDb / 20.0f);
        mPre = {biquad::highPass(mSampleRate, hz(mSpec.inputHpHz), 0.707f),
                biquad::peaking(mSampleRate, hz(mSpec.pushHz), 0.8f, mSpec.pushDb),
                biquad::lowPass(mSampleRate, hz(mSpec.preLpHz), 0.707f)};
        mSplit = mSpec.splitHz > 0.0f;
        if (mSplit) {
            mSplitLow = biquad::lowPass(mSampleRate, mSpec.splitHz, 0.707f);
            mSplitHigh = biquad::highPass(mSampleRate, mSpec.splitHz, 0.707f);
        }
        const float driveDb = mSpec.driveMinDb + (mSpec.driveMaxDb - mSpec.driveMinDb) * std::clamp(s.gain, 0.0f, 10.0f) / 10.0f;
        mDrive = std::pow(10.0f, driveDb / 20.0f);
        mAutoLevel = 0.25f / std::tanh(mDrive * 0.25f);   // a 0.25 reference comes out at 0.25
        if (mSpec.stages == 2) mInter = biquad::lowPass(mSampleRate, hz(mSpec.interLpHz), 0.707f);
        mTone = {biquad::lowShelf(mSampleRate, mSpec.bassHz, s.bassDb),
                 biquad::peaking(mSampleRate, mSpec.midHz, mSpec.midQ, s.midDb),
                 biquad::highShelf(mSampleRate, hz(mSpec.trebleHz), s.trebleDb),
                 biquad::highShelf(mSampleRate, hz(mSpec.presenceHz), s.presenceDb)};
        rebuildCab(s.cab, s.micPosition);
        mOutputGain = s.output * std::pow(10.0f, mSpec.makeupDb / 20.0f);
    }

    /** Moving the mic off the speaker centre darkens it: lower top roll-off, softer presence. */
    void rebuildCab(CabModel cab, float mic) {
        const auto& spec = cabSpec(cab);
        mic = std::clamp(mic, 0.0f, 1.0f);
        mCabCount = spec.count;
        for (int k = 0; k < spec.count; ++k) {
            const auto& sec = spec.sections[static_cast<size_t>(k)];
            if (sec.kind == 'H') mCab[k] = biquad::highPass(mSampleRate, hz(sec.freq), sec.q);
            else if (sec.kind == 'L') mCab[k] = biquad::lowPass(mSampleRate, hz(sec.freq * (1.0f - 0.35f * mic)), sec.q);
            else mCab[k] = biquad::peaking(mSampleRate, hz(sec.freq), sec.q,
                                           sec.freq > 1500.0f && sec.gainDb > 0.0f ? sec.gainDb - 4.0f * mic : sec.gainDb);
        }
    }

    double mSampleRate{44100.0};
    bool mHaveCoeffs{false};
    AmpSettings mLast{};
    VoiceSpec mSpec{voiceSpec(AmpModel::GuitarClean)};
    float mInputGain{1.0f}, mDrive{1.0f}, mAutoLevel{1.0f}, mOutputGain{1.0f};
    bool mSplit{false};
    std::array<biquad::Coeffs, 3> mPre{};
    biquad::Coeffs mSplitLow{}, mSplitHigh{}, mInter{};
    std::array<biquad::Coeffs, 4> mTone{};
    std::array<biquad::Coeffs, 6> mCab{};
    int mCabCount{0};
    std::array<Channel, 2> mCh{};
};

} // namespace MusiqueBox::rig
