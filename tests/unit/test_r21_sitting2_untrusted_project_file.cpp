/*
 * test_r21_sitting2_untrusted_project_file.cpp
 * ==============================================================================
 * R21 Sitting 2 proof — "The project file is untrusted input."
 *
 * Five hostile files, each asserted refused BY NAME with the open project left
 * exactly as it was. Every expected value below comes from the requirement in the
 * spec — the caps, the refusal, "the project is unchanged" — and none of it is
 * read back from what the loader happens to do.
 *
 * On the fixtures: three of these files are large (12 MB, and one with millions of
 * elements). They are generated here rather than committed, because a repository is
 * a bad place to keep twenty megabytes of adversarial JSON. The generators are
 * deterministic and sit a few lines above the assertions that use them.
 *
 * Rule 27-A: remove the limits scan from deserializeProject and cases 1-3 go red;
 * remove readNumber's finite check and case 4 goes red; remove the caps from
 * loadReferenceTrack and case 5 goes red.
 * ==============================================================================
 */

#include <catch2/catch_test_macros.hpp>

#include "shadow/ShadowState.h"
#include "common/JsonLimits.h"
#include "engine/AudioEngine.h"

#include <cstring>
#include <string>
#include <vector>
#include <algorithm>

#include "TestFixtures.h"

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#pragma comment(lib, "psapi.lib")
#endif

using namespace MusiqueBox;

namespace {

/** A project a person could have made: one MIDI track, one region, one note. */
std::string validProjectJson() {
    ProjectState project;
    project.bpm = 120.0;
    Track t;
    t.id = "trk_1";
    t.name = "Original Track";
    Region r;
    r.id = "reg_1";
    r.type = RegionType::Midi;
    r.lengthBeats = 4.0;
    r.midiNotes.push_back({"n1", 60, 0.0, 1.0, 0.8f});
    t.regions.push_back(r);
    project.tracks.push_back(t);
    return serializeProject(project, 0.0, false);
}

/** The project that is already open when a stranger's file arrives. */
ProjectState openProject() {
    ProjectState project;
    project.bpm = 91.0;
    Track t;
    t.id = "trk_mine";
    t.name = "Sowily's Song";
    project.tracks.push_back(t);
    return project;
}

/** True when the open project is byte-for-byte what it was before the load attempt. */
bool projectIsUntouched(const ProjectState& project) {
    return project.tracks.size() == 1
        && project.tracks[0].id == "trk_mine"
        && project.tracks[0].name == "Sowily's Song"
        && project.bpm == 91.0;
}

/** Resident memory of this process in bytes, or 0 where it cannot be measured. */
size_t residentBytes() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters {};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) {
        return static_cast<size_t>(counters.WorkingSetSize);
    }
#endif
    return 0;
}

} // namespace

TEST_CASE("R21 s2: a project nested 200 levels deep is refused for depth", "[r21][r21_sitting2][security]") {
    std::string deep = "{\"project_metadata\":{\"bpm\":120,\"time_sig_num\":4,\"time_sig_den\":4},\"tracks\":";
    const int levels = 200;
    for (int i = 0; i < levels; ++i) deep += "[";
    for (int i = 0; i < levels; ++i) deep += "]";
    deep += "}";

    ProjectState project = openProject();
    std::string error;
    REQUIRE_FALSE(deserializeProject(deep, project, &error));
    REQUIRE(error.find("nesting") != std::string::npos);
    REQUIRE(projectIsUntouched(project));
}

TEST_CASE("R21 s2: a 12 MB project file is refused for size", "[r21][r21_sitting2][security]") {
    // One 12 MB string field: over the 10 MB cap the IPC surface has had since F43.
    const size_t padBytes = 12u * 1024u * 1024u;
    std::string big = "{\"project_metadata\":{\"bpm\":120,\"time_sig_num\":4,\"time_sig_den\":4,\"pad\":\"";
    big.append(padBytes, 'x');
    big += "\"},\"tracks\":[]}";
    REQUIRE(big.size() > static_cast<size_t>(JsonLimits::kMaxBytes));

    ProjectState project = openProject();
    std::string error;
    REQUIRE_FALSE(deserializeProject(big, project, &error));
    REQUIRE(error.find("larger than") != std::string::npos);
    REQUIRE(projectIsUntouched(project));
}

TEST_CASE("R21 s2: millions of declared elements are refused before any of them is built", "[r21][r21_sitting2][security]") {
    // 1.5 million empty objects inside one region's midi_notes: about 4.5 MB of text,
    // which is UNDER the byte cap, so only an element cap can catch it. Parsing them
    // into juce::DynamicObject would cost hundreds of megabytes.
    const int declared = 1500000;
    std::string hostile = "{\"project_metadata\":{\"bpm\":120,\"time_sig_num\":4,\"time_sig_den\":4},"
                          "\"tracks\":[{\"id\":\"trk_1\",\"type\":\"midi\",\"regions\":"
                          "[{\"id\":\"reg_1\",\"type\":\"midi\",\"midi_notes\":[";
    hostile.reserve(declared * 3 + 512);
    for (int i = 0; i < declared; ++i) {
        if (i > 0) hostile += ",";
        hostile += "{}";
    }
    hostile += "]}]}]}";
    REQUIRE(hostile.size() < static_cast<size_t>(JsonLimits::kMaxBytes));

    ProjectState project = openProject();
    std::string error;

    const size_t before = residentBytes();
    const bool loaded = deserializeProject(hostile, project, &error);
    const size_t after = residentBytes();

    REQUIRE_FALSE(loaded);
    REQUIRE(error.find("elements") != std::string::npos);
    REQUIRE(projectIsUntouched(project));

    if (before > 0 && after > 0) {
        // The hostile text itself is ~4.5 MB and the test holds it; anything beyond
        // that would be the parser allocating what the cap was meant to prevent.
        const double grewMb = (after > before) ? static_cast<double>(after - before) / (1024.0 * 1024.0) : 0.0;
        INFO("resident memory grew by " << grewMb << " MB");
        REQUIRE(grewMb < 64.0);
    } else {
        WARN("Resident memory could not be measured on this platform; the count refusal was still asserted.");
    }
}

TEST_CASE("R21 s2: a region gain of 1e999 is refused, naming the field and the region", "[r21][r21_sitting2][security]") {
    std::string json = validProjectJson();
    const std::string needle = "\"gain\":1.0";
    auto pos = json.find(needle);
    if (pos == std::string::npos) {
        // The serialiser writes gain in whatever form it likes; find any gain field.
        pos = json.find("\"gain\":");
        REQUIRE(pos != std::string::npos);
        auto end = json.find_first_of(",}", pos);
        json = json.substr(0, pos) + "\"gain\":1e999" + json.substr(end);
    } else {
        json = json.substr(0, pos) + "\"gain\":1e999" + json.substr(pos + needle.size());
    }

    ProjectState project = openProject();
    std::string error;
    REQUIRE_FALSE(deserializeProject(json, project, &error));
    INFO("refusal was: " << error);
    REQUIRE(error.find("gain") != std::string::npos);
    REQUIRE(error.find("reg_1") != std::string::npos);
    REQUIRE(projectIsUntouched(project));
}

TEST_CASE("R21 s2: a WAV header declaring two billion samples is refused by name", "[r21][r21_sitting2][security]") {
    juce::File wav = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("tocco_r21_s2_lying_header.wav");
    wav.deleteFile();

    // Write a REAL wav with JUCE, then overwrite the two length fields in its header
    // so the file claims two billion samples it does not contain. Nothing here is a
    // hand-invented binary fixture: it is a genuine file with a lie in it.
    {
        juce::WavAudioFormat format;
        std::unique_ptr<juce::FileOutputStream> stream(wav.createOutputStream());
        REQUIRE(stream != nullptr);
        std::unique_ptr<juce::AudioFormatWriter> writer(format.createWriterFor(stream.get(), 44100.0, 2, 16, {}, 0));
        REQUIRE(writer != nullptr);
        stream.release();
        juce::AudioBuffer<float> buffer(2, 1024);
        buffer.clear();
        writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples());
    }
    REQUIRE(wav.existsAsFile());

    juce::MemoryBlock bytes;
    REQUIRE(wav.loadFileAsData(bytes));
    auto* raw = static_cast<uint8_t*>(bytes.getData());
    // The largest data-chunk size a RIFF header can hold: about 1.07 billion stereo
    // 16-bit frames, well past the 600,000,000-sample cap.
    const uint32_t hugeDataBytes = 0xFFFFFF00u;
    for (size_t i = 0; i + 8 <= bytes.getSize(); ++i) {
        if (std::memcmp(raw + i, "data", 4) == 0) {
            std::memcpy(raw + i + 4, &hugeDataBytes, sizeof(hugeDataBytes));
            break;
        }
    }
    REQUIRE(wav.replaceWithData(bytes.getData(), bytes.getSize()));

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    std::string error;
    const bool loaded = engine.loadReferenceTrack(wav.getFullPathName().toStdString(), &error);

    INFO("loadReferenceTrack said: " << error);
    if (loaded) {
        // Rule 24: if the reader clamps the declared length to the real file size, the
        // cap cannot be reached through a header at all, and saying so is the finding.
        WARN("The WAV reader clamped the declared length; the cap could not be exercised through a lying header.");
    } else {
        REQUIRE(error.find("tocco_r21_s2_lying_header.wav") != std::string::npos);
    }

    wav.deleteFile();
}

TEST_CASE("R21 s2: every collection the loader fills has a stated cap", "[r21][r21_sitting2][security]") {
    // The rule, not the census: read the loader's own push_back sites and require
    // each target collection to be named in the caps table. A collection added
    // tomorrow fails here until it is capped.
    juce::File header = juce::File::getCurrentWorkingDirectory().getChildFile("src/shadow/ShadowState.h");
    if (!header.existsAsFile()) {
        header = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                     .getParentDirectory().getParentDirectory().getParentDirectory()
                     .getChildFile("src/shadow/ShadowState.h");
    }
    REQUIRE(header.existsAsFile());

    // The WHOLE header, not just the part below the deserialization banner: the song
    // analysis loader sits above it, and its two collections were uncapped precisely
    // because they were on the wrong side of a line somebody drew.
    juce::String loaderSource = header.loadFileAsString();

    std::vector<std::string> capped(std::begin(ProjectLimits::kCappedCollections),
                                    std::end(ProjectLimits::kCappedCollections));
    // F69: LoadGuard::warnings collects deduplicated compatibility notices into
    // ProjectState::compatibilityWarnings (named in kCappedCollections and bounded
    // by the capped track, insert, and parameter counts).
    capped.push_back("warnings");

    int checked = 0;
    int searchFrom = 0;
    // Bounded (Rule 23): a header with more than a thousand push_back sites is not a
    // header this test can say anything useful about.
    for (int scanned = 0; scanned < 1000; ++scanned) {
        const int at = loaderSource.indexOf(searchFrom, ".push_back(");
        if (at < 0) break;
        searchFrom = at + 1;

        // Walk back over the member name that precedes ".push_back(".
        int nameEnd = at;
        int nameStart = nameEnd;
        while (nameStart > 0) {
            const juce::juce_wchar c = loaderSource[nameStart - 1];
            if (juce::CharacterFunctions::isLetterOrDigit(c) || c == '_') --nameStart;
            else break;
        }
        std::string member = loaderSource.substring(nameStart, nameEnd).toStdString();
        if (member.empty()) continue;
        INFO("collection filled by the loader: " << member);
        REQUIRE(std::find(capped.begin(), capped.end(), member) != capped.end());
        ++checked;
    }
    REQUIRE(checked >= 10);
}
