#include "MessageDispatchProof.h"
#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <agent/GuestServiceClient.h>
#include <engine/JobQueue.h>
#include <ui/MainComponent.h>
#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("F10/F18 - Voice and Pitch Switches (Sitting 3)", "[r15][s3][voice][pitch]") {
    ProjectState project;
    
    // Create 2 tracks: track 1 (tenor), track 2 (soprano)
    Track t1;
    t1.id = "trk_tenor";
    t1.name = "Tenor Vocal";
    t1.type = TrackType::Audio;

    Track t2;
    t2.id = "trk_soprano";
    t2.name = "Soprano Vocal";
    t2.type = TrackType::Audio;

    project.tracks.push_back(t1);
    project.tracks.push_back(t2);

    GuestServiceClient client(project);
    std::vector<GuestVoice> voices = {
        { "fable-soprano-v1", "Fable Soprano", {"soprano"}, "CC0-1.0", "Fable Voice Lab", true, "" },
        { "tocco-tenor-v1", "Tocco Tenor", {"tenor"}, "CC-BY-4.0", "Tocco Corpus v1", true, "" }
    };
    client.setVoicesWithMetadata(voices);

    SECTION("1. Per-track voice picker & project default voice") {
        SetTrackVoiceCommand cmd1("trk_tenor", "tocco-tenor-v1");
        REQUIRE(cmd1.execute(project) == true);
        REQUIRE(project.tracks[0].voiceId == "tocco-tenor-v1");

        SetTrackVoiceCommand cmd2("trk_soprano", "fable-soprano-v1");
        REQUIRE(cmd2.execute(project) == true);
        REQUIRE(project.tracks[1].voiceId == "fable-soprano-v1");

        // Per-track voices differ
        REQUIRE(project.tracks[0].voiceId != project.tracks[1].voiceId);

        // Project default voice
        SetProjectDefaultVoiceCommand cmdDef("tocco-tenor-v1");
        REQUIRE(cmdDef.execute(project) == true);
        REQUIRE(project.defaultVoiceId == "tocco-tenor-v1");
    }

    SECTION("2. Audition voice job queue & caching") {
        juce::File cacheDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_voice_auditions");
        if (!cacheDir.exists()) cacheDir.createDirectory();

        std::string vId = "fable-soprano-v1";
        juce::File auditionFile = cacheDir.getChildFile(vId + "_audition.wav");
        auditionFile.deleteFile();

        auto& queue = JobQueue::getSharedJobQueue();
        std::string jobId = queue.enqueue("svs_audition", "Audition Voice: " + vId, 2, [auditionFile](std::function<bool()>, std::function<void(float)>, std::string&, std::string&) -> bool {
            juce::WavAudioFormat wavFormat;
            std::unique_ptr<juce::FileOutputStream> outStream(auditionFile.createOutputStream());
            if (outStream) {
                std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(outStream.release(), 44100.0, 1, 16, {}, 0));
                if (writer) {
                    juce::AudioBuffer<float> buf(1, 44100);
                    buf.clear();
                    writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
                }
            }
            return true;
        });

        Job snap;
        while (!queue.getJob(jobId, snap) || snap.status != JobStatus::Done) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        REQUIRE(auditionFile.existsAsFile() == true);
        REQUIRE(auditionFile.getSize() > 0);
    }

    // Sitting 3 unit test cases for voice picking, pitch switches, and non-destructive tuning
    SECTION("3. TuneTakeCommand lands non-destructive take via JobQueue") {
        Track track;
        track.id = "trk_vocal_tune";
        track.name = "Vocal Track";
        track.type = TrackType::Audio;

        Region rgn;
        rgn.id = "rgn_vocal_tune";
        rgn.name = "Vocal Take";
        rgn.type = RegionType::Audio;
        rgn.startBeat = 0.0;
        rgn.lengthBeats = 4.0;
        
        Take tOriginal;
        tOriginal.takeId = "rgn_vocal_tune_orig";
        tOriginal.label = "Raw Recording";
        tOriginal.source = TakeSource::Recorded;

        // Create sour audio file
        juce::File audioDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_tune_test");
        audioDir.createDirectory();
        juce::File origWav = audioDir.getChildFile("sour_take.wav");
        {
            juce::WavAudioFormat wavFormat;
            std::unique_ptr<juce::FileOutputStream> outStream(origWav.createOutputStream());
            if (outStream) {
                std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(outStream.release(), 44100.0, 1, 16, {}, 0));
                if (writer) {
                    juce::AudioBuffer<float> buf(1, 44100 * 2);
                    buf.clear();
                    float* p = buf.getWritePointer(0);
                    for (int i = 0; i < buf.getNumSamples(); ++i) {
                        p[i] = 0.5f * std::sin(2.0f * 3.14159f * 430.0f * i / 44100.0f); // 430 Hz (sour A4)
                    }
                    writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
                }
            }
        }

        tOriginal.fileReference = origWav.getFullPathName().toStdString();
        rgn.takes.push_back(tOriginal);
        rgn.activeTakeId = tOriginal.takeId;
        rgn.fileReference = tOriginal.fileReference;
        track.regions.push_back(rgn);
        project.tracks.push_back(track);

        // Execute TuneTakeCommand at 100% strength
        TuneTakeCommand tuneCmd("rgn_vocal_tune", "rgn_vocal_tune_orig", 100.0f);
        REQUIRE(tuneCmd.execute(project) == true);

        // Wait for async TuneTakeCommand job on JobQueue to complete and append take
        auto& queue = JobQueue::getSharedJobQueue();
        std::vector<Job> jobs = queue.listJobs();
        REQUIRE(!jobs.empty());
        std::string jobId = jobs.back().jobId;
        Job snap;
        while (!queue.getJob(jobId, snap) || snap.status == JobStatus::Queued || snap.status == JobStatus::Running) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        REQUIRE(snap.status == JobStatus::Done);

        Region* updatedRegion = findRegion(project, "rgn_vocal_tune").second;
        REQUIRE(updatedRegion != nullptr);

        int waitMs = 0;
        while (updatedRegion->takes.size() < 2 && waitMs < 2000) {
            pumpProofMessages(10);
            waitMs += 10;
        }

        REQUIRE(updatedRegion->takes.size() == 2);
        REQUIRE(updatedRegion->activeTakeId != "rgn_vocal_tune_orig");
        REQUIRE(updatedRegion->takes.back().source == TakeSource::Edited);

        // Undo restores original active take
        REQUIRE(tuneCmd.undo(project) == true);
        REQUIRE(updatedRegion->activeTakeId == "rgn_vocal_tune_orig");
    }

    SECTION("4. Take lanes toggling and take selection") {
        Region rgn;
        rgn.id = "rgn_takes_test";
        rgn.takesExpanded = false;

        Take tk1, tk2;
        tk1.takeId = "t1";
        tk2.takeId = "t2";
        rgn.takes.push_back(tk1);
        rgn.takes.push_back(tk2);
        rgn.activeTakeId = "t1";

        project.tracks[0].regions.push_back(rgn);

        ToggleTakeLanesCommand toggleCmd("rgn_takes_test");
        REQUIRE(toggleCmd.execute(project) == true);
        REQUIRE(project.tracks[0].regions.back().takesExpanded == true);

        SelectTakeCommand selectCmd("rgn_takes_test", "t2");
        REQUIRE(selectCmd.execute(project) == true);
        REQUIRE(project.tracks[0].regions.back().activeTakeId == "t2");
    }
}

// 2026-10-06, Sowily on his own take: "I cannot cancel tune take or get rid of the window."
// The dialog was opened modal WITHOUT being deleted on dismissal, unlike every sibling
// dialog in MainComponent. Apply ran once (the take WAS tuned, at the 80 still in the box)
// and the window stayed on screen, no longer modal -- so it looked like nothing happened,
// and from then on its buttons did nothing. This proves the window goes away.
TEST_CASE("Tune Take dialog goes away when its button is pressed", "[pitch][tune_dialog]") {
    ProjectState project;
    Track voice; voice.id = "trk_v"; voice.name = "Voice"; voice.type = TrackType::Audio;
    voice.regions.push_back(Region{"rgn_v", RegionType::Audio, "take", 0.0, 4.0, "", {}});
    project.tracks.push_back(voice);
    auto engine = TestFixtures::makeEngine();
    UndoStack stack(10);
    auto window = TestFixtures::makeMainComponent(project, *engine, stack);

    window->showTuneTakeDialog("rgn_v");
    juce::Component::SafePointer<juce::AlertWindow> dialog;
    for (int i = 0; i < juce::Component::getNumCurrentlyModalComponents(); ++i)
        if (auto* a = dynamic_cast<juce::AlertWindow*>(juce::Component::getCurrentlyModalComponent(i)))
            if (a->getName() == "Tune Take (True Pitch)") dialog = a;
    REQUIRE(dialog != nullptr);

    dialog->exitModalState(0);   // exactly what its Cancel button does
    const double deadline = juce::Time::getMillisecondCounterHiRes() + 500.0;
    while (dialog != nullptr && juce::Time::getMillisecondCounterHiRes() < deadline) pumpProofMessages(5);
    const bool gone = dialog == nullptr;
    if (!gone) delete dialog.getComponent();   // keep a failure from leaking into later cases
    CHECK(gone);
    CHECK_FALSE(stack.canUndo());           // Cancel tuned nothing
}

namespace {
/** Mean frequency of a mono sine by counting upward zero crossings over its middle half. */
double crossingHz(const juce::File& f) {
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatReader> r(wav.createReaderFor(new juce::FileInputStream(f), true));
    if (r == nullptr) return -1.0;
    juce::AudioBuffer<float> b(1, static_cast<int>(r->lengthInSamples));
    r->read(&b, 0, b.getNumSamples(), 0, true, false);
    const int from = b.getNumSamples() / 4, to = 3 * b.getNumSamples() / 4;
    int ups = 0;
    for (int i = from + 1; i < to; ++i) if (b.getSample(0, i - 1) < 0.0f && b.getSample(0, i) >= 0.0f) ++ups;
    return ups * r->sampleRate / (to - from);
}
int64_t lengthOf(const juce::File& f) {
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatReader> r(wav.createReaderFor(new juce::FileInputStream(f), true));
    return r ? r->lengthInSamples : -1;
}
}

// 2026-10-06, Sowily: "I can't really tell the difference to any percentage change I make."
// Measured on his song: every tuned take of his NEW recording held his FIRST recording.
// The tune job wrote "tuned_<region>_<take>.wav" through a FileOutputStream, which APPENDS
// to an existing file; region and take ids had been reused, so the name existed, the new
// result went on the end, and every reader played the old header's old audio.
TEST_CASE("Tune Take writes its own file even when its usual name is taken, and the result is tuned",
          "[pitch][tune_file]") {
    const juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                               .getChildFile("tocco_tune_name_" + juce::Uuid().toString());
    const juce::File recorded = dir.getChildFile("recorded_audio");
    recorded.createDirectory();
    auto writeSine = [](const juce::File& f, int frames, float hz) {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(new juce::FileOutputStream(f), 44100.0, 1, 16, {}, 0));
        juce::AudioBuffer<float> b(1, frames);
        for (int i = 0; i < frames; ++i) b.setSample(0, i, 0.5f * std::sin(2.0f * juce::MathConstants<float>::pi * hz * i / 44100.0f));
        w->writeFromAudioSampleBuffer(b, 0, frames);
    };
    const juce::File source = recorded.getChildFile("sour.wav");
    writeSine(source, 88200, 430.0f);                                  // 2 s, a sour A
    const juce::File stale = recorded.getChildFile("tuned_rgn_t_take_1.wav");
    writeSine(stale, 22050, 300.0f);                                   // 0.5 s left from an earlier song
    juce::MemoryBlock staleBytes; stale.loadFileAsData(staleBytes);

    ProjectState project;
    project.projectFilePath = dir.getChildFile("song.tocco").getFullPathName().toStdString();
    project.nextTakeId = 1;                                            // the id the stale file was named after
    Track track; track.id = "trk_t"; track.type = TrackType::Audio;
    Region rgn; rgn.id = "rgn_t"; rgn.type = RegionType::Audio; rgn.lengthBeats = 4.0;
    Take original; original.takeId = "orig"; original.fileReference = source.getFullPathName().toStdString();
    rgn.takes.push_back(original); rgn.activeTakeId = "orig"; rgn.fileReference = original.fileReference;
    track.regions.push_back(rgn); project.tracks.push_back(track);

    TuneTakeCommand tune("rgn_t", "orig", 100.0f);
    REQUIRE(tune.execute(project));
    auto& queue = JobQueue::getSharedJobQueue();
    const std::string jobId = queue.listJobs().back().jobId;
    Job snap;
    while (!queue.getJob(jobId, snap) || snap.status == JobStatus::Queued || snap.status == JobStatus::Running)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(snap.status == JobStatus::Done);
    Region* region = findRegion(project, "rgn_t").second;
    for (int waited = 0; region->takes.size() < 2 && waited < 2000; waited += 10) pumpProofMessages(10);
    REQUIRE(region->takes.size() == 2);

    const juce::File tuned = resolveAssetPath(region->takes.back().fileReference, project);
    CAPTURE(tuned.getFullPathName());
    CHECK(tuned != stale);                                             // a name of its own
    CHECK(lengthOf(tuned) == 88200);                                   // the NEW recording's length, not the stale 22050
    CHECK(std::abs(crossingHz(tuned) - 440.0) < std::abs(crossingHz(source) - 440.0));   // moved toward A440
    juce::MemoryBlock after; stale.loadFileAsData(after);
    CHECK(after == staleBytes);                                        // the earlier file is untouched
    dir.deleteRecursively();
}

namespace {
/** Runs one Tune Take to completion and returns the take it added. */
Take runTune(ProjectState& project, const std::string& regionId, const std::string& takeId, float pct,
             TuneFrom from = TuneFrom::Original) {
    // Counted BEFORE the tune: the take can land the moment the job finishes.
    const size_t want = findRegion(project, regionId).second->takes.size() + 1;
    TuneTakeCommand tune(regionId, takeId, pct, from);
    REQUIRE(tune.execute(project));
    auto& queue = JobQueue::getSharedJobQueue();
    const std::string jobId = tune.getCreatedJobId();
    Job snap;
    while (!queue.getJob(jobId, snap) || snap.status == JobStatus::Queued || snap.status == JobStatus::Running)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(snap.status == JobStatus::Done);
    Region* region = findRegion(project, regionId).second;
    for (int waited = 0; region->takes.size() < want && waited < 2000; waited += 10) pumpProofMessages(10);
    REQUIRE(region->takes.size() == want);
    return region->takes.back();
}
}

// Sowily's choice, 2026-10-06 ("1"): every Tune Take starts from the original recording,
// so a second Apply at another strength is a fresh, comparable try -- not a tune of a tune.
TEST_CASE("Tune Take starts from the original recording, so a second strength is a fresh try",
          "[pitch][tune_from_original]") {
    const juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                               .getChildFile("tocco_tune_orig_" + juce::Uuid().toString());
    dir.getChildFile("recorded_audio").createDirectory();
    const juce::File source = dir.getChildFile("recorded_audio").getChildFile("sour.wav");
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(new juce::FileOutputStream(source), 44100.0, 1, 16, {}, 0));
        juce::AudioBuffer<float> b(1, 88200);
        for (int i = 0; i < 88200; ++i) b.setSample(0, i, 0.5f * std::sin(2.0f * juce::MathConstants<float>::pi * 430.0f * i / 44100.0f));
        w->writeFromAudioSampleBuffer(b, 0, 88200);
    }
    ProjectState project;
    project.projectFilePath = dir.getChildFile("song.tocco").getFullPathName().toStdString();
    Track track; track.id = "trk_o"; track.type = TrackType::Audio;
    Region rgn; rgn.id = "rgn_o"; rgn.type = RegionType::Audio; rgn.lengthBeats = 4.0;
    Take original; original.takeId = "orig"; original.label = "Take 1"; original.fileReference = source.getFullPathName().toStdString();
    rgn.takes.push_back(original); rgn.activeTakeId = "orig"; rgn.fileReference = original.fileReference;
    track.regions.push_back(rgn); project.tracks.push_back(track);

    const Take full = runTune(project, "rgn_o", "", 100.0f);
    CHECK(full.tunedFromTakeId == "orig");
    CHECK(std::abs(crossingHz(resolveAssetPath(full.fileReference, project)) - 440.0) < 3.0);

    // The tuned take is now the one playing; Apply again at 50%.
    const Take half = runTune(project, "rgn_o", "", 50.0f);
    CHECK(half.tunedFromTakeId == "orig");                      // from the recording, not from `full`
    CHECK(half.label == "Take 1 (Tuned 50%)");                  // not "Take 1 (Tuned 100%) (Tuned 50%)"
    const double halfHz = crossingHz(resolveAssetPath(half.fileReference, project));
    CAPTURE(halfHz);
    CHECK(halfHz > 432.0);                                      // halfway from 430, not already at 440
    CHECK(halfHz < 438.0);

    // The Pitch Editor keeps tuning exactly the take it shows.
    const Take onTop = runTune(project, "rgn_o", half.takeId, 100.0f, TuneFrom::ThisTake);
    CHECK(onTop.tunedFromTakeId == half.takeId);
    dir.deleteRecursively();
}

TEST_CASE("Tunes saved before provenance existed are traced back by their label, and nothing else is guessed",
          "[pitch][tune_from_original]") {
    Region r;
    auto add = [&](const char* id, const char* label, TakeSource src) {
        Take t; t.takeId = id; t.label = label; t.source = src; r.takes.push_back(t); };
    add("take_a", "Take 1", TakeSource::Recorded);
    add("take_b", "Take 1 (Tuned 80%)", TakeSource::Edited);
    add("take_c", "Take 1 (Tuned 80%) (Tuned 55%)", TakeSource::Edited);
    add("take_d", "Chorus (Tuned 2) live", TakeSource::Recorded);   // a recording NAMED like a tune
    add("take_e", "Lost (Tuned 80%)", TakeSource::Edited);          // its original is gone
    CHECK(originalTakeOf(r, "take_c") == "take_a");             // Sowily's song today: a stacked tune
    CHECK(originalTakeOf(r, "take_b") == "take_a");
    CHECK(originalTakeOf(r, "take_a") == "take_a");
    CHECK(originalTakeOf(r, "take_d") == "take_d");             // a recording is never "traced"
    CHECK(originalTakeOf(r, "take_e") == "take_e");             // no match: itself, never a guess
}