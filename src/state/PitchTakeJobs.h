/** F62 shared invited analysis and pitch-render requests. Only acceptance mutates the song. */
#pragma once
#include <functional>
#include <string>
namespace MusiqueBox {
struct ProjectState; class UndoStack; struct Job; struct PitchProfile;
struct PitchTakeOptions {
    std::string regionId, takeId, material{"monophonic"}, tuning, profileJson, expectedSourceHash;
    double strength{80}, transpose{0}, startSeconds{0}, endSeconds{-1}, targetHz{0};
    int selectedNote{-1};
    bool fromOriginal{true}, quantizeToKey{false};
};
/** Queue bounded immutable work; failure fills error and changes no musical state. */
std::string enqueuePitchTake(ProjectState&, UndoStack&, const PitchTakeOptions&, std::string& error);
/** An analysis query never dirties the song. Its result includes source SHA and confidence. */
std::string enqueuePitchAnalysis(const ProjectState&, const std::string& region, const std::string& take,
    std::function<void(const Job&)> completion, std::string& error);
/** Apply the same target-key mapping in the editor and invited render service. */
std::string quantizePitchProfileToKey(PitchProfile&, const ProjectState&);
}
