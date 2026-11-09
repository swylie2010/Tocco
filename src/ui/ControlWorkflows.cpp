/**
 * ControlWorkflows.cpp -- the cases behind "Check My Controls" (F51 stage 2).
 * =============================================================================
 * Read ControlWorkflows.h first. This file has four parts:
 *
 *   1. ControlWorkflowAccess -- the ONE place that reaches into MainComponent's
 *      private layout or cuts a production callback for a negative counterpart.
 *   2. The fixture song -- written fresh for every case into its own folder, so
 *      one case's edit can never become the next case's starting point.
 *   3. Listening helpers -- render a beat range and describe what was heard.
 *   4. The case table -- each case presses real controls, then compares the
 *      sound against an expectation written from the musical statement ("the
 *      melody that was at bar 1 now plays at bar 5"), not from the code's own
 *      arithmetic (Rule 25).
 *
 * The fixture song, at 120 BPM (one beat = 0.5 s):
 *   Melody  (audio) : A4 440 Hz beats 0-4, C5 523.25 Hz beats 4-8
 *   Second  (audio) : E5 659.26 Hz beats 8-12
 *   Takes   (audio) : one region at beats 12-16 with two takes, A4 then C5
 *   Keys    (MIDI)  : empty, for the MIDI recording case
 *   Section "Verse" : beats 0-8
 * Nothing else plays in those windows, so "silent" and "440 Hz" are exact
 * statements about one track.
 * =============================================================================
 */
#include <ui/ControlWorkflows.h>
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in

#include <agent/CollaborationProposals.h>
#include <agent/FocusedMusicalContext.h>
#include <engine/AudioEngine.h>
#include <engine/AudioMeasurements.h>
#include <engine/JobQueue.h>
#include <engine/OfflineRenderService.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <state/PathUtils.h>
#include <state/ProjectVersions.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <ui/AppMenuBarModel.h>
#include <ui/CollaborationPanel.h>
#include <ui/JobTrayPanel.h>
#include <ui/MainComponent.h>

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <set>
#include <sstream>
#include <utility>

namespace MusiqueBox {

// ---------------------------------------------------------------------------
// 1. Access
// ---------------------------------------------------------------------------

struct ControlWorkflowAccess {
    static AppMenuBarModel::Callbacks* menuCallbacks(MainComponent& ui)
    {
        return ui.mMenuBarModel ? &ui.mMenuBarModel->mCallbacks : nullptr;
    }
    static juce::Component* published(MainComponent& ui, const std::string& key)
    {
        const auto controls = ui.collectPublishedControlComponents();
        const auto found = controls.find(key);
        return found == controls.end() ? nullptr : found->second;
    }
    static float rowTopY(const MainComponent& ui, int trackIndex) { return ui.yPosForTrackIndex(trackIndex); }
    static float xForBeat(const MainComponent& ui, double beat) { return ui.mTimelineTransform.getXForBeat(beat); }
    static float widthForBeats(const MainComponent& ui, double beats) { return ui.mTimelineTransform.getWidthForBeats(beats); }
    static void click(juce::Component& target) { MainComponent::dispatchHarnessClick(target); }
    static TrackHeaderComponent* header(MainComponent& ui, const std::string& trackId)
    {
        for (auto& tile : ui.mTrackHeaders)
            if (tile && tile->trackId() == trackId) return tile.get();
        return nullptr;
    }
    static JobTrayPanel* jobTray(MainComponent& ui) { return ui.mJobTrayPanel.get(); }
    /** What choosing an item from a region's right-click menu does once the popup closes. */
    static void regionMenuChoice(MainComponent& ui, int item, const std::string& regionId, const std::string& trackId)
    {
        auto [track, region] = findRegion(ui.mProject, regionId);
        juce::ignoreUnused(track);
        ui.handleRegionMenuResultExtended(item, regionId, trackId, region, {});
    }
    static CollaborationPanel* collaborationPanel(MainComponent& ui)
    {
        return dynamic_cast<CollaborationPanel*>(ui.mCollaborationPanel.getComponent());
    }
    /** Closes the review window. It holds references to this window's song, so it
        must not outlive the case's window. */
    static void closeCollaborationWindow(MainComponent& ui)
    {
        if (auto* panel = ui.mCollaborationPanel.getComponent())
            if (auto* window = panel->findParentComponentOfClass<juce::DialogWindow>()) delete window;
    }
    // --- F59 s3 hooks. Each reaches a production method; none edits the song. ---
    /** The status-bar sentence a refusal or result left behind. */
    static std::string flashMessage(const MainComponent& ui) { return ui.getFlashMessage().toStdString(); }
    /** Fires the autosave timer's own method now (marking the song unsaved, as any edit would). */
    static void autosaveNow(MainComponent& ui) { ui.mUndoStack.setHasUnsavedChanges(true); ui.performAutosave(); }
    /** What choosing an item from a section's menu does once the popup closes. */
    static void sectionMenuChoice(MainComponent& ui, int item, const std::string& sectionId,
                                  const std::string& previousId, const std::string& afterNextId)
    {
        ui.handleSectionMenuResult(item, sectionId, previousId, afterNextId);
    }
    /** Runs one edit through the window's own feedback path (setup steps). */
    static bool execute(MainComponent& ui, std::unique_ptr<Command> command)
    {
        return ui.executeCommandWithGUIFeedback(std::move(command));
    }
    static float scrollX(const MainComponent& ui) { return ui.mTimelineTransform.scrollX; }
    static void setScrollX(MainComponent& ui, float x) { ui.mTimelineTransform.scrollX = x; ui.repaint(); }
    static float arrangeRight(const MainComponent& ui) { return ui.arrangeRightX(); }
    /** One tick of the window's timer work that drives drag autoscroll. */
    static void autoscrollTick(MainComponent& ui) { ui.tickDragAutoscroll(); }
    /** Negative counterpart: the control stays on screen, but its handler is gone. */
    static void severPublishedControl(MainComponent& ui, const std::string& key)
    {
        auto* component = published(ui, key);
        if (auto* button = dynamic_cast<juce::Button*>(component)) {
            button->removeListener(&ui);
            button->onClick = nullptr;
        }
        if (auto* slider = dynamic_cast<juce::Slider*>(component)) {
            slider->removeListener(&ui);
            slider->onValueChange = nullptr;
            slider->onDragEnd = nullptr;
        }
    }
};

namespace {

constexpr double kBpm = 120.0;
constexpr int kRate = 44100;
constexpr float kToneLevel = 0.25f;
const char* kMelody = "trk_melody";
const char* kSecond = "trk_second";
const char* kTakes = "trk_takes";
const char* kKeys = "trk_keys";

// ---------------------------------------------------------------------------
// 2. The fixture song
// ---------------------------------------------------------------------------

/** Writes a mono sine WAV. Returns false (and the caller reports it) on any I/O failure. */
bool writeTone(const juce::File& file, double hz, double seconds, float level)
{
    try {
        file.deleteFile();
        auto stream = std::make_unique<juce::FileOutputStream>(file);
        if (!stream->openedOk()) return false;
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> writer(
            wav.createWriterFor(stream.release(), kRate, 1, 24, {}, 0));
        if (!writer) return false;
        juce::AudioBuffer<float> audio(1, static_cast<int>(seconds * kRate));
        for (int i = 0; i < audio.getNumSamples(); ++i)
            audio.setSample(0, i, level * static_cast<float>(
                std::sin(juce::MathConstants<double>::twoPi * hz * i / kRate)));
        return writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
    } catch (...) {
        return false;
    }
}

Region audioRegion(const std::string& id, double start, const juce::File& file)
{
    Region region;
    region.id = id;
    region.name = id;
    region.type = RegionType::Audio;
    region.startBeat = start;
    region.lengthBeats = 4.0;
    region.fileReference = file.getFullPathName().toStdString();
    return region;
}

Track audioTrack(const std::string& id, const std::string& name)
{
    Track track;
    track.id = id;
    track.name = name;
    track.type = TrackType::Audio;
    track.inputChannel = 0;
    return track;
}

Region takesRegion(const juce::File& first, const juce::File& second)
{
    auto region = audioRegion("rgn_takes", 12.0, first);
    for (const auto& [id, file] : {std::pair{std::string("take_a4"), first}, {std::string("take_c5"), second}}) {
        Take take;
        take.takeId = id;
        take.label = id;
        take.fileReference = file.getFullPathName().toStdString();
        region.takes.push_back(take);
    }
    region.activeTakeId = "take_a4";
    region.takesExpanded = true;
    return region;
}

/** Builds the fixture song in `folder`. Empty string = ready; otherwise the reason it is not. */
std::string buildFixtureSong(const juce::File& folder, ProjectState& project)
{
    const auto media = folder.getChildFile("media");
    if (!media.createDirectory()) return "could not create " + media.getFullPathName().toStdString();
    const auto a4 = media.getChildFile("a4_440.wav"), c5 = media.getChildFile("c5_523.wav");
    const auto e5 = media.getChildFile("e5_659.wav"), loop = media.getChildFile("loop_e5_tone.wav");
    if (!writeTone(a4, 440.0, 2.0, kToneLevel) || !writeTone(c5, 523.25, 2.0, kToneLevel)
        || !writeTone(e5, 659.26, 2.0, kToneLevel) || !writeTone(loop, 659.26, 2.0, kToneLevel))
        return "could not write the fixture tones into " + media.getFullPathName().toStdString();
    project = ProjectState{};
    project.bpm = kBpm;
    project.projectFilePath = folder.getChildFile("control_check_song.tocco").getFullPathName().toStdString();
    auto melody = audioTrack(kMelody, "Melody");
    melody.regions = {audioRegion("rgn_a4", 0.0, a4), audioRegion("rgn_c5", 4.0, c5)};
    auto second = audioTrack(kSecond, "Second");
    second.regions = {audioRegion("rgn_e5", 8.0, e5)};
    auto takes = audioTrack(kTakes, "Takes");
    takes.regions = {takesRegion(a4, c5)};
    Track keys;
    keys.id = kKeys;
    keys.name = "Keys";
    keys.type = TrackType::Midi;
    project.tracks = {melody, second, takes, keys};
    project.sections = {ArrangementSection{"sec_verse", "Verse", 0.0, 8.0}};
    project.nextSectionId = 2;
    return {};
}

// ---------------------------------------------------------------------------
// 3. Listening helpers
// ---------------------------------------------------------------------------

struct Heard {
    bool rendered{false};
    std::string error;
    AudioMeasurements level;
};

std::string describe(const Heard& heard)
{
    if (!heard.rendered) return "Not rendered: " + heard.error;
    std::ostringstream out;
    out.setf(std::ios::fixed);
    out.precision(1);
    if (heard.level.silent) return "Silent";
    out << "Peak " << heard.level.peakDbFS << " dBFS";
    if (heard.level.pitchHz > 0.0f) out << ", " << heard.level.pitchHz << " Hz";
    return out.str();
}

double semitonesBetween(float fromHz, float toHz)
{
    if (fromHz <= 0.0f || toHz <= 0.0f) return 1000.0;
    return 12.0 * std::log2(static_cast<double>(toHz) / fromHz);
}

} // namespace

// ---------------------------------------------------------------------------
// The runner's state: one fixture (project, engine, undo, window) per case.
// ---------------------------------------------------------------------------

struct CaseState;

struct WorkflowCase {
    std::string name;
    bool audible{true};
    std::function<std::vector<ControlWorkflowStep>(std::shared_ptr<CaseState>)> steps;
};

struct ControlWorkflowRunner::Impl {
    ControlWorkflowOptions options;
    std::unique_ptr<ProjectState> project;
    std::unique_ptr<AudioEngine> engine;
    std::unique_ptr<UndoStack> undo;
    std::unique_ptr<MainComponent> ui;
    std::vector<ControlHarnessReportEntry> rows;
    std::set<std::string> unfinishedJobsBeforeCase; // F59: what closeFixture must not touch

    std::string openFixture(size_t index, const std::string& caseName);
    void closeFixture();
    /** Closes the window and song, then opens an EMPTY window over the same app
        data, the way a person quits and starts Tocco again. */
    void reopenEmptyWindow();
    void makeWindow();
    Heard hear(double startBeat, double endBeat, const std::string& trackId = {}) const;
};

struct CaseState {
    ControlWorkflowRunner::Impl& run;
    bool planted{false};
    ControlHarnessReportEntry row;
    // Scratch shared between the steps of one multi-step case.
    Heard before;
    std::string text;
    bool stopped{false};  // a multi-step case that already recorded its failure
    juce::int64 deadlineMs{0};

    MainComponent& ui() { return *run.ui; }
    ProjectState& song() { return *run.project; }
    Track* track(const std::string& id) { return findTrack(*run.project, id); }
    /** Records the outcome. `why` is empty on a pass. */
    void finish(const Heard& after, bool passed, const std::string& why)
    {
        row.after = describe(after);
        row.passed = passed;
        row.failure = passed ? std::string() : why;
    }
};

std::string ControlWorkflowRunner::Impl::openFixture(size_t index, const std::string& caseName)
{
    closeFixture();
    unfinishedJobsBeforeCase.clear();
    for (const auto& job : JobQueue::getSharedJobQueue().getUnfinishedJobs()) unfinishedJobsBeforeCase.insert(job.jobId);
    // Short on purpose (the case's name is in its report row, not its folder):
    // measured 2026-09-16, a named version cannot be saved once its store path
    // passes 146 characters, because staging adds 113 and Windows stops at 259.
    juce::ignoreUnused(caseName);
    const auto folder = options.workFolder.getChildFile(juce::String(index + 1).paddedLeft('0', 2));
    if (!folder.deleteRecursively() || !folder.createDirectory())
        return "could not prepare the case folder " + folder.getFullPathName().toStdString();
    project = std::make_unique<ProjectState>();
    if (auto why = buildFixtureSong(folder, *project); !why.empty()) return why;
    makeWindow();
    // Construction does not push a project into the engine; loading does.
    if (!ui->saveProjectTo(juce::File(project->projectFilePath)) || !ui->loadProjectFromFile(juce::File(project->projectFilePath)))
        return "the fixture song could not be saved and reopened through the production path";
    return {};
}

void ControlWorkflowRunner::Impl::makeWindow()
{
    engine = std::make_unique<AudioEngine>();
    engine->prepareToPlay(kRate, 512);
    undo = std::make_unique<UndoStack>(100);
    ui = std::make_unique<MainComponent>(*project, *engine, *undo);
    // Recording cases feed the engine by hand; no sound card may pull blocks too.
    ui->getDeviceManager().removeAudioCallback(ui.get());
    ui->setSize(1280, 720);
}

void ControlWorkflowRunner::Impl::reopenEmptyWindow()
{
    ui.reset();
    undo.reset();
    engine.reset();
    project = std::make_unique<ProjectState>();
    makeWindow();
}

void ControlWorkflowRunner::Impl::closeFixture()
{
    // F59: a case must leave the SHARED job queue as it found it. Reopening a saved
    // test song restores the jobs that were running when it was saved as
    // "unfinished", and an unfinished job counts as busy forever -- so a later test
    // in the same process (F52's Stop-before-completion proof) saw a busy queue.
    // Discard only the unfinished jobs this case brought in; never anyone else's.
    for (const auto& job : JobQueue::getSharedJobQueue().getUnfinishedJobs())
        if (unfinishedJobsBeforeCase.count(job.jobId) == 0) JobQueue::getSharedJobQueue().discardUnfinishedJob(job.jobId);
    ui.reset();
    undo.reset();
    engine.reset();
    project.reset();
}

Heard ControlWorkflowRunner::Impl::hear(double startBeat, double endBeat, const std::string& trackId) const
{
    Heard heard;
    OfflineRenderParams params{startBeat, endBeat, kRate, trackId};
    const auto render = OfflineRenderService::renderToBuffer(*project, params);
    if (!render.success) {
        heard.error = render.errorMessage.empty() ? "render failed" : render.errorMessage;
        return heard;
    }
    heard.rendered = true;
    heard.level = AudioMeasurementCalculator::compute(render.buffer, render.sampleRate, endBeat - startBeat,
        "equal_temperament", nullptr, 262144, MeasurementStages::Level | MeasurementStages::Pitch);
    return heard;
}

namespace {

// ---------------------------------------------------------------------------
// Mouse gestures on the arrangement, in MainComponent's own coordinates.
// ---------------------------------------------------------------------------

juce::MouseEvent mouseAt(MainComponent& ui, juce::Point<float> at, juce::ModifierKeys mods, int clicks = 1)
{
    const auto now = juce::Time::getCurrentTime();
    return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), at, mods,
        1.0f, 0, 0, 0, 0, &ui, &ui, now, at, now, clicks, false);
}

void dragOnArrangement(MainComponent& ui, juce::Point<float> from, juce::Point<float> to)
{
    ui.mouseDown(mouseAt(ui, from, juce::ModifierKeys::leftButtonModifier));
    ui.mouseDrag(mouseAt(ui, to, juce::ModifierKeys::leftButtonModifier));
    ui.mouseUp(mouseAt(ui, to, juce::ModifierKeys::noModifiers));
}

void clickOnArrangement(MainComponent& ui, juce::Point<float> at)
{
    ui.mouseDown(mouseAt(ui, at, juce::ModifierKeys::leftButtonModifier));
    ui.mouseUp(mouseAt(ui, at, juce::ModifierKeys::noModifiers));
}

int trackIndex(const ProjectState& song, const std::string& trackId)
{
    for (size_t i = 0; i < song.tracks.size(); ++i)
        if (song.tracks[i].id == trackId) return static_cast<int>(i);
    return -1;
}

/** A point inside a region's body: `beat` along it, `heightFraction` down from its top. */
juce::Point<float> pointInRow(CaseState& s, const std::string& trackId, double beat, float heightFraction)
{
    const int index = trackIndex(s.song(), trackId);
    const float top = ControlWorkflowAccess::rowTopY(s.ui(), index) + 4.0f;
    const float height = s.song().tracks[static_cast<size_t>(index)].rowHeight - 13.0f;
    return {ControlWorkflowAccess::xForBeat(s.ui(), beat), top + heightFraction * height};
}

std::string pressText(const ControlPressResult& result)
{
    return result.status == ControlPressStatus::passed ? std::string() : result.detail;
}

// ---------------------------------------------------------------------------
// Case builders
// ---------------------------------------------------------------------------

using CaseBody = std::function<void(CaseState&)>;

std::function<std::vector<ControlWorkflowStep>(std::shared_ptr<CaseState>)> once(CaseBody body)
{
    return [body](std::shared_ptr<CaseState> state) {
        return std::vector<ControlWorkflowStep>{[body, state] { body(*state); return true; }};
    };
}

/** Level check: `act` changes the song; the window's peak must move by `expectedDb`. */
void judgePeakChange(CaseState& s, double b0, double b1, const std::string& trackId, float expectedDb,
                     const std::function<std::string()>& act)
{
    const auto before = s.run.hear(b0, b1, trackId);
    s.row.before = describe(before);
    const auto pressFailure = act();
    const auto after = s.run.hear(b0, b1, trackId);
    const float delta = after.level.peakDbFS - before.level.peakDbFS;
    const bool heard = before.rendered && after.rendered && !before.level.silent;
    const bool matched = heard && std::abs(delta - expectedDb) <= 0.25f;
    std::ostringstream why;
    why << (pressFailure.empty() ? "" : pressFailure + "; ") << "peak moved " << delta << " dB";
    s.finish(after, pressFailure.empty() && matched, why.str());
}

/** Silence check: `act` must leave the window silent that was audible before. */
void judgeSilenced(CaseState& s, double b0, double b1, const std::string& trackId,
                   const std::function<std::string()>& act)
{
    const auto before = s.run.hear(b0, b1, trackId);
    s.row.before = describe(before);
    const auto pressFailure = act();
    const auto after = s.run.hear(b0, b1, trackId);
    const bool ok = before.rendered && !before.level.silent && after.rendered && after.level.silent;
    s.finish(after, pressFailure.empty() && ok,
             pressFailure.empty() ? "the window was not silenced" : pressFailure);
}

/** Pitch check: after `act`, window [b0,b1) must sound `semitones` away from `referenceHz`. */
bool pitchIs(const Heard& heard, float referenceHz, double semitones)
{
    return heard.rendered && !heard.level.silent
        && std::abs(semitonesBetween(referenceHz, heard.level.pitchHz) - semitones) <= 0.2;
}

ControlHarnessReportEntry manualRow(const std::string& name, const std::string& why,
                                    ControlEvidenceDisposition disposition)
{
    return {name, "Not pressed by the separate test copy", "Unchanged", "Unchanged",
            "A person completes this route", false, false, why, disposition};
}

} // namespace

} // namespace MusiqueBox

#include "ControlWorkflowCases.inc"

namespace MusiqueBox {

// ---------------------------------------------------------------------------
// Drivers
// ---------------------------------------------------------------------------

namespace {
constexpr juce::int64 kCaseDeadlineMs = 90 * 1000;
}

/** What the shared job worker was doing when a case ran out of time, in words. */
std::string unfinishedBackgroundWork()
{
    std::string busy;
    for (const auto& job : JobQueue::getSharedJobQueue().listJobs()) {
        if (job.status == JobStatus::Done) continue;
        busy += (busy.empty() ? "" : "; ") + job.title + " (" + jobStatusToString(job.status)
              + (job.error.empty() ? "" : ": " + job.error) + ")";
    }
    return busy.empty() ? "; no background job was waiting" : "; background jobs not done: " + busy;
}

struct ControlWorkflowRunnerDriver {
    ControlWorkflowRunner::Impl& impl;
    std::vector<WorkflowCase> cases;
    size_t next{0};
    std::shared_ptr<CaseState> current;
    std::vector<ControlWorkflowStep> steps;
    size_t step{0};
    juce::int64 caseStartedMs{0};

    bool selected(const WorkflowCase& c) const
    {
        return impl.options.onlyCase.empty() || impl.options.onlyCase == c.name;
    }

    /** Opens the next selected case. False when there are none left. */
    bool beginNextCase()
    {
        while (next < cases.size() && !selected(cases[next])) ++next;
        if (next >= cases.size()) return false;
        const auto& c = cases[next];
        current = std::make_shared<CaseState>(CaseState{impl});
        current->planted = impl.options.plantedCase == c.name;
        current->row = {c.name, "", "", "", "", c.audible, false, "", ControlEvidenceDisposition::Executed};
        caseStartedMs = juce::Time::currentTimeMillis();
        const auto why = impl.openFixture(next, c.name);
        steps = why.empty() ? c.steps(current) : std::vector<ControlWorkflowStep>{};
        if (!why.empty()) current->row.failure = "fixture: " + why;
        step = 0;
        ++next;
        return true;
    }

    /** Advances the current case by one poll. True when that case is finished. */
    bool pollCurrent()
    {
        try {
            while (step < steps.size() && steps[step]()) ++step;
        } catch (const std::exception& e) {
            current->row.failure = std::string("the case threw: ") + e.what();
            current->row.passed = false;
            step = steps.size();
        }
        if (step >= steps.size()) return true;
        if (juce::Time::currentTimeMillis() - caseStartedMs < kCaseDeadlineMs) return false;
        current->row.passed = false;
        current->row.failure = "did not finish within " + std::to_string(kCaseDeadlineMs / 1000) + " s"
            + unfinishedBackgroundWork();
        return true;
    }

    void recordCurrent()
    {
        impl.rows.push_back(current->row);
        current.reset();
        impl.closeFixture();
    }

    ControlHarnessReport report()
    {
        auto rows = impl.rows;
        if (impl.options.onlyCase.empty())
            for (auto& manual : manualRows()) rows.push_back(manual);
        return ControlHarness::makeReport(std::move(rows));
    }
};

ControlWorkflowRunner::ControlWorkflowRunner(ControlWorkflowOptions options)
    : mImpl(std::make_unique<Impl>())
{
    mImpl->options = std::move(options);
}

ControlWorkflowRunner::~ControlWorkflowRunner()
{
    if (mImpl) mImpl->closeFixture();
}

std::vector<std::string> ControlWorkflowRunner::caseNames()
{
    std::vector<std::string> names;
    for (const auto& c : workflowCases()) names.push_back(c.name);
    return names;
}

ControlHarnessReport ControlWorkflowRunner::runBlocking()
{
    ControlWorkflowRunnerDriver driver{*mImpl, workflowCases()};
    while (driver.beginNextCase()) {
        while (!driver.pollCurrent()) juce::Thread::sleep(20);
        driver.recordCurrent();
    }
    return driver.report();
}

namespace {
/** Ticks the driver on the message thread so job callbacks can land between polls. */
class AsyncControlWorkflowTicker : public juce::Timer {
public:
    AsyncControlWorkflowTicker(ControlWorkflowRunnerDriver d, std::function<void(ControlHarnessReport)> done)
        : mDriver(std::move(d)), mDone(std::move(done)) {}

    void start() { mHaveCase = mDriver.beginNextCase(); startTimer(20); }

    void timerCallback() override
    {
        if (mHaveCase && !mDriver.pollCurrent()) return;
        if (mHaveCase) mDriver.recordCurrent();
        mHaveCase = mDriver.beginNextCase();
        if (mHaveCase) return;
        stopTimer();
        auto done = std::move(mDone);
        auto report = mDriver.report();
        if (done) done(std::move(report));  // may delete this ticker; nothing below touches it
    }

private:
    ControlWorkflowRunnerDriver mDriver;
    std::function<void(ControlHarnessReport)> mDone;
    bool mHaveCase{false};
};
} // namespace

void ControlWorkflowRunner::runAsync(std::function<void(ControlHarnessReport)> onDone)
{
    // Owned by the completion so the runner (and its fixture) outlive the Timer.
    auto ticker = std::make_shared<std::unique_ptr<AsyncControlWorkflowTicker>>();
    *ticker = std::make_unique<AsyncControlWorkflowTicker>(
        ControlWorkflowRunnerDriver{*mImpl, workflowCases()},
        [ticker, onDone](ControlHarnessReport report) {
            juce::MessageManager::callAsync([ticker] { ticker->reset(); });
            if (onDone) onDone(std::move(report));
        });
    (*ticker)->start();
}

} // namespace MusiqueBox
