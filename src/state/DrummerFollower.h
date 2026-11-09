/**
 * DrummerFollower.h
 * F65 stage 2: the drummer listens to another part and plays WITH it.
 *
 * What it listens to: the hits ("onsets") of one named track, inside a stated
 * range of beats -- MIDI note starts, or the attacks found in an audio recording.
 * How sure it is: the share of those hits that sit on the song's sixteenth-note
 * grid (straight or swung). A part whose hits mostly fall between grid lines --
 * rubato, noise, a recording at another tempo -- is NOT followed: the drummer
 * keeps its own pattern and the reason, with the number, is reported. It never
 * silently picks some other source.
 *
 * What the hits change (the rule, also in the F65 notes):
 *   - KICK follows the part: on each sixteenth where the part has a strong hit
 *     (within 80% of its loudest hit) the kick plays, and the style's own optional
 *     kicks (importance below 9) that the part does not support are dropped.
 *   - The BACKBEAT is protected: snare/clap/rim hits of importance 9 always stay,
 *     and no followed kick lands on beats 2 or 4.
 *   - ACCENTS: a hi-hat/ride/shaker hit the style already plays where the part
 *     also hits is played as an accent. Nothing is ADDED to those lanes.
 *   - SWING: when the part's off-beat eighths sit late (a swung part), the
 *     drummer swings by the same amount, measured, unless the person chose a swing.
 *
 * The source's REVISION (a hash of what was heard) is stored on the take. When the
 * part changes, the take is marked stale so the person knows it followed an older
 * version. Thread use: message thread (MIDI); audio analysis reads files and is
 * bounded (kMaxFollowSeconds); it never runs on the audio thread.
 */
#pragma once
#include <algorithm>
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <vector>
#include <juce_audio_formats/juce_audio_formats.h>
#include <state/StateModels.h>
#include <state/PathUtils.h>

namespace MusiqueBox {

/** One hit of the followed part, in beats from the start of the DRUMMER region. */
struct FollowOnset {
    double beat{0.0};
    float strength{0.0f};   ///< 0..1: velocity for MIDI, relative attack size for audio
};

struct FollowReading {
    std::vector<FollowOnset> onsets;
    double confidence{0.0};      ///< share of hits on the sixteenth grid, 0..1
    double swing{-1.0};          ///< measured swing of the part's off-beats, -1 = not swung / not measured
    std::string sourceKind;      ///< "midi" or "audio"
    std::string revision;        ///< what was heard, as a hash -- compare to notice a changed part
    std::string refusal;         ///< non-empty = not followed, and why (with the number)
};

inline constexpr double kFollowMinConfidence = 0.6;   ///< below this the part is not followed
/// Audio analysis bound: five minutes of recording under one drum part. Measured
/// 2026-10-16, Release, [.f65-follow-cost] (run stamp 20261016-182837; F65 notes §6): 0.25 ms per
/// second of audio -- 300 s took 75.7 ms, 590 s 148.8 ms. Rule 28 allows 100 ms on the
/// message thread, so five minutes; a longer drum part is refused and told to split.
inline constexpr double kMaxFollowSeconds = 300.0;
inline constexpr int kMinFollowOnsets = 4;

namespace follow_detail {

inline void hashIn(uint64_t& h, const std::string& text) {
    for (unsigned char c : text) h = (h ^ c) * 1099511628211ull;
}
inline void hashIn(uint64_t& h, double v) { hashIn(h, std::to_string(std::llround(v * 1e6))); }

/** Merge hits closer than a 32nd note: a chord is one hit, at its loudest. */
inline std::vector<FollowOnset> mergeChords(std::vector<FollowOnset> hits) {
    std::sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.beat < b.beat; });
    std::vector<FollowOnset> merged;
    for (const auto& h : hits) {
        if (!merged.empty() && h.beat - merged.back().beat < 0.125) merged.back().strength = std::max(merged.back().strength, h.strength);
        else merged.push_back(h);
    }
    return merged;
}

/** How late the part's off-beat eighths sit: mean position in (0.5, 0.72) -> swing 0..1. */
inline double measureSwing(const std::vector<FollowOnset>& hits) {
    double sum = 0; int count = 0;
    for (const auto& h : hits) {
        const double frac = h.beat - std::floor(h.beat);
        if (frac > 0.42 && frac < 0.72) { sum += frac; ++count; }
    }
    if (count < 2) return -1.0;
    const double mean = sum / count;
    return mean < 0.54 ? 0.0 : std::clamp((mean - 0.5) / (2.0 / 3.0 - 0.5), 0.0, 1.0);
}

/** Distance from a beat to the nearest sixteenth -- with the off-beat eighth moved by swing. */
inline double gridDistance(double beat, double swing) {
    const double frac = beat - std::floor(beat);
    double best = 1.0;
    for (int step = 0; step <= 4; ++step) {
        double pos = step * 0.25;
        if (step == 2 && swing > 0) pos += swing * (2.0 / 3.0 - 0.5);
        best = std::min(best, std::abs(frac - pos));
    }
    return best;
}

/** Share of hits within a 64th-note-and-a-bit of the grid: the follower's certainty. */
inline double gridConfidence(const std::vector<FollowOnset>& hits, double swing) {
    if (hits.empty()) return 0.0;
    int onGrid = 0;
    for (const auto& h : hits) if (gridDistance(h.beat, swing) <= 0.07) ++onGrid;
    return static_cast<double>(onGrid) / static_cast<double>(hits.size());
}

/** Say whether these hits can be followed; fill confidence and swing either way. */
inline void judge(FollowReading& r) {
    r.onsets = mergeChords(std::move(r.onsets));
    r.swing = measureSwing(r.onsets);
    r.confidence = gridConfidence(r.onsets, std::max(0.0, r.swing));
    if (static_cast<int>(r.onsets.size()) < kMinFollowOnsets) {
        r.refusal = "Only " + std::to_string(r.onsets.size()) + " hit(s) in the followed range -- too few to follow.";
        return;
    }
    if (r.confidence < kFollowMinConfidence)
        r.refusal = "Its rhythm is unclear: only " + std::to_string(static_cast<int>(std::lround(r.confidence * 100)))
                  + "% of its hits sit on the beat grid (" + std::to_string(static_cast<int>(kFollowMinConfidence * 100)) + "% needed).";
}

// --- audio: attacks in a recording ------------------------------------------

/** Mono samples of one file between two file times (seconds), read in blocks: time and
 *  memory follow the stretch under the drum part, not the length of the file (review of
 *  5efcacc, finding 3: a whole 10-minute file was decoded for an 8-bar part). Empty with
 *  no reason when the stretch lies past the file's end; empty with a reason on failure. */
inline std::vector<float> readMono(const juce::File& file, double fromSeconds, double toSeconds, double& rate, std::string& why) {
    try {
        juce::AudioFormatManager formats;
        MusiqueBox::registerToccoFormats(formats);
        std::unique_ptr<juce::AudioFormatReader> reader(file.existsAsFile() ? formats.createReaderFor(file) : nullptr);
        if (!reader) { why = "its recording '" + file.getFileName().toStdString() + "' cannot be read"; return {}; }
        rate = reader->sampleRate;
        const auto first = std::clamp<juce::int64>(static_cast<juce::int64>(std::floor(fromSeconds * rate)), 0, reader->lengthInSamples);
        const auto last = std::clamp<juce::int64>(static_cast<juce::int64>(std::ceil(toSeconds * rate)), first, reader->lengthInSamples);
        std::vector<float> mono(static_cast<size_t>(last - first), 0.0f);
        const int channels = std::max(1, static_cast<int>(reader->numChannels));
        constexpr int kBlock = 32768;
        juce::AudioBuffer<float> buffer(channels, kBlock);
        for (size_t done = 0; done < mono.size();) {
            const int n = static_cast<int>(std::min<size_t>(kBlock, mono.size() - done));
            reader->read(&buffer, 0, n, first + static_cast<juce::int64>(done), true, true);
            for (int ch = 0; ch < channels; ++ch)
                for (int i = 0; i < n; ++i) mono[done + static_cast<size_t>(i)] += buffer.getSample(ch, i) / channels;
            done += static_cast<size_t>(n);
        }
        return mono;
    } catch (const std::exception& e) {
        why = std::string("its recording could not be read: ") + e.what();
        return {};
    }
}

/** Frames of silence the attack curve puts before the file (see attackCurve). */
inline constexpr int kLeadInHops = 2;

/** Rise in loudness per 10 ms frame (log energy, only increases): big where a note starts.
 *  The file is read as if two hops of silence came before it, so a recording whose first
 *  hit is its first sample -- a take trimmed to the downbeat -- still has a rise there. */
inline std::vector<double> attackCurve(const std::vector<float>& mono, double rate, int& hop) {
    hop = std::max(1, static_cast<int>(rate * 0.010));
    const size_t lead = static_cast<size_t>(kLeadInHops * hop), total = mono.size() + lead;
    std::vector<double> energy;
    for (size_t start = 0; start + static_cast<size_t>(2 * hop) <= total; start += static_cast<size_t>(hop)) {
        double e = 1e-9;
        for (size_t i = std::max(start, lead); i < start + static_cast<size_t>(2 * hop); ++i) e += mono[i - lead] * mono[i - lead];
        energy.push_back(std::log(e));
    }
    std::vector<double> rise(energy.size(), 0.0);
    for (size_t i = 1; i < energy.size(); ++i) rise[i] = std::max(0.0, energy[i] - energy[i - 1]);
    return rise;
}

/** Peaks of the attack curve above the curve's own noise floor, at least 60 ms apart (seconds, strength). */
inline std::vector<std::pair<double, float>> pickAttacks(const std::vector<double>& rise, int hop, double rate) {
    std::vector<std::pair<double, float>> attacks;
    if (rise.size() < 3) return attacks;
    auto sorted = rise;
    std::sort(sorted.begin(), sorted.end());
    const double median = sorted[sorted.size() / 2], top = sorted.back();
    const double threshold = median + 0.3 * (top - median);
    const size_t minGap = 6;   // frames = 60 ms
    size_t last = 0;
    for (size_t i = 1; i + 1 < rise.size(); ++i) {
        if (rise[i] < threshold || rise[i] < rise[i - 1] || rise[i] < rise[i + 1]) continue;
        if (!attacks.empty() && i - last < minGap) continue;
        // Frame i's two-hop window first takes in an attack that starts between hops i+1 and
        // i+2, so the attack time is i + 1.5 hops (within +/- 5 ms), not the frame's start --
        // less the lead-in of silence, to land in the file's own time.
        const double seconds = std::max(0.0, (static_cast<double>(i) + 1.5 - kLeadInHops) * hop / rate);
        attacks.push_back({seconds, static_cast<float>(rise[i] / std::max(top, 1e-9))});
        last = i;
    }
    return attacks;
}

} // namespace follow_detail

namespace follow_detail {

/** What a part IS in the followed range, as a hash -- cheap: no audio is decoded. */
inline std::string revisionOf(const ProjectState& project, const Track& source, double from, double to) {
    uint64_t h = 1469598103934665603ull;
    hashIn(h, source.id);
    for (const auto& region : source.regions) {
        if (region.startBeat + region.lengthBeats <= from || region.startBeat >= to) continue;
        hashIn(h, region.id); hashIn(h, region.startBeat); hashIn(h, region.lengthBeats); hashIn(h, region.clipStartBeat);
        for (const auto& n : region.midiNotes) { hashIn(h, std::to_string(n.pitch)); hashIn(h, n.startBeat); hashIn(h, n.velocity); }
        if (!region.fileReference.empty()) {
            const auto file = resolveAssetPath(region.fileReference, project);
            hashIn(h, region.fileReference + std::to_string(file.getSize()) + file.getLastModificationTime().toISO8601(true).toStdString());
        }
    }
    char hex[17];
    std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(h));
    return hex;
}

inline void readMidi(const Track& source, double from, double to, double origin, FollowReading& r) {
    r.sourceKind = "midi";
    for (const auto& region : source.regions)
        for (const auto& n : region.midiNotes) {
            const double at = region.startBeat + n.startBeat;
            if (at < from || at >= to || n.startBeat >= region.lengthBeats) continue;
            r.onsets.push_back({at - origin, std::clamp(n.velocity, 0.0f, 1.0f)});
        }
}

/** A region the follower can map from file time to beats: unlooped, unwarped, at the song's tempo. */
inline std::string audioRegionRefusal(const ProjectState& project, const Region& region) {
    if (region.loopEnabled) return "it is looped";
    if (region.loopOriginalBpm > 0 && std::abs(region.loopOriginalBpm - project.bpm) > 0.01) return "it is time-stretched to the song's tempo";
    for (const auto& t : region.takes)
        if (t.takeId == region.activeTakeId && !t.capturedTempoMap.events.empty()) return "it carries its own recorded tempo";
    if (project.tempoMap.events.size() > 1) return "the song changes tempo";
    return {};
}

inline bool readAudio(const ProjectState& project, const Track& source, double from, double to, double origin, FollowReading& r) {
    r.sourceKind = "audio";
    for (const auto& region : source.regions) {
        if (region.startBeat + region.lengthBeats <= from || region.startBeat >= to) continue;
        const auto unsupported = audioRegionRefusal(project, region);
        if (!unsupported.empty()) { r.refusal = "Region '" + region.name + "' cannot be followed: " + unsupported + "."; return false; }
        // Only the stretch of the recording under the drum part. Read from a little before
        // it, so a note already sounding where the stretch begins is not heard as a new hit
        // there (anything before the stretch is dropped below).
        const double lo = std::max(from, region.startBeat), hi = std::min(to, region.startBeat + region.lengthBeats);
        const auto fileSeconds = [&](double beat) {
            return TempoMap{}.beatsToSeconds(beat - region.startBeat + region.clipStartBeat, project.bpm); };
        const double startSeconds = fileSeconds(lo), endSeconds = fileSeconds(hi);
        if (endSeconds - startSeconds > kMaxFollowSeconds) {
            r.refusal = "Region '" + region.name + "' cannot be followed: the drum part covers more than "
                      + std::to_string(static_cast<int>(kMaxFollowSeconds)) + " seconds of it. Split the drum part into sections.";
            return false;
        }
        const double readFrom = std::max(0.0, startSeconds - 0.05);
        double rate = 44100; std::string why;
        const auto mono = readMono(resolveAssetPath(region.fileReference, project), readFrom, endSeconds, rate, why);
        if (!why.empty()) { r.refusal = "Region '" + region.name + "' cannot be followed: " + why + "."; return false; }
        if (mono.empty()) continue;   // the stretch lies past the end of the recording: nothing to hear
        // Two statements, not one call: attackCurve SETS hop, and C++ does not say which
        // argument is evaluated first -- MSVC read hop (still 1) before the curve set it,
        // squeezing every attack into the first fraction of a second (F65, 2026-10-16).
        int hop = 1;
        const auto curve = attackCurve(mono, rate, hop);
        for (const auto& [seconds, strength] : pickAttacks(curve, hop, rate)) {
            // A recording's own clock: file seconds -> file beats at the song's tempo, the same
            // mapping playback uses for an unwarped region (CapturedTakeClock.h).
            const double at = region.startBeat + TempoMap{}.secondsToBeats(readFrom + seconds, project.bpm) - region.clipStartBeat;
            if (at >= region.startBeat && at < region.startBeat + region.lengthBeats && at >= from && at < to)
                r.onsets.push_back({at - origin, strength});
        }
    }
    return true;
}

} // namespace follow_detail

/** The hits of `source` between songStart and songEnd (song beats), in beats from `drummerRegionStart`. */
inline FollowReading readFollowedPart(const ProjectState& project, const Track& source, double songStart, double songEnd,
                                      double drummerRegionStart) {
    FollowReading r;
    r.revision = follow_detail::revisionOf(project, source, songStart, songEnd);
    if (source.type == TrackType::Audio) {
        if (!follow_detail::readAudio(project, source, songStart, songEnd, drummerRegionStart, r)) return r;
    } else if (source.type == TrackType::Midi || source.type == TrackType::Drummer) {
        follow_detail::readMidi(source, songStart, songEnd, drummerRegionStart, r);
    } else {
        r.refusal = "A bus has no part of its own to follow.";
        return r;
    }
    follow_detail::judge(r);
    return r;
}

/** The part this take followed has changed since it was made (cheap: hashes, decodes nothing). */
inline bool followedPartChanged(const ProjectState& project, const Take& take) {
    const auto& recipe = take.drummerRecipe;
    if (recipe.followTrackId.empty() || recipe.followRevision.empty()) return false;
    for (const auto& t : project.tracks)
        if (t.id == recipe.followTrackId)
            return follow_detail::revisionOf(project, t, recipe.followStartBeat, recipe.followEndBeat) != recipe.followRevision;
    return true;   // the followed track was deleted
}

} // namespace MusiqueBox
