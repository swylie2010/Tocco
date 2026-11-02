/** F66 production boundary proofs. No MainComponent/device. Tiny disk fixtures,
 * at most 4.8 seconds of diagnostic audio per render, worker-safe offline APIs.
 * The 100->120 BPM and 220->440 Hz oracles are specified by the milestone.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/LoopPreparation.h>
#include <state/LibraryPack.h>
#include <state/CreateLoop.h>
#include <state/TranspositionPlayback.h>
#include <state/CommandVocabulary.h>
#include <shadow/ShadowState.h>
#include <engine/LoopAudition.h>
#include <common/AppPaths.h>
#include <juce_cryptography/juce_cryptography.h>
#include "TestFixtures.h"
using namespace MusiqueBox;
namespace {
struct Folder {
    juce::File path{juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("f66-" + juce::Uuid().toString())};
    Folder() { REQUIRE(path.createDirectory().wasOk()); }
    ~Folder() { path.deleteRecursively(); }
};
juce::File tone(const juce::File& folder) {
    const auto file = folder.getChildFile("tone_100BPM_A.wav");
    juce::AudioBuffer<float> pcm(1, 211680); // two bars at 100 BPM = 4.8 seconds at 44100 Hz
    for (int i = 0; i < pcm.getNumSamples(); ++i)
        pcm.setSample(0, i, float(.2 * std::sin(juce::MathConstants<double>::twoPi * 220 * i / 44100)));
    juce::WavAudioFormat format;
    std::unique_ptr<juce::AudioFormatWriter> writer(format.createWriterFor(new juce::FileOutputStream(file), 44100, 1, 16, {}, 0));
    REQUIRE(writer); REQUIRE(writer->writeFromAudioSampleBuffer(pcm, 0, pcm.getNumSamples()));
    return file;
}
void annotation(const juce::File& dir, bool free, bool fixed) {
    juce::DynamicObject::Ptr row = new juce::DynamicObject(), index = new juce::DynamicObject();
    row->setProperty("filename", "tone_100BPM_A.wav"); row->setProperty("bpm", free ? 0 : 100);
    row->setProperty("key", "A"); row->setProperty("free_time", free); row->setProperty("fixed_pitch", fixed);
    index->setProperty("loops", juce::Array<juce::var>{juce::var(row.get())});
    REQUIRE(dir.getChildFile("loops_index.json").replaceWithText(juce::JSON::toString(juce::var(index.get()))));
}
double measuredHz(const juce::AudioBuffer<float>& buffer) {
    int crossings = 0;
    for (int i = 22051; i < 66150; ++i)
        if (buffer.getSample(0, i - 1) <= 0 && buffer.getSample(0, i) > 0) ++crossings;
    return crossings; // exactly one second, away from both render edges
}
/** One conductor plus the requested musical parts, including controller IDs. */
juce::File midiParts(const juce::File& folder, int parts) {
    const auto file = folder.getChildFile("parts-" + juce::String(parts) + ".mid");
    juce::MidiFile midi; midi.setTicksPerQuarterNote(960);
    juce::MidiMessageSequence conductor;
    conductor.addEvent(juce::MidiMessage::tempoMetaEvent(500000));
    midi.addTrack(conductor);
    for (int i = 0; i < parts; ++i) {
        juce::MidiMessageSequence sequence;
        sequence.addEvent(juce::MidiMessage::noteOn(1, 57 + i, juce::uint8(96)));
        auto control = juce::MidiMessage::controllerEvent(1, 1, 64); control.setTimeStamp(480);
        sequence.addEvent(control);
        auto off = juce::MidiMessage::noteOff(1, 57 + i); off.setTimeStamp(1920);
        sequence.addEvent(off); sequence.updateMatchedPairs(); midi.addTrack(sequence);
    }
    juce::FileOutputStream output(file); REQUIRE(output.openedOk());
    REQUIRE(midi.writeTo(output, 1)); output.flush(); return file;
}
}
TEST_CASE("F66 two bars fit eight beats and octave doubles decoded frequency", "[f66]") {
    Folder folder; const auto file = tone(folder.path); annotation(folder.path, false, false);
    ProjectState song; song.bpm = 120; song.keyRoot = "A"; song.projectTranspose = 12;
    const auto preview = renderLoopAudition(file, song, 0, 44100);
    INFO(preview.error); REQUIRE(preview.ok);
    CHECK(preview.audio->getNumSamples() == 176400); // eight beats at 120 BPM = four seconds
    CHECK(measuredHz(*preview.audio) == Catch::Approx(440).margin(2));
    Track track; track.id = "audio"; track.type = TrackType::Audio; song.tracks.push_back(track);
    song.projectFilePath = folder.path.getChildFile("song.tocco").getFullPathName().toStdString();
    ImportAudioFileCommand insert("audio", file.getFullPathName().toStdString(), 0, "loop", 100, "apply");
    REQUIRE(insert.execute(song)); CHECK(song.tracks[0].regions[0].lengthBeats == Catch::Approx(8));
    CHECK_FALSE(song.tracks[0].regions[0].fixedPitch);
}
TEST_CASE("F66 explicit free time and fixed pitch defeat misleading filename and song maps", "[f66]") {
    Folder folder; const auto file = tone(folder.path); annotation(folder.path, true, true);
    ProjectState song; song.bpm = 120; song.keyRoot = "C"; song.projectTranspose = 12;
    song.tempoMap.events = {{"first", 0, 120}, {"second", 4, 60}};
    song.transpositionMap.events = {{"pitch", 2, -5}};
    const auto preview = renderLoopAudition(file, song, 0, 44100);
    REQUIRE(preview.ok); CHECK(preview.audio->getNumSamples() == 211680);
    CHECK(measuredHz(*preview.audio) == Catch::Approx(220).margin(1));
    Track track; track.id = "audio"; track.type = TrackType::Audio; song.tracks.push_back(track);
    song.projectFilePath = folder.path.getChildFile("song.tocco").getFullPathName().toStdString();
    ImportAudioFileCommand insert("audio", file.getFullPathName().toStdString(), 0, "loop");
    REQUIRE(insert.execute(song)); const auto& region = song.tracks[0].regions[0];
    CHECK(region.loopBpmPolicy == "ignore"); CHECK(region.fixedPitch);
    CHECK(region.lengthBeats == Catch::Approx(6.8)); // 2 seconds to beat 4, then 2.8 beats
    AudioEngine::EngineAudioRegion engine; engine.trackId = "audio"; engine.fixedPitch = true;
    engine.lengthBeats = region.lengthBeats; compileAudioTransposition(song, engine);
    CHECK(engine.pitchChanges.empty());
}
TEST_CASE("F66 user loop authoring preserves originals and refuses overwrite and cancellation", "[f66]") {
    Folder folder; const auto file = tone(folder.path);
    ProjectState song; song.bpm = 100;
    song.projectFilePath = folder.path.getChildFile("song.tocco").getFullPathName().toStdString();
    Track track; track.id = "audio"; track.type = TrackType::Audio; song.tracks.push_back(track);
    ImportAudioFileCommand insert("audio", file.getFullPathName().toStdString(), 0, "loop", 100, "apply");
    REQUIRE(insert.execute(song));
    const auto before = juce::SHA256(file).toHexString(); const auto destination = folder.path.getChildFile("My loop");
    const auto result = createLoopFromRegion(song, "loop", destination, "Fixture author", false);
    INFO(result["reason"].toString().toStdString()); REQUIRE(result["status"].toString() == "created");
    CHECK(destination.getChildFile("loop.wav").existsAsFile());
    CHECK(LoopLibrary::scanUserFolder(destination).entries().size() == 1);
    CHECK(juce::SHA256(file).toHexString() == before);
    CHECK(createLoopFromRegion(song, "loop", destination, "Fixture author", false)["reason"].toString().contains("new loop folder"));
    const auto cancelled = folder.path.getChildFile("Cancelled");
    CHECK(createLoopFromRegion(song, "loop", cancelled, "Fixture author", false, [] { return true; })["status"].toString() == "error");
    CHECK_FALSE(cancelled.exists()); CHECK(song.tracks[0].regions.size() == 1);
}
TEST_CASE("F66 pack update pointer retains the old revision on cancellation", "[f66]") {
    Folder folder;
    const auto fixture = juce::File::getCurrentWorkingDirectory().getChildFile("tests/fixtures/f52_packs/valid");
    REQUIRE(fixture.copyDirectoryTo(folder.path));
    auto manifest = juce::JSON::parse(folder.path.getChildFile("tocco-pack.json"));
    const auto id = "f66-" + juce::Uuid().toString(); manifest.getDynamicObject()->setProperty("id", id);
    manifest.getDynamicObject()->setProperty("version", "1");
    REQUIRE(folder.path.getChildFile("tocco-pack.json").replaceWithText(juce::JSON::toString(manifest)));
    REQUIRE(installLibraryPack(folder.path)["status"].toString() == "installed");
    const auto home = toccoApplicationDataDirectory().getChildFile("library_packs").getChildFile(id);
    manifest.getDynamicObject()->setProperty("version", "2");
    REQUIRE(folder.path.getChildFile("tocco-pack.json").replaceWithText(juce::JSON::toString(manifest)));
    CHECK(updateLibraryPack(folder.path, [] { return true; })["status"].toString() == "error");
    CHECK_FALSE(home.getChildFile("current.json").exists());
    const auto badIndex = folder.path.getChildFile("loops/loops_index.json");
    const auto goodIndex = badIndex.loadFileAsString();
    REQUIRE(badIndex.replaceWithText("{malformed"));
    CHECK(updateLibraryPack(folder.path)["status"].toString() == "error");
    CHECK_FALSE(home.getChildFile("current.json").exists());
    REQUIRE(badIndex.replaceWithText(goodIndex));
    const auto beforeFolders = home.getParentDirectory().findChildFiles(juce::File::findDirectories, false, ".version-*").size();
    const auto late = updateLibraryPack(folder.path, [&] {
        return home.getParentDirectory().findChildFiles(juce::File::findDirectories, false, ".version-*").size() > beforeFolders;
    });
    CHECK(late["status"].toString() == "error");
    CHECK_FALSE(home.getChildFile("current.json").exists());
    const auto updated = updateLibraryPack(folder.path); INFO(updated["reason"].toString().toStdString());
    REQUIRE(updated["status"].toString() == "updated");
    CHECK(home.getChildFile("loops/pulse.wav").existsAsFile());
    CHECK(home.getChildFile("current.json").existsAsFile());
    const auto removed = removeLibraryPack(id); REQUIRE(removed["status"].toString() == "removed");
    CHECK(inspectLibraryPack(juce::File(removed["reinstall_from"].toString()))["version"].toString() == "2");
}
TEST_CASE("F66 created MIDI preserves trailing rest and auditions selected voice", "[f66]") {
    Folder folder; ProjectState song; song.bpm = 100;
    Track track; track.id = "voice"; track.name = "Selected sine"; track.synthWaveShape = 0;
    Region region; region.id = "phrase"; region.type = RegionType::Midi; region.startBeat = 8; region.lengthBeats = 8;
    MidiNote note; note.id = "note"; note.pitch = 57; note.startBeat = 0; note.lengthBeats = 2; note.velocity = .5f;
    region.midiNotes.push_back(note); track.regions.push_back(region); song.tracks.push_back(track);
    song.selection.selectedTrackIds = {track.id};
    const auto destination = folder.path.getChildFile("MIDI phrase");
    const auto created = createLoopFromRegion(song, region.id, destination, "Fixture author", true);
    INFO(created["reason"].toString().toStdString()); REQUIRE(created["status"].toString() == "created");
    const auto file = destination.getChildFile("loop.mid");
    auto inserted = song; ImportMidiFileCommand command(track.id, file.getFullPathName().toStdString(), 24, "new", nullptr, "keep");
    REQUIRE(command.execute(inserted));
    CHECK(inserted.tracks[0].regions.back().lengthBeats == Catch::Approx(8));
    CHECK(inserted.tracks[0].regions.back().midiNotes[0].pitch == 57);
    const auto preview = renderLoopAudition(file, song, 24, 44100);
    INFO(preview.error); REQUIRE(preview.ok); CHECK(preview.audio->getNumSamples() == 211680);
    CHECK(preview.preparation.statusLine.find("Selected sine") != std::string::npos);
    CHECK(preview.audio->getMagnitude(0, preview.audio->getNumSamples()) > .001f);
    const auto indexFile = destination.getChildFile("loops_index.json");
    auto index = juce::JSON::parse(indexFile);
    index["loops"].getArray()->getReference(0).getDynamicObject()->setProperty("key", "A");
    REQUIRE(indexFile.replaceWithText(juce::JSON::toString(index)));
    auto keyed = song; keyed.keyRoot = "B";
    ImportMidiFileCommand keyedInsert(track.id, file.getFullPathName().toStdString(), 24, "keyed", nullptr, "keep");
    REQUIRE(keyedInsert.execute(keyed)); CHECK(keyed.tracks[0].regions.back().midiNotes[0].pitch == 59);
    song.selection.selectedTrackIds.clear();
    CHECK_FALSE(renderLoopAudition(file, song, 24, 44100).ok);
}

TEST_CASE("F66 fixed MIDI notes ignore song pitch without affecting following notes", "[f66]") {
    ProjectState song; song.projectTranspose = 12;
    Track track; track.id = "voice"; song.tracks.push_back(track);
    std::vector<EngineMidiNote> notes;
    compileNoteTransposition(song, EngineMidiNote{57, 0, 2, .5f, "voice", 0, true}, notes);
    REQUIRE(notes.size() == 1); CHECK(notes[0].pitch == 57);
    notes.clear(); compileNoteTransposition(song, EngineMidiNote{57, 0, 2, .5f, "voice"}, notes);
    REQUIRE(notes.size() == 1); CHECK(notes[0].pitch == 69);
}

TEST_CASE("F66 multipart MIDI is refused before preview mutation and imports with stable names", "[f66]") {
    Folder folder; const auto multipart = midiParts(folder.path, 3);
    ProjectState song; song.bpm = 120;
    Track voice; voice.id = "voice"; voice.name = "Original voice"; voice.type = TrackType::Midi; voice.synthWaveShape = 0;
    song.tracks.push_back(voice); song.tracks.shrink_to_fit(); song.selection.selectedTrackIds = {voice.id};
    const auto previousNoteId = song.nextNoteId;
    const auto previousPointId = song.nextAutomationPointId;
    ImportMidiFileCommand single(voice.id, multipart.getFullPathName().toStdString(), 0, "single", nullptr, "keep", true);
    REQUIRE_FALSE(single.execute(song)); CHECK(single.getErrorMessage().find("one MIDI part") != std::string::npos);
    CHECK(song.tracks.size() == 1); CHECK(song.tracks.front().regions.empty());
    CHECK(song.nextNoteId == previousNoteId); CHECK(song.nextAutomationPointId == previousPointId);
    const auto refused = renderLoopAudition(multipart, song, 0, 44100);
    CHECK_FALSE(refused.ok); CHECK(refused.error.find("one MIDI part") != std::string::npos);
    const auto onePart = midiParts(folder.path, 1); // conductor-only track is not another voice
    const auto preview = renderLoopAudition(onePart, song, 0, 44100);
    INFO(preview.error); REQUIRE(preview.ok); CHECK(preview.audio->getNumSamples() == 44100);
    ImportMidiFileCommand imported(voice.id, multipart.getFullPathName().toStdString(), 0, "regular", nullptr, "keep");
    REQUIRE(imported.execute(song)); REQUIRE(song.tracks.size() == 3);
    CHECK(song.tracks[0].name == "Original voice"); CHECK(song.tracks[1].name == "Original voice 2");
    CHECK(song.tracks[2].name == "Original voice 3");
    for (size_t i = 0; i < song.tracks.size(); ++i) {
        REQUIRE(song.tracks[i].regions.size() == 1); REQUIRE(song.tracks[i].regions[0].midiNotes.size() == 1);
        CHECK(song.tracks[i].regions[0].midiNotes[0].pitch == 57 + int(i));
    }
    REQUIRE(imported.undo(song)); CHECK(song.tracks.size() == 1); CHECK(song.tracks.front().regions.empty());
    REQUIRE(imported.execute(song)); REQUIRE(song.tracks.size() == 3);
    CHECK(song.tracks[2].name == "Original voice 3");
}

TEST_CASE("F66 registered parent annotations prepare nested audio and MIDI", "[f66]") {
    TestFixtures::ScopedSavedLoopsFolder registry;
    Folder folder; const auto nested = folder.path.getChildFile("nested");
    REQUIRE(nested.createDirectory().wasOk());
    const auto audio = nested.getChildFile("neutral.wav");
    REQUIRE(tone(nested).moveFileTo(audio));
    const auto index = folder.path.getChildFile("loops_index.json");
    REQUIRE(index.replaceWithText(R"({"loops":[{"filename":"nested/neutral.wav","bpm":100,"key":"A","duration_beats":8}]})"));
    CHECK_FALSE(lookupLibraryAsset(audio)); // Unregistered ancestors are not searched.
    juce::String error; REQUIRE(LoopFolderRegistry::addUserFolder(folder.path, error));
    ProjectState song; song.bpm = 120; song.keyRoot = "A"; song.projectTranspose = 12;
    song.projectFilePath = folder.path.getChildFile("song.tocco").getFullPathName().toStdString();
    Track track; track.id = "audio"; track.type = TrackType::Audio; song.tracks.push_back(track);
    const auto preview = renderLoopAudition(audio, song, 0, 44100);
    REQUIRE(preview.ok); CHECK(preview.audio->getNumSamples() == 176400);
    CHECK(measuredHz(*preview.audio) == Catch::Approx(440).margin(2));
    ImportAudioFileCommand insert(track.id, audio.getFullPathName().toStdString(), 0, "nested");
    REQUIRE(insert.execute(song)); CHECK(song.tracks[0].regions.back().lengthBeats == Catch::Approx(8));
    REQUIRE(index.replaceWithText(R"({"loops":[{"filename":"nested/neutral.wav","free_time":true,"fixed_pitch":true}]})"));
    const auto free = renderLoopAudition(audio, song, 0, 44100);
    REQUIRE(free.ok); CHECK(free.audio->getNumSamples() == 211680);
    CHECK(measuredHz(*free.audio) == Catch::Approx(220).margin(1));

    ProjectState midiSong; midiSong.bpm = 100;
    Track voice; voice.id = "voice"; voice.name = "Nested MIDI voice";
    Region phrase; phrase.id = "phrase"; phrase.type = RegionType::Midi; phrase.lengthBeats = 8;
    MidiNote note; note.id = "note"; note.pitch = 57; note.lengthBeats = 2; note.velocity = .5f;
    phrase.midiNotes.push_back(note); voice.regions.push_back(phrase); midiSong.tracks.push_back(voice);
    midiSong.selection.selectedTrackIds = {voice.id};
    const auto authored = folder.path.getChildFile("authored");
    REQUIRE(createLoopFromRegion(midiSong, phrase.id, authored, "Fixture author", true)["status"].toString() == "created");
    const auto midi = nested.getChildFile("neutral.mid");
    REQUIRE(authored.getChildFile("loop.mid").moveFileTo(midi));
    REQUIRE(index.replaceWithText(R"({"loops":[{"filename":"nested/neutral.mid","bpm":100,"key":"A","duration_beats":8}]})"));
    midiSong.bpm = 120; midiSong.keyRoot = "B";
    ImportMidiFileCommand midiInsert(voice.id, midi.getFullPathName().toStdString(), 16, "inserted", nullptr, "keep");
    REQUIRE(midiInsert.execute(midiSong));
    CHECK(midiSong.tracks[0].regions.back().lengthBeats == Catch::Approx(8));
    CHECK(midiSong.tracks[0].regions.back().midiNotes[0].pitch == 59);
    const auto midiPreview = renderLoopAudition(midi, midiSong, 16, 44100);
    REQUIRE(midiPreview.ok); CHECK(midiPreview.audio->getNumSamples() == 176400);
    // An explicit nearer index remains authoritative, including malformed data.
    REQUIRE(nested.getChildFile("loops_index.json").replaceWithText("invalid"));
    CHECK_FALSE(lookupLibraryAsset(midi));
    REQUIRE(LoopFolderRegistry::removeUserFolder(folder.path));
    CHECK(midi.existsAsFile()); CHECK(audio.existsAsFile());
}

TEST_CASE("F66 library scan rejects ambiguous identities and traversal", "[f66]") {
    Folder folder;
    const auto index = folder.path.getChildFile("loops_index.json");
    REQUIRE(index.replaceWithText(R"({"loops":[{"filename":"../outside.wav"}]})"));
    CHECK(LoopLibrary::scan(folder.path).entries().empty());
    CHECK_FALSE(LoopLibrary::scan(folder.path).problem().empty());
    REQUIRE(folder.path.getChildFile("loose.wav").replaceWithText("fixture"));
    CHECK(LoopLibrary::scanUserFolder(folder.path).entries().empty());
    CHECK_FALSE(LoopLibrary::scanUserFolder(folder.path).problem().empty());
    const std::vector<std::string> unsafePaths{"nested/../outside.wav", "nested\\..\\outside.wav",
        folder.path.getChildFile("outside.wav").getFullPathName().toStdString()};
    for (const auto& unsafe : unsafePaths) {
        juce::DynamicObject::Ptr row = new juce::DynamicObject(), root = new juce::DynamicObject();
        row->setProperty("filename", juce::String(unsafe));
        root->setProperty("loops", juce::Array<juce::var>{juce::var(row.get())});
        REQUIRE(index.replaceWithText(juce::JSON::toString(juce::var(root.get()))));
        CHECK(LoopLibrary::scanUserFolder(folder.path).entries().empty());
        CHECK_FALSE(LoopLibrary::scanUserFolder(folder.path).problem().empty());
    }
    REQUIRE(folder.path.getChildFile("nested").createDirectory());
    REQUIRE(folder.path.getChildFile("nested/note.wav").replaceWithText("fixture"));
    for (const auto& relative : {"nested/note.wav", "nested\\note.wav"}) {
        juce::DynamicObject::Ptr row = new juce::DynamicObject(), root = new juce::DynamicObject();
        row->setProperty("filename", relative);
        root->setProperty("loops", juce::Array<juce::var>{juce::var(row.get())});
        REQUIRE(index.replaceWithText(juce::JSON::toString(juce::var(root.get()))));
        const auto nested = LoopLibrary::scanUserFolder(folder.path);
        REQUIRE(nested.problem().empty());
        const auto* entry = nested.findByFilename(relative);
        REQUIRE(entry != nullptr);
        CHECK(entry->available);
    }
    REQUIRE(index.replaceWithText(R"({"loops":[{"filename":"one.wav"},{"filename":"one.mid"}]})"));
    CHECK(LoopLibrary::scan(folder.path).entries().empty());
    CHECK_FALSE(LoopLibrary::scan(folder.path).problem().empty());
    REQUIRE(index.deleteFile());
    REQUIRE(folder.path.getChildFile("one.wav").replaceWithText("fixture"));
    REQUIRE(folder.path.getChildFile("one.mid").replaceWithText("fixture"));
    const auto loose = LoopLibrary::scanUserFolder(folder.path);
    CHECK(loose.entries().empty());
    CHECK(loose.problem().find("Duplicate loop asset ID") != std::string::npos);
}

TEST_CASE("F66 pack validation refuses malformed flags and duplicate normalized IDs", "[f66]") {
    const auto fixtures = juce::File::getCurrentWorkingDirectory().getChildFile("tests/fixtures/f66_packs");
    CHECK(inspectLibraryPack(fixtures.getChildFile("bad_flag"))["reason"].toString().contains("Invalid loop flag"));
    CHECK(inspectLibraryPack(fixtures.getChildFile("duplicate_identity"))["reason"].toString().contains("Duplicate loop asset ID"));
}

TEST_CASE("F66 oversized loose folders have a named discovery refusal", "[f66]") {
    Folder folder;
    for (int index = 0; index < 4097; ++index)
        REQUIRE(folder.path.getChildFile("loop_" + juce::String(index) + ".wav").create().wasOk());
    const auto library = LoopLibrary::scanUserFolder(folder.path);
    CHECK(library.entries().empty());
    CHECK(library.problem().find("discovery exceeded") != std::string::npos);
}

TEST_CASE("F66 a queued pack scan does not block an explicit preview", "[f66]") {
    struct Gate {
        std::shared_ptr<std::atomic<bool>> open{std::make_shared<std::atomic<bool>>(false)};
        ~Gate() { open->store(true); }
    } gate;
    auto& queue = JobQueue::getSharedJobQueue();
    const auto blocker = queue.enqueue("fixture", "F66 held background lane", 1,
        [open = gate.open](auto cancel, auto, auto&, auto&) {
            while (!open->load() && !cancel()) juce::Thread::sleep(1);
            return true;
        }, nullptr, "", nullptr, {}, JobLane::Background);
    REQUIRE_FALSE(blocker.empty());
    ProjectState song;
    const auto fixture = juce::File::getCurrentWorkingDirectory().getChildFile("tests/fixtures/f52_packs/valid");
    LibraryPackCommand inspect("inspect", fixture.getFullPathName().toStdString());
    REQUIRE(inspect.execute(song));
    AuditionLoopCommand preview(fixture.getChildFile("loops/pulse.wav"), 0, 48000, false);
    REQUIRE(preview.execute(song));
    Job state;
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + 3000;
    do { juce::Thread::sleep(1); REQUIRE(queue.getJob(preview.getCreatedId(), state)); }
    while ((state.status == JobStatus::Queued || state.status == JobStatus::Running)
           && juce::Time::getMillisecondCounterHiRes() < deadline);
    CHECK(state.status == JobStatus::Done);
    REQUIRE(queue.getJob(inspect.getCreatedId(), state)); CHECK(state.status == JobStatus::Queued);
    queue.cancelJob(inspect.getCreatedId());
}
