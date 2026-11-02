/** F67 stage 3 -- performance and continuity: gestures, recorded motion, audible proof, faults.
 *
 * WHY: spec F67 stage 3 -- record macro motion and replay/export it with the same timing;
 * compare the pad's corners and centre on known mappings with audible differences; "do not
 * label a silent changed number a timbral control"; test deleted targets, presets switched
 * mid-gesture, unavailable sound assets, malformed curves and event overload; allocate
 * nothing on the audio callback (every processBlock here runs under the real-time tripwire).
 *
 * Expected values are worked by hand: a 40 ms glide has covered 1 - 1/e = 63.2% of the way
 * after 40 ms; a control moved 0 -> 1 across beats 0..4 sits at its middle value at beat 2.
 * Audible differences are MEASURED from offline renders of each shipped patch, never assumed.
 *
 * Writes one small report, tests/temp/f67-audible-controls.json (overwritten each run).
 * Cost: ~2 offline renders of 2 s per shipped control (about 80 renders, a few seconds in
 * Release, longer in Debug -- the price of proving every control is heard). No files written
 * except one temp folder for the missing-instrument case.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <engine/AudioEngine.h>
#include <engine/OfflineRenderService.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <state/PatchControlGesture.h>
#include <state/UndoStack.h>
#include "TestFixtures.h"
#include <cmath>

using namespace MusiqueBox;
using Catch::Approx;

namespace {

constexpr int kRate = 44100;

ProjectState songWithPatch(UndoStack& stack, const std::string& patch) {
    ProjectState song;
    song.bpm = 120;
    song.projectFilePath = juce::File::getCurrentWorkingDirectory().getChildFile("f67_s3.tocco").getFullPathName().toStdString();
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("keys", "Keys", TrackType::Midi), song));
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(nullptr, "keys", patch), song));
    return song;
}

Track& keys(ProjectState& song) { return *findTrack(song, "keys"); }

/** A phrase the patch can play: a C-major chord, then a short melody. A bass patch's recordings
 *  cover only the low keys (Punchy Finger Bass: 26..45; unmapped keys are silence by design), so
 *  a bass gets the same shape two octaves down. */
void addPhrase(ProjectState& song) {
    const bool bass = keys(song).patchControls.patchName.find("Bass") != std::string::npos;
    const int shift = bass ? -24 : 0;
    Region r; r.id = "phrase"; r.type = RegionType::Midi; r.lengthBeats = 4.0;
    for (int p : {48, 55, 60, 64}) r.midiNotes.push_back({"c" + std::to_string(p), p + shift, 0.0, 1.5, 0.8f});
    const int melody[] = {67, 69, 72};
    for (int k = 0; k < 3; ++k) r.midiNotes.push_back({"m" + std::to_string(k), melody[k] + shift, 1.5 + 0.5 * k, 0.4, 0.7f});
    keys(song).regions = {r};
}

juce::AudioBuffer<float> render(const ProjectState& song, double beats = 4.0) {
    OfflineRenderParams p; p.endBeat = beats; p.sampleRate = kRate;
    auto result = OfflineRenderService::renderToBuffer(song, p);
    REQUIRE(result.success);
    REQUIRE(result.instrumentWarnings.empty());
    return std::move(result.buffer);
}

double rms(const juce::AudioBuffer<float>& b) {
    double sum = 0.0;
    for (int c = 0; c < b.getNumChannels(); ++c)
        for (int i = 0; i < b.getNumSamples(); ++i) sum += double(b.getSample(c, i)) * b.getSample(c, i);
    return std::sqrt(sum / std::max(1, b.getNumChannels() * b.getNumSamples()));
}

/** The loudest sample in a render. 1.0 is full scale: anything at or past it is clipped on export. */
float peak(const juce::AudioBuffer<float>& b) {
    float most = 0.0f;
    for (int c = 0; c < b.getNumChannels(); ++c) most = std::max(most, b.getMagnitude(c, 0, b.getNumSamples()));
    return most;
}

/** How different two renders are, in dB relative to the first (-inf = identical). */
double differenceDb(const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b) {
    juce::AudioBuffer<float> d(a.getNumChannels(), std::min(a.getNumSamples(), b.getNumSamples()));
    for (int c = 0; c < d.getNumChannels(); ++c)
        for (int i = 0; i < d.getNumSamples(); ++i) d.setSample(c, i, a.getSample(c, i) - b.getSample(c, i));
    return 20.0 * std::log10(std::max(1e-12, rms(d)) / std::max(1e-12, rms(a)));
}

/** Energy (dB) of channel 0 in one frequency band: two 2nd-order high-passes at `lo`, two low-passes at `hi`. */
double bandDb(const juce::AudioBuffer<float>& b, double lo, double hi) {
    juce::AudioBuffer<float> x(1, b.getNumSamples());
    x.copyFrom(0, 0, b, 0, 0, b.getNumSamples());
    for (int pass = 0; pass < 2; ++pass) {
        juce::IIRFilter h, l;
        if (lo > 0) { h.setCoefficients(juce::IIRCoefficients::makeHighPass(kRate, lo)); h.processSamples(x.getWritePointer(0), x.getNumSamples()); }
        if (hi > 0) { l.setCoefficients(juce::IIRCoefficients::makeLowPass(kRate, hi)); l.processSamples(x.getWritePointer(0), x.getNumSamples()); }
    }
    return 10.0 * std::log10(std::max(1e-20, double(x.getRMSLevel(0, 0, x.getNumSamples())) * x.getRMSLevel(0, 0, x.getNumSamples())));
}

/** The largest change, in dB, of any of four bands (bass, low-mid, presence, air) between two renders.
 *  3 dB in a band is an unmistakable change of tone; it is how an EQ on a bass's top end is heard,
 *  even though it barely moves the total. */
double largestBandChangeDb(const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b) {
    const double edges[5][2] = {{0, 250}, {250, 2000}, {2000, 6000}, {6000, 0}, {0, 0}};
    double most = 0.0;
    for (int i = 0; i < 4; ++i) most = std::max(most, std::abs(bandDb(a, edges[i][0], edges[i][1]) - bandDb(b, edges[i][0], edges[i][1])));
    return most;
}

/** The shipped patches that carry controls. */
std::vector<std::string> controlPatches() {
    std::vector<std::string> stems;
    for (const auto& f : juce::File::getCurrentWorkingDirectory().getChildFile("assets/presets").findChildFiles(juce::File::findFiles, false, "*.json"))
        if (juce::JSON::parse(f).hasProperty("controls")) stems.push_back(f.getFileNameWithoutExtension().toStdString());
    return stems;
}

juce::AudioBuffer<float> renderAt(ProjectState song, const std::string& controlId, float x, float y) {
    UndoStack stack(4);
    REQUIRE(stack.executeCommand(std::make_unique<SetPatchControlCommand>(nullptr, "keys", controlId, x, y), song));
    return render(song);
}

} // namespace

TEST_CASE("F67 s3: every shipped control is heard -- its two ends sound measurably different", "[f67][f67_s3][f67_audible]") {
    juce::Array<juce::var> report;   // every measurement, kept as evidence (tests/temp/f67-audible-controls.json)
    for (const auto& stem : controlPatches()) {
        UndoStack stack(10);
        auto song = songWithPatch(stack, stem);
        addPhrase(song);
        for (const auto& control : keys(song).patchControls.controls) {
            INFO(stem << " / " << control.label);
            const auto low = renderAt(song, control.id, 0.0f, 0.0f), high = renderAt(song, control.id, 1.0f, 1.0f);
            CHECK(rms(low) > 1e-4);
            // Neither end may clip. (Found 2026-10-18 in the listening clips: Squash and Punch at 0 took
            // the compressor out entirely, and the patch's +12 / +8 dB trim went straight to full scale.)
            INFO("peak at the low end " << peak(low) << ", at the high end " << peak(high));
            CHECK(peak(low) < 1.0f);
            CHECK(peak(high) < 1.0f);
            // Heard = the difference is at least a tenth of the whole sound (-20 dB), OR some band of
            // it moves by 3 dB or more. (The first form alone failed Snap on Punchy Finger Bass at
            // -21.4 dB: an EQ at 4.5 kHz on a bass; see the F67 notes.)
            const double whole = differenceDb(low, high), band = largestBandChangeDb(low, high);
            INFO("whole-sound difference " << whole << " dB, largest band change " << band << " dB");
            CHECK((whole > -20.0 || band >= 3.0));
            juce::DynamicObject::Ptr row = new juce::DynamicObject();
            row->setProperty("patch", juce::String(stem));
            row->setProperty("control", juce::String(control.label));
            row->setProperty("whole_difference_db", whole);
            row->setProperty("largest_band_change_db", band);
            row->setProperty("peak_low", peak(low));
            row->setProperty("peak_high", peak(high));
            report.add(juce::var(row.get()));
        }
    }
    const auto out = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp/f67-audible-controls.json");
    out.getParentDirectory().createDirectory();
    CHECK(out.replaceWithText(juce::JSON::toString(juce::var(report))));
}

TEST_CASE("F67 s3: a pad's four corners and centre are four different sounds, each axis heard on its own", "[f67][f67_s3][f67_audible]") {
    UndoStack stack(10);
    auto song = songWithPatch(stack, "ep_fm2_suitcase");   // Wobble: x = tremolo speed, y = depth
    addPhrase(song);
    const auto centre = renderAt(song, "wobble", 0.5f, 0.5f);
    std::vector<juce::AudioBuffer<float>> corners;
    for (auto [x, y] : std::vector<std::pair<float, float>>{{0, 0}, {1, 0}, {0, 1}, {1, 1}}) corners.push_back(renderAt(song, "wobble", x, y));
    // The same "heard" standard as every knob above: a tenth of the whole sound (-20 dB) or 3 dB in a band.
    const auto heard = [](const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b) {
        return differenceDb(a, b) > -20.0 || largestBandChangeDb(a, b) >= 3.0;
    };
    for (size_t i = 0; i < corners.size(); ++i) {
        { INFO("centre vs corner " << i); CHECK(heard(centre, corners[i])); }
        for (size_t j = i + 1; j < corners.size(); ++j) {
            INFO(i << " vs " << j << ": whole " << differenceDb(corners[i], corners[j]) << " dB, band "
                   << largestBandChangeDb(corners[i], corners[j]) << " dB");
            CHECK(heard(corners[i], corners[j]));
        }
    }
    // Same y, different x = speed alone; same x, different y = depth alone: both are heard.
    CHECK(heard(corners[0], corners[1]));
    CHECK(heard(corners[0], corners[2]));
}

TEST_CASE("F67 s3: a dragged control glides -- 63% of the way after one smoothing time, the song untouched until release", "[f67][f67_s3]") {
    UndoStack stack(10);
    auto song = songWithPatch(stack, "piano_felt");   // Felt: smoothing 40 ms, -15..-3 dB, starts at 0.5
    const auto before = serializeProject(song, 0.0, false);
    PatchControlGesture gesture;
    REQUIRE(gesture.begin(song, "keys", "felt", false, 0.0, 1000.0).empty());
    REQUIRE(gesture.move(song, 1.0f, std::nullopt, 0.0, 1000.0) != nullptr);   // the hand jumps to the top
    const auto* preview = gesture.move(song, std::nullopt, std::nullopt, 0.0, 1040.0);   // 40 ms later
    REQUIRE(preview != nullptr);
    CHECK(gesture.heardX() == Approx(0.5f + 0.5f * (1.0f - std::exp(-1.0f))).margin(1e-4));
    float heardDb = 0.0f;
    REQUIRE(readTargetValue(*findTrack(const_cast<ProjectState&>(*preview), "keys"),
                            findPatchControl(keys(song).patchControls, "felt")->targets[0].parameterId, heardDb));
    CHECK(heardDb == Approx(-15.0f + 12.0f * gesture.heardX()).margin(1e-3));
    CHECK(serializeProject(song, 0.0, false) == before);   // a mid-drag save would capture nothing new
    std::string why;
    auto command = gesture.end(song, nullptr, 0.0, why);
    REQUIRE(command != nullptr);
    REQUIRE(stack.executeCommand(std::move(command), song));
    CHECK(findPatchControl(keys(song).patchControls, "felt")->value == Approx(1.0f));   // where the hand let go
    REQUIRE(stack.undo(song));
    CHECK(findPatchControl(keys(song).patchControls, "felt")->value == Approx(0.5f));   // one Undo
}

TEST_CASE("F67 s3: changing the instrument in the middle of a drag cancels it and changes nothing", "[f67][f67_s3]") {
    UndoStack stack(10);
    auto song = songWithPatch(stack, "piano_felt");
    PatchControlGesture gesture;
    REQUIRE(gesture.begin(song, "keys", "room", false, 0.0, 0.0).empty());
    REQUIRE(gesture.move(song, 0.9f, std::nullopt, 0.0, 10.0) != nullptr);
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(nullptr, "keys", "saw_lead"), song));   // e.g. the agent
    CHECK(gesture.move(song, 1.0f, std::nullopt, 0.0, 20.0) == nullptr);
    CHECK(gesture.staleReason().find("changed while Room was being moved") != std::string::npos);
    const auto before = serializeProject(song, 0.0, false);
    std::string why;
    CHECK(gesture.end(song, nullptr, 0.0, why) == nullptr);
    CHECK(why.find("nothing was changed") != std::string::npos);
    CHECK(serializeProject(song, 0.0, false) == before);
}

TEST_CASE("F67 s3: a gesture recorded while playing replays in an export with the same timing", "[f67][f67_s3][f67_audible]") {
    UndoStack stack(10);
    auto song = songWithPatch(stack, "piano_felt");
    addPhrase(song);
    keys(song).automationMode = TrackAutomationMode::Touch;
    PatchControlGesture gesture;
    REQUIRE(gesture.begin(song, "keys", "room", true, 0.0, 0.0).empty());
    for (int step = 1; step <= 40; ++step)   // the hand sweeps Room from dry to full over 2 beats (1 s at 120 BPM)
        gesture.move(song, step / 40.0f, std::nullopt, step * 0.05, step * 25.0);
    std::string why;
    auto command = gesture.end(song, nullptr, 2.0, why);
    REQUIRE(command != nullptr);
    REQUIRE(stack.executeCommand(std::move(command), song));
    CHECK(stack.getLastResultMessage().find("Recorded") != std::string::npos);
    std::vector<AutomationLane> lanes;
    appendPatchControlLanes(keys(song), lanes);
    REQUIRE(lanes.size() == 2);   // wet level and room size both follow the recorded motion
    // WHEN it happens: the motion sits where the playhead was from the grab to the release (beats 0..2),
    // and each target rises through it -- a quarter of the way along is below halfway along, which is
    // below three quarters. (The hand's positions are glided, so the values lag it; the order cannot.)
    const AutomationLane* recorded = nullptr;
    for (const auto& lane : keys(song).automationLanes) if (lane.parameterId == "control:room") recorded = &lane;
    REQUIRE(recorded != nullptr);
    REQUIRE(recorded->points.size() >= 2);
    CHECK(recorded->points.front().beat == Approx(0.0).margin(1e-6));
    CHECK(recorded->points.back().beat == Approx(2.0).margin(1e-6));
    for (const auto& lane : lanes) {
        INFO(lane.parameterId);
        REQUIRE(!lane.points.empty());
        CHECK(lane.points.front().beat == Approx(0.0).margin(1e-6));
        CHECK(lane.points.back().beat == Approx(2.0).margin(1e-6));
        const float q1 = controlLaneValueAt(lane, 0.5), q2 = controlLaneValueAt(lane, 1.0), q3 = controlLaneValueAt(lane, 1.5);
        CHECK(q1 < q2);
        CHECK(q2 < q3);
    }
    // The export plays the motion: the first beat is drier than the same notes with Room held at the end value.
    const auto moving = render(song);
    auto held = song;
    keys(held).automationLanes.clear();
    const auto still = renderAt(held, "room", 1.0f, 0.5f);
    CHECK(differenceDb(still, moving) > -30.0);
    // And the same song exported twice is the same sound: the replay is deterministic.
    CHECK(differenceDb(moving, render(song)) < -120.0);
}

TEST_CASE("F67 s3: a patch whose sound file is missing keeps its controls, says the instrument is missing, and stays silent", "[f67][f67_s3]") {
    UndoStack stack(10);
    auto song = songWithPatch(stack, "piano_felt");
    addPhrase(song);
    keys(song).sfzPath = "assets/sounds/does_not_exist/missing.sfz";
    OfflineRenderParams p; p.endBeat = 2.0; p.sampleRate = kRate;
    const auto result = OfflineRenderService::renderToBuffer(song, p);
    CHECK_FALSE(result.instrumentWarnings.empty());
    CHECK(rms(result.buffer) < 1e-6);   // silence, never a stand-in synth under the patch's name
    CHECK(keys(song).patchControls.controls.size() == 2);
    REQUIRE(stack.executeCommand(std::make_unique<SetPatchControlCommand>(nullptr, "keys", "felt", 0.2f), song));   // still a recorded setting
}

TEST_CASE("F67 s3: the live arpeggiator and patch controls allocate nothing on the audio thread", "[f67][f67_s3][f67_live]") {
    // processBlock arms the real-time tripwire; a TOCCO_TESTING build aborts on any allocation,
    // lock or file operation inside it. Run a busy minute: a pad patch, a latched 1/32 arpeggio,
    // recorded control motion playing, the transport running.
    UndoStack stack(10);
    auto song = songWithPatch(stack, "soft_pad");
    auto& t = keys(song);
    t.isArmed = true;
    t.arpeggiator.enabled = true; t.arpeggiator.rate = ArpRate::ThirtySecond; t.arpeggiator.latch = true; t.arpeggiator.octaves = 4;
    REQUIRE(stack.executeCommand(std::make_unique<WritePatchControlMotionCommand>(nullptr, "keys", "space", 1,
        std::vector<AutomationPoint>{{"", 0.0, 0.0f}, {"", 8.0, 1.0f}}), song));
    auto owner = TestFixtures::makeEngine();
    auto& engine = *owner;
    engine.prepareToPlay(kRate, 256);
    engine.setBpm(240.0);
    syncEngineTracks(song, engine);
    syncEngineMidiNotes(song, engine);
    juce::AudioBuffer<float> in(2, 256), out(2, 256);
    in.clear();
    juce::MidiBuffer chord;
    for (int p = 48; p < 64; ++p) chord.addEvent(juce::MidiMessage::noteOn(1, p, 0.7f), p - 48);
    engine.setPlaying(true);
    for (int b = 0; b < 400; ++b) { out.clear(); juce::MidiBuffer m = b == 0 ? chord : juce::MidiBuffer(); engine.processBlock(in, out, m); }
    engine.setPlaying(false);
    CHECK(engine.liveArpOverloadCount() == 0);
    CHECK(engine.liveArpHeldCountForTest(engine.getMeterIndexForTrack("keys")) == 16);
}
