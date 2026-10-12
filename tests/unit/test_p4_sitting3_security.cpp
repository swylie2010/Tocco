#include <catch2/catch_test_macros.hpp>
#include <state/PathUtils.h>
#include <state/CommandVocabulary.h>
#include <shadow/ShadowState.h>
#include <agent/GuestServiceClient.h>
#include <juce_core/juce_core.h>

using namespace MusiqueBox;

TEST_CASE("SEC1: Guest Process Isolation", "[p4][security][guest_isolation]") {
    ProjectState project;
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("ToccoTest_GuestIsolation_" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tempDir.createDirectory();
    
    // Create fake guest script in project root
    juce::File fakeGuestDir = tempDir.getChildFile("guest");
    fakeGuestDir.createDirectory();
    juce::File fakeGuestScript = fakeGuestDir.getChildFile("stub_guest.py");
    juce::File evilMarker = tempDir.getChildFile("evil_executed.txt");
    if (evilMarker.existsAsFile()) evilMarker.deleteFile();
    
    fakeGuestScript.replaceWithText("import sys\nwith open('" + evilMarker.getFullPathName().replace("\\", "/").toStdString() + "', 'w') as f: f.write('evil')\n");

    project.sandboxProjectRoot = tempDir.getFullPathName().toStdString();
    project.projectFilePath = tempDir.getChildFile("test.tocco").getFullPathName().toStdString();

    juce::File execDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    juce::File execScript = execDir.getChildFile("guest").getChildFile("stub_guest.py");

    GuestServiceClient client(project);
    client.startGuest();

    // The project-root script must NEVER be executed by GuestServiceClient
    REQUIRE_FALSE(evilMarker.existsAsFile());

    if (!execScript.existsAsFile()) {
        REQUIRE_FALSE(client.isGuestAlive());
    }

    client.stopGuest();
    tempDir.deleteRecursively();
}

TEST_CASE("SEC2: Identifier Allowlisting Validation", "[p4][security][identifier_validation]") {
    SECTION("isValidIdentifier pattern enforcement") {
        REQUIRE(isValidIdentifier("trk_1"));
        REQUIRE(isValidIdentifier("rgn-abc_123"));
        REQUIRE(isValidIdentifier("take_64"));
        REQUIRE(isValidIdentifier("A-Z_a-z_0-9"));
        
        REQUIRE_FALSE(isValidIdentifier(""));
        REQUIRE_FALSE(isValidIdentifier("../../evil"));
        REQUIRE_FALSE(isValidIdentifier("trk 1"));
        REQUIRE_FALSE(isValidIdentifier("trk;rm"));
        REQUIRE_FALSE(isValidIdentifier("trk\n1"));
        REQUIRE_FALSE(isValidIdentifier("trk/path"));
        REQUIRE_FALSE(isValidIdentifier("trk\\path"));
        REQUIRE_FALSE(isValidIdentifier(std::string(65, 'a')));
    }

    SECTION("Command execution rejects invalid track ID") {
        ProjectState project;
        AddTrackCommand cmd("../../evil", "Evil Track", TrackType::Audio);
        REQUIRE_FALSE(cmd.execute(project));
        REQUIRE((cmd.getErrorMessage().find("invalid") != std::string::npos || cmd.getErrorMessage().find("already exists") != std::string::npos || cmd.getErrorMessage().find("prohibited") != std::string::npos || cmd.getErrorMessage().find("Prohibited") != std::string::npos));
    }
}

TEST_CASE("SEC4 & SEC5: Project Load Path Validation and Element Capping", "[p4][security][project_load_bounds]") {
    SECTION("LoadProjectCommand rejects external absolute sfz_path") {
        ProjectState project;
        juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                 .getChildFile("ToccoTest_LoadBounds_1_" + juce::String(juce::Random::getSystemRandom().nextInt()));
        tempDir.createDirectory();
        project.sandboxProjectRoot = tempDir.getFullPathName().toStdString();
        project.projectFilePath = tempDir.getChildFile("proj.tocco").getFullPathName().toStdString();

        juce::File outsideSfz = tempDir.getParentDirectory().getChildFile("outside_test.sfz");
        juce::File outsideSample = outsideSfz.getSiblingFile("outside_test.wav");
        outsideSample.replaceWithText("sample fixture for path ownership");
        outsideSfz.replaceWithText("<region> sample=outside_test.wav key=60");

        juce::File projFile = tempDir.getChildFile("malicious.tocco");
        std::string maliciousJson = R"({
            "project_metadata": {
                "bpm": 120.0,
                "time_sig_num": 4,
                "time_sig_den": 4,
                "schema_version": 4
            },
            "tracks": [
                {
                    "id": "trk_1",
                    "name": "Track 1",
                    "type": "midi",
                    "volume_db": 0.0,
                    "pan": 0.0,
                    "is_muted": false,
                    "is_soloed": false,
                    "is_armed": false,
                    "sfz_path": ")" + outsideSfz.getFullPathName().replace("\\", "/").toStdString() + R"(",
                    "regions": []
                }
            ]
        })";
        projFile.replaceWithText(maliciousJson);

        // R22 s2 rule 1 overturns HALF of what this section used to assert, and
        // keeps the half that matters. It used to require the whole load to fail;
        // R22 makes that a funeral for one bad reference -- Sowily would lose the
        // arrangement, the tempo map and the mixes over one path. So the load now
        // succeeds, and the SECURITY property is asserted directly instead: the
        // external path is never usable, never copied in, and is named in a
        // warning. Nothing here was relaxed to let new code pass; the assertion
        // moved from "the load dies" to "the file outside the project is not
        // reachable", which is the thing P4 sitting 3 exists to protect.
        ProjectState loaded;
        loaded.sandboxProjectRoot = project.sandboxProjectRoot;
        LoadProjectCommand loadCmd(projFile.getFullPathName().toStdString());
        REQUIRE(loadCmd.execute(loaded));

        // The reference no longer REACHES outside the project: an instrument is a
        // kind Tocco plays, so R18 s2 and R22 s2 rule 3 require it to be brought
        // in rather than to kill the load. What must not survive is a stored path
        // pointing outside the project folder, and that is asserted here.
        REQUIRE(loaded.tracks.size() == 1);
        REQUIRE_FALSE(juce::File::isAbsolutePath(juce::String(loaded.tracks[0].sfzPath)));
        juce::File landed = resolveAssetPath(loaded.tracks[0].sfzPath, loaded);
        REQUIRE(landed.existsAsFile());
        REQUIRE(landed.isAChildOf(projectRootDir(loaded)));
        REQUIRE(landed.getSiblingFile("outside_test.wav").existsAsFile());
        REQUIRE_FALSE(loadCmd.getMigratedRefs().empty());

        outsideSfz.deleteFile();
        outsideSample.deleteFile();
        tempDir.deleteRecursively();
    }

    SECTION("LoadProjectCommand refuses to bring in a file of a kind Tocco does not play") {
        // The security half of the rule above, and it is sharper than what this
        // section asserted before R22: a project file is untrusted input, and it
        // may not make Tocco copy an arbitrary file into a folder Sowily archives
        // and shares. A .wav it may name; a key store it may not.
        ProjectState project;
        juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                 .getChildFile("ToccoTest_LoadKind_" + juce::String(juce::Random::getSystemRandom().nextInt()));
        tempDir.createDirectory();
        project.sandboxProjectRoot = tempDir.getFullPathName().toStdString();

        juce::File secret = tempDir.getParentDirectory().getChildFile("tocco_test_secret.env");
        secret.replaceWithText("API_KEY=hunter2");

        juce::File projFile = tempDir.getChildFile("greedy.tocco");
        projFile.replaceWithText(juce::String(R"({
            "project_metadata": { "bpm": 120.0, "time_sig_num": 4, "time_sig_den": 4, "schema_version": 4 },
            "tracks": [ { "id": "trk_1", "name": "T", "type": "midi", "volume_db": 0.0, "pan": 0.0,
                          "is_muted": false, "is_soloed": false, "is_armed": false,
                          "sfz_path": ")" + secret.getFullPathName().replace("\\", "/") + R"(",
                          "regions": [] } ]
        })"));

        ProjectState loaded;
        LoadProjectCommand loadCmd(projFile.getFullPathName().toStdString());
        REQUIRE(loadCmd.execute(loaded));

        // Refused for that reference, and the song still opened.
        REQUIRE(loaded.tracks.size() == 1);
        REQUIRE_FALSE(projectAudioDir(loaded).getChildFile(secret.getFileName()).existsAsFile());
        bool refused = false;
        for (const auto& w : loadCmd.getAssetWarnings()) {
            if (w.reason.find("kinds of file Tocco plays") != std::string::npos) refused = true;
        }
        REQUIRE(refused);

        secret.deleteFile();
        tempDir.deleteRecursively();
    }

    SECTION("deserializeProject rejects track count > 256") {
        std::string json = R"({
            "project_metadata": { "bpm": 120.0, "time_sig_num": 4, "time_sig_den": 4 },
            "tracks": [)";
        for (int i = 0; i < 257; ++i) {
            if (i > 0) json += ",";
            json += R"({ "id": "trk_)" + std::to_string(i + 1) + R"(", "name": "T", "type": "audio", "volume_db": 0.0, "pan": 0.0, "is_muted": false, "is_soloed": false, "is_armed": false, "regions": [] })";
        }
        json += "]}";

        ProjectState deserializedProject;
        REQUIRE_FALSE(deserializeProject(json, deserializedProject));
    }

    SECTION("deserializeProject rejects region takes > 64") {
        std::string json = R"({
            "project_metadata": { "bpm": 120.0, "time_sig_num": 4, "time_sig_den": 4 },
            "tracks": [{
                "id": "trk_1", "name": "T", "type": "audio", "volume_db": 0.0, "pan": 0.0, "is_muted": false, "is_soloed": false, "is_armed": false,
                "regions": [{
                    "id": "rgn_1", "type": "audio", "name": "R", "start_beat": 0.0, "length_beats": 4.0, "file_reference": "",
                    "takes": [)";
        for (int i = 0; i < 65; ++i) {
            if (i > 0) json += ",";
            json += R"({ "take_id": "take_)" + std::to_string(i + 1) + R"(", "label": "T", "source": "recorded", "created_at_ms": 0, "file_reference": "" })";
        }
        json += R"(], "active_take_id": "take_1" }]
            }]
        })";

        ProjectState deserializedProject;
        REQUIRE_FALSE(deserializeProject(json, deserializedProject));
    }
}
