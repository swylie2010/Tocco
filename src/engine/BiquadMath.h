/**
 * BiquadMath.h -- the standard "Audio EQ Cookbook" (RBJ) filter recipes, in one place.
 *
 * WHY THIS FILE EXISTS: the amp, the 5-band EQ, the EQ curve on screen and (since F70) the
 * guitar and bass cabinets all need the same five filter shapes. They used to live inside
 * AmpSimulator, so a new user had to reach into the amp to borrow a low-pass. The formulas
 * moved here unchanged; AmpSimulator's make* functions now forward to them, so every older
 * caller computes exactly what it did before.
 *
 * Thread use: pure functions and a two-float state, no allocation -- safe on the audio thread.
 * Coefficients are normalised so a0 = 1 (the 1/a0 is folded into every term).
 */
#pragma once
#include <cmath>

namespace MusiqueBox::biquad {

/** One second-order section: y = b0 x + b1 x1 + b2 x2 - a1 y1 - a2 y2. */
struct Coeffs {
    float b0{1.0f}, b1{0.0f}, b2{0.0f}, a1{0.0f}, a2{0.0f};
};

/** Transposed direct form II state for one channel of one section. */
struct State {
    float z1{0.0f}, z2{0.0f};
    void reset() { z1 = z2 = 0.0f; }
};

/** Runs one sample through one section. (Not called "run": the real-time call-graph gate
    matches calls by name, and "run" is also a job runner that allocates.) */
inline float filterSample(float x, const Coeffs& c, State& s) {
    const float y = c.b0 * x + s.z1;
    s.z1 = c.b1 * x - c.a1 * y + s.z2;
    s.z2 = c.b2 * x - c.a2 * y;
    return y;
}

inline float omega(double sr, float freq) {
    constexpr double kTwoPi = 6.283185307179586;
    return static_cast<float>(kTwoPi * freq / sr);
}

inline Coeffs lowPass(double sr, float freq, float q) {
    const float w0 = omega(sr, freq), cosw0 = std::cos(w0), alpha = std::sin(w0) / (2.0f * q);
    const float a0 = 1.0f + alpha;
    return {((1.0f - cosw0) / 2.0f) / a0, (1.0f - cosw0) / a0, ((1.0f - cosw0) / 2.0f) / a0,
            (-2.0f * cosw0) / a0, (1.0f - alpha) / a0};
}

inline Coeffs highPass(double sr, float freq, float q) {
    const float w0 = omega(sr, freq), cosw0 = std::cos(w0), alpha = std::sin(w0) / (2.0f * q);
    const float a0 = 1.0f + alpha;
    return {((1.0f + cosw0) / 2.0f) / a0, (-(1.0f + cosw0)) / a0, ((1.0f + cosw0) / 2.0f) / a0,
            (-2.0f * cosw0) / a0, (1.0f - alpha) / a0};
}

inline Coeffs peaking(double sr, float freq, float q, float gainDb) {
    const float A = std::pow(10.0f, gainDb / 40.0f);
    const float w0 = omega(sr, freq), cosw0 = std::cos(w0), alpha = std::sin(w0) / (2.0f * q);
    const float a0 = 1.0f + alpha / A;
    return {(1.0f + alpha * A) / a0, (-2.0f * cosw0) / a0, (1.0f - alpha * A) / a0,
            (-2.0f * cosw0) / a0, (1.0f - alpha / A) / a0};
}

/** Shelf slope S = 1 (the cookbook's "as steep as possible without a bump"). */
inline Coeffs lowShelf(double sr, float freq, float gainDb) {
    const float A = std::pow(10.0f, gainDb / 40.0f);
    const float w0 = omega(sr, freq), cosw0 = std::cos(w0);
    const float beta = 2.0f * std::sqrt(A) * (std::sin(w0) / 2.0f * std::sqrt(2.0f));
    const float a0 = (A + 1.0f) + (A - 1.0f) * cosw0 + beta;
    return {(A * ((A + 1.0f) - (A - 1.0f) * cosw0 + beta)) / a0,
            (2.0f * A * ((A - 1.0f) - (A + 1.0f) * cosw0)) / a0,
            (A * ((A + 1.0f) - (A - 1.0f) * cosw0 - beta)) / a0,
            (-2.0f * ((A - 1.0f) + (A + 1.0f) * cosw0)) / a0,
            ((A + 1.0f) + (A - 1.0f) * cosw0 - beta) / a0};
}

inline Coeffs highShelf(double sr, float freq, float gainDb) {
    const float A = std::pow(10.0f, gainDb / 40.0f);
    const float w0 = omega(sr, freq), cosw0 = std::cos(w0);
    const float beta = 2.0f * std::sqrt(A) * (std::sin(w0) / 2.0f * std::sqrt(2.0f));
    const float a0 = (A + 1.0f) - (A - 1.0f) * cosw0 + beta;
    return {(A * ((A + 1.0f) + (A - 1.0f) * cosw0 + beta)) / a0,
            (-2.0f * A * ((A - 1.0f) + (A + 1.0f) * cosw0)) / a0,
            // F70: was "- (A - 1) * cosw0" (the low shelf's sign), which made a +2 dB treble boost
            // cut everything below the shelf by ~20 dB. The cookbook high shelf has "+" here.
            (A * ((A + 1.0f) + (A - 1.0f) * cosw0 - beta)) / a0,
            (2.0f * ((A - 1.0f) - (A + 1.0f) * cosw0)) / a0,
            ((A + 1.0f) - (A - 1.0f) * cosw0 - beta) / a0};
}

} // namespace MusiqueBox::biquad
