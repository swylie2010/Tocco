/*
 * R28 sitting 1 -- the test process owns every writable Tocco root.
 *
 * Cost (Rule 28): constructs two heap AudioEngines, opens only tiny files in
 * unique temporary folders, renders no audio, and performs no corpus scan.
 */
#include "TestFixtures.h"

#include <catch2/catch_test_macros.hpp>
#include <common/AppPaths.h>
#include <engine/AudioEngine.h>
#include <common/RealTimeTripwireReporter.h>
#include <state/PathUtils.h>
#include <state/SessionState.h>

#include <cstdlib>

using namespace MusiqueBox;

namespace {
class ScopedDataRoot {
public:
    explicit ScopedDataRoot(const juce::File& root) : mOld(toccoApplicationDataDirectory())
    {
#if JUCE_WINDOWS
        _putenv_s("TOCCO_APP_DATA_ROOT", root.getFullPathName().toRawUTF8());
#else
        setenv("TOCCO_APP_DATA_ROOT", root.getFullPathName().toRawUTF8(), 1);
#endif
    }

    ~ScopedDataRoot()
    {
#if JUCE_WINDOWS
        _putenv_s("TOCCO_APP_DATA_ROOT", mOld.getFullPathName().toRawUTF8());
#else
        setenv("TOCCO_APP_DATA_ROOT", mOld.getFullPathName().toRawUTF8(), 1);
#endif
    }

private:
    juce::File mOld;
};

juce::File uniqueRoot(const juce::String& name)
{
    return juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getNonexistentChildFile("tocco-r28-" + name, {}, false);
}
} // namespace

TEST_CASE("R28 s1: writable roots follow the injected test profile", "[r28][r28_sitting1]")
{
    ProjectState project;
    const auto root = toccoApplicationDataDirectory();
    REQUIRE(hasToccoApplicationDataOverride());
    REQUIRE(AudioEngine::getAppDataDirectory() == root);
    REQUIRE(getLastSessionFile().getParentDirectory() == root);
    REQUIRE(getProjectJobQueueFile(project).getParentDirectory() == root);
    REQUIRE(getProjectUndoHistoryFile(project).getParentDirectory() == root);
    REQUIRE(resolveIpcDir(project).getParentDirectory() == root);
    REQUIRE(resolveAudioDir(project).isAChildOf(root));
    REQUIRE(RealTimeTripwireReporter::logFile().isAChildOf(root));
}

TEST_CASE("R28 s1: quarantine from one root cannot poison a clean root", "[r28][r28_sitting1]")
{
    const auto firstRoot = uniqueRoot("quarantine-a");
    const auto secondRoot = uniqueRoot("quarantine-b");
    {
        ScopedDataRoot useFirst(firstRoot);
        auto engine = TestFixtures::makeEngine();
        engine->quarantinePlugin("r28_isolated_plugin");
        REQUIRE(engine->isPluginQuarantined("r28_isolated_plugin"));
    }
    {
        ScopedDataRoot useSecond(secondRoot);
        auto engine = TestFixtures::makeEngine();
        REQUIRE_FALSE(engine->isPluginQuarantined("r28_isolated_plugin"));
    }
}

TEST_CASE("R28 s1: unavailable data root is an environment refusal", "[r28][r28_sitting1]")
{
    const auto parent = uniqueRoot("unavailable");
    REQUIRE(parent.getParentDirectory().createDirectory());
    REQUIRE(parent.replaceWithText("this path is a file"));
    ScopedDataRoot useUnavailable(parent);
    std::string error;
    REQUIRE_FALSE(ensureToccoApplicationDataDirectory(error));
    REQUIRE(error.find("unavailable") != std::string::npos);
}
