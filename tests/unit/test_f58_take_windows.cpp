/** F58 domain proofs. Opens three small WAVs; offline renders at 48 kHz.
 * No MainComponent or hardware. Engines are allocated by the render service.
 * Expected landmarks/windows are enumerated from the 120-BPM requirement:
 * A 0..4 -> source 0..4, B 4..8 -> source 6..10, C 8..12 -> source 12..16.
 * Fades overlap at 4..4.05 and 8..8.05. Expected total six seconds / 288000 frames.
 * Cost: bounded small buffers/files, targeted runtime measured in milestone notes.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <juce_cryptography/juce_cryptography.h>
#include <engine/TakeAudition.h>
#include <engine/AuditionFile.h>
#include <state/ProjectPersistence.h>
#include <state/PublishService.h>
#include <state/TakeImportCommand.h>
#include <state/TakeOwnership.h>
#include <agent/SongSwitch.h>
#include "TestFixtures.h"
#include <shadow/ShadowState.h>
#include <cmath>
#include <limits>

using namespace MusiqueBox;
using Catch::Approx;
namespace {
struct Takes {
    juce::File root{juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("f58-" + juce::Uuid().toString())};
    ProjectState song;
    std::vector<std::string> hashes;
    Takes() {
        REQUIRE(root.createDirectory());
        song.projectFilePath = root.getChildFile("song.tocco").getFullPathName().toStdString();
        Track track; track.id = "voice"; track.type = TrackType::Audio; track.pan = -1;
        Region region; region.id = "phrase"; region.type = RegionType::Audio; region.lengthBeats = 12; region.loopOriginalBpm = 120;
        for (int i = 0; i < 3; ++i) {
            auto file = root.getChildFile(juce::String::charToString(static_cast<juce::juce_wchar>('A' + i)) + ".wav");
            writeSource(file, i);
            Take take; take.takeId = std::string(1, static_cast<char>('A' + i)); take.label = take.takeId;
            take.fileReference = file.getFullPathName().toStdString(); take.sourceOffsetBeat = i * 2;
            take.capturedLengthBeats = 18 - i * 2; // nine seconds minus each retained source head
            region.takes.push_back(take); hashes.push_back(juce::SHA256(file).toHexString().toStdString());
        }
        region.activeTakeId = "A"; region.fileReference = region.takes[0].fileReference;
        track.regions.push_back(region); song.tracks.push_back(track);
    }
    ~Takes() { root.deleteRecursively(); }
    static void writeSource(const juce::File& file, int source) {
        juce::AudioBuffer<float> pcm(1, 432000);
        const int frequency = 160 + source * 80;
        for (int n = 0; n < pcm.getNumSamples(); ++n)
            pcm.setSample(0, n, 0.15f * std::sin(2 * juce::MathConstants<double>::pi * frequency * n / 48000));
        const int marker = source == 0 ? 24000 : (source == 1 ? 168000 : 312000);
        pcm.setSample(0, marker, 0.8f);
        juce::WavAudioFormat format;
        auto stream = file.createOutputStream(); REQUIRE(stream);
        std::unique_ptr<juce::AudioFormatWriter> writer(format.createWriterFor(stream.release(), 48000, 1, 24, {}, 0));
        REQUIRE(writer); REQUIRE(writer->writeFromAudioSampleBuffer(pcm, 0, pcm.getNumSamples()));
    }
    void sourcesUnchanged() const {
        const auto& takes = song.tracks[0].regions[0].takes;
        for (size_t i = 0; i < takes.size(); ++i)
            CHECK(juce::SHA256(resolveAssetPath(takes[i].fileReference, song)).toHexString().toStdString() == hashes[i]);
    }
};
OfflineRenderResult render(const ProjectState& song, double end = 12) {
    OfflineRenderParams params; params.endBeat = end; params.sampleRate = 48000; params.includeMasterChain = false;
    return OfflineRenderService::renderToBuffer(song, params);
}
void samePcm(const OfflineRenderResult& a, const OfflineRenderResult& b) {
    REQUIRE(a.success); REQUIRE(b.success); REQUIRE(a.numSamples == b.numSamples);
    double maximumDifference = 0;
    for (int c = 0; c < a.buffer.getNumChannels(); ++c)
        for (int n = 0; n < a.buffer.getNumSamples(); ++n)
            maximumDifference = std::max(maximumDifference, std::abs(double(a.buffer.getSample(c, n)) - b.buffer.getSample(c, n)));
    CHECK(maximumDifference < 1e-7);
}
}

TEST_CASE("F58: three selected sources land at independent sample landmarks and survive history", "[f58][f58audio]") {
    Takes fixture; UndoStack history;
    REQUIRE(history.executeCommand(std::make_unique<SpliceTakeCommand>("phrase",
        std::vector<TakeSpliceChoice>{{0,"A"},{4,"B"},{8,"C"}}, -1, 0.05, true), fixture.song));
    const auto& spans = fixture.song.tracks[0].regions;
    REQUIRE(spans.size() == 3);
    CHECK(spans[0].startBeat == 0); CHECK(spans[0].clipStartBeat == 0); CHECK(spans[0].lengthBeats == 4.05);
    CHECK(spans[1].startBeat == 4); CHECK(spans[1].clipStartBeat == 6); CHECK(spans[1].lengthBeats == Approx(4.05).margin(1e-12));
    CHECK(spans[2].startBeat == 8); CHECK(spans[2].clipStartBeat == 12); CHECK(spans[2].lengthBeats == 4);
    CHECK(spans[0].fadeOutBeats == 0.05); CHECK(spans[1].fadeInBeats == 0.05);
    CHECK(spans[1].fadeOutBeats == 0.05); CHECK(spans[2].fadeInBeats == 0.05);
    auto comp = render(fixture.song); REQUIRE(comp.success); REQUIRE(comp.numSamples == 288000);
    for (int landmark : {24000,120000,216000}) {
        CHECK(comp.buffer.getSample(0, landmark) > 0.7f);
        CHECK(std::abs(comp.buffer.getSample(0, landmark - 1)) < 0.2f);
    }
    // Wrong-source detection is independent of each region's stored filename.
    for (auto [frame, frequency] : std::vector<std::pair<int,int>>{{24205,160},{120205,240},{216205,320}})
        CHECK(comp.buffer.getSample(0, frame) == Approx(0.15 * std::sin(2 * juce::MathConstants<double>::pi * frequency * 205 / 48000)).margin(0.002));
    // At 120 BPM the overlap is exactly 1200 frames; this sample is 37 frames in.
    const double phase = 2 * juce::MathConstants<double>::pi * 37 / 48000;
    const double fadeAngle = juce::MathConstants<double>::pi * 0.5 * 37 / 1200;
    CHECK(comp.buffer.getSample(0, 96037) == Approx(0.15 * (std::sin(160 * phase) * std::cos(fadeAngle)
        + std::sin(240 * phase) * std::sin(fadeAngle))).margin(0.002));
    auto saved = saveProjectTransaction(fixture.song, fixture.root.getChildFile("as/song.tocco"), &history, nullptr);
    REQUIRE(saved.success);
    ProjectState reopened; REQUIRE(deserializeProject(fixture.root.getChildFile("as/song.tocco").loadFileAsString().toStdString(), reopened));
    reopened.projectFilePath = fixture.root.getChildFile("as/song.tocco").getFullPathName().toStdString();
    samePcm(comp, render(reopened));
    REQUIRE(history.undo(fixture.song)); CHECK(fixture.song.tracks[0].regions.size() == 1);
    REQUIRE(history.redo(fixture.song)); samePcm(comp, render(fixture.song));
    fixture.sourcesUnchanged();
}

TEST_CASE("F58: invalid comp choices refuse atomically by name", "[f58]") {
    Takes fixture;
    const auto before = serializeProject(fixture.song, 0, false);
    SECTION("wrong take") {
        SpliceTakeCommand command("phrase", {{0,"UNKNOWN"}}, -1, 0.05, true);
        REQUIRE_FALSE(command.execute(fixture.song)); CHECK(command.getErrorMessage().find("UNKNOWN") != std::string::npos);
    }
    SECTION("missing file") {
        fixture.root.getChildFile("B.wav").deleteFile();
        SpliceTakeCommand command("phrase", {{0,"B"}}, -1, 0.05, true);
        REQUIRE_FALSE(command.execute(fixture.song)); CHECK(command.getErrorMessage().find("B.wav") != std::string::npos);
    }
    SECTION("partial pass") {
        fixture.song.tracks[0].regions[0].takes[1].capturedLengthBeats = 3;
        const auto partial = serializeProject(fixture.song, 0, false);
        SpliceTakeCommand command("phrase", {{4,"B"}}, 8, 0.05, true);
        REQUIRE_FALSE(command.execute(fixture.song)); CHECK(command.getErrorMessage().find("partial pass") != std::string::npos);
        CHECK(serializeProject(fixture.song, 0, false) == partial); return;
    }
    SECTION("duplicate boundary") {
        SpliceTakeCommand command("phrase", {{4,"A"},{4,"B"}});
        REQUIRE_FALSE(command.execute(fixture.song)); CHECK(command.getErrorMessage().find("distinct") != std::string::npos);
    }
    SECTION("negative end is not the full-region sentinel") {
        SpliceTakeCommand command("phrase", {{0,"B"}}, -0.5, 0.05, true);
        REQUIRE_FALSE(command.execute(fixture.song)); CHECK(command.getErrorMessage().find("range") != std::string::npos);
    }
    SECTION("non-finite end") {
        SpliceTakeCommand command("phrase", {{0,"A"}}, -std::numeric_limits<double>::infinity());
        REQUIRE_FALSE(command.execute(fixture.song));
    }
    SECTION("non-finite split refuses before sorting") {
        SpliceTakeCommand command("phrase", {{0,"A"},{std::numeric_limits<double>::quiet_NaN(),"B"},{8,"C"}});
        REQUIRE_FALSE(command.execute(fixture.song)); CHECK(command.getErrorMessage().find("finite") != std::string::npos);
    }
    CHECK(serializeProject(fixture.song, 0, false) == before);
}

TEST_CASE("F58: selection rename deletion and source ownership each preserve Undo", "[f58]") {
    Takes fixture; UndoStack history;
    REQUIRE(history.executeCommand(std::make_unique<SelectTakeCommand>("phrase","B",true), fixture.song));
    CHECK(history.getUndoSize() == 1); CHECK(fixture.song.tracks[0].regions[0].clipStartBeat == 2);
    REQUIRE(history.undo(fixture.song)); CHECK(fixture.song.tracks[0].regions[0].activeTakeId == "A");
    REQUIRE(history.redo(fixture.song));
    REQUIRE(history.executeCommand(std::make_unique<RenameTakeCommand>("phrase","B","The good line"), fixture.song));
    CHECK(fixture.song.tracks[0].regions[0].takes[1].label == "The good line");
    REQUIRE(history.executeCommand(std::make_unique<DeleteTakeCommand>("phrase","B",true), fixture.song));
    CHECK(fixture.root.getChildFile("B.wav").existsAsFile());
    std::vector<std::string> protectedFiles; history.collectReferencedFiles(protectedFiles, fixture.song);
    CHECK(std::find(protectedFiles.begin(),protectedFiles.end(),fixture.root.getChildFile("B.wav").getFullPathName().toStdString()) != protectedFiles.end());
    REQUIRE(history.undo(fixture.song)); CHECK(fixture.song.tracks[0].regions[0].activeTakeId == "B");
    CHECK(fixture.song.tracks[0].regions[0].clipStartBeat == 2); fixture.sourcesUnchanged();
}

TEST_CASE("F58: MIDI comp clips crossing notes and chases the chosen controller and sustain", "[f58][f58midi]") {
    ProjectState song; Track track; track.id="keys";
    Region region; region.id="midi"; region.lengthBeats=12;
    Take a; a.takeId="A"; a.midiNotes={{"a",60,3,3,0.7f}}; a.controllerEvents={{"a_cc",0,0,1,10}};
    Take b; b.takeId="B"; b.midiNotes={{"b",64,3,6,0.8f}};
    b.controllerEvents={{"mod",1,0,1,75},{"pedal",2,0,64,127},{"pitch",5,1,0,0.5f}};
    Take c; c.takeId="C"; c.midiNotes={{"c",67,7,4,0.9f}}; c.controllerEvents={{"c_cc",0,0,1,30}};
    region.takes={a,b,c}; region.activeTakeId="A"; region.midiNotes=a.midiNotes; region.controllerEvents=a.controllerEvents;
    track.regions={region}; song.tracks={track}; UndoStack history;
    REQUIRE(history.executeCommand(std::make_unique<SpliceTakeCommand>("midi",std::vector<TakeSpliceChoice>{{0,"A"},{4,"B"},{8,"C"}}),song));
    const auto& spans=song.tracks[0].regions;
    CHECK(spans[0].midiNotes[0].lengthBeats==1);
    CHECK(spans[1].midiNotes[0].startBeat==0); CHECK(spans[1].midiNotes[0].lengthBeats==4);
    CHECK(spans[2].midiNotes[0].startBeat==0); CHECK(spans[2].midiNotes[0].lengthBeats==3);
    const auto& events=spans[1].controllerEvents;
    CHECK(std::any_of(events.begin(),events.end(),[](const auto& e){return e.num==1 && e.beat==0 && e.value==75;}));
    CHECK(std::any_of(events.begin(),events.end(),[](const auto& e){return e.num==64 && e.beat==0 && e.value==127;}));
    CHECK(std::any_of(events.begin(),events.end(),[](const auto& e){return e.type==1 && e.beat==1 && e.value==0.5f;}));
    CHECK(events.back().num==64); CHECK(events.back().beat==4); CHECK(events.back().value==0);
    const auto after=serializeProject(song,0,false); ProjectState opened; REQUIRE(deserializeProject(after,opened));
    CHECK(serializeProject(opened,0,false)==after);
    REQUIRE(history.undo(song)); REQUIRE(history.redo(song)); CHECK(serializeProject(song,0,false)==after);
}

TEST_CASE("F58: replace and overdub keep the original MIDI as a distinct take", "[f58][f58midi]") {
    ProjectState song; Track track; track.id="keys";
    Region region; region.id="midi"; region.lengthBeats=8; region.midiNotes={{"held",60,0,8,0.7f}};
    track.regions={region}; song.tracks={track}; song.loopActive=true; song.loopStart=2; song.loopEnd=6;
    SECTION("replace") { song.midiOverdub=false; }
    SECTION("overdub") { song.midiOverdub=true; }
    SECTION("replace punch") { song.midiOverdub=false; song.punchEnabled=true; song.punchInBeat=2; song.punchOutBeat=6; }
    SECTION("overdub punch") { song.midiOverdub=true; song.punchEnabled=true; song.punchInBeat=2; song.punchOutBeat=6; }
    const bool overdub=song.midiOverdub;
    CommitRecordingCommand record({{"keys",64,2,4,0.8f,0}},{});
    REQUIRE(record.execute(song));
    const auto& result=song.tracks[0].regions[0]; REQUIRE(result.takes.size()==2);
    CHECK(result.takes[0].midiNotes[0].lengthBeats==8);
    CHECK(result.midiNotes.size()==(overdub?2:3));
    if (!overdub) { CHECK(result.midiNotes[0].lengthBeats==2); CHECK(result.midiNotes[1].startBeat==6); }
    REQUIRE(record.undo(song)); CHECK(song.tracks[0].regions[0].midiNotes.size()==1);
    REQUIRE(record.execute(song)); CHECK(song.tracks[0].regions[0].takes.size()==2);
}

namespace {
/** Independently enumerate surviving notes around a silent-ended capture at beats 3..5. */
void checkOrdinaryReplace(const Region& region) {
    REQUIRE(region.midiNotes.size()==5);
    CHECK(region.midiNotes[0].pitch==48); CHECK(region.midiNotes[0].startBeat==0);
    CHECK(region.midiNotes[1].pitch==72); CHECK(region.midiNotes[1].startBeat==7);
    CHECK(region.midiNotes[2].pitch==60); CHECK(region.midiNotes[2].startBeat==0);
    CHECK(region.midiNotes[2].lengthBeats==3);
    CHECK(region.midiNotes[3].pitch==60); CHECK(region.midiNotes[3].startBeat==5);
    CHECK(region.midiNotes[3].lengthBeats==3);
    CHECK(region.midiNotes[4].pitch==64); CHECK(region.midiNotes[4].startBeat==3.5);
    CHECK(region.midiNotes[4].lengthBeats==0.5);
    REQUIRE(region.takes.size()==2); CHECK(region.takes[0].midiNotes.size()==4);
}
}

TEST_CASE("F58: ordinary MIDI Replace preserves outside notes across Stop seek Undo and reopen", "[f58][f58midi]") {
    ProjectState song; Track track; track.id="keys"; song.midiOverdub=false;
    Region region; region.id="midi"; region.lengthBeats=8;
    region.midiNotes={{"before",48,0,1,0.7f},{"inside",55,4,0.5,0.7f},
                      {"after",72,7,1,0.7f},{"held",60,0,8,0.7f}};
    track.regions={region}; song.tracks={track}; auto before=song;
    auto engine=TestFixtures::makeEngine(); engine->prepareToPlay(48000,128);
    engine->setRecordingTimeline(3,3); engine->setRecording(true); engine->setPlayheadBeats(5);
    TransportSeekCommand seek(*engine,99); REQUIRE(seek.execute(song));
    CHECK(engine->getRecordingEndBeat()==5); engine->setRecording(false);
    CommitRecordingCommand record({{"keys",64,3.5,0.5,0.8f,0}},{},engine.get());
    REQUIRE(record.execute(song)); checkOrdinaryReplace(song.tracks[0].regions[0]);
    const auto after=serializeProject(song,0,false);
    before.nextTakeId=song.nextTakeId; before.nextNoteId=song.nextNoteId;
    REQUIRE(record.undo(song)); CHECK(serializeProject(song,0,false)==serializeProject(before,0,false));
    REQUIRE(record.execute(song)); CHECK(serializeProject(song,0,false)==after);
    const auto file=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("f58-midi-replace",".tocco");
    auto saved=saveProjectTransaction(song,file,nullptr,nullptr); REQUIRE(saved.success);
    ProjectState opened; REQUIRE(deserializeProject(file.loadFileAsString().toStdString(),opened));
    checkOrdinaryReplace(opened.tracks[0].regions[0]);
    CHECK(opened.tracks[0].regions[0].takes[0].midiNotes.size()==4);
    REQUIRE(file.deleteFile());
}

TEST_CASE("F58: failed Save As keeps the previous valid comp and source files", "[f58]") {
    Takes fixture; UndoStack history;
    REQUIRE(history.executeCommand(std::make_unique<SpliceTakeCommand>("phrase",std::vector<TakeSpliceChoice>{{4,"B"}},8,0.05,true),fixture.song));
    const auto before=serializeProject(fixture.song,0,false);
    SaveProjectOptions fail; fail.copyFile=[](const auto&,const auto&,std::string& error){error="F58 injected mid-comp save failure";return false;};
    auto saved=saveProjectTransaction(fixture.song,fixture.root.getChildFile("failed/song.tocco"),&history,nullptr,&fail);
    REQUIRE_FALSE(saved.success); CHECK(saved.error.find("F58 injected")!=std::string::npos);
    CHECK(serializeProject(fixture.song,0,false)==before); fixture.sourcesUnchanged();
}

TEST_CASE("F58: a partial pass plays its recorded extent and cannot replace a longer comp", "[f58]") {
    Takes fixture;
    fixture.song.tracks[0].regions[0].takes[1].capturedLengthBeats = 3;
    SelectTakeCommand select("phrase", "B", true);
    REQUIRE(select.execute(fixture.song));
    CHECK(fixture.song.tracks[0].regions[0].lengthBeats == 3);
    CHECK(fixture.song.tracks[0].regions[0].clipStartBeat == 2);
    REQUIRE(select.undo(fixture.song));
    SpliceTakeCommand comp("phrase", {{0,"A"}}, 4, 0, true);
    REQUIRE(comp.execute(fixture.song));
    const auto before = serializeProject(fixture.song, 0, false);
    SelectTakeCommand tooShort("phrase_comp_1", "B", true);
    REQUIRE_FALSE(tooShort.execute(fixture.song));
    CHECK(tooShort.getErrorMessage().find("B") != std::string::npos);
    CHECK(serializeProject(fixture.song, 0, false) == before);
}

TEST_CASE("F58: a tempo change retains take clocks and musical marker beats", "[f58][f58audio]") {
    Takes fixture;
    fixture.song.tempoMap.events = {{"opening",0,120,TempoCurveType::Step},{"slower",4,60,TempoCurveType::Step}};
    SpliceTakeCommand comp("phrase", {{0,"A"},{4,"B"},{8,"C"}}, -1, 0.05, true);
    REQUIRE(comp.execute(fixture.song));
    // Four beats at 120 BPM take two seconds; eight at 60 BPM take eight more.
    const auto audio=render(fixture.song); REQUIRE(audio.success); CHECK(audio.numSamples==480000);
    // Marks remain at beats 1, 5 and 9: 0.5, 3 and 7 seconds respectively.
    // Tempo-fit enters the phase vocoder: marker polarity need not survive.
    // Keep the exact independently enumerated frames and the 0.7 amplitude floor.
    for (int frame : {24000,144000,336000}) {
        CAPTURE(frame);
        CHECK(std::abs(audio.buffer.getSample(0,frame))>0.7f);
    }
    for (const auto& span : fixture.song.tracks[0].regions) CHECK(span.loopOriginalBpm==120);
    fixture.sourcesUnchanged();
}

TEST_CASE("F58: sparse MIDI cycle passes remain anchored at the cycle start", "[f58][f58midi]") {
    ProjectState song; Track track; track.id="keys"; song.tracks={track};
    song.loopActive=true; song.loopStart=4; song.loopEnd=12; song.midiOverdub=false;
    CommitRecordingCommand record({{"keys",60,7,1,0.8f,0},{"keys",64,5,2,0.7f,1}},{});
    REQUIRE(record.execute(song));
    const auto& region=song.tracks[0].regions[0];
    CHECK(region.startBeat==4); CHECK(region.lengthBeats==8); REQUIRE(region.takes.size()==2);
    CHECK(region.takes[0].midiNotes[0].startBeat==3);
    CHECK(region.takes[1].midiNotes[0].startBeat==1);
    REQUIRE(record.undo(song)); CHECK(song.tracks[0].regions.empty());
}

TEST_CASE("F58: take audition is audible despite mix mute and solo without changing the song", "[f58][f58audio]") {
    Takes fixture;
    fixture.song.tracks[0].isMuted=true; fixture.song.tracks[0].volumeDb=-60;
    Track other; other.id="other"; other.isSoloed=true; fixture.song.tracks.push_back(other);
    SECTION("current window") {}
    SECTION("trimmed listening window") {
        fixture.song.tracks[0].regions[0].lengthBeats=2;
        fixture.song.tracks[0].regions[0].clipStartBeat=4;
    }
    const auto listeningLength=fixture.song.tracks[0].regions[0].lengthBeats;
    const auto before=serializeProject(fixture.song,0,false);
    auto copy=fixture.song;
    OfflineRenderParams params; params.sampleRate=48000; std::string error;
    REQUIRE(prepareTakeAudition(copy,"phrase","B",params,error));
    REQUIRE(copy.tracks.size()==1); CHECK(params.renderTargetPreFader);
    CHECK(params.endBeat-params.startBeat==listeningLength);
    const auto audio=OfflineRenderService::renderToBuffer(copy,params);
    REQUIRE(audio.success); CHECK(audio.peakMagnitude>0.2f);
    CHECK(audio.numSamples==static_cast<int64_t>(listeningLength*24000)); // half-second beats at 48 kHz
    CHECK(serializeProject(fixture.song,0,false)==before);
    CHECK(fixture.song.tracks[0].regions[0].activeTakeId=="A");
    fixture.sourcesUnchanged();
}

TEST_CASE("F58: bounded phrase retains outside samples and trimming does not compress its source", "[f58][f58audio]") {
    Takes fixture;
    const auto original = render(fixture.song); REQUIRE(original.success);
    SpliceTakeCommand splice("phrase", {{4,"B"}}, 8, 0.05, true);
    REQUIRE(splice.execute(fixture.song));
    const auto comp = render(fixture.song); REQUIRE(comp.success);
    double outsideDifference = 0;
    for (int n = 0; n < 288000; ++n) if (n < 96000 || n >= 192000)
        outsideDifference = std::max(outsideDifference, std::abs(double(comp.buffer.getSample(0,n))-original.buffer.getSample(0,n)));
    CHECK(outsideDifference < 1e-7);
    CHECK(comp.buffer.getSample(0,120000)>0.7f); // B's beat-7 marker lands at timeline beat 5
    const auto childId = fixture.song.tracks[0].regions[1].id;
    TrimRegionCommand trim(childId,5,7); REQUIRE(trim.execute(fixture.song));
    CHECK(fixture.song.tracks[0].regions[1].clipStartBeat==7);
    CHECK(fixture.song.tracks[0].regions[1].lengthBeats==2);
    const auto trimmed=render(fixture.song); REQUIRE(trimmed.success);
    CHECK(trimmed.buffer.getSample(0,120000)>0.7f); // same beat-7 marker; no whole-file squeeze
    CHECK(trimmed.buffer.getSample(0,120205)==Approx(comp.buffer.getSample(0,120205)).margin(1e-7));
    REQUIRE(trim.undo(fixture.song)); samePcm(comp,render(fixture.song)); fixture.sourcesUnchanged();
}

TEST_CASE("F58: MIDI comp trim keeps crossing notes and source controller state", "[f58][f58midi]") {
    ProjectState song; Track track; track.id="keys";
    Region r; r.id="r"; r.lengthBeats=12;
    Take a; a.takeId="A"; a.midiNotes={{"held",60,0,12,0.8f}};
    a.controllerEvents={{"bend",0,1,0,0.25f},{"pedal",2,0,64,127}};
    r.takes={a}; r.activeTakeId="A"; r.midiNotes=a.midiNotes; r.controllerEvents=a.controllerEvents;
    track.regions={r}; song.tracks={track};
    SpliceTakeCommand splice("r",{{4,"A"}},8); REQUIRE(splice.execute(song));
    const auto id=song.tracks[0].regions[1].id;
    TrimRegionCommand trim(id,5,7); REQUIRE(trim.execute(song));
    const auto& child=song.tracks[0].regions[1];
    CHECK(child.clipStartBeat==5); CHECK(child.midiNotes[0].startBeat==0); CHECK(child.midiNotes[0].lengthBeats==2);
    CHECK(std::any_of(child.controllerEvents.begin(),child.controllerEvents.end(),[](const auto& e){return e.type==1 && e.beat==0 && e.value==0.25f;}));
    CHECK(std::any_of(child.controllerEvents.begin(),child.controllerEvents.end(),[](const auto& e){return e.num==64 && e.beat==0 && e.value==127;}));
    REQUIRE(trim.undo(song)); CHECK(song.tracks[0].regions[1].midiNotes[0].lengthBeats==4);
}

TEST_CASE("F58: importing a region as a take preserves donors and source clocks", "[f58]") {
    Takes fixture;
    Region donor=fixture.song.tracks[0].regions[0]; donor.id="donor"; donor.name="Another performance";
    donor.fileReference=donor.takes[1].fileReference; donor.clipStartBeat=2; donor.loopOriginalBpm=90;
    fixture.song.tracks[0].regions.push_back(donor);
    AddRegionAsTakeCommand add("phrase","donor"); REQUIRE(add.execute(fixture.song));
    CHECK(fixture.song.tracks[0].regions.size()==2);
    CHECK(fixture.song.tracks[0].regions[0].loopOriginalBpm==90);
    CHECK(fixture.song.tracks[0].regions[0].clipStartBeat==2);
    SelectTakeCommand select("phrase","A",true); REQUIRE(select.execute(fixture.song));
    CHECK(fixture.song.tracks[0].regions[0].loopOriginalBpm==120);
    CHECK(fixture.song.tracks[0].regions[0].clipStartBeat==0);
    REQUIRE(select.undo(fixture.song)); REQUIRE(add.undo(fixture.song));
    CHECK(fixture.song.tracks[0].regions[0].takes.size()==3);
}

TEST_CASE("F58: a bounded comp refuses a missing retained original, but can replace it wholly", "[f58][f58fault]") {
    Takes fixture;
    REQUIRE(fixture.root.getChildFile("A.wav").deleteFile());
    const auto before=serializeProject(fixture.song,0,false);
    SECTION("retained prefix") {
        SpliceTakeCommand command("phrase",{{4,"B"}},12,0.05,true);
        REQUIRE_FALSE(command.execute(fixture.song));
        CHECK(command.getErrorMessage().find("A.wav")!=std::string::npos);
        CHECK(serializeProject(fixture.song,0,false)==before);
    }
    SECTION("retained suffix") {
        SpliceTakeCommand command("phrase",{{0,"B"}},4,0.05,true);
        REQUIRE_FALSE(command.execute(fixture.song));
        CHECK(command.getErrorMessage().find("A.wav")!=std::string::npos);
        CHECK(serializeProject(fixture.song,0,false)==before);
    }
    SECTION("whole valid replacement") {
        SpliceTakeCommand command("phrase",{{0,"B"}},12,0.05,true);
        REQUIRE(command.execute(fixture.song));
        REQUIRE(render(fixture.song).success);
    }
}

TEST_CASE("F58: a shorter imported take does not shorten its retained original", "[f58][f58audio]") {
    Takes fixture;
    auto& original=fixture.song.tracks[0].regions[0];
    original.takes.clear(); original.activeTakeId.clear();
    Region donor=original; donor.id="short"; donor.lengthBeats=3; donor.clipStartBeat=2;
    donor.fileReference=fixture.root.getChildFile("B.wav").getFullPathName().toStdString();
    fixture.song.tracks[0].regions.push_back(donor);
    AddRegionAsTakeCommand add("phrase","short"); REQUIRE(add.execute(fixture.song));
    const auto& added=fixture.song.tracks[0].regions[0];
    REQUIRE(added.takes.size()==2); CHECK(added.lengthBeats==3);
    const auto originalId=added.takes[0].takeId;
    SelectTakeCommand select("phrase",originalId,true); REQUIRE(select.execute(fixture.song));
    CHECK(fixture.song.tracks[0].regions[0].lengthBeats==12);
    CHECK(fixture.song.tracks[0].regions[0].clipStartBeat==0);
    fixture.sourcesUnchanged();
}

TEST_CASE("F58: a trimmed legacy MIDI window keeps its local original notes", "[f58][f58midi]") {
    ProjectState song; Track track; track.id="keys";
    Region original; original.id="old"; original.startBeat=5; original.clipStartBeat=5; original.lengthBeats=2;
    original.midiNotes={{"held",60,0,2,0.8f}};
    original.controllerEvents={{"bend",0,1,0,0.25f}};
    Region donor; donor.id="short"; donor.startBeat=10; donor.lengthBeats=1;
    donor.midiNotes={{"short_note",64,0,1,0.7f}};
    track.regions={original,donor}; song.tracks={track};
    AddRegionAsTakeCommand add("old","short"); REQUIRE(add.execute(song));
    const auto id=song.tracks[0].regions[0].takes[0].takeId;
    SelectTakeCommand select("old",id); REQUIRE(select.execute(song));
    const auto& restored=song.tracks[0].regions[0];
    CHECK(restored.startBeat==5); CHECK(restored.lengthBeats==2); CHECK(restored.clipStartBeat==0);
    REQUIRE(restored.midiNotes.size()==1); CHECK(restored.midiNotes[0].pitch==60);
    CHECK(restored.midiNotes[0].startBeat==0); CHECK(restored.midiNotes[0].lengthBeats==2);
    CHECK(std::any_of(restored.controllerEvents.begin(),restored.controllerEvents.end(),[](const auto& e){return e.type==1 && e.beat==0 && e.value==0.25f;}));
}

TEST_CASE("F58: cycling over a legacy audio region retains its window and clock", "[f58][f58audio]") {
    Takes fixture; auto engine=TestFixtures::makeEngine(); engine->prepareToPlay(48000,128);
    auto& original=fixture.song.tracks[0].regions[0];
    original.takes.clear(); original.activeTakeId.clear();
    original.lengthBeats=8; original.clipStartBeat=2; original.loopOriginalBpm=90;
    fixture.song.loopActive=true; fixture.song.loopStart=0; fixture.song.loopEnd=8;
    auto before=fixture.song; // Allocated IDs remain reserved across Undo.
    CommitRecordingCommand record({},{{"voice",fixture.root.getChildFile("B.wav").getFullPathName().toStdString(),0,1.5}},engine.get());
    REQUIRE(record.execute(fixture.song));
    CHECK(fixture.song.nextTakeId==before.nextTakeId+1);
    before.nextTakeId+=1;
    const auto after=serializeProject(fixture.song,0,false);
    const auto& recorded=fixture.song.tracks[0].regions[0];
    REQUIRE(recorded.takes.size()==2); CHECK(recorded.lengthBeats==3); CHECK(recorded.loopOriginalBpm==120);
    const auto originalId=recorded.takes[0].takeId;
    SelectTakeCommand select("phrase",originalId,true); REQUIRE(select.execute(fixture.song));
    const auto& restored=fixture.song.tracks[0].regions[0];
    CHECK(restored.lengthBeats==8); CHECK(restored.clipStartBeat==2); CHECK(restored.loopOriginalBpm==90);
    CHECK(restored.fileReference==fixture.root.getChildFile("A.wav").getFullPathName().toStdString());
    REQUIRE(select.undo(fixture.song));
    REQUIRE(record.undo(fixture.song)); CHECK(serializeProject(fixture.song,0,false)==serializeProject(before,0,false));
    REQUIRE(record.execute(fixture.song)); CHECK(fixture.song.tracks[0].regions[0].takes.size()==2);
    CHECK(fixture.song.nextTakeId==before.nextTakeId);
    CHECK(serializeProject(fixture.song,0,false)==after);
}

TEST_CASE("F58: Stop song switch and deletion invalidate late take audition delivery", "[f58][f58fault]") {
    Takes fixture; auto engine=TestFixtures::makeEngine(); UndoStack history;
    auto& owner=engine->previews(); owner.prepare(48000,128);
    auto delivery=owner.prepareDelivery(PreviewKind::Take,"B");
    SECTION("Stop") { owner.stopAll(); }
    SECTION("song switch") { retireSongBeingLeft(fixture.song.projectId,*engine,"F58 switch during take render"); }
    SECTION("delete active take") {
        SelectTakeCommand select("phrase","B",true); REQUIRE(select.execute(fixture.song));
        auto pcm=std::make_shared<juce::AudioBuffer<float>>(1,128); pcm->clear();
        REQUIRE(owner.claim(PreviewKind::Take,"B",std::make_shared<SharedBufferSource>(pcm)).valid());
        owner.stopAll(); // both runtime surfaces do this BEFORE the shared deletion command
        REQUIRE(history.executeCommand(std::make_unique<DeleteTakeCommand>("phrase","B",true),fixture.song));
        CHECK(fixture.root.getChildFile("B.wav").existsAsFile());
        const auto protectedSources=protectedTakeSources(fixture.song,history);
        CHECK(juce::JSON::toString(protectedSources).contains("Undo/Redo"));
    }
    auto late=std::make_shared<juce::AudioBuffer<float>>(1,128); late->clear();
    std::string why;
    CHECK_FALSE(delivery(std::make_shared<SharedBufferSource>(late),why));
    CHECK(why.find("cancelled or replaced")!=std::string::npos);
    CHECK(owner.state().kind==PreviewKind::None);
}

TEST_CASE("F58: editing a clipped held note targets its own comp span with stable IDs", "[f58][f58midi]") {
    ProjectState song; Track track; track.id="keys";
    Region region; region.id="r"; region.lengthBeats=12;
    Take source; source.takeId="A"; source.midiNotes={{"held",60,0,12,0.8f}};
    region.takes={source}; region.activeTakeId="A"; region.midiNotes=source.midiNotes;
    track.regions={region}; song.tracks={track};
    SpliceTakeCommand splice("r",{{4,"A"}},8); REQUIRE(splice.execute(song));
    const auto id=song.tracks[0].regions[1].midiNotes[0].id;
    CHECK(id!=song.tracks[0].regions[0].midiNotes[0].id);
    CHECK(id!=song.tracks[0].regions[2].midiNotes[0].id);
    const auto comp=serializeProject(song,0,false);
    UpdateMidiNoteCommand edit(id,64,0,4,0.8f); REQUIRE(edit.execute(song));
    CHECK(song.tracks[0].regions[0].midiNotes[0].pitch==60);
    CHECK(song.tracks[0].regions[1].midiNotes[0].pitch==64);
    CHECK(song.tracks[0].regions[1].takes[0].midiNotes[0].id=="held");
    CHECK(song.tracks[0].regions[1].takes[0].midiNotes[0].pitch==60);
    REQUIRE(edit.undo(song)); REQUIRE(splice.undo(song)); REQUIRE(splice.execute(song));
    CHECK(serializeProject(song,0,false)==comp);
}

TEST_CASE("F58: imported MIDI copies edit independently and retain their redo identity", "[f58][f58midi]") {
    ProjectState song; Track track; track.id="keys";
    Region donor; donor.id="donor"; donor.lengthBeats=1; donor.midiNotes={{"donor_note",64,0,1,0.7f}};
    Region target; target.id="target"; target.startBeat=4; target.lengthBeats=1;
    target.midiNotes={{"target_note",60,0,1,0.7f}};
    track.regions={donor,target}; song.tracks={track};
    AddRegionAsTakeCommand add("target","donor"); REQUIRE(add.execute(song));
    const auto id=song.tracks[0].regions[1].midiNotes[0].id;
    const auto takeId=add.getCreatedId(); const auto added=serializeProject(song,0,false);
    CHECK(id!=song.tracks[0].regions[0].midiNotes[0].id);
    UpdateMidiNoteCommand edit(id,67,0,1,0.7f); REQUIRE(edit.execute(song));
    CHECK(song.tracks[0].regions[0].midiNotes[0].pitch==64);
    CHECK(song.tracks[0].regions[1].midiNotes[0].pitch==67);
    REQUIRE(edit.undo(song)); REQUIRE(add.undo(song)); REQUIRE(add.execute(song));
    CHECK(add.getCreatedId()==takeId);
    CHECK(song.tracks[0].regions[1].midiNotes[0].id==id);
    CHECK(serializeProject(song,0,false)==added);
}

TEST_CASE("F58: trimming a comp cannot extend a known partial source", "[f58][f58fault]") {
    Takes fixture;
    fixture.song.tracks[0].regions[0].takes[1].capturedLengthBeats=4;
    SpliceTakeCommand splice("phrase",{{2,"B"}},4,0,true);
    REQUIRE(splice.execute(fixture.song));
    const auto before=serializeProject(fixture.song,0,false);
    TrimRegionCommand trim("phrase_comp_2",2,5);
    CHECK_FALSE(trim.execute(fixture.song));
    CHECK(trim.getErrorMessage().find("partial")!=std::string::npos);
    CHECK(serializeProject(fixture.song,0,false)==before);
    fixture.sourcesUnchanged();
}
