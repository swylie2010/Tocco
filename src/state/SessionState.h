#pragma once

#include <juce_core/juce_core.h>
#include <string>

namespace MusiqueBox {

struct SessionState {
    std::string projectPath;
    double playheadBeat{0.0};
    float pixelsPerBeat{15.0f};
    float scrollX{0.0f};
    std::string activeTrackId;
    bool loopBrowserVisible{true};
    bool mixerVisible{false};
    bool listenVisible{false};
    bool tempoLaneVisible{false};
};

juce::File getLastSessionFile();
bool saveSessionStateFile(const juce::File& file, const SessionState& state, std::string& outError);
bool loadSessionStateFile(const juce::File& file, SessionState& state, std::string& outError);

bool isTemplateProjectPath(const std::string& path);
std::string recentProjectDisplayName(const std::string& path);
std::string recentProjectPathFromDisplay(const std::string& displayName);

} // namespace MusiqueBox
