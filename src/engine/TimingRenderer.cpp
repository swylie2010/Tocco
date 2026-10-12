/* ---------------------------------------------------------------------------
   TimingRenderer.cpp -- see TimingRenderer.h for what this is and why it is
   one continuous stretch with its latency corrected.
   --------------------------------------------------------------------------- */

#include "TimingRenderer.h"
#include <engine/SongPitchRender.h>
#include <engine/SourceWindowTransform.h>
#include <engine/MediaAdmission.h>
#include <signalsmith-stretch.h>
#include <algorithm>
#include <cmath>

namespace MusiqueBox {

namespace {

// Output samples per call into the stretcher. Small enough that a rate change at
// an anchor is felt within ~5 ms at 48 kHz, large enough to keep calls cheap.
constexpr int kBlockOut = 256;

/** One call's worth of the plan: fill [outStart, outStart+outLen) and have
    consumed the source up to `inEnd` (absolute file sample) when done. */
struct TimingBlock {
    int64_t outStart{0};
    int outLen{0};
    int64_t inEnd{0};
    double rate{1.0}; // source samples per output sample in this piece
};

/** Cut every planned piece into blocks. Input positions are rounded once from
    the exact proportion, so no rounding error accumulates along a piece. */
std::vector<TimingBlock> planBlocks(const std::vector<TimingSegment>& segments) {
    std::vector<TimingBlock> blocks;
    for (const auto& seg : segments) {
        const double rate = static_cast<double>(seg.inSamples) / static_cast<double>(seg.outSamples);
        for (int64_t done = 0; done < seg.outSamples; done += kBlockOut) {
            const int len = static_cast<int>(std::min<int64_t>(kBlockOut, seg.outSamples - done));
            const int64_t outEnd = done + len;
            const int64_t inEnd = seg.inStart + std::llround(static_cast<double>(outEnd) * rate);
            blocks.push_back({seg.outStart + done, len, std::min(inEnd, seg.inStart + seg.inSamples), rate});
        }
    }
    return blocks;
}

/** The source from the plan's first input sample onward, with `tail` samples of
    silence guaranteed after the recording's end so the stretcher's look-ahead
    always has something to read. Real audio past the region is used when the
    file has it -- that is what the performer actually played next. */
juce::AudioBuffer<float> sourceWindow(const juce::AudioBuffer<float>& src, int64_t from, int64_t to, int64_t tail) {
    const int channels = src.getNumChannels();
    const int64_t length = (to - from) + tail;
    juce::AudioBuffer<float> window(channels, static_cast<int>(length));
    window.clear();
    const int64_t available = std::max<int64_t>(0, std::min<int64_t>(src.getNumSamples() - from, length));
    for (int c = 0; c < channels && available > 0; ++c) {
        window.copyFrom(c, 0, src, c, static_cast<int>(from), static_cast<int>(available));
    }
    return window;
}

using Stretcher = signalsmith::stretch::SignalsmithStretch<float>;

/** Channel pointers offset into a buffer, the shape signalsmith reads. */
std::vector<const float*> readPointers(const juce::AudioBuffer<float>& buf, int64_t offset) {
    std::vector<const float*> p(static_cast<size_t>(buf.getNumChannels()));
    for (int c = 0; c < buf.getNumChannels(); ++c) p[static_cast<size_t>(c)] = buf.getReadPointer(c) + offset;
    return p;
}

std::vector<float*> writePointers(juce::AudioBuffer<float>& buf, int64_t offset) {
    std::vector<float*> p(static_cast<size_t>(buf.getNumChannels()));
    for (int c = 0; c < buf.getNumChannels(); ++c) p[static_cast<size_t>(c)] = buf.getWritePointer(c) + offset;
    return p;
}

/** How far ahead of the plan the stretcher must be fed at `rate` so that its
    output lands on the plan: its analysis latency, plus its synthesis latency
    measured in input samples. Signalsmith's own outputSeekLength formula. */
int64_t lookAhead(const Stretcher& s, double rate) {
    return static_cast<int64_t>(s.inputLatency()) + std::llround(rate * static_cast<double>(s.outputLatency()));
}

TimingRenderResult refuse(std::string reason) {
    TimingRenderResult r;
    r.error = std::move(reason);
    return r;
}

std::string checkRequest(const TimingRenderRequest& req) {
    if (req.source == nullptr || req.source->getNumSamples() == 0 || req.source->getNumChannels() == 0)
        return "The recording for this timing edit holds no audio.";
    if (req.segments.empty() || !std::isfinite(req.fileRate) || req.fileRate <= 0.0)
        return "This timing edit has nothing to render.";
    if (req.segments.front().inStart < 0 || !std::isfinite(req.semitones))
        return "This timing edit asks for a render outside the supported size.";
    int64_t nextInput = req.segments.front().inStart, nextOutput = 0;
    for (const auto& segment : req.segments) {
        if (segment.inStart != nextInput || segment.outStart != nextOutput
            || segment.inSamples <= 0 || segment.outSamples <= 0
            || segment.inSamples > req.source->getNumSamples() - nextInput
            || segment.outSamples > 500000000LL - nextOutput)
            return "This timing edit asks for a render outside the supported contiguous source window.";
        nextInput += segment.inSamples; nextOutput += segment.outSamples;
    }
    const auto limits = wholeDecodeLimitsNow();
    const uint64_t bytes = static_cast<uint64_t>(req.source->getNumChannels()) * sizeof(float)
        * (static_cast<uint64_t>(req.source->getNumSamples()) * 2 + nextOutput * (req.pitchChanges.empty() ? 1 : 4));
    if (limits.commitAvailable && (bytes + limits.commitReserveBytes > *limits.commitAvailable))
        return "Not enough memory to prepare the timing edit; the recording is unchanged.";
    return {};
}

/** Walk the blocks through one stretcher, feeding it exactly its look-ahead
    ahead of the plan. Returns an empty result on success, a reason otherwise. */
TimingRenderResult runBlocks(Stretcher& stretcher, const std::vector<TimingBlock>& blocks,
                             const juce::AudioBuffer<float>& window, int64_t inBase, int64_t consumed,
                             juce::AudioBuffer<float>& out, const std::function<bool()>& isCancelled,
                             const std::function<void(float)>& onProgress, double deadlineSeconds) {
    const double startMs = juce::Time::getMillisecondCounterHiRes();
    for (size_t i = 0; i < blocks.size(); ++i) {
        const auto& b = blocks[i];
        if ((i & 63) == 0) {
            if (isCancelled && isCancelled()) { auto r = refuse("Preparing the timing edit was cancelled."); r.cancelled = true; return r; }
            if (juce::Time::getMillisecondCounterHiRes() - startMs > deadlineSeconds * 1000.0)
                return refuse("Preparing the timing edit ran past its " + std::to_string(static_cast<int>(deadlineSeconds))
                              + " s limit at " + std::to_string(static_cast<int>(100.0 * i / blocks.size())) + "% done.");
            if (onProgress) onProgress(static_cast<float>(i) / static_cast<float>(blocks.size()));
        }
        const int64_t wanted = (b.inEnd - inBase) + lookAhead(stretcher, b.rate);
        const int64_t feed = std::clamp<int64_t>(wanted - consumed, 0, window.getNumSamples() - consumed);
        stretcher.process(readPointers(window, consumed), static_cast<int>(feed), writePointers(out, b.outStart), b.outLen);
        consumed += feed;
    }
    if (onProgress) onProgress(1.0f);
    if (isCancelled && isCancelled()) {
        auto result = refuse("Preparing the timing edit was cancelled."); result.cancelled = true; return result;
    }
    return {};
}

/** The last 5 ms of a render fade to silence (F48 stage 4). A timing edit can end the
    region at any moment of a waveform -- the stretcher's phase is its own, not the
    recording's -- and the region stops dead there. Measured: a held 0.2 tone whose edited
    region ended at 3.75 s stopped from 0.25 to 0 in one sample, a click 10x the tone's
    largest step, where the unedited take ended on a zero crossing. 5 ms is two cycles of
    an A440 and far shorter than any note. */
void fadeTail(juce::AudioBuffer<float>& out, double fileRate) {
    const int fade = std::min(out.getNumSamples(), static_cast<int>(std::llround(0.005 * fileRate)));
    if (fade <= 1) return;
    const int from = out.getNumSamples() - fade;
    for (int c = 0; c < out.getNumChannels(); ++c)
        out.applyGainRamp(c, from, fade, 1.0f, 0.0f);
}

/** A clear attack must follow a quiet interval, not a waveform zero crossing.
 * Sustained notes and low-level beds are left alone. Worker/offline only. */
bool quietAttackAt(const TimingRenderRequest& req, int64_t sourceAt, int window) {
    const int64_t begin = std::max(req.segments.front().inStart, sourceAt - window);
    const int length = static_cast<int>(sourceAt - begin);
    const auto& last = req.segments.back();
    const int after = static_cast<int>(std::min<int64_t>(std::llround(req.fileRate * .002),
        last.inStart + last.inSamples - sourceAt));
    return length >= static_cast<int>(req.fileRate * .010) && after > 0
        && req.source->getMagnitude(static_cast<int>(begin), length) <= .001f
        && req.source->getMagnitude(static_cast<int>(sourceAt), after) >= .01f;
}

/** Restore the quiet source lead-in that a phase vocoder's pre-echo fills.
 * One shared stereo gain eases back to the unchanged attack over the last
 * 2 ms. Never shift the anchor, replace the attack or amplify a sample. */
void quietLeadIn(juce::AudioBuffer<float>& out, int64_t at, int window, double rate) {
    const int begin = static_cast<int>(std::max<int64_t>(0, at - window));
    const int count = static_cast<int>(at) - begin;
    const int ramp = std::min(count / 2, std::max(1, static_cast<int>(rate * .002)));
    if (ramp < 1) return;
    const float peak = out.getMagnitude(begin, count);
    if (peak <= .001f) return;
    const float quietGain = .001f / peak;
    for (int channel = 0; channel < out.getNumChannels(); ++channel) {
        out.applyGainRamp(channel, begin, ramp, 1.f, quietGain);
        out.applyGain(channel, begin + ramp, count - 2 * ramp, quietGain);
        out.applyGainRamp(channel, static_cast<int>(at) - ramp, ramp, quietGain, 1.f);
    }
}

/** Bounded correction using the existing plan and source; no whole-file buffer.
 * A cancellation or expired deadline discards the complete derivative. */
TimingRenderResult preserveQuietAttacks(const TimingRenderRequest& req, juce::AudioBuffer<float>& out,
    const std::function<bool()>& isCancelled, double startedMs, double deadlineSeconds) {
    const int window = static_cast<int>(std::llround(req.fileRate * (req.shortWindow ? .100 : .120)));
    for (size_t i = 1; i < req.segments.size(); ++i) {
        if (isCancelled && isCancelled()) {
            auto result = refuse("Preparing the timing edit was cancelled."); result.cancelled = true; return result;
        }
        if (juce::Time::getMillisecondCounterHiRes() - startedMs > deadlineSeconds * 1000.)
            return refuse("Preparing timing attacks ran past the " + std::to_string(deadlineSeconds)
                + " s render deadline; no derivative was installed.");
        const auto& segment = req.segments[i];
        const auto& previous = req.segments[i - 1];
        const int outputSpan = static_cast<int>(std::min<int64_t>(window, previous.outSamples));
        const int sourceSpan = static_cast<int>(std::ceil(static_cast<double>(outputSpan)
            * previous.inSamples / previous.outSamples));
        if (quietAttackAt(req, segment.inStart, sourceSpan))
            quietLeadIn(out, segment.outStart, outputSpan, req.fileRate);
    }
    return {};
}

} // namespace

static TimingRenderResult renderTimingMapImpl(const TimingRenderRequest& req, const std::function<bool()>& isCancelled,
                                   const std::function<void(float)>& onProgress, double deadlineSeconds) {
    const double startedMs = juce::Time::getMillisecondCounterHiRes();
    const int channels = req.source->getNumChannels();
    const auto blocks = planBlocks(req.segments);
    const int64_t inBase = req.segments.front().inStart;
    const int64_t inLast = req.segments.back().inStart + req.segments.back().inSamples;
    const int64_t totalOut = req.segments.back().outStart + req.segments.back().outSamples;

    // Phase randomisation still decorrelates slow stretches, but its seed must
    // survive cache eviction and archive relocation. The default random_device
    // seed made reopening the same edited take produce different samples.
    Stretcher stretcher(0);
    if (req.shortWindow) stretcher.presetCheaper(channels, static_cast<float>(req.fileRate));
    else stretcher.presetDefault(channels, static_cast<float>(req.fileRate));
    if (std::abs(req.semitones) >= 1e-4) stretcher.setTransposeSemitones(static_cast<float>(req.semitones));
    double maxRate = 0.0;
    for (const auto& b : blocks) maxRate = std::max(maxRate, b.rate);
    const int64_t tail = lookAhead(stretcher, maxRate) + 4 * kBlockOut;
    const juce::AudioBuffer<float> window = sourceWindow(*req.source, inBase, inLast, tail);

    auto out = std::make_shared<juce::AudioBuffer<float>>(channels, static_cast<int>(totalOut));
    out->clear();
    // PRIMED AT THE RECORDING'S OWN SPEED, whatever speed the first part plays at
    // (F48 stage 4). outputSeek works out a speed from how much input it is handed
    // and pre-computes the output before sample 0 at that speed; at any speed but 1
    // that pre-computed piece does not match what follows, and the render's first
    // cycle came out wrong -- 2x faster peaked at 0.339 for a 0.2 tone (+4.6 dB),
    // half speed began on the wrong side of zero and swelled to +1.2 dB. Primed at
    // speed 1 the head matches the recording at every speed from 0.5x to 2x
    // (measured, stage-4 notes §2). The first block then hands the stretcher the
    // extra look-ahead its real speed needs, so every note still lands on its beat.
    int64_t consumed = lookAhead(stretcher, 1.0);
    stretcher.outputSeek(readPointers(window, 0), static_cast<int>(consumed));

    TimingRenderResult result = runBlocks(stretcher, blocks, window, inBase, consumed, *out,
                                          isCancelled, onProgress, deadlineSeconds);
    if (result.error.empty()) result = preserveQuietAttacks(req, *out, isCancelled, startedMs, deadlineSeconds);
    if (result.error.empty() && isCancelled && isCancelled()) {
        result = refuse("Preparing the timing edit was cancelled."); result.cancelled = true;
    }
    if (result.error.empty()) {
        fadeTail(*out, req.fileRate);
        result.buffer = std::move(out);
        if (!applySongPitchChanges(result.buffer, req.fileRate, req.pitchChanges))
            return refuse("Preparing song transposition failed; the recording is unchanged.");
    }
    return result;
}

/** Allocation/library failure is a failed derivative, never an exception that
 * skips the job's completion mailbox or silently exports the original audio. */
TimingRenderResult renderTimingMap(const TimingRenderRequest& req, const std::function<bool()>& isCancelled,
    const std::function<void(float)>& onProgress, double deadlineSeconds) {
    try {
        if (auto problem = checkRequest(req); !problem.empty()) return refuse(problem);
        if (isCancelled && isCancelled()) {
            auto result = refuse("Preparing the timing edit was cancelled."); result.cancelled = true; return result;
        }
        if (req.reversed) {
            const auto begin = req.segments.front().inStart;
            const auto end = req.segments.back().inStart + req.segments.back().inSamples;
            TimingRenderRequest prepared = req;
            prepared.source = reversedSourceWindow(*req.source, static_cast<int>(begin), static_cast<int>(end - begin));
            prepared.reversed = false;
            for (auto& segment : prepared.segments) segment.inStart -= begin;
            return renderTimingMapImpl(prepared, isCancelled, onProgress, deadlineSeconds);
        }
        return renderTimingMapImpl(req, isCancelled, onProgress, deadlineSeconds);
    }
    catch (const std::bad_alloc&) { return refuse("Not enough memory to prepare the timing edit; the recording is unchanged."); }
    catch (const std::exception& error) { return refuse(std::string("Timing preparation failed: ") + error.what()); }
}

} // namespace MusiqueBox
