/*
 * test_r25s3_rt_callgraph_gate.cpp
 * =============================================================================
 * R25 sitting 3 rule 5 — the source check, and the forgeries it must refuse.
 *
 * WHY A SOURCE CHECK AT ALL. The Real-Time Tripwire reports a violation while it
 * is RUNNING, so it sees only what a test drives, and it sees only the lock types
 * that opted into its seam -- the two raw `juce::ScopedLock`s the reference track
 * took on every block were invisible to it, and sitting 2's data race would have
 * been invisible to any runtime instrument. This check reads the source instead:
 * it walks the static call graph out of `AudioEngine::processBlock` and refuses a
 * forbidden construct anywhere it can reach.
 *
 * WHERE THE EXPECTED VALUES COME FROM. Rule 5's own list of forbidden
 * constructs -- ScopedLock, ScopedLockType, std::lock_guard, std::string
 * construction, new, make_unique, a juce::File operation -- and Rule 27: a gate
 * this project has only ever seen say yes is not evidence.
 *
 * Each fixture is a real file under tests/fixtures/rt_callgraph/, read by the
 * real check through its real code path. None of them is ever compiled.
 * =============================================================================
 */

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdio>
#include <string>

namespace {

struct GateResult {
    int exitCode = -1;
    std::string output;

    bool accepted() const { return exitCode == 0; }
    bool refused() const { return exitCode != 0; }
    bool says(const std::string& fragment) const { return output.find(fragment) != std::string::npos; }
};

/** Runs a gate command from the repository root and captures its exit code and
    everything it printed, so a test can assert WHICH construct was refused, and
    where -- not merely that something was. */
GateResult runGate(const std::string& command)
{
    GateResult result;
    const std::string redirected = command + " 2>&1";

#if defined(_WIN32)
    FILE* pipe = _popen(redirected.c_str(), "r");
#else
    FILE* pipe = popen(redirected.c_str(), "r");
#endif
    if (pipe == nullptr)
        return result;

    std::array<char, 512> buffer{};
    while (std::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr)
        result.output += buffer.data();

#if defined(_WIN32)
    result.exitCode = _pclose(pipe);
#else
    result.exitCode = pclose(pipe);
#endif
    return result;
}

const char* kCheck = "python tools/check_rt_callgraph.py";
const char* kFixtures = "tests/fixtures/rt_callgraph";

} // namespace

TEST_CASE("R25 s3: the source check refuses a lock the audio thread can reach",
          "[r25][r25_sitting3][gates]")
{
    // THE FORGERY. A std::lock_guard two calls deep from a processBlock. This is
    // the defect rule 5 exists to refuse.
    const GateResult result = runGate(std::string(kCheck)
                                      + " --source " + kFixtures + "/forge_lock_guard.cpp"
                                      + " --root FixtureEngine::processBlock --no-allowlist");

    INFO(result.output);
    CHECK(result.refused());
    CHECK(result.says("forge_lock_guard.cpp:20"));   // the file AND the line
    CHECK(result.says("lock"));                      // the class of violation
    CHECK(result.says("mixOneTrack"));               // the function it sits in
    // And the chain, so the reachability claim can be checked rather than believed.
    CHECK(result.says("FixtureEngine::processBlock -> renderTracks -> mixOneTrack"));
}

TEST_CASE("R25 s3: the source check consults its allowlist rather than being blind",
          "[r25][r25_sitting3][gates]")
{
    // The same forgery, with an allowlist entry that carries a reason. It must
    // pass -- otherwise the allowlist is decoration -- and the ONLY difference
    // from the case above is the allowlist.
    const GateResult result = runGate(std::string(kCheck)
                                      + " --source " + kFixtures + "/forge_lock_guard.cpp"
                                      + " --root FixtureEngine::processBlock"
                                      + " --allowlist " + kFixtures + "/allowlist_with_reason.txt");

    INFO(result.output);
    CHECK(result.accepted());
    CHECK(result.says("1 allowed by review"));
}

TEST_CASE("R25 s3: an allowlist entry with no reason is itself refused",
          "[r25][r25_sitting3][gates]")
{
    // An allowlist of bare names is indistinguishable from deleting the check.
    const GateResult result = runGate(std::string(kCheck)
                                      + " --source " + kFixtures + "/forge_lock_guard.cpp"
                                      + " --root FixtureEngine::processBlock"
                                      + " --allowlist " + kFixtures + "/allowlist_without_reason.txt");

    INFO(result.output);
    CHECK(result.refused());
    CHECK(result.says("malformed allowlist entry"));
}

TEST_CASE("R25 s3: a lock nothing on the audio path reaches is accepted",
          "[r25][r25_sitting3][gates]")
{
    // The green fixture beside the red ones. A check that refuses every mutex in
    // the engine would be refused by the engine within a day; this proves the
    // walk is a call graph and not a grep.
    const GateResult result = runGate(std::string(kCheck)
                                      + " --source " + kFixtures + "/forge_unreachable_lock.cpp"
                                      + " --root FixtureEngine::processBlock --no-allowlist");

    INFO(result.output);
    CHECK(result.accepted());
    CHECK(result.says("0 forbidden construct(s) found"));
}

TEST_CASE("R25 s3: a root that does not exist is an error, not a clean report",
          "[r25][r25_sitting3][gates]")
{
    // The failure this project has been bitten by twice: a gate whose identity
    // never matched anything, reporting green over an empty sample. Finding no
    // root must be loud.
    const GateResult result = runGate(std::string(kCheck)
                                      + " --source " + kFixtures + "/forge_lock_guard.cpp"
                                      + " --root NoSuchClass::processBlock --no-allowlist");

    INFO(result.output);
    CHECK(result.refused());
    CHECK(result.says("none of the roots were found"));
}

TEST_CASE("R25 s3: the engine as it ships passes its own real-time source check",
          "[r25][r25_sitting3][gates]")
{
    // The gate itself, over the real tree, with the real allowlist. Sitting 3
    // brought it from eighteen unallowed constructs to none.
    const GateResult result = runGate(kCheck);

    INFO(result.output);
    CHECK(result.accepted());
    CHECK(result.says("reachable from AudioEngine::processBlock"));
}
