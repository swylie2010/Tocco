/** F59 stage 2: song sections move as a unit.
 *
 * Fixture (spec): four 4-bar sections at 120 BPM, 4/4, 44.1 kHz:
 *   A [0,16)  B [16,32)  C [32,48)  D [48,64)
 * Track "drums" (audio) plays ONE shared 64-beat WAV through four regions, each
 * starting at its section with clipStartBeat = its section start. The WAV holds
 * one full-scale impulse per section at a distinct offset into it:
 *   A at file beat 0.25, B at 16.5, C at 32.75, D at 49.0.
 * Track "drums" volume automation is flat inside each section (two points at
 * start and start+15): A 0 dB, B -6 dB, C -12 dB, D -18 dB.
 * Track "keys" (MIDI) has one region per section holding one note:
 *   A pitch 60, B 62, C 64, D 65.
 *
 * Edit: move C before B, then duplicate C (insert, rippling later sections).
 * Expected, written by hand from the rules (half-open, onset-owned):
 *
 *   order | section | starts | drums region | clip | impulse at | gain dB | keys pitch
 *   1     | A       |  0     | drums_A      |  0   |  0.25      |   0     | 60
 *   2     | C       | 16     | drums_C      | 32   | 16.75      | -12     | 64
 *   3     | C Copy  | 32     | (new id)     | 32   | 32.75      | -12     | 64
 *   4     | B       | 48     | drums_B      | 16   | 48.5       |  -6     | 62
 *   5     | D       | 64     | drums_D      | 48   | 65.0       | -18     | 65
 *
 * Undo twice must give back the original song exactly and the original audio
 * (impulses at 0.25, 16.5, 32.75, 49.0 with gains 0, -6, -12, -18 dB).
 *
 * Resource cost: one temporary 64-beat (32 s) 16-bit mono WAV, about 2.8 MiB;
 * renders cover only short windows around each impulse. No threads or sleeps.
 */
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <engine/OfflineRenderService.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <state/SectionCommands.h>
#include <state/UndoStack.h>

using namespace MusiqueBox;
using Catch::Approx;

namespace {

constexpr double kRate = 44100.0;
constexpr double kSecondsPerBeat = 0.5; // 120 BPM

struct TempSong {
    TempSong() {
        root = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("ToccoTest_F59s2_" + juce::Uuid().toString());
        REQUIRE(root.createDirectory());
    }
    ~TempSong() { root.deleteRecursively(); }
    juce::File root;
};

int sampleAtBeat(double beat) { return static_cast<int>(std::lround(beat * kSecondsPerBeat * kRate)); }

juce::File writeImpulses(const juce::File& root) {
    const int samples = sampleAtBeat(64.0);
    juce::AudioBuffer<float> audio(1, samples);
    audio.clear();
    for (double beat : {0.25, 16.5, 32.75, 49.0}) audio.setSample(0, sampleAtBeat(beat), 1.0f);
    const auto file = root.getChildFile("impulses.wav");
    juce::WavAudioFormat wav;
    auto writer = std::unique_ptr<juce::AudioFormatWriter>(
        wav.createWriterFor(file.createOutputStream().release(), kRate, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);
    REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, samples));
    return file;
}

void addSection(ProjectState& song, Track& drums, Track& keys, const std::string& name, double start,
                int pitch, float gainDb, const juce::File& wav) {
    song.sections.push_back({name, name, start, 16.0});
    Region audio; audio.id = "drums_" + name; audio.type = RegionType::Audio; audio.name = name;
    audio.startBeat = start; audio.lengthBeats = 16.0; audio.clipStartBeat = start;
    audio.fileReference = wav.getFullPathName().toStdString();
    drums.regions.push_back(audio);
    drums.automationLanes.front().points.push_back({"ap_" + name + "_in", start, gainDb, "linear"});
    drums.automationLanes.front().points.push_back({"ap_" + name + "_out", start + 15.0, gainDb, "linear"});
    Region midi; midi.id = "keys_" + name; midi.type = RegionType::Midi; midi.startBeat = start; midi.lengthBeats = 16.0;
    MidiNote note; note.id = "n_" + name; note.pitch = pitch; note.lengthBeats = 1.0;
    midi.midiNotes.push_back(note);
    keys.regions.push_back(midi);
}

/** The song the way Tocco holds a song it has opened: loading gives every region
    its first take and sorts the arrangement. Undo restores that loaded form, so
    "Undo gives back the original" must compare against it. */
ProjectState asLoaded(const ProjectState& song) {
    ProjectState loaded;
    REQUIRE(deserializeProject(serializeProject(song, 0.0, false), loaded));
    loaded.projectFilePath = song.projectFilePath;
    loaded.sandboxProjectRoot = song.sandboxProjectRoot;
    std::string error;
    REQUIRE(canonicalizeArrangementState(loaded, error));
    return loaded;
}

ProjectState fourSections(const TempSong& temp) {
    const auto wav = writeImpulses(temp.root);
    ProjectState song; song.bpm = 120.0;
    song.projectFilePath = temp.root.getChildFile("song.tocco").getFullPathName().toStdString();
    song.sandboxProjectRoot = temp.root.getFullPathName().toStdString();
    Track drums; drums.id = "drums"; drums.name = "Drums"; drums.type = TrackType::Audio;
    drums.automationLanes.push_back({"volume", {}});
    Track keys; keys.id = "keys"; keys.name = "Keys"; keys.type = TrackType::Midi;
    addSection(song, drums, keys, "A", 0.0, 60, 0.0f, wav);
    addSection(song, drums, keys, "B", 16.0, 62, -6.0f, wav);
    addSection(song, drums, keys, "C", 32.0, 64, -12.0f, wav);
    addSection(song, drums, keys, "D", 48.0, 65, -18.0f, wav);
    song.tracks = {drums, keys};
    song.nextSectionId = 1; song.nextRegionId = 100; song.nextAutomationPointId = 100;
    return asLoaded(song);
}

/** Peak position (beats) and level (dB) of the drums track in a short window. */
std::pair<double, double> impulseNear(const ProjectState& song, double beat) {
    OfflineRenderParams params;
    params.startBeat = beat - 0.125; params.endBeat = beat + 0.125;
    params.sampleRate = static_cast<int>(kRate);
    params.targetTrackOrBusId = "drums"; params.includeMasterChain = false;
    const auto result = OfflineRenderService::renderToBuffer(song, params);
    REQUIRE(result.success);
    int peakAt = 0; float peak = 0.0f;
    for (int i = 0; i < result.buffer.getNumSamples(); ++i)
        if (std::abs(result.buffer.getSample(0, i)) > peak) { peak = std::abs(result.buffer.getSample(0, i)); peakAt = i; }
    return {params.startBeat + peakAt / (kSecondsPerBeat * kRate), juce::Decibels::gainToDecibels(peak, -200.0f)};
}

void requireImpulse(const ProjectState& song, double beat, double gainDb) {
    const auto [at, db] = impulseNear(song, beat);
    CHECK(at == Approx(beat).margin(2.0 / (kSecondsPerBeat * kRate))); // within two samples
    CHECK(db == Approx(gainDb).margin(0.1));
}

const Region& regionAt(const ProjectState& song, const std::string& trackId, double start) {
    for (const auto& t : song.tracks) if (t.id == trackId)
        for (const auto& r : t.regions) if (std::abs(r.startBeat - start) < 1e-9) return r;
    FAIL("no region on " << trackId << " at beat " << start);
    return song.tracks.front().regions.front();
}

std::string snapshot(const ProjectState& song) { return serializeProject(song, 0.0, false); }

} // namespace

TEST_CASE("F59 s2: move C before B then duplicate C matches the hand-written table", "[f59s2][sections]") {
    TempSong temp;
    auto song = fourSections(temp);
    const auto original = snapshot(song);
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<ReorderSectionCommand>("C", "B", CrossingPolicy::Refuse), song));
    std::string copyId;
    REQUIRE(stack.executeCommand(std::make_unique<InsertSectionCopyCommand>("C", CrossingPolicy::Refuse), song, &copyId));

    struct Row { std::string section; double start; std::string drumsId; double clip; int pitch; };
    const std::vector<Row> table = {
        {"A", 0, "drums_A", 0, 60}, {"C", 16, "drums_C", 32, 64}, {copyId, 32, "", 32, 64},
        {"B", 48, "drums_B", 16, 62}, {"D", 64, "drums_D", 48, 65}};
    REQUIRE(song.sections.size() == table.size());
    for (size_t i = 0; i < table.size(); ++i) {
        INFO("row " << i + 1);
        CHECK(song.sections[i].id == table[i].section);
        CHECK(song.sections[i].startBeat == Approx(table[i].start));
        const auto& drums = regionAt(song, "drums", table[i].start);
        if (!table[i].drumsId.empty()) CHECK(drums.id == table[i].drumsId);
        else CHECK(drums.id.rfind("drums_", 0) != 0); // the copy has its own identity
        CHECK(drums.clipStartBeat == Approx(table[i].clip));
        CHECK(drums.fileReference == regionAt(song, "drums", 0).fileReference); // media stays shared
        CHECK(regionAt(song, "keys", table[i].start).midiNotes.front().pitch == table[i].pitch);
    }
    // Automation travelled with its section (original ids, new beats).
    auto pointBeat = [&](const std::string& id) {
        for (const auto& p : song.tracks[0].automationLanes[0].points) if (p.id == id) return p.beat;
        return -1.0;
    };
    CHECK(pointBeat("ap_C_in") == Approx(16.0));
    CHECK(pointBeat("ap_B_in") == Approx(48.0));
    CHECK(pointBeat("ap_D_out") == Approx(79.0));
    // The audio, rendered by the production renderer, follows the table.
    requireImpulse(song, 0.25, 0.0);
    requireImpulse(song, 16.75, -12.0);
    requireImpulse(song, 32.75, -12.0);
    requireImpulse(song, 48.5, -6.0);
    requireImpulse(song, 65.0, -18.0);

    REQUIRE(stack.undo(song));
    REQUIRE(stack.undo(song));
    CHECK(snapshot(song) == original);
    requireImpulse(song, 0.25, 0.0);
    requireImpulse(song, 16.5, -6.0);
    requireImpulse(song, 32.75, -12.0);
    requireImpulse(song, 49.0, -18.0);
}

TEST_CASE("F59 s2: a region crossing a section edge is never cut silently", "[f59s2][sections]") {
    TempSong temp;
    auto song = fourSections(temp);
    Region pad; pad.id = "pad"; pad.name = "Pad"; pad.type = RegionType::Midi; pad.startBeat = 24.0; pad.lengthBeats = 16.0;
    song.tracks[1].regions.push_back(pad); // B/C edge at 32 runs through it
    song = asLoaded(song);
    UndoStack stack;

    const auto preview = previewSectionEdit(song, {16.0, 32.0, 48.0}, false);
    CHECK(preview.crossingRegionIds == std::vector<std::string>{"pad"});
    CHECK(preview.trackIds == std::vector<std::string>{"drums", "keys"});

    const auto before = snapshot(song);
    REQUIRE_FALSE(stack.executeCommand(std::make_unique<ReorderSectionCommand>("C", "B", CrossingPolicy::Refuse), song));
    CHECK(stack.getLastErrorMsg().find("'Pad (Keys)'") != std::string::npos);
    CHECK(snapshot(song) == before);

    REQUIRE(stack.executeCommand(std::make_unique<ReorderSectionCommand>("C", "B", CrossingPolicy::SplitAtBoundaries), song));
    // Pad's B half (24..32) moves with B to 40..48; its C half (32..40) moves with C to 16..24.
    CHECK(regionAt(song, "keys", 40.0).lengthBeats == Approx(8.0));
    CHECK(regionAt(song, "keys", 40.0).id == "pad");
    CHECK(findRegion(song, "keys_C").second->startBeat == Approx(16.0));
    int halvesAt16 = 0;
    for (const auto& r : song.tracks[1].regions)
        if (r.id != "keys_C" && std::abs(r.startBeat - 16.0) < 1e-9 && std::abs(r.lengthBeats - 8.0) < 1e-9) ++halvesAt16;
    CHECK(halvesAt16 == 1); // the split-off half of Pad travelled with C
    REQUIRE(stack.undo(song));
    CHECK(snapshot(song) == before);
}

TEST_CASE("F59 s2: reorder refusals are actionable and stale ids are named", "[f59s2][sections]") {
    TempSong temp;
    auto song = fourSections(temp);
    UndoStack stack;
    auto refused = [&](std::unique_ptr<Command> c, const std::string& word) {
        const auto before = snapshot(song);
        REQUIRE_FALSE(stack.executeCommand(std::move(c), song));
        CHECK(stack.getLastErrorMsg().find(word) != std::string::npos);
        CHECK(snapshot(song) == before);
    };
    refused(std::make_unique<ReorderSectionCommand>("Z", "B", CrossingPolicy::Refuse), "'Z'");
    refused(std::make_unique<ReorderSectionCommand>("C", "Q", CrossingPolicy::Refuse), "'Q'");
    refused(std::make_unique<ReorderSectionCommand>("C", "C", CrossingPolicy::Refuse), "already");
    refused(std::make_unique<ReorderSectionCommand>("B", "C", CrossingPolicy::Refuse), "already");
    refused(std::make_unique<InsertSectionCopyCommand>("nope", CrossingPolicy::Refuse), "'nope'");
    // Moving to the end is "before nothing".
    REQUIRE(stack.executeCommand(std::make_unique<ReorderSectionCommand>("A", "", CrossingPolicy::Refuse), song));
    CHECK(song.sections.back().id == "A");
    CHECK(song.sections.back().startBeat == Approx(48.0));
    CHECK(regionAt(song, "drums", 48.0).id == "drums_A");
}

TEST_CASE("F59 s2: a locked track stops the whole section edit", "[f59s2][sections][lock]") {
    TempSong temp;
    auto song = fourSections(temp);
    song.tracks[1].editLocked = true;
    UndoStack stack;
    const auto before = snapshot(song);
    REQUIRE_FALSE(stack.executeCommand(std::make_unique<ReorderSectionCommand>("C", "B", CrossingPolicy::Refuse), song));
    CHECK(stack.getLastErrorMsg().find("locked") != std::string::npos);
    CHECK(snapshot(song) == before);
}
