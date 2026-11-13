/*
 * test_r38_token_costs.cpp -- reply sizes are a contract, not luck (R38, Claude2's 0.1.6 test).
 *
 * WHY: reading one 4:39 vocal cost an AI about 630,000 tokens: get_job pasted 24,002 pitch frames
 * (2.5 MB) and list_jobs pasted them again (N38, N39); hear_delivery spent 93% of 41 KB on tiny
 * breaks (N40); the preset list cost 800 characters a preset (N45); get_midi_notes cut a page at 100
 * without saying so (N53). Sowily: "There has got to be a way to deterministically get that in advance
 * and hand it off", so even "that poor weak home-based AI" can play. These tests drive a real
 * McpServer over its file channel (the reply checked is the reply a client gets) and hold each reply
 * under a budget, and they prove the long answer is still all there, page by page.
 */
#include <catch2/catch_test_macros.hpp>
#include "TestFixtures.h"
#include <agent/BriefReplies.h>
#include <agent/JobReply.h>
#include <agent/McpServer.h>
#include <agent/PlayingCheck.h>
#include <engine/DeliveryReading.h>
#include <engine/JobQueue.h>
#include <engine/PitchAnalyzer.h>
#include <engine/RecordingTempo.h>
#include <engine/SongCard.h>
#include <state/DrummerPatternEngine.h>
#include <theory/MusicalOperations.h>
#include <shadow/ShadowStateBuffer.h>
#include <state/CommandVocabulary.h>
#include <state/PitchTakeJobs.h>
#include <state/UndoStack.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <set>
#include <string>
#include <thread>

using namespace MusiqueBox;

namespace {

void setR38Env(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    if (*value) setenv(name, value, 1); else unsetenv(name);
#endif
}

/** A headless server whose file channel sits beside a scratch song, removed afterwards. */
struct R38Channel {
    ProjectState project;
    std::unique_ptr<AudioEngine> engineOwner = TestFixtures::makeEngine();
    ShadowStateBuffer shadow;
    UndoStack stack;
    juce::File projDir, respFile;
    std::unique_ptr<McpServer> server;
    int nextId = 100;

    explicit R38Channel(const char* folder) {
        setR38Env("TOCCO_IPC_IN_PROJECT", "1");
        projDir = juce::File::getCurrentWorkingDirectory().getChildFile(folder);
        projDir.deleteRecursively();
        projDir.getChildFile("mcp_ipc").createDirectory();
        project.projectFilePath = projDir.getChildFile("project.mbx").getFullPathName().toStdString();
        respFile = projDir.getChildFile("mcp_ipc").getChildFile("response.json");
        server = std::make_unique<McpServer>(project, *engineOwner, stack, shadow, true, true);
    }
    ~R38Channel() { server.reset(); projDir.deleteRecursively(); setR38Env("TOCCO_IPC_IN_PROJECT", ""); }

    /** One tools/call; returns the raw reply text exactly as a client would read it off the channel. */
    std::string callRaw(const std::string& tool, const std::string& argsJson = "{}") {
        respFile.deleteFile();
        server->processLine(R"({"jsonrpc":"2.0","id":)" + std::to_string(nextId++)
            + R"(,"method":"tools/call","params":{"name":")" + tool + R"(","arguments":)" + argsJson + "}}", true);
        return respFile.existsAsFile() ? respFile.loadFileAsString().toStdString() : std::string();
    }
    juce::var call(const std::string& tool, const std::string& argsJson = "{}") { return juce::JSON::parse(juce::String(callRaw(tool, argsJson))); }
    /** tools/list, as a client asks for it. */
    juce::var sendList() {
        respFile.deleteFile();
        server->processLine(R"({"jsonrpc":"2.0","id":)" + std::to_string(nextId++) + R"(,"method":"tools/list","params":{}})", true);
        return respFile.existsAsFile() ? juce::JSON::parse(respFile) : juce::var();
    }
};

/** The JSON object an AI reads inside a reply's first content block (or the reply's result when bare). */
juce::var answer(const juce::var& reply) {
    if (auto* blocks = reply["result"]["content"].getArray(); blocks && !blocks->isEmpty())
        return juce::JSON::parse((*blocks)[0]["text"].toString());
    return reply["result"];
}

/** True when the reply refuses (an error, or a result marked isError) and its words include `words`. */
bool refusedWith(const juce::var& reply, const std::string& words) {
    std::string message = reply["error"]["message"].toString().toStdString();
    if (auto* blocks = reply["result"]["content"].getArray(); blocks && static_cast<bool>(reply["result"]["isError"]))
        for (const auto& b : *blocks) message += b["text"].toString().toStdString();
    if (reply["result"].getDynamicObject() && reply["result"].getDynamicObject()->hasProperty("success")
        && !static_cast<bool>(reply["result"]["success"]))
        message += juce::JSON::toString(reply["result"]).toStdString();
    INFO(juce::JSON::toString(reply).toStdString());
    return message.find(words) != std::string::npos;
}

/** A pitch reading the size of Claude2's 4:39 vocal: 24,000 frames, 1,200 notes, a key reading. */
std::string bigPitchReading() {
    PitchProfile p; p.regionId = "rgn_1"; p.takeId = "take_1"; p.sampleRate = 44100;
    for (int i = 0; i < 24000; ++i) p.frames.push_back({i * 0.0116099773, i % 7 ? 220.123456789f : 0.0f, 0.87654321f});
    for (int i = 0; i < 1200; ++i)
        p.noteEvents.push_back({i * 0.23123456789, i % 10 ? 0.2123456789 : 0.03, 261.6, 60 + i % 12, 261.6, -7.123456789});
    auto v = p.toVar();
    juce::DynamicObject::Ptr key = new juce::DynamicObject();
    key->setProperty("known", true); key->setProperty("key", "C minor");
    v.getDynamicObject()->setProperty("key_reading", juce::var(key.get()));
    v.getDynamicObject()->setProperty("source_sha256", "abc123");
    return juce::JSON::toString(v, true).toStdString();
}

/** Puts a finished job with this answer on the shared queue (the one McpServer reads) and waits for it. */
std::string plantJob(const std::string& kind, const std::string& output) {
    const auto id = JobQueue::getSharedJobQueue().enqueue(kind, "R38 planted " + kind, 1,
        [output](auto, auto, std::string&, std::string& result) { result = output; return true; });
    Job job;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < deadline) {
        if (JobQueue::getSharedJobQueue().getJob(id, job) && job.status == JobStatus::Done) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(job.status == JobStatus::Done);
    return id;
}

} // namespace

TEST_CASE("R38 N38: get_job on a 2.5 MB pitch reading answers in under 3 KB, with the key first", "[r38]") {
    R38Channel ch("r38_get_job_pitch");
    const auto stored = bigPitchReading();
    REQUIRE(stored.size() > 2000000);   // the size Claude2 measured, so the test is about the real problem
    const auto id = plantJob("pitch_analyze", stored);
    const auto raw = ch.callRaw("get_job", R"({"job_id":")" + id + R"("})");
    INFO(raw.substr(0, 2000));
    CHECK(raw.size() < 3000);
    const auto a = answer(juce::JSON::parse(juce::String(raw)));
    CHECK(a["result"]["key_reading"]["key"].toString() == "C minor");
    CHECK(static_cast<int>(a["result"]["note_count"]) == 1200);
    CHECK(static_cast<int>(a["result"]["notes_under_50_ms"]) == 120);
    CHECK(static_cast<int>(a["result"]["frame_count"]) == 24000);
    CHECK(static_cast<juce::int64>(a["result_chars"]) == static_cast<juce::int64>(stored.size()));
    CHECK(a["more"].toString().contains("include=notes"));
    CHECK_FALSE(a.getDynamicObject()->hasProperty("result_ref"));   // never the 2.5 MB string
}

TEST_CASE("R38 N39: list_jobs never pastes a long answer; a short one (a path) is still shown", "[r38]") {
    R38Channel ch("r38_list_jobs");
    const auto big = plantJob("pitch_analyze", bigPitchReading());
    const auto shortJob = plantJob("export", "exports/mix.wav");
    const auto raw = ch.callRaw("list_jobs", R"({"limit":20})");
    CHECK(raw.size() < 8000);   // 20 status lines; 7 jobs were 2.56 MB before
    const auto jobs = answer(juce::JSON::parse(juce::String(raw)))["jobs"];
    bool sawBig = false, sawSmall = false;
    for (const auto& j : *jobs.getArray()) {
        if (j["job_id"].toString().toStdString() == big) {
            sawBig = true;
            CHECK_FALSE(j.getDynamicObject()->hasProperty("result_ref"));
            CHECK(j["result"].toString().contains("get_job job_id=" + juce::String(big)));
        }
        if (j["job_id"].toString().toStdString() == shortJob) { sawSmall = true; CHECK(j["result_ref"].toString() == "exports/mix.wav"); }
    }
    CHECK(sawBig);
    CHECK(sawSmall);
}

TEST_CASE("R38 N38: the notes and frames come in pages of one-line rows, and every page says where the next starts", "[r38]") {
    R38Channel ch("r38_rows");
    const auto id = plantJob("pitch_analyze", bigPitchReading());
    const auto notesRaw = ch.callRaw("get_job", R"({"job_id":")" + id + R"(","include":"notes"})");
    CHECK(notesRaw.size() < 8000);   // 200 notes; the old JSON spent ~180 characters on each
    const auto notes = answer(juce::JSON::parse(juce::String(notesRaw)));
    CHECK(static_cast<int>(notes["total"]) == 1200);
    CHECK(static_cast<int>(notes["next_offset"]) == 200);
    const auto rows = juce::StringArray::fromLines(notes["notes"].toString().trim());
    CHECK(rows.size() == 201);                       // a header, then 200 rows
    CHECK(rows[2] == "0.23 0.21 61 -7");             // the second note (row 0 is the header): rounded, in a row
    const auto last = answer(ch.call("get_job", R"({"job_id":")" + id + R"(","include":"notes","offset":1100})"));
    CHECK_FALSE(last.getDynamicObject()->hasProperty("next_offset"));   // the last page says so by having none
    const auto framesRaw = ch.callRaw("get_job", R"({"job_id":")" + id + R"(","include":"frames"})");
    CHECK(framesRaw.size() < 12000);
    CHECK(static_cast<int>(answer(juce::JSON::parse(juce::String(framesRaw)))["next_offset"]) == 400);
}

TEST_CASE("R38 N38: include=full pages join back to exactly the stored answer", "[r38]") {
    R38Channel ch("r38_full");
    const auto stored = bigPitchReading();
    const auto id = plantJob("pitch_analyze", stored);
    std::string joined;
    int offset = 0, pages = 0;
    for (; pages < 100; ++pages) {
        const auto a = answer(ch.call("get_job", R"({"job_id":")" + id + R"(","include":"full","offset":)"
                                                  + std::to_string(offset) + R"(,"limit":60000})"));
        joined += a["result_ref"].toString().toStdString();
        if (!a.getDynamicObject()->hasProperty("next_offset")) break;
        offset = static_cast<int>(a["next_offset"]);
    }
    CHECK(pages < 100);
    CHECK(joined == stored);   // nothing lost: the summary is a door, not a cut
}

TEST_CASE("R38 N38: a short answer is unchanged, so every caller that parses result_ref still can", "[r38]") {
    R38Channel ch("r38_small");
    const std::string json = R"({"status":"registered","id":"v1"})";
    const auto id = plantJob("version", json);
    CHECK(answer(ch.call("get_job", R"({"job_id":")" + id + R"("})"))["result_ref"].toString().toStdString() == json);
}

TEST_CASE("R38 N38: a long text answer gives its first page and says it was cut; a long JSON answer lists its fields", "[r38]") {
    R38Channel ch("r38_long_other");
    const auto text = plantJob("delivery_read", std::string(50000, 'a'));
    const auto t = answer(ch.call("get_job", R"({"job_id":")" + text + R"("})"));
    CHECK(t["result_ref"].toString().length() == static_cast<int>(jobreply::kPageChars));
    CHECK(static_cast<bool>(t["result_cut"]));
    CHECK(static_cast<int>(t["next_offset"]) == static_cast<int>(jobreply::kPageChars));
    std::string beats;
    for (int i = 0; i < 10000; ++i) beats += i ? ",1" : "1";
    const auto json = plantJob("song_analysis", R"({"tempo":132,"beats":[)" + beats + "]}");
    const auto j = answer(ch.call("get_job", R"({"job_id":")" + json + R"("})"));
    CHECK(static_cast<int>(j["result_fields"]["tempo"]) == 132);
    CHECK(j["result_fields"]["beats"].toString() == "10000 item(s)");
}

TEST_CASE("R38 N38: wrong page arguments are refused with a sentence, never guessed", "[r38]") {
    R38Channel ch("r38_refusals");
    const auto pitch = plantJob("pitch_analyze", bigPitchReading());
    const auto other = plantJob("export", std::string(20000, 'x'));
    CHECK(refusedWith(ch.call("get_job", R"({"job_id":")" + pitch + R"(","include":"everything"})"), "include must be one of"));
    CHECK(refusedWith(ch.call("get_job", R"({"job_id":")" + pitch + R"(","include":"notes","offset":-1})"), "offset must be 0 or more"));
    CHECK(refusedWith(ch.call("get_job", R"({"job_id":")" + pitch + R"(","include":"notes","limit":5000})"), "at most 2000 rows"));
    CHECK(refusedWith(ch.call("get_job", R"({"job_id":")" + other + R"(","include":"notes"})"), "only for a pitch reading"));
}

TEST_CASE("R38 N40: a phrase's breaks are counted on one line with the longest three; breaks=all lists every one", "[r38]") {
    DeliveryReading r;
    r.phrases.push_back({10.0, 40.0, -20, 0, ""});
    for (int i = 0; i < 40; ++i) {
        const double ms = i == 7 ? 260 : i == 21 ? 180 : i == 30 ? 150 : 60;
        r.moments.push_back({10.5 + i * 0.7, "the pitch drops out for " + std::to_string(int(ms)) + " ms while the voice keeps sounding", ms});
    }
    r.moments.push_back({12.0, "a long note (1.2 s) held straight (it moves about 4 cents each way)", 0});
    std::sort(r.moments.begin(), r.moments.end(), [](const auto& a, const auto& b) { return a.sec < b.sec; });
    const auto shortText = deliveryText(r);
    INFO(shortText);
    CHECK(shortText.find("40 breaks") != std::string::npos);
    CHECK(shortText.find("longest 3: 0:15.4 for 260 ms, 0:25.2 for 180 ms, 0:31.5 for 150 ms") != std::string::npos);
    CHECK(shortText.find("a long note (1.2 s)") != std::string::npos);    // other moments still have their own line
    CHECK(shortText.find("breaks=all") != std::string::npos);
    CHECK(shortText.size() < 1200);
    const auto all = deliveryText(r, true);
    size_t lines = 0;
    for (size_t at = 0; (at = all.find("the pitch drops out for ", at)) != std::string::npos; ++at) ++lines;
    CHECK(lines == 40);
}

TEST_CASE("R38 N45: the preset list is brief by default, and full detail is one word away", "[r38]") {
    juce::var catalogue = juce::JSON::parse(R"({"total":1,"items":[{"name":"Soft Piano","asset_id":"preset:soft","preset":"soft",
        "family":"piano","tags":["soft"],"type":"sampler","available":true,"unavailable_reason":"",
        "insert_chain":[{"type":"eq"},{"type":"reverb"}],"sfz_path":"a/very/long/path.sfz","audition_trim_db":-1.5}]})");
    briefPresetRows(catalogue);
    const auto row = catalogue["items"][0];
    CHECK(row["name"].toString() == "Soft Piano");
    CHECK(row["asset_id"].toString() == "preset:soft");
    CHECK_FALSE(row.getDynamicObject()->hasProperty("insert_chain"));
    CHECK_FALSE(row.getDynamicObject()->hasProperty("unavailable_reason"));   // ready: the reason is noise

    R38Channel ch("r38_presets");
    const auto brief = answer(ch.call("list_instrument_presets", R"({"limit":100})"));
    const auto full = answer(ch.call("list_instrument_presets", R"({"limit":100,"detail":"full"})"));
    const int count = brief["items"].getArray() ? brief["items"].getArray()->size() : 0;
    REQUIRE(count > 10);   // the shipped presets are there to measure
    const auto briefChars = juce::JSON::toString(brief, true).length(), fullChars = juce::JSON::toString(full, true).length();
    INFO("brief " << briefChars << " chars, full " << fullChars << " chars, " << count << " presets");
    CHECK(briefChars / count < 260);
    CHECK(fullChars > 3 * briefChars);
    CHECK(refusedWith(ch.call("list_instrument_presets", R"({"detail":"some"})"), "detail must be brief or full"));
}

TEST_CASE("R38 N53: get_midi_notes says when a page is cut: total, has_more, next_offset", "[r38]") {
    R38Channel ch("r38_midi_notes");
    Track t; t.id = "keys"; t.name = "Keys"; t.type = TrackType::Midi;
    Region r; r.id = "k1"; r.type = RegionType::Midi; r.lengthBeats = 600;
    for (int i = 0; i < 494; ++i) { MidiNote n; n.id = "n" + std::to_string(i); n.pitch = 60; n.startBeat = i; n.lengthBeats = 0.5; n.velocity = 0.7f; r.midiNotes.push_back(n); }
    t.regions.push_back(r);
    ch.project.tracks.push_back(t);
    const auto first = ch.call("get_midi_notes", R"({"track_id":"keys"})")["result"];
    CHECK(static_cast<int>(first["count"]) == 100);
    CHECK(static_cast<int>(first["total"]) == 494);
    CHECK(static_cast<bool>(first["has_more"]));
    CHECK(static_cast<int>(first["next_offset"]) == 100);
    CHECK(first["shown"].toString() == "100 of 494 shown, from 0");
    const auto last = ch.call("get_midi_notes", R"({"track_id":"keys","offset":400})")["result"];
    CHECK(static_cast<int>(last["count"]) == 94);
    CHECK_FALSE(static_cast<bool>(last["has_more"]));
}

// ---------------------------------------------------------------------------------------------
// R38 N41/N47: a recording's tempo is measured from its sound, and adopting it keeps its length.
// ---------------------------------------------------------------------------------------------
namespace {

/** Clicks (short noise bursts) at `bpm` from `firstBeat` seconds, every beat, for `seconds`. */
std::vector<float> clickTrack(double bpm, double firstBeat, double seconds, double rate) {
    std::vector<float> x(static_cast<size_t>(seconds * rate), 0.0f);
    juce::Random random(38);
    for (double t = firstBeat; t < seconds - 0.05; t += 60.0 / bpm)
        for (int i = 0; i < static_cast<int>(0.01 * rate); ++i)
            x[static_cast<size_t>(t * rate) + static_cast<size_t>(i)] +=
                0.5f * (random.nextFloat() * 2 - 1) * static_cast<float>(std::exp(-i / (0.002 * rate)));
    return x;
}

/** A sung-like line: tones that start on beats (some beats rest), each with its own pitch. */
std::vector<float> sungLine(double bpm, double firstBeat, double seconds, double rate) {
    std::vector<float> x(static_cast<size_t>(seconds * rate), 0.0f);
    const int pattern[] = {0, 3, 5, -1, 7, 5, 3, -1, 0, -1, 10, 7};
    int beat = 0;
    for (double t = firstBeat; t < seconds - 0.4; t += 60.0 / bpm, ++beat) {
        const int step = pattern[beat % 12];
        if (step < 0) continue;
        const double hz = 220.0 * std::pow(2.0, step / 12.0);
        const int len = static_cast<int>(0.32 * rate), attack = static_cast<int>(0.015 * rate);
        for (int i = 0; i < len; ++i) {
            const double env = std::min(1.0, i / static_cast<double>(attack)) * (1.0 - i / static_cast<double>(len));
            x[static_cast<size_t>(t * rate) + static_cast<size_t>(i)] +=
                static_cast<float>(0.4 * env * std::sin(2 * juce::MathConstants<double>::pi * hz * i / rate));
        }
    }
    return x;
}

/** Writes mono samples as a 16-bit wav. Side effects: writes the file. */
void writeMonoWav(const juce::File& file, const std::vector<float>& x, double rate) {
    juce::AudioBuffer<float> audio(1, static_cast<int>(x.size()));
    for (size_t i = 0; i < x.size(); ++i) audio.setSample(0, static_cast<int>(i), x[i]);
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(new juce::FileOutputStream(file), rate, 1, 16, {}, 0));
    REQUIRE(w);
    w->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
}

/** The job id an answer names after "get_job job_id=" ("" when it names none). */
std::string jobNamedIn(const std::string& text) {
    const auto at = text.find("get_job job_id=");
    std::string id;
    if (at == std::string::npos) return id;
    for (size_t i = at + 15; i < text.size() && (std::isalnum(static_cast<unsigned char>(text[i])) || text[i] == '_'); ++i) id += text[i];
    return id;
}

/** Waits for a job to finish (up to a minute). Output: its last snapshot. */
Job waitForJob(const std::string& id) {
    Job job;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (std::chrono::steady_clock::now() < deadline) {
        if (JobQueue::getSharedJobQueue().getJob(id, job) && job.status != JobStatus::Queued && job.status != JobStatus::Running) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return job;
}

} // namespace

TEST_CASE("R38 N41: a 132 BPM click track is measured at 132, steady, with its beat where it was planted", "[r38][r38_tempo]") {
    const auto r = measureRecordingTempo(clickTrack(132.0, 0.33, 150, 22050), 22050);
    INFO(tempoReadingSentence(r));
    REQUIRE(r.known);
    CHECK(std::abs(r.bpm - 132.0) <= 0.1);
    CHECK(r.steady);
    CHECK(r.perMinuteBpm.size() == 3);   // 2:30 read as three pieces
    const double period = 60.0 / 132.0;
    const double off = std::fmod(std::abs(r.firstBeatSec - 0.33), period);
    CHECK(std::min(off, period - off) < 0.015);   // the beat lands within 15 ms of a planted click
}

TEST_CASE("R38 N41: a sung-like line with rests is measured at its tempo, not the song's default", "[r38][r38_tempo]") {
    const auto r = measureRecordingTempo(sungLine(98.0, 1.1, 90, 22050), 22050);
    INFO(tempoReadingSentence(r));
    REQUIRE(r.known);
    CHECK((std::abs(r.bpm - 98.0) <= 0.3 || std::abs(r.otherBpm - 98.0) <= 0.3));
    CHECK(std::abs(r.bpm - 120.0) > 5);
}

TEST_CASE("R38 N41: silence and a held tone are 'not known', never a made-up tempo", "[r38][r38_tempo]") {
    const auto silent = measureRecordingTempo(std::vector<float>(22050 * 20, 0.0f), 22050);
    CHECK_FALSE(silent.known);
    CHECK(tempoReadingSentence(silent).find("could not measure") != std::string::npos);
    std::vector<float> tone(22050 * 20);
    for (size_t i = 0; i < tone.size(); ++i)
        tone[i] = 0.3f * static_cast<float>(std::sin(2 * juce::MathConstants<double>::pi * 220.0 * static_cast<double>(i) / 22050));
    CHECK_FALSE(measureRecordingTempo(tone, 22050).known);
    CHECK_FALSE(measureRecordingTempo(std::vector<float>(22050 * 5, 0.1f), 22050).known);   // under 8 s
}

TEST_CASE("R38 N41/N47: adopting a recording's tempo keeps its length in seconds and puts its beat on the grid; Undo puts it all back", "[r38][r38_tempo]") {
    auto engine = TestFixtures::makeEngine();
    ProjectState song; song.bpm = 120;
    Track t; t.id = "vox"; t.type = TrackType::Audio; t.isTimebaseMusical = false;
    Region r; r.id = "rgn_1"; r.type = RegionType::Audio; r.startBeat = 0;
    r.lengthBeats = 279.0 * 120 / 60;   // a 4:39 vocal, playing at its own speed, counted at 120
    r.loopBpmPolicy = "ignore"; r.loopOriginalBpm = 0;
    t.regions.push_back(r); song.tracks.push_back(t);
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<AdoptRecordingTempoCommand>(*engine, "rgn_1", 132.0, 0.33, true), song));
    const auto& after = song.tracks[0].regions[0];
    CHECK(song.bpm == 132.0);
    CHECK(std::abs(after.lengthBeats - 279.0 * 132 / 60) < 0.01);   // 613.8: the same 279 s, never 674
    CHECK(after.loopOriginalBpm == 132.0);
    const double beatLands = after.startBeat + 0.33 * 132 / 60;
    CHECK(std::abs(beatLands - std::round(beatLands)) < 1e-6);     // its beat sits on a grid beat
    CHECK(after.startBeat < 1.0);
    CHECK(stack.getLastResultMessage().find("Which beat starts a bar is not measured") != std::string::npos);
    REQUIRE(stack.undo(song));
    CHECK(song.bpm == 120.0);
    CHECK(song.tracks[0].regions[0].lengthBeats == 279.0 * 120 / 60);
    CHECK(song.tracks[0].regions[0].startBeat == 0.0);
    CHECK_FALSE(stack.executeCommand(std::make_unique<AdoptRecordingTempoCommand>(*engine, "rgn_1", 500.0, 0, true), song));
}

TEST_CASE("R38 N41: an AI's import with no known tempo plays at its own speed, and Tocco measures it by itself", "[r38][r38_tempo]") {
    R38Channel ch("r38_import_measures");
    const auto dir = ch.projDir.getChildFile("audio");
    REQUIRE(dir.createDirectory());
    const auto file = dir.getChildFile("vocal take.wav");   // no tempo in the name
    writeMonoWav(file, clickTrack(132.0, 0.33, 30, 22050), 22050);
    Track t; t.id = "vox"; t.name = "Vox"; t.type = TrackType::Audio; ch.project.tracks.push_back(t);
    const auto reply = ch.call("import_audio_file", R"({"track_id":"vox","start_beat":0,"file_path":")"
        + file.getFullPathName().replace("\\", "/").toStdString() + R"("})");
    const auto text = juce::JSON::toString(reply).toStdString();
    INFO(text);
    CHECK(text.find("plays at its own speed") != std::string::npos);
    CHECK(text.find("Tempo-locked") == std::string::npos);
    const auto id = jobNamedIn(text);
    REQUIRE_FALSE(id.empty());
    const auto job = waitForJob(id);
    REQUIRE(job.status == JobStatus::Done);
    const auto reading = juce::JSON::parse(juce::String(job.resultRef));
    CHECK(static_cast<bool>(reading["known"]));
    CHECK(std::abs(static_cast<double>(reading["bpm"]) - 132.0) <= 0.1);
    CHECK(job.resultRef.size() < 1000);
}

TEST_CASE("R38 N43: what_can_you_play names only tools and operations that exist, in about 2 KB", "[r38]") {
    R38Channel ch("r38_playing");
    // The door may carry the text as content or as the tool's created text; read the reply whole, as a client sees it.
    const auto text = ch.callRaw("what_can_you_play");
    INFO(text);
    CHECK(text.size() < 3500);   // the whole reply, JSON and all (it was about 6 KB, sent twice)
    CHECK(text.find("Write the skeleton") != std::string::npos);
    // R38: a plain-text answer went out twice (text and created_id), doubling its cost. Once only.
    CHECK(text.find("Write the skeleton", text.find("Write the skeleton") + 1) == std::string::npos);
    CHECK(text.find("0 section(s)") != std::string::npos);   // this song: no sections yet, and it says the first step
    std::set<std::string> names;
    const auto list = ch.sendList();
    REQUIRE(list["result"]["tools"].getArray() != nullptr);
    for (const auto& t : *list["result"]["tools"].getArray()) names.insert(t["name"].toString().toStdString());
    for (auto tool : playing::kTools) {
        INFO("names " << tool);
        CHECK(names.count(std::string(tool)) == 1);
        CHECK(text.find(std::string(tool)) != std::string::npos);
    }
    const auto ops = juce::JSON::toString(ch.call("list_musical_operations")).toStdString();
    for (auto op : playing::kOperations) {
        INFO("operation " << op);
        CHECK(ops.find(std::string(op)) != std::string::npos);
        CHECK(text.find(std::string(op)) != std::string::npos);
    }
}

TEST_CASE("R38 N55: a MIDI file's parts come in under their own names, and the reply names the file's instruments", "[r38]") {
    const auto dir = juce::File::getCurrentWorkingDirectory().getChildFile("r38_midi_names");
    dir.deleteRecursively();
    REQUIRE(dir.createDirectory());
    juce::MidiFile mf; mf.setTicksPerQuarterNote(480);
    const std::pair<const char*, int> parts[] = {{"Acoustic Grand Piano", 0}, {"Electric Bass (pick)", 34}};
    for (const auto& [name, program] : parts) {
        juce::MidiMessageSequence seq;
        seq.addEvent(juce::MidiMessage::textMetaEvent(3, name), 0);
        seq.addEvent(juce::MidiMessage::programChange(1, program), 0);
        seq.addEvent(juce::MidiMessage::noteOn(1, 48, 0.8f), 0);
        seq.addEvent(juce::MidiMessage::noteOff(1, 48), 480);
        seq.updateMatchedPairs();
        mf.addTrack(seq);
    }
    const auto file = dir.getChildFile("Keyboard.mid");
    { juce::FileOutputStream out(file); REQUIRE(out.openedOk()); mf.writeTo(out); }
    ProjectState song;
    Track t; t.id = "keys"; t.name = "Keyboard"; t.type = TrackType::Midi; song.tracks.push_back(t);
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<ImportMidiFileCommand>("keys", file.getFullPathName().toStdString(), 0.0, "", nullptr, "keep"), song));
    REQUIRE(song.tracks.size() == 2);
    CHECK(song.tracks[0].regions[0].name == "Acoustic Grand Piano");
    CHECK(song.tracks[1].name == "Electric Bass (pick)");   // not "Keyboard 2"
    const auto said = stack.getLastResultMessage();
    INFO(said);
    CHECK(said.find("made 2 parts") != std::string::npos);
    CHECK(said.find("Electric Bass (pick) (program 34)") != std::string::npos);
    dir.deleteRecursively();
}

namespace {
/** Every "pitch" value anywhere inside a var (edits nest their arguments). */
void collectPitches(const juce::var& v, std::multiset<int>& out) {
    if (auto* a = v.getArray()) { for (const auto& x : *a) collectPitches(x, out); return; }
    if (auto* o = v.getDynamicObject())
        for (const auto& p : o->getProperties()) {
            if (p.name.toString() == "pitch") out.insert(static_cast<int>(p.value));
            else collectPitches(p.value, out);
        }
}

/** Four held C2s (2 beats each) and the pitches the rhythm variants add with this pitch_motion. */
std::multiset<int> addedPitches(const char* motion) {
    OperationInput in; in.operation = "propose_rhythm_variants"; in.startBeat = 0; in.endBeat = 8; in.seed = 5;
    for (int i = 0; i < 4; ++i) {
        PassageNote n; n.noteId = "b" + std::to_string(i); n.regionId = "bass"; n.trackId = "trk_bass";
        n.regionStart = 0; n.regionLength = 8; n.start = i * 2.0; n.length = 2.0; n.pitch = 36;
        in.notes.push_back(n);
    }
    in.regions.push_back({"bass", "trk_bass", 0.0, 8.0});
    juce::DynamicObject::Ptr c = new juce::DynamicObject();
    c->setProperty("pulse_grid", 1.0); c->setProperty("density", 2.0);
    if (motion) c->setProperty("pitch_motion", motion);
    in.hardConstraints = juce::var(c.get());
    const auto out = runRhythmOperation(in);
    INFO(out.refusal);
    std::multiset<int> pitches;
    for (const auto& cand : out.candidates) collectPitches(cand.edits, pitches);
    return pitches;
}
} // namespace

TEST_CASE("R38 N52: rhythm variants can answer a root with its octave or fifth, not only repeat it", "[r38]") {
    const auto repeat = addedPitches(nullptr);
    CHECK(repeat.count(36) > 0);
    CHECK(repeat.count(43) == 0);
    const auto fifth = addedPitches("root_fifth");
    CHECK(fifth.count(43) > 0);    // G2: the fifth above C2
    const auto octave = addedPitches("octave");
    CHECK(octave.count(48) > 0);   // C3
    OperationInput bad; bad.operation = "propose_rhythm_variants"; bad.startBeat = 0; bad.endBeat = 4;
    juce::DynamicObject::Ptr c = new juce::DynamicObject();
    c->setProperty("pulse_grid", 1.0); c->setProperty("density", 2.0); c->setProperty("pitch_motion", "walk");
    bad.hardConstraints = juce::var(c.get());
    CHECK(runRhythmOperation(bad).refusal.find("pitch_motion") != std::string::npos);
}

TEST_CASE("R38: the song card says tempo, key, range, rests and moments in under 2 KB, and what to do about the tempo", "[r38]") {
    SongCardFacts f;
    f.label = "\"Vox\" (region rgn_1, take take_1)"; f.seconds = 279; f.songBpm = 120;
    f.tempo.known = true; f.tempo.bpm = 132.0; f.tempo.steady = true; f.tempo.firstBeatSec = 0.33; f.tempo.otherBpm = 66.0;
    f.key.known = true; f.key.best = "C minor"; f.key.runnerUp = "Eb major"; f.key.coreNotes = {"C", "Eb", "F", "G", "Bb"};
    f.lowestMidi = 55; f.highestMidi = 72;
    for (int i = 0; i < 14; ++i) f.delivery.phrases.push_back({i * 19.0, i * 19.0 + 15.0, -20, i == 5 ? 4.2 : (i == 0 ? -5.1 : 0.3), ""});
    for (int i = 0; i < 7; ++i) f.moments.push_back({74.0 + i * 20, "leaps up an octave"});
    const auto card = songCardText(f);
    INFO(card);
    CHECK(card.size() < 2000);
    CHECK(card.find("about 132.0 BPM, steady (or 66.0: half time") != std::string::npos);
    CHECK(card.find("adopt_recording_tempo bpm=132.00 first_beat_sec=0.330") != std::string::npos);   // the measurement's precision   // the song is at 120
    CHECK(card.find("C minor (runner-up Eb major); core notes C Eb F G Bb. Range G3 to C5 (the rarest") != std::string::npos);
    CHECK(card.find("Phrases: 14; the voice rests 13 time(s)") != std::string::npos);   // 4 s gaps, longer than a beat
    CHECK(card.find("Pushes most at 1:35.0 (4.2 dB)") != std::string::npos);
    CHECK(card.find("and 2 more") != std::string::npos);
    f.songBpm = 132.0;
    CHECK(songCardText(f).find("the song's tempo.") != std::string::npos);
    f.tempo.steady = false; f.tempo.perMinuteBpm = {132.0, 133.4, 135.1};
    const auto drifting = songCardText(f);
    CHECK(drifting.find("it changes speed (minute by minute 132.0 to 135.1)") != std::string::npos);
    CHECK(drifting.find("adopt_recording_tempo") == std::string::npos);   // no lock offered for a song that drifts
    f.tempo = TempoReading{}; f.tempo.why = "too few notes";
    CHECK(songCardText(f).find("Tempo: not measured steadily (too few notes)") != std::string::npos);
}

// Hidden: reads a REAL recording named by TOCCO_R38_REAL_VOCAL and prints what the tempo reader hears. Nothing is
// copied, kept or committed (his own audio never ships). Run: unit_tests "[.r38_real]" -s
TEST_CASE("R38 real vocal: the tempo reader on a recording named by TOCCO_R38_REAL_VOCAL", "[.r38_real]") {
    const char* path = std::getenv("TOCCO_R38_REAL_VOCAL");
    if (path == nullptr || *path == 0) { WARN("TOCCO_R38_REAL_VOCAL is not set; nothing read."); return; }
    const auto started = std::chrono::steady_clock::now();
    const auto r = measureFileTempo(path);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    WARN(tempoReadingSentence(r) << " confidence " << r.confidence << ", " << ms << " ms");
    CHECK(r.known);
}

// Hidden: the song card of the REAL recording named by TOCCO_R38_REAL_VOCAL (read in place, nothing kept).
TEST_CASE("R38 real vocal: the song card of a recording named by TOCCO_R38_REAL_VOCAL", "[.r38_real]") {
    const char* path = std::getenv("TOCCO_R38_REAL_VOCAL");
    if (path == nullptr || *path == 0) { WARN("TOCCO_R38_REAL_VOCAL is not set; nothing read."); return; }
    juce::ScopedJuceInitialiser_GUI gui;
    // The song "lives" beside the recording (a path only: nothing is written there), so the take is found as a
    // file in its own folder, the way an imported take is.
    const juce::File file(path);
    ProjectState song; song.bpm = 120;
    song.projectFilePath = file.getSiblingFile("r38-card-probe.tocco").getFullPathName().toStdString();
    Track track; track.id = "t1"; track.name = "Vocal"; track.type = TrackType::Audio;
    const auto ref = file.getFileName().toStdString();
    Region region; region.id = "r1"; region.type = RegionType::Audio; region.lengthBeats = 4; region.fileReference = ref;
    Take take; take.takeId = "take_1"; take.fileReference = ref; take.source = TakeSource::Recorded;
    region.takes.push_back(take); region.activeTakeId = "take_1";
    track.regions.push_back(region); song.tracks.push_back(track);
    std::string error;
    const auto id = enqueueSongCard(song, "r1", nullptr, error);
    INFO(error);
    REQUIRE_FALSE(id.empty());
    Job job;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(8);
    while (std::chrono::steady_clock::now() < deadline) {
        if (JobQueue::getSharedJobQueue().getJob(id, job) && job.status != JobStatus::Queued && job.status != JobStatus::Running) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    INFO(job.error);
    REQUIRE(job.status == JobStatus::Done);
    WARN(job.resultRef << "(" << job.resultRef.size() << " characters)");
    CHECK(job.resultRef.size() < 2000);
}

TEST_CASE("R38 step 15: the half_time style puts the snare on beat 3 only, the felt walk of slow soul", "[r38]") {
    auto& registry = DrummerCharacterRegistry::getInstance();
    registry.loadDefaultCharacters();
    const auto* style = registry.findCharacter("half_time");
    REQUIRE(style != nullptr);
    CHECK(registry.loadProblems().empty());   // the new file loads like the other eight
    const DrummerLane* snare = nullptr;
    for (const auto& lane : style->groove) if (lane.piece == DrumPiece::Snare) snare = &lane;
    REQUIRE(snare != nullptr);
    for (int step = 0; step < kDrummerStepsPerBar; ++step) {
        INFO("step " << step);
        CHECK((snare->steps[static_cast<size_t>(step)] > 0) == (step == 8));   // beat 3 is step 8 of 16
    }
}

// ---- outside review, 2026-11-11 ----
TEST_CASE("R38 review: a short clip is never 'steady', and free-time onsets are never offered as a steady tempo", "[r38][r38_tempo]") {
    const auto shortClip = measureRecordingTempo(clickTrack(120.0, 0.1, 12, 22050), 22050);
    INFO(tempoReadingSentence(shortClip));
    CHECK_FALSE(shortClip.steady);   // one piece of evidence is not "every minute agrees"
    CHECK(tempoReadingSentence(shortClip).find("too short to tell") != std::string::npos);
    std::vector<float> x(static_cast<size_t>(150 * 22050), 0.0f);
    juce::Random random(11);
    for (double t = 0.2; t < 149.5; t += 0.15 + random.nextDouble() * 0.9)   // onsets at random times: no beat
        for (int i = 0; i < 220; ++i) x[static_cast<size_t>(t * 22050) + static_cast<size_t>(i)] += 0.5f * (random.nextFloat() * 2 - 1);
    const auto loose = measureRecordingTempo(x, 22050);
    INFO(tempoReadingSentence(loose));
    CHECK_FALSE((loose.known && loose.steady));   // the person is asked only about a known, steady tempo
}

TEST_CASE("R38 review: adopting one tempo on a song that changes tempo is refused by name, nothing changed", "[r38][r38_tempo]") {
    auto engine = TestFixtures::makeEngine();
    ProjectState song; song.bpm = 120;
    song.tempoMap.events.push_back({"t1", 32.0, 90.0, TempoCurveType::Step});
    Track t; t.id = "vox"; t.type = TrackType::Audio;
    Region r; r.id = "rgn_1"; r.type = RegionType::Audio; r.lengthBeats = 100; t.regions.push_back(r); song.tracks.push_back(t);
    UndoStack stack;
    CHECK_FALSE(stack.executeCommand(std::make_unique<AdoptRecordingTempoCommand>(*engine, "rgn_1", 132.0, 0.0, true), song));
    CHECK(stack.getLastErrorMsg().find("changes tempo") != std::string::npos);
    CHECK(song.bpm == 120.0);
    CHECK(song.tracks[0].regions[0].lengthBeats == 100.0);
}

TEST_CASE("R38 review: a page smaller than one letter still moves forward", "[r38]") {
    R38Channel ch("r38_tiny_pages");
    const std::string text = std::string(13000, 'a') + "\xE2\x80\x94" + "end";   // an em dash (3 bytes) past the first page
    const auto id = plantJob("delivery_read", text);
    const auto a = answer(ch.call("get_job", R"({"job_id":")" + id + R"(","include":"full","offset":13000,"limit":1})"));
    CHECK(a["result_ref"].toString().toStdString() == "\xE2\x80\x94");
    CHECK(static_cast<int>(a["next_offset"]) == 13003);
    CHECK(refusedWith(ch.call("get_job", R"({"job_id":")" + id + R"(","include":"notes","offset":2000000000})"), "past the end"));
}
