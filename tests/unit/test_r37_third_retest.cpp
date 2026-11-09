/*
 * test_r37_third_retest.cpp -- repairs from Claude2's retest of 0.1.4 and from Sowily's first real
 * song (2026-11-06). Sowily: "We should do repairs first since we know them."
 *
 * N32: audio with no known tempo must not be stamped with the song's tempo. It plays at its own
 * speed, so the song's tempo can be set to match it without stretching it. Each case here names
 * a shape that must keep its old meaning, so the repair cannot quietly spread.
 */
#include <catch2/catch_test_macros.hpp>
#include "TestFixtures.h"
#include <agent/McpToolSets.h>
#include <agent/ValueRules.h>
#include <engine/OfflineRenderService.h>
#include <agent/CollaborationFingerprint.h>
#include <common/ToccoAudioFormats.h>
#include <state/UndoStack.h>
#include <ui/ScoreView.h>
#include <agent/DialogControl.h>
#include <state/MidiTimelineExport.h>
#include <cmath>
#include <state/CommandVocabulary.h>
#include <state/SectionPlacement.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <engine/WmfMp3Encoder.h>   // last: it brings in windows.h

using namespace MusiqueBox;

namespace {

/** Writes one second of silence; the name decides what Tocco can guess about its tempo. */
juce::File writeSecond(const juce::String& name) {
    // WHY a per-run name: a run that crashed must not leave a file the next run mistakes for its own.
    juce::File file = juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("tocco_r37_" + name.upToLastOccurrenceOf(".", false, false), ".wav");
    file.deleteFile();
    juce::AudioBuffer<float> audio(2, 44100);
    audio.clear();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wav.createWriterFor(new juce::FileOutputStream(file), 44100, 2, 16, {}, 0));
    REQUIRE(writer != nullptr);
    writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
    return file;
}

/** Imports the file into a fresh 120 BPM song and returns the region it made. */
Region importInto(ProjectState& project, UndoStack& stack, const juce::File& file,
                  double requestedBpm = 0.0, const std::string& policy = "") {
    project.bpm = 120.0;
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("t", "Vocal", TrackType::Audio), project));
    const std::string path = file.getFullPathName().toStdString();
    REQUIRE(stack.executeCommand(
        std::make_unique<ImportAudioFileCommand>("t", path, 0.0, "r", requestedBpm, policy), project));
    return findTrack(project, "t")->regions[0];
}

} // namespace

TEST_CASE("Audio of unknown tempo is not locked to the song's tempo", "[r37]") {
    ProjectState project; UndoStack stack(10);
    const Region region = importInto(project, stack, writeSecond("vocal_no_tempo.wav"));
    REQUIRE(region.loopOriginalBpm == 0.0);
    REQUIRE(region.name.find("[Tempo-locked]") == std::string::npos);
    REQUIRE(stack.getLastResultMessage().find("its own speed") != std::string::npos);
    REQUIRE(region.lengthBeats == 2.0);   // one second at 120 BPM
}

TEST_CASE("A stated tempo and an explicit ignore keep their meaning", "[r37]") {
    SECTION("a tempo the caller states is stamped") {
        ProjectState project; UndoStack stack(10);
        REQUIRE(importInto(project, stack, writeSecond("vocal_stated.wav"), 134.0).loopOriginalBpm == 134.0);
    }
    SECTION("an explicit ignore is a decision, and stays locked") {
        ProjectState project; UndoStack stack(10);
        const Region region = importInto(project, stack, writeSecond("vocal_ignored.wav"), 0.0, "ignore");
        REQUIRE(region.loopOriginalBpm == 120.0);
        REQUIRE(region.name.find("[Tempo-locked]") != std::string::npos);
    }
}

namespace {
ArrangementSection sectionAt(double start, double length) {
    ArrangementSection section;
    section.startBeat = start;
    section.lengthBeats = length;
    return section;
}
} // namespace

TEST_CASE("Add Section finds free space instead of covering a section", "[r37]") {
    SECTION("an empty song takes the playhead") {
        const auto spot = findSectionSpot({}, 8.0, 16.0);
        REQUIRE(spot.startBeat == 8.0);
        REQUIRE(spot.lengthBeats == 16.0);
    }
    SECTION("inside a section it steps past that section") {
        REQUIRE(findSectionSpot({sectionAt(0, 32)}, 12.0, 16.0).startBeat == 32.0);
    }
    SECTION("sections that fill the song put it at the end") {
        REQUIRE(findSectionSpot({sectionAt(16, 16), sectionAt(0, 16)}, 4.0, 16.0).startBeat == 32.0);
    }
    SECTION("a small gap shrinks it rather than overlap the next section") {
        const auto spot = findSectionSpot({sectionAt(0, 8), sectionAt(12, 8)}, 8.0, 16.0);
        REQUIRE(spot.startBeat == 8.0);
        REQUIRE(spot.lengthBeats == 4.0);
    }
}

TEST_CASE("Impossible values are refused with a sentence", "[r37]") {
    ProjectState song;
    const auto args = [](const char* json) { return juce::JSON::parse(juce::String(json)); };
    CHECK_FALSE(valueRuleRefusal("add_midi_controller_event", args(R"({"type":0,"num":500,"value":1})"), song).empty());
    CHECK_FALSE(valueRuleRefusal("add_midi_controller_event", args(R"({"type":0,"num":1,"value":500})"), song).empty());
    CHECK_FALSE(valueRuleRefusal("add_midi_controller_event", args(R"({"type":1,"value":9})"), song).empty());
    CHECK_FALSE(valueRuleRefusal("add_midi_controller_event", args(R"({"type":7,"value":1})"), song).empty());
    CHECK(valueRuleRefusal("add_midi_controller_event", args(R"({"type":0,"num":64,"value":127})"), song).empty());
    CHECK(valueRuleRefusal("add_midi_controller_event", args(R"({"type":1,"value":-0.5})"), song).empty());
    CHECK_FALSE(valueRuleRefusal("create_midi_region", args(R"({"length_beats":0})"), song).empty());
    CHECK_FALSE(valueRuleRefusal("set_audio_region_gain", args(R"({"gain":-1})"), song).empty());
    CHECK_FALSE(valueRuleRefusal("set_audio_region_fades", args(R"({"fade_in_beats":-1,"fade_out_beats":0})"), song).empty());
    CHECK_FALSE(valueRuleRefusal("set_track_instrument", args(R"({"attack":99})"), song).empty());
    CHECK(valueRuleRefusal("set_track_instrument", args(R"({"attack":0.5,"sustain":0.8})"), song).empty());
}

TEST_CASE("A send cannot land on a MIDI track", "[r37]") {
    ProjectState song; UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("a", "A", TrackType::Audio), song));
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("m", "M", TrackType::Midi), song));
    const auto refused = valueRuleRefusal("set_aux_send",
        juce::JSON::parse(R"({"track_id":"a","target_track_id":"m","send_level_db":0})"), song);
    REQUIRE(refused.find("MIDI") != std::string::npos);
}

TEST_CASE("The doorway costs almost nothing and reaches every tool", "[r37]") {
    const auto list = mcp_tool_sets::doorwayToolsList();
    REQUIRE(list["tools"].size() == 2);
    INFO(juce::JSON::toString(list, true).length() << " characters");
    CHECK(juce::JSON::toString(list, true).length() < 2000);   // about 500 tokens, against 42,000

    const auto call = juce::JSON::parse(R"({"id":7,"params":{"name":"run_tool",
        "arguments":{"name":"set_tempo","arguments":{"bpm":134}}}})");
    const auto inner = mcp_tool_sets::unwrapRunTool(call);
    CHECK(inner["id"] == juce::var(7));
    CHECK(inner["method"].toString() == "tools/call");
    CHECK(inner["params"]["name"].toString() == "set_tempo");
    CHECK(static_cast<int>(inner["params"]["arguments"]["bpm"]) == 134);
}

TEST_CASE("A MIDI tempo ramp is one event per 16th note, and keeps its length", "[r37]") {
    ProjectState song;
    song.bpm = 120.0;
    TempoEvent ramp;   ramp.startBeat = 0.0;   ramp.bpm = 60.0;   ramp.curveType = TempoCurveType::LinearRamp;
    TempoEvent end;    end.startBeat = 12.0;   end.bpm = 120.0;   end.curveType = TempoCurveType::Step;
    song.tempoMap.events = {ramp, end};

    int rounded = 0;
    const auto file = songMidiFile(song, rounded);
    int tempoEvents = 0;
    double seconds = 0.0, secondsPerQuarter = 0.5, lastTick = 0.0;
    for (const auto* holder : *file.getTrack(0)) {
        const auto& message = holder->message;
        if (!message.isTempoMetaEvent()) continue;
        seconds += (message.getTimeStamp() - lastTick) / 960.0 * secondsPerQuarter;
        lastTick = message.getTimeStamp();
        secondsPerQuarter = message.getTempoSecondsPerQuarterNote();
        ++tempoEvents;
    }
    CHECK(tempoEvents <= 12 * 4 + 3);
    const double expected = song.tempoMap.beatsToSecondsSpan(0.0, 12.0, song.bpm);
    INFO(seconds << " against " << expected);
    CHECK(std::abs(seconds - expected) < 0.01);
}

TEST_CASE("A read made while a pop-up waits says the pop-up is there (N15)", "[r37][gui]") {
    juce::ScopedJuceInitialiser_GUI gui;
    CHECK(blockingDialogNote().empty());           // nothing open: nothing said
    {
        juce::AlertWindow question("Restore Last Session", "Restore the last session?", juce::MessageBoxIconType::QuestionIcon);
        question.addButton("Restore", 1);
        question.addButton("Start fresh", 0);
        question.enterModalState(false);
        const auto note = blockingDialogNote();
        INFO(note);
        CHECK(note.find("Restore Last Session") != std::string::npos);
        CHECK(note.find("answer_dialog") != std::string::npos);
        question.exitModalState(0);
    }
    CHECK(blockingDialogNote().empty());
}

namespace {
/** N11 fixture: a keys track and a Drummer track, a 90 bpm ramp to 120, and a Chorus at bar 2. */
ProjectState scoreSong() {
    ProjectState song;
    song.bpm = 90.0;
    Track keys; keys.id = "keys"; keys.name = "Keys"; keys.type = TrackType::Midi;
    Region phrase; phrase.id = "rgn_keys"; phrase.startBeat = 0; phrase.lengthBeats = 8;
    phrase.midiNotes = {{"k1", 60, 0, 4, .6f}, {"k2", 64, 4, 4, .6f}};
    keys.regions = {phrase};
    Track kit; kit.id = "kit"; kit.name = "Drums"; kit.type = TrackType::Drummer;
    Region beat; beat.id = "rgn_kit"; beat.startBeat = 0; beat.lengthBeats = 8;
    beat.midiNotes = {{"d1", 36, 0, 1, .8f}, {"d2", 42, 1, 1, .8f}};
    kit.regions = {beat};
    song.tracks = {keys, kit};
    TempoEvent start; start.startBeat = 0; start.bpm = 90; start.curveType = TempoCurveType::LinearRamp;
    TempoEvent end; end.startBeat = 8; end.bpm = 120; end.curveType = TempoCurveType::Step;
    song.tempoMap.events = {start, end};
    ArrangementSection chorus; chorus.id = "sec_1"; chorus.name = "Chorus"; chorus.startBeat = 4; chorus.lengthBeats = 4;
    song.sections = {chorus};
    return song;
}
}

TEST_CASE("MusicXML carries the tempo, the section names, and drums as drums (N11)", "[r37]") {
    std::string error;
    const auto xml = juce::parseXML(ExportMusicXmlCommand::generateMusicXml(scoreSong(), "", error));
    INFO(error);
    REQUIRE(xml);
    std::vector<juce::XmlElement*> parts;
    for (auto* part : xml->getChildWithTagNameIterator("part")) parts.push_back(part);
    REQUIRE(parts.size() == 2);
    const juce::String top = parts[0]->toString(), kit = parts[1]->toString();
    auto* bar1 = parts[0]->getChildByAttribute("number", "1");
    REQUIRE(bar1);
    auto* tempo = bar1->getChildByName("direction");
    REQUIRE(tempo);
    CHECK(tempo->getAllSubText().contains("90"));
    CHECK(tempo->getAllSubText().contains("accel."));
    REQUIRE(tempo->getChildByName("sound"));
    CHECK(tempo->getChildByName("sound")->getDoubleAttribute("tempo") == 90.0);
    auto* bar2 = parts[0]->getChildByAttribute("number", "2");
    REQUIRE(bar2);
    CHECK(bar2->toString().contains("<rehearsal>Chorus</rehearsal>"));
    CHECK_FALSE(kit.contains("<direction"));             // marks once, on the top part
    CHECK(kit.contains("<sign>percussion</sign>"));
    CHECK(kit.contains("<unpitched>"));
    CHECK_FALSE(kit.contains("<pitch>"));
    CHECK(kit.contains("<notehead>x</notehead>"));        // the hi-hat
    CHECK(xml->toString().contains("<midi-channel>10</midi-channel>"));
    CHECK(top.contains("<pitch>"));                       // the keys stay pitched
}

TEST_CASE("The score window still draws drums and keys, and a drum note can be clicked (N11)", "[r37][gui]") {
    juce::ScopedJuceInitialiser_GUI gui;
    auto song = scoreSong();
    UndoStack undo;
    ScoreView view(song, undo, nullptr);
    view.setBounds(0, 0, 1000, 800);
    view.refreshScore();
    CHECK_FALSE(view.getNoteComponentBounds("k1").isEmpty());
    CHECK_FALSE(view.getNoteComponentBounds("d1").isEmpty());   // the kick, now unpitched
    CHECK_FALSE(view.getNoteComponentBounds("d2").isEmpty());   // the hi-hat, an x head
}

namespace {
/** Reads a whole file through `formats`; returns where the loudest sample is, and the length. */
std::pair<juce::int64, juce::int64> clickAndLength(juce::AudioFormatManager& formats, const juce::File& file) {
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    REQUIRE(reader);
    juce::AudioBuffer<float> audio(1, int(reader->lengthInSamples));
    reader->read(&audio, 0, int(reader->lengthInSamples), 0, true, false);
    int loudest = 0;
    for (int i = 0; i < audio.getNumSamples(); ++i)
        if (std::abs(audio.getSample(0, i)) > std::abs(audio.getSample(0, loudest))) loudest = i;
    return {loudest, reader->lengthInSamples};
}
}

TEST_CASE("An mp3 starts where its music starts, not after the encoder's lead-in (N35)", "[r37]") {
    // tools/make_gapless_mp3_fixture.py: a real LAME encode of 48,000 samples, one click at 4,800.
    const auto file = juce::File::getCurrentWorkingDirectory().getChildFile("tests/fixtures/r37/click-at-4800.mp3");
    REQUIRE(file.existsAsFile());
    std::unique_ptr<juce::InputStream> in(file.createInputStream());
    const auto gap = readMp3Gap(*in);
    CHECK(gap.known);
    CHECK(gap.lead == 576);
    CHECK(gap.tail == 960);

    juce::AudioFormatManager plain;  plain.registerBasicFormats();
    juce::AudioFormatManager tocco;  registerToccoFormats(tocco);
    const auto before = clickAndLength(plain, file);
    const auto after = clickAndLength(tocco, file);
    INFO("JUCE alone: click at " << before.first << " of " << before.second
         << "; Tocco: click at " << after.first << " of " << after.second);
    CHECK(before.first > 4800 + 1000);                 // the lead-in Claude2 measured
    CHECK(std::abs(after.first - 4800) <= 2);
    CHECK(after.second == 48000);
}

// N19 measurement, hidden from the suite: where does a short proposal preview's time go on a
// 3-minute song? Four 180 s stereo recordings (about 250 MB in temp, removed after).
TEST_CASE("N19 timing: fingerprint and 8-beat render on a 3-minute song", "[.r37timing]") {
    const auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("tocco_r37_n19", "");
    dir.createDirectory();
    ProjectState song;
    song.bpm = 120.0;
    song.projectFilePath = dir.getChildFile("song.tocco").getFullPathName().toStdString();
    for (int t = 0; t < 4; ++t) {
        const auto file = dir.getChildFile("take" + juce::String(t) + ".wav");
        juce::AudioBuffer<float> audio(2, 44100 * 180);
        for (int i = 0; i < audio.getNumSamples(); ++i) audio.setSample(0, i, 0.1f * std::sin(0.01f * float(i) * float(t + 1)));
        audio.copyFrom(1, 0, audio, 0, 0, audio.getNumSamples());
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(new juce::FileOutputStream(file), 44100, 2, 32, {}, 0));
        REQUIRE(writer);
        writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
        Track track; track.id = "trk_" + std::to_string(t); track.name = track.id; track.type = TrackType::Audio; track.sfzPath = "";
        Region region; region.id = "rgn_" + std::to_string(t); region.type = RegionType::Audio;
        region.startBeat = 0; region.lengthBeats = 360; region.fileReference = file.getFileName().toStdString();
        track.regions.push_back(region);
        song.tracks.push_back(track);
    }
    std::string error;
    auto began = juce::Time::getMillisecondCounterHiRes();
    const auto print = collaborationSourceFingerprint(song, error);
    const double fingerprintMs = juce::Time::getMillisecondCounterHiRes() - began;
    OfflineRenderParams params; params.startBeat = 128; params.endBeat = 136; params.sampleRate = 44100; params.includeMasterChain = true;
    began = juce::Time::getMillisecondCounterHiRes();
    const auto render = OfflineRenderService::renderToBuffer(song, params);
    const double renderMs = juce::Time::getMillisecondCounterHiRes() - began;
    WARN("fingerprint " << fingerprintMs << " ms (" << error << "); 8-beat render " << renderMs << " ms, ok " << render.success << " peak " << render.buffer.getMagnitude(0, render.buffer.getNumSamples()));
    CHECK_FALSE(print.empty());
    FingerprintMemo memo;   // N19: what a preview job now does -- four looks, one read
    began = juce::Time::getMillisecondCounterHiRes();
    std::string again;
    for (int look = 0; look < 4; ++look) again = collaborationSourceFingerprint(song, error, &memo);
    WARN("four fingerprints with the memo: " << juce::Time::getMillisecondCounterHiRes() - began << " ms");
    CHECK(again == print);   // the same answer as reading every byte
    dir.deleteRecursively();
}

namespace {
/** The shipped instrument at assets/sounds/<relative>, from the checkout or beside the test program. */
std::string shippedSfz(const char* relative) {
    auto file = juce::File::getCurrentWorkingDirectory().getChildFile("assets/sounds").getChildFile(relative);
    if (!file.existsAsFile())
        file = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("assets/sounds").getChildFile(relative);
    REQUIRE(file.existsAsFile());
    return file.getFullPathName().toStdString();
}

/** A sampled MIDI track whose notes alternate between two keys, so its instrument picks takes by chance. */
Track sampledTrack(const std::string& id, const std::string& name, const std::string& sfz, int keyA, int keyB) {
    Track track; track.id = id; track.name = name; track.type = TrackType::Midi; track.sfzPath = sfz;
    Region region; region.id = "rgn_" + id; region.startBeat = 0; region.lengthBeats = 16;
    for (int i = 0; i < 32; ++i)
        region.midiNotes.push_back({id + "_n" + std::to_string(i), i % 3 ? keyA : keyB, i * 0.5, 0.4, 0.8f});
    track.regions.push_back(region);
    return track;
}

juce::AudioBuffer<float> decodeWav(const juce::File& file) {
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatReader> reader(wav.createReaderFor(new juce::FileInputStream(file), true));
    REQUIRE(reader != nullptr);
    juce::AudioBuffer<float> audio(2, static_cast<int>(reader->lengthInSamples));
    reader->read(&audio, 0, audio.getNumSamples(), 0, true, true);
    return audio;
}
}

TEST_CASE("Beat and Bass stems pick the same takes as the mix, so the stems add up (N23)", "[r37][r37_stems]") {
    const auto dir = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp").getNonexistentChildFile("tocco_r37_n23", "");
    dir.createDirectory();
    ProjectState song;
    // The shipped instruments live under the checkout, so the song does too (an outside path is refused).
    song.projectFilePath = juce::File::getCurrentWorkingDirectory().getChildFile("song.tocco").getFullPathName().toStdString();
    song.tracks = {sampledTrack("trk_beat", "Beat", shippedSfz("drum_kit/ColomboADK FreePats 20200530.sfz"), 38, 36),
                   sampledTrack("trk_bass", "Bass", shippedSfz("contrabass/ContrabassPizz.sfz"), 40, 43)};
    StemExportParams stemsWanted;
    stemsWanted.destinationFolder = dir.getChildFile("stems").getFullPathName().toStdString();
    stemsWanted.startBeat = 0; stemsWanted.endBeat = 16; stemsWanted.sampleRate = 44100; stemsWanted.bitDepth = 32;
    stemsWanted.includeMasterChain = false;
    const auto stems = OfflineRenderService::exportStems(song, stemsWanted);
    INFO(stems.errorMessage);
    REQUIRE(stems.success);
    std::vector<juce::AudioBuffer<float>> parts;
    for (const auto& path : stems.exportedFilePaths) parts.push_back(decodeWav(juce::File(path)));
    REQUIRE(parts.size() == 2);

    OfflineRenderParams whole;
    whole.startBeat = 0; whole.endBeat = 16; whole.sampleRate = 44100; whole.includeMasterChain = false;
    const auto mixFile = dir.getChildFile("mix.wav");
    REQUIRE(OfflineRenderService::renderToFile(song, whole, mixFile.getFullPathName().toStdString(), 32, "wav", 192).success);
    const auto mix = decodeWav(mixFile);
    REQUIRE(mix.getNumSamples() == parts[0].getNumSamples());
    float worst = 0.0f;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < mix.getNumSamples(); ++i)
            worst = std::max(worst, std::abs(mix.getSample(ch, i) - parts[0].getSample(ch, i) - parts[1].getSample(ch, i)));
    INFO("worst difference between the mix and the stems added up: " << worst
         << " (mix peak " << mix.getMagnitude(0, mix.getNumSamples()) << ")");
    CHECK(mix.getMagnitude(0, mix.getNumSamples()) > 0.05f);   // both instruments really played
    CHECK(worst < 1.0e-4f);
    dir.deleteRecursively();
}

// N18 measurement, hidden: the same render written as wav and as mp3, then read back.
TEST_CASE("An exported mp3 loses at most 10 ms of its ending (N18)", "[r37]") {
    const auto dir = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp").getNonexistentChildFile("tocco_r37_n18", "");
    dir.createDirectory();
    ProjectState song;
    song.projectFilePath = juce::File::getCurrentWorkingDirectory().getChildFile("song.tocco").getFullPathName().toStdString();
    song.tracks = {sampledTrack("trk_bass", "Bass", shippedSfz("contrabass/ContrabassPizz.sfz"), 40, 43)};
    OfflineRenderParams whole; whole.startBeat = 0; whole.endBeat = 16; whole.sampleRate = 44100; whole.includeMasterChain = false;
    juce::AudioFormatManager formats; registerToccoFormats(formats);
    juce::int64 lengths[2] = {};
    int which = 0;
    for (const char* kind : {"wav", "mp3"}) {
        const auto file = dir.getChildFile(juce::String("out.") + kind);
        const auto done = OfflineRenderService::renderToFile(song, whole, file.getFullPathName().toStdString(), 16, kind, 192);
        INFO(done.errorMessage);
        REQUIRE(done.success);
        std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
        REQUIRE(reader);
        juce::MemoryBlock head; file.loadFileAsData(head);
        const auto* bytes = static_cast<const char*>(head.getData());
        const std::string start(bytes, std::min<size_t>(head.getSize(), 400));
        WARN(kind << ": " << reader->lengthInSamples << " samples at " << reader->sampleRate << " Hz = "
             << reader->lengthInSamples / reader->sampleRate << " s; " << head.getSize() << " bytes; tag: "
             << (start.find("Xing") != std::string::npos ? "Xing" : start.find("Info") != std::string::npos ? "Info" : "none"));
        lengths[which++] = reader->lengthInSamples;
    }
    // Windows' encoder drops its ending: 1,440 samples (33 ms) before the flush. With it, at most
    // 10 ms: more silence overshoots in jumps of 90+ ms (measured), so this is a reduction, not a cure.
    CHECK(lengths[1] >= lengths[0] - 441);
    dir.deleteRecursively();
}

// N18 measurement, hidden: how long an mp3 reads back for each amount of flushing silence.
TEST_CASE("N18 probe: mp3 length against flush silence", "[.r37flush]") {
    const auto dir = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp").getNonexistentChildFile("tocco_r37_flush", "");
    dir.createDirectory();
    juce::AudioFormatManager formats; registerToccoFormats(formats);
    for (int rate : {44100, 32000, 48000})
        for (int flush : {0, 576, 1152, 2304, 4608}) {
            const auto file = dir.getChildFile("f" + juce::String(rate) + "_" + juce::String(flush) + ".mp3");
            WmfMp3Encoder encoder;
            REQUIRE(encoder.open(file, rate, 2, 128));
            juce::AudioBuffer<float> tone(2, rate * 2);
            for (int i = 0; i < tone.getNumSamples(); ++i) tone.setSample(0, i, 0.2f * std::sin(0.05f * float(i)));
            tone.copyFrom(1, 0, tone, 0, 0, tone.getNumSamples());
            encoder.writeBlock(tone, tone.getNumSamples());
            encoder.close(flush);
            std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
            REQUIRE(reader);
            WARN(rate << " Hz, flush " << flush << ": " << reader->lengthInSamples << " samples for " << rate * 2
                 << " (" << double(reader->lengthInSamples - rate * 2) / rate * 1000.0 << " ms over)");
        }
    dir.deleteRecursively();
}
