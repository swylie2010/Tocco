// Green fixture: a proof file that touches the program. Expected: ACCEPTED
#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <juce_core/juce_core.h>

using namespace MusiqueBox;

TEST_CASE("real: constructs a production type and resolves a path from the repository root") {
    ProjectState project;
    project.bpm = 120.0;
    juce::File loops = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("loops");
    REQUIRE(project.bpm == 120.0);
    REQUIRE(loops.getFileName() == "loops");
}
