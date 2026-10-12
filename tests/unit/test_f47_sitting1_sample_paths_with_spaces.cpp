// F47 stage 1 -- an SFZ sample filename is allowed to contain spaces.
//
// COST (Rule 28): two cases, each constructing one AudioEngine through
// TestFixtures::makeEngine (heap, never the stack) and loading one SFZ. No audio is
// rendered, no MainComponent is built, nothing is fetched. Addition to the Release
// suite is under 2 s, so no justification is owed under the 5 s rule.
//
// WHY THIS FILE EXISTS
// --------------------
// extractSFZValue cut every opcode's value at the first space. For every opcode but
// one that is right. The `sample` opcode's value runs to the NEXT OPCODE, because
// sample filenames may contain spaces, and FreePats ships them:
//
//     <region> sample=Button Accordion HN B3.flac pitch_keycenter=47 lokey=0 hikey=49
//
// Tocco asked the disk for a file named "Button" and refused the instrument with
// "Sample file not resolved: Button". Nothing in the tree had a spaced sample name
// before F47, so the defect was unreachable until real content arrived -- which is
// why the content, not a test, is what found it.

#include <catch2/catch_test_macros.hpp>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>

#include <string>

#include "TestFixtures.h"
#include "engine/AudioEngine.h"

using namespace MusiqueBox;

namespace {

juce::File soundsDir() {
    juce::File root = juce::File::getCurrentWorkingDirectory();
    juce::File dir = root.getChildFile("assets").getChildFile("sounds");
    if (!dir.isDirectory()) {
        dir = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                  .getParentDirectory()
                  .getChildFile("assets")
                  .getChildFile("sounds");
    }
    return dir;
}

}  // namespace

// Rule 25 -- derived from the requirement, not the implementation. The promise is
// "the musician picks Accordion and the instrument loads". The premise is read from
// the shipped .sfz the way a person reading it would -- counting <region> lines and
// spaced sample names by eye -- and never from the parser under test, so inverting
// that parser cannot quietly bring this test along with it.
TEST_CASE("F47 s1: an instrument whose samples have spaces in their names loads every region",
          "[f47][sitting1]") {
    juce::File sfz = soundsDir().getChildFile("accordion")
                                .getChildFile("PRESET Button Accordion HN tuned.sfz");
    if (!sfz.existsAsFile()) {
        WARN("accordion instrument not installed; skipping");
        return;
    }

    juce::StringArray lines;
    sfz.readLines(lines);
    int regionsInFile = 0;
    int spacedSampleNames = 0;
    for (const auto& line : lines) {
        if (line.contains("<region>")) ++regionsInFile;
        int at = line.indexOf("sample=");
        if (at >= 0) {
            juce::String rest = line.substring(at + 7);
            // A spaced name is one where the text before ".flac" contains a space.
            int dot = rest.indexOf(".flac");
            if (dot > 0 && rest.substring(0, dot).containsChar(' ')) ++spacedSampleNames;
        }
    }

    // The premise of the whole test, asserted rather than assumed: this file really
    // does carry spaced sample names. Without it, a future pack rename would leave
    // the test green while it tested nothing at all.
    REQUIRE(regionsInFile > 0);
    REQUIRE(spacedSampleNames > 0);

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    std::string err;
    REQUIRE(engine.loadSFZFileForTrack(0, sfz.getFullPathName().toStdString(), &err));
    REQUIRE(err.empty());
}

// Rule 27's other half: widening the parse must not turn a genuinely missing sample
// into a silent success. The refusal is asserted BY NAME, and the name must be the
// whole spaced path rather than its first word -- a parser that still truncated
// would report "Ghost" and pass a test that only checked for failure.
TEST_CASE("F47 s1: a sample that is genuinely missing is still refused, by its full name",
          "[f47][sitting1]") {
    juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("tocco_f47_missing_sample");
    dir.deleteRecursively();
    REQUIRE(dir.createDirectory().wasOk());

    juce::File sfz = dir.getChildFile("Ghost Instrument.sfz");
    sfz.replaceWithText(
        "<group>\n"
        "<region> sample=Ghost Player Note C4.flac pitch_keycenter=60 lokey=0 hikey=127\n");

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);

    std::string err;
    REQUIRE_FALSE(engine.loadSFZFileForTrack(0, sfz.getFullPathName().toStdString(), &err));
    // Naming the whole path is what distinguishes the repaired parser from the old
    // one: the truncating version reported exactly "Sample file not resolved: Ghost",
    // so a test that only checked "it failed" would have passed against the defect.
    REQUIRE(err == "Sample file not resolved: Ghost Player Note C4.flac");

    dir.deleteRecursively();
}
