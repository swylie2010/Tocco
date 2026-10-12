#include <ui/ControlHarness.h>
#include <ui/ControlHarnessCatalogue.generated.h>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <sstream>

namespace MusiqueBox {

ControlAudibleExpectation ControlAudibleExpectation::peakDeltaDb(float delta, float toleranceDb)
{
    return {AudibleExpectationKind::peakDeltaDb, delta, toleranceDb};
}

ControlAudibleExpectation ControlAudibleExpectation::peakAtOrBelowDb(float ceiling, float toleranceDb)
{
    return {AudibleExpectationKind::peakAtOrBelowDb, ceiling, toleranceDb};
}

ControlAudibleExpectation ControlAudibleExpectation::silent()
{
    return {AudibleExpectationKind::silent, 0.0f, 0.0f};
}

ControlAudibleExpectation ControlAudibleExpectation::durationRatio(float ratio, float toleranceRatio)
{
    return {AudibleExpectationKind::durationRatio, ratio, toleranceRatio};
}

ControlAudibleExpectation ControlAudibleExpectation::pitchSemitones(float semitones, float toleranceSemitones)
{
    return {AudibleExpectationKind::pitchSemitones, semitones, toleranceSemitones};
}

bool ControlAudibleExpectation::isValid(std::string& error) const
{
    if (!std::isfinite(expected) || !std::isfinite(tolerance) || tolerance < 0.0f) {
        error = "audible expectation contains a non-finite or negative tolerance";
        return false;
    }
    const float maximum = kind == AudibleExpectationKind::peakDeltaDb ? 12.0f
                        : kind == AudibleExpectationKind::peakAtOrBelowDb ? 6.0f
                        : kind == AudibleExpectationKind::durationRatio ? 0.25f
                        : kind == AudibleExpectationKind::pitchSemitones ? 1.0f : 0.0f;
    if (tolerance > maximum) {
        error = "audible tolerance " + std::to_string(tolerance) + " exceeds allowed " + std::to_string(maximum);
        return false;
    }
    return true;
}

bool ControlAudibleExpectation::matches(
    const AudioMeasurements& before, const AudioMeasurements& after) const
{
    switch (kind) {
        case AudibleExpectationKind::peakDeltaDb:
            return std::abs((after.peakDbFS - before.peakDbFS) - expected) <= tolerance;
        case AudibleExpectationKind::peakAtOrBelowDb:
            return after.peakDbFS <= expected + tolerance;
        case AudibleExpectationKind::silent:
            return after.silent;
        case AudibleExpectationKind::durationRatio:
            return before.durationSeconds > 0.0
                && std::abs((after.durationSeconds / before.durationSeconds) - expected) <= tolerance;
        case AudibleExpectationKind::pitchSemitones:
            return before.pitchHz > 0.0f && after.pitchHz > 0.0f
                && std::abs(12.0f * std::log2(after.pitchHz / before.pitchHz) - expected) <= tolerance;
    }
    return false;
}

std::string ControlAudibleExpectation::describe() const
{
    std::ostringstream out;
    if (kind == AudibleExpectationKind::silent) return "Status: Silent";
    if (kind == AudibleExpectationKind::peakDeltaDb) out << "Peak change: " << expected << " dB";
    if (kind == AudibleExpectationKind::peakAtOrBelowDb) out << "Peak at or below: " << expected << " dBFS";
    if (kind == AudibleExpectationKind::durationRatio) out << "Duration ratio: " << expected;
    if (kind == AudibleExpectationKind::pitchSemitones) out << "Pitch change: " << expected << " semitones";
    out << " (+/- " << tolerance << ')';
    return out.str();
}

namespace {
AudioMeasurements measure(const OfflineRenderResult& render, double durationBeats,
                          const ControlAudibleExpectation& expectation)
{
    auto stages = MeasurementStages::Level;
    if (expectation.kind == AudibleExpectationKind::pitchSemitones)
        stages = stages | MeasurementStages::Pitch;
    return AudioMeasurementCalculator::compute(
        render.buffer, render.sampleRate, durationBeats, "equal_temperament", nullptr, 262144, stages);
}

bool soundsEqual(const AudioMeasurements& before, const AudioMeasurements& after)
{
    return std::abs(before.peakDbFS - after.peakDbFS) < 0.01f
        && std::abs(before.rmsDbFS - after.rmsDbFS) < 0.01f
        && before.silent == after.silent
        && std::abs(before.durationSeconds - after.durationSeconds) < 0.0001;
}

std::mutex reportMutex;
ControlHarnessReport storedReport;
MainComponent* activeHarnessSurface{nullptr};
}

ControlAudibleResult ControlHarness::measureActMeasure(
    ProjectState& project, OfflineRenderParams params,
    const std::function<ControlPressResult()>& action,
    const ControlAudibleExpectation& expectation)
{
    ControlAudibleResult result;
    std::string validationError;
    if (!expectation.isValid(validationError)) { result.failure = validationError; return result; }
    const auto beforeRender = OfflineRenderService::renderToBuffer(project, params);
    if (!beforeRender.success) { result.failure = beforeRender.errorMessage; return result; }
    result.before = measure(beforeRender, params.endBeat - params.startBeat, expectation);
    result.interaction = action ? action() : ControlPressResult{};
    const auto afterRender = OfflineRenderService::renderToBuffer(project, params);
    if (!afterRender.success) { result.failure = afterRender.errorMessage; return result; }
    result.after = measure(afterRender, params.endBeat - params.startBeat, expectation);
    result.passed = result.interaction.status == ControlPressStatus::passed
                 && expectation.matches(result.before, result.after);
    if (!result.passed && soundsEqual(result.before, result.after))
        result.failure = "state changed, sound did not";
    else if (!result.passed)
        result.failure = "measured change did not match " + expectation.describe();
    return result;
}

std::string ControlHarnessReport::summaryLine() const
{
    return std::to_string(catalogueKnown) + " known; "
        + std::to_string(exercised()) + " exercised; "
        + std::to_string(audibleExercised) + " heard; "
        + std::to_string(nonAudioExercised) + " checked another way; "
        + std::to_string(failed) + " failed; "
        + std::to_string(pendingManual) + " pending/manual; "
        + std::to_string(unsupported) + " unsupported.";
}

std::string ControlHarnessReport::headline() const
{
    // The one sentence a person reads first (2026-09-16: Sowily opened the report,
    // saw a count line led by "264 known" over 280 lines, and could not tell
    // whether anything was wrong). Failures are the news, so they lead.
    const auto n = std::to_string(exercised());
    if (exercised() == 0)
        return entries.size() == 1 && !entries.front().failure.empty() ? entries.front().failure : "No checks ran.";
    if (failed == 0)
        return "All " + n + " checks passed (" + std::to_string(audibleExercised) + " by listening to the sound).";
    return std::to_string(failed) + " of " + n + " checks FAILED. They are listed first.";
}

namespace {
void writeCheckedRow(std::ostringstream& out, const ControlHarnessReportEntry& entry)
{
    // A pass is one line: what was tried. Its measurements stay in the agent's
    // structured copy; on screen they are noise. A failure keeps every detail.
    if (entry.passed) {
        out << "PASS " << entry.name << " -- " << entry.interaction << "\n";
        return;
    }
    out << "FAIL " << entry.name << "\n"
        << "  " << entry.interaction << "\n"
        << "  Before: " << entry.before << " | After: " << entry.after << "\n"
        << "  Expected: " << entry.expected << "\n  What happened: " << entry.failure << "\n";
}

void writeSection(std::ostringstream& out, const char* title, const std::vector<const ControlHarnessReportEntry*>& rows)
{
    if (rows.empty()) return;
    out << "\n" << title << "\n";
    for (const auto* entry : rows) {
        if (entry->disposition == ControlEvidenceDisposition::Executed) { writeCheckedRow(out, *entry); continue; }
        out << (entry->disposition == ControlEvidenceDisposition::PendingManual ? "PENDING " : "UNSUPPORTED ")
            << entry->name << "\n  " << entry->failure << "\n";
    }
}
}

std::string ControlHarnessReport::plainText() const
{
    std::vector<const ControlHarnessReportEntry*> failedRows, passedRows, personRows;
    for (const auto& entry : entries) {
        if (entry.disposition != ControlEvidenceDisposition::Executed) personRows.push_back(&entry);
        else (entry.passed ? passedRows : failedRows).push_back(&entry);
    }
    std::ostringstream out;
    out << headline() << "\n";
    if (exercised() > 0 && !personRows.empty())
        out << personRows.size() << " thing(s) need a person or hardware; they are listed after the checks.\n";
    writeSection(out, "FAILED", failedRows);
    writeSection(out, "PASSED", passedRows);
    writeSection(out, exercised() > 0 ? "NEEDS A PERSON OR HARDWARE" : "STATUS", personRows);
    out << "\nHonest limits\n"
        << "- Tocco cannot judge look and feel, colour, layout, or waveform shape.\n"
        << "- It cannot judge taste, swing, musical quality, or audible qualities its measurements do not describe.\n"
        << "- Modal-dialog flows remain Sowily's to check.\n"
        << "- " << blindSpots << " more notes from earlier plans about what cannot be checked automatically"
        << " are kept in the agent's copy of this report (get_control_report).\n"
        << "\nCounts: " << summaryLine() << " (\"known\" = controls and commands promised in earlier plans.)\n";
    return out.str();
}

juce::var ControlHarnessReport::structuredData() const
{
    juce::var root(new juce::DynamicObject());
    auto* object = root.getDynamicObject();
    object->setProperty("catalogue_known", static_cast<int>(catalogueKnown));
    object->setProperty("audible_exercised", static_cast<int>(audibleExercised));
    object->setProperty("non_audio_exercised", static_cast<int>(nonAudioExercised));
    object->setProperty("exercised", static_cast<int>(exercised()));
    object->setProperty("failed", static_cast<int>(failed));
    object->setProperty("pending_manual", static_cast<int>(pendingManual));
    object->setProperty("unsupported", static_cast<int>(unsupported));
    object->setProperty("blind_spots", static_cast<int>(blindSpots));
    object->setProperty("summary", juce::String(summaryLine()));
    object->setProperty("headline", juce::String(headline()));
    juce::Array<juce::var> limits;
    for (const auto* limit : GeneratedControlCatalogue::honestLimits) limits.add(juce::String(limit));
    object->setProperty("honest_limits", limits);
    juce::Array<juce::var> rows;
    for (const auto& entry : entries) {
        juce::var row(new juce::DynamicObject());
        auto* rowObject = row.getDynamicObject();
        rowObject->setProperty("name", juce::String(entry.name));
        rowObject->setProperty("interaction", juce::String(entry.interaction));
        rowObject->setProperty("before", juce::String(entry.before));
        rowObject->setProperty("after", juce::String(entry.after));
        rowObject->setProperty("expected", juce::String(entry.expected));
        rowObject->setProperty("audible", entry.audible);
        rowObject->setProperty("passed", entry.passed);
        rowObject->setProperty("failure", juce::String(entry.failure));
        rowObject->setProperty("disposition", entry.disposition == ControlEvidenceDisposition::PendingManual
            ? "pending_manual" : entry.disposition == ControlEvidenceDisposition::Unsupported
            ? "unsupported" : "executed");
        rows.add(std::move(row));
    }
    object->setProperty("entries", juce::var(rows));
    return root;
}

ControlHarnessReport ControlHarness::makeReport(std::vector<ControlHarnessReportEntry> entries)
{
    ControlHarnessReport report;
    report.catalogueKnown = GeneratedControlCatalogue::manifestCaseCount;
    report.blindSpots = GeneratedControlCatalogue::honestLimits.size();
    report.entries = std::move(entries);
    for (const auto& entry : report.entries) {
        if (entry.disposition == ControlEvidenceDisposition::PendingManual) {
            ++report.pendingManual;
            continue;
        }
        if (entry.disposition == ControlEvidenceDisposition::Unsupported) {
            ++report.unsupported;
            continue;
        }
        if (entry.audible) ++report.audibleExercised;
        else ++report.nonAudioExercised;
        if (!entry.passed) ++report.failed;
    }
    return report;
}

void ControlHarness::storeReport(ControlHarnessReport report)
{
    const std::scoped_lock lock(reportMutex);
    storedReport = std::move(report);
}

ControlHarnessReport ControlHarness::lastReport()
{
    const std::scoped_lock lock(reportMutex);
    return storedReport;
}

void ControlHarness::setActiveSurface(MainComponent* surface)
{
    const std::scoped_lock lock(reportMutex);
    activeHarnessSurface = surface;
}

MainComponent* ControlHarness::activeSurface()
{
    const std::scoped_lock lock(reportMutex);
    return activeHarnessSurface;
}

} // namespace MusiqueBox
