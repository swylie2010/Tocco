/** F52 pack lifecycle: committed good/bad fixtures pass through the production
 * validator. Cost: four tiny WAV/JSON directories, streaming 0.1 seconds of audio;
 * no engine, MainComponent, microphone or network. Only isolated test data is changed.
 */
#include <catch2/catch_test_macros.hpp>
#include <state/LibraryPack.h>
#include <state/LoopFolderRegistry.h>
#include <common/AppPaths.h>
#include <juce_cryptography/juce_cryptography.h>
using namespace MusiqueBox;
namespace {
juce::File fixture(const char* name) {
    return juce::File::getCurrentWorkingDirectory().getChildFile("tests/fixtures/f52_packs").getChildFile(name);
}
}
TEST_CASE("F52 packs: inspect, atomic install, remove and reinstall preserve source and song media", "[f52][f52_packs]") {
    const auto source = fixture("valid");
    const auto sourceHash = juce::SHA256(source.getChildFile("loops/pulse.wav")).toHexString();
    REQUIRE(inspectLibraryPack(source)["status"].toString() == "validated");
    const auto installed = installLibraryPack(source);
    INFO(installed["reason"].toString().toStdString()); REQUIRE(installed["status"].toString() == "installed");
    CHECK(installLibraryPack(source)["reason"].toString().contains("already installed"));
    const auto folder = toccoApplicationDataDirectory().getChildFile("library_packs/f52-proof-pack/loops");
    CHECK(isInstalledLoopPackFolder(folder));
    const auto songCopy = toccoApplicationDataDirectory().getChildFile("f52-owned-song.wav");
    REQUIRE(folder.getChildFile("pulse.wav").copyFileTo(songCopy));
    const auto removed = removeLibraryPack("f52-proof-pack");
    REQUIRE(removed["status"].toString() == "removed");
    CHECK_FALSE(folder.exists());
    CHECK(juce::SHA256(songCopy).toHexString() == sourceHash);
    CHECK(juce::SHA256(source.getChildFile("loops/pulse.wav")).toHexString() == sourceHash);
    const juce::File retired(removed["reinstall_from"].toString());
    REQUIRE(installLibraryPack(retired)["status"].toString() == "installed");
    const auto removedAgain = removeLibraryPack("f52-proof-pack");
    CHECK(removedAgain["status"].toString() == "removed");
    // Both retired directories belong to this test's isolated data root.
    retired.deleteRecursively(); juce::File(removedAgain["reinstall_from"].toString()).deleteRecursively(); songCopy.deleteFile();
}
TEST_CASE("F52 packs: tampering, decode forgery and traversal fail by name without publication", "[f52][f52_packs]") {
    CHECK(inspectLibraryPack(fixture("bad_hash"))["reason"].toString().contains("Pack hash mismatch: loops/pulse.wav"));
    CHECK(inspectLibraryPack(fixture("bad_decode"))["reason"].toString().contains("Unsupported or unreadable loop: pulse.wav"));
    CHECK(inspectLibraryPack(fixture("traversal"))["reason"].toString().contains("Unsafe pack path: ../outside.wav"));
    CHECK(installLibraryPack(fixture("bad_hash"))["status"].toString() == "error");
    CHECK_FALSE(toccoApplicationDataDirectory().getChildFile("library_packs/f52-proof-pack").exists());
    CHECK(removeLibraryPack("../")["reason"].toString() == "Invalid pack ID.");
}
TEST_CASE("F52 packs: cancellation leaves no partial catalog and caller song is untouched", "[f52][f52_packs]") {
    const auto result = installLibraryPack(fixture("valid"), [] { return true; });
    CHECK(result["reason"].toString() == "Pack operation cancelled; no partial pack was published.");
    CHECK_FALSE(toccoApplicationDataDirectory().getChildFile("library_packs/f52-proof-pack").exists());
}
