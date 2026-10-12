/**
 * test_r23_sitting3_the_check_that_checks.cpp
 *
 * R23 sitting 3 — "A self-test that tests, and a provenance file that is true."
 *
 * Three things were reporting without measuring:
 *
 *   1. `RunRealtimeSelfTestCommand` returned one hardcoded sentence saying the
 *      audio path was clean. It rendered nothing and armed nothing.
 *   2. `AuditProjectAssetsCommand` called `existsAsFile()` and nothing else, so
 *      every file that existed was printed as `peak -120.0 dBFS, pitch
 *      Unpitched` — the default-initialised struct, shown as a measurement.
 *   3. `assets/PROVENANCE.json` credited 128 synthesised loops to a person.
 *
 * The assertions below are written from what the milestone PROMISED (Rule 25):
 * a number on screen was measured, and where Tocco cannot measure it says so.
 * The duration figure is computed here in beats and BPM — a musician's
 * arithmetic — not by re-running the production formula.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "engine/AssetInspector.h"
#include "engine/RealtimeSelfTest.h"
#include "state/CommandVocabulary.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include <cmath>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

using namespace MusiqueBox;

namespace {

/** A folder this project can honestly call its own.
 *
 *  Every fixture below lives in here and is referenced by a RELATIVE name, which
 *  is how a real project stores audio (R22 s1 rule 3). An absolute path to a
 *  file outside the project folder is refused by the path policy R21 and R26 put
 *  in, so a fixture written to the bare temp directory never becomes a file at
 *  all -- the audit would be reporting on the policy, not on the audio. */
juce::File projectFolder() {
    juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_r23s3_project");
    dir.createDirectory();
    return dir;
}

juce::File scratchFile(const juce::String& name) {
    juce::File f = projectFolder().getChildFile(name);
    if (f.existsAsFile()) f.deleteFile();
    return f;
}

/** Writes a mono 44.1 kHz WAV of exactly `buffer`. Returns false if the writer
    could not be created, so a test never asserts against a file that is not
    there. */
bool writeWav(const juce::File& file, const juce::AudioBuffer<float>& buffer) {
    juce::WavAudioFormat fmt;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        fmt.createWriterFor(new juce::FileOutputStream(file), 44100.0, 1, 16, {}, 0));
    if (writer == nullptr) return false;
    writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples());
    return true;
}

juce::AudioBuffer<float> silence(double seconds) {
    juce::AudioBuffer<float> buf(1, static_cast<int>(44100.0 * seconds));
    buf.clear();
    return buf;
}

/** A tone with a little harmonic content, so it is audibly not silence. */
juce::AudioBuffer<float> tone(double seconds, float hz) {
    int n = static_cast<int>(44100.0 * seconds);
    juce::AudioBuffer<float> buf(1, n);
    float* p = buf.getWritePointer(0);
    for (int i = 0; i < n; ++i) {
        float t = static_cast<float>(i) / 44100.0f;
        p[i] = 0.4f * std::sin(2.0f * static_cast<float>(M_PI) * hz * t)
             + 0.2f * std::sin(4.0f * static_cast<float>(M_PI) * hz * t);
    }
    return buf;
}

/** A metronomic click track at `bpm`, which is the fixture a tempo reading can
    be held to: the beat positions are placed here, not detected. */
juce::AudioBuffer<float> clickTrack(double seconds, double bpm) {
    int n = static_cast<int>(44100.0 * seconds);
    juce::AudioBuffer<float> buf(1, n);
    buf.clear();
    float* p = buf.getWritePointer(0);
    int period = static_cast<int>(44100.0 * 60.0 / bpm);
    for (int start = 0; start + 900 < n; start += period) {
        for (int i = 0; i < 900; ++i) {
            float env = std::exp(-8.0f * static_cast<float>(i) / 900.0f);
            p[start + i] = 0.8f * env * std::sin(2.0f * static_cast<float>(M_PI) * 1200.0f * (static_cast<float>(i) / 44100.0f));
        }
    }
    return buf;
}

/** A one-track, one-region, one-take project pointing at `file`. */
ProjectState projectUsing(const juce::File& file, double lengthBeats) {
    ProjectState proj;
    proj.bpm = 120.0;
    proj.projectFilePath = projectFolder().getChildFile("r23s3.mbx").getFullPathName().toStdString();
    Track trk;
    trk.id = "trk_1";
    trk.name = "Audio 1";
    Region reg;
    reg.id = "reg_1";
    reg.name = "Clip 1";
    reg.type = RegionType::Audio;
    reg.startBeat = 0.0;
    reg.lengthBeats = lengthBeats;
    Take tk;
    tk.takeId = "tk_1";
    tk.fileReference = file.getFileName().toStdString();
    reg.takes.push_back(tk);
    reg.activeTakeId = tk.takeId;
    trk.regions.push_back(reg);
    proj.tracks.push_back(trk);
    return proj;
}

} // namespace

// ---------------------------------------------------------------------------
// 1. The audio safety check
// ---------------------------------------------------------------------------

TEST_CASE("R23 s3: the audio safety check runs callbacks and reports what it observed", "[r23_s3]") {
    ProjectState proj;
    proj.bpm = 120.0;

    RunRealtimeSelfTestCommand cmd;
    REQUIRE(cmd.execute(proj));

    const auto& res = cmd.getResult();
    // A test binary is a Debug build, so the tripwire is compiled in. If this
    // ever fails, the check below it is meaningless and must not be trusted.
    REQUIRE(res.verificationCompiledIn);
    REQUIRE(res.ran);
    REQUIRE(res.callbacksRun == RunRealtimeSelfTestCommand::kSelfTestCallbacks);
    REQUIRE(res.durationMs > 0.0);

    std::string msg = cmd.getResultMessage();
    INFO("self test said: " << msg);
    // The sentence must carry the measurement. The count is the thing a canned
    // string cannot have.
    REQUIRE(msg.find("64 audio callbacks") != std::string::npos);
    // And it must not be the sentence that used to be returned without running.
    REQUIRE(msg.find("All real-time tripwires clean") == std::string::npos);
}

TEST_CASE("R23 s3: an empty project's audio path allocates nothing", "[r23_s3]") {
    ProjectState proj;
    proj.bpm = 120.0;
    RunRealtimeSelfTestCommand cmd;
    REQUIRE(cmd.execute(proj));
    const auto& res = cmd.getResult();
    INFO("violations: " << cmd.getResultMessage());
    REQUIRE(res.violationCount == 0);

    // R25 sitting 1 changed what this sentence has to say, and it is a
    // REQUIREMENT change, not a rename. The rule forbids three things on the
    // audio thread -- allocating, locking, touching the filesystem -- so a clean
    // report has to account for all three. The wording pinned here before
    // ("recorded no heap allocation, no deallocation and no lock") never
    // mentioned the file class, because the detector could not see it. Asserting
    // the three nouns rather than one phrase is what stops a future rewording
    // from quietly dropping one of them again.
    const std::string clean = cmd.getResultMessage();
    INFO("clean sentence: " << clean);
    REQUIRE(clean.find("no allocation") != std::string::npos);
    REQUIRE(clean.find("no lock") != std::string::npos);
    REQUIRE(clean.find("no file operation") != std::string::npos);
}

TEST_CASE("R23 s3: a build that cannot verify says so and claims nothing", "[r23_s3]") {
    // The Release condition, stated as a value rather than reached by building
    // Release: `describe` is pure, so the wording of the honest answer is
    // provable here.
    RealtimeSelfTestResult cannotVerify;
    cannotVerify.verificationCompiledIn = false;
    cannotVerify.ran = false;

    std::string msg = RealtimeSelfTest::describe(cannotVerify);
    INFO(msg);
    REQUIRE(msg.find("not compiled into this build") != std::string::npos);
    // Absence of evidence must not be reported as a clean bill of health.
    REQUIRE(msg.find("clean") == std::string::npos);
    REQUIRE(msg.find("no heap allocation") == std::string::npos);
}

TEST_CASE("R23 s3: a violation is reported with the frames it happened in", "[r23_s3]") {
    RealtimeSelfTestResult dirty;
    dirty.verificationCompiledIn = true;
    dirty.ran = true;
    dirty.callbacksRun = 64;
    dirty.blockSize = 512;
    dirty.durationMs = 12.5;
    dirty.violations.push_back("operator new (2048 bytes) in AudioEngine::processBlockInternal");
    dirty.violationCount = 1;

    std::string msg = RealtimeSelfTest::describe(dirty);
    INFO(msg);
    REQUIRE(msg.find("1 real-time violation") != std::string::npos);
    REQUIRE(msg.find("AudioEngine::processBlockInternal") != std::string::npos);
    REQUIRE(msg.find("recorded no heap allocation") == std::string::npos);
}

// ---------------------------------------------------------------------------
// 2. The asset audit
// ---------------------------------------------------------------------------

TEST_CASE("R23 s3: the audit opens the file and reports a measurement", "[r23_s3]") {
    juce::File f = scratchFile("r23s3_tone.wav");
    REQUIRE(writeWav(f, tone(4.0, 220.0)));

    // 8 beats at 120 BPM is 4.0 s -- the length this file actually has.
    ProjectState proj = projectUsing(f, 8.0);
    AuditProjectAssetsCommand cmd;
    REQUIRE(cmd.execute(proj));

    const auto& res = cmd.getResult();
    REQUIRE(res.totalAssetsScanned == 1);
    REQUIRE(res.items[0].measured);
    REQUIRE(res.items[0].valid);
    // The default-initialised struct reads -120.0 dBFS and "Unpitched". A real
    // 220 Hz tone reads neither.
    REQUIRE(res.items[0].measurements.peakDbFS > -20.0f);
    REQUIRE_FALSE(res.items[0].measurements.silent);
    REQUIRE(res.items[0].measurements.durationSeconds > 3.9);

    f.deleteFile();
}

TEST_CASE("R23 s3: a silent file named as a drum loop is a named contradiction", "[r23_s3]") {
    juce::File f = scratchFile("r23s3_Rock_Drums_120BPM.wav");
    REQUIRE(writeWav(f, silence(4.0)));

    ProjectState proj = projectUsing(f, 8.0);
    AuditProjectAssetsCommand cmd;
    REQUIRE(cmd.execute(proj));

    const auto& res = cmd.getResult();
    REQUIRE(res.totalAssetsScanned == 1);
    REQUIRE(res.invalidAssetsCount == 1);
    REQUIRE_FALSE(res.items[0].valid);
    REQUIRE(res.items[0].measured);
    INFO(res.items[0].contradictionReason);
    REQUIRE(res.items[0].contradictionReason.find("silent") != std::string::npos);

    f.deleteFile();
}

TEST_CASE("R23 s3: a file that is not there is reported as not measured", "[r23_s3]") {
    juce::File f = scratchFile("r23s3_absent.wav");
    ProjectState proj = projectUsing(f, 8.0);

    AuditProjectAssetsCommand cmd;
    REQUIRE(cmd.execute(proj));
    const auto& res = cmd.getResult();
    REQUIRE(res.totalAssetsScanned == 1);
    REQUIRE_FALSE(res.items[0].valid);
    // The distinction that used to be missing: nothing was measured, so no
    // measurement may be printed.
    REQUIRE_FALSE(res.items[0].measured);
    REQUIRE(res.items[0].contradictionReason.find("not found") != std::string::npos);
}

TEST_CASE("R23 s3: a region's own audio is audited, not only its takes", "[r23_s3]") {
    juce::File f = scratchFile("r23s3_region_only.wav");
    REQUIRE(writeWav(f, tone(4.0, 330.0)));

    ProjectState proj;
    proj.bpm = 120.0;
    proj.projectFilePath = projectFolder().getChildFile("r23s3.mbx").getFullPathName().toStdString();
    Track trk;
    trk.id = "trk_1";
    trk.name = "Audio 1";
    Region reg;
    reg.id = "reg_1";
    reg.name = "Imported clip";
    reg.type = RegionType::Audio;
    reg.lengthBeats = 8.0;
    reg.fileReference = f.getFileName().toStdString();  // no takes at all
    trk.regions.push_back(reg);
    proj.tracks.push_back(trk);

    AuditProjectAssetsCommand cmd;
    REQUIRE(cmd.execute(proj));
    const auto& res = cmd.getResult();
    // Auditing takes alone scanned nothing here, and reported ok.
    REQUIRE(res.totalAssetsScanned == 1);
    REQUIRE(res.items[0].measured);

    f.deleteFile();
}

TEST_CASE("R23 s3: a file too short for the region it plays is a named contradiction", "[r23_s3]") {
    juce::File f = scratchFile("r23s3_short.wav");
    REQUIRE(writeWav(f, tone(1.0, 440.0)));

    // From the requirement, not the code: 8 beats at 120 BPM is 8 * (60/120) =
    // 4.0 seconds of audio. The file holds 1.0 second. Three of those four
    // seconds are silence the region did not ask for.
    ProjectState proj = projectUsing(f, 8.0);
    AuditProjectAssetsCommand cmd;
    REQUIRE(cmd.execute(proj));

    const auto& res = cmd.getResult();
    REQUIRE_FALSE(res.items[0].valid);
    INFO(res.items[0].contradictionReason);
    REQUIRE(res.items[0].contradictionReason.find("4.00 s") != std::string::npos);
    REQUIRE(res.items[0].contradictionReason.find("1.00 s") != std::string::npos);

    f.deleteFile();
}

TEST_CASE("R23 s3: a tempo in the filename is checked against the audio", "[r23_s3]") {
    juce::File agrees = scratchFile("r23s3_Groove_120BPM_C.wav");
    juce::File lies = scratchFile("r23s3_Groove_180BPM_C.wav");
    juce::AudioBuffer<float> clicks = clickTrack(10.0, 120.0);
    REQUIRE(writeWav(agrees, clicks));
    REQUIRE(writeWav(lies, clicks));

    AssetExpectation expectAgrees;
    expectAgrees.namedBpm = AssetInspector::bpmFromFilename("r23s3_Groove_120BPM_C.wav");
    expectAgrees.checkTempo = true;
    REQUIRE(expectAgrees.namedBpm == 120.0);

    AssetExpectation expectLies;
    expectLies.namedBpm = AssetInspector::bpmFromFilename("r23s3_Groove_180BPM_C.wav");
    expectLies.checkTempo = true;
    REQUIRE(expectLies.namedBpm == 180.0);

    AssetInspection ok = AssetInspector::inspect(agrees, expectAgrees);
    AssetInspection bad = AssetInspector::inspect(lies, expectLies);

    INFO("120 file: " << ok.contradictionReason << " measured " << ok.measuredBpm
         << " conf " << ok.measuredBpmConfidence);
    INFO("180 file: " << bad.contradictionReason << " measured " << bad.measuredBpm
         << " conf " << bad.measuredBpmConfidence);

    REQUIRE(ok.tempoMeasured);
    REQUIRE(ok.valid);
    REQUIRE_FALSE(bad.valid);
    REQUIRE(bad.contradictionReason.find("180.00 BPM") != std::string::npos);

    agrees.deleteFile();
    lies.deleteFile();
}

TEST_CASE("R23 s3: the agent is handed the same verdicts the GUI prints", "[r23_s3]") {
    juce::File f = scratchFile("r23s3_Rock_Drums_90BPM.wav");
    REQUIRE(writeWav(f, silence(4.0)));

    ProjectState proj = projectUsing(f, 8.0);
    AuditProjectAssetsCommand cmd;
    REQUIRE(cmd.execute(proj));

    juce::var v = cmd.getResult().toVar();
    auto* arr = v["assets"].getArray();
    REQUIRE(arr != nullptr);
    REQUIRE(arr->size() == 1);
    juce::var item = arr->getReference(0);
    REQUIRE(static_cast<bool>(item["valid"]) == false);
    REQUIRE(static_cast<bool>(item["measured"]) == true);
    REQUIRE(item["contradiction"].toString().toStdString() == cmd.getResult().items[0].contradictionReason);

    f.deleteFile();
}

// ---------------------------------------------------------------------------
// 3. The provenance record
// ---------------------------------------------------------------------------

TEST_CASE("R23 s3: no shipped asset credits a person for a file it did not make", "[r23_s3]") {
    juce::File prov = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("PROVENANCE.json");
    REQUIRE(prov.existsAsFile());

    juce::var data = juce::JSON::parse(prov);
    auto* root = data.getDynamicObject();
    REQUIRE(root != nullptr);
    REQUIRE(root->getProperty("author").toString().isEmpty());

    auto* loops = root->getProperty("loops").getDynamicObject();
    REQUIRE(loops != nullptr);
    REQUIRE(loops->getProperties().size() > 100);

    const juce::StringArray humanClaims{"author", "performer", "performed_by", "recorded_by", "artist"};
    int checked = 0;
    for (const auto& prop : loops->getProperties()) {
        auto* entry = prop.value.getDynamicObject();
        INFO("entry " << prop.name.toString().toStdString());
        REQUIRE(entry != nullptr);

        juce::String generator = entry->getProperty("generator").toString();
        REQUIRE_FALSE(generator.isEmpty());
        REQUIRE_FALSE(entry->getProperty("tool").toString().isEmpty());
        REQUIRE_FALSE(entry->getProperty("license").toString().isEmpty());

        if (generator != "human") {
            for (const auto& claim : humanClaims) {
                INFO("field " << claim.toStdString());
                REQUIRE(entry->getProperty(claim).toString().isEmpty());
            }
        }
        ++checked;
    }
    REQUIRE(checked > 100);
}
