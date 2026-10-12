/* ---------------------------------------------------------------------------
   F48 stage 1 -- a nondestructive timing map.

   WHAT THIS FILE PROVES. A person can move a late note onto the beat without the
   recording being edited: a take carries anchors ("this moment of the file sounds
   at this beat"), the rules refuse an impossible map by name before anything
   changes, undo gives back exactly what was there, a copy gets new anchor ids,
   the map survives save and reopen, the render lands the note where it was asked
   to, and a render of an edit that has since changed can never be the one heard.

   HOW. The spec's own fixture (F48 section 1): a 120 BPM take with clicks at
   0.00, 0.55, 1.00 and 1.50 seconds. Moving the second onto beat 1 must put it at
   0.50 s and leave the first and last alone. Every expected number below is worked
   out from that sentence -- beat 1 at 120 BPM is half a second, half a second at
   48 kHz is 24,000 samples -- never by calling the production converter (Rule 25).

   COST (Rule 28). No AudioEngine on the stack (TestFixtures::makeEngine). Writes
   four 2-second mono WAVs to the temp directory and deletes them; runs five
   offline renders of 2 s and four timing renders of 2 s through the shared
   JobQueue, each waited on with a 60 s deadline. Measured addition to the suite:
   see the notes (docs/superpowers/specs/notes/2026-09-12-f48-stage1-notes.md).
   --------------------------------------------------------------------------- */

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <state/TimingCommands.h>
#include <shadow/ShadowState.h>
#include <engine/AudioEngine.h>
#include <engine/TimingRenderer.h>
#include "TestFixtures.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

using namespace MusiqueBox;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::WithinAbs;

namespace {

constexpr double kSR = 48000.0;
constexpr double kBpm = 120.0;
constexpr double kTakeSeconds = 2.0;                 // four beats at 120 BPM
const std::vector<double> kClicks = {0.00, 0.55, 1.00, 1.50};
constexpr double kOnsetTolerance = 0.005;            // the spec's +-5 ms

/** A click the stretcher cannot blur past recognition: 30 ms of a 1 kHz tone
    that starts at full level and decays, then silence until the next one. */
juce::AudioBuffer<float> makeClickTake(const std::vector<double>& clicks) {
    juce::AudioBuffer<float> buf(1, static_cast<int>(kTakeSeconds * kSR));
    buf.clear();
    const int clickLen = static_cast<int>(0.030 * kSR);
    for (double at : clicks) {
        const int start = static_cast<int>(std::llround(at * kSR));
        for (int i = 0; i < clickLen && start + i < buf.getNumSamples(); ++i) {
            const double t = i / kSR;
            buf.setSample(0, start + i, static_cast<float>(0.8 * std::exp(-t * 120.0)
                                                            * std::sin(2.0 * juce::MathConstants<double>::pi * 1000.0 * t)));
        }
    }
    return buf;
}

bool writeWav(const juce::File& file, const juce::AudioBuffer<float>& buf) {
    file.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::FileOutputStream> out(file.createOutputStream());
    if (out == nullptr) return false;
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(out.release(), kSR, 1, 24, {}, 0));
    return writer != nullptr && writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
}

/** Where each click STARTS in a render: the first sample above a third of the
    render's own peak after at least 0.2 s below it. A third of the peak sits far
    above a phase vocoder's pre-echo, and the clicks are 0.45 s apart or more. */
std::vector<double> clickOnsets(const juce::AudioBuffer<float>& buf) {
    std::vector<double> onsets;
    const float peak = buf.getMagnitude(0, 0, buf.getNumSamples());
    if (peak <= 1.0e-6f) return onsets;
    const int quietNeeded = static_cast<int>(0.2 * kSR);
    int quiet = quietNeeded;
    for (int i = 0; i < buf.getNumSamples(); ++i) {
        if (std::abs(buf.getSample(0, i)) > peak / 3.0f) {
            if (quiet >= quietNeeded) onsets.push_back(i / kSR);
            quiet = 0;
        } else {
            ++quiet;
        }
    }
    return onsets;
}

juce::File caseFolder(const juce::String& name) {
    auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("ToccoTest_F48").getChildFile(name);
    dir.createDirectory();
    return dir;
}

/** One audio track, one region over the whole take, stamped at the take's tempo
    the way a recording is stamped. */
ProjectState projectOverTake(const juce::File& wav) {
    ProjectState project;
    project.bpm = kBpm;
    project.projectFilePath = wav.getParentDirectory().getChildFile("f48.tocco").getFullPathName().toStdString();
    Track track;
    track.id = "trk_1";
    track.name = "Guitar";
    track.type = TrackType::Audio;
    Region region;
    region.id = "rgn_1";
    region.type = RegionType::Audio;
    region.name = "Take";
    region.startBeat = 0.0;
    region.lengthBeats = 4.0;
    region.loopOriginalBpm = kBpm;
    region.fileReference = wav.getFullPathName().toStdString();
    track.regions.push_back(region);
    project.tracks.push_back(track);
    return project;
}

Region& theRegion(ProjectState& p) { return p.tracks[0].regions[0]; }
const TimingMap& theMap(ProjectState& p) { return theRegion(p).takes.at(0).timingMap; }

/** The spec's edit: the late second click onto beat 1, the other two pinned where they are. */
void applyTheSpecEdit(ProjectState& project, UndoStack& stack) {
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 0.55, 1.0), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 1.00, 2.0, true), project));
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 1.50, 3.0, true), project));
}

juce::AudioBuffer<float> renderSong(ProjectState& project) {
    RenderRangeToBufferCommand cmd(0.0, 4.0, static_cast<int>(kSR), "trk_1");
    REQUIRE(cmd.execute(project));
    return cmd.getBuffer();
}

/** Pump a live engine until a region's timing edit is playing or refused, with a
    wall-clock deadline that never resets (Rule 23). */
StretchStatus waitForTiming(AudioEngine& engine, const std::string& regionId) {
    const double deadline = juce::Time::getMillisecondCounterHiRes() + 60000.0;
    while (juce::Time::getMillisecondCounterHiRes() < deadline) {
        engine.installPreparedTimingRenders();
        const auto st = engine.getRegionTimingStatus(regionId);
        if (st == StretchStatus::Ready || st == StretchStatus::Failed) return st;
        juce::Thread::sleep(10);
    }
    FAIL("Timing render for " << regionId << " neither finished nor failed within 60 s; last message: "
         << engine.getRegionTimingMessage(regionId));
    return StretchStatus::None;
}

} // namespace

TEST_CASE("F48 s1: moving the late second click onto beat 1 puts it at 0.50 s and leaves the first and last alone", "[f48][sitting1]") {
    const auto wav = caseFolder("domain").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kClicks)));
    ProjectState project = projectOverTake(wav);
    UndoStack stack;

    // The control: unedited, the fixture reads back as written. Without this the
    // assertions below could pass on a detector that sees whatever it is told.
    const auto before = clickOnsets(renderSong(project));
    REQUIRE(before.size() == 4);
    REQUIRE_THAT(before[1], WithinAbs(0.55, kOnsetTolerance));

    applyTheSpecEdit(project, stack);
    const auto after = clickOnsets(renderSong(project));
    REQUIRE(after.size() == 4);
    // Beat 1 at 120 BPM is half a second; beats 2 and 3 are one and one-and-a-half.
    CHECK_THAT(after[0], WithinAbs(0.00, kOnsetTolerance));
    CHECK_THAT(after[1], WithinAbs(0.50, kOnsetTolerance));
    CHECK_THAT(after[2], WithinAbs(1.00, kOnsetTolerance));
    CHECK_THAT(after[3], WithinAbs(1.50, kOnsetTolerance));

    // Nondestructive: the file on disk is the file that was written.
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(wav));
    REQUIRE(reader != nullptr);
    CHECK(reader->lengthInSamples == static_cast<juce::int64>(kTakeSeconds * kSR));
    reader.reset();
    wav.deleteFile();
}

TEST_CASE("F48 s1: the plan puts a moment of the recording on the exact output sample its beat names", "[f48][sitting1]") {
    ProjectState project;
    project.bpm = kBpm;
    TimingMap map;
    map.anchors = {{"a", 0.00, 0.0, true}, {"b", 0.55, 1.0, false}, {"c", 1.00, 2.0, true}, {"d", 1.50, 3.0, true}, {"e", 2.00, 4.0, true}};
    const auto frame = timingFrameFor(0.0, 4.0, 0.0, kBpm, false, project.tempoMap, kBpm);
    REQUIRE(validateTimingMap(map, frame, project.tempoMap, kBpm).ok);

    // Where does source sample X land? Read straight off the plan's boundaries.
    auto outputSampleFor = [](const std::vector<TimingSegment>& plan, int64_t sourceSample) {
        for (const auto& s : plan) if (s.inStart == sourceSample) return s.outStart;
        return int64_t{-1};
    };
    const auto plan = buildTimingSegments(map, frame, project.tempoMap, kBpm, kSR);
    CHECK(outputSampleFor(plan, 26400) == 24000);   // 0.55 s of file -> beat 1 = 0.5 s
    CHECK(outputSampleFor(plan, 48000) == 48000);   // 1.00 s -> beat 2 = 1.0 s
    CHECK(outputSampleFor(plan, 72000) == 72000);   // 1.50 s -> beat 3 = 1.5 s

    // Across a tempo change: 120 BPM to beat 2, then 90. Beat 3 is one second plus
    // one beat at 90 (two thirds of a second): 1.6667 s = 80,000 samples.
    project.tempoMap.events = {{"te_1", 0.0, 120.0, TempoCurveType::Step}, {"te_2", 2.0, 90.0, TempoCurveType::Step}};
    map.anchors[3].sourceSeconds = 1.60; // keeps both neighbouring stretches inside 2x at the slower tempo
    const auto slow = timingFrameFor(0.0, 4.0, 0.0, kBpm, false, project.tempoMap, kBpm);
    REQUIRE(validateTimingMap(map, slow, project.tempoMap, kBpm).ok);
    const auto tempoPlan = buildTimingSegments(map, slow, project.tempoMap, kBpm, kSR);
    CHECK(outputSampleFor(tempoPlan, 76800) == 80000); // 1.60 s of file -> beat 3
}

TEST_CASE("F48 s1: every impossible anchor is refused by name and changes nothing", "[f48][sitting1]") {
    const auto wav = caseFolder("refusals").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kClicks)));
    ProjectState project = projectOverTake(wav);
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 0.55, 1.0), project));
    const std::string settled = serializeProject(project, 0.0, false);

    auto refusedWith = [&](std::unique_ptr<Command> cmd, const std::string& phrase) {
        INFO("expected refusal containing: " << phrase);
        auto* raw = cmd.get();
        CHECK_FALSE(raw->execute(project));
        CHECK_THAT(raw->getErrorMessage(), ContainsSubstring(phrase));
        CHECK(serializeProject(project, 0.0, false) == settled);
    };
    refusedWith(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 0.70, 0.8), "reversed or on top of each other");
    refusedWith(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 0.555, 1.1), "the smallest supported gap is 10 ms");
    refusedWith(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 0.30, 0.05), "the supported range is 0.5x to 2x");
    refusedWith(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 2.50, 3.5), "is not inside this region");
    refusedWith(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", std::nan(""), 1.5), "finite");
    const std::string startEdge = theMap(project).anchors.front().id;
    // Since stage 3 only the START is fixed (the end follows the audio before it: Sowily, 2026-09-13).
    refusedWith(std::make_unique<MoveTimingAnchorCommand>("rgn_1", "", startEdge, 0.5), "region's start");
    refusedWith(std::make_unique<RemoveTimingAnchorCommand>("rgn_1", "", startEdge), "cannot be removed");
    refusedWith(std::make_unique<MoveTimingAnchorCommand>("rgn_1", "", "anc_999", 1.5), "does not exist");
    refusedWith(std::make_unique<TrimRegionCommand>("rgn_1", 0.0, 3.0), "Reset its timing");
    refusedWith(std::make_unique<SplitRegionCommand>("rgn_1", 2.0), "Reset its timing");

    // A looping region shows no single performance, so it takes no timing map.
    ProjectState looping = projectOverTake(wav);
    theRegion(looping).loopEnabled = true;
    AddTimingAnchorCommand onLoop("rgn_1", "", 0.55, 1.0);
    CHECK_FALSE(onLoop.execute(looping));
    CHECK_THAT(onLoop.getErrorMessage(), ContainsSubstring("looping region"));
    CHECK(theRegion(looping).takes.empty());
    wav.deleteFile();
}

TEST_CASE("F48 s1: undo restores the exact anchors and take stack, and redo keeps the anchor's id", "[f48][sitting1]") {
    const auto wav = caseFolder("undo").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kClicks)));
    // Start from the project as it exists once OPENED: loading gives every region
    // its "Take 1", and UndoStack's snapshots are loads, so this is the only shape
    // an undo can ever return to.
    ProjectState fresh = projectOverTake(wav);
    ProjectState project;
    REQUIRE(deserializeProject(serializeProject(fresh, 0.0, false), project));
    project.projectFilePath = fresh.projectFilePath;
    UndoStack stack;
    REQUIRE(theRegion(project).takes.size() == 1);
    const std::string untouched = serializeProject(project, 0.0, false);

    std::string anchorId;
    REQUIRE(stack.executeCommand(std::make_unique<AddTimingAnchorCommand>("rgn_1", "", 0.55, 1.2), project, &anchorId));
    REQUIRE(anchorId.rfind("anc_", 0) == 0);
    const std::vector<TimingAnchor> afterAdd = theMap(project).anchors;
    REQUIRE(afterAdd.size() == 3);
    REQUIRE(stack.executeCommand(std::make_unique<MoveTimingAnchorCommand>("rgn_1", "", anchorId, 1.0), project));
    CHECK_THAT(theMap(project).anchors[1].targetOffsetBeats, WithinAbs(1.0, 1e-12));
    CHECK(theMap(project).revision == 2);

    REQUIRE(stack.undo(project));
    REQUIRE(theMap(project).anchors.size() == afterAdd.size());
    for (size_t i = 0; i < afterAdd.size(); ++i) {
        CHECK(theMap(project).anchors[i].id == afterAdd[i].id);
        CHECK(theMap(project).anchors[i].targetOffsetBeats == afterAdd[i].targetOffsetBeats);
        CHECK(theMap(project).anchors[i].sourceSeconds == afterAdd[i].sourceSeconds);
    }
    REQUIRE(stack.undo(project));
    CHECK(serializeProject(project, 0.0, false) == untouched); // every field, take stack and selection included
    CHECK_FALSE(theMap(project).isActive());

    REQUIRE(stack.redo(project));
    CHECK(theMap(project).anchors[1].id == anchorId);
    wav.deleteFile();
}

TEST_CASE("F48 s1: a duplicated region gets new anchor ids and keeps the same recording and positions", "[f48][sitting1]") {
    const auto wav = caseFolder("duplicate").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kClicks)));
    ProjectState project = projectOverTake(wav);
    UndoStack stack;
    applyTheSpecEdit(project, stack);
    REQUIRE(stack.executeCommand(std::make_unique<DuplicateRegionCommand>("rgn_1", "", 8.0), project));
    REQUIRE(project.tracks[0].regions.size() == 2);
    const Region& original = project.tracks[0].regions[0];
    const Region& copy = project.tracks[0].regions[1];
    const auto& a = original.takes[0].timingMap.anchors;
    const auto& b = copy.takes[0].timingMap.anchors;
    REQUIRE(a.size() == b.size());
    for (size_t i = 0; i < a.size(); ++i) {
        CHECK(a[i].id != b[i].id);
        CHECK(a[i].sourceSeconds == b[i].sourceSeconds);
        CHECK(a[i].targetOffsetBeats == b[i].targetOffsetBeats);
    }
    CHECK(copy.takes[0].fileReference == original.takes[0].fileReference);
    wav.deleteFile();
}

TEST_CASE("F48 s1: timing edits survive save and reopen, and the anchor counter is raised past the ids in the file", "[f48][sitting1]") {
    const auto wav = caseFolder("persist").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kClicks)));
    ProjectState project = projectOverTake(wav);
    UndoStack stack;
    applyTheSpecEdit(project, stack);
    const TimingMap saved = theMap(project);

    // A file whose counter was never written (or was hand-edited back to 1).
    auto parsed = juce::JSON::parse(juce::String(serializeProject(project, 0.0, false)));
    REQUIRE(parsed.getDynamicObject() != nullptr);
    parsed.getDynamicObject()->getProperty("project_metadata").getDynamicObject()->setProperty("next_timing_anchor_id", 1);
    ProjectState reopened;
    std::string error;
    REQUIRE(deserializeProject(juce::JSON::toString(parsed).toStdString(), reopened, &error));
    const TimingMap& loaded = reopened.tracks[0].regions[0].takes.at(0).timingMap;
    REQUIRE(loaded.anchors.size() == saved.anchors.size());
    for (size_t i = 0; i < saved.anchors.size(); ++i) {
        CHECK(loaded.anchors[i].id == saved.anchors[i].id);
        CHECK(loaded.anchors[i].sourceSeconds == saved.anchors[i].sourceSeconds);
        CHECK(loaded.anchors[i].targetOffsetBeats == saved.anchors[i].targetOffsetBeats);
        CHECK(loaded.anchors[i].pinned == saved.anchors[i].pinned);
    }
    CHECK(loaded.revision == saved.revision);
    CHECK(loaded.sourceLengthSamples == static_cast<int64_t>(kTakeSeconds * kSR));
    CHECK(reopened.nextTimingAnchorId > 5); // five anchors, anc_1..anc_5, were minted
    wav.deleteFile();
}

TEST_CASE("F48 s1: a take whose recording changed plays unedited and says why", "[f48][sitting1]") {
    const auto wav = caseFolder("changed").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kClicks)));
    ProjectState project = projectOverTake(wav);
    UndoStack stack;
    applyTheSpecEdit(project, stack);

    // The file is replaced by a different recording of a different length.
    juce::AudioBuffer<float> other = makeClickTake(kClicks);
    other.setSize(1, other.getNumSamples() - 4800, true);
    REQUIRE(writeWav(wav, other));

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(kSR, 512);
    engine.syncProjectGlobalState(project);
    REQUIRE(syncEngineTracks(project, engine));
    CHECK(engine.getRegionTimingStatus("rgn_1") == StretchStatus::Failed);
    CHECK_THAT(engine.getRegionTimingMessage("rgn_1"), ContainsSubstring("not the one its timing edits were made against"));
    // Nothing was queued: a refused edit is not rendered in the hope it works. (The
    // region may still hold an ordinary tempo-fit buffer -- the shorter file no
    // longer fills four beats -- which is the take playing unedited, as it says.)
    CHECK(engine.getTimingRendersInFlight() == 0);
    wav.deleteFile();
}

TEST_CASE("F48 s1: an edit is prepared off the message thread, the old version plays meanwhile, and a stale render never wins", "[f48][sitting1]") {
    const auto wav = caseFolder("job").getChildFile("take.wav");
    REQUIRE(writeWav(wav, makeClickTake(kClicks)));
    ProjectState project = projectOverTake(wav);
    UndoStack stack;
    applyTheSpecEdit(project, stack);

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(kSR, 512);
    engine.syncProjectGlobalState(project);

    // Syncing returns at once with the edit queued, not rendered on this thread.
    REQUIRE(syncEngineTracks(project, engine));
    CHECK(engine.getRegionTimingStatus("rgn_1") == StretchStatus::Pending);
    REQUIRE(waitForTiming(engine, "rgn_1") == StretchStatus::Ready);
    const auto versionA = engine.getRegionPreparedBuffer("rgn_1");
    REQUIRE(versionA != nullptr);

    // Edit B: the version A buffer keeps playing while B is prepared...
    const std::string anchorB = theMap(project).anchors[1].id;
    REQUIRE(stack.executeCommand(std::make_unique<MoveTimingAnchorCommand>("rgn_1", "", anchorB, 1.1), project));
    REQUIRE(syncEngineTracks(project, engine));
    CHECK(engine.getRegionTimingStatus("rgn_1") == StretchStatus::Pending);
    CHECK(engine.getRegionPreparedBuffer("rgn_1") == versionA);

    // ...and before B lands, edit C replaces it. Whatever order the renders finish
    // in, the region ends on C: B's render may be cached, but it is never played.
    REQUIRE(stack.executeCommand(std::make_unique<MoveTimingAnchorCommand>("rgn_1", "", anchorB, 0.9), project));
    REQUIRE(syncEngineTracks(project, engine));
    REQUIRE(waitForTiming(engine, "rgn_1") == StretchStatus::Ready);
    const double settle = juce::Time::getMillisecondCounterHiRes() + 60000.0;
    while (engine.getTimingRendersInFlight() > 0 && juce::Time::getMillisecondCounterHiRes() < settle) {
        engine.installPreparedTimingRenders();
        juce::Thread::sleep(10);
    }
    const auto playing = engine.getRegionPreparedBuffer("rgn_1");
    REQUIRE(playing != nullptr);
    CHECK(playing != versionA);

    // WHICH edit is playing is decided by rendering B and C directly from the same
    // decoded file the engine read, and asking which one the engine's buffer IS.
    // A comparison with no magnitude would pass a near-miss, so both distances are
    // stated: C must match to rounding, and B must be audibly elsewhere.
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(wav));
    REQUIRE(reader != nullptr);
    auto decoded = std::make_shared<juce::AudioBuffer<float>>(1, static_cast<int>(reader->lengthInSamples));
    reader->read(decoded.get(), 0, decoded->getNumSamples(), 0, true, true);
    reader.reset();
    auto renderEdit = [&](double secondClickBeat, std::shared_ptr<juce::AudioBuffer<float>>* keep = nullptr) {
        TimingMap map = theMap(project);
        map.anchors[1].targetOffsetBeats = secondClickBeat;
        TimingRenderRequest direct;
        direct.source = decoded;
        direct.fileRate = kSR;
        direct.segments = buildTimingSegments(map, timingFrameForRegion(theRegion(project), project), project.tempoMap, kBpm, kSR);
        auto result = renderTimingMap(direct);
        REQUIRE(result.buffer != nullptr);
        REQUIRE(result.buffer->getNumSamples() == playing->getNumSamples());
        float worst = 0.0f;
        for (int i = 0; i < playing->getNumSamples(); ++i)
            worst = std::max(worst, std::abs(playing->getSample(0, i) - result.buffer->getSample(0, i)));
        if (keep) *keep = result.buffer;
        return worst;
    };
    std::shared_ptr<juce::AudioBuffer<float>> firstC, secondC;
    const float distanceToC = renderEdit(0.9, &firstC);
    const float distanceToB = renderEdit(1.1);
    renderEdit(0.9, &secondC);
    float cAgainstItself = 0.0f;
    for (int i = 0; i < firstC->getNumSamples(); ++i)
        cAgainstItself = std::max(cAgainstItself, std::abs(firstC->getSample(0, i) - secondC->getSample(0, i)));
    INFO("distance to edit C " << distanceToC << ", to stale edit B " << distanceToB
         << ", edit C rendered twice differs from itself by " << cAgainstItself);
    // F52 archive acceptance exposed that a new random seed changed the song
    // after reopening. The fixed seed now makes regeneration exact, while edit
    // B must still be audibly elsewhere. This strengthens the older 0.01 bound.
    CHECK(cAgainstItself == 0.0f);
    CHECK(distanceToC == 0.0f);
    CHECK(distanceToB > 0.5f); // the second click sits 0.1 beat apart between B and C
    CHECK(distanceToB > 100.0f * distanceToC);
    wav.deleteFile();
}

TEST_CASE("F48 s1: cancelling a render leaves the take playable and unchanged", "[f48][sitting1]") {
    TimingRenderRequest request;
    request.source = std::make_shared<juce::AudioBuffer<float>>(makeClickTake(kClicks));
    request.fileRate = kSR;
    TimingMap map;
    map.anchors = {{"a", 0.0, 0.0, true}, {"b", 0.55, 1.0, false}, {"c", 2.0, 4.0, true}};
    ProjectState project;
    const auto frame = timingFrameFor(0.0, 4.0, 0.0, kBpm, false, project.tempoMap, kBpm);
    request.segments = buildTimingSegments(map, frame, project.tempoMap, kBpm, kSR);
    const auto result = renderTimingMap(request, [] { return true; });
    CHECK(result.buffer == nullptr);
    CHECK(result.cancelled);
    CHECK_THAT(result.error, ContainsSubstring("cancelled"));
}
