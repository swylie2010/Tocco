#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <vrv/toolkit.h>
#include <juce_core/juce_core.h>
#include <juce_gui_basics/juce_gui_basics.h>

using namespace MusiqueBox;

TEST_CASE("Verovio Sheet Music Rendering Pipeline", "[score][notation]") {
    ProjectState project;
    project.bpm = 120.0;
    project.timeSignatureNumerator = 4;
    project.timeSignatureDenominator = 4;
    project.keyRoot = "C";
    project.keyScale = "major";

    // Create a track and add a note
    Track t;
    t.id = "test_track_1";
    t.name = "Test Track";
    t.type = TrackType::Midi;

    Region r;
    r.id = "test_region_1";
    r.startBeat = 0.0;
    r.lengthBeats = 4.0;

    MidiNote note;
    note.id = "test_note_1";
    note.pitch = 60; // Middle C
    note.startBeat = 0.0;
    note.lengthBeats = 1.0;
    note.velocity = 1.0f;
    r.midiNotes.push_back(note);

    t.regions.push_back(r);
    project.tracks.push_back(t);

    // 1. Generate MusicXML
    std::string errorMsg;
    std::string xml = ExportMusicXmlCommand::generateMusicXml(project, "", errorMsg);
    REQUIRE(errorMsg.empty());
    REQUIRE(!xml.empty());
    REQUIRE(xml.find("<score-partwise") != std::string::npos);
    REQUIRE(xml.find("<step>C</step>") != std::string::npos);

    // 2. Initialize Verovio
    vrv::Toolkit toolkit(false);
    juce::File exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    juce::File resourceDir = exeDir.getChildFile("data");
    
    // In unit test environment, the data resources must be copied next to unit_tests.exe
    REQUIRE(resourceDir.exists());
    bool resourcesLoaded = toolkit.SetResourcePath(resourceDir.getFullPathName().toStdString());
    REQUIRE(resourcesLoaded);

    // 3. Load MusicXML data
    std::string jsonOptions = "{\"pageHeight\":2970,\"pageWidth\":2100,\"pageMarginTop\":150,\"pageMarginLeft\":150,\"pageMarginRight\":150,\"pageMarginBottom\":150,\"scale\":40}";
    toolkit.SetOptions(jsonOptions);
    bool loaded = toolkit.LoadData(xml);
    REQUIRE(loaded);

    // 4. Render to SVG
    int pageCount = toolkit.GetPageCount();
    REQUIRE(pageCount >= 1);

    std::string svg = toolkit.RenderToSVG(1);
    REQUIRE(!svg.empty());
    REQUIRE(svg.find("<svg") != std::string::npos);
    REQUIRE(svg.find("</svg>") != std::string::npos);

    // 5. Parse SVG into JUCE Drawable Composite
    std::unique_ptr<juce::DrawableComposite> drawable = juce::Drawable::createFromSVGString(svg);
    REQUIRE(drawable != nullptr);
    REQUIRE(drawable->getDrawableBounds().getWidth() > 0.0f);
    REQUIRE(drawable->getDrawableBounds().getHeight() > 0.0f);
    REQUIRE(drawable->getNumChildren() > 0);
}

TEST_CASE("MusicXML Note Type Mapping", "[score][notation]") {
    REQUIRE(getNoteType(96) == "whole");
    REQUIRE(getNoteType(72) == "half");
    REQUIRE(getNoteType(64) == "whole"); // Triplet whole
    REQUIRE(getNoteType(48) == "half");
    REQUIRE(getNoteType(36) == "quarter");
    REQUIRE(getNoteType(32) == "half"); // Triplet half
    REQUIRE(getNoteType(24) == "quarter");
    REQUIRE(getNoteType(18) == "eighth");
    REQUIRE(getNoteType(16) == "quarter"); // Triplet quarter
    REQUIRE(getNoteType(12) == "eighth");
    REQUIRE(getNoteType(9) == "16th"); // Dotted 16th
    REQUIRE(getNoteType(8) == "eighth"); // Triplet eighth
    REQUIRE(getNoteType(6) == "16th");
    REQUIRE(getNoteType(4) == "16th"); // Triplet 16th
    REQUIRE(getNoteType(3) == "32nd");
    REQUIRE(getNoteType(2) == "32nd"); // Triplet 32nd
    REQUIRE(getNoteType(1) == "64th");
}

