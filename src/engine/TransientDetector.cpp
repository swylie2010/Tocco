#include <engine/TransientDetector.h>
#include <juce_core/juce_core.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace MusiqueBox {

namespace {

constexpr double kSliceSeconds = 0.010;     // one loudness reading covers 10 ms
constexpr double kHopSeconds = 0.005;       // and a new one starts every 5 ms
constexpr int kBeforeSlices = 10;           // 50 ms of "what it sounded like before"
constexpr int kPeakRadiusSlices = 6;        // a rise must be the biggest within 30 ms
constexpr double kMinSpacingSeconds = 0.050; // two hits closer than this are one hit

/** Mean square of every channel over [start, start + length); outside the file is silence. */
double sliceEnergy(const juce::AudioBuffer<float>& buf, int64_t start, int length) {
    const int64_t total = buf.getNumSamples();
    const int64_t from = std::max<int64_t>(0, start), to = std::min<int64_t>(total, start + length);
    if (to <= from || length <= 0) return 0.0;
    double sum = 0.0;
    for (int ch = 0; ch < buf.getNumChannels(); ++ch) {
        const float* data = buf.getReadPointer(ch);
        for (int64_t i = from; i < to; ++i) sum += static_cast<double>(data[i]) * data[i];
    }
    // Divide by the FULL slice length: the part before the file began is silence, not missing.
    return sum / (static_cast<double>(length) * std::max(1, buf.getNumChannels()));
}

double toDb(double energy) { return 10.0 * std::log10(energy + 1.0e-12); }

/** Loudness in dB of every slice, from kBeforeSlices before the window to its end. */
struct SliceTable {
    int64_t firstSample{0};
    int hop{1};
    int length{1};
    std::vector<double> db;
};

bool buildSlices(const juce::AudioBuffer<float>& buf, double rate, double startSec, double endSec,
                 const std::function<bool()>& isCancelled, SliceTable& table) {
    table.hop = std::max(1, static_cast<int>(std::llround(rate * kHopSeconds)));
    table.length = std::max(1, static_cast<int>(std::llround(rate * kSliceSeconds)));
    table.firstSample = std::llround(startSec * rate) - static_cast<int64_t>(kBeforeSlices) * table.hop;
    const int64_t endSample = std::llround(endSec * rate);
    const int64_t count = std::max<int64_t>(0, (endSample - table.firstSample) / table.hop);
    table.db.reserve(static_cast<size_t>(count));
    for (int64_t k = 0; k < count; ++k) {
        if ((k & 1023) == 0 && isCancelled && isCancelled()) return false;
        table.db.push_back(toDb(sliceEnergy(buf, table.firstSample + k * table.hop, table.length)));
    }
    return true;
}

/** Rise of slice k over the average ENERGY (not dB) of the 50 ms before it. */
double riseAt(const SliceTable& t, size_t k) {
    double before = 0.0;
    for (size_t j = k - kBeforeSlices; j < k; ++j) before += std::pow(10.0, t.db[j] / 10.0);
    // Measured from no lower than the silence floor: a -58 dB hiss appearing out of
    // digital silence is not a 100 dB "hit", it is 2 dB above nothing worth hearing.
    return t.db[k] - std::max(toDb(before / kBeforeSlices), kTransientSilenceFloorDb);
}

bool isLocalBiggestRise(const std::vector<double>& rises, size_t k) {
    const size_t lo = k >= static_cast<size_t>(kPeakRadiusSlices) ? k - kPeakRadiusSlices : 0;
    const size_t hi = std::min(rises.size() - 1, k + kPeakRadiusSlices);
    for (size_t j = lo; j <= hi; ++j) {
        if (rises[j] > rises[k] || (rises[j] == rises[k] && j < k)) return false;
    }
    return true;
}

/**
 * Where the rise at slice k actually STARTS, to the sample: the first sample
 * that is 12 dB above the level before it (or half of the slice's own peak,
 * whichever is lower). A slice is 10 ms wide; a note has to be placed within 5.
 */
double refineOnsetSeconds(const juce::AudioBuffer<float>& buf, double rate, const SliceTable& t, size_t k, double riseDb) {
    const int64_t from = std::max<int64_t>(0, t.firstSample + static_cast<int64_t>(k - 1) * t.hop);
    const int64_t to = std::min<int64_t>(buf.getNumSamples(), t.firstSample + static_cast<int64_t>(k) * t.hop + t.length);
    float peak = 0.0f;
    for (int ch = 0; ch < buf.getNumChannels(); ++ch)
        for (int64_t i = from; i < to; ++i) peak = std::max(peak, std::abs(buf.getSample(ch, static_cast<int>(i))));
    const double beforeAmp = std::pow(10.0, (t.db[k] - riseDb) / 20.0); // never below the silence floor (riseAt)
    const float threshold = static_cast<float>(std::min(0.5 * peak, std::max(beforeAmp * 4.0, 1.0e-3)));
    for (int64_t i = from; i < to; ++i)
        for (int ch = 0; ch < buf.getNumChannels(); ++ch)
            if (std::abs(buf.getSample(ch, static_cast<int>(i))) >= threshold) return static_cast<double>(i) / rate;
    return static_cast<double>(t.firstSample + static_cast<int64_t>(k) * t.hop) / rate;
}

/** Candidates in slice order; keeps the bigger of two closer than 50 ms. */
void addWithSpacing(std::vector<DetectedTransient>& out, DetectedTransient next) {
    if (!out.empty() && next.sourceSeconds - out.back().sourceSeconds < kMinSpacingSeconds) {
        if (next.riseDb > out.back().riseDb) out.back() = next;
        return;
    }
    out.push_back(next);
}

TransientVerdict verdictFor(const std::vector<DetectedTransient>& found) {
    if (found.empty()) return TransientVerdict::NoneFound;
    for (const auto& t : found) if (t.clear) return TransientVerdict::Found;
    return TransientVerdict::Uncertain;
}

std::string percent(double sensitivity) {
    return std::to_string(static_cast<int>(std::lround(juce::jlimit(0.0, 1.0, sensitivity) * 100.0))) + "%";
}

} // namespace

int TransientAnalysis::clearCount() const {
    return static_cast<int>(std::count_if(transients.begin(), transients.end(), [](const auto& t) { return t.clear; }));
}

double transientMinimumRiseDb(double sensitivity) {
    return 12.0 - 9.0 * juce::jlimit(0.0, 1.0, sensitivity);
}

TransientAnalysis detectTransients(const juce::AudioBuffer<float>& buffer, double sampleRate, double startSeconds,
                                   double endSeconds, double sensitivity, const std::function<bool()>& isCancelled) {
    TransientAnalysis result;
    result.sensitivity = juce::jlimit(0.0, 1.0, sensitivity);
    result.sourceStartSeconds = startSeconds;
    result.sourceEndSeconds = endSeconds;
    SliceTable table;
    if (sampleRate <= 0.0 || endSeconds <= startSeconds || !buildSlices(buffer, sampleRate, startSeconds, endSeconds, isCancelled, table))
        return result; // NotRun: cancelled, or nothing to listen to
    if (table.db.size() <= static_cast<size_t>(kBeforeSlices)
        || *std::max_element(table.db.begin() + kBeforeSlices, table.db.end()) < kTransientSilenceFloorDb) {
        result.verdict = TransientVerdict::Silent;
        return result;
    }
    std::vector<double> rises(table.db.size(), 0.0);
    for (size_t k = kBeforeSlices; k < table.db.size(); ++k) rises[k] = riseAt(table, k);
    const double minimum = transientMinimumRiseDb(result.sensitivity);
    for (size_t k = kBeforeSlices; k < table.db.size(); ++k) {
        if (rises[k] < minimum || table.db[k] < kTransientSilenceFloorDb || !isLocalBiggestRise(rises, k)) continue;
        const double at = refineOnsetSeconds(buffer, sampleRate, table, k, rises[k]);
        if (at < startSeconds || at >= endSeconds) continue;
        addWithSpacing(result.transients, {at, rises[k], rises[k] >= kTransientClearRiseDb});
    }
    result.verdict = verdictFor(result.transients);
    return result;
}

std::string transientSummary(const TransientAnalysis& a) {
    const std::string at = " at sensitivity " + percent(a.sensitivity);
    const int total = static_cast<int>(a.transients.size());
    const int clear = a.clearCount();
    switch (a.verdict) {
        case TransientVerdict::NotRun: return "Transients have not been detected on this take.";
        case TransientVerdict::Silent: return "No transients: this part of the recording is silent.";
        case TransientVerdict::NoneFound:
            return "No transients found" + at + ". Raise the sensitivity, or add anchors by hand.";
        case TransientVerdict::Uncertain:
            return std::to_string(total) + (total == 1 ? " possible transient" : " possible transients") + at
                   + ", none of them clear. Listen before moving one.";
        case TransientVerdict::Found: break;
    }
    return std::to_string(total) + (total == 1 ? " transient" : " transients") + at + ": " + std::to_string(clear)
           + " clear, " + std::to_string(total - clear) + " uncertain. They mark sudden rises in level, not beats.";
}

const char* transientVerdictLabel(TransientVerdict v) {
    switch (v) {
        case TransientVerdict::Silent: return "silent";
        case TransientVerdict::NoneFound: return "none_found";
        case TransientVerdict::Uncertain: return "uncertain";
        case TransientVerdict::Found: return "found";
        default: return "not_run";
    }
}

std::string transientAnalysisToJson(const TransientAnalysis& a) {
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("verdict", juce::String(transientVerdictLabel(a.verdict)));
    root->setProperty("summary", juce::String(transientSummary(a)));
    root->setProperty("sensitivity", a.sensitivity);
    root->setProperty("source_start_seconds", a.sourceStartSeconds);
    root->setProperty("source_end_seconds", a.sourceEndSeconds);
    root->setProperty("clear_count", a.clearCount());
    juce::Array<juce::var> list;
    for (const auto& t : a.transients) {
        juce::DynamicObject::Ptr o = new juce::DynamicObject();
        o->setProperty("source_seconds", t.sourceSeconds);
        o->setProperty("rise_db", t.riseDb);
        o->setProperty("confidence", juce::String(t.clear ? "clear" : "uncertain"));
        list.add(juce::var(o.get()));
    }
    root->setProperty("transients", list);
    return juce::JSON::toString(juce::var(root.get()), true).toStdString();
}

namespace {

TransientVerdict verdictFromLabel(const juce::String& label) {
    for (auto v : {TransientVerdict::Silent, TransientVerdict::NoneFound, TransientVerdict::Uncertain, TransientVerdict::Found})
        if (label == transientVerdictLabel(v)) return v;
    return TransientVerdict::NotRun;
}

bool finiteNumber(const juce::var& v, double& out) {
    if (!(v.isDouble() || v.isInt() || v.isInt64())) return false;
    out = static_cast<double>(v);
    return std::isfinite(out);
}

} // namespace

bool transientAnalysisFromJson(const std::string& json, TransientAnalysis& out) {
    // The text may have come back through a job record or another process: untrusted (Rule 23).
    const juce::var parsed = juce::JSON::parse(juce::String(json));
    auto* root = parsed.getDynamicObject();
    if (root == nullptr) return false;
    TransientAnalysis a;
    a.verdict = verdictFromLabel(root->getProperty("verdict").toString());
    if (!finiteNumber(root->getProperty("sensitivity"), a.sensitivity)
        || !finiteNumber(root->getProperty("source_start_seconds"), a.sourceStartSeconds)
        || !finiteNumber(root->getProperty("source_end_seconds"), a.sourceEndSeconds)) return false;
    auto* list = root->getProperty("transients").getArray();
    if (list == nullptr) return false;
    for (const auto& item : *list) {
        auto* o = item.getDynamicObject();
        DetectedTransient t;
        if (o == nullptr || !finiteNumber(o->getProperty("source_seconds"), t.sourceSeconds)
            || !finiteNumber(o->getProperty("rise_db"), t.riseDb)) return false;
        t.clear = o->getProperty("confidence").toString() == "clear";
        a.transients.push_back(t);
    }
    out = std::move(a);
    return true;
}

} // namespace MusiqueBox
