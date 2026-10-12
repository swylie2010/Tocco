/*
 * test_f31c_sitting3_names.cpp
 * =============================================================================
 * F31c sitting 3 -- is the name on the loop true?
 *
 * `Pop_Piano_90BPM_F.wav` says it is 90 BPM and in F. Nothing checked either
 * claim: the tempo and key in loops_index.json were written by the same generator
 * that wrote the audio, so the two agreed because they came out of one sentence,
 * not because anybody measured anything.
 *
 * WHERE THE EXPECTED VALUES COME FROM. The name. The spec is explicit -- "the
 * expected value for each file is the value in its name, that is the requirement"
 * -- and the tolerance, the octave rule and the key rule were written down in
 * docs/superpowers/specs/notes/2026-09-02-f31c-sitting3-notes.md SS0 BEFORE the
 * pack was measured, so they could not be chosen afterwards to make it pass.
 *
 * RULE 27. Five red fixtures and a green one under tests/fixtures/loop_names/,
 * every one a real folder holding real shipped audio under a lying name, read by
 * the real checker through its real command line, one assertion per fixture, and
 * every refusal asserted to carry BOTH numbers -- "declared 70 BPM, measured 120
 * BPM" -- because a refusal that names only one of them cannot be argued with.
 * =============================================================================
 */

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdio>
#include <string>

#include <juce_core/juce_core.h>

#include <engine/AssetInspector.h>

using namespace MusiqueBox;

namespace {

juce::File repoRoot()
{
    juce::File dir = juce::File::getCurrentWorkingDirectory();
    for (int hop = 0; hop < 5 && dir.exists(); ++hop) {
        if (dir.getChildFile("assets").getChildFile("loops").isDirectory())
            return dir;
        dir = dir.getParentDirectory();
    }
    return juce::File::getCurrentWorkingDirectory();
}

struct ShellResult {
    int exitCode = -1;
    std::string output;
    bool says(const std::string& fragment) const { return output.find(fragment) != std::string::npos; }
};

ShellResult run(const std::string& command)
{
    ShellResult result;
    const std::string redirected = command + " 2>&1";
#if defined(_WIN32)
    FILE* pipe = _popen(redirected.c_str(), "r");
#else
    FILE* pipe = popen(redirected.c_str(), "r");
#endif
    if (pipe == nullptr)
        return result;
    std::array<char, 2048> buffer{};
    while (std::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr)
        result.output += buffer.data();
#if defined(_WIN32)
    result.exitCode = _pclose(pipe);
#else
    result.exitCode = pclose(pipe);
#endif
    return result;
}

ShellResult checkNames(const juce::String& fixture)
{
    return run(("python tools/check_loop_names.py --loops tests/fixtures/loop_names/" + fixture)
                   .toStdString());
}

} // namespace

TEST_CASE("F31c s3: a pack whose names match its audio is accepted, and says what it skipped",
          "[f31c][f31c_sitting3][gates]")
{
    const ShellResult result = checkNames("green");
    INFO(result.output);
    CHECK(result.exitCode == 0);
    CHECK(result.says("SUCCESS"));
    // The percussion skip is exercised by a pack that PASSES, not only by one that
    // fails, and the acceptance says how many it did not key-check rather than
    // leaving a silent omission to be read as a clean bill of health.
    CHECK(result.says("declare no key (percussion) and were not key-checked"));
}

TEST_CASE("F31c s3: a loop named at the wrong tempo is refused, with both numbers",
          "[f31c][f31c_sitting3][gates]")
{
    // The audio is Pop_Bass_120BPM_Fsm.wav, unaltered, declared at 70. The spec's
    // own wording for the refusal is "declared 90 BPM, measured 72.4 BPM".
    const ShellResult result = checkNames("forge_wrong_tempo");
    INFO(result.output);
    CHECK(result.exitCode != 0);
    CHECK(result.says("Pop_Bass_120BPM_Fsm.wav"));
    CHECK(result.says("declared 70 BPM, measured 120 BPM"));
}

TEST_CASE("F31c s3: the octave rule accepts twice and half, and refuses anything else",
          "[f31c][f31c_sitting3][gates]")
{
    // 120 declared as 80 is a 3:2 relation, not an octave. It is refused, and the
    // refusal lists every value that WAS tried, so the reader can see the rule
    // rather than guess at it.
    const ShellResult result = checkNames("forge_dotted_not_octave");
    INFO(result.output);
    CHECK(result.exitCode != 0);
    CHECK(result.says("declared 80 BPM, measured 120 BPM"));
    CHECK(result.says("within 4% of none of 80, 160, 40"));
}

TEST_CASE("F31c s3: a loop named in the wrong key is refused, with both keys",
          "[f31c][f31c_sitting3][gates]")
{
    // D# is neither F# nor its relative, so neither the rule nor its stated
    // ambiguity covers it.
    const ShellResult result = checkNames("forge_wrong_key");
    INFO(result.output);
    CHECK(result.exitCode != 0);
    CHECK(result.says("Pop_Bass_120BPM_Fsm.wav"));
    CHECK(result.says("declared key D#, measured F# minor"));
}

TEST_CASE("F31c s3: a file that cannot be read is refused, not reported as 120 BPM",
          "[f31c][f31c_sitting3][gates]")
{
    // measure.load_audio_data hands back two seconds of silence for anything it
    // cannot open, and estimate_tempo returns 120.0 for silence. A checker that
    // trusted that pair would call every broken file a confident 120 BPM.
    const ShellResult result = checkNames("forge_unreadable");
    INFO(result.output);
    CHECK(result.exitCode != 0);
    CHECK(result.says("broken.wav: cannot be read as a WAV"));
    CHECK_FALSE(result.says("measured 120 BPM"));
}

TEST_CASE("F31c s3: percussion is skipped by the index flag, not by its filename",
          "[f31c][f31c_sitting3][gates]")
{
    // The same drum loop that passes in the green fixture by declaring `key: null`
    // is checked like anything else the moment its row fills the key in. If the
    // skip were driven by "Drums" in the filename, this would pass and the flag
    // would mean nothing.
    const ShellResult result = checkNames("forge_percussion_declares_key");
    INFO(result.output);
    CHECK(result.exitCode != 0);
    CHECK(result.says("Pop_Drums_100BPM_F.wav"));
    CHECK(result.says("declared key C, measured"));
}

TEST_CASE("F31c s3: the whole shipped pack is measured, and every refusal carries its evidence",
          "[f31c][f31c_sitting3][gates]")
{
    const ShellResult result = run("python tools/check_loop_names.py");
    INFO(result.output);
    REQUIRE_FALSE(result.output.empty());

    // The pack is measured, not sampled: 128 files, every one opened.
    const bool refused = result.exitCode != 0;
    CHECK((refused ? result.says("do not match their names") : result.says("128 loop(s) measured")));

    // The property, not a census: every refusal names a file and then either both
    // values or an explicit statement that no value was measured. A count would
    // fail the day the pack is repaired and the next session would edit the number.
    juce::StringArray lines;
    lines.addLines(juce::String(result.output));
    int refusals = 0;
    for (const juce::String& line : lines) {
        if (!line.trim().startsWith("- "))
            continue;
        ++refusals;
        INFO(line);
        CHECK(line.contains(".wav"));
        const bool carriesBoth = line.contains("measured") || line.contains("cannot be read");
        CHECK(carriesBoth);
    }
    // Unconditional, in both directions: a run that refused has to have itemised
    // what it refused, and a run that accepted has to have itemised nothing. An
    // `if (refused)` around this would let a refusal with no lines under it pass.
    CHECK((refusals > 0) == refused);
}

TEST_CASE("F31c s3: the tempo in every filename is the tempo the index declares",
          "[f31c][f31c_sitting3]")
{
    // Rule 25, from the requirement rather than the implementation: before either
    // can be checked against the audio, the two claims a loop makes about itself
    // have to agree with each other. AssetInspector::bpmFromFilename is the
    // production reader of a filename's tempo -- the same one the project audit
    // uses to decide whether a file contradicts its name.
    const juce::File index = repoRoot().getChildFile("assets/loops/loops_index.json");
    REQUIRE(index.existsAsFile());

    const juce::var parsed = juce::JSON::parse(index);
    auto* rows = parsed["loops"].getArray();
    REQUIRE(rows != nullptr);
    REQUIRE(rows->size() >= 128);

    for (const juce::var& row : *rows) {
        const juce::String name = row["filename"].toString();
        const double declared = static_cast<double>(row["bpm"]);
        const double fromName = AssetInspector::bpmFromFilename(name.toStdString());
        INFO(name << ": index says " << declared << ", the filename says " << fromName);
        CHECK(fromName == declared);
    }
}
