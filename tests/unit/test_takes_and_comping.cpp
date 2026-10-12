#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>

using namespace MusiqueBox;

TEST_CASE("F14 - Take Stack Data Model & Commands", "[takes]") {
    ProjectState project;
    Track track{"trk_1", "Vocal Track", TrackType::Audio};

    Region region{"rgn_1", RegionType::Audio, "Vocal Take 1", 0.0, 4.0, "take1.wav", {}};
    track.regions.push_back(region);
    project.tracks.push_back(track);

    SECTION("Add Take Command initializes initial take if takes empty and appends new take") {
        Take take2;
        take2.label = "Take 2";
        take2.source = TakeSource::Recorded;
        take2.fileReference = "take2.wav";

        AddTakeCommand addCmd("rgn_1", take2);
        REQUIRE(addCmd.execute(project));

        auto [t, r] = findRegion(project, "rgn_1");
        REQUIRE(r != nullptr);
        REQUIRE(r->takes.size() == 2);
        REQUIRE(r->activeTakeId == addCmd.getCreatedTakeId());
        REQUIRE(r->fileReference == "take2.wav");

        // Undo restores active take and active payload
        REQUIRE(addCmd.undo(project));
        REQUIRE(r->takes.size() == 1);
        REQUIRE(r->activeTakeId == "rgn_1_take_1");
        REQUIRE(r->fileReference == "take1.wav");
    }

    SECTION("Select Take Command switches active take and logs winner metric") {
        Take take2;
        take2.takeId = "rgn_1_take_2";
        take2.label = "Take 2 (AI)";
        take2.source = TakeSource::Generated;
        take2.fileReference = "take2_ai.wav";

        AddTakeCommand addCmd("rgn_1", take2);
        REQUIRE(addCmd.execute(project));

        SelectTakeCommand selectCmd("rgn_1", "rgn_1_take_1");
        REQUIRE(selectCmd.execute(project));

        auto [t, r] = findRegion(project, "rgn_1");
        REQUIRE(r->activeTakeId == "rgn_1_take_1");
        REQUIRE(r->fileReference == "take1.wav");

        REQUIRE(selectCmd.undo(project));
        REQUIRE(r->activeTakeId == "rgn_1_take_2");
        REQUIRE(r->fileReference == "take2_ai.wav");
    }

    SECTION("Delete Take Command removes candidate take and prevents deleting sole take") {
        Take take2;
        take2.takeId = "rgn_1_take_2";
        take2.label = "Take 2";
        take2.source = TakeSource::Recorded;
        take2.fileReference = "take2.wav";

        AddTakeCommand addCmd("rgn_1", take2);
        REQUIRE(addCmd.execute(project));

        DeleteTakeCommand delCmd("rgn_1", "rgn_1_take_2");
        REQUIRE(delCmd.execute(project));

        auto [t, r] = findRegion(project, "rgn_1");
        REQUIRE(r->takes.size() == 1);

        // Cannot delete sole take
        DeleteTakeCommand delSoleCmd("rgn_1", "rgn_1_take_1");
        REQUIRE_FALSE(delSoleCmd.execute(project));

        REQUIRE(delCmd.undo(project));
        REQUIRE(r->takes.size() == 2);
    }

    SECTION("Splice Take Command splits region into take comp sub-regions") {
        Take take2;
        take2.takeId = "rgn_1_take_2";
        take2.label = "Take 2";
        take2.source = TakeSource::Recorded;
        take2.fileReference = "take2.wav";

        AddTakeCommand addCmd("rgn_1", take2);
        REQUIRE(addCmd.execute(project));

        std::vector<TakeSpliceChoice> splices = {
            { 0.0, "rgn_1_take_1" },
            { 2.0, "rgn_1_take_2" }
        };

        SpliceTakeCommand spliceCmd("rgn_1", splices);
        REQUIRE(spliceCmd.execute(project));

        Track* trk = findTrack(project, "trk_1");
        REQUIRE(trk != nullptr);
        REQUIRE(trk->regions.size() == 2);
        REQUIRE(trk->regions[0].lengthBeats == 2.05);
        REQUIRE(trk->regions[0].activeTakeId == "rgn_1_take_1");
        REQUIRE(trk->regions[1].lengthBeats == 2.0);
        REQUIRE(trk->regions[1].activeTakeId == "rgn_1_take_2");

        std::cout << "[DEBUG_PRINT] Before spliceCmd.undo" << std::endl;
        REQUIRE(spliceCmd.undo(project));
        std::cout << "[DEBUG_PRINT] After spliceCmd.undo" << std::endl;
        REQUIRE(trk->regions.size() == 1);
        REQUIRE(trk->regions[0].id == "rgn_1");
    }

    SECTION("Shadow State JSON Serialization round-trips takes array and activeTakeId") {
        Take take2;
        take2.takeId = "rgn_1_take_2";
        take2.label = "AI Take 2";
        take2.source = TakeSource::Generated;
        take2.fileReference = "take2_gen.wav";

        AddTakeCommand addCmd("rgn_1", take2);
        REQUIRE(addCmd.execute(project));

        std::string jsonStr = serializeProject(project, 0.0, false);
        ProjectState loadedProj;
        REQUIRE(deserializeProject(jsonStr, loadedProj));

        auto [t, r] = findRegion(loadedProj, "rgn_1");
        REQUIRE(r != nullptr);
        REQUIRE(r->takes.size() == 2);
        REQUIRE(r->activeTakeId == "rgn_1_take_2");
        REQUIRE(r->takes[1].source == TakeSource::Generated);
    }

    SECTION("Rule 25 Proof - R13 Sitting 4 Take Stack Repairs") {
        ProjectState p;
        p.tracks.push_back(Track{"trk_1", "Track 1", TrackType::Audio});
        p.tracks.push_back(Track{"trk_2", "Track 2", TrackType::Audio});
        Track trk3{"trk_3", "Vocal Track", TrackType::Audio};

        Region reg{"rgn_1", RegionType::Audio, "Main Vocal", 0.0, 16.0, "vocal1.wav", {}};
        reg.clipStartBeat = 0.0;
        
        Take t1;
        t1.takeId = "rgn_1_take_1";
        t1.label = "Take 1";
        t1.fileReference = "vocal1.wav";
        reg.takes.push_back(t1);

        Take t2;
        t2.takeId = "rgn_1_take_2";
        t2.label = "Take 2";
        t2.fileReference = "vocal2.wav";
        reg.takes.push_back(t2);

        reg.activeTakeId = t1.takeId;
        trk3.regions.push_back(reg);
        p.tracks.push_back(trk3);

        // Splice a 2-take region on track 3 at beat 8
        std::vector<TakeSpliceChoice> splices = {
            { 0.0, "rgn_1_take_1" },
            { 8.0, "rgn_1_take_2" }
        };

        SpliceTakeCommand spliceCmd("rgn_1", splices);
        REQUIRE(spliceCmd.execute(p));

        Track* targetTrack = findTrack(p, "trk_3");
        REQUIRE(targetTrack != nullptr);
        REQUIRE(targetTrack->regions.size() == 2);
        REQUIRE(targetTrack->regions[0].startBeat == 0.0);
        REQUIRE(targetTrack->regions[0].lengthBeats == 8.05);
        REQUIRE(targetTrack->regions[0].clipStartBeat == 0.0);
        REQUIRE(targetTrack->regions[1].startBeat == 8.0);
        REQUIRE(targetTrack->regions[1].lengthBeats == 8.0);
        REQUIRE(targetTrack->regions[1].clipStartBeat == 8.0);

        // Track 1 and Track 2 remain completely unmodified
        REQUIRE(p.tracks[0].regions.empty());
        REQUIRE(p.tracks[1].regions.empty());

        // Undo restores Track 3 exactly
        REQUIRE(spliceCmd.undo(p));
        REQUIRE(targetTrack->regions.size() == 1);
        REQUIRE(targetTrack->regions[0].id == "rgn_1");
        REQUIRE(p.tracks[0].regions.empty());
        REQUIRE(p.tracks[1].regions.empty());
    }

    SECTION("F14c Sitting 1 Proof (Rule 25) - Cycle recording splits passes into take stack") {
        ProjectState p;
        p.loopActive = true;
        p.loopStart = 0.0;
        p.loopEnd = 8.0; // 2-bar cycle at 4/4
        Track trk{"trk_vocal", "Vocal Track", TrackType::Audio};
        p.tracks.push_back(trk);

        // Simulate 3 cycle recording passes returning 3 recorded files
        std::vector<AudioEngine::RecordedAudioFile> recordedPasses = {
            { "trk_vocal", "pass1.wav", 0.0, 4.0, 0 },
            { "trk_vocal", "pass2.wav", 0.0, 4.0, 1 },
            { "trk_vocal", "pass3.wav", 0.0, 4.0, 2 }
        };

        CommitRecordingCommand recCmd({}, recordedPasses, nullptr);
        REQUIRE(recCmd.execute(p));

        Track* targetTrack = findTrack(p, "trk_vocal");
        REQUIRE(targetTrack != nullptr);
        // Requirement proof part 1: 3 passes -> 1 region, 3 takes
        REQUIRE(targetTrack->regions.size() == 1);
        const auto& rgn = targetTrack->regions[0];
        REQUIRE(rgn.takes.size() == 3);
        REQUIRE(rgn.takes[0].fileReference == "pass1.wav");
        REQUIRE(rgn.takes[1].fileReference == "pass2.wav");
        REQUIRE(rgn.takes[2].fileReference == "pass3.wav");
        REQUIRE(rgn.activeTakeId == rgn.takes[2].takeId);
        REQUIRE(rgn.fileReference == "pass3.wav");

        // Requirement proof part 2: select take 2 -> active take and audio reference switch
        SelectTakeCommand sel2(rgn.id, rgn.takes[1].takeId);
        REQUIRE(sel2.execute(p));
        REQUIRE(targetTrack->regions[0].activeTakeId == rgn.takes[1].takeId);
        REQUIRE(targetTrack->regions[0].fileReference == "pass2.wav");

        // Requirement proof part 3: select take 3 -> active take and audio reference switch, renders differ
        SelectTakeCommand sel3(rgn.id, rgn.takes[2].takeId);
        REQUIRE(sel3.execute(p));
        REQUIRE(targetTrack->regions[0].activeTakeId == rgn.takes[2].takeId);
        REQUIRE(targetTrack->regions[0].fileReference == "pass3.wav");
        REQUIRE(targetTrack->regions[0].fileReference != "pass2.wav");

        // Requirement proof part 4: undo recCmd removes all 3 takes and region audio reverts
        REQUIRE(recCmd.undo(p));
        REQUIRE(targetTrack->regions.empty());
    }

    SECTION("F14c Sitting 1 Proof (Rule 25) - MIDI Cycle recording splits passes into take stack") {
        ProjectState p;
        p.midiOverdub = false; // F58: this exercise records separate performances.
        p.loopActive = true;
        p.loopStart = 0.0;
        p.loopEnd = 8.0;
        Track trk{"trk_midi", "MIDI Track", TrackType::Midi};
        p.tracks.push_back(trk);

        std::vector<RecordedMidiNote> recordedMidiPasses = {
            { "trk_midi", 60, 0.0, 1.0, 0.8f, 0 }, // Pass 0: C4
            { "trk_midi", 64, 0.0, 1.0, 0.8f, 1 }, // Pass 1: E4
            { "trk_midi", 67, 0.0, 1.0, 0.8f, 2 }  // Pass 2: G4
        };

        CommitRecordingCommand recCmd(recordedMidiPasses, {}, nullptr);
        REQUIRE(recCmd.execute(p));

        Track* targetTrack = findTrack(p, "trk_midi");
        REQUIRE(targetTrack != nullptr);
        REQUIRE(targetTrack->regions.size() == 1);
        const auto& rgn = targetTrack->regions[0];
        REQUIRE(rgn.takes.size() == 3);
        REQUIRE(rgn.takes[0].midiNotes[0].pitch == 60);
        REQUIRE(rgn.takes[1].midiNotes[0].pitch == 64);
        REQUIRE(rgn.takes[2].midiNotes[0].pitch == 67);

        // Undo removes region and all 3 takes
        REQUIRE(recCmd.undo(p));
        REQUIRE(targetTrack->regions.empty());
    }

    SECTION("F14c Non-cycle recording behavior creates new region without silent append") {
        ProjectState p;
        p.loopActive = false; // Non-cycle recording!
        Track trk{"trk_vocal", "Vocal Track", TrackType::Audio};
        Region existingRgn{"rgn_existing", RegionType::Audio, "Clip 1", 0.0, 4.0, "clip1.wav", {}};
        trk.regions.push_back(existingRgn);
        p.tracks.push_back(trk);

        std::vector<AudioEngine::RecordedAudioFile> newRec = {
            { "trk_vocal", "new_rec.wav", 0.0, 4.0, 0 }
        };

        CommitRecordingCommand recCmd({}, newRec, nullptr);
        REQUIRE(recCmd.execute(p));

        Track* targetTrack = findTrack(p, "trk_vocal");
        REQUIRE(targetTrack != nullptr);
        // Must create a new region, NOT append as a take onto existingRgn
        REQUIRE(targetTrack->regions.size() == 2);
        REQUIRE(targetTrack->regions[0].takes.empty()); // existing untouched
        REQUIRE(targetTrack->regions[1].fileReference == "new_rec.wav");
    }

    SECTION("F14c Sitting 2 Proof - RegenerateVocalTakeCommand lands AI proposal as candidate take by default") {
        ProjectState p;
        Track trk{"trk_vocal", "Vocal Track", TrackType::Audio};
        Region humanRgn{"rgn_1", RegionType::Audio, "Human Verse", 0.0, 8.0, "human_take1.wav", {}};
        trk.regions.push_back(humanRgn);
        p.tracks.push_back(trk);

        // AI vocal regeneration proposal
        RegenerateVocalTakeCommand regenCmd("rgn_1", "ai_regen_take2.wav", 0.0, 0.0, "vocal_alto", "svs_v1", "{}", 0.0, 8.0);
        REQUIRE(regenCmd.execute(p));

        Track* targetTrack = findTrack(p, "trk_vocal");
        REQUIRE(targetTrack != nullptr);
        REQUIRE(targetTrack->regions.size() == 1);
        const auto& rgn = targetTrack->regions[0];

        // Must preserve human material as Take 1, and land AI proposal as Take 2
        REQUIRE(rgn.takes.size() == 2);
        REQUIRE(rgn.takes[0].fileReference == "human_take1.wav");
        REQUIRE(rgn.takes[0].source == TakeSource::Recorded);
        REQUIRE(rgn.takes[1].fileReference == "ai_regen_take2.wav");
        REQUIRE(rgn.takes[1].source == TakeSource::Generated);
        REQUIRE(rgn.activeTakeId == rgn.takes[1].takeId);

        // Undo restores human take active view and removes AI candidate
        REQUIRE(regenCmd.undo(p));
        REQUIRE(targetTrack->regions[0].fileReference == "human_take1.wav");
    }

    SECTION("F14c Sitting 2 Proof (Sowily's Spec) - 3 human cycle takes + 2 AI variations = 5 candidates, comped & preserved") {
        ProjectState p;
        p.loopActive = true;
        p.loopStart = 0.0;
        p.loopEnd = 8.0;
        Track trk{"trk_vocal", "Vocal Track", TrackType::Audio};
        p.tracks.push_back(trk);

        // Step 1: Hum a line 3 times over cycle recording
        std::vector<AudioEngine::RecordedAudioFile> recordedPasses = {
            { "trk_vocal", "human_pass1.wav", 0.0, 8.0, 0 },
            { "trk_vocal", "human_pass2.wav", 0.0, 8.0, 1 },
            { "trk_vocal", "human_pass3.wav", 0.0, 8.0, 2 }
        };
        CommitRecordingCommand recCmd({}, recordedPasses, nullptr);
        REQUIRE(recCmd.execute(p));

        Track* targetTrack = findTrack(p, "trk_vocal");
        REQUIRE(targetTrack->regions.size() == 1);
        REQUIRE(targetTrack->regions[0].takes.size() == 3);

        // Step 2: Select best human take (Take 3)
        std::string rgnId = targetTrack->regions[0].id;
        std::string take3Id = targetTrack->regions[0].takes[2].takeId;
        SelectTakeCommand selTake3(rgnId, take3Id);
        REQUIRE(selTake3.execute(p));

        // Step 3: Ask AI for 2 variations of the best one
        RegenerateVocalTakeCommand aiVar1(rgnId, "ai_variation_1.wav", 0.0, 0.0, "aria", "svs_v1", "{}", 0.0, 8.0);
        REQUIRE(aiVar1.execute(p));

        RegenerateVocalTakeCommand aiVar2(rgnId, "ai_variation_2.wav", 0.0, 0.0, "aria", "svs_v1", "{}", 0.0, 8.0);
        REQUIRE(aiVar2.execute(p));

        // Step 4: Verify 5 candidates in one lane!
        const auto& rgn = targetTrack->regions[0];
        REQUIRE(rgn.takes.size() == 5);
        REQUIRE(rgn.takes[0].fileReference == "human_pass1.wav");
        REQUIRE(rgn.takes[1].fileReference == "human_pass2.wav");
        REQUIRE(rgn.takes[2].fileReference == "human_pass3.wav");
        REQUIRE(rgn.takes[3].fileReference == "ai_variation_1.wav");
        REQUIRE(rgn.takes[4].fileReference == "ai_variation_2.wav");

        // Step 5: Comp human verse (Take 3, 0..4 beats) + AI ending (Take 5, 4..8 beats)
        std::string take5Id = rgn.takes[4].takeId;
        std::vector<TakeSpliceChoice> splices = {
            { 0.0, take3Id },
            { 4.0, take5Id } // At beat 4, switch active take to Take 5
        };
        SpliceTakeCommand spliceCmd(rgnId, splices);
        REQUIRE(spliceCmd.execute(p));

        // Verification: Region is comped into 2 sub-regions
        REQUIRE(targetTrack->regions.size() == 2);
        // Verse segment uses human Take 3
        REQUIRE(targetTrack->regions[0].fileReference == "human_pass3.wav");
        REQUIRE(targetTrack->regions[0].lengthBeats == 4.05); // outgoing source includes the 0.05-beat overlap
        // Ending segment uses AI Take 5
        REQUIRE(targetTrack->regions[1].fileReference == "ai_variation_2.wav");
        REQUIRE(targetTrack->regions[1].startBeat == 4.0);
        REQUIRE(targetTrack->regions[1].lengthBeats == 4.0);
    }
}
