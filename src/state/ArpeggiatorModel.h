/**
 * ArpeggiatorModel.h
 * F67 stage 2: a track's arpeggiator settings, and the small core that turns a set of
 * held keys into the order they are played in.
 *
 * Two places use the core and they must agree note for note:
 *   - ArpeggiatorExpand.h (main thread) turns the chords written in a region into the
 *     arpeggio that Play, export and Capture as MIDI all hear;
 *   - the AudioEngine (audio thread) arpeggiates keys being played live.
 * So everything here works on fixed-size arrays: no allocation, no locks, no strings in
 * the parts the audio thread calls. Settings names (for files and the agent) are plain
 * functions the audio thread never touches.
 */
#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>

namespace MusiqueBox {

/** The order held keys are played in. Order = the order the keys went down. */
enum class ArpMode : uint8_t { Up, Down, UpDown, Order };

/** How far apart the steps are, as a note value. Triplets fit three in the space of two. */
enum class ArpRate : uint8_t { Quarter, Eighth, Sixteenth, ThirtySecond, EighthTriplet, SixteenthTriplet };

namespace ArpLimits {
    constexpr int kMaxHeld = 16;                         // keys an arpeggio plays at once
    constexpr int kMaxOctaves = 4;
    constexpr int kMaxSequence = 2 * kMaxHeld * kMaxOctaves;
    constexpr float kMinGate = 0.05f;
    constexpr float kMaxGate = 1.0f;
    constexpr int kMaxGeneratedPerRegion = 65536;        // = the most notes a region may hold
}

/** A track's arpeggiator. Off by default, so every song made before F67 plays as it did. */
struct ArpeggiatorSettings {
    static constexpr int kSchema = 1;
    bool enabled{false};
    ArpMode mode{ArpMode::Up};
    ArpRate rate{ArpRate::Eighth};
    int octaves{1};              // 1..4: the pattern repeats this many octaves up
    float gate{0.5f};            // share of a step each note sounds, 0.05..1.0
    bool latch{false};           // keep playing the last chord after the keys are let go
};

/** The length of one step in beats (a beat is a quarter note). */
inline double arpRateBeats(ArpRate rate) {
    switch (rate) {
        case ArpRate::Quarter: return 1.0;
        case ArpRate::Sixteenth: return 0.25;
        case ArpRate::ThirtySecond: return 0.125;
        case ArpRate::EighthTriplet: return 1.0 / 3.0;
        case ArpRate::SixteenthTriplet: return 1.0 / 6.0;
        case ArpRate::Eighth: default: return 0.5;
    }
}

inline const char* arpModeName(ArpMode mode) {
    switch (mode) {
        case ArpMode::Down: return "down";
        case ArpMode::UpDown: return "up_down";
        case ArpMode::Order: return "order";
        case ArpMode::Up: default: return "up";
    }
}

inline bool parseArpMode(const std::string& text, ArpMode& out) {
    for (ArpMode m : {ArpMode::Up, ArpMode::Down, ArpMode::UpDown, ArpMode::Order})
        if (text == arpModeName(m)) { out = m; return true; }
    return false;
}

inline const char* arpRateName(ArpRate rate) {
    switch (rate) {
        case ArpRate::Quarter: return "1/4";
        case ArpRate::Sixteenth: return "1/16";
        case ArpRate::ThirtySecond: return "1/32";
        case ArpRate::EighthTriplet: return "1/8T";
        case ArpRate::SixteenthTriplet: return "1/16T";
        case ArpRate::Eighth: default: return "1/8";
    }
}

inline bool parseArpRate(const std::string& text, ArpRate& out) {
    for (ArpRate r : {ArpRate::Quarter, ArpRate::Eighth, ArpRate::Sixteenth, ArpRate::ThirtySecond,
                      ArpRate::EighthTriplet, ArpRate::SixteenthTriplet})
        if (text == arpRateName(r)) { out = r; return true; }
    return false;
}

/** Empty when the settings can be used; otherwise what is wrong, in words. */
inline std::string arpSettingsProblem(const ArpeggiatorSettings& s) {
    if (s.octaves < 1 || s.octaves > ArpLimits::kMaxOctaves) return "octaves must be 1 to 4";
    if (!std::isfinite(s.gate) || s.gate < ArpLimits::kMinGate || s.gate > ArpLimits::kMaxGate)
        return "gate must be from 0.05 (very short) to 1.0 (each note lasts until the next)";
    return {};
}

/** One key being held: its pitch, how hard it was hit, and when it went down. */
struct ArpHeldNote {
    int pitch{60};
    float velocity{0.8f};
    double downBeat{0.0};   // when the key went down; "order" mode plays in this order
    float cents{0.0f};      // a written note's own pitch offset (F54 tunings), carried to every copy
};

/** The keys an arpeggio is playing from. Fixed size: the audio thread owns some of these. */
struct ArpHeldSet {
    std::array<ArpHeldNote, ArpLimits::kMaxHeld> notes{};
    int count{0};

    /** Hold a key. False when 16 are already held (the 16 that went down first stay).
     *  Named hold/letGo, not add/remove: the real-time source check (check_rt_callgraph.py)
     *  joins calls by name, and an `add` here reached MediaStreamService::add's lock. */
    bool hold(int pitch, float velocity, double downBeat, float cents = 0.0f) {
        for (int i = 0; i < count; ++i)
            if (notes[static_cast<size_t>(i)].pitch == pitch) return true;   // already held: keep its first press
        if (count >= ArpLimits::kMaxHeld) return false;
        notes[static_cast<size_t>(count++)] = {pitch, velocity, downBeat, cents};
        return true;
    }

    /** Let go of a key (no effect if it was not held). */
    void letGo(int pitch) {
        for (int i = 0; i < count; ++i) {
            if (notes[static_cast<size_t>(i)].pitch != pitch) continue;
            for (int j = i + 1; j < count; ++j) notes[static_cast<size_t>(j - 1)] = notes[static_cast<size_t>(j)];
            --count;
            return;
        }
    }
};

/** One note of the pattern: what to play and how hard. */
struct ArpStepNote {
    int pitch{60};
    float velocity{0.8f};
    float cents{0.0f};
};

using ArpSequence = std::array<ArpStepNote, ArpLimits::kMaxSequence>;

namespace arp_detail {

/** Sort a copy of the held keys: by pitch (Up/Down/UpDown) or by when they went down (Order). */
inline int sortedHeld(const ArpHeldSet& held, ArpMode mode, std::array<ArpHeldNote, ArpLimits::kMaxHeld>& out) {
    const int n = held.count;
    for (int i = 0; i < n; ++i) out[static_cast<size_t>(i)] = held.notes[static_cast<size_t>(i)];
    auto before = [mode](const ArpHeldNote& a, const ArpHeldNote& b) {
        if (mode == ArpMode::Order && a.downBeat != b.downBeat) return a.downBeat < b.downBeat;
        return a.pitch < b.pitch;   // equal times in Order mode: lower key first
    };
    for (int i = 1; i < n; ++i) {   // insertion sort: at most 16 keys, and it allocates nothing
        ArpHeldNote key = out[static_cast<size_t>(i)];
        int j = i - 1;
        while (j >= 0 && before(key, out[static_cast<size_t>(j)])) { out[static_cast<size_t>(j + 1)] = out[static_cast<size_t>(j)]; --j; }
        out[static_cast<size_t>(j + 1)] = key;
    }
    return n;
}

/** Lay the sorted keys out across the octaves, lowest octave first. Keys above 127 are left out. */
inline int ascendingAcrossOctaves(const std::array<ArpHeldNote, ArpLimits::kMaxHeld>& keys, int n, int octaves, ArpSequence& out) {
    int len = 0;
    for (int o = 0; o < octaves; ++o)
        for (int i = 0; i < n; ++i) {
            const int pitch = keys[static_cast<size_t>(i)].pitch + 12 * o;
            const auto& key = keys[static_cast<size_t>(i)];
            if (pitch <= 127) out[static_cast<size_t>(len++)] = {pitch, key.velocity, key.cents};
        }
    return len;
}

} // namespace arp_detail

/**
 * The pattern a set of held keys plays, one full cycle of it.
 * Input: held keys (any order), the mode, octaves 1..4.
 * Output: the number of steps written to `out` (0 when nothing is held).
 *   up      = low to high, then the same an octave up ...
 *   down    = the exact reverse of up
 *   up_down = up, then back down without repeating the top or bottom note
 *   order   = the order the keys went down, then the same an octave up ...
 * Allocates nothing (the audio thread calls this).
 */
inline int buildArpSequence(const ArpHeldSet& held, ArpMode mode, int octaves, ArpSequence& out) {
    std::array<ArpHeldNote, ArpLimits::kMaxHeld> keys{};
    const int n = arp_detail::sortedHeld(held, mode, keys);
    if (n == 0) return 0;
    const int oct = octaves < 1 ? 1 : (octaves > ArpLimits::kMaxOctaves ? ArpLimits::kMaxOctaves : octaves);
    const int up = arp_detail::ascendingAcrossOctaves(keys, n, oct, out);
    if (mode == ArpMode::Down) {
        for (int i = 0; i < up / 2; ++i) std::swap(out[static_cast<size_t>(i)], out[static_cast<size_t>(up - 1 - i)]);
        return up;
    }
    if (mode != ArpMode::UpDown || up < 3) return up;
    int len = up;
    for (int i = up - 2; i >= 1; --i) out[static_cast<size_t>(len++)] = out[static_cast<size_t>(i)];
    return len;
}

} // namespace MusiqueBox
