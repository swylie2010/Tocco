/** F65 stage 2 -- the drummer follows a named part, and says how sure it is.
 *
 * Spec F65 stage 2: "A follower can take rhythmic cues from a named MIDI/audio
 * track with a visible source/range and confidence ... unsupported/noisy analysis
 * reports uncertainty rather than silently choosing ... Changes to source revision
 * invalidate dependent previews. Independent onset fixtures specify straight
 * eighths, a 2:1 swung subdivision, protected backbeats and two fill boundaries."
 * And: "Remove the follower's production onset input and require the named
 * protected-accent proof to fail."
 *
 * The rule under test (DrummerFollower.h): the kick plays where the part has its
 * strong hits, never on beats 2 and 4, which stay the snare's; hats/ride accent
 * where the part hits; a swung part swings the drummer.
 *
 * Every expected beat below is written from the musical description of the
 * fixture, not from the follower's arithmetic.
 *
 * Cost: in-memory songs; one 8-second mono WAV written to a temp folder.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <state/DrummerFollower.h>
#include <state/UndoStack.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <random>

using namespace MusiqueBox;

namespace {

/** A song: a drummer track (one empty region) and a MIDI part to follow. */
ProjectState songWith(const std::vector<MidiNote>& part, double beats = 32.0, const std::string& style = "pop_rock") {
    ProjectState song;
    song.bpm = 120;
    Track bass; bass.id = "bass"; bass.name = "Bass"; bass.type = TrackType::Midi;
    Region b; b.id = "b"; b.type = RegionType::Midi; b.lengthBeats = beats; b.midiNotes = part;
    bass.regions = {b};
    Track drums; drums.id = "drums"; drums.name = "Drums"; drums.type = TrackType::Drummer;
    drummer_cmd::applyStyle(drums, style);
    drums.drummerFills = 0.0f;
    Region d; d.id = "d"; d.type = RegionType::Midi; d.lengthBeats = beats;
    drums.regions = {d};
    song.tracks = {bass, drums};
    return song;
}

/** Notes at the given beats in every bar of `bars`; `strong` beats louder than the rest. */
std::vector<MidiNote> perBar(const std::vector<double>& beats, const std::vector<double>& strong, int bars) {
    std::vector<MidiNote> notes;
    for (int bar = 0; bar < bars; ++bar)
        for (double b : beats) {
            const bool loud = std::find(strong.begin(), strong.end(), b) != strong.end();
            notes.push_back({"p" + std::to_string(notes.size()), 40, bar * 4.0 + b, 0.25, loud ? 0.95f : 0.4f});
        }
    return notes;
}

std::vector<MidiNote> followAndGenerate(ProjectState& song) {
    DrummerDirectionChange follow; follow.followTrackId = "bass";
    REQUIRE(SetDrummerDirectionCommand(nullptr, "drums", follow).execute(song));
    GenerateDrummerPatternCommand gen(nullptr, "drums", "d", 0.0, 32.0);
    REQUIRE(gen.execute(song));
    INFO(gen.getResultMessage());
    return findTrack(song, "drums")->regions[0].midiNotes;
}

bool hasNote(const std::vector<MidiNote>& notes, int key, double beat) {
    return std::any_of(notes.begin(), notes.end(), [&](const MidiNote& n) { return n.pitch == key && std::abs(n.startBeat - beat) < 1e-6; });
}

/** THE PROTECTED-ACCENT PROOF: every accent of the part off the backbeat has a kick under
    it, and every backbeat (beats 2 and 4) has its snare and no kick. Returns what failed. */
std::string protectedAccentProof(const std::vector<MidiNote>& drums, const std::vector<double>& accents, int bars) {
    for (int bar = 0; bar < bars; ++bar) {
        for (double a : accents)
            if (!hasNote(drums, 36, bar * 4.0 + a)) return "no kick under the part's accent at beat " + std::to_string(bar * 4.0 + a);
        for (double back : {1.0, 3.0}) {
            if (!hasNote(drums, 38, bar * 4.0 + back)) return "backbeat snare missing at " + std::to_string(bar * 4.0 + back);
            if (hasNote(drums, 36, bar * 4.0 + back)) return "a followed kick landed on the backbeat at " + std::to_string(bar * 4.0 + back);
        }
    }
    return {};
}

/** A mono WAV with a short click at each beat position (120 BPM: half a second per beat). */
juce::File clickTrack(const std::vector<double>& beats, double seconds) {
    const auto file = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("f65_follow_clicks.wav");
    file.deleteFile();
    const int rate = 44100;
    juce::AudioBuffer<float> buffer(1, static_cast<int>(rate * seconds));
    buffer.clear();
    std::mt19937 noise(7);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    for (double b : beats) {
        const int at = static_cast<int>(b * 0.5 * rate);
        for (int i = 0; i < rate / 50 && at + i < buffer.getNumSamples(); ++i)
            buffer.setSample(0, at + i, 0.8f * unit(noise) * std::exp(-i / (rate * 0.004f)));
    }
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> out(file.createOutputStream().release());
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(out.get(), rate, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);
    out.release();
    REQUIRE(writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples()));
    return file;
}

} // namespace

TEST_CASE("F65 s2: straight eighths -- the kick takes the part's accents, the backbeat stays", "[f65][f65_s2][rule25]") {
    // An eighth-note bass line accented on 1, the and-of-2 and the and-of-3.
    const std::vector<double> accents{0.0, 1.5, 2.5};
    ProjectState song = songWith(perBar({0, .5, 1, 1.5, 2, 2.5, 3, 3.5}, accents, 8));
    const auto drums = followAndGenerate(song);
    CHECK(protectedAccentProof(drums, accents, 8).empty());
    const auto& take = findTrack(song, "drums")->regions[0].takes.back();
    CHECK(take.drummerRecipe.followTrackId == "bass");
    CHECK(take.drummerRecipe.followStartBeat == 0.0);       // the range it listened to
    CHECK(take.drummerRecipe.followEndBeat == 32.0);
    CHECK_FALSE(take.drummerRecipe.followRevision.empty());
}

TEST_CASE("F65 s2: removing the follower's onset input makes the protected-accent proof fail", "[f65][f65_s2][reachability]") {
    // Same fixture; the production generator called WITHOUT the follower's reading -- the
    // one input the follow route adds. The proof must fail, for the accent reason.
    const std::vector<double> accents{0.0, 1.5, 2.5};
    ProjectState song = songWith(perBar({0, .5, 1, 1.5, 2, 2.5, 3, 3.5}, accents, 8));
    auto recipe = DrummerPatternEngine::recipeFromTrack(*findTrack(song, "drums"));
    int id = 1;
    const auto withoutInput = DrummerPatternEngine::generate(recipe, 32.0, 4, id, false, nullptr).notes;
    const auto failure = protectedAccentProof(withoutInput, accents, 8);
    CHECK(failure.find("no kick under the part's accent") == 0);
}

TEST_CASE("F65 s2: a 2:1 swung part swings the drummer to two-thirds of the beat", "[f65][f65_s2][rule25]") {
    // Swung eighths: each off-beat sits two-thirds of the way through the beat.
    std::vector<double> swungBeats;
    for (int beat = 0; beat < 4; ++beat) { swungBeats.push_back(beat); swungBeats.push_back(beat + 2.0 / 3.0); }
    ProjectState song = songWith(perBar(swungBeats, {}, 8), 32.0, "straight_acoustic");
    const auto reading = readFollowedPart(song, *findTrack(song, "bass"), 0.0, 32.0, 0.0);
    REQUIRE(reading.refusal.empty());
    CHECK(reading.swing == Catch::Approx(1.0).margin(1e-6));
    CHECK(reading.confidence == Catch::Approx(1.0));
    const auto drums = followAndGenerate(song);
    int offBeatHats = 0;
    for (const auto& n : drums) {
        if (n.pitch != 42) continue;
        const double frac = n.startBeat - std::floor(n.startBeat);
        if (frac < 0.01) continue;
        CHECK(frac == Catch::Approx(2.0 / 3.0).margin(1e-6));
        ++offBeatHats;
    }
    CHECK(offBeatHats > 0);
}

TEST_CASE("F65 s2: a part that hits hard on 2 and 4 does not move the backbeat", "[f65][f65_s2][rule25]") {
    ProjectState song = songWith(perBar({0, 1, 2, 3}, {0, 1, 2, 3}, 8));
    const auto drums = followAndGenerate(song);
    CHECK(protectedAccentProof(drums, {0.0, 2.0}, 8).empty());
}

TEST_CASE("F65 s2: across two fill boundaries the follower never plays inside a fill", "[f65][f65_s2]") {
    // 16 bars with "some fills": fills in the last beat of bar 8 and of bar 16.
    ProjectState song = songWith(perBar({0, .5, 1, 1.5, 2, 2.5, 3, 3.5}, {0, 1.5, 2.5, 3.5}, 16), 64.0);
    findTrack(song, "drums")->drummerFills = 0.5f;
    DrummerDirectionChange follow; follow.followTrackId = "bass";
    REQUIRE(SetDrummerDirectionCommand(nullptr, "drums", follow).execute(song));
    REQUIRE(GenerateDrummerPatternCommand(nullptr, "drums", "d", 0.0, 64.0).execute(song));
    const auto& notes = findTrack(song, "drums")->regions[0].midiNotes;
    for (double fillStart : {31.0, 63.0}) {
        CHECK_FALSE(hasNote(notes, 36, fillStart + 0.5));   // the part's and-of-4 accent: the fill has it
        bool fillPlayed = false;
        for (const auto& n : notes) if (n.startBeat >= fillStart && n.startBeat < fillStart + 1 && n.pitch != 36 && n.pitch != 42) fillPlayed = true;
        CHECK(fillPlayed);
    }
    CHECK(hasNote(notes, 36, 3.5));    // the same accent outside a fill IS followed
    for (const auto& n : notes) CHECK(n.startBeat < 64.0);
}

TEST_CASE("F65 s2: following is repeatable -- same part, same seed, same notes", "[f65][f65_s2]") {
    ProjectState a = songWith(perBar({0, .5, 1.5, 2.5, 3}, {0, 1.5, 2.5}, 8));
    ProjectState b = a;
    const auto first = followAndGenerate(a), second = followAndGenerate(b);
    REQUIRE(first.size() == second.size());
    for (size_t i = 0; i < first.size(); ++i) {
        CHECK(first[i].pitch == second[i].pitch);
        CHECK(first[i].startBeat == second[i].startBeat);
        CHECK(first[i].velocity == second[i].velocity);
    }
}

TEST_CASE("F65 s2: a part with no clear rhythm is not followed, and the number says why", "[f65][f65_s2]") {
    std::mt19937 rng(11);
    std::uniform_real_distribution<double> anywhere(0.0, 32.0);
    std::vector<MidiNote> scattered;
    for (int i = 0; i < 40; ++i) scattered.push_back({"x" + std::to_string(i), 50, anywhere(rng), 0.2, 0.8f});
    ProjectState song = songWith(scattered);
    const auto reading = readFollowedPart(song, *findTrack(song, "bass"), 0.0, 32.0, 0.0);
    CHECK(reading.confidence < kFollowMinConfidence);
    CHECK(reading.refusal.find("% of its hits sit on the beat grid") != std::string::npos);

    DrummerDirectionChange follow; follow.followTrackId = "bass";
    REQUIRE(SetDrummerDirectionCommand(nullptr, "drums", follow).execute(song));
    GenerateDrummerPatternCommand gen(nullptr, "drums", "d", 0.0, 32.0);
    REQUIRE(gen.execute(song));   // the drummer still plays -- its own pattern
    CHECK(gen.getResultMessage().find("Not following Bass") == 0);
    CHECK_FALSE(findTrack(song, "drums")->regions[0].midiNotes.empty());
}

TEST_CASE("F65 s2: too few hits, and a missing part, are named", "[f65][f65_s2]") {
    ProjectState song = songWith({{"a", 40, 0.0, .25, .9f}, {"b", 40, 2.0, .25, .9f}});
    CHECK(readFollowedPart(song, *findTrack(song, "bass"), 0.0, 32.0, 0.0).refusal.find("too few") != std::string::npos);
    DrummerDirectionChange gone; gone.followTrackId = "no_such_track";
    REQUIRE(SetDrummerDirectionCommand(nullptr, "drums", gone).execute(song));
    GenerateDrummerPatternCommand gen(nullptr, "drums", "d", 0.0, 32.0);
    CHECK_FALSE(gen.execute(song));
    CHECK(gen.getErrorMessage().find("Follow track not found") == 0);
}

TEST_CASE("F65 s2: a recorded part is followed from its attacks", "[f65][f65_s2]") {
    // Clicks on 1, the and-of-2 and 3 of four bars at 120 BPM.
    std::vector<double> beats;
    for (int bar = 0; bar < 4; ++bar) for (double b : {0.0, 1.5, 2.0}) beats.push_back(bar * 4.0 + b);
    const auto wav = clickTrack(beats, 8.5);
    ProjectState song = songWith({}, 16.0);
    // A song reads recordings only from inside its own folder (R26-16), as a real take is.
    song.sandboxProjectRoot = wav.getParentDirectory().getFullPathName().toStdString();
    auto& source = *findTrack(song, "bass");
    source.type = TrackType::Audio;
    source.regions[0].type = RegionType::Audio;
    source.regions[0].fileReference = wav.getFullPathName().toStdString();
    const auto reading = readFollowedPart(song, source, 0.0, 16.0, 0.0);
    INFO(reading.refusal);
    REQUIRE(reading.refusal.empty());
    CHECK(reading.sourceKind == "audio");
    REQUIRE(reading.onsets.size() == beats.size());
    for (size_t i = 0; i < beats.size(); ++i) CHECK(reading.onsets[i].beat == Catch::Approx(beats[i]).margin(0.03));

    source.regions[0].loopOriginalBpm = 90.0;   // stretched from 90 to the song's 120: not mapped
    const auto stretched = readFollowedPart(song, source, 0.0, 16.0, 0.0);
    CHECK(stretched.refusal.find("time-stretched") != std::string::npos);
    wav.deleteFile();
}

TEST_CASE("F65 s2 review: only the stretch under the drum part is read -- mid-recording hits land where they are", "[f65][f65_s2]") {
    // A 40-second recording with clicks all through it; the drum part covers beats 33-48
    // only. Expected onsets: exactly the clicks inside that stretch, measured from the drum
    // part's start. A click 0.02 s before the stretch (beat 32.96) -- inside the bit read
    // ahead of it, and 0.27 s clear of the next click -- must not leak in as a first hit.
    std::vector<double> beats;
    for (int bar = 0; bar < 20; ++bar) for (double b : {0.0, 1.5, 2.0}) beats.push_back(bar * 4.0 + b);
    beats.push_back(32.96);
    std::sort(beats.begin(), beats.end());
    const auto wav = clickTrack(beats, 40.5);
    ProjectState song = songWith({}, 80.0);
    song.sandboxProjectRoot = wav.getParentDirectory().getFullPathName().toStdString();
    auto& source = *findTrack(song, "bass");
    source.type = TrackType::Audio;
    source.regions[0].type = RegionType::Audio;
    source.regions[0].fileReference = wav.getFullPathName().toStdString();
    const auto reading = readFollowedPart(song, source, 33.0, 48.0, 33.0);
    INFO(reading.refusal);
    REQUIRE(reading.refusal.empty());
    std::vector<double> expected;
    for (double b : beats) if (b >= 33.0 && b < 48.0) expected.push_back(b - 33.0);
    REQUIRE(reading.onsets.size() == expected.size());
    for (size_t i = 0; i < expected.size(); ++i) CHECK(reading.onsets[i].beat == Catch::Approx(expected[i]).margin(0.03));

    // A drum part longer than the bound is refused, named, before a sample is read.
    source.regions[0].lengthBeats = (kMaxFollowSeconds + 10.0) * 2.0;   // 120 BPM: two beats a second
    const auto refused = readFollowedPart(song, source, 0.0, source.regions[0].lengthBeats, 0.0);
    CHECK(refused.refusal.find("Split the drum part into sections") != std::string::npos);
    wav.deleteFile();
}

// HIDDEN ([.f65-follow-cost]); a measurement, not part of the suite. Review of 5efcacc,
// finding 2: the follow bound cited a cost nobody had measured. Writes a 10-minute
// stereo WAV (about 106 MB) to the temp folder, times following stretches of it, deletes it.
TEST_CASE("F65 s2 measurement: what following a recorded part costs, by length", "[.f65-follow-cost]") {
    const auto file = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("f65_follow_cost.wav");
    file.deleteFile();
    const int rate = 44100, seconds = 600;
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> out(file.createOutputStream().release());
        std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(out.get(), rate, 2, 16, {}, 0));
        REQUIRE(writer != nullptr);
        out.release();
        juce::AudioBuffer<float> second(2, rate);
        for (int s = 0; s < seconds; ++s) {
            second.clear();
            for (int beat = 0; beat < 2; ++beat)
                for (int i = 0; i < rate / 50; ++i)
                    for (int ch = 0; ch < 2; ++ch) second.setSample(ch, beat * rate / 2 + i, 0.6f * std::exp(-i / (rate * 0.004f)));
            REQUIRE(writer->writeFromAudioSampleBuffer(second, 0, rate));
        }
    }
    ProjectState song = songWith({}, seconds * 2.0);
    song.sandboxProjectRoot = file.getParentDirectory().getFullPathName().toStdString();
    auto& source = *findTrack(song, "bass");
    source.type = TrackType::Audio;
    source.regions[0].type = RegionType::Audio;
    source.regions[0].fileReference = file.getFullPathName().toStdString();
    // Measured 2026-10-16 with 590 s also in this list: 148.8 ms. That set the bound (300 s).
    for (double partSeconds : {16.0, 64.0, 120.0, 300.0}) {
        const auto startedAt = juce::Time::getMillisecondCounterHiRes();
        const auto reading = readFollowedPart(song, source, 0.0, partSeconds * 2.0, 0.0);
        const auto ms = juce::Time::getMillisecondCounterHiRes() - startedAt;
        INFO(reading.refusal);
        CHECK(reading.refusal.empty());
        std::printf("[follow-cost] %5.0f s of recording under the drum part: %7.1f ms, %zu hits\n", partSeconds, ms, reading.onsets.size());
    }
    CHECK_FALSE(readFollowedPart(song, source, 0.0, 590.0 * 2.0, 0.0).refusal.empty());   // past the bound: refused
    file.deleteFile();
    CHECK_FALSE(file.exists());
}

TEST_CASE("F65 s2: when the followed part changes, the take says it followed an older version", "[f65][f65_s2]") {
    ProjectState song = songWith(perBar({0, .5, 1.5, 2.5, 3}, {0, 1.5}, 8));
    followAndGenerate(song);
    const auto& take = findTrack(song, "drums")->regions[0].takes.back();
    CHECK_FALSE(followedPartChanged(song, take));
    findTrack(song, "bass")->regions[0].midiNotes[3].startBeat = 1.75;   // the bass player changes a note
    CHECK(followedPartChanged(song, findTrack(song, "drums")->regions[0].takes.back()));
    ProjectState reopened;
    REQUIRE(deserializeProject(serializeProject(song, 0.0, false), reopened));
    CHECK(findTrack(reopened, "drums")->regions[0].takes.back().drummerRecipe.followRevision == take.drummerRecipe.followRevision);
}
