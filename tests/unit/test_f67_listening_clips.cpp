// F67 -- listening clips of the sound controls and the arpeggiator, for Sowily's ears.
//
// HIDDEN ([.f67-sound-control-clips]); never part of the suite. Writes WAVs outside the repo.
// Run: build/Release/unit_tests.exe "[.f67-sound-control-clips]"
//
// WHAT: (1) every shipped control on its own patch: the same two-bar phrase with the control
// at its low end, a short gap, then at its high end (a pad: bottom-left, then top-right);
// (2) the arpeggiator on four patches, each over the same held chords, one of them latched;
// (3) one recorded control movement (a Room sweep) played back. Rendered through the
// production commands and the offline renderer, NOT normalised. An instrument that does not
// load stops the run -- a clip of silence must never be passed off as a sound.
//
// The question each clip asks is written into "What to listen for.txt" beside them.

#include <catch2/catch_test_macros.hpp>
#include <juce_audio_formats/juce_audio_formats.h>
#include <engine/OfflineRenderService.h>
#include <state/CommandVocabulary.h>

using namespace MusiqueBox;

namespace {

constexpr int kRate = 44100;

juce::File outDir() {
    auto dir = juce::File::getSpecialLocation(juce::File::userHomeDirectory).getChildFile("OneDrive/Desktop/Tocco F67 - sound controls");
    REQUIRE(dir.createDirectory());
    return dir;
}

void writeWav(const juce::AudioBuffer<float>& audio, const juce::File& file) {
    file.deleteFile();
    std::unique_ptr<juce::FileOutputStream> out(file.createOutputStream());
    REQUIRE(out != nullptr);
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(out.release(), kRate, 2, 16, {}, 0));
    REQUIRE(writer != nullptr);
    writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
}

ProjectState patchSong(const std::string& patch, UndoStack& stack) {
    ProjectState s;
    s.bpm = 100;
    s.projectFilePath = juce::File::getCurrentWorkingDirectory().getChildFile("song.tocco").getFullPathName().toStdString();
    REQUIRE(stack.executeCommand(std::make_unique<AddTrackCommand>("keys", "Keys", TrackType::Midi), s));
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(nullptr, "keys", patch), s));
    return s;
}

/** Two bars: a chord, then a little melody over it -- enough to hear tone, space and movement. */
Region phrase(double length = 8.0, int shift = 0) {
    Region r; r.id = "phrase"; r.type = RegionType::Midi; r.lengthBeats = length;
    for (int p : {48, 55, 60, 64}) r.midiNotes.push_back({"c" + std::to_string(p), p + shift, 0.0, 3.5, 0.75f});
    const int melody[] = {67, 69, 72, 71, 67};
    for (int k = 0; k < 5; ++k) r.midiNotes.push_back({"m" + std::to_string(k), melody[k] + shift, 4.0 + 0.75 * k, 0.6, 0.7f});
    return r;
}

juce::AudioBuffer<float> render(const ProjectState& s, double beats, const std::string& what) {
    OfflineRenderParams params; params.endBeat = beats; params.sampleRate = kRate;
    const auto out = OfflineRenderService::renderToBuffer(s, params);
    INFO(what);
    REQUIRE(out.success);
    REQUIRE(out.instrumentWarnings.empty());
    REQUIRE(out.buffer.getMagnitude(0, out.buffer.getNumSamples()) > 0.005f);
    return out.buffer;
}

/** a, then 0.6 s of silence, then b. */
juce::AudioBuffer<float> thenWithGap(const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b) {
    const int gap = static_cast<int>(0.6 * kRate);
    juce::AudioBuffer<float> both(2, a.getNumSamples() + gap + b.getNumSamples());
    both.clear();
    for (int c = 0; c < 2; ++c) {
        both.copyFrom(c, 0, a, std::min(c, a.getNumChannels() - 1), 0, a.getNumSamples());
        both.copyFrom(c, a.getNumSamples() + gap, b, std::min(c, b.getNumChannels() - 1), 0, b.getNumSamples());
    }
    return both;
}

juce::AudioBuffer<float> withControlAt(ProjectState s, const std::string& id, float x, float y, const std::string& what) {
    UndoStack stack(4);
    REQUIRE(stack.executeCommand(std::make_unique<SetPatchControlCommand>(nullptr, "keys", id, x, y), s));
    return render(s, 10.0, what);   // 2 bars + a bar of tail
}

std::string fileSafe(std::string text) {
    for (auto& ch : text) if (std::string("\\/:*?\"<>|").find(ch) != std::string::npos) ch = '-';
    return text;
}

void controlClips(juce::StringArray& guide) {
    for (const auto& f : juce::File::getCurrentWorkingDirectory().getChildFile("assets/presets").findChildFiles(juce::File::findFiles, false, "*.json")) {
        if (!juce::JSON::parse(f).hasProperty("controls")) continue;
        UndoStack stack(10);
        auto s = patchSong(f.getFileNameWithoutExtension().toStdString(), stack);
        const bool bass = findTrack(s, "keys")->patchControls.patchName.find("Bass") != std::string::npos;
        findTrack(s, "keys")->regions = {phrase(8.0, bass ? -24 : 0)};   // a bass plays low keys only
        for (const auto& c : findTrack(s, "keys")->patchControls.controls) {
            const std::string name = fileSafe(findTrack(s, "keys")->patchControls.patchName + " - " + c.label + " low then high");
            writeWav(thenWithGap(withControlAt(s, c.id, 0, 0, name), withControlAt(s, c.id, 1, 1, name)), outDir().getChildFile(name + ".wav"));
            guide.add(juce::String(name) + ".wav -- " + juce::String(c.purpose) + ". Does the second half differ from the first in that way?");
        }
    }
}

void arpClip(const std::string& patch, ArpeggiatorSettings a, const std::string& name, juce::StringArray& guide, const std::string& ask) {
    UndoStack stack(10);
    auto s = patchSong(patch, stack);
    Region r; r.id = "chords"; r.type = RegionType::Midi; r.lengthBeats = 16.0;
    const int chords[4][3] = {{60, 64, 67}, {57, 60, 64}, {53, 57, 60}, {55, 59, 62}};   // C, Am, F, G
    for (int k = 0; k < 4; ++k)
        for (int n = 0; n < 3; ++n)
            r.midiNotes.push_back({"k" + std::to_string(k * 3 + n), chords[k][n], 4.0 * k, a.latch && k == 0 ? 0.5 : 3.9, 0.75f});
    if (a.latch) r.midiNotes.erase(r.midiNotes.begin() + 3, r.midiNotes.end());   // latch: one short chord, held by the latch
    a.enabled = true;
    findTrack(s, "keys")->arpeggiator = a;
    findTrack(s, "keys")->regions = {r};
    writeWav(render(s, 17.0, name), outDir().getChildFile(name + ".wav"));
    guide.add(juce::String(name) + ".wav -- " + juce::String(ask));
}

void sweepClip(juce::StringArray& guide) {
    UndoStack stack(10);
    auto s = patchSong("piano_felt", stack);
    findTrack(s, "keys")->regions = {phrase(16.0)};
    REQUIRE(stack.executeCommand(std::make_unique<WritePatchControlMotionCommand>(nullptr, "keys", "room", 0,
        std::vector<AutomationPoint>{{"", 0.0, 0.0f}, {"", 8.0, 1.0f}}), s));
    writeWav(render(s, 12.0, "sweep"), outDir().getChildFile("Felt Piano - Room swept dry to full (recorded movement).wav"));
    guide.add("Felt Piano - Room swept dry to full (recorded movement).wav -- the Room control recorded moving from dry to full "
              "over two bars, played back. Do you hear the room open up gradually?");
}

} // namespace

TEST_CASE("F67 listening clips: sound controls and the arpeggiator", "[.f67-sound-control-clips]") {
    juce::StringArray guide;
    guide.add("Tocco F67 - what to listen for (rendered " + juce::Time::getCurrentTime().toString(true, true) + ")");
    guide.add("No answer is required; 'no preference' and 'not now' are fine answers.");
    guide.add("");
    controlClips(guide);
    // Quarter notes, legato: at eighths with half gate this pad's slow swell never arrived and the
    // clip peaked 28 dB below full scale (measured 2026-10-18) -- too quiet to judge.
    arpClip("soft_pad", {true, ArpMode::Up, ArpRate::Quarter, 1, 1.0f, false}, "Arpeggio - Soft Pad, up, 1-4 notes, legato", guide,
            "C, A minor, F, G held for a bar each, played upward in quarter notes, each note running into the next. Would you use this under a song?");
    arpClip("piano_grand_bright", {true, ArpMode::UpDown, ArpRate::Sixteenth, 2, 0.75f, false}, "Arpeggio - Bright Piano, up and down, 2 octaves, 1-16", guide,
            "The same chords up and down over two octaves in sixteenths. Does it sound even, with no stumbles?");
    arpClip("saw_lead", {true, ArpMode::Order, ArpRate::EighthTriplet, 1, 0.3f, false}, "Arpeggio - Saw Lead, as played, triplets, short", guide,
            "As the keys were pressed, in triplets, short notes. Does the triplet feel come through?");
    arpClip("pd_glass", {true, ArpMode::Up, ArpRate::Sixteenth, 3, 1.0f, true}, "Arpeggio - Glass Pad, latched, 3 octaves, legato", guide,
            "ONE short chord, latched: it keeps going for four bars after the keys are let go. Does it keep going cleanly and stop at the end?");
    sweepClip(guide);
    REQUIRE(outDir().getChildFile("What to listen for.txt").replaceWithText(guide.joinIntoString("\r\n")));
}
