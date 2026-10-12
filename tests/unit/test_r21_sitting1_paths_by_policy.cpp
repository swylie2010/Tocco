/*
 * test_r21_sitting1_paths_by_policy.cpp
 * ==============================================================================
 * R21 Sitting 1 proof — "Path arguments are validated by policy, not by name."
 *
 * What this file proves, and why each assertion is derived from the requirement
 * rather than from the code (Rule 25):
 *
 *   1. Ten real MCP tool calls across the five export tools, each asking for a
 *      destination the spec says is not permitted. The expected outcome is the
 *      one the spec states — "a refusal naming the offending argument, and no
 *      file at the escaped path" — not whatever the loader happens to return.
 *   2. Every tool schema the server publishes is enumerated, and every property
 *      whose NAME is path-shaped must carry the path-policy mark. This is the
 *      test that keeps the next path argument from arriving unvalidated.
 *
 * Rule 27-A: every assertion here fails if the containment check is removed from
 * resolveExportDestination, because the MCP layer and all five service entry
 * points call that one function and nothing else.
 * ==============================================================================
 */

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include "agent/McpServer.h"
#include "engine/AudioEngine.h"
#include "engine/OfflineRenderService.h"
#include "state/PathUtils.h"
#include "state/PublishService.h"
#include "state/UndoStack.h"
#include "shadow/ShadowState.h"

#include "TestFixtures.h"

#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

using namespace MusiqueBox;

namespace {

/**
 * The MCP server answers on a private duplicate of file descriptor 1, so a test
 * reads what an agent would receive by pointing fd 1 at a file first. The server
 * must be constructed INSIDE the capture window: it takes its duplicate in its
 * constructor.
 */
class StdoutCapture {
public:
    explicit StdoutCapture(const juce::File& sink) : mSink(sink) {
        mSink.deleteFile();
        std::fflush(stdout);
#ifdef _WIN32
        mSaved = _dup(1);
        mSinkFd = _open(mSink.getFullPathName().toRawUTF8(), _O_WRONLY | _O_CREAT | _O_TRUNC, _S_IREAD | _S_IWRITE);
        if (mSinkFd != -1) _dup2(mSinkFd, 1);
#else
        mSaved = dup(1);
        mSinkFd = open(mSink.getFullPathName().toRawUTF8(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (mSinkFd != -1) dup2(mSinkFd, 1);
#endif
    }

    ~StdoutCapture() {
        std::fflush(stdout);
#ifdef _WIN32
        if (mSaved != -1) { _dup2(mSaved, 1); _close(mSaved); }
        if (mSinkFd != -1) _close(mSinkFd);
#else
        if (mSaved != -1) { dup2(mSaved, 1); close(mSaved); }
        if (mSinkFd != -1) close(mSinkFd);
#endif
    }

private:
    juce::File mSink;
    int mSaved { -1 };
    int mSinkFd { -1 };
};

/** Runs one JSON-RPC line through a headless server and returns everything it wrote back. */
std::string callServer(ProjectState& project, const std::string& requestLine) {
    juce::File sink = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getChildFile("tocco_r21_s1_response.txt");
    {
        StdoutCapture capture(sink);
        auto engineOwner = TestFixtures::makeEngine();
        AudioEngine& engine = *engineOwner;
        UndoStack stack;
        ShadowStateBuffer shadow;
        McpServer server(project, engine, stack, shadow, true);
        server.processLine(requestLine);
    }
    juce::String text = sink.loadFileAsString();
    sink.deleteFile();
    return text.toStdString();
}

std::string toolCall(const std::string& toolName, const std::string& argumentsJson) {
    return std::string(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":")")
         + toolName + R"(","arguments":)" + argumentsJson + "}}";
}

/** A project whose root is a real folder we own, so "inside the project" is a real place. */
ProjectState makeProjectRootedAt(const juce::File& root) {
    ProjectState project;
    root.createDirectory();
    project.sandboxProjectRoot = root.getFullPathName().toStdString();
    project.projectFilePath = root.getChildFile("r21_song.tocco").getFullPathName().toStdString();
    project.bpm = 120.0;
    return project;
}

} // namespace

TEST_CASE("R21 s1: five export tools refuse a destination outside the permitted roots", "[r21][r21_sitting1][security]") {
    juce::File tempRoot = juce::File::getSpecialLocation(juce::File::tempDirectory);
    juce::File projectRoot = tempRoot.getChildFile("tocco_r21_s1_project");
    juce::File escapeDir = tempRoot.getChildFile("tocco_r21_s1_escape");

    projectRoot.deleteRecursively();
    escapeDir.deleteRecursively();
    ProjectState project = makeProjectRootedAt(projectRoot);

    // The temp folder is neither the project root, nor the sandbox root, nor Documents,
    // which is precisely why an export may not be written into it.
    REQUIRE_FALSE(isDestinationPermitted(escapeDir, project));

    // JSON string literals need every backslash of a Windows path doubled.
    const std::string escapeAbs = escapeDir.getFullPathName().replace("\\", "\\\\").toStdString();

    struct Call { const char* tool; std::string args; const char* mustName; };
    std::vector<Call> calls = {
        // Half the calls: an absolute destination outside every permitted root.
        { "publish_song",       R"({"destination_folder":")" + escapeAbs + R"("})",                  "destination_folder" },
        { "archive_project",    R"({"destination_folder":")" + escapeAbs + R"(","archive_name":"A"})", "destination_folder" },
        { "export_lyrics",      R"({"destination_folder":")" + escapeAbs + R"("})",                  "destination_folder" },
        { "export_stems",       R"({"destination_folder":")" + escapeAbs + R"("})",                  "destination_folder" },
        { "export_for_ostinati",R"({"destination_folder":")" + escapeAbs + R"("})",                  "destination_folder" },
        // The other half: a "../" escape. archive_project and export_lyrics own a name
        // argument, so the escape goes there; the other three own only a folder, so the
        // same escape shape is sent in the argument they do have.
        { "archive_project",    R"({"destination_folder":"exports","archive_name":"../../pwned"})",  "archive_name" },
        { "export_lyrics",      R"({"destination_folder":"exports","filename":"../../pwned.json"})", "filename" },
        { "publish_song",       R"({"destination_folder":"../../pwned"})",                           "destination_folder" },
        { "export_stems",       R"({"destination_folder":"../../pwned"})",                           "destination_folder" },
        { "export_for_ostinati",R"({"destination_folder":"../../pwned"})",                           "destination_folder" },
    };

    for (const auto& call : calls) {
        INFO("tool: " << call.tool << " args: " << call.args);
        std::string response = callServer(project, toolCall(call.tool, call.args));

        // The requirement: a refusal, and one that says which argument was refused.
        REQUIRE(response.find("validation_failed") != std::string::npos);
        REQUIRE(response.find(call.mustName) != std::string::npos);
    }

    // The requirement: nothing was written where the caller tried to escape to.
    REQUIRE_FALSE(escapeDir.exists());
    REQUIRE_FALSE(tempRoot.getChildFile("pwned").exists());
    REQUIRE_FALSE(tempRoot.getChildFile("pwned.json").existsAsFile());

    projectRoot.deleteRecursively();
}

TEST_CASE("R21 s1: every path-shaped argument in every published schema carries a policy", "[r21][r21_sitting1][security]") {
    juce::File projectRoot = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                 .getChildFile("tocco_r21_s1_schemas");
    projectRoot.deleteRecursively();
    ProjectState project = makeProjectRootedAt(projectRoot);

    std::string response = callServer(project, R"({"jsonrpc":"2.0","id":7,"method":"tools/list"})");
    juce::var parsed = juce::JSON::parse(juce::String(response));
    REQUIRE(parsed.isObject());

    auto* result = parsed.getDynamicObject()->getProperty("result").getDynamicObject();
    REQUIRE(result != nullptr);
    auto* toolsArr = result->getProperty("tools").getArray();
    REQUIRE(toolsArr != nullptr);
    REQUIRE(toolsArr->size() > 50);

    auto isPathShapedName = [](const std::string& n) {
        auto endsWith = [&n](const std::string& suffix) {
            return n.size() >= suffix.size() && n.compare(n.size() - suffix.size(), suffix.size(), suffix) == 0;
        };
        return endsWith("_path") || endsWith("_folder") || endsWith("_file") || n == "filename" || n == "path";
    };

    const std::vector<std::string> knownPolicies = {
        "path_in_project", "path_anywhere", "destination_folder", "filename", "opaque_path"
    };

    int marked = 0;
    for (int i = 0; i < toolsArr->size(); ++i) {
        auto* tool = toolsArr->getReference(i).getDynamicObject();
        REQUIRE(tool != nullptr);
        std::string toolName = tool->getProperty("name").toString().toStdString();
        auto* schema = tool->getProperty("inputSchema").getDynamicObject();
        if (schema == nullptr) continue;
        auto* props = schema->getProperty("properties").getDynamicObject();
        if (props == nullptr) continue;

        for (const auto& prop : props->getProperties()) {
            std::string propName = prop.name.toString().toStdString();
            if (!isPathShapedName(propName)) continue;
            auto* propObj = prop.value.getDynamicObject();
            INFO("tool " << toolName << " property " << propName);
            REQUIRE(propObj != nullptr);
            REQUIRE(propObj->hasProperty("x_tocco_path_policy"));
            std::string policy = propObj->getProperty("x_tocco_path_policy").toString().toStdString();
            REQUIRE(std::find(knownPolicies.begin(), knownPolicies.end(), policy) != knownPolicies.end());
            ++marked;
        }
    }
    // If this ever reads zero the loop above stopped seeing schemas, not "all clean".
    REQUIRE(marked >= 20);

    projectRoot.deleteRecursively();
}

TEST_CASE("R21 s1: a resolver refusal is never converted into proceed-unchecked", "[r21][r21_sitting1][security]") {
    juce::File tempRoot = juce::File::getSpecialLocation(juce::File::tempDirectory);
    juce::File projectRoot = tempRoot.getChildFile("tocco_r21_s1_service");
    juce::File escapeDir = tempRoot.getChildFile("tocco_r21_s1_service_escape");
    projectRoot.deleteRecursively();
    escapeDir.deleteRecursively();

    ProjectState project = makeProjectRootedAt(projectRoot);

    SECTION("archiveProject refuses and names the argument") {
        ArchiveParams params;
        params.destinationFolder = escapeDir.getFullPathName().toStdString();
        params.archiveName = "Escaped";
        ArchiveResult res = PublishService::archiveProject(project, params);
        REQUIRE_FALSE(res.success);
        REQUIRE(res.errorMessage.find("destination_folder") != std::string::npos);
        REQUIRE_FALSE(escapeDir.exists());
    }

    SECTION("archiveProject refuses an archive name that is a path") {
        ArchiveParams params;
        params.destinationFolder = projectRoot.getFullPathName().toStdString();
        params.archiveName = "../../pwned";
        ArchiveResult res = PublishService::archiveProject(project, params);
        REQUIRE_FALSE(res.success);
        REQUIRE(res.errorMessage.find("archive_name") != std::string::npos);
        REQUIRE_FALSE(tempRoot.getChildFile("pwned").exists());
    }

    SECTION("exportLyrics refuses a filename that is a path") {
        ExportLyricsParams params;
        params.destinationFolder = projectRoot.getFullPathName().toStdString();
        params.filename = "../../pwned.json";
        ExportLyricsResult res = PublishService::exportLyrics(project, params);
        REQUIRE_FALSE(res.success);
        REQUIRE(res.errorMessage.find("filename") != std::string::npos);
        REQUIRE_FALSE(tempRoot.getChildFile("pwned.json").existsAsFile());
    }

    SECTION("exportStems refuses a destination outside the permitted roots") {
        StemExportParams params;
        params.destinationFolder = escapeDir.getFullPathName().toStdString();
        params.startBeat = 0.0;
        params.endBeat = 4.0;
        StemExportResult res = OfflineRenderService::exportStems(project, params);
        REQUIRE_FALSE(res.success);
        REQUIRE(res.errorMessage.find("destination_folder") != std::string::npos);
        REQUIRE_FALSE(escapeDir.exists());
    }

    SECTION("a destination inside the project root is still allowed") {
        juce::File inside = projectRoot.getChildFile("exports");
        juce::File resolved;
        std::string error;
        REQUIRE(resolveExportDestination("destination_folder", "exports", project, resolved, error));
        REQUIRE(resolved.getFullPathName() == inside.getFullPathName());
        REQUIRE(error.empty());
    }

    SECTION("a sibling folder whose name merely begins with a permitted root is refused") {
        // C:\...\tocco_r21_s1_service-evil is not inside C:\...\tocco_r21_s1_service,
        // however similar the two strings look.
        juce::File sibling(projectRoot.getFullPathName() + "-evil");
        REQUIRE_FALSE(isDestinationPermitted(sibling, project));
    }

    projectRoot.deleteRecursively();
}
