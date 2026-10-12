/*
 * test_r21_sitting3_smaller_doors.cpp
 * ==============================================================================
 * R21 Sitting 3 proof — "Smaller doors, closed."
 *
 * Two kinds of assertion, both with their expected value taken from the spec:
 *
 *   1. A SOURCE CHECK. Three shapes must not appear in src/ at all: an empty
 *      catch-all, a raw `new juce::DynamicObject` that nothing owns, and
 *      `containsIgnoreCase` inside PathUtils.cpp. The expected count is zero, and
 *      zero comes from the requirement, not from counting what is there today.
 *   2. A BEHAVIOUR CHECK. The launch guard must reject a sibling directory whose
 *      name merely begins with the allowed one, and the IPC token must not land
 *      in a project folder called "Contest Song".
 *
 * Rule 27-A: revert the component comparison in isPathAllowedToLaunch and the
 * launch assertions go red; revert the flag in resolveIpcDir and the token
 * assertion goes red; put either shape back in src/ and the source check goes red.
 * ==============================================================================
 */

#include <catch2/catch_test_macros.hpp>

#include "agent/ServiceRegistry.h"
#include "common/AppPaths.h"
#include "state/PathUtils.h"
#include "state/StateModels.h"

#include <string>
#include <vector>

using namespace MusiqueBox;

namespace {

/** The repository's src/ directory, found from the working directory or the binary. */
juce::File sourceRoot() {
    juce::File candidate = juce::File::getCurrentWorkingDirectory().getChildFile("src");
    if (candidate.isDirectory()) return candidate;
    return juce::File::getSpecialLocation(juce::File::currentExecutableFile)
        .getParentDirectory().getParentDirectory().getParentDirectory().getChildFile("src");
}

struct Occurrence {
    std::string file;
    int line;
    std::string text;
};

/** Every line in src/ containing `needle`, with its file and line number. */
std::vector<Occurrence> findInSources(const juce::String& needle, const juce::String& fileFilter = "*.cpp;*.h") {
    std::vector<Occurrence> found;
    juce::File root = sourceRoot();
    if (!root.isDirectory()) return found;

    for (const auto& file : root.findChildFiles(juce::File::findFiles, true, fileFilter)) {
        juce::StringArray lines;
        lines.addLines(file.loadFileAsString());
        for (int i = 0; i < lines.size(); ++i) {
            if (lines[i].contains(needle)) {
                found.push_back({ file.getFileName().toStdString(), i + 1, lines[i].trim().toStdString() });
            }
        }
    }
    return found;
}

} // namespace

TEST_CASE("R21 s3: no exception is swallowed in silence", "[r21][r21_sitting3][security]") {
    REQUIRE(sourceRoot().isDirectory());

    // An empty catch-all: the guarded call failed, and nobody was told.
    auto empties = findInSources("catch (...) {}");
    for (const auto& hit : empties) {
        INFO("empty catch-all at " << hit.file << ":" << hit.line << "  " << hit.text);
        REQUIRE(false);
    }
    REQUIRE(empties.empty());
}

TEST_CASE("R21 s3: no juce::DynamicObject is allocated without an owner", "[r21][r21_sitting3][security]") {
    // The shape that leaks is an allocation parked in a RAW LOCAL:
    //     auto obj = new juce::DynamicObject();      // nothing owns this yet
    // Handing the pointer straight to a juce::var is safe, because var is
    // reference-counted and takes ownership on the spot. The app-wide audit's
    // automated rewrite required a `*` in the declaration, which is why three
    // `auto obj = new ...` lines in PitchAnalyzer.cpp survived it.
    auto raws = findInSources("new juce::DynamicObject");
    int rawLocals = 0;
    for (const auto& hit : raws) {
        const bool isLocalDeclaration =
            hit.text.find("auto ") != std::string::npos
            || hit.text.find("auto* ") != std::string::npos
            || hit.text.find("juce::DynamicObject* ") != std::string::npos;
        if (!isLocalDeclaration) continue;
        if (hit.text.find("DynamicObject::Ptr") != std::string::npos) continue;
        INFO("unowned allocation at " << hit.file << ":" << hit.line << "  " << hit.text);
        ++rawLocals;
    }
    REQUIRE(rawLocals == 0);
    // If this ever reads zero the search stopped working, not the codebase.
    REQUIRE(raws.size() > 10);
}

TEST_CASE("R21 s3: PathUtils decides nothing by searching a path for a word", "[r21][r21_sitting3][security]") {
    juce::File pathUtils = sourceRoot().getChildFile("state").getChildFile("PathUtils.cpp");
    REQUIRE(pathUtils.existsAsFile());
    juce::String source = pathUtils.loadFileAsString();
    // "Contest Song", "Greatest Hits" and "Attempt 3" all contain "test", "tes" and
    // "temp" respectively. A substring is not a decision.
    REQUIRE_FALSE(source.contains("containsIgnoreCase"));
}

TEST_CASE("R21 s3: the launch guard compares directories, not the first N characters", "[r21][r21_sitting3][security]") {
    // A hypothetical install directory under the temp folder; the guard compares
    // components, so nothing has to exist and nothing is machine-specific.
    const juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory);
    const juce::File installDir = tempDir.getChildFile("Tocco");

    SECTION("a sibling directory whose name begins with the allowed one is refused") {
        REQUIRE_FALSE(ServiceRegistry::isPathAllowedToLaunch(
            tempDir.getChildFile("Tocco-evil").getChildFile("python.exe"), installDir));
    }

    SECTION("a program inside the allowed directory is permitted") {
        REQUIRE(ServiceRegistry::isPathAllowedToLaunch(
            installDir.getChildFile("guest").getChildFile("stub_guest.py"), installDir));
    }

    SECTION("an unrelated path is refused") {
        REQUIRE_FALSE(ServiceRegistry::isPathAllowedToLaunch(
            tempDir.getChildFile("cmd.exe"), installDir));
    }

    SECTION("an empty path is refused rather than accidentally allowed") {
        REQUIRE_FALSE(ServiceRegistry::isPathAllowedToLaunch(juce::File(), installDir));
    }
}

TEST_CASE("R21 s3: the session token does not follow a song called Contest Song", "[r21][r21_sitting3][security]") {
    // The flag is not set here, which is the state every real run of Tocco is in.
    REQUIRE_FALSE(ipcDirIsProjectLocal());

    juce::File songFolder = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
                                .getChildFile("Contest Song");
    ProjectState project;
    project.sandboxProjectRoot = songFolder.getFullPathName().toStdString();
    project.projectFilePath = songFolder.getChildFile("Contest Song.tocco").getFullPathName().toStdString();

    juce::File ipcDir = resolveIpcDir(project);
    INFO("resolveIpcDir returned " << ipcDir.getFullPathName());

    // The requirement: the token that authenticates the whole tool surface lives in
    // the per-user application data directory, not in the song's folder — which may
    // be inside Dropbox or OneDrive.
    REQUIRE_FALSE(ipcDir.isAChildOf(songFolder));
    REQUIRE(ipcDir != songFolder);
    REQUIRE(ipcDir.isAChildOf(toccoApplicationDataDirectory()));
}
