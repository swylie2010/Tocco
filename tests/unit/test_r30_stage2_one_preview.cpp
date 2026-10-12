#include "LoopPreviewProof.h"
/**
 * R30 stage 2 -- one audible preview (A30-04), proved at the device-output seam.
 * =============================================================================
 * The surprise: Sowily dragged a loop onto a track and the loop kept playing
 * ("I can't even mute the track"). F51 patched three call sites. The cause was
 * that every panel (Loops, Versions, Collaboration) opened its OWN audio
 * callback, so nothing could know two sounds were playing.
 *
 * Musical requirement the proofs are derived from, independent of the
 * production code: a listener who switches from one audition to another must
 * hear ONLY the new one. A tone is identified by its frequency, so "only the
 * selected source is audible" is measured by asking, with a Goertzel filter
 * written in this file, how much of each candidate frequency is in the block
 * the device would have played. A flag such as isPreviewActive() proves
 * nothing about sound; this file never asks it.
 * =============================================================================
 */
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <engine/AudioEngine.h>
#include <agent/CollaborationPreview.h>
#include <engine/AuditionFile.h>
#include <engine/PreviewOwner.h>
#include <engine/PreviewText.h>
#include <state/VersionReview.h>
#include <ui/AppMenuBarModel.h>
#include <ui/CollaborationPanel.h>
#include <ui/LoopBrowserPanel.h>
#include <ui/MainComponent.h>
#include <ui/VersionsPanel.h>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>

#include "TestFixtures.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_cryptography/juce_cryptography.h>

#include <cmath>

using namespace MusiqueBox;

namespace {

constexpr double kRate = 48000.0;
constexpr int kBlock = 512;
constexpr double kPi = 3.14159265358979323846;

/** A steady sine at one frequency, stereo, phase-continuous across blocks. */
class SineSource : public juce::AudioSource {
public:
    explicit SineSource(double hz, float amp = 0.5f) : mHz(hz), mAmp(amp) {}
    void prepareToPlay(int, double rate) override { mRate = rate; }
    void releaseResources() override {}
    void getNextAudioBlock(const juce::AudioSourceChannelInfo& info) override {
        for (int i = 0; i < info.numSamples; ++i, ++mPos) {
            const float v = mAmp * static_cast<float>(std::sin(2.0 * kPi * mHz * static_cast<double>(mPos) / mRate));
            for (int c = 0; c < info.buffer->getNumChannels(); ++c)
                info.buffer->setSample(c, info.startSample + i, v);
        }
    }
private:
    double mHz, mRate{kRate};
    float mAmp;
    long long mPos{0};
};

/** What the device would be handed for `blocks` consecutive callbacks. */
juce::AudioBuffer<float> pull(PreviewOwner& owner, int blocks) {
    juce::AudioBuffer<float> all(2, kBlock * blocks);
    all.clear();
    for (int b = 0; b < blocks; ++b) {
        float* out[2] = {all.getWritePointer(0, b * kBlock), all.getWritePointer(1, b * kBlock)};
        owner.output().audioDeviceIOCallbackWithContext(nullptr, 0, out, 2, kBlock, {});
    }
    return all;
}

/**
 * Amplitude of one frequency in the left channel (Goertzel; not the production maths).
 * A Hann window is applied first. Without it a steady tone "leaks" into every other frequency: a 660 Hz tone
 * read at 880 Hz over 2048 samples shows about 0.015, which looks like a faint second sound and is not one.
 * With the window the leak falls to ~0.0002, so "the other source is gone" can be asserted tightly.
 */
double amplitudeAt(const juce::AudioBuffer<float>& buf, double hz, int firstSample = 0) {
    const int n = buf.getNumSamples() - firstSample;
    const double coeff = 2.0 * std::cos(2.0 * kPi * hz / kRate);
    double s1 = 0.0, s2 = 0.0, windowSum = 0.0;
    const float* x = buf.getReadPointer(0, firstSample);
    for (int i = 0; i < n; ++i) {
        const double w = 0.5 * (1.0 - std::cos(2.0 * kPi * i / (n - 1)));
        windowSum += w;
        const double s = x[i] * w + coeff * s1 - s2; s2 = s1; s1 = s;
    }
    const double power = s1 * s1 + s2 * s2 - coeff * s1 * s2;
    return 2.0 * std::sqrt(std::max(0.0, power)) / windowSum;
}

float peakOf(const juce::AudioBuffer<float>& buf, int firstSample = 0) {
    float p = 0.0f;
    for (int c = 0; c < buf.getNumChannels(); ++c)
        p = std::max(p, buf.getMagnitude(c, firstSample, buf.getNumSamples() - firstSample));
    return p;
}

struct OpenSpeaker {
    PreviewOwner owner;
    OpenSpeaker() { owner.prepare(kRate, kBlock); }
    PreviewToken play(double hz, PreviewKind kind, const std::string& label, int* stopped = nullptr) {
        std::string why;
        auto token = owner.claim(kind, label, std::make_unique<SineSource>(hz),
                                 [stopped] { if (stopped) ++*stopped; }, &why);
        REQUIRE(token.valid());
        return token;
    }
};

} // namespace

TEST_CASE("R30s2: a new audition replaces the old one at the output", "[r30s2]")
{
    OpenSpeaker s;
    int loopStopped = 0;
    s.play(440.0, PreviewKind::Loop, "loop", &loopStopped);
    auto first = pull(s.owner, 4);
    CHECK(amplitudeAt(first, 440.0) > 0.4);
    CHECK(amplitudeAt(first, 880.0) < 0.01);

    s.play(880.0, PreviewKind::Version, "version");
    auto second = pull(s.owner, 4);
    CHECK(amplitudeAt(second, 880.0) > 0.4);
    CHECK(amplitudeAt(second, 440.0) < 0.01);   // the loop is GONE, not just quieter
    CHECK(loopStopped == 1);
    CHECK(s.owner.state().kind == PreviewKind::Version);
    CHECK(s.owner.state().label == "version");
}

TEST_CASE("R30s2: global stop is silent within two output blocks, and stops once", "[r30s2]")
{
    OpenSpeaker s;
    int stopped = 0;
    s.play(440.0, PreviewKind::Comparison, "candidate", &stopped);
    CHECK(peakOf(pull(s.owner, 2)) > 0.4f);

    s.owner.stopAll();
    CHECK(peakOf(pull(s.owner, 2)) == 0.0f);
    CHECK(s.owner.state().kind == PreviewKind::None);
    s.owner.stopAll();                            // a second Stop must not fire it again
    CHECK(stopped == 1);
}

TEST_CASE("R30s2: a late release from a replaced audition cannot stop the new one", "[r30s2]")
{
    OpenSpeaker s;
    const auto old = s.play(440.0, PreviewKind::Loop, "loop");
    int stopped = 0;
    s.play(880.0, PreviewKind::Version, "version", &stopped);

    s.owner.release(old);                         // e.g. the loop panel closing late
    CHECK(amplitudeAt(pull(s.owner, 4), 880.0) > 0.4);
    CHECK(stopped == 0);
    CHECK(s.owner.state().kind == PreviewKind::Version);
}

TEST_CASE("R30s2: the claimant ending its own audition is silent and not double-stopped", "[r30s2]")
{
    OpenSpeaker s;
    int stopped = 0;
    const auto token = s.play(440.0, PreviewKind::Voice, "voice", &stopped);
    s.owner.release(token);
    s.owner.release(token);
    CHECK(peakOf(pull(s.owner, 2)) == 0.0f);
    CHECK(s.owner.state().kind == PreviewKind::None);
    CHECK(stopped == 0);                          // the claimant asked; nobody needs telling
}

TEST_CASE("R30s2: a stop callback that stops again does not fire twice, and says stopping", "[r30s2]")
{
    OpenSpeaker s;
    int fired = 0;
    bool sawStopping = false;
    std::string why;
    s.owner.claim(PreviewKind::Loop, "loop", std::make_unique<SineSource>(440.0),
                  [&] { ++fired; sawStopping = s.owner.state().stopping; s.owner.stopAll(); }, &why);
    s.owner.stopAll();
    CHECK(fired == 1);
    CHECK(sawStopping);
    CHECK_FALSE(s.owner.state().stopping);
}

TEST_CASE("R30s2: with no audio output open, claiming says why and plays nothing", "[r30s2]")
{
    PreviewOwner owner;                           // never prepared: no output rate
    std::string why;
    const auto token = owner.claim(PreviewKind::Loop, "loop", std::make_unique<SineSource>(440.0), {}, &why);
    CHECK_FALSE(token.valid());
    CHECK_FALSE(why.empty());
    CHECK(peakOf(pull(owner, 2)) == 0.0f);
}

// ---------------------------------------------------------------------------
// The transport doors. Sowily's report: "I can't even mute the track ... total
// disconnect of sound and track". These drive the SAME commands the buttons,
// Space and the agent's play/stop/toggle_record tools execute.
// ---------------------------------------------------------------------------
namespace {

/** A real engine with an open "speaker", and a song to run commands against. */
struct EngineWithSpeaker {
    std::unique_ptr<AudioEngine> engine = TestFixtures::makeEngine();
    ProjectState project;
    UndoStack undo{50};
    int stopped{0};
    juce::File folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getChildFile("ToccoR30s2_" + juce::Uuid().toString());

    EngineWithSpeaker() {
        engine->prepareToPlay(kRate, kBlock);
        engine->previews().prepare(kRate, kBlock);
    }
    ~EngineWithSpeaker() {
        if (engine->isRecording()) engine->setRecording(false);
        engine->setPlaying(false);
        folder.deleteRecursively();
    }
    void audition(double hz) {
        std::string why;
        REQUIRE(engine->previews().claim(PreviewKind::Loop, "loop", std::make_shared<SineSource>(hz),
                                         [this] { ++stopped; }, &why).valid());
    }
    bool run(std::unique_ptr<Command> command) { return undo.executeDirect(std::move(command), project); }
    /** What the device would be handed, straight from the engine's own preview output. */
    juce::AudioBuffer<float> heard(int blocks = 2) { return pull(engine->previews(), blocks); }
};

} // namespace

TEST_CASE("R30s2: Play ends an audition, so the song is never mixed with it", "[r30s2]")
{
    EngineWithSpeaker e;
    e.audition(440.0);
    REQUIRE(peakOf(e.heard()) > 0.4f);
    REQUIRE(e.run(std::make_unique<TransportPlayCommand>(*e.engine)));
    CHECK(peakOf(e.heard()) == 0.0f);
    CHECK(e.stopped == 1);
}

TEST_CASE("R30s2: Stop ends an audition even when the song was never playing", "[r30s2]")
{
    EngineWithSpeaker e;                     // the F51 case: transport already stopped
    e.audition(440.0);
    REQUIRE_FALSE(e.engine->isPlaying());
    REQUIRE(e.run(std::make_unique<TransportStopCommand>(*e.engine)));
    CHECK(peakOf(e.heard()) == 0.0f);
    CHECK(e.engine->previews().state().kind == PreviewKind::None);
}

TEST_CASE("R30s2: Record that starts ends an audition; Record that is refused leaves it alone", "[r30s2]")
{
    EngineWithSpeaker e;
    REQUIRE(e.folder.createDirectory());
    e.project.projectFilePath = e.folder.getChildFile("song.tocco").getFullPathName().toStdString();
    REQUIRE(e.undo.executeCommand(std::make_unique<AddTrackCommand>("trk_keys", "Keys", TrackType::Midi), e.project));
    syncEngineTracks(e.project, *e.engine);

    e.audition(440.0);
    CHECK_FALSE(e.run(std::make_unique<ToggleRecordingCommand>(*e.engine)));   // nothing armed: refused
    CHECK(peakOf(e.heard()) > 0.4f);                                            // nothing happened, so it plays on

    REQUIRE(e.undo.executeCommand(std::make_unique<ArmTrackCommand>("trk_keys", true), e.project));
    syncEngineTracks(e.project, *e.engine);
    REQUIRE(e.run(std::make_unique<ToggleRecordingCommand>(*e.engine)));
    CHECK(peakOf(e.heard()) == 0.0f);
    CHECK(e.stopped == 1);
}

// ---------------------------------------------------------------------------
// The panels. Loop, Version and Comparison auditions are three different
// sounds with three different frequencies; whichever was started last must be
// the ONLY one at the output, and the panel that lost must know it lost.
// ---------------------------------------------------------------------------
namespace {

/** A stereo WAV of one steady tone, written at `rate` (not the output's: the comparison player must resample). */
juce::File writeTone(const juce::File& folder, const juce::String& name, double hz, int rate, double seconds) {
    auto file = folder.getChildFile(name);
    juce::AudioBuffer<float> tone(2, static_cast<int>(rate * seconds));
    for (int i = 0; i < tone.getNumSamples(); ++i) {
        const float v = 0.5f * static_cast<float>(std::sin(2.0 * kPi * hz * i / rate));
        tone.setSample(0, i, v);
        tone.setSample(1, i, v);
    }
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::FileOutputStream> out(file.createOutputStream());
    REQUIRE(out != nullptr);
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(out.release(), rate, 2, 16, {}, 0));
    REQUIRE(writer != nullptr);
    writer->writeFromAudioSampleBuffer(tone, 0, tone.getNumSamples());
    return file;
}

std::shared_ptr<juce::AudioBuffer<float>> toneBuffer(double hz, double seconds) {
    auto buf = std::make_shared<juce::AudioBuffer<float>>(2, static_cast<int>(kRate * seconds));
    for (int i = 0; i < buf->getNumSamples(); ++i) {
        const float v = 0.5f * static_cast<float>(std::sin(2.0 * kPi * hz * i / kRate));
        buf->setSample(0, i, v);
        buf->setSample(1, i, v);
    }
    return buf;
}

/** An engine with an open "speaker" and a temp folder. The saved-loops-folder guard is declared FIRST so it is
    still alive when a test points a panel at the folder (setLoopsFolder writes Sowily's real saved setting). */
struct PanelsOnOneSpeaker {
    TestFixtures::ScopedSavedLoopsFolder restoreLoopsFolder;
    std::unique_ptr<AudioEngine> engine = TestFixtures::makeEngine();
    ProjectState project;
    juce::File folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getChildFile("ToccoR30s2panels_" + juce::Uuid().toString());
    PanelsOnOneSpeaker() {
        REQUIRE(folder.createDirectory());
        engine->prepareToPlay(kRate, kBlock);
        engine->previews().prepare(kRate, kBlock);
    }
    ~PanelsOnOneSpeaker() { engine->previews().stopAll(); folder.deleteRecursively(); }
    juce::AudioBuffer<float> heard(int blocks = 4) { return pull(engine->previews(), blocks); }
};

} // namespace

TEST_CASE("R30s2: loop, version and comparison each replace the last, and the loser knows", "[r30s2]")
{
    PanelsOnOneSpeaker s;
    LoopBrowserPanel loops(s.project, *s.engine);
    loops.getAuditionTrimButton().setToggleState(false, juce::dontSendNotification); // This proof measures ownership, at its original level.
    BufferAuditionPlayer versions(&s.engine->previews());
    CollaborationFilePlayer candidate(&s.engine->previews());
    loops.setLoopsFolder(s.folder);

    loops.previewLoop(writeTone(s.folder, "loop_tone.wav", 440.0, 48000, 1.0));
    requireLoopPreview(loops);
    CHECK(amplitudeAt(s.heard(), 440.0) > 0.2);

    std::string error;
    REQUIRE(versions.play(toneBuffer(880.0, 1.0), "Version", error));
    auto second = s.heard();
    CHECK(amplitudeAt(second, 880.0) > 0.4);
    CHECK(amplitudeAt(second, 440.0) < 0.01);       // the loop is gone from the output...
    CHECK_FALSE(loops.isPreviewActive());           // ...and its panel knows it lost
    CHECK(loops.getPreviewingFile() == juce::File());   // ...and the row's "playing" light went out with it
    CHECK(versions.isPlaying());

    // 44.1 kHz file into a 48 kHz output: the comparison player has to resample it.
    const auto candidateFile = writeTone(s.folder, "candidate.wav", 660.0, 44100, 1.0);
    REQUIRE(candidate.play(candidateFile.getFullPathName().toStdString(), "Option", error));
    auto third = s.heard();
    CHECK(amplitudeAt(third, 660.0) > 0.3);
    CHECK(amplitudeAt(third, 880.0) < 0.01);        // the version is gone
    CHECK_FALSE(versions.isPlaying());
    CHECK(s.engine->previews().state().kind == PreviewKind::Comparison);

    s.engine->previews().stopAll();
    CHECK(peakOf(s.heard(2)) == 0.0f);
}

TEST_CASE("R30s2: an audition that plays to its end leaves the output", "[r30s2]")
{
    PanelsOnOneSpeaker s;
    BufferAuditionPlayer versions(&s.engine->previews());
    std::string error;
    REQUIRE(versions.play(toneBuffer(440.0, 0.05), "Version", error));   // 2,400 samples: five blocks
    REQUIRE(versions.isPlaying());
    s.heard(8);                                                          // the device drains it
    CHECK_FALSE(versions.isPlaying());
    CHECK(s.engine->previews().state().kind == PreviewKind::None);       // and nothing lingers as "playing"
}

TEST_CASE("R30s2: starting a comparison stops the song; during a take it is refused", "[r30s2]")
{
    PanelsOnOneSpeaker s;
    UndoStack undo{50};
    BufferAuditionPlayer versions(&s.engine->previews());
    std::string error;

    REQUIRE(undo.executeDirect(std::make_unique<TransportPlayCommand>(*s.engine), s.project));
    REQUIRE(s.engine->isPlaying());
    REQUIRE(versions.play(toneBuffer(440.0, 1.0), "Version", error));
    CHECK_FALSE(s.engine->isPlaying());                                  // never both at once
    CHECK(peakOf(s.heard(2)) > 0.4f);                                    // and the comparison is what plays
    s.engine->previews().stopAll();

    s.project.projectFilePath = s.folder.getChildFile("song.tocco").getFullPathName().toStdString();
    REQUIRE(undo.executeCommand(std::make_unique<AddTrackCommand>("trk_keys", "Keys", TrackType::Midi), s.project));
    REQUIRE(undo.executeCommand(std::make_unique<ArmTrackCommand>("trk_keys", true), s.project));
    syncEngineTracks(s.project, *s.engine);
    REQUIRE(undo.executeDirect(std::make_unique<ToggleRecordingCommand>(*s.engine), s.project));
    REQUIRE(s.engine->isRecording());
    CHECK_FALSE(versions.play(toneBuffer(440.0, 1.0), "Version", error));
    CHECK(error.find("Stop recording first") != std::string::npos);
    CHECK(s.engine->isRecording());                                      // the take was not touched
    CHECK(peakOf(s.heard(2)) == 0.0f);
    s.engine->setRecording(false);
    s.engine->setPlaying(false);
}

TEST_CASE("R30s2: a loop is left playing over the song on purpose", "[r30s2]")
{
    PanelsOnOneSpeaker s;                     // auditioning a loop against the song is the point of the browser
    UndoStack undo{50};
    LoopBrowserPanel loops(s.project, *s.engine);
    loops.getAuditionTrimButton().setToggleState(false, juce::dontSendNotification); // This proof measures ownership, at its original level.
    loops.setLoopsFolder(s.folder);
    REQUIRE(undo.executeDirect(std::make_unique<TransportPlayCommand>(*s.engine), s.project));
    loops.previewLoop(writeTone(s.folder, "over_the_song.wav", 440.0, 48000, 1.0));
    requireLoopPreview(loops);
    CHECK(s.engine->isPlaying());
    s.engine->setPlaying(false);
}

TEST_CASE("R30s2: closing a pane and File > New each release the output exactly once", "[r30s2]")
{
    PanelsOnOneSpeaker s;
    {
        BufferAuditionPlayer versions(&s.engine->previews());
        std::string error;
        REQUIRE(versions.play(toneBuffer(440.0, 1.0), "Version", error));
        REQUIRE(s.engine->previews().state().kind == PreviewKind::Version);
    }                                                                     // the pane closes
    CHECK(s.engine->previews().state().kind == PreviewKind::None);
    CHECK(peakOf(s.heard(2)) == 0.0f);

    ProjectState project;
    UndoStack undo{10};
    auto window = TestFixtures::makeMainComponent(project, *s.engine, undo);
    window->getDeviceManager().removeAudioCallback(window.get());
    int told = 0;
    std::string why;
    REQUIRE(s.engine->previews().claim(PreviewKind::Loop, "loop", std::make_shared<SineSource>(440.0),
                                       [&told] { ++told; }, &why).valid());
    undo.setHasUnsavedChanges(false);
    window->invokeMenuActionForTest(0, AppMenuBarModel::kFileNew);
    CHECK(peakOf(s.heard(2)) == 0.0f);                                    // a new song does not inherit the old one's audition
    CHECK(told == 1);
}

// ---------------------------------------------------------------------------
// A30-05: the numbers must describe the FILE that is played. Musical requirement, independent of the code
// under test: two tones of amplitude 0.9 and 0.6 can never sum to more than 1.5, and (at 440 and 660 Hz over
// one second) come within a hair of it. A speaker cannot play more than full scale, so an honest audition of
// that sound is the same sound made a little quieter -- every sample scaled by ONE number -- and the file must
// hold exactly that: not a flat-topped copy stopped at 1.0, and not a re-shaped or normalised one.
// ---------------------------------------------------------------------------
namespace {

juce::AudioBuffer<float> overUnityTwoTone(int rate = 48000, double seconds = 1.0) {
    juce::AudioBuffer<float> buf(2, static_cast<int>(rate * seconds));
    for (int i = 0; i < buf.getNumSamples(); ++i) {
        const double t = static_cast<double>(i) / rate;
        const float v = static_cast<float>(0.9 * std::sin(2.0 * kPi * 440.0 * t) + 0.6 * std::sin(2.0 * kPi * 660.0 * t));
        buf.setSample(0, i, v);
        buf.setSample(1, i, v);
    }
    return buf;
}

/** The test's own decode of a file: its samples, read fresh, independent of the production reader code. */
juce::AudioBuffer<float> decodeIndependently(const juce::File& file, double& rate) {
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    REQUIRE(reader != nullptr);
    rate = reader->sampleRate;
    juce::AudioBuffer<float> out(static_cast<int>(reader->numChannels), static_cast<int>(reader->lengthInSamples));
    reader->read(&out, 0, out.getNumSamples(), 0, true, true);
    return out;
}

double scanPeak(const juce::AudioBuffer<float>& b, int& over) {
    double peak = 0.0;
    over = 0;
    for (int c = 0; c < b.getNumChannels(); ++c)
        for (int i = 0; i < b.getNumSamples(); ++i) {
            const double m = std::abs(static_cast<double>(b.getSample(c, i)));
            peak = std::max(peak, m);
            if (m > 1.0) ++over;
        }
    return peak;
}

/** The largest gap between the decoded file and (raw sample x gain), over every channel and sample. */
double worstDeviationFromScaled(const juce::AudioBuffer<float>& file, const juce::AudioBuffer<float>& raw, double gain) {
    double worst = 0.0;
    for (int c = 0; c < file.getNumChannels(); ++c)
        for (int i = 0; i < file.getNumSamples(); ++i)
            worst = std::max(worst, std::abs(static_cast<double>(file.getSample(c, i)) - raw.getSample(c, i) * gain));
    return worst;
}

struct TempFolder {
    juce::File folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getChildFile("ToccoR30s2measure_" + juce::Uuid().toString());
    TempFolder() { REQUIRE(folder.createDirectory()); }
    ~TempFolder() { folder.deleteRecursively(); }
};

constexpr double kOneStep16 = 2.0 / 32768.0;   // two steps of a 16-bit file: the most rounding can move a sample

} // namespace

TEST_CASE("R30s2: an over-unity audition is written scaled, not clipped, and both facts are reported", "[r30s2]")
{
    TempFolder t;
    const auto raw = overUnityTwoTone();
    const double rawPeak = auditionBufferPeak(raw);
    CHECK(rawPeak > 1.4);                                   // the requirement: the render really is above full scale
    CHECK(rawPeak <= 1.5 + 1e-6);
    const double gain = commonAuditionGain(rawPeak);

    auto played = raw;                                      // the buffer a panel would play
    const auto file = t.folder.getChildFile("candidate.wav");
    AuditionFileMeasure info;
    std::string error;
    REQUIRE(writeAuditionFile(file, played, 48000, 16, gain, info, error));

    double rate = 0.0;
    const auto decoded = decodeIndependently(file, rate);
    int overSamples = 0;
    const double filePeak = scanPeak(decoded, overSamples);
    CHECK(worstDeviationFromScaled(decoded, raw, gain) <= kOneStep16);   // every sample is the raw one times ONE gain
    CHECK(overSamples == 0);
    CHECK(filePeak == Catch::Approx(kAuditionCeiling).margin(kOneStep16));   // the loud peak lands on the ceiling, not on a clip
    CHECK(info.measured.clippingCount == 0);                // no flat top in the file

    CHECK(info.peakLinear == Catch::Approx(filePeak).margin(1e-9));      // the report is what an independent scan finds
    CHECK(info.overRangeSamples == overSamples);
    CHECK_FALSE(info.sourceOverload);                       // the FILE holds nothing above full scale
    CHECK(info.sha256 == juce::SHA256(file).toHexString().toStdString());
    CHECK(info.frames == 48000);
    CHECK(info.sampleRate == 48000);
    CHECK(info.channels == 2);
    CHECK(info.bitsPerSample == 16);
    CHECK_FALSE(info.floatingPoint);                        // integer PCM: Python's `wave` and Sowily's A/B scripts can read it
    CHECK(info.measured.peakDbFS == Catch::Approx(20.0 * std::log10(filePeak)).margin(0.01));
    CHECK(info.measured.loudnessMeasured);

    // Scaling every sample by g changes loudness by exactly 20*log10(g) LU: the file is the raw sound, quieter.
    const auto rawLufs = AudioMeasurementCalculator::compute(raw, 48000.0, 0.0, "equal_temperament", nullptr, 0,
        MeasurementStages::Level | MeasurementStages::Loudness).integratedLufs;
    CHECK(info.measured.integratedLufs == Catch::Approx(rawLufs + 20.0 * std::log10(gain)).margin(0.1));

    // What is PLAYED is what was written: the buffer the writer scaled is the buffer a panel would play.
    CHECK(played.getSample(0, 1234) == Catch::Approx(raw.getSample(0, 1234) * gain).margin(1e-6));
}

TEST_CASE("R30s2: a sound that needs no protection is written exactly as it is", "[r30s2]")
{
    TempFolder t;
    juce::AudioBuffer<float> quiet(2, 48000);
    for (int i = 0; i < quiet.getNumSamples(); ++i) {
        const float v = 0.5f * static_cast<float>(std::sin(2.0 * kPi * 440.0 * i / 48000.0));
        quiet.setSample(0, i, v);
        quiet.setSample(1, i, v);
    }
    const auto raw = quiet;
    CHECK(commonAuditionGain(auditionBufferPeak(raw)) == 1.0);   // nothing over full scale: no change at all
    const auto file = t.folder.getChildFile("quiet.wav");
    AuditionFileMeasure info;
    std::string error;
    REQUIRE(writeAuditionFile(file, quiet, 48000, 16, 1.0, info, error));
    double rate = 0.0;
    CHECK(worstDeviationFromScaled(decodeIndependently(file, rate), raw, 1.0) <= kOneStep16);
    CHECK(info.peakLinear == Catch::Approx(0.5).margin(kOneStep16));
}

TEST_CASE("R30s2: the old path reported a peak the file did not have", "[r30s2]")
{
    // The fault this stage repairs, kept as a test so it cannot quietly come back: the SAME over-unity buffer
    // handed straight to a 16-bit writer is stopped at full scale, so "peak 1.49" described a sound nobody was given.
    TempFolder t;
    const auto rendered = overUnityTwoTone();
    const auto file = t.folder.getChildFile("sixteen.wav");
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(
            file.createOutputStream().release(), 48000.0, 2, 16, {}, 0));
        REQUIRE(writer != nullptr);
        writer->writeFromAudioSampleBuffer(rendered, 0, rendered.getNumSamples());
    }
    double rate = 0.0;
    int over = 0;
    const double filePeak = scanPeak(decodeIndependently(file, rate), over);
    int renderOver = 0;
    const double renderPeak = scanPeak(rendered, renderOver);
    CHECK(filePeak <= 1.0001);                       // clamped in the file...
    CHECK(renderPeak - filePeak > 0.4);              // ...while the render said 1.4+
}

TEST_CASE("R30s2: one loud sample in a long file is found, not skipped", "[r30s2]")
{
    // 20 s at 44.1 kHz is 882,000 samples. The old level pass looked at every 4th one and would have missed a
    // lone spike at an index that is not a multiple of 4 -- reporting a quiet file that was in fact over full scale.
    TempFolder t;
    juce::AudioBuffer<float> longFile(2, 882000);
    longFile.clear();
    longFile.setSample(0, 400001, 1.5f);
    const double rawPeak = auditionBufferPeak(longFile);
    CHECK(rawPeak == Catch::Approx(1.5));                                  // the raw figure finds the spike exactly
    const double gain = commonAuditionGain(rawPeak);
    const auto file = t.folder.getChildFile("spike.wav");
    AuditionFileMeasure info;
    std::string error;
    REQUIRE(writeAuditionFile(file, longFile, 44100, 16, gain, info, error));
    CHECK(info.peakLinear == Catch::Approx(kAuditionCeiling).margin(kOneStep16));   // the spike is in the file, at the ceiling
    CHECK(info.measured.peakDbFS == Catch::Approx(20.0 * std::log10(kAuditionCeiling)).margin(0.01));
}

TEST_CASE("R30s2: a common gain protects without changing the difference between two sides", "[r30s2]")
{
    const double g = commonAuditionGain(1.5, 0.5);
    CHECK(g == Catch::Approx(kAuditionCeiling / 1.5));
    CHECK(1.5 * g <= 1.0);                                    // the loud side no longer clips
    CHECK((0.5 * g) / (1.5 * g) == Catch::Approx(0.5 / 1.5)); // the quiet side is still exactly a third as loud
    CHECK(commonAuditionGain(0.7, 0.4) == 1.0);               // nothing over full scale: the sound is left alone
    CHECK(commonAuditionGain(1.0, 1.0) == 1.0);               // exactly full scale is not over it
    CHECK(commonAuditionGain(3.0) <= 1.0);
    CHECK(commonAuditionGain(0.4, 2.0) == commonAuditionGain(2.0, 0.4));   // order does not matter
}

TEST_CASE("R30s2: two written sides keep their difference in level", "[r30s2]")
{
    // The requirement: attenuating for a speaker must not decide which option "wins". A loud original (peak 1.5)
    // and a quiet option (peak 0.5) are written with the SAME gain; in the files the option is still exactly a third.
    TempFolder t;
    juce::AudioBuffer<float> original(2, 48000), option(2, 48000);
    for (int i = 0; i < 48000; ++i) {
        const double phase = 2.0 * kPi * 440.0 * i / 48000.0;
        original.setSample(0, i, static_cast<float>(1.5 * std::sin(phase)));
        original.setSample(1, i, original.getSample(0, i));
        option.setSample(0, i, static_cast<float>(0.5 * std::sin(phase)));
        option.setSample(1, i, option.getSample(0, i));
    }
    const double gain = commonAuditionGain(auditionBufferPeak(original), auditionBufferPeak(option));
    CHECK(gain < 1.0);
    AuditionFileMeasure a, b;
    std::string error;
    REQUIRE(writeAuditionFile(t.folder.getChildFile("original.wav"), original, 48000, 16, gain, a, error));
    REQUIRE(writeAuditionFile(t.folder.getChildFile("option.wav"), option, 48000, 16, gain, b, error));
    CHECK(a.peakLinear <= 1.0);
    CHECK(b.peakLinear / a.peakLinear == Catch::Approx(0.5 / 1.5).margin(0.005));
    CHECK(b.measured.integratedLufs - a.measured.integratedLufs == Catch::Approx(20.0 * std::log10(0.5 / 1.5)).margin(0.1));
}

TEST_CASE("R30s2: the preview payloads carry file measures, the common gain and the overload warning", "[r30s2]")
{
    CollaborationPreview preview;
    preview.ok = true;
    preview.originalRenderPeak = 0.5;
    preview.candidateRenderPeak = 1.5;
    preview.commonGain = commonAuditionGain(0.5, 1.5);
    const auto var = preview.toVar();
    CHECK(static_cast<bool>(var.getProperty("source_overload", false)));          // the RENDER was over full scale
    CHECK(static_cast<double>(var.getProperty("common_audition_gain", 0.0)) == Catch::Approx(kAuditionCeiling / 1.5));
    CHECK(static_cast<double>(var.getProperty("common_audition_gain_db", 0.0)) < -3.0);
    CHECK(static_cast<double>(var.getProperty("candidate_render_peak_linear", 0.0)) == Catch::Approx(1.5));
    CHECK(var.getProperty("original_file", {}).isObject());
    CHECK(var.getProperty("candidate_file", {}).isObject());
    CHECK(var.getProperty("level_policy", "").toString().isNotEmpty());
    CHECK(var.getProperty("loudness_matching", "").toString() == "none");            // unchanged, still no matching
    CHECK_FALSE(static_cast<bool>(var.getProperty("measurements_mean_better", true))); // and still no verdict

    CollaborationPreview quiet;
    quiet.originalRenderPeak = 0.4;
    quiet.candidateRenderPeak = 0.6;
    CHECK_FALSE(static_cast<bool>(quiet.toVar().getProperty("source_overload", true)));   // no warning when there is nothing to warn of

    AuditionResult version;
    version.peak = 1.5f;
    version.gain = commonAuditionGain(1.5);
    const auto versionVar = auditionResultToVar(version);
    CHECK(static_cast<bool>(versionVar.getProperty("source_overload", false)));
    CHECK(static_cast<double>(versionVar.getProperty("audition_gain_db", 0.0)) < -3.0);
    CHECK(versionVar.getProperty("file_measurements", {}).isObject());
}

TEST_CASE("R30s2: what is playing is said in words, to the status bar and to an agent alike", "[r30s2]")
{
    PanelsOnOneSpeaker s;
    ProjectState project;
    UndoStack undo{10};
    auto window = TestFixtures::makeMainComponent(project, *s.engine, undo);
    window->getDeviceManager().removeAudioCallback(window.get());
    CHECK(window->previewIndicatorText().isEmpty());                       // silence says nothing

    bool sawStopping = false;
    std::string why;
    REQUIRE(s.engine->previews().claim(PreviewKind::Loop, "hello.wav", std::make_shared<SineSource>(440.0),
        [&] { sawStopping = static_cast<bool>(previewStateToVar(s.engine->previews().state()).getProperty("stopping", false)); }, &why).valid());

    const auto line = window->previewIndicatorText().toStdString();
    CHECK(line.find("not the song") != std::string::npos);
    CHECK(line.find("loop") != std::string::npos);
    CHECK(line.find("hello.wav") != std::string::npos);
    CHECK(line.find("Stop") != std::string::npos);                          // and how to end it

    const auto data = previewStateToVar(s.engine->previews().state());       // what get_engine_status carries
    CHECK(static_cast<bool>(data.getProperty("active", false)));
    CHECK(data.getProperty("kind", "").toString() == "loop");
    CHECK(data.getProperty("label", "").toString() == "hello.wav");
    CHECK(data.getProperty("sentence", "").toString().toStdString() == line);   // the person and the agent read one sentence

    s.engine->previews().stopAll();
    CHECK(sawStopping);                                                     // "stopping" was visible while its owner was told
    CHECK(window->previewIndicatorText().isEmpty());
    CHECK_FALSE(static_cast<bool>(previewStateToVar(s.engine->previews().state()).getProperty("active", true)));
}
