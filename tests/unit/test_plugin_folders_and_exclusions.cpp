/*
 * Plugin folders the user adds, and plugins the user removes.
 *
 * Sowily asked for this after finding three GPLv3 plugin installers committed
 * into the repository: "plugins can come and go. They're just tools to help
 * the tool." Before this, a plugin could only COME, and only if it was
 * installed in a standard system location -- there was no way to point Tocco
 * at a folder, and no way to get rid of a plugin once it had been scanned.
 *
 * The two lists live in the engine rather than in PluginManagerDialog so they
 * can be proven without building JUCE's GUI stack -- the same reasoning that
 * put insertDisplayName outside InsertSlotListComponent.
 *
 * Cost (Rule 28): constructs one heap AudioEngine per case, writes only tiny
 * text files inside a unique temp folder, renders no audio, scans nothing.
 */
#include "TestFixtures.h"

#include <catch2/catch_test_macros.hpp>
#include <common/AppPaths.h>
#include <engine/AudioEngine.h>
#include <agent/McpServer.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <ui/PluginManagerDialog.h>

#include <cstdlib>

using namespace MusiqueBox;

namespace {

/** Redirect the writable app-data root for the duration of one test, so these
    cases never read or write Sowily's real plugin settings. Mirrors the helper
    in test_r28_sitting1_test_isolation.cpp. */
class ScopedDataRoot {
public:
    explicit ScopedDataRoot(const juce::File& root) : mOld(toccoApplicationDataDirectory()) {
        root.createDirectory();
#if JUCE_WINDOWS
        _putenv_s("TOCCO_APP_DATA_ROOT", root.getFullPathName().toRawUTF8());
#else
        setenv("TOCCO_APP_DATA_ROOT", root.getFullPathName().toRawUTF8(), 1);
#endif
    }
    ~ScopedDataRoot() {
#if JUCE_WINDOWS
        _putenv_s("TOCCO_APP_DATA_ROOT", mOld.getFullPathName().toRawUTF8());
#else
        setenv("TOCCO_APP_DATA_ROOT", mOld.getFullPathName().toRawUTF8(), 1);
#endif
    }
private:
    juce::File mOld;
};

juce::File uniqueRoot(const juce::String& name) {
    return juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getNonexistentChildFile("tocco-plugfolders-" + name, {}, false);
}

bool listContains(const std::vector<std::string>& list, const juce::File& f) {
    for (const auto& e : list)
        if (juce::File{juce::String(e)} == f) return true;
    return false;
}

} // namespace

TEST_CASE("A user-added plugin folder is stored and survives a reload", "[plugins][folders]") {
    juce::File root = uniqueRoot("add");
    ScopedDataRoot guard(root);
    auto engine = TestFixtures::makeEngine();

    juce::File pluginDir = root.getChildFile("MyPlugins");
    REQUIRE(pluginDir.createDirectory());

    std::string err = "untouched";
    REQUIRE(engine->addPluginSearchFolder(pluginDir.getFullPathName().toStdString(), err));
    REQUIRE(err.empty()); // a success must not leave an error sentence behind

    REQUIRE(listContains(engine->getPluginSearchFolders(), pluginDir));

    // The list is on disk, not just in this engine: a second engine sees it.
    auto secondEngine = TestFixtures::makeEngine();
    REQUIRE(listContains(secondEngine->getPluginSearchFolders(), pluginDir));

    root.deleteRecursively();
}

TEST_CASE("Unusable plugin folders are refused with a reason", "[plugins][folders]") {
    juce::File root = uniqueRoot("reject");
    ScopedDataRoot guard(root);
    auto engine = TestFixtures::makeEngine();

    SECTION("nothing chosen") {
        std::string err;
        REQUIRE_FALSE(engine->addPluginSearchFolder("", err));
        REQUIRE_FALSE(err.empty());
    }

    SECTION("folder does not exist") {
        std::string err;
        juce::File missing = root.getChildFile("NotThere");
        REQUIRE_FALSE(engine->addPluginSearchFolder(missing.getFullPathName().toStdString(), err));
        REQUIRE(err.find("does not exist") != std::string::npos);
    }

    SECTION("a whole drive is refused rather than scanned") {
        // Scanning a drive root walks every file on the disk. The refusal has
        // to name the fix, not just say no.
        std::string err;
        juce::File driveRoot = juce::File::getSpecialLocation(juce::File::tempDirectory).getParentDirectory();
        while (driveRoot.getParentDirectory() != driveRoot) driveRoot = driveRoot.getParentDirectory();
        REQUIRE_FALSE(engine->addPluginSearchFolder(driveRoot.getFullPathName().toStdString(), err));
        REQUIRE(err.find("whole drive") != std::string::npos);
    }

    SECTION("a path carrying a line break cannot corrupt the list file") {
        // One entry per line is the storage format, so an embedded newline
        // would split one path into two and shift every entry after it.
        // Built from the temp root rather than a literal drive path so the
        // case is real on any machine (proof-file rule 3).
        std::string err;
        std::string smuggled = root.getChildFile("Real").getFullPathName().toStdString()
                             + "\n" + root.getChildFile("Smuggled").getFullPathName().toStdString();
        REQUIRE_FALSE(engine->addPluginSearchFolder(smuggled, err));
        REQUIRE(err.find("line break") != std::string::npos);
        REQUIRE(engine->getPluginSearchFolders().empty());
    }

    SECTION("the same folder twice") {
        juce::File dir = root.getChildFile("Once");
        REQUIRE(dir.createDirectory());
        std::string err;
        REQUIRE(engine->addPluginSearchFolder(dir.getFullPathName().toStdString(), err));
        REQUIRE_FALSE(engine->addPluginSearchFolder(dir.getFullPathName().toStdString(), err));
        REQUIRE(err.find("already") != std::string::npos);
        REQUIRE(engine->getPluginSearchFolders().size() == 1);
    }

    root.deleteRecursively();
}

TEST_CASE("A plugin folder can be removed again", "[plugins][folders]") {
    juce::File root = uniqueRoot("remove");
    ScopedDataRoot guard(root);
    auto engine = TestFixtures::makeEngine();

    juce::File a = root.getChildFile("A");
    juce::File b = root.getChildFile("B");
    REQUIRE(a.createDirectory());
    REQUIRE(b.createDirectory());

    std::string err;
    REQUIRE(engine->addPluginSearchFolder(a.getFullPathName().toStdString(), err));
    REQUIRE(engine->addPluginSearchFolder(b.getFullPathName().toStdString(), err));
    REQUIRE(engine->getPluginSearchFolders().size() == 2);

    REQUIRE(engine->removePluginSearchFolder(a.getFullPathName().toStdString()));
    REQUIRE_FALSE(listContains(engine->getPluginSearchFolders(), a));
    REQUIRE(listContains(engine->getPluginSearchFolders(), b));

    // Removing something that is not in the list reports false rather than
    // pretending it did something.
    REQUIRE_FALSE(engine->removePluginSearchFolder(a.getFullPathName().toStdString()));

    root.deleteRecursively();
}

TEST_CASE("An excluded plugin stays excluded across a rescan", "[plugins][exclusion]") {
    juce::File root = uniqueRoot("exclude");
    ScopedDataRoot guard(root);
    auto engine = TestFixtures::makeEngine();

    // An identifier, not a file that must exist -- but derived from the temp
    // root so it is a real path on whatever machine runs this (rule 3).
    const std::string victim = root.getChildFile("SomeSynth.vst3").getFullPathName().toStdString();
    REQUIRE_FALSE(engine->isPluginExcluded(victim));

    REQUIRE(engine->excludePlugin(victim));
    REQUIRE(engine->isPluginExcluded(victim));

    // Excluding twice is not an error the user caused, but it changed nothing.
    REQUIRE_FALSE(engine->excludePlugin(victim));

    // THE POINT OF THE FEATURE: this must be on disk, not only in memory. If
    // exclusion lived in KnownPluginList alone, the next "Scan All Plugins"
    // would bring the plugin straight back and Remove would look broken.
    auto secondEngine = TestFixtures::makeEngine();
    REQUIRE(secondEngine->isPluginExcluded(victim));

    REQUIRE(secondEngine->unexcludePlugin(victim));
    REQUIRE_FALSE(secondEngine->isPluginExcluded(victim));

    auto thirdEngine = TestFixtures::makeEngine();
    REQUIRE_FALSE(thirdEngine->isPluginExcluded(victim));

    root.deleteRecursively();
}

TEST_CASE("Exclusion and quarantine are different answers", "[plugins][exclusion]") {
    // Both keep a plugin out of a scan, but they mean opposite things: Tocco
    // decided (it crashed us) versus the user decided (I don't want it). If
    // they shared one list the UI could not tell the user which happened.
    juce::File root = uniqueRoot("distinct");
    ScopedDataRoot guard(root);
    auto engine = TestFixtures::makeEngine();

    const std::string excluded = root.getChildFile("Unwanted.vst3").getFullPathName().toStdString();
    REQUIRE(engine->excludePlugin(excluded));

    REQUIRE(engine->isPluginExcluded(excluded));
    REQUIRE_FALSE(engine->isPluginQuarantined(excluded));

    auto excludedList = engine->getExcludedPluginsList();
    REQUIRE(excludedList.size() == 1);
    REQUIRE(engine->getQuarantinedPluginsList().empty());

    root.deleteRecursively();
}

// ===========================================================================
// The other door.
// ===========================================================================
//
// Standing rule on this project: a capability gets its API and its MCP tool in
// the SAME milestone, never "MCP planned". If only the dialog could add a
// folder, an agent driving Tocco could not do the thing Sowily asked for.
//
// list_plugins is the one that was missing entirely: an agent could already
// trigger scan_plugins but had no way to see the result, so it could never
// name a plugin to load or to remove.
TEST_CASE("Plugin management is reachable over MCP, not only from the dialog", "[plugins][mcp]") {
    ProjectState project;
    auto engine = TestFixtures::makeEngine();
    UndoStack undo;
    ShadowStateBuffer shadow;
    McpServer server(project, *engine, undo, shadow, true);

    REQUIRE_FALSE(server.getToolDescription("list_plugins").empty());
    REQUIRE_FALSE(server.getToolDescription("add_plugin_folder").empty());
    REQUIRE_FALSE(server.getToolDescription("remove_plugin_folder").empty());
    REQUIRE_FALSE(server.getToolDescription("exclude_plugin").empty());
    REQUIRE_FALSE(server.getToolDescription("restore_plugin").empty());

    // exclude_plugin must not read as quarantine, or an agent reaches for the
    // wrong one. The published prose has to say whose decision it is.
    REQUIRE(server.getToolDescription("exclude_plugin").find("NOT quarantine") != std::string::npos);
}

// The commands are what both doors run, so their sentences are the contract.
// A refusal that does not say WHY leaves the dialog with nothing to show and
// an agent with nothing to act on.
TEST_CASE("Plugin commands explain themselves on success and on refusal", "[plugins][commands]") {
    juce::File root = uniqueRoot("messages");
    ScopedDataRoot guard(root);
    ProjectState project;
    auto engine = TestFixtures::makeEngine();

    juce::File dir = root.getChildFile("Good");
    REQUIRE(dir.createDirectory());

    AddPluginFolderCommand added(*engine, dir.getFullPathName().toStdString());
    REQUIRE(added.execute(project));
    REQUIRE(added.getResultMessage().find("Scan All Plugins") != std::string::npos);

    // Refused because it is already listed -- and it says so.
    AddPluginFolderCommand again(*engine, dir.getFullPathName().toStdString());
    REQUIRE_FALSE(again.execute(project));
    REQUIRE(again.getResultMessage().find("already") != std::string::npos);

    // Refused because the folder is not there -- a different sentence, so the
    // two failures cannot be confused for one another.
    AddPluginFolderCommand missing(*engine, root.getChildFile("Nope").getFullPathName().toStdString());
    REQUIRE_FALSE(missing.execute(project));
    REQUIRE(missing.getResultMessage().find("does not exist") != std::string::npos);

    // Removal tells the user the list will not change until a rescan, so an
    // unchanged list is not read as the button having done nothing.
    const std::string thing = root.getChildFile("Thing.vst3").getFullPathName().toStdString();
    ExcludePluginCommand removed(*engine, thing);
    REQUIRE(removed.execute(project));
    REQUIRE(removed.getResultMessage().find("will not come back") != std::string::npos);

    UnexcludePluginCommand restored(*engine, thing);
    REQUIRE(restored.execute(project));
    REQUIRE(restored.getResultMessage().find("Scan All Plugins") != std::string::npos);

    root.deleteRecursively();
}

// ===========================================================================
// The dialog itself renders.
// ===========================================================================
//
// Compiling is not rendering. This class was rewritten from a ComboBox into a
// viewport of real rows, and a UI class with no test is how "build green, app
// drew nothing" happens. This constructs the actual dialog, gives it a real
// size, and counts the rows it produced -- so a crash or an empty list on open
// fails here rather than in Sowily's hands.
TEST_CASE("The Plugin Manager builds a row per folder and per removed plugin", "[plugins][gui]") {
    juce::File root = uniqueRoot("dialog");
    ScopedDataRoot guard(root);

    ProjectState project;
    auto engine = TestFixtures::makeEngine();
    UndoStack undo;

    juce::File folderA = root.getChildFile("PackA");
    juce::File folderB = root.getChildFile("PackB");
    REQUIRE(folderA.createDirectory());
    REQUIRE(folderB.createDirectory());
    std::string err;
    REQUIRE(engine->addPluginSearchFolder(folderA.getFullPathName().toStdString(), err));
    REQUIRE(engine->addPluginSearchFolder(folderB.getFullPathName().toStdString(), err));
    REQUIRE(engine->excludePlugin(root.getChildFile("Gone.vst3").getFullPathName().toStdString()));

    PluginManagerDialog dialog(*engine, undo, project);
    dialog.setSize(680, 480);

    // Assert the RULE, not a census: one row per folder, per found plugin, and
    // per removed plugin. A literal count here said 3 and got 12 -- a test
    // build registers mock plugins, so the found band is not empty. Pinning
    // the number would have made this test a statement about the fixture
    // rather than about the dialog.
    const int expectedRows = static_cast<int>(engine->getPluginSearchFolders().size())
                           + engine->getKnownPluginList().getNumTypes()
                           + static_cast<int>(engine->getExcludedPluginsList().size());
    REQUIRE(dialog.rowCountForTest() == expectedRows);

    // ...and the bands this test set up really are represented in that total,
    // so the equality above cannot be satisfied by rows of the wrong kind.
    REQUIRE(engine->getPluginSearchFolders().size() == 2);
    REQUIRE(engine->getExcludedPluginsList().size() == 1);

    // The summary has to state all three counts, because a user who removed a
    // plugin and sees an unchanged "found" list needs to see WHY.
    std::string status = dialog.statusLineForTest().toStdString();
    REQUIRE(status.find("2 added folder(s)") != std::string::npos);
    REQUIRE(status.find("1 removed") != std::string::npos);

    // The button Sowily asked for exists and is reachable, not just declared.
    REQUIRE(dialog.addFolderButtonForTest().isEnabled());

    root.deleteRecursively();
}
