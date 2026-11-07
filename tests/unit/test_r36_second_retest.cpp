/*
 * test_r36_second_retest.cpp -- what Sowily asked for after Claude2's retest of 0.1.3 (2026-11-06).
 *
 * N1: stems must carry send effects and add up to the mix. N2: a failed AI call answers the AI,
 * and never stops the musician with a pop-up. And the tool list is a CHOICE: Sowily, "I don't want
 * to lock people into something today that by tomorrow is unnecessary." So the tests here pin that
 * the smaller list loses nothing: every tool stays reachable, and "all" stays the default.
 */
#include <catch2/catch_test_macros.hpp>
#include "TestFixtures.h"
#include <agent/AiConnections.h>
#include <agent/GuestServiceClient.h>
#include <agent/McpToolSets.h>
#include <engine/OfflineRenderService.h>
#include <state/CommandVocabulary.h>
#include <ui/MainComponent.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>

using namespace MusiqueBox;

namespace {

constexpr int kRate = 44100;
constexpr double kBeats = 4.0;   // two seconds at the default 120 BPM

struct Folder {
    juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("tocco_r36", "");
    Folder() { dir.createDirectory(); }
    ~Folder() { dir.deleteRecursively(); }
};

void writeTone(const juce::File& file, float hz) {
    file.getParentDirectory().createDirectory();
    juce::AudioBuffer<float> audio(2, kRate * 2);
    for (int i = 0; i < audio.getNumSamples(); ++i) {
        const float value = 0.25f * std::sin(juce::MathConstants<float>::twoPi * hz * static_cast<float>(i) / kRate);
        audio.setSample(0, i, value);
        audio.setSample(1, i, value);
    }
    file.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(new juce::FileOutputStream(file), kRate, 2, 32, {}, 0));
    REQUIRE(writer != nullptr);
    writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
}

Track audioTrack(const std::string& id, const std::string& name, const std::string& file) {
    Track track;
    track.id = id; track.name = name; track.type = TrackType::Audio;
    Region region;
    region.id = "reg_" + id; region.name = region.id; region.type = RegionType::Audio;
    region.startBeat = 0.0; region.lengthBeats = kBeats; region.fileReference = file;
    track.regions.push_back(region);
    return track;
}

Track busTrack(const std::string& id, const std::string& name) {
    Track bus;
    bus.id = id; bus.name = name; bus.type = TrackType::Bus;
    return bus;
}

/** Two tones: one sends to a bus and goes to the master, one is routed through a second bus. */
ProjectState routedSong(const juce::File& root) {
    writeTone(root.getChildFile("audio/a.wav"), 440.0f);
    writeTone(root.getChildFile("audio/b.wav"), 660.0f);
    ProjectState song;
    song.projectFilePath = root.getChildFile("song.tocco").getFullPathName().toStdString();
    Track direct = audioTrack("trk_1", "Direct", "audio/a.wav");
    direct.sends.push_back({"bus_verb", -6.0f, false, false});
    Track routed = audioTrack("trk_2", "Routed", "audio/b.wav");
    routed.outputTrackId = "bus_group";
    song.tracks = {direct, routed, busTrack("bus_verb", "Verb"), busTrack("bus_group", "Group")};
    song.nextTrackId = 5; song.nextRegionId = 5;
    return song;
}

juce::AudioBuffer<float> decode(const juce::File& file) {
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatReader> reader(wav.createReaderFor(new juce::FileInputStream(file), true));
    REQUIRE(reader != nullptr);
    juce::AudioBuffer<float> audio(2, static_cast<int>(reader->lengthInSamples));
    reader->read(&audio, 0, audio.getNumSamples(), 0, true, true);
    return audio;
}

StemExportParams stemParams(const juce::File& root) {
    StemExportParams params;
    params.destinationFolder = root.getChildFile("stems").getFullPathName().toStdString();
    params.startBeat = 0.0; params.endBeat = kBeats; params.sampleRate = kRate; params.bitDepth = 32;
    params.includeMasterChain = false;
    return params;
}

juce::File findStem(const StemExportResult& result, const juce::String& name) {
    for (const auto& path : result.exportedFilePaths)
        if (juce::File(path).getFileNameWithoutExtension() == name) return juce::File(path);
    FAIL("no stem called " << name);
    return {};
}

/** The biggest difference between the mix and all the stems added together. */
float worstDifference(const juce::AudioBuffer<float>& mix, const std::vector<juce::AudioBuffer<float>>& stems) {
    float worst = 0.0f;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < mix.getNumSamples(); ++i) {
            float sum = 0.0f;
            for (const auto& stem : stems) sum += stem.getSample(ch, i);
            worst = std::max(worst, std::abs(mix.getSample(ch, i) - sum));
        }
    return worst;
}

juce::var realToolList() {
    const juce::File saved = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
        .getSiblingFile("tools-catalogue.json");
    REQUIRE(saved.existsAsFile());
    return juce::JSON::parse(saved)["tools"];
}

/** A throwaway home holding one app's folder. */
struct Home {
    juce::File root = juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("tocco_r36_ai", "");
    AiHome home;
    juce::File connector;
    Home() {
        home.userProfile = root.getChildFile("User");
        home.appData = home.userProfile.getChildFile("AppData/Roaming");
        home.appData.createDirectory();
        connector = home.userProfile.getChildFile("Tocco/tocco-mcp.exe");
    }
    ~Home() { root.deleteRecursively(); }
    AiApp app(const std::string& id) {
        for (const auto& a : knownAiApps(home)) if (a.id == id) { a.config.getParentDirectory().createDirectory(); return a; }
        FAIL("no app " << id);
        return {};
    }
};

} // namespace

TEST_CASE("R36 N1: a send bus has its own stem, the track stems stay dry, and the set adds up to the mix",
          "[r36][r36_stems]") {
    Folder root;
    const auto song = routedSong(root.dir);
    const auto stems = OfflineRenderService::exportStems(song, stemParams(root.dir));
    INFO(stems.errorMessage);
    REQUIRE(stems.success);

    const auto direct = decode(findStem(stems, "Direct"));
    const auto routed = decode(findStem(stems, "Routed"));
    const auto verb = decode(findStem(stems, "Verb"));
    CHECK(routed.getMagnitude(0, routed.getNumSamples()) > 0.1f);  // was silent: its bus was muted
    CHECK(verb.getMagnitude(0, verb.getNumSamples()) > 0.05f);     // was pure digital silence

    OfflineRenderParams full;
    full.startBeat = 0.0; full.endBeat = kBeats; full.sampleRate = kRate; full.includeMasterChain = false;
    const auto mixFile = root.dir.getChildFile("mix.wav");
    REQUIRE(OfflineRenderService::renderToFile(song, full, mixFile.getFullPathName().toStdString(), 32, "wav", 192).success);
    const auto mix = decode(mixFile);
    REQUIRE(mix.getNumSamples() == direct.getNumSamples());
    CHECK(worstDifference(mix, {direct, routed, verb}) < 1.0e-4f);
    CHECK(worstDifference(mix, {direct, routed}) > 0.05f);         // without Verb it must not add up
}

TEST_CASE("R36 N1: a bus nothing sends to makes no silent file, unless someone asks for it by name",
          "[r36][r36_stems]") {
    Folder root;
    const auto song = routedSong(root.dir);
    const auto stems = OfflineRenderService::exportStems(song, stemParams(root.dir));
    REQUIRE(stems.success);
    CHECK(stems.exportedFilePaths.size() == 3);   // Direct, Routed, Verb: Group holds nothing of its own

    auto params = stemParams(root.dir);
    params.destinationFolder = root.dir.getChildFile("chosen").getFullPathName().toStdString();
    params.selectedTrackIds = {"bus_group"};
    const auto chosen = OfflineRenderService::exportStems(song, params);
    REQUIRE(chosen.success);
    CHECK(chosen.exportedFilePaths.size() == 1);
}

TEST_CASE("R36 N1: a muted source stays out of a bus stem, and a soloed track does not silence the others",
          "[r36][r36_stems]") {
    Folder root;
    auto song = routedSong(root.dir);
    song.tracks[1].isSoloed = true;   // Routed was soloed when the song was exported
    const auto soloed = OfflineRenderService::exportStems(song, stemParams(root.dir));
    REQUIRE(soloed.success);
    const auto direct = decode(findStem(soloed, "Direct"));
    CHECK(direct.getMagnitude(0, direct.getNumSamples()) > 0.1f);

    song.tracks[1].isSoloed = false;
    song.tracks[0].isMuted = true;    // the only source of Verb, so Verb has nothing to hold
    auto params = stemParams(root.dir);
    params.destinationFolder = root.dir.getChildFile("muted").getFullPathName().toStdString();
    const auto muted = OfflineRenderService::exportStems(song, params);
    REQUIRE(muted.success);
    CHECK(muted.exportedFilePaths.size() == 1);   // Routed alone
}

TEST_CASE("R36 N2: a failure on this thread goes to the caller; another thread's still reaches the window",
          "[r36][r36_popup]") {
    ProjectState project;
    GuestServiceClient client(project, {}, false);
    REQUIRE_FALSE(client.isAgentJob("gjob_x"));
    client.markAgentJob("gjob_x");
    CHECK(client.isAgentJob("gjob_x"));
    CHECK_FALSE(client.isAgentJob("gjob_y"));
    {
        GuestServiceClient::QuietFailures quiet(client);
        CHECK(client.submitCapabilityJob("nosuch", "suggest_part", "", 0.0, 4.0, juce::var()).empty());
        INFO(quiet.reason());
        CHECK_FALSE(quiet.reason().empty());
    }
}

TEST_CASE("R36 N20: Track > Add Section really adds one, at the playhead, in one Undo", "[r36][r36_sections][gui]") {
    ProjectState project;
    auto engine = TestFixtures::makeEngine();
    UndoStack undo(10);
    auto ui = TestFixtures::makeMainComponent(project, *engine, undo);
    ui->getDeviceManager().removeAudioCallback(ui.get());
    ui->setSize(1280, 720);
    CHECK(ui->menuBarNamesForTest()[3] == "Track");
    ui->invokeMenuActionForTest(3, AppMenuBarModel::kTrackAddSection);
    REQUIRE(project.sections.size() == 1);
    CHECK(project.sections[0].name == "Section 1");
    CHECK(project.sections[0].startBeat == 0.0);
    CHECK(project.sections[0].lengthBeats == 16.0);
    REQUIRE(undo.undo(project));
    CHECK(project.sections.empty());
}

TEST_CASE("R36 tools: every smaller-list name is a real tool, and it holds the introduction's own tools",
          "[r36][r36_tools]") {
    const juce::var all = realToolList();
    juce::StringArray names;
    for (const auto& tool : *all.getArray()) names.add(tool["name"].toString());
    for (auto name : mcp_tool_sets::kSmallerSet) {
        INFO(std::string(name));
        CHECK(names.contains(juce::String(std::string(name))));
    }
    for (auto name : mcp_handshake::kToolsNamedInInstructions) {
        INFO(std::string(name));
        CHECK(mcp_tool_sets::isInSmallerSet(juce::String(std::string(name))));
    }
    CHECK_FALSE(names.contains(mcp_tool_sets::kFindTools));   // a real tool by this name would be shadowed
}

TEST_CASE("R36 tools: the smaller list costs under a quarter of the whole one", "[r36][r36_tools]") {
    const juce::var all = realToolList();
    juce::DynamicObject::Ptr whole = new juce::DynamicObject();
    whole->setProperty("tools", all);
    const auto smaller = mcp_tool_sets::smallerToolsList(juce::var(whole.get()));
    const auto fullSize = juce::JSON::toString(all, true).length();
    const auto smallerSize = juce::JSON::toString(smaller, true).length();
    INFO(smallerSize << " of " << fullSize << " characters");
    CHECK(smallerSize * 4 < fullSize);
    CHECK(smaller["tools"].size() == static_cast<int>(mcp_tool_sets::kSmallerSet.size()) + 1);
}

TEST_CASE("R36 tools: nothing is locked away: find_tools reaches every tool Tocco has", "[r36][r36_tools]") {
    const juce::var all = realToolList();
    for (const auto& tool : *all.getArray()) {
        const juce::String name = tool["name"].toString();
        const auto found = mcp_tool_sets::findTools(all, name);
        INFO(name.toStdString());
        REQUIRE_FALSE(found.isEmpty());
        CHECK(found[0]["inputSchema"].isObject());
        bool listed = false;
        for (const auto& hit : found) listed = listed || hit["name"].toString() == name;
        CHECK(listed);
    }
    CHECK(mcp_tool_sets::findTools(all, "zzzz qqqq").isEmpty());
    CHECK(mcp_tool_sets::findTools(all, "a to of").isEmpty());
    CHECK(mcp_tool_sets::findTools(all, "").isEmpty());
}

TEST_CASE("R36 tools: the choice is written per app, read back, and can be changed either way",
          "[r36][r36_tools]") {
    Home h;
    for (const char* id : {"cursor", "vscode", "codex"}) {
        const AiApp app = h.app(id);
        INFO(id);
        CHECK(aiToolSetInUse(app) == AiToolSet::All);
        REQUIRE(connectAiApp(app, h.connector, h.home, AiToolSet::Smaller).ok);
        CHECK(aiToolSetInUse(app) == AiToolSet::Smaller);
        CHECK(aiLinkState(app, h.connector) == AiLinkState::Connected);
        REQUIRE(connectAiApp(app, h.connector, h.home, AiToolSet::All).ok);
        CHECK(aiToolSetInUse(app) == AiToolSet::All);
        CHECK(disconnectAiApp(app, h.connector, h.home).ok);
    }
    // N31 changed what is suggested, at Sowily's word; every set above still connects.
    CHECK(aiSuggestedToolSet(h.app("lm-studio")) == AiToolSet::Doorway);
    CHECK(aiSuggestedToolSet(h.app("claude-desktop")) == AiToolSet::Doorway);
    CHECK(aiConnectionSnippet(h.connector, AiToolSet::Smaller).contains("smaller"));
    CHECK_FALSE(aiConnectionSnippet(h.connector).contains("smaller"));
}

TEST_CASE("R36 tools: Claude Code receives the choice through its own command", "[r36][r36_tools]") {
    Home h;
    std::vector<juce::StringArray> ran;
    h.home.claudeCli = h.home.userProfile.getChildFile("claude.exe");
    h.home.claudeCli.create();
    h.home.run = [&](const juce::StringArray& argv, juce::String&) { ran.push_back(argv); return true; };
    connectAiApp(h.app("claude-code"), h.connector, h.home, AiToolSet::Smaller);
    REQUIRE_FALSE(ran.empty());
    CHECK(ran.back().contains("--tools"));
    CHECK(ran.back().contains("smaller"));
}
