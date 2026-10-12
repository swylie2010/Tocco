#pragma once

#include <engine/AudioMeasurements.h>
#include <engine/OfflineRenderService.h>
#include <ui/MainComponent.h>

#include <functional>
#include <string>
#include <vector>

namespace MusiqueBox {

enum class AudibleExpectationKind {
    peakDeltaDb,
    peakAtOrBelowDb,
    silent,
    durationRatio,
    pitchSemitones
};

struct ControlAudibleExpectation {
    AudibleExpectationKind kind{AudibleExpectationKind::peakDeltaDb};
    float expected{0.0f};
    float tolerance{0.0f};

    static ControlAudibleExpectation peakDeltaDb(float delta, float toleranceDb);
    static ControlAudibleExpectation peakAtOrBelowDb(float ceiling, float toleranceDb);
    static ControlAudibleExpectation silent();
    static ControlAudibleExpectation durationRatio(float ratio, float toleranceRatio);
    static ControlAudibleExpectation pitchSemitones(float semitones, float toleranceSemitones);

    bool isValid(std::string& error) const;
    bool matches(const AudioMeasurements& before, const AudioMeasurements& after) const;
    std::string describe() const;
};

struct ControlAudibleResult {
    ControlPressResult interaction;
    AudioMeasurements before;
    AudioMeasurements after;
    bool passed{false};
    std::string failure;
};

enum class ControlEvidenceDisposition { Executed, PendingManual, Unsupported };

struct ControlHarnessReportEntry {
    std::string name;
    std::string interaction;
    std::string before;
    std::string after;
    std::string expected;
    bool audible{false};
    bool passed{false};
    std::string failure;
    ControlEvidenceDisposition disposition{ControlEvidenceDisposition::Executed};
};

struct ControlHarnessReport {
    size_t catalogueKnown{0};
    size_t audibleExercised{0};
    size_t nonAudioExercised{0};
    size_t failed{0};
    size_t pendingManual{0};
    size_t unsupported{0};
    size_t blindSpots{0};
    std::vector<ControlHarnessReportEntry> entries;

    size_t exercised() const { return audibleExercised + nonAudioExercised; }
    bool passed() const { return failed == 0 && pendingManual == 0; }
    /** The count line (for agents and logs). */
    std::string summaryLine() const;
    /** One plain sentence for a person: "All 29 checks passed ..." or "2 of 29 checks FAILED ...". */
    std::string headline() const;
    std::string plainText() const;
    juce::var structuredData() const;
};

class ControlHarness {
public:
    static ControlAudibleResult measureActMeasure(
        ProjectState& project,
        OfflineRenderParams params,
        const std::function<ControlPressResult()>& action,
        const ControlAudibleExpectation& expectation);
    static ControlHarnessReport makeReport(std::vector<ControlHarnessReportEntry> entries);
    static void storeReport(ControlHarnessReport report);
    static ControlHarnessReport lastReport();
    static void setActiveSurface(MainComponent* surface);
    static MainComponent* activeSurface();
};

/**
 * F51 s2: "Check My Controls" -- the command BOTH the menu and the agent run.
 * It never presses anything in this process: it starts a separate test copy of
 * Tocco on its own test song (ControlCheckProcess.h) and returns at once with a
 * "still running" report. The finished report replaces it in lastReport(), and
 * onFinished (optional) runs on the message thread. onlyCase names one check;
 * an unknown name is refused in the returned report and starts nothing.
 */
class RunControlHarnessCommand {
public:
    explicit RunControlHarnessCommand(std::function<void(const ControlHarnessReport&)> onFinished = nullptr,
                                      std::string onlyCase = {})
        : mOnFinished(std::move(onFinished)), mOnlyCase(std::move(onlyCase)) {}
    ControlHarnessReport execute();
private:
    std::function<void(const ControlHarnessReport&)> mOnFinished;
    std::string mOnlyCase;
};

/** One named check from Check My Controls, in the separate test copy. */
class ExerciseControlCommand {
public:
    explicit ExerciseControlCommand(std::string checkName) : mCheckName(std::move(checkName)) {}
    ControlHarnessReport execute() { return RunControlHarnessCommand(nullptr, mCheckName).execute(); }
private:
    std::string mCheckName;
};

class ShowHarnessReportCommand {
public:
    ControlHarnessReport execute() const { return ControlHarness::lastReport(); }
};

} // namespace MusiqueBox
