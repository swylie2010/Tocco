/* F53 s4 -- the compact resource/underrun verdict. See ResourceHealth.h. */
#include <engine/ResourceHealth.h>
#include <cctype>
#include <mutex>
#include <sstream>

namespace MusiqueBox {

void RecentRiseWatch::observe(int64_t total, int64_t nowMs) {
    if (total < 0) return; // this device does not report it: nothing to watch
    if (!mHaveStart || total < mLastTotal) {
        // First look, or the count restarted (device reopened): start from here.
        mHaveStart = true;
        mLastTotal = total;
        return;
    }
    if (total > mLastTotal) mRises.emplace_back(nowMs, total - mLastTotal);
    mLastTotal = total;
    // Old rises can never count again; drop them so the list stays short.
    while (!mRises.empty() && mRises.front().first <= nowMs - mWindowMs) mRises.pop_front();
}

int64_t RecentRiseWatch::riseWithinWindow(int64_t nowMs) const {
    int64_t sum = 0;
    for (const auto& [when, amount] : mRises)
        if (when > nowMs - mWindowMs) sum += amount;
    return sum;
}

namespace {

std::string timesWord(int64_t n) {
    return n == 1 ? "once" : std::to_string(n) + " times";
}

/** The clauses worth a person's attention, most urgent first: sound that broke
    up, then audio that is not playing, then memory running short. */
std::vector<std::string> attentionReasons(const ResourceReport& r, int64_t dropouts, int64_t fellBehind) {
    std::vector<std::string> out;
    if (dropouts > 0) out.push_back("the sound dropped out " + timesWord(dropouts) + " in the last minute");
    if (fellBehind > 0) out.push_back("the disk fell behind playback " + timesWord(fellBehind) + " in the last minute");
    if (r.engine.mediaRefusals > 0)
        out.push_back(std::to_string(r.engine.mediaRefusals) + (r.engine.mediaRefusals == 1 ? " audio file is" : " audio files are")
                      + " not playing");
    if (r.engine.streamFailures > 0) out.push_back("a long file stopped reading from disk");
    if (r.process.privateBytes && *r.process.privateBytes > r.budget.processPrivateBytes)
        out.push_back("Tocco is using " + formatBytesForPerson(*r.process.privateBytes) + ", over its "
                      + formatBytesForPerson(r.budget.processPrivateBytes) + " plan");
    if (r.process.commitAvailable && *r.process.commitAvailable < r.budget.commitReserveBytes)
        out.push_back("this computer is low on memory (" + formatBytesForPerson(*r.process.commitAvailable) + " free)");
    return out;
}

std::string healthyLine(const ResourceReport& r) {
    std::ostringstream s;
    s << "Memory and sound OK: Tocco is using ";
    s << (r.process.privateBytes ? formatBytesForPerson(*r.process.privateBytes) : std::string("an unknown amount"));
    // Only claim "no dropouts" when the device reports them at all.
    s << (r.underruns < 0 ? "; this sound device does not report dropouts." : ", no dropouts in the last minute.");
    return s.str();
}

std::mutex gWatchLock;
RecentRiseWatch gDropouts;
RecentRiseWatch gFellBehind;

} // namespace

ResourceHealth judgeResourceHealth(const ResourceReport& report, int64_t recentDropouts, int64_t recentFellBehind) {
    ResourceHealth h;
    h.reasons = attentionReasons(report, recentDropouts, recentFellBehind);
    h.needsAttention = !h.reasons.empty();
    if (!h.needsAttention) {
        h.line = healthyLine(report);
        return h;
    }
    std::string joined = h.reasons.front();
    joined[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(joined[0])));
    for (size_t i = 1; i < h.reasons.size(); ++i) joined += "; " + h.reasons[i];
    h.line = joined + ". Details: Options > Memory and Resources.";
    return h;
}

ResourceHealth observeAndJudgeResourceHealth(const ResourceReport& report, int64_t nowMs) {
    std::lock_guard<std::mutex> lock(gWatchLock);
    gDropouts.observe(report.underruns, nowMs);
    gFellBehind.observe(report.engine.streamFellBehind, nowMs);
    return judgeResourceHealth(report, gDropouts.riseWithinWindow(nowMs), gFellBehind.riseWithinWindow(nowMs));
}

juce::var resourceHealthToVar(const ResourceHealth& health) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("needsAttention", health.needsAttention);
    juce::Array<juce::var> reasons;
    for (const auto& reason : health.reasons) reasons.add(juce::String::fromUTF8(reason.c_str()));
    o->setProperty("reasons", reasons);
    o->setProperty("line", juce::String::fromUTF8(health.line.c_str()));
    return juce::var(o.get());
}

std::string resourceHealthStatusClause(const ResourceHealth& health) {
    return health.needsAttention ? health.line : std::string();
}

void resetResourceHealthWatchesForTest() {
    std::lock_guard<std::mutex> lock(gWatchLock);
    gDropouts = RecentRiseWatch();
    gFellBehind = RecentRiseWatch();
}

} // namespace MusiqueBox
