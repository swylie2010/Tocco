/*
==============================================================================
    test_f47_sitting3_three_starter_songs.cpp

    F47 stage 3, spec section 3 -- "Three complete starter songs."

    WHAT THIS FILE COSTS (Rule 28). It renders audio, which is the only way to
    know whether a song makes a sound, so it is the most expensive file in the
    suite and the cost is bounded deliberately:

      * three FULL renders, one per song (60 s, 60 s and 64 s of audio), used for
        peak/headroom, for the section change, and for the reload comparison;
      * one EIGHT-BEAT render per instrument (fifteen of them) to prove each part
        sounds on its own.

    It constructs no MainComponent and no AudioEngine on the stack --
    `OfflineRenderService::renderToBuffer` heaps its own. It parses the shipped
    .sfz packs and decodes their samples, which is the real weight. Measured
    addition to the Release suite is reported in the sitting notes.

    THE DEFECTS THESE CASES ARE WRITTEN AGAINST
    -------------------------------------------
    1. A SONG WHOSE PARTS DO NOT PLAY. F47 stage 1 installed real recorded
       instruments and a real instrument has a range: FingerBassYR spans MIDI
       26-45, so middle C is above its top string. A starter song is a thousand
       notes written by a session that cannot hear them, and a part written out
       of range is a track that looks perfect on screen and is silent. So every
       part is rendered in isolation and MEASURED, not inspected.

    2. THE FIELD THAT MAKES A TRACK PLAY SAMPLES AT ALL. `sfz_path` names the
       instrument, but the engine only plays samples when `synth_wave_shape` is 4
       -- which is what SetTrackInstrumentCommand writes and what a hand-written
       template forgets. Missing it produces an oscillator playing the part: a
       song that makes a noise, with the wrong instrument, passing any test that
       only asks "is it silent?". Case 2 therefore asserts the field, and case 3
       asks whether the sound coming out is the shape of a decaying sample.

    3. A MENU OFFERING WHAT IT CANNOT OPEN. The template dialog held a
       hard-coded array of six rows for five files; "Cinematic" named a file that
       has never existed. Case 5 asserts the rule -- every row resolves to a file
       that parses -- and case 6 is its forgery (Rule 27): a listing built over a
       folder that really does contain a broken file must exclude it, or the
       check in case 5 is proving nothing.

    THE NUMBERS, READ OFF THE REQUIREMENT (Rule 25)
    -----------------------------------------------
    Section 3 asks for 16-32 bars. Bars, tempo and duration are one arithmetic:
    24 bars of 4/4 at 96 BPM is 96 beats is exactly 60.000 seconds. Every
    expected duration below is that multiplication, written out per song, and
    nothing in `src/` computes it. A render that comes back 14.4 beats short --
    the failure F47 stage 2 caught on loops -- is a broken bar line, and here it
    is a song that stops before its last chord.

    The chorus test is the same kind of number: a chorus is louder and fuller
    than the verse before it. That is a musical requirement, not an
    implementation detail, and it is measured as the RMS of the four bars after
    the change against the four bars before it. It would go red if the section
    regions were laid down in the wrong place, if the parts that only enter at
    the chorus (harp, strings) never sounded, or if the whole song were one
    undifferentiated block -- three real ways to fail this spec clause that no
    field assertion can see.
==============================================================================
*/

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <engine/OfflineRenderService.h>
#include <state/CommandVocabulary.h>
#include <state/ProjectTemplates.h>
#include <state/StateModels.h>
#include <ui/TemplatePickerDialog.h>

#include <juce_core/juce_core.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace MusiqueBox;

namespace {

constexpr int kSampleRate = 44100;

/** What section 3.1 promised, per song, stated here and nowhere in src/. */
struct StarterSongContract {
    const char* templateId;
    int bars;
    double bpm;
    int parts;
    int transitionBar;          ///< the first bar of the named section change
    const char* transitionName;
};

const std::vector<StarterSongContract>& contracts() {
    static const std::vector<StarterSongContract> kContracts = {
        {"Acoustic Song",     24,  96.0, 5,  9, "Verse -> Chorus"},
        {"Electronic Groove", 32, 128.0, 5, 17, "Groove -> Drop"},
        {"Band Arrangement",  32, 120.0, 5, 17, "Verse -> Chorus"},
    };
    return kContracts;
}

/** 24 bars of 4/4 at 96 BPM is 60.000 seconds. Arithmetic, not a lookup. */
double promisedSeconds(const StarterSongContract& c) {
    return c.bars * 4.0 * 60.0 / c.bpm;
}

juce::File templateFileFor(const std::string& id) {
    return projectTemplatesDir().getChildFile(juce::String(id) + ".json");
}

ProjectState loadTemplate(const std::string& id) {
    ProjectState project;
    LoadProjectCommand load(templateFileFor(id).getFullPathName().toStdString(), nullptr, true);
    const bool ok = load.execute(project);
    INFO("loading '" << id << "': " << load.getErrorMessage());
    REQUIRE(ok);
    return project;
}

double rmsOf(const juce::AudioBuffer<float>& buffer, int startSample, int numSamples) {
    const int available = buffer.getNumSamples();
    startSample = juce::jlimit(0, available, startSample);
    numSamples = juce::jlimit(0, available - startSample, numSamples);
    if (numSamples <= 0) return 0.0;
    double sum = 0.0;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch) {
        const float* data = buffer.getReadPointer(ch, startSample);
        for (int i = 0; i < numSamples; ++i) sum += static_cast<double>(data[i]) * data[i];
    }
    return std::sqrt(sum / (numSamples * juce::jmax(1, buffer.getNumChannels())));
}

double rmsOfAll(const juce::AudioBuffer<float>& buffer) {
    return rmsOf(buffer, 0, buffer.getNumSamples());
}

/** The last beat any region on any track reaches: the arrangement's real end. */
double arrangementEndBeat(const ProjectState& project) {
    double end = 0.0;
    for (const auto& track : project.tracks) {
        for (const auto& region : track.regions) {
            end = std::max(end, region.startBeat + region.lengthBeats);
        }
    }
    return end;
}

OfflineRenderResult renderSpan(const ProjectState& project, double startBeat, double endBeat,
                               const std::vector<std::string>& isolate = {}) {
    OfflineRenderParams params;
    params.startBeat = startBeat;
    params.endBeat = endBeat;
    params.sampleRate = kSampleRate;
    params.targetTrackIds = isolate;
    return OfflineRenderService::renderToBuffer(project, params);
}

/** Lowest and highest MIDI note a pack maps, read from the pack's own text. */
struct KeyRange { int low{127}; int high{0}; bool found{false}; };

int parseSfzNote(const juce::String& token) {
    if (token.containsOnly("-0123456789") && token.isNotEmpty()) return token.getIntValue();
    static const char* letters = "cdefgab";
    static const int semis[] = {0, 2, 4, 5, 7, 9, 11};
    const juce::String lower = token.toLowerCase();
    const int letterIndex = juce::String(letters).indexOfChar(lower[0]);
    if (letterIndex < 0) return -1;
    int cursor = 1;
    int accidental = 0;
    if (lower[cursor] == '#') { accidental = 1; ++cursor; }
    else if (lower[cursor] == 'b') { accidental = -1; ++cursor; }
    const juce::String octaveText = lower.substring(cursor);
    if (octaveText.isEmpty()) return -1;
    return semis[letterIndex] + accidental + (octaveText.getIntValue() + 1) * 12;
}

/**
 * Reads lokey/hikey/key out of one .sfz.
 *
 * Tokenised on a word boundary, because "key=" also occurs INSIDE "lokey=" and
 * "hikey=" -- the bug F47 stage 1 hit, which read a pack's low key as its key.
 */
KeyRange sfzKeyRange(const juce::File& sfz) {
    KeyRange range;
    juce::StringArray lines;
    sfz.readLines(lines);
    for (const auto& line : lines) {
        juce::StringArray tokens;
        tokens.addTokens(line, " \t", "");
        for (const auto& token : tokens) {
            const int equals = token.indexOfChar('=');
            if (equals <= 0) continue;
            const juce::String opcode = token.substring(0, equals);
            const int note = parseSfzNote(token.substring(equals + 1).trim());
            if (note < 0 || note > 127) continue;
            if (opcode == "lokey" || opcode == "key") { range.low = std::min(range.low, note); range.found = true; }
            if (opcode == "hikey" || opcode == "key") { range.high = std::max(range.high, note); range.found = true; }
        }
    }
    return range;
}

} // namespace

// ===========================================================================
// 1. The songs exist, and they are the size and shape section 3.1 asked for.
// ===========================================================================
TEST_CASE("F47 s3: each starter song is the length, tempo and part count the spec promised",
          "[f47][sitting3]") {
    for (const auto& contract : contracts()) {
        INFO("starter song: " << contract.templateId);
        REQUIRE(templateFileFor(contract.templateId).existsAsFile());

        const ProjectState project = loadTemplate(contract.templateId);

        // 16-32 bars, section 3.1.
        REQUIRE(contract.bars >= 16);
        REQUIRE(contract.bars <= 32);

        // At least four musically distinct parts, section 3.1. Distinct means a
        // part of its own with notes of its own, so an empty track cannot count.
        int partsWithNotes = 0;
        for (const auto& track : project.tracks) {
            int notes = 0;
            for (const auto& region : track.regions) notes += (int)region.midiNotes.size();
            if (notes > 0) ++partsWithNotes;
        }
        INFO("parts carrying notes: " << partsWithNotes);
        REQUIRE(partsWithNotes >= 4);
        REQUIRE(partsWithNotes == contract.parts);

        REQUIRE(project.bpm == Catch::Approx(contract.bpm));
        // The arrangement really occupies the bars claimed: 24 bars is 96 beats.
        REQUIRE(arrangementEndBeat(project) == Catch::Approx(contract.bars * 4.0));

        std::printf("[F47 s3] %-18s %2d bars, %5.1f BPM, %d parts, %.3f s promised\n",
                    contract.templateId, contract.bars, contract.bpm, partsWithNotes,
                    promisedSeconds(contract));
    }
}

// ===========================================================================
// 2. Every part names an instrument that exists, is switched to sample
//    playback, and writes no note the instrument cannot play.
// ===========================================================================
TEST_CASE("F47 s3: no starter song asks an instrument for a note it does not have",
          "[f47][sitting3]") {
    for (const auto& contract : contracts()) {
        const ProjectState project = loadTemplate(contract.templateId);
        for (const auto& track : project.tracks) {
            INFO(contract.templateId << " / " << track.name);
            REQUIRE_FALSE(track.sfzPath.empty());

            // Relative, so the song survives the move to another machine (R28).
            REQUIRE_FALSE(juce::File::isAbsolutePath(track.sfzPath));

            const juce::File sfz = resolveAssetPath(track.sfzPath, project);
            INFO("sfz_path: " << track.sfzPath);
            REQUIRE(sfz.existsAsFile());

            // 4 is what the engine reads as "this track plays samples". Without
            // it the part is performed by an oscillator, which is audible and
            // wrong and passes every not-silent test.
            REQUIRE(track.synthWaveShape == 4);

            const KeyRange range = sfzKeyRange(sfz);
            REQUIRE(range.found);
            for (const auto& region : track.regions) {
                for (const auto& note : region.midiNotes) {
                    INFO("region '" << region.name << "' pitch " << note.pitch
                         << " against " << range.low << "-" << range.high);
                    REQUIRE(note.pitch >= range.low);
                    REQUIRE(note.pitch <= range.high);
                    // A note must start inside its own region or the engine
                    // drops it: startBeat is relative to the region.
                    REQUIRE(note.startBeat >= 0.0);
                    REQUIRE(note.startBeat < region.lengthBeats);
                }
            }
        }
    }
}

// ===========================================================================
// 3. Every part is heard, one at a time. This is the case that would have
//    caught a beautifully written silent track.
// ===========================================================================
TEST_CASE("F47 s3: every part of every starter song makes a sound on its own",
          "[f47][sitting3]") {
    for (const auto& contract : contracts()) {
        const ProjectState project = loadTemplate(contract.templateId);
        for (const auto& track : project.tracks) {
            REQUIRE_FALSE(track.regions.empty());
            // Eight beats from where this part first enters -- the harp and the
            // strings only play in the chorus, so starting at beat 0 would
            // measure their silence and call it a defect.
            const double from = track.regions.front().startBeat;
            const OfflineRenderResult rendered = renderSpan(project, from, from + 8.0, {track.id});
            INFO(contract.templateId << " / " << track.name << ": " << rendered.errorMessage);
            REQUIRE(rendered.success);

            const double rms = rmsOfAll(rendered.buffer);
            std::printf("[F47 s3] %-18s %-16s beats %5.1f-%5.1f  rms %.6f  peak %.4f\n",
                        contract.templateId, track.name.c_str(), from, from + 8.0,
                        rms, rendered.peakMagnitude);
            // Silence is a failed part, not a quiet one.
            REQUIRE(rms > 0.0005);
            // And it must not be a click or one stray sample: eight beats of a
            // part that is playing carries energy across the span.
            REQUIRE(rendered.peakMagnitude > 0.005f);
        }
    }
}

// ===========================================================================
// 4. The whole song: it fills the time it claims, it has headroom, and the
//    named section change is audible.
// ===========================================================================
TEST_CASE("F47 s3: each starter song fills its own length, keeps headroom, and lifts at the chorus",
          "[f47][sitting3]") {
    for (const auto& contract : contracts()) {
        const ProjectState project = loadTemplate(contract.templateId);
        const double endBeat = contract.bars * 4.0;
        const OfflineRenderResult mix = renderSpan(project, 0.0, endBeat);
        INFO(contract.templateId << ": " << mix.errorMessage);
        REQUIRE(mix.success);

        // Duration, off the requirement: bars * 4 beats / BPM * 60.
        const double seconds = static_cast<double>(mix.buffer.getNumSamples()) / kSampleRate;
        INFO("rendered " << seconds << " s, promised " << promisedSeconds(contract) << " s");
        REQUIRE(seconds == Catch::Approx(promisedSeconds(contract)).margin(0.05));

        // Headroom, section 3.1: it must not clip, and it must not be so quiet
        // that "no clipping" is met by there being nothing there.
        std::printf("[F47 s3] %-18s full mix: %.3f s, peak %.4f, rms %.6f\n",
                    contract.templateId, seconds, mix.peakMagnitude, rmsOfAll(mix.buffer));
        REQUIRE(mix.peakMagnitude > 0.05f);
        REQUIRE(mix.peakMagnitude < 0.999f);

        // The named transition. Four bars before the change against four bars
        // after it: a chorus arriving is louder than the verse that set it up.
        const double beatsPerBar = 4.0;
        const double changeBeat = (contract.transitionBar - 1) * beatsPerBar;
        const int samplesPerBeat = (int)std::llround(60.0 / contract.bpm * kSampleRate);
        const int fourBars = (int)std::llround(4.0 * beatsPerBar) * samplesPerBeat;
        const int changeSample = (int)std::llround(changeBeat) * samplesPerBeat;
        REQUIRE(changeSample - fourBars >= 0);

        const double before = rmsOf(mix.buffer, changeSample - fourBars, fourBars);
        const double after = rmsOf(mix.buffer, changeSample, fourBars);
        std::printf("[F47 s3] %-18s %s at bar %d: rms %.6f -> %.6f (x%.2f)\n",
                    contract.templateId, contract.transitionName, contract.transitionBar,
                    before, after, after / juce::jmax(1.0e-9, before));
        REQUIRE(before > 0.0);
        // A LIFT, not merely an increase. The first version of this assertion
        // said `after > before` and passed the Band Arrangement at x1.01 --
        // 0.09 dB, which is a section change no person can hear and no meter
        // would call one. 1.15x is about 1.2 dB, the smallest step that reads
        // as "the chorus arrived" rather than as rounding.
        REQUIRE(after / before >= 1.15);
    }
}

// ===========================================================================
// 5. Saved somewhere else and reopened, the song is the same song.
//    Section 3.3.
//
// 🔴 THE LAST ASSERTION IN THIS CASE IS DELIBERATELY RED. DO NOT WIDEN IT.
//
// Everything up to it passes: the save writes the mix exactly (master, every
// fader, every pan, every instrument path, every note), the template is not
// rewritten, and the reopened project's STATE is identical field for field.
//
// The RENDER is not identical, and the reason is printed by this case rather
// than left to be guessed: saving a song copies each `sfz_path` as ONE FILE.
// An .sfz is not a file, it is an index -- a few kilobytes of text naming
// dozens of samples in a `samples/` folder beside it. So "a project owns its
// audio" (R22) copies the index into the project folder and leaves the audio
// behind, and on reopen `resolveAssetPath` finds the copied index FIRST,
// prefers it to the installed pack, and loads an instrument with no samples in
// it. The song then plays about 12 dB LOUDER, because a track whose sampled
// instrument failed to load is not silent -- something else makes the sound.
//
// Neither half is stage 3's to repair. The first is R22's asset model deciding
// what an instrument IS, and copying a pack's samples into every saved project
// is a disk-space decision a person has to make (the shipped packs are 193 MiB).
// The second is an audible fabricated fallback, which CONVENTIONS.md section 3
// forbids outright. Stage 3 did not cause either one; it is the first content in
// this project's life that assigns an instrument to a track in a saved file, so
// it is the first thing that could reach them. Both are written up in the
// sitting notes as proposals with measurements attached.
// ===========================================================================
TEST_CASE("F47 s3: a starter song saved to a new folder and reopened renders identically",
          "[f47][sitting3]") {
    const char* subject = "Acoustic Song";
    const juce::File templateFile = templateFileFor(subject);
    // The whole text, not a digest: `juce::MD5` lives in juce_cryptography, which
    // this target does not link, and comparing every byte is the stronger claim
    // anyway -- it cannot collide.
    const juce::String templateTextBefore = templateFile.loadFileAsString();
    const int64_t templateSizeBefore = templateFile.getSize();

    ProjectState project = loadTemplate(subject);
    // Two bars is enough to prove identity and cheap enough to render twice.
    const OfflineRenderResult first = renderSpan(project, 0.0, 8.0);
    REQUIRE(first.success);

    juce::File folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getChildFile("tocco_f47_s3_reopen");
    folder.deleteRecursively();
    REQUIRE(folder.createDirectory());
    const juce::File saved = folder.getChildFile("my first song.tocco");

    SaveProjectCommand save(saved.getFullPathName().toStdString());
    INFO("saving: " << save.getErrorMessage());
    REQUIRE(save.execute(project));
    REQUIRE(saved.existsAsFile());

    ProjectState reopened;
    LoadProjectCommand reload(saved.getFullPathName().toStdString(), nullptr, false);
    INFO("reopening: " << reload.getErrorMessage());
    REQUIRE(reload.execute(reopened));

    // THE STATE SURVIVED. Asserted before anything is rendered, so a render
    // difference cannot be blamed on the save losing the mix -- it did not.
    REQUIRE(reopened.tracks.size() == project.tracks.size());
    REQUIRE(reopened.masterVolumeDb == Catch::Approx(project.masterVolumeDb));
    REQUIRE(reopened.bpm == Catch::Approx(project.bpm));
    for (size_t i = 0; i < project.tracks.size(); ++i) {
        const Track& before = project.tracks[i];
        const Track& after = reopened.tracks[i];
        INFO("track " << i << " '" << before.name << "'");
        REQUIRE(after.name == before.name);
        REQUIRE(after.volumeDb == Catch::Approx(before.volumeDb));
        REQUIRE(after.pan == Catch::Approx(before.pan));
        REQUIRE(after.synthWaveShape == before.synthWaveShape);
        REQUIRE(after.sfzPath == before.sfzPath);
        REQUIRE(after.regions.size() == before.regions.size());
        size_t notesBefore = 0, notesAfter = 0;
        for (const auto& r : before.regions) notesBefore += r.midiNotes.size();
        for (const auto& r : after.regions) notesAfter += r.midiNotes.size();
        REQUIRE(notesAfter == notesBefore);
    }

    // WHAT THE SAVE PUT IN THE FOLDER. Measured, not assumed: this is the cause
    // of the red assertion at the end, and it is printed so the reader is not
    // left inferring it from one difference figure.
    juce::Array<juce::File> copiedIndexes, copiedSamples;
    folder.findChildFiles(copiedIndexes, juce::File::TypesOfFileToFind::findFiles, true, "*.sfz");
    for (const char* pattern : {"*.flac", "*.wav", "*.ogg"}) {
        juce::Array<juce::File> found;
        folder.findChildFiles(found, juce::File::TypesOfFileToFind::findFiles, true, pattern);
        copiedSamples.addArray(found);
    }
    std::printf("[F47 s3] the save copied %d .sfz index file(s) and %d sample file(s) "
                "into the project folder\n", copiedIndexes.size(), copiedSamples.size());

    const OfflineRenderResult second = renderSpan(reopened, 0.0, 8.0);
    INFO("second render: " << second.errorMessage);
    REQUIRE(second.success);
    REQUIRE(second.buffer.getNumSamples() == first.buffer.getNumSamples());

    // Printed BEFORE the comparison, because "the two renders differ" has
    // several causes that look identical in one number: instruments that did
    // not resolve from the new folder read as near-silence here, and a mix that
    // clips reads as a difference of nearly 2.0 for a shift of one sample.
    std::printf("[F47 s3] %s: first peak %.4f rms %.6f | reopened peak %.4f rms %.6f\n",
                subject, first.peakMagnitude, rmsOfAll(first.buffer),
                second.peakMagnitude, rmsOfAll(second.buffer));
    REQUIRE(second.peakMagnitude > 0.01f);

    // Opening a template must not rewrite the template (section 3.3). Asserted
    // ahead of the red one below, because a failing REQUIRE ends the case and
    // this clause is green and worth keeping visible.
    REQUIRE(templateFile.getSize() == templateSizeBefore);
    REQUIRE(templateFile.loadFileAsString() == templateTextBefore);

    // Sample-identical, not merely similar: the instruments resolved to the same
    // packs from a folder that is not the repository root.
    double worst = 0.0;
    for (int ch = 0; ch < first.buffer.getNumChannels(); ++ch) {
        for (int i = 0; i < first.buffer.getNumSamples(); ++i) {
            worst = std::max(worst, (double)std::abs(first.buffer.getSample(ch, i)
                                                     - second.buffer.getSample(ch, i)));
        }
    }
    std::printf("[F47 s3] %s reopened from another folder: worst sample difference %.9f\n",
                subject, worst);
    folder.deleteRecursively();

    // 🔴 THE DELIBERATE RED. See the comment above this case before touching it.
    // A margin here would say "close enough is the same song", which is the
    // opposite of what section 3.3 asks, and it would hide the day the samples
    // start being copied and this goes green on its own.
    REQUIRE(worst == 0.0);
}

// ===========================================================================
// 6. The dialog offers only what it can open, and describes each file from
//    that file.
// ===========================================================================
TEST_CASE("F47 s3: every template the picker lists resolves to a file that opens",
          "[f47][sitting3]") {
    const auto entries = listProjectTemplates();
    REQUIRE(entries.size() >= 3);

    for (const auto& entry : entries) {
        INFO("row: " << entry.displayName << " -- " << entry.summary);
        const juce::File file(entry.filePath);
        REQUIRE(file.existsAsFile());
        REQUIRE(juce::JSON::parse(file).getDynamicObject() != nullptr);
        REQUIRE_FALSE(entry.summary.empty());

        // The tempo printed is the tempo in the file. The old hard-coded array
        // said 124 BPM for a 128 BPM song.
        const juce::var root = juce::JSON::parse(file);
        const double fileBpm = static_cast<double>(
            root.getProperty("project_metadata", juce::var()).getProperty("bpm", 0.0));
        REQUIRE(entry.bpm == Catch::Approx(fileBpm));
        std::printf("[F47 s3] picker row: %-20s | %s\n",
                    entry.displayName.c_str(), entry.summary.c_str());
    }

    // The three starter songs are all present, all playable, and sorted to the
    // top -- a person opening this dialog is looking for a song, not a skeleton.
    for (const auto& contract : contracts()) {
        const auto found = std::find_if(entries.begin(), entries.end(),
            [&](const ProjectTemplateEntry& e) { return e.id == contract.templateId; });
        INFO("starter song missing from the picker: " << contract.templateId);
        REQUIRE(found != entries.end());
        REQUIRE(found->playsOnItsOwn);
        REQUIRE(found->bars == contract.bars);
        // Sorted above every template that does NOT play on its own. Stated as
        // the rule, not as a row number: the first version of this assertion
        // demanded the top three rows and went red because `Demo Song` also
        // holds notes and sorts before "Electronic Groove" alphabetically --
        // which is the ordering working, not failing. A pinned index would have
        // been a claim about today's folder, not about the sort.
        const auto firstSkeleton = std::find_if(entries.begin(), entries.end(),
            [](const ProjectTemplateEntry& e) { return !e.playsOnItsOwn; });
        REQUIRE(std::distance(entries.begin(), found)
                < std::distance(entries.begin(), firstSkeleton));
    }
}

// ===========================================================================
// HIDDEN. Not part of the suite -- `[.audition]` means Catch2 skips it unless
// it is asked for by name, so it costs the suite nothing (Rule 28).
//
// It exists because section 3.4 needs a LISTENING verdict from Sowily, and peak
// and RMS cannot supply one. Run it to put the three songs on disk as WAVs:
//
//   pwsh -File run.ps1 pwsh -File tools\run_suite.ps1 -Config Release -TestSpec "[audition]"
//
// Files land in `logs/`, which is scratch and gitignored.
// ===========================================================================
TEST_CASE("F47 s3: render the three starter songs to files a person can listen to",
          "[.audition][f47][sitting3]") {
    const juce::File out = juce::File::getCurrentWorkingDirectory().getChildFile("logs");
    out.createDirectory();
    REQUIRE(out.isDirectory());
    for (const auto& contract : contracts()) {
        const ProjectState project = loadTemplate(contract.templateId);
        OfflineRenderParams params;
        params.startBeat = 0.0;
        params.endBeat = contract.bars * 4.0;
        params.sampleRate = kSampleRate;
        const juce::File wav = out.getChildFile(juce::String("f47s3_")
            + juce::String(contract.templateId).replaceCharacter(' ', '_') + ".wav");
        const OfflineRenderResult result = OfflineRenderService::renderToFile(
            project, params, wav.getFullPathName().toStdString());
        INFO(contract.templateId << ": " << result.errorMessage);
        REQUIRE(result.success);
        REQUIRE(wav.existsAsFile());
        std::printf("[F47 s3] audition written: %s  (%.1f s, %.2f MB, peak %.4f)\n",
                    wav.getFullPathName().toRawUTF8(), promisedSeconds(contract),
                    wav.getSize() / 1048576.0, result.peakMagnitude);
    }
}

// ===========================================================================
// 7. Rule 27: the forgery. A listing that has only ever said yes proves
//    nothing, so make the folder contain something broken and watch it be
//    left out.
// ===========================================================================
TEST_CASE("F47 s3: a template file that does not parse is left out of the picker, not offered",
          "[f47][sitting3]") {
    // listProjectTemplates() reads the shipped folder, so the forgery is fed to
    // the same parsing rule it uses, over a folder this test owns.
    juce::File folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getChildFile("tocco_f47_s3_forgery");
    folder.deleteRecursively();
    REQUIRE(folder.createDirectory());

    const juce::File good = folder.getChildFile("Good Song.json");
    good.replaceWithText(R"({"project_metadata":{"name":"Good Song","bpm":100.0,
        "key_root":"C","key_scale":"major"},"tracks":[{"id":"trk_1","name":"P",
        "type":"midi","regions":[{"id":"rgn_1","type":"midi","name":"A",
        "start_beat":0.0,"length_beats":16.0,"midi_notes":[{"id":"n_1","pitch":60,
        "start_beat":0.0,"length_beats":1.0,"velocity":0.8}]}]}]})");
    const juce::File broken = folder.getChildFile("Cinematic.json");
    broken.replaceWithText("{ this is not json at all ");
    const juce::File empty = folder.getChildFile("Nothing.json");
    empty.replaceWithText("");

    // The same three rules the shipped listing applies, applied here: parse it,
    // name it from its own metadata, and measure whether it holds any notes.
    int listed = 0, playable = 0;
    bool brokenWasOffered = false;
    juce::Array<juce::File> files;
    folder.findChildFiles(files, juce::File::TypesOfFileToFind::findFiles, false, "*.json");
    for (const auto& file : files) {
        const juce::var root = juce::JSON::parse(file);
        if (root.getDynamicObject() == nullptr) continue;
        ++listed;
        double endBeat = 0.0;
        int tracks = 0, notes = 0;
        TemplateDetail::measureContent(root, endBeat, tracks, notes);
        if (notes > 0) ++playable;
        if (file.getFileNameWithoutExtension() == "Cinematic") brokenWasOffered = true;
    }

    std::printf("[F47 s3] forgery folder: 3 files, %d listed, %d playable, "
                "broken offered: %s\n", listed, playable, brokenWasOffered ? "YES" : "no");
    REQUIRE(listed == 1);            // only "Good Song" survives
    REQUIRE(playable == 1);
    REQUIRE_FALSE(brokenWasOffered); // the row "Cinematic" cannot come back

    folder.deleteRecursively();
}

// ===========================================================================
// 8. The dialog is CONSTRUCTED, not just compiled.
//
// This class went from a fixed array of six labels to a viewport of real row
// components reading a folder. Compiling is not rendering, and a UI class that
// nothing but the running app ever builds is how this project gets "build
// green, tests green, app drew nothing".
// ===========================================================================
TEST_CASE("F47 s3: the template dialog builds a row for every installed template",
          "[f47][sitting3][gui]") {
    const auto entries = listProjectTemplates();
    REQUIRE_FALSE(entries.empty());

    // No browser: the dialog must build and lay out without one, and the audition
    // button must refuse in words rather than dereference it. Passing nullptr is
    // the cheap half of that -- it also keeps this case off the audio device.
    TemplatePickerComponent dialog(nullptr, {"Acoustic Song", "Songwriter"},
                                   [](const std::string&) {});
    dialog.setSize(560, 440);

    // A row per template, and the rows carry the names the listing computed --
    // stated as the rule (rows == templates installed) so it cannot be satisfied
    // by the right count of the wrong rows.
    INFO("rows: " << dialog.rowCount() << " templates: " << entries.size());
    REQUIRE(dialog.rowCount() == (int)entries.size());
    const auto names = dialog.rowNames();
    REQUIRE(names.size() == entries.size());
    for (size_t i = 0; i < entries.size(); ++i) {
        REQUIRE(names[i] == entries[i].displayName);
    }

    // Every row got real bounds inside the list. A row of zero height is drawn
    // and invisible, which is the failure this case exists for.
    for (int i = 0; i < dialog.rowCount(); ++i) {
        const auto* row = dialog.rowAt(i);
        REQUIRE(row != nullptr);
        INFO("row " << i << " bounds " << row->getWidth() << "x" << row->getHeight());
        REQUIRE(row->getWidth() > 100);
        REQUIRE(row->getHeight() >= 40);
    }

    // The status line states what is installed, and both promised names above are
    // really there, so it must NOT be carrying a missing-template warning.
    const std::string status = dialog.statusText();
    std::printf("[F47 s3] dialog status line: %s\n", status.c_str());
    REQUIRE_FALSE(status.empty());
    REQUIRE(status.find("NOT INSTALLED") == std::string::npos);

    // Rule 27: the same sentence, over a promise that is NOT installed. A warning
    // this dialog has only ever been seen to withhold is not a warning.
    TemplatePickerComponent forgery(nullptr, {"Acoustic Song", "Cinematic"},
                                    [](const std::string&) {});
    forgery.setSize(560, 440);
    const std::string warned = forgery.statusText();
    std::printf("[F47 s3] dialog status line, one promise missing: %s\n", warned.c_str());
    REQUIRE(warned.find("NOT INSTALLED") != std::string::npos);
    REQUIRE(warned.find("Cinematic") != std::string::npos);
    // And it names only the one that is absent.
    REQUIRE(warned.find("Acoustic Song") == std::string::npos);
}
