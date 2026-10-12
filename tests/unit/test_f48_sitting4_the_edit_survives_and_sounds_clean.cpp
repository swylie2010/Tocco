/* ---------------------------------------------------------------------------
   F48 stage 4 -- a timing edit survives saving, sounds clean, and fits the machine.

   WHAT THIS FILE PROVES (spec §4.1, §4.2, §4.3).
   1. SAVED THE WAYS A PERSON SAVES. Sowily's own case -- the part from beat 1 to 2
      slowed to half speed, the song one beat longer -- saved with Save As into a
      different folder and with Archive Project, each reopened from disk through
      the real loader, and RENDERED: the clicks sound at the same seconds and the
      audio ends at the same second as before saving. The listen choice
      (Original) comes back and is what plays. A recording deleted from the
      archive is named by the loader, refused by the engine in words, and the
      edits themselves are left exactly as saved.
   2. CLEAN. A held tone through a map that speeds up, slows down and speeds up
      again never swells more than 1 dB above, or steps more than 1.5x beyond,
      the SAME fixture played unedited -- the seam limit is taken from the
      fixture, not from the output. Stereo keeps its channels' relation.
   3. A TEMPO CHANGE AFTER EDITING moves the notes with the song's beats; one that
      would push a part past 2x is refused by name.
   4. UNDO WHILE PREPARING goes straight back to the version already made and
      cancels the render nobody wants; Reset while preparing leaves the take
      playing as recorded.
   5. SEEK AND CYCLE read the prepared version exactly where continuous playback
      does, and the audio callback stays free of locks and allocations while a
      render is prepared and installed beside it.

   Every expected second comes from the fixture's sentence -- clicks on known
   seconds of a 120 BPM take, half a second per beat (Rule 25).

   COST (Rule 28). No AudioEngine on the stack (TestFixtures::makeEngine). Writes
   WAVs of at most 4 s to the temp folder, saves/archives two small projects
   there; about a dozen offline renders of at most 5 s and three live-engine
   passes of 4 beats. The hidden cases ([.f48s4-probe], [.f48s4-workload]) run by
   tag only; the workload one writes a 3-minute stereo WAV (~33 MB) and deletes it.
   --------------------------------------------------------------------------- */

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <engine/AudioEngine.h>
#include <engine/JobQueue.h>
#include <engine/TimingRenderer.h>
#include <shadow/ShadowState.h>
#include <state/ProjectPersistence.h>
#include <state/TimingCommands.h>
#include "TestFixtures.h"
#include "TestAudioMeasurements.h"
#include "RtViolationCapture.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <future>
#include <memory>
#include <string>
#include <vector>
#include <windows.h>
#include <psapi.h>

using namespace MusiqueBox;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::WithinAbs;

namespace {

constexpr double kSR = 48000.0;
constexpr double kBpm = 120.0;
constexpr double kOnsetTolerance = 0.005; // the spec's +-5 ms
const double kTwoPi = 2.0 * juce::MathConstants<double>::pi;
const std::vector<double> kOnBeats = {0.00, 0.50, 1.00, 1.50};   // beats 0..3
const std::vector<double> kLateSecond = {0.00, 0.55, 1.00, 1.50}; // the spec's fixture

/** Clicks (30 ms decaying 1 kHz at 0.8) over a quiet 220 Hz bed at 0.05 that lasts the whole
    take, so a render's DURATION can be read as where the bed stops. `channels` wide. */
juce::AudioBuffer<float> clicksOverBed(const std::vector<double>& clicks, double seconds, int channels = 1) {
    juce::AudioBuffer<float> buf(channels, static_cast<int>(seconds * kSR));
    for (int c = 0; c < channels; ++c) {
        for (int i = 0; i < buf.getNumSamples(); ++i) buf.setSample(c, i, static_cast<float>(0.05 * std::sin(kTwoPi * 220.0 * i / kSR)));
        for (double at : clicks) {
            const int start = static_cast<int>(std::llround(at * kSR));
            for (int i = 0; i < static_cast<int>(0.030 * kSR) && start + i < buf.getNumSamples(); ++i) {
                const double t = i / kSR;
                buf.addSample(c, start + i, static_cast<float>(0.8 * std::exp(-t * 120.0) * std::sin(kTwoPi * 1000.0 * t)));
            }
        }
    }
    return buf;
}

/** A held tone; channel c is `c * phaseStep` radians ahead of channel 0. */
juce::AudioBuffer<float> heldTone(int channels, double seconds, double hz, double amp, double phaseStep = 0.0) {
    juce::AudioBuffer<float> buf(channels, static_cast<int>(seconds * kSR));
    for (int c = 0; c < channels; ++c)
        for (int i = 0; i < buf.getNumSamples(); ++i)
            buf.setSample(c, i, static_cast<float>(amp * std::sin(kTwoPi * hz * i / kSR + c * phaseStep)));
    return buf;
}

bool writeWav(const juce::File& file, const juce::AudioBuffer<float>& buf) {
    file.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::FileOutputStream> out(file.createOutputStream());
    if (out == nullptr) return false;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wav.createWriterFor(out.release(), kSR, static_cast<unsigned int>(buf.getNumChannels()), 24, {}, 0));
    return writer != nullptr && writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
}

/** Where each click STARTS: first sample above 0.3 after 0.2 s below it. The bed (0.05, or
    0.075 through the engine's 1.5x region gain) never reaches it; a click (0.8 x 1.5) always does. */
std::vector<double> clickOnsets(const juce::AudioBuffer<float>& buf, int channel = 0) {
    std::vector<double> onsets;
    const int quietNeeded = static_cast<int>(0.2 * kSR);
    int quiet = quietNeeded;
    for (int i = 0; i < buf.getNumSamples(); ++i) {
        if (std::abs(buf.getSample(channel, i)) > 0.3f) {
            if (quiet >= quietNeeded) onsets.push_back(i / kSR);
            quiet = 0;
        } else {
            ++quiet;
        }
    }
    return onsets;
}

/** The second at which the render's sound stops: the last sample above 0.01. */
double soundEndsAt(const juce::AudioBuffer<float>& buf) {
    for (int i = buf.getNumSamples() - 1; i >= 0; --i)
        if (std::abs(buf.getSample(0, i)) > 0.01f) return (i + 1) / kSR;
    return 0.0;
}

void checkOnsets(const std::vector<double>& got, const std::vector<double>& expected) {
    REQUIRE(got.size() == expected.size());
    for (size_t i = 0; i < expected.size(); ++i) {
        INFO("click " << i << ": expected at " << expected[i] << " s");
        CHECK_THAT(got[i], WithinAbs(expected[i], kOnsetTolerance));
    }
}

juce::File caseFolder(const juce::String& name) {
    auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("ToccoTest_F48s4").getChildFile(name);
    dir.deleteRecursively();
    dir.createDirectory();
    return dir;
}

/** One track, one region over the take, as it exists once OPENED (with "Take 1"). */
ProjectState openedProjectOverTake(const juce::File& wav, double lengthBeats) {
    ProjectState fresh;
    fresh.bpm = kBpm;
    Track track;
    track.id = "trk_1";
    track.name = "Suno song";
    track.type = TrackType::Audio;
    Region region;
    region.id = "rgn_1";
    region.type = RegionType::Audio;
    region.name = "Take";
    region.lengthBeats = lengthBeats;
    region.loopOriginalBpm = kBpm;
    region.fileReference = wav.getFullPathName().toStdString();
    track.regions.push_back(region);
    fresh.tracks.push_back(track);
    ProjectState opened;
    REQUIRE(deserializeProject(serializeProject(fresh, 0.0, false), opened));
    opened.projectFilePath = wav.getParentDirectory().getChildFile("f48s4.tocco").getFullPathName().toStdString();
    return opened;
}

Region& theRegion(ProjectState& p) { return p.tracks.at(0).regions.at(0); }
const Take& theTake(ProjectState& p) { return theRegion(p).takes.at(0); }

juce::AudioBuffer<float> renderBeats(ProjectState& project, double beats) {
    RenderRangeToBufferCommand cmd(0.0, beats, static_cast<int>(kSR), "trk_1");
    REQUIRE(cmd.execute(project));
    return cmd.getBuffer();
}

ProjectState loadFromDisk(const juce::File& file, std::vector<AssetWarning>* warnings = nullptr) {
    ProjectState loaded;
    LoadProjectCommand load(file.getFullPathName().toStdString());
    INFO("loading " << file.getFullPathName() << ": " << load.getErrorMessage());
    REQUIRE(load.execute(loaded));
    if (warnings) *warnings = load.getAssetWarnings();
    return loaded;
}

/** Pump a live engine until the region's edit plays or is refused (Rule 23: deadline never resets). */
StretchStatus waitForTiming(AudioEngine& engine, const std::string& regionId) {
    const double deadline = juce::Time::getMillisecondCounterHiRes() + 60000.0;
    while (juce::Time::getMillisecondCounterHiRes() < deadline) {
        engine.installPreparedTimingRenders();
        const auto st = engine.getRegionTimingStatus(regionId);
        if (st == StretchStatus::Ready || st == StretchStatus::Failed) return st;
        juce::Thread::sleep(5);
    }
    FAIL("Timing render for " << regionId << " neither finished nor failed within 60 s: " << engine.getRegionTimingMessage(regionId));
    return StretchStatus::None;
}

/** Holds the shared JobQueue's one worker until released, so a render queued behind it is
    reliably STILL PREPARING when the test acts. Bounded (Rule 23): gives up after 30 s. */
struct WorkerHold {
    std::shared_ptr<std::atomic<bool>> release = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<std::atomic<bool>> holding = std::make_shared<std::atomic<bool>>(false);
    std::string jobId;
    WorkerHold() {
        auto r = release;
        auto h = holding;
        jobId = JobQueue::getSharedJobQueue().enqueue("f48s4_hold", "Holding the worker for a test", 1,
            [r, h](std::function<bool()>, std::function<void(float)>, std::string&, std::string&) {
                h->store(true);
                const double deadline = juce::Time::getMillisecondCounterHiRes() + 30000.0;
                while (!r->load() && juce::Time::getMillisecondCounterHiRes() < deadline) juce::Thread::sleep(2);
                return true;
            });
        const double deadline = juce::Time::getMillisecondCounterHiRes() + 30000.0;
        while (!holding->load() && juce::Time::getMillisecondCounterHiRes() < deadline) juce::Thread::sleep(2);
        REQUIRE(holding->load());
    }
    ~WorkerHold() { release->store(true); }
};

/** Wait until no timing render is queued or running on the shared queue (bounded). */
void waitForNoTimingJobs() {
    const double deadline = juce::Time::getMillisecondCounterHiRes() + 60000.0;
    while (juce::Time::getMillisecondCounterHiRes() < deadline) {
        bool busy = false;
        for (const auto& job : JobQueue::getSharedJobQueue().listJobs())
            if ((job.kind == "timing_render" || job.kind == "f48s4_hold") && (job.status == JobStatus::Queued || job.status == JobStatus::Running)) busy = true;
        if (!busy) return;
        juce::Thread::sleep(5);
    }
    FAIL("A timing render was still queued or running after 60 s.");
}

/** Play the live engine from `fromBeat` for `samples`, block by block, into one buffer. */
juce::AudioBuffer<float> playLive(AudioEngine& engine, double fromBeat, int samples) {
    engine.setPlayheadBeats(fromBeat);
    engine.setPlaying(true);
    juce::AudioBuffer<float> input(2, 512), block(2, 512), out(2, samples);
    juce::MidiBuffer midi;
    input.clear();
    out.clear();
    for (int done = 0; done < samples; done += 512) {
        block.clear();
        midi.clear();
        engine.processBlock(input, block, midi);
        const int n = std::min(512, samples - done);
        for (int c = 0; c < 2; ++c) out.copyFrom(c, done, block, c, 0, n);
    }
    engine.setPlaying(false);
    return out;
}

float maxDifference(const juce::AudioBuffer<float>& a, int aFrom, const juce::AudioBuffer<float>& b, int bFrom, int n) {
    float worst = 0.0f;
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < n; ++i) worst = std::max(worst, std::abs(a.getSample(c, aFrom + i) - b.getSample(c, bFrom + i)));
    return worst;
}

/** Phase of `hz` over [from, to) of one channel, radians. */
double phaseOf(const juce::AudioBuffer<float>& b, int ch, int from, int to, double hz) {
    double re = 0.0, im = 0.0;
    for (int i = from; i < to; ++i) {
        re += b.getSample(ch, i) * std::cos(kTwoPi * hz * i / kSR);
        im += b.getSample(ch, i) * std::sin(kTwoPi * hz * i / kSR);
    }
    return std::atan2(re, im);
}

} // namespace

// ===========================================================================
// §4.1 -- persistence
// ===========================================================================

TEST_CASE("F48 s4: a slowed part saved with Save As elsewhere and with Archive reopens and renders the same notes and length", "[f48][sitting4]") {
    const auto folder = caseFolder("persist");
    const auto wav = folder.getChildFile("take.wav");
    REQUIRE(writeWav(wav, clicksOverBed(kOnBeats, 2.0)));
    ProjectState project = openedProjectOverTake(wav, 4.0);
    UndoStack stack;
    // Sowily's case: the part from beat 1 to 2 at half speed; the song grows one beat.
    REQUIRE(stack.executeCommand(std::make_unique<SetTimingPartSpeedCommand>("rgn_1", "", 1.0, 2.0, 0.5), project));
    REQUIRE_THAT(theRegion(project).lengthBeats, WithinAbs(5.0, 1e-9));
    const auto before = renderBeats(project, 6.0);
    // Clicks at beats 0, 1, 3, 4; the recording's last moment sounds at beat 5 = 2.5 s.
    checkOnsets(clickOnsets(before), {0.00, 0.50, 1.50, 2.00});
    REQUIRE_THAT(soundEndsAt(before), WithinAbs(2.5, kOnsetTolerance));
    const std::vector<TimingAnchor> savedAnchors = theTake(project).timingMap.anchors;

    auto rendersTheSame = [&](ProjectState& reopened, const char* how) {
        INFO("reopened after " << how);
        CHECK_THAT(theRegion(reopened).lengthBeats, WithinAbs(5.0, 1e-9));
        CHECK(juce::File::isAbsolutePath(theTake(reopened).fileReference) == false); // carried with the song
        const auto after = renderBeats(reopened, 6.0);
        checkOnsets(clickOnsets(after), clickOnsets(before));
        CHECK_THAT(soundEndsAt(after), WithinAbs(soundEndsAt(before), kOnsetTolerance));
    };

    SECTION("Save As into another folder") {
        const auto elsewhere = caseFolder("persist_elsewhere").getChildFile("Moved Song.tocco");
        const auto saved = saveProjectTransaction(project, elsewhere, nullptr, nullptr);
        INFO(saved.error);
        REQUIRE(saved.success);
        ProjectState reopened = loadFromDisk(elsewhere);
        rendersTheSame(reopened, "Save As");
    }
    SECTION("Archive Project, with the listen choice set to Original") {
        REQUIRE(stack.executeCommand(std::make_unique<SetTimingListenCommand>("rgn_1", "", TimingListen::Original), project));
        // Archive writes only inside the song's own folder (or Documents): a folder beside the song.
        const auto archiveDir = folder.getChildFile("archives");
        REQUIRE(archiveDir.createDirectory());
        ArchiveProjectCommand archive(archiveDir.getFullPathName().toStdString(), "F48 Archive");
        const bool archivedOk = archive.execute(project);
        INFO("archive refusal: " << archive.getErrorMessage() << " / " << archive.getLastResult().errorMessage);
        REQUIRE(archivedOk);
        const juce::File archived{juce::String(archive.getLastResult().projectFilePath)};
        ProjectState reopened = loadFromDisk(archived);
        // The choice came back and is what plays: the recording as it was, clicks on beats 0-3.
        CHECK(theTake(reopened).timingListen == TimingListen::Original);
        checkOnsets(clickOnsets(renderBeats(reopened, 6.0)), kOnBeats);
        // Choosing Edited plays the kept edit, exactly as before saving.
        UndoStack reopenedStack;
        REQUIRE(reopenedStack.executeCommand(std::make_unique<SetTimingListenCommand>("rgn_1", "", TimingListen::Edited), reopened));
        rendersTheSame(reopened, "Archive");

        // The recording goes missing from the archive: the loader names it, the engine refuses
        // the edit in words, and the edits themselves are left exactly as saved.
        juce::File audio = archived.getParentDirectory().getChildFile(juce::String(theTake(reopened).fileReference));
        REQUIRE(audio.existsAsFile());
        REQUIRE(audio.deleteFile());
        std::vector<AssetWarning> warnings;
        ProjectState orphaned = loadFromDisk(archived, &warnings);
        REQUIRE(warnings.size() == 1);
        CHECK_THAT(warnings[0].reason, ContainsSubstring("missing"));
        const auto& kept = theTake(orphaned).timingMap.anchors;
        REQUIRE(kept.size() == savedAnchors.size());
        for (size_t i = 0; i < kept.size(); ++i) {
            CHECK(kept[i].id == savedAnchors[i].id);
            CHECK(kept[i].sourceSeconds == savedAnchors[i].sourceSeconds);
            CHECK(kept[i].targetOffsetBeats == savedAnchors[i].targetOffsetBeats);
            CHECK(kept[i].pinned == savedAnchors[i].pinned);
        }
        // The archive was saved listening to Original (which plays no edit); choose Edited, the
        // version whose missing recording must be refused in words.
        UndoStack orphanStack;
        REQUIRE(orphanStack.executeCommand(std::make_unique<SetTimingListenCommand>("rgn_1", "", TimingListen::Edited), orphaned));
        auto engineOwner = TestFixtures::makeEngine();
        engineOwner->prepareToPlay(kSR, 512);
        engineOwner->syncProjectGlobalState(orphaned);
        syncEngineTracks(orphaned, *engineOwner);
        CHECK(engineOwner->getRegionTimingStatus("rgn_1") == StretchStatus::Failed);
        CHECK_THAT(engineOwner->getRegionTimingMessage("rgn_1"), ContainsSubstring("could not be loaded"));
        CHECK(engineOwner->getTimingRendersInFlight() == 0);
    }
    wav.deleteFile();
}

// ===========================================================================
// §4.2 -- sound
// ===========================================================================

TEST_CASE("F48 s4: a held tone through faster, slower and faster parts stays within the fixture's own seam limit", "[f48][sitting4]") {
    // THE SEAM LIMIT, taken from the fixture and fixed before measuring the edit:
    //  - LEVEL: no more than 1 dB above the SAME tone played unedited through the same engine.
    //    1 dB is about the smallest level change a listener notices on a steady tone.
    //  - CLICK: no step between neighbouring samples more than 1.5x the unedited render's
    //    largest step. A sine's largest step is set by its level and pitch; a discontinuity
    //    is a step the tone itself cannot make.
    // Before stage 4 a sped-up first part started at +4.6 dB with a 3.2x step (notes §2).
    const auto wav = caseFolder("seams").getChildFile("tone.wav");
    REQUIRE(writeWav(wav, heldTone(1, 4.0, 440.0, 0.2)));
    ProjectState project = openedProjectOverTake(wav, 8.0);
    const auto plain = renderBeats(project, 8.0);
    const float plainPeak = plain.getMagnitude(0, 0, plain.getNumSamples());
    const float plainStep = TestMeasure::maxSampleStep(plain, 0);
    REQUIRE(plainPeak > 0.2f); // the control is not silence

    UndoStack stack;
    // Anchors where the tone sounds at 1, 2 and 3 s (beats 2, 4, 6); then the first part plays
    // faster (beat 2 -> 1.5), the second therefore slower, and the third faster (beat 6 -> 5.5).
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorsInPlaceCommand>("rgn_1", "", std::vector<double>{1.0, 2.0, 3.0}), project));
    const auto& anchors = theTake(project).timingMap.anchors;
    REQUIRE(anchors.size() == 5);
    const std::string first = anchors[1].id, third = anchors[3].id;
    REQUIRE(stack.executeCommand(std::make_unique<MoveTimingAnchorCommand>("rgn_1", "", first, 1.5), project));
    REQUIRE(stack.executeCommand(std::make_unique<MoveTimingAnchorCommand>("rgn_1", "", third, 5.5), project));
    const auto edited = renderBeats(project, 8.0);
    // The edit was HEARD: the last anchor's part ends 0.5 beat earlier, so the tone stops at 3.75 s, not 4.
    CHECK_THAT(soundEndsAt(edited), WithinAbs(3.75, kOnsetTolerance));
    const float peak = edited.getMagnitude(0, 0, edited.getNumSamples());
    const float step = TestMeasure::maxSampleStep(edited, 0);
    int stepAt = 0;
    for (int i = 1; i < edited.getNumSamples(); ++i)
        if (std::abs(edited.getSample(0, i) - edited.getSample(0, i - 1)) >= step) { stepAt = i; break; }
    INFO("unedited peak " << plainPeak << " step " << plainStep << "; edited peak " << peak << " step " << step
         << " at " << stepAt / kSR << " s; samples there: " << edited.getSample(0, stepAt - 2) << " " << edited.getSample(0, stepAt - 1)
         << " " << edited.getSample(0, stepAt) << " " << edited.getSample(0, stepAt + 1));
    CHECK(peak <= plainPeak * std::pow(10.0f, 1.0f / 20.0f));
    CHECK(step <= 1.5f * plainStep);
    wav.deleteFile();
}

TEST_CASE("F48 s4: a stereo take keeps its channels together through a timing edit", "[f48][sitting4]") {
    const auto wav = caseFolder("stereo").getChildFile("stereo.wav");
    // Right a quarter cycle ahead of left, plus one identical click on both channels at 1.0 s (beat 2).
    // The tone is kept QUIET (0.02) and there is no bed: a louder tone under the click moves the
    // sample where the click first crosses the onset threshold by up to one 1 kHz cycle, and the
    // first run of this case measured exactly that -- 45 samples between channels -- not the render.
    auto take = heldTone(2, 2.0, 440.0, 0.02, juce::MathConstants<double>::halfPi);
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < static_cast<int>(0.030 * kSR); ++i)
            take.addSample(c, static_cast<int>(kSR) + i, static_cast<float>(0.8 * std::exp(-(i / kSR) * 120.0) * std::sin(kTwoPi * 1000.0 * i / kSR)));
    // The control: unedited, the two channels' clicks start on the same sample.
    {
        const auto wavPlain = caseFolder("stereo_plain").getChildFile("stereo.wav");
        REQUIRE(writeWav(wavPlain, take));
        ProjectState plain = openedProjectOverTake(wavPlain, 4.0);
        const auto song = renderBeats(plain, 4.0);
        REQUIRE(clickOnsets(song, 0).size() == 1);
        REQUIRE(clickOnsets(song, 1).size() == 1);
        CHECK(clickOnsets(song, 0)[0] == clickOnsets(song, 1)[0]);
        wavPlain.deleteFile();
    }
    REQUIRE(writeWav(wav, take));
    ProjectState project = openedProjectOverTake(wav, 4.0);
    UndoStack stack;
    std::string id;
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 1.0, 2.0), project, &id));
    REQUIRE(stack.executeCommand(std::make_unique<MoveTimingAnchorCommand>("rgn_1", "", id, 1.6), project));
    const auto song = renderBeats(project, 4.0);
    REQUIRE(song.getNumChannels() == 2);
    // The click lands on beat 1.6 (0.8 s)...
    const auto left = clickOnsets(song, 0);
    REQUIRE(left.size() == 1);
    CHECK_THAT(left[0], WithinAbs(0.8, kOnsetTolerance));
    // ...at the same moment in both channels. Measured by correlating the whole 40 ms around the
    // click between channels, not by where each first crosses a threshold: the stretcher softens a
    // click's attack, and on a softer slope the quiet tone underneath moved that crossing by 2
    // samples (first run) while the click itself had not moved. The best lag must be 0.
    const int around = static_cast<int>(left[0] * kSR) - 480;
    int bestLag = 99;
    double best = -1.0e9;
    for (int lag = -24; lag <= 24; ++lag) {
        double sum = 0.0;
        for (int i = 0; i < 1920; ++i) sum += song.getSample(0, around + i) * song.getSample(1, around + i + lag);
        if (sum > best) { best = sum; bestLag = lag; }
    }
    INFO("best right-vs-left lag around the click: " << bestLag << " samples");
    CHECK(bestLag == 0);
    // Away from the click, right stays a quarter cycle ahead of left, in the sped-up part.
    const int from = static_cast<int>(0.20 * kSR), to = static_cast<int>(0.70 * kSR);
    double d = phaseOf(song, 1, from, to, 440.0) - phaseOf(song, 0, from, to, 440.0);
    while (d > juce::MathConstants<double>::pi) d -= kTwoPi;
    while (d < -juce::MathConstants<double>::pi) d += kTwoPi;
    INFO("right minus left: " << d * 180.0 / juce::MathConstants<double>::pi << " degrees");
    CHECK_THAT(d * 180.0 / juce::MathConstants<double>::pi, WithinAbs(90.0, 2.0));
    wav.deleteFile();
}

TEST_CASE("F48 s4: a tempo change AFTER the edit moves the notes with the song's beats; one past 2x is refused by name", "[f48][sitting4]") {
    const auto wav = caseFolder("tempo_after").getChildFile("take.wav");
    REQUIRE(writeWav(wav, clicksOverBed(kLateSecond, 2.0)));
    ProjectState project = openedProjectOverTake(wav, 4.0);
    UndoStack stack;
    // The spec's edit: the other two pinned on beats 2 and 3 first (so nothing after the late
    // click moves with it), then the late second click onto beat 1.
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 1.00, 2.0, true), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 1.50, 3.0, true), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 0.55, 1.0), project));
    checkOnsets(clickOnsets(renderBeats(project, 4.0)), {0.00, 0.50, 1.00, 1.50});

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(kSR, 512);
    engine.syncProjectGlobalState(project);
    // The song slows to 90 BPM. Beats are now 60/90 s apart: 0, 0.6667, 1.3333, 2.0.
    REQUIRE(stack.executeCommand(std::make_unique<SetTempoCommand>(engine, 90.0), project));
    REQUIRE_THAT(theRegion(project).lengthBeats, WithinAbs(4.0, 1e-9));
    checkOnsets(clickOnsets(renderBeats(project, 4.0)), {0.00, 60.0 / 90.0, 120.0 / 90.0, 2.0});

    // At 50 BPM the first part (0.55 s of recording) would last 1.2 s: 2.18x. Refused, in words.
    REQUIRE(stack.executeCommand(std::make_unique<SetTempoCommand>(engine, 50.0), project));
    engine.syncProjectGlobalState(project);
    syncEngineTracks(project, engine);
    CHECK(engine.getRegionTimingStatus("rgn_1") == StretchStatus::Failed);
    CHECK_THAT(engine.getRegionTimingMessage("rgn_1"), ContainsSubstring("the supported range is 0.5x to 2x"));
    CHECK(engine.getTimingRendersInFlight() == 0);
    wav.deleteFile();
}

TEST_CASE("F48 s4: Undo while an edit is being prepared plays the earlier version at once and cancels the unwanted render", "[f48][sitting4]") {
    const auto wav = caseFolder("undo_preparing").getChildFile("take.wav");
    REQUIRE(writeWav(wav, clicksOverBed(kLateSecond, 2.0)));
    ProjectState project = openedProjectOverTake(wav, 4.0);
    UndoStack stack;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(kSR, 512);
    engine.syncProjectGlobalState(project);

    std::string id;
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 0.55, 1.0), project, &id));
    REQUIRE(syncEngineTracks(project, engine));
    REQUIRE(waitForTiming(engine, "rgn_1") == StretchStatus::Ready);
    const auto versionA = engine.getRegionPreparedBuffer("rgn_1");
    REQUIRE(versionA != nullptr);
    const std::string afterA = serializeProject(project, 0.0, false);

    {
        WorkerHold hold; // edit B's render is queued behind this and cannot start
        REQUIRE(stack.executeCommand(std::make_unique<MoveTimingAnchorCommand>("rgn_1", "", id, 1.1), project));
        REQUIRE(syncEngineTracks(project, engine));
        REQUIRE(engine.getRegionTimingStatus("rgn_1") == StretchStatus::Pending);
        REQUIRE(engine.getTimingRendersInFlight() == 1);
        CHECK(engine.getRegionPreparedBuffer("rgn_1") == versionA); // A plays meanwhile

        REQUIRE(stack.undo(project));
        REQUIRE(syncEngineTracks(project, engine));
        CHECK(serializeProject(project, 0.0, false) == afterA);
        CHECK(engine.getRegionTimingStatus("rgn_1") == StretchStatus::Ready);
        CHECK(engine.getRegionPreparedBuffer("rgn_1") == versionA);
        // Nobody wants B any more: its render is cancelled, not left to run to the end.
        CHECK(engine.getTimingRendersInFlight() == 0);

        // Reset while an edit is preparing: the take plays as recorded, and nothing is left running.
        REQUIRE(stack.executeCommand(std::make_unique<MoveTimingAnchorCommand>("rgn_1", "", id, 0.9), project));
        REQUIRE(syncEngineTracks(project, engine));
        REQUIRE(engine.getRegionTimingStatus("rgn_1") == StretchStatus::Pending);
        REQUIRE(stack.executeCommand(std::make_unique<ResetTimingCommand>("rgn_1", ""), project));
        REQUIRE(syncEngineTracks(project, engine));
        CHECK(engine.getTimingRendersInFlight() == 0);
        CHECK(engine.getRegionTimingStatus("rgn_1") == StretchStatus::None);
    }
    waitForNoTimingJobs();
    engine.installPreparedTimingRenders();
    // Nothing that finished late came back to play: B and C were cancelled, and the take is unedited.
    CHECK(engine.getRegionTimingStatus("rgn_1") == StretchStatus::None);
    CHECK_FALSE(theTake(project).timingMap.isActive());
    size_t cancelled = 0;
    for (const auto& job : JobQueue::getSharedJobQueue().listJobs())
        if (job.kind == "timing_render" && job.status == JobStatus::Cancelled) ++cancelled;
    CHECK(cancelled >= 2);
    wav.deleteFile();
}

TEST_CASE("F48 s4: while a FIRST edit is prepared the take plays exactly as recorded, not squeezed into the new length", "[f48][sitting4]") {
    const auto wav = caseFolder("first_edit_meanwhile").getChildFile("take.wav");
    REQUIRE(writeWav(wav, clicksOverBed(kLateSecond, 2.0)));
    ProjectState project = openedProjectOverTake(wav, 4.0);
    UndoStack stack;
    // Sowily's case: the part from beat 1 to 2 at half speed -- the region grows from 4 to 5 beats.
    REQUIRE(stack.executeCommand(std::make_unique<SetTimingPartSpeedCommand>("rgn_1", "", 1.0, 2.0, 0.5), project));
    REQUIRE_THAT(theRegion(project).lengthBeats, WithinAbs(5.0, 1e-9));
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(kSR, 512);
    engine.setBpm(kBpm);
    engine.syncProjectGlobalState(project);
    WorkerHold hold; // the render cannot start, so the edit is reliably still being prepared
    const double t0 = juce::Time::getMillisecondCounterHiRes();
    REQUIRE(syncEngineTracks(project, engine));
    const double syncMs = juce::Time::getMillisecondCounterHiRes() - t0;
    REQUIRE(engine.getRegionTimingStatus("rgn_1") == StretchStatus::Pending);
    CHECK(engine.getRegionPreparedBuffer("rgn_1") == nullptr);
    // Heard as recorded: 0.00 / 0.55 / 1.00 / 1.50 s. Squeezed into 5 beats (the defect) the
    // late click would sound at 0.6875 s and the last at 1.875 s.
    checkOnsets(clickOnsets(playLive(engine, 0.0, 120000)), kLateSecond);
    INFO("sync while preparing took " << syncMs << " ms");
    CHECK(syncMs < 100.0); // Rule 28: nothing a person waits on does 100 ms on the message thread
    wav.deleteFile();
}

TEST_CASE("F48 s4: seek and cycle play the prepared edit exactly where continuous playback does, with the callback clean", "[f48][sitting4]") {
    const auto wav = caseFolder("seek_cycle").getChildFile("take.wav");
    REQUIRE(writeWav(wav, clicksOverBed(kLateSecond, 2.0)));
    ProjectState project = openedProjectOverTake(wav, 4.0);
    UndoStack stack;
    // Pin the click at 1.00 s on beat 2 first, so moving the late one leaves everything after it.
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 1.00, 2.0, true), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 0.55, 1.0), project));
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(kSR, 512);
    engine.setBpm(kBpm);
    engine.syncProjectGlobalState(project);
    REQUIRE(syncEngineTracks(project, engine));
    REQUIRE(waitForTiming(engine, "rgn_1") == StretchStatus::Ready);

#if TOCCO_RT_VERIFY_AVAILABLE
    ToccoTest::RtCapture capture;
#endif
    const auto continuous = playLive(engine, 0.0, 96000); // beats 0-4
    // The live engine plays the EDIT: the late click is on beat 1.
    checkOnsets(clickOnsets(continuous), {0.00, 0.50, 1.00, 1.50});

    // Seek to beat 2 and play one beat: the same samples continuous playback made there.
    const auto seeked = playLive(engine, 2.0, 24000);
    CHECK(maxDifference(seeked, 0, continuous, 48000, 24000) < 1.0e-5f);

    // Cycle beats 1-3, three beats of time: two beats, then back to beat 1.
    engine.setCycleRegion(1.0, 3.0);
    engine.setCycleEnabled(true);
    const auto cycled = playLive(engine, 1.0, 72000);
    engine.setCycleEnabled(false);
    CHECK(maxDifference(cycled, 0, continuous, 24000, 48000) < 1.0e-5f);
    CHECK(maxDifference(cycled, 48000, continuous, 24000, 24000) < 1.0e-5f);
#if TOCCO_RT_VERIFY_AVAILABLE
    INFO(capture.describe());
    CHECK(capture.count() == 0);
#endif
    wav.deleteFile();
}

#if TOCCO_RT_VERIFY_AVAILABLE
TEST_CASE("F48 s4: the audio callback stays clean while a new edit is prepared and installed beside it", "[f48][sitting4][rt]") {
    const auto wav = caseFolder("rt_install").getChildFile("take.wav");
    REQUIRE(writeWav(wav, clicksOverBed(kLateSecond, 2.0)));
    ProjectState project = openedProjectOverTake(wav, 4.0);
    UndoStack stack;
    std::string id;
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 0.55, 1.0), project, &id));
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(kSR, 512);
    engine.syncProjectGlobalState(project);
    REQUIRE(syncEngineTracks(project, engine));
    REQUIRE(waitForTiming(engine, "rgn_1") == StretchStatus::Ready);
    const auto versionA = engine.getRegionPreparedBuffer("rgn_1");

    ToccoTest::RtCapture capture(/*allThreads=*/true);
    // The "message thread": a new edit, then install it the moment it is ready.
    REQUIRE(stack.executeCommand(std::make_unique<MoveTimingAnchorCommand>("rgn_1", "", id, 1.1), project));
    REQUIRE(syncEngineTracks(project, engine));
    auto installer = std::async(std::launch::async, [&] { return waitForTiming(engine, "rgn_1"); });
    // The audio thread plays through it, over and over, until the new version is in.
    int blocks = 0;
    const double deadline = juce::Time::getMillisecondCounterHiRes() + 60000.0;
    while (installer.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready
           && juce::Time::getMillisecondCounterHiRes() < deadline) {
        playLive(engine, 0.0, 4096);
        blocks += 8;
    }
    REQUIRE(installer.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    CHECK(installer.get() == StretchStatus::Ready);
    playLive(engine, 0.0, 4096);
    CHECK(engine.getRegionPreparedBuffer("rgn_1") != versionA);
    INFO("blocks played while preparing: " << blocks << "; " << capture.describe());
    CHECK(blocks > 0);
    CHECK(capture.count() == 0);
    wav.deleteFile();
}
#endif

// ===========================================================================
// Hidden instruments -- run by tag, figures go into the notes
// ===========================================================================

TEST_CASE("F48 s4 probe: the step when a new version replaces the old one mid-playback", "[.f48s4-probe]") {
    const auto wav = caseFolder("swap").getChildFile("tone.wav");
    // 437 Hz, not 440: every shift this probe makes (0.05 / 0.1 / 0.2 s) is a WHOLE number of
    // 440 Hz cycles, so a 440 Hz tone lines up across the swap by coincidence (first run).
    REQUIRE(writeWav(wav, heldTone(1, 4.0, 437.0, 0.2)));
    ProjectState project = openedProjectOverTake(wav, 8.0);
    UndoStack stack;
    std::string id;
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 1.0, 2.0), project, &id));
    REQUIRE(stack.executeCommand(std::make_unique<MoveTimingAnchorCommand>("rgn_1", "", id, 1.9), project));
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(kSR, 512);
    engine.syncProjectGlobalState(project);
    REQUIRE(syncEngineTracks(project, engine));
    REQUIRE(waitForTiming(engine, "rgn_1") == StretchStatus::Ready);
    const auto steady = playLive(engine, 4.0, 48000);
    std::printf("[F48 s4 probe] version A steady max step %.5f peak %.4f\n", TestMeasure::maxSampleStep(steady, 0), steady.getMagnitude(0, 0, 48000));
    for (double beat : {2.1, 1.7, 2.3}) {
        REQUIRE(stack.executeCommand(std::make_unique<MoveTimingAnchorCommand>("rgn_1", "", id, beat), project));
        REQUIRE(syncEngineTracks(project, engine));
        // Play beats 4.. while the new version is prepared, then install it and keep playing.
        engine.setPlayheadBeats(4.0);
        engine.setPlaying(true);
        juce::AudioBuffer<float> input(2, 512), block(2, 512);
        juce::MidiBuffer midi;
        input.clear();
        float worst = 0.0f, prev = 0.0f, boundaryStep = -1.0f;
        int swapAt = -1;
        bool installed = false;
        const auto before = engine.getRegionPreparedBuffer("rgn_1");
        std::printf("[F48 s4 probe] swap to beat %.1f: status after sync %d, in flight %zu\n", beat,
                    static_cast<int>(engine.getRegionTimingStatus("rgn_1")), engine.getTimingRendersInFlight());
        for (int n = 0; n < 400; ++n) {
            engine.installPreparedTimingRenders();
            const bool justSwapped = !installed && engine.getRegionPreparedBuffer("rgn_1") != before;
            if (justSwapped) { installed = true; swapAt = n; }
            block.clear();
            midi.clear();
            engine.processBlock(input, block, midi);
            if (justSwapped) boundaryStep = std::abs(block.getSample(0, 0) - prev);
            for (int i = 0; i < 512; ++i) { worst = std::max(worst, std::abs(block.getSample(0, i) - prev)); prev = block.getSample(0, i); }
            if (engine.getPlayheadBeats() > 7.5) break;
            juce::Thread::sleep(1);
        }
        engine.setPlaying(false);
        std::printf("[F48 s4 probe]   buffer replaced at block %d (%s); step across that block boundary %.5f; worst step %.5f; playhead %.3f\n",
                    swapAt, installed ? "yes" : "NO", boundaryStep, worst, engine.getPlayheadBeats());
    }
    wav.deleteFile();
}

TEST_CASE("F48 s4 workload: a 3-minute stereo take -- preparation time, peak memory, callback", "[.f48s4-workload]") {
    auto privateBytes = [] {
        PROCESS_MEMORY_COUNTERS_EX c{};
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&c), sizeof(c));
        return static_cast<double>(c.PrivateUsage) / (1024.0 * 1024.0);
    };
    const auto wav = caseFolder("workload").getChildFile("three_minutes.wav");
    {
        auto take = heldTone(2, 180.0, 330.0, 0.1, 0.3);
        std::vector<double> clicks;
        for (double t = 0.25; t < 180.0; t += 0.5) clicks.push_back(t);
        const auto bed = clicksOverBed(clicks, 180.0, 2);
        for (int c = 0; c < 2; ++c) take.addFrom(c, 0, bed, c, 0, take.getNumSamples());
        REQUIRE(writeWav(wav, take));
    }
    ProjectState project = openedProjectOverTake(wav, 360.0);
    UndoStack stack;
    std::vector<double> every10s;
    for (double t = 10.0; t < 180.0; t += 10.0) every10s.push_back(t);
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorsInPlaceCommand>("rgn_1", "", every10s), project));
    REQUIRE(stack.executeCommand(std::make_unique<SetTimingPartSpeedCommand>("rgn_1", "", 100.0, 140.0, 0.8), project));

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(kSR, 512);
    engine.syncProjectGlobalState(project);
    std::atomic<bool> sampling{true};
    std::atomic<double> peak{privateBytes()};
    const double baseline = peak.load();
    auto sampler = std::async(std::launch::async, [&] {
        while (sampling.load()) { peak.store(std::max(peak.load(), privateBytes())); juce::Thread::sleep(5); }
    });

    // Split the first sync's cost: the same song with NO timing edits first (reading the file is
    // all it does), then the edited song (the file is already read: fingerprint + queue).
    ProjectState unedited = openedProjectOverTake(wav, 360.0);
    const double tRead = juce::Time::getMillisecondCounterHiRes();
    REQUIRE(syncEngineTracks(unedited, engine));
    const double readMs = juce::Time::getMillisecondCounterHiRes() - tRead;
    const double t0 = juce::Time::getMillisecondCounterHiRes();
    REQUIRE(syncEngineTracks(project, engine)); // fingerprints the recording on THIS thread, queues the render
    const double syncMs = juce::Time::getMillisecondCounterHiRes() - t0;
    std::printf("[F48 s4 workload] unedited sync (reads the 3-minute file) %.1f ms; edited sync right after %.1f ms, status %d\n",
                readMs, syncMs, static_cast<int>(engine.getRegionTimingStatus("rgn_1")));
#if TOCCO_RT_VERIFY_AVAILABLE
    ToccoTest::RtCapture capture;
#endif
    int blocksWhilePreparing = 0;
    double worstBlockMs = 0.0;
    while (engine.getRegionTimingStatus("rgn_1") == StretchStatus::Pending) {
        engine.installPreparedTimingRenders();
        const double b0 = juce::Time::getMillisecondCounterHiRes();
        playLive(engine, 50.0, 512);
        worstBlockMs = std::max(worstBlockMs, juce::Time::getMillisecondCounterHiRes() - b0);
        ++blocksWhilePreparing;
        if (juce::Time::getMillisecondCounterHiRes() - t0 > 600000.0) FAIL("3-minute render did not finish in 10 minutes");
    }
    const double readyMs = juce::Time::getMillisecondCounterHiRes() - t0;
    std::printf("[F48 s4 workload] first edit ended the wait with status %d (Ready=%d) message '%s'\n",
                static_cast<int>(engine.getRegionTimingStatus("rgn_1")), static_cast<int>(StretchStatus::Ready),
                engine.getRegionTimingMessage("rgn_1").c_str());
    // A second edit: the recording is already read and hashed, so only the edit is prepared.
    REQUIRE(stack.executeCommand(std::make_unique<SetTimingPartSpeedCommand>("rgn_1", "", 200.0, 220.0, 1.05), project));
    const double t1 = juce::Time::getMillisecondCounterHiRes();
    REQUIRE(syncEngineTracks(project, engine));
    const double sync2Ms = juce::Time::getMillisecondCounterHiRes() - t1;
    CHECK(waitForTiming(engine, "rgn_1") == StretchStatus::Ready);
    const double ready2Ms = juce::Time::getMillisecondCounterHiRes() - t1;
    sampling.store(false);
    REQUIRE(sampler.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    std::printf("[F48 s4 workload] %s build. 180 s stereo 48 kHz take, %zu anchors.\n",
#ifdef NDEBUG
                "Release",
#else
                "Debug",
#endif
                theTake(project).timingMap.anchors.size());
    std::printf("[F48 s4 workload] first edit: sync on calling thread %.1f ms; ready after %.1f ms; %d callbacks played meanwhile, slowest %.2f ms\n",
                syncMs, readyMs, blocksWhilePreparing, worstBlockMs);
    std::printf("[F48 s4 workload] second edit: sync %.1f ms; ready after %.1f ms\n", sync2Ms, ready2Ms);
    std::printf("[F48 s4 workload] private memory: baseline %.1f MB, peak %.1f MB (+%.1f MB)\n", baseline, peak.load(), peak.load() - baseline);
#if TOCCO_RT_VERIFY_AVAILABLE
    std::printf("[F48 s4 workload] callback: %s\n", capture.describe().c_str());
    CHECK(capture.count() == 0);
#endif
    wav.deleteFile();
}
