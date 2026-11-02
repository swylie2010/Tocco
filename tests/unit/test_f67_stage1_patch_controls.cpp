/** F67 stage 1 -- patch controls: a handful of named controls that really move a patch.
 *
 * WHY (F67 plan §1): before F67 a patch was a recording plus effects with no musician-facing
 * controls at all; the only way to change its sound was to open each effect and turn
 * engineering knobs. Spec F67 stage 1: knob, toggle and pad with clamped ranges, smoothing
 * and explicit curves; at least twelve shipped patches across six families with meaningful
 * labels; unsupported or missing targets shown unavailable, never redirected; map edits are
 * versioned; one Undo per gesture; saves and restores; resolved values published to the
 * agent; one explicit precedence rule; no two controls fighting over one parameter.
 *
 * Expected values come from the music, worked by hand, not from the resolver's arithmetic:
 * a -15..-3 dB knob at its middle is -9 dB; an exponential 200..3200 Hz knob halfway is
 * 800 Hz (equal ratios: 200 x 4 = 800, 800 x 4 = 3200); every shipped control starts where
 * its patch already sounds, read from the patch file itself.
 *
 * Cost: no audio rendered; reads ~20 preset files; one engine object (no device).
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <engine/AudioEngine.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include "TestFixtures.h"
#include <set>

using namespace MusiqueBox;
using Catch::Approx;

namespace {

/** A song with one MIDI track playing `patch` (chosen through the real command). */
ProjectState songWithPatch(UndoStack& stack, const std::string& patch) {
    ProjectState song;
    song.projectFilePath = juce::File::getCurrentWorkingDirectory().getChildFile("f67_song.tocco").getFullPathName().toStdString();
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("keys", "Keys", TrackType::Midi), song));
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(nullptr, "keys", patch), song));
    return song;
}

Track& keys(ProjectState& song) { return *findTrack(song, "keys"); }

juce::var presetJson(const std::string& stem) {
    return juce::JSON::parse(juce::File::getCurrentWorkingDirectory().getChildFile("assets/presets/" + stem + ".json"));
}

/** The patch file's own value for an authored target ({"insert": n, "param": p} or {"synth": p}). */
double patchFileValue(const juce::var& patch, const juce::var& target) {
    if (target.hasProperty("synth")) return static_cast<double>(patch[juce::Identifier(target["synth"].toString())]);
    const auto& fx = patch["inserts"][static_cast<int>(target["insert"]) - 1];
    const auto param = juce::Identifier(target["param"].toString());
    return fx["parameters"].hasProperty(param) ? static_cast<double>(fx["parameters"][param]) : 0.0;   // bypassed absent = 0
}

std::vector<std::string> shippedControlPatches() {
    std::vector<std::string> stems;
    for (const auto& f : juce::File::getCurrentWorkingDirectory().getChildFile("assets/presets").findChildFiles(juce::File::findFiles, false, "*.json"))
        if (juce::JSON::parse(f).hasProperty("controls")) stems.push_back(f.getFileNameWithoutExtension().toStdString());
    return stems;
}

} // namespace

TEST_CASE("F67 s1: control curves give the values a musician would work out by hand", "[f67][f67_s1]") {
    PatchControlTarget gain{"fx_1:peak_gain", "", 0, -15.0f, -3.0f, "linear"};
    CHECK(applyControlCurve(gain, 0.5f) == Approx(-9.0f));
    CHECK(applyControlCurve(gain, 2.0f) == Approx(-3.0f));    // clamped to the top, never beyond
    CHECK(applyControlCurve(gain, -1.0f) == Approx(-15.0f));
    PatchControlTarget hz{"fx_1:peak_freq", "", 0, 200.0f, 3200.0f, "exponential"};
    CHECK(applyControlCurve(hz, 0.5f) == Approx(800.0f));      // 200 -> 800 -> 3200: equal ratios
    CHECK(applyControlCurve(hz, 0.25f) == Approx(400.0f));
    PatchControlTarget gentle{"fx_1:mix", "", 0, 0.0f, 1.0f, "smooth"};
    CHECK(applyControlCurve(gentle, 0.25f) == Approx(0.15625f)); // smoothstep: 3(1/4)^2 - 2(1/4)^3
    CHECK(controlCurveProblem({"x:y", "", 0, 0.0f, 10.0f, "exponential"}).find("above zero") != std::string::npos);
    CHECK(controlCurveProblem({"x:y", "", 0, 0.0f, 1.0f, "wobbly"}).find("wobbly") != std::string::npos);
}

TEST_CASE("F67 s1: at least twelve shipped patches in six families carry labelled controls, knob toggle and pad among them", "[f67][f67_s1]") {
    std::set<std::string> families, kinds;
    int patches = 0;
    for (const auto& stem : shippedControlPatches()) {
        const auto patch = presetJson(stem);
        ++patches;
        families.insert(patch["family"].toString().toStdString());
        for (const auto& c : *patch["controls"].getArray()) {
            INFO(stem << " / " << c["id"].toString());
            CHECK(c["label"].toString().isNotEmpty());
            CHECK(c["purpose"].toString().length() >= 8);   // says what you hear, not a parameter name
            kinds.insert(c["kind"].toString().toStdString());
        }
    }
    CHECK(patches >= 12);
    CHECK(families.size() >= 6);
    CHECK(kinds == std::set<std::string>{"knob", "pad", "toggle"});
}

TEST_CASE("F67 s1: every shipped control arrives bound, available, and where its patch already sounds", "[f67][f67_s1]") {
    for (const auto& stem : shippedControlPatches()) {
        UndoStack stack(20);
        auto song = songWithPatch(stack, stem);
        const auto patch = presetJson(stem);
        const auto& set = keys(song).patchControls;
        INFO(stem << ": " << stack.getLastResultMessage());
        REQUIRE(set.controls.size() == static_cast<size_t>(patch["controls"].size()));
        CHECK(set.patchName == patch["name"].toString().toStdString());
        for (size_t c = 0; c < set.controls.size(); ++c) {
            const auto resolved = resolvePatchControl(keys(song), set.controls[c]);
            for (size_t t = 0; t < resolved.size(); ++t) {
                INFO(set.controls[c].id << " target " << t << ": " << resolved[t].reason);
                CHECK(resolved[t].available);
                CHECK(resolved[t].agrees);
                const double fileValue = patchFileValue(patch, patch["controls"][static_cast<int>(c)]["targets"][static_cast<int>(t)]);
                CHECK(resolved[t].actual == Approx(fileValue).margin(1e-3));   // choosing the patch did not change its sound
            }
        }
    }
}

TEST_CASE("F67 s1: moving a control writes all its targets in one Undo step, and Redo puts them back", "[f67][f67_s1]") {
    UndoStack stack(20);
    auto song = songWithPatch(stack, "piano_felt");
    const auto before = keys(song).inserts;
    REQUIRE(stack.executeCommand(std::make_unique<SetPatchControlCommand>(nullptr, "keys", "room", 1.0f), song));
    const auto* room = findPatchControl(keys(song).patchControls, "room");
    const auto moved = resolvePatchControl(keys(song), *room);
    CHECK(moved[0].actual == Approx(0.4f));    // wet_level at the top of 0..0.4
    CHECK(moved[1].actual == Approx(0.57f));   // room_size at the top of 0.17..0.57
    CHECK(stack.getLastResultMessage().find("Room at 100%") != std::string::npos);
    REQUIRE(stack.undo(song));
    CHECK(keys(song).inserts.size() == before.size());
    float wet = 0;
    REQUIRE(readTargetValue(keys(song), findPatchControl(keys(song).patchControls, "room")->targets[0].parameterId, wet));
    CHECK(wet == Approx(0.18f));   // both targets back in the same step
    REQUIRE(stack.redo(song));
    REQUIRE(readTargetValue(keys(song), findPatchControl(keys(song).patchControls, "room")->targets[0].parameterId, wet));
    CHECK(wet == Approx(0.4f));
}

TEST_CASE("F67 s1: a pad's four corners and centre give independent values on its two axes", "[f67][f67_s1]") {
    UndoStack stack(40);
    auto song = songWithPatch(stack, "piano_concert_hall");   // Hall: x = room size 0.7..1.0, y = wet 0.12..0.52
    struct Corner { float x, y, size, wet; };
    for (const auto& p : {Corner{0, 0, 0.7f, 0.12f}, Corner{1, 0, 1.0f, 0.12f}, Corner{0, 1, 0.7f, 0.52f},
                          Corner{1, 1, 1.0f, 0.52f}, Corner{0.5f, 0.5f, 0.85f, 0.32f}}) {
        REQUIRE(stack.executeCommand(std::make_unique<SetPatchControlCommand>(nullptr, "keys", "hall", p.x, p.y), song));
        const auto r = resolvePatchControl(keys(song), *findPatchControl(keys(song).patchControls, "hall"));
        INFO("corner " << p.x << "," << p.y);
        CHECK(r[0].actual == Approx(p.size));
        CHECK(r[1].actual == Approx(p.wet));
    }
}

TEST_CASE("F67 s1: a hand edit wins until the control moves again, and the control says so", "[f67][f67_s1]") {
    auto engineOwner = TestFixtures::makeEngine();
    UndoStack stack(20);
    auto song = songWithPatch(stack, "piano_felt");
    const auto target = findPatchControl(keys(song).patchControls, "felt")->targets[0].parameterId;   // fx_N:peak_gain
    std::string owner, param;
    REQUIRE(splitParameterId(target, owner, param));
    REQUIRE(stack.executeCommand(std::make_unique<SetInsertEffectParameterCommand>(*engineOwner, "keys", owner, param, -1.0f), song));
    auto r = resolvePatchControl(keys(song), *findPatchControl(keys(song).patchControls, "felt"));
    CHECK(r[0].actual == Approx(-1.0f));
    CHECK_FALSE(r[0].agrees);                                   // "set by hand"
    const auto json = serializeProject(song, 0.0, false);
    CHECK(json.find("\"agrees\": false") != std::string::npos);   // the agent reads the same
    REQUIRE(stack.executeCommand(std::make_unique<SetPatchControlCommand>(nullptr, "keys", "felt", 0.0f), song));
    r = resolvePatchControl(keys(song), *findPatchControl(keys(song).patchControls, "felt"));
    CHECK(r[0].actual == Approx(-15.0f));
    CHECK(r[0].agrees);
}

TEST_CASE("F67 s1: a deleted effect makes its target unavailable -- never redirected to another one", "[f67][f67_s1]") {
    auto engineOwner = TestFixtures::makeEngine();
    UndoStack stack(20);
    auto song = songWithPatch(stack, "piano_felt");
    const auto feltTarget = findPatchControl(keys(song).patchControls, "felt")->targets[0].parameterId;
    std::string owner, param;
    REQUIRE(splitParameterId(feltTarget, owner, param));
    InsertEffect mine; mine.type = EffectType::EQ; mine.parameters = {{"peak_gain", 0.0f}};   // the musician's own EQ, last
    REQUIRE(stack.executeCommand(std::make_unique<RemoveInsertEffectCommand>(*engineOwner, "keys", owner), song));
    REQUIRE(stack.executeCommand(std::make_unique<AddInsertEffectCommand>(*engineOwner, "keys", mine), song));
    const auto r = resolvePatchControl(keys(song), *findPatchControl(keys(song).patchControls, "felt"));
    CHECK_FALSE(r[0].available);
    CHECK(r[0].reason.find("no longer on the track") != std::string::npos);
    CHECK_FALSE(stack.executeCommand(std::make_unique<SetPatchControlCommand>(nullptr, "keys", "felt", 1.0f), song));
    CHECK(stack.getLastErrorMsg().find("moves nothing") != std::string::npos);
    CHECK(keys(song).inserts.back().parameters.at("peak_gain") == 0.0f);   // the other EQ was not touched
}

TEST_CASE("F67 s1: a target on an effect the engine does not play is unavailable, not a silent number", "[f67][f67_s1]") {
    UndoStack stack(20);
    auto song = songWithPatch(stack, "piano_felt");
    auto& track = keys(song);
    // The patch's FIRST EQ (150 Hz) is replaced in the engine by its second; aim a target at it.
    PatchControlTarget shadowed{track.inserts[0].id + ":peak_gain", "first EQ", 0, -6.0f, 6.0f, "linear"};
    REQUIRE(track.inserts[0].type == EffectType::EQ);
    CHECK(patchTargetProblem(track, shadowed).find("plays only the last EQ") != std::string::npos);
}

TEST_CASE("F67 s1: two controls can never move one parameter; an accepted map edit is versioned and undoable", "[f67][f67_s1]") {
    UndoStack stack(20);
    auto song = songWithPatch(stack, "piano_felt");
    const auto roomWet = findPatchControl(keys(song).patchControls, "room")->targets[0].parameterId;
    PatchControlMapEdit steal; steal.action = "set_target"; steal.parameterId = roomWet; steal.minValue = 0; steal.maxValue = 0.2f;
    CHECK_FALSE(stack.executeCommand(std::make_unique<EditPatchControlMapCommand>(nullptr, "keys", "felt", steal), song));
    const auto refusal = stack.getLastErrorMsg();   // names both controls and the parameter
    CHECK(refusal.find("would both move " + roomWet) != std::string::npos);
    CHECK(refusal.find("Felt") != std::string::npos);
    CHECK(refusal.find("Room") != std::string::npos);
    CHECK(keys(song).patchControls.mapRevision == 0);
    PatchControlMapEdit attack; attack.action = "set_target"; attack.parameterId = "synth:release"; attack.minValue = 0.1f; attack.maxValue = 2.0f;
    REQUIRE(stack.executeCommand(std::make_unique<EditPatchControlMapCommand>(nullptr, "keys", "felt", attack), song));
    CHECK(keys(song).patchControls.mapRevision == 1);
    CHECK(findPatchControl(keys(song).patchControls, "felt")->targets.size() == 2);
    REQUIRE(stack.undo(song));
    CHECK(keys(song).patchControls.mapRevision == 0);
    CHECK(findPatchControl(keys(song).patchControls, "felt")->targets.size() == 1);
}

TEST_CASE("F67 s1: controls survive save and reopen; a song from before F67 has none", "[f67][f67_s1]") {
    UndoStack stack(20);
    auto song = songWithPatch(stack, "ep_fm2_suitcase");
    REQUIRE(stack.executeCommand(std::make_unique<SetPatchControlCommand>(nullptr, "keys", "wobble", 0.25f, 0.75f), song));
    REQUIRE(stack.executeCommand(std::make_unique<SetPatchControlCommand>(nullptr, "keys", "tremolo", 0.0f), song));
    ProjectState reopened;
    REQUIRE(deserializeProject(serializeProject(song, 0.0, false), reopened));
    const auto& set = findTrack(reopened, "keys")->patchControls;
    REQUIRE(set.controls.size() == 3);
    CHECK(findPatchControl(set, "wobble")->value == Approx(0.25f));
    CHECK(findPatchControl(set, "wobble")->valueY == Approx(0.75f));
    CHECK(controlPosition(*findPatchControl(set, "tremolo"), 0) == 0.0f);
    CHECK(set.patchName == "Tremolo Electric Piano");
    for (const auto& r : resolvePatchControl(*findTrack(reopened, "keys"), *findPatchControl(set, "wobble"))) CHECK(r.agrees);
    // An older song: the field is simply absent.
    auto json = juce::JSON::parse(juce::String(serializeProject(song, 0.0, false)));
    json["tracks"][0].getDynamicObject()->removeProperty("patch_controls");
    ProjectState old;
    REQUIRE(deserializeProject(juce::JSON::toString(json).toStdString(), old));
    CHECK(findTrack(old, "keys")->patchControls.controls.empty());
}

TEST_CASE("F67 s1: a malformed curve in a song file is shown unavailable with its name, not played", "[f67][f67_s1]") {
    UndoStack stack(20);
    auto song = songWithPatch(stack, "piano_felt");
    auto json = juce::JSON::parse(juce::String(serializeProject(song, 0.0, false)));
    auto target = json["tracks"][0]["patch_controls"]["controls"][0]["targets"][0];
    target.getDynamicObject()->setProperty("curve", "wobbly");
    ProjectState reopened;
    REQUIRE(deserializeProject(juce::JSON::toString(json).toStdString(), reopened));
    const auto r = resolvePatchControl(*findTrack(reopened, "keys"), findTrack(reopened, "keys")->patchControls.controls[0]);
    CHECK_FALSE(r[0].available);
    CHECK(r[0].reason.find("wobbly") != std::string::npos);
}

TEST_CASE("F67 s1: choosing another instrument takes the controls away; Undo brings them back", "[f67][f67_s1]") {
    UndoStack stack(20);
    auto song = songWithPatch(stack, "saw_lead");
    REQUIRE(keys(song).patchControls.controls.size() == 3);
    CHECK(stack.getLastResultMessage().find("3 controls to play with") != std::string::npos);
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(nullptr, "keys", "acoustic_piano"), song));
    CHECK(keys(song).patchControls.controls.empty());
    REQUIRE(stack.undo(song));
    CHECK(keys(song).patchControls.controls.size() == 3);
}

TEST_CASE("F67 s1: a patch file's broken control is left out and named; the instrument still loads", "[f67][f67_s1]") {
    const auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("f67_patch_" + juce::String(juce::Random::getSystemRandom().nextInt64()));
    REQUIRE(dir.getChildFile("assets/presets").createDirectory());
    auto patch = presetJson("saw_lead");   // the built-in synth: no sound file to find from a temp folder
    juce::Array<juce::var> controls(*patch["controls"].getArray());
    juce::DynamicObject::Ptr broken = new juce::DynamicObject();
    broken->setProperty("id", "warp");
    broken->setProperty("label", "Warp");
    broken->setProperty("kind", "lever");
    controls.add(juce::var(broken.get()));
    patch.getDynamicObject()->setProperty("controls", controls);
    REQUIRE(dir.getChildFile("assets/presets/f67_broken.json").replaceWithText(juce::JSON::toString(patch)));
    ProjectState song;
    song.projectFilePath = dir.getChildFile("song.tocco").getFullPathName().toStdString();
    UndoStack stack(10);
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("keys", "Keys", TrackType::Midi), song));
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(nullptr, "keys", "f67_broken"), song));
    CHECK(keys(song).patchControls.controls.size() == 3);
    CHECK(stack.getLastResultMessage().find("control 4 was left out: its kind must be knob, toggle or pad") != std::string::npos);
    dir.deleteRecursively();
}

TEST_CASE("F67 s3: recorded motion on a control becomes lanes on its targets, except where a hand lane already plays", "[f67][f67_s3]") {
    UndoStack stack(20);
    auto song = songWithPatch(stack, "piano_felt");
    std::vector<AutomationPoint> motion{{"", 0.0, 0.0f}, {"", 4.0, 1.0f}};
    REQUIRE(stack.executeCommand(std::make_unique<WritePatchControlMotionCommand>(nullptr, "keys", "felt", 0, motion), song));
    std::vector<AutomationLane> lanes;
    appendPatchControlLanes(keys(song), lanes);
    REQUIRE(lanes.size() == 1);
    const auto target = findPatchControl(keys(song).patchControls, "felt")->targets[0].parameterId;
    CHECK(lanes[0].parameterId == target);
    CHECK(controlLaneValueAt(lanes[0], 0.0) == Approx(-15.0f));
    CHECK(controlLaneValueAt(lanes[0], 2.0) == Approx(-9.0f).margin(0.01));   // halfway through the gesture, halfway up the knob
    // F68: a recorded pass changes only its own span. Arriving at its end the knob is
    // at the top; the instant after, the lane steps back to the setting it had before.
    CHECK(controlLaneValueAt(lanes[0], 4.0, automation::Side::Before) == Approx(-3.0f));
    CHECK(controlLaneValueAt(lanes[0], 4.0) == Approx(controlLaneValueAt(lanes[0], 5.0)));
    CHECK(controlLaneValueAt(lanes[0], 5.0) == Approx(-9.0f));   // felt at 0.5 before the pass, as at beat 2 halfway up
    keys(song).automationLanes.push_back({target, {{"", 0.0, -1.0f}}});   // the musician draws their own lane
    lanes.clear();
    appendPatchControlLanes(keys(song), lanes);
    CHECK(lanes.empty());
    // The synth envelope cannot follow motion: refused by name rather than recorded silently.
    PatchControlMapEdit swell; swell.action = "add_control"; swell.label = "Swell";
    REQUIRE(stack.executeCommand(std::make_unique<EditPatchControlMapCommand>(nullptr, "keys", "swell", swell), song));
    swell.action = "set_target"; swell.parameterId = "synth:attack"; swell.minValue = 0.01f; swell.maxValue = 1.0f;
    REQUIRE(stack.executeCommand(std::make_unique<EditPatchControlMapCommand>(nullptr, "keys", "swell", swell), song));
    CHECK_FALSE(stack.executeCommand(std::make_unique<WritePatchControlMotionCommand>(nullptr, "keys", "swell", 0, motion), song));
    CHECK(stack.getLastErrorMsg().find("synth envelope cannot be automated") != std::string::npos);
}
