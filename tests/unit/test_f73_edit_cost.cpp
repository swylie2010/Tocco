/* ---------------------------------------------------------------------------
   F73 -- what ONE edit costs in a big song, step by step.

   WHY THIS EXISTS. Probe 2 (2026-10-24) built the 255-track, 1,000-region song
   through the agent and every edit took about a second, growing with the song:
   duplicate_region median 1,044 ms (commands.csv). An edit there is: the
   command through the UndoStack (which serialises the whole song before AND
   after, for Undo), a full engine sync, and the song-health line. This file
   times each of those on the same shape of song, in-process, so the slow one
   can be named instead of guessed -- and, once repaired, it holds the line.

   The timing case is HIDDEN ([.f73-edit-cost]): it prints a table and its
   bounds are the spec's own 100 ms for an ordinary control. Run it by tag.

   COST (Rule 28). 255 distinct 0.2-s WAVs (~20 MB) in a private temp folder,
   deleted at the end. ~10-30 s depending on how slow the slow step is.
   --------------------------------------------------------------------------- */

#include <catch2/catch_test_macros.hpp>
#include <engine/AudioEngine.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <state/PathUtils.h>
#include <state/UndoStack.h>
#include <state/StateModels.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include "TestFixtures.h"

using namespace MusiqueBox;

namespace {

struct TempFolder {
    juce::File dir;
    TempFolder() {
        dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_f73_cost_" + juce::Uuid().toString());
        dir.createDirectory();
    }
    ~TempFolder() { dir.deleteRecursively(); }
};

juce::File writeShortFile(const juce::File& file, int index) {
    const int n = 9600; // 0.2 s at 48 kHz
    juce::AudioBuffer<float> buf(2, n);
    for (int i = 0; i < n; ++i) buf.setSample(0, i, 0.001f * static_cast<float>(index % 100)), buf.setSample(1, i, 0.0f);
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(new juce::FileOutputStream(file), 48000.0, 2, 16, {}, 0));
    REQUIRE(w != nullptr);
    REQUIRE(w->writeFromAudioSampleBuffer(buf, 0, n));
    return file;
}

/** The probe's song shape: 255 audio tracks, four regions each (1,020), across an hour. */
ProjectState bigSong(const TempFolder& tmp) {
    ProjectState song;
    song.bpm = 120.0;
    song.projectFilePath = tmp.dir.getChildFile("big.tocco").getFullPathName().toStdString();
    for (int t = 0; t < 255; ++t) {
        const auto file = writeShortFile(tmp.dir.getChildFile("s" + std::to_string(t) + ".wav"), t);
        Track track;
        track.id = "aud_" + std::to_string(t);
        track.name = "Source " + std::to_string(t);
        track.type = TrackType::Audio;
        for (int k = 0; k < 4; ++k) {
            Region r;
            r.id = "ar_" + std::to_string(t) + "_" + std::to_string(k);
            r.type = RegionType::Audio;
            r.fileReference = file.getFullPathName().toStdString();
            r.startBeat = 120.0 * ((t * 7 + k * 15) % 60);
            r.lengthBeats = 0.4;
            Take take;
            take.takeId = "take_" + r.id;
            take.fileReference = r.fileReference;
            r.takes.push_back(take);
            r.activeTakeId = take.takeId;
            track.regions.push_back(r);
        }
        song.tracks.push_back(track);
    }
    return song;
}

double timeMs(const std::function<void()>& step) {
    const auto t0 = std::chrono::steady_clock::now();
    step();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

} // namespace

TEST_CASE("F73: what one edit costs in a 255-track, 1,000-region song", "[.f73-edit-cost][f73]") {
    TempFolder tmp;
    auto song = bigSong(tmp);
    auto engine = TestFixtures::makeEngine();
    engine->prepareToPlay(48000.0, 480);
    UndoStack undo(100);
    std::string error;
    const double firstSync = timeMs([&] { REQUIRE(syncEngineTracks(song, *engine, &error)); });
    const double resync = timeMs([&] { REQUIRE(syncEngineTracks(song, *engine, &error)); });
    std::string json;
    const double serialise = timeMs([&] { json = serializeProject(song, 0.0, false); });
    const double health = timeMs([&] { (void)projectHealthLine(song); });
    int n = 0;
    const double duplicate = timeMs([&] {
        REQUIRE(undo.executeCommand(std::make_unique<DuplicateRegionCommand>("ar_0_0", "dup_" + std::to_string(n++), 7000.0), song));
    });
    const double undoOne = timeMs([&] { REQUIRE(undo.undo(song)); });
    // The pieces of one Undo snapshot (UndoStack.cpp musicalSnapshot), each on its own.
    ProjectState copy;
    const double copyMs = timeMs([&] { copy = song; });
    juce::var parsed;
    const double parseMs = timeMs([&] { parsed = juce::JSON::parse(juce::String(json)); });
    std::string compact;
    const double printMs = timeMs([&] { compact = juce::JSON::toString(parsed, true).toStdString(); });
    const double mute = timeMs([&] { REQUIRE(undo.executeCommand(std::make_unique<ToggleMuteCommand>("aud_9"), song)); });
    std::printf("[F73 edit cost] first sync %.1f ms, re-sync %.1f ms, serialise %.1f ms (%zu bytes), "
                "health line %.1f ms, duplicate through Undo %.1f ms, Undo %.1f ms, mute through Undo %.1f ms; "
                "snapshot pieces: copy %.1f ms, parse %.1f ms, compact print %.1f ms (%zu bytes)\n",
                firstSync, resync, serialise, json.size(), health, duplicate, undoOne, mute,
                copyMs, parseMs, printMs, compact.size());
    // A FULL history (past the 100-step limit, so every edit now drops the oldest step --
    // probe 5 found that path costing ~200 ms an edit), then the save and reopen of it.
    for (int i = 0; i < 110; ++i)
        REQUIRE(undo.executeCommand(std::make_unique<ToggleMuteCommand>("aud_" + std::to_string(i % 255)), song));
    const double muteFull = timeMs([&] { REQUIRE(undo.executeCommand(std::make_unique<ToggleMuteCommand>("aud_200"), song)); });
    std::printf("[F73 edit cost] mute with a full Undo history (drops the oldest step): %.1f ms\n", muteFull);
    const auto sidecar = tmp.dir.getChildFile("big.undo.json");
    const double saveHistory = timeMs([&] { REQUIRE(undo.saveToFile(sidecar.getFullPathName().toStdString(), song)); });
    UndoStack reloaded(100);
    std::string loadError;
    const double loadHistory = timeMs([&] {
        REQUIRE(reloaded.loadFromFile(sidecar.getFullPathName().toStdString(), song, loadError));
    });
    std::printf("[F73 edit cost] Undo history of %zu steps: saved in %.1f ms (%lld bytes), reopened in %.1f ms "
                "with %zu steps\n", undo.getUndoSize(), saveHistory, static_cast<long long>(sidecar.getSize()),
                loadHistory, reloaded.getUndoSize());
    // One ordinary edit -- the command and the sync after it -- inside the spec's 100 ms.
    CHECK(duplicate + resync + health < 100.0);
    CHECK(mute < 100.0);
    CHECK(muteFull < 100.0);
    CHECK(sidecar.getSize() < 64ll * 1024 * 1024);   // the loader's own limit
    CHECK(reloaded.getUndoSize() > 0);
    CHECK(saveHistory < 1000.0);   // a save of the biggest song does not freeze the window for seconds
}
