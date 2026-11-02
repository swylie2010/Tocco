/** F78 event feedback shares the existing YIN tuner. Input is bounded before analysis. */
#include "PracticeFeedback.h"
#include "../engine/Tuner.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <chrono>
namespace MusiqueBox {
namespace {
/** Reject malformed events rather than letting NaN silently count as correctness. */
bool validEvent(const PracticeEvent& e, bool captured = false) {
    const bool pitchValid = e.midiNote >= 0 && e.midiNote <= 127;
    return (pitchValid || (captured && e.midiNote == -1 && e.confidence == 0)) && std::isfinite(e.onsetSeconds)
        && e.onsetSeconds >= 0 && std::isfinite(e.confidence) && e.confidence >= 0
        && e.confidence <= 1 && std::isfinite(e.cents);
}
/** Return the shared refusal reason before any performance counters are generated. */
std::string refusal(const std::vector<PracticeEvent>& expected, const PracticeCapture& c, const PracticeSettings& s) {
    if (c.cancelled) return "Practice assessment cancelled";
    if (c.timedOut) return "Practice audio analysis exceeded 15 seconds; shorten the recording and retry";
    if (!c.deviceAvailable) return "Input device unavailable";
    if (!c.permissionGranted) return "Capture permission refused";
    if (c.polyphonic) return "Polyphonic pitch not assessed";
    if (!c.signalPresent) return "Quiet input: not assessed";
    if (expected.empty() || expected.size() > 4096 || c.events.size() > 4096) return "Event count outside supported bounds";
    if (!std::isfinite(s.timingToleranceSeconds) || s.timingToleranceSeconds <= 0 || s.timingToleranceSeconds > .5
        || !std::isfinite(s.inputCompensationSeconds) || std::abs(s.inputCompensationSeconds) > 2
        || !std::isfinite(s.pitchToleranceCents) || s.pitchToleranceCents < 0 || s.pitchToleranceCents > 50
        || !std::isfinite(s.minConfidence) || s.minConfidence < 0 || s.minConfidence > 1) return "Invalid feedback settings";
    for (const auto& e : expected) if (!validEvent(e)) return "Invalid expected event";
    for (const auto& e : c.events) if (!validEvent(e, true)) return "Invalid captured event";
    if (c.events.empty() || std::none_of(c.events.begin(), c.events.end(), [&s](const auto& e) { return e.midiNote >= 0 && e.confidence >= s.minConfidence; }))
        return "No confident pitch events: not assessed";
    return {};
}
/** Nearest unused equal-pitch event within half a second; distant notes remain missed/extra. */
int candidate(const PracticeEvent& e, const PracticeCapture& c, const PracticeSettings& s, const std::vector<bool>& used, bool uncertain = false) {
    int best = -1; double distance = .5;
    for (size_t j = 0; j < c.events.size(); ++j) {
        const auto& a = c.events[j];
        if (used[j]) continue;
        if (uncertain ? (a.confidence >= s.minConfidence && a.midiNote >= 0)
            : (a.midiNote < 0 || a.confidence < s.minConfidence || a.midiNote != e.midiNote || std::abs(a.cents - e.cents) > s.pitchToleranceCents)) continue;
        const double d = std::abs(a.onsetSeconds - s.inputCompensationSeconds - e.onsetSeconds);
        if (d <= distance) { best = static_cast<int>(j); distance = d; }
    }
    return best;
}
/** Classify a matched-pitch pair with the declared timing tolerance. */
void appendPair(PracticeFeedback& out, int i, int j, double offset, double tolerance) {
    std::string kind = "matched";
    if (offset < -tolerance - 1e-9) { kind = "early"; ++out.early; }
    else if (offset > tolerance + 1e-9) { kind = "late"; ++out.late; }
    else ++out.matched;
    out.details.push_back({kind, i, j, offset});
}
/** Quiet gaps identify new attacks even when consecutive notes have identical pitch. */
std::vector<std::pair<int,int>> audibleSegments(const float* samples, int count, double rate,
    const std::function<bool()>& cancelled, PracticeCapture& out) {
    std::vector<std::pair<int,int>> segments;
    const int gap = std::max(1, static_cast<int>(rate * .02)); int start = -1, last = -1;
    for (int i = 0; i < count; ++i) {
        if (i % 4096 == 0 && cancelled && cancelled()) return {};
        if (!std::isfinite(samples[i])) { out.deviceAvailable = false; return {}; }
        if (std::abs(samples[i]) >= .00316f) { if (start < 0) start = i; last = i; out.signalPresent = true; }
        if (start >= 0 && (i - last >= gap || i == count - 1)) {
            segments.emplace_back(start, last + 1); start = -1;
            if (segments.size() > 4096) { out.deviceAvailable = false; return {}; }
        }
    }
    return segments;
}
/** Two agreeing windows tolerate a pluck's noisy attack without changing its measured onset. */
PracticeEvent segmentEvent(const float* samples, int start, int end, double rate, const std::function<bool()>& stopped) {
    std::array<TunerReading,6> readings; int valid=0;
    for(int step=0;step<6;++step) {
        if(stopped()) break;
        const int offset=start+static_cast<int>(rate*.02*step);
        const int count=std::min(end-offset,static_cast<int>(rate*.1));
        if(count<rate*.02) break;
        const auto r=readTuner(samples+offset,count,rate,440);
        if(r.state!=TunerReading::State::Pitch || r.confidence<.8) continue;
        for(int i=0;i<valid;++i) if(readings[static_cast<size_t>(i)].midiNote==r.midiNote
            && std::abs(readings[static_cast<size_t>(i)].cents-r.cents)<=25) {
            const auto& previous=readings[static_cast<size_t>(i)];
            return {r.midiNote,start/rate,std::min(r.confidence,previous.confidence),(r.cents+previous.cents)*.5};
        }
        readings[static_cast<size_t>(valid++)]=r;
    }
    return {-1,start/rate,0,0};
}
/** Unpaired sound is either a confident extra note or an uncertain sound, never both. */
void appendUnused(PracticeFeedback& out, const PracticeCapture& c, const PracticeSettings& s, const std::vector<bool>& used) {
    for (size_t j = 0; j < c.events.size(); ++j) if (!used[j]) {
        const bool uncertain = c.events[j].midiNote < 0 || c.events[j].confidence < s.minConfidence;
        if (uncertain) ++out.uncertain; else ++out.extra;
        out.details.push_back({uncertain ? "uncertain" : "extra", -1, static_cast<int>(j), 0});
    }
}
}
PracticeFeedback comparePractice(const std::vector<PracticeEvent>& expected, const PracticeCapture& c, const PracticeSettings& s) {
    PracticeFeedback out; out.reason = refusal(expected, c, s);
    if (!out.reason.empty()) return out;
    out.status = "assessed";
    std::vector<bool> used(c.events.size(), false);
    for (size_t i = 0; i < expected.size(); ++i) {
        int j = candidate(expected[i], c, s, used);
        if (j < 0) {
            j = candidate(expected[i], c, s, used, true);
            if (j >= 0) { used[static_cast<size_t>(j)] = true; ++out.uncertain; out.details.push_back({"uncertain", static_cast<int>(i), j, 0}); continue; }
        }
        if (j < 0) { ++out.missed; out.details.push_back({"missed", static_cast<int>(i), -1, 0}); continue; }
        used[static_cast<size_t>(j)] = true;
        appendPair(out, static_cast<int>(i), j, c.events[static_cast<size_t>(j)].onsetSeconds
            - s.inputCompensationSeconds - expected[i].onsetSeconds, s.timingToleranceSeconds);
    }
    appendUnused(out, c, s, used);
    return out;
}
PracticeCapture detectPracticeAudio(const float* samples, int count, double rate, const std::function<bool()>& cancelled) {
    PracticeCapture out; out.signalPresent = false;
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);
    const auto stopped=[&] {
        if(cancelled && cancelled()){out.cancelled=true;return true;}
        if(std::chrono::steady_clock::now()>=deadline){out.timedOut=true;return true;}
        return false;
    };
    if (!samples || !std::isfinite(rate) || rate < 8000 || rate > 96000 || count <= 0 || count > rate * 120) {
        out.deviceAvailable = false; return out;
    }
    const auto segments = audibleSegments(samples, count, rate, stopped, out);
    for (const auto& segment : segments) {
        if (stopped()) return out;
        out.events.push_back(segmentEvent(samples, segment.first, segment.second, rate, stopped));
        if(out.cancelled || out.timedOut) return out;
    }
    return out;
}
}
