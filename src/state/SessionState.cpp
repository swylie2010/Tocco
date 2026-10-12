#include "state/SessionState.h"

#include "engine/AudioEngine.h"
#include "state/PathUtils.h"

#include <algorithm>

namespace MusiqueBox {

namespace {
constexpr const char* kMissingPrefix = "Missing — ";

juce::var toVar(const SessionState& s) {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("schema_version", 1);
    obj->setProperty("project_path", juce::String(s.projectPath));
    obj->setProperty("playhead_beat", s.playheadBeat);
    obj->setProperty("pixels_per_beat", s.pixelsPerBeat);
    obj->setProperty("scroll_x", s.scrollX);
    obj->setProperty("active_track_id", juce::String(s.activeTrackId));
    obj->setProperty("loop_browser_visible", s.loopBrowserVisible);
    obj->setProperty("mixer_visible", s.mixerVisible);
    obj->setProperty("listen_visible", s.listenVisible);
    obj->setProperty("tempo_lane_visible", s.tempoLaneVisible);
    return juce::var(obj.get());
}
}

juce::File getLastSessionFile() {
    return AudioEngine::getAppDataDirectory().getChildFile("last_session.json");
}

bool saveSessionStateFile(const juce::File& file, const SessionState& state, std::string& outError) {
    outError.clear();
    const auto json = juce::JSON::toString(toVar(state));
    const bool ok = writeJobFileAtomically(file.getFullPathName().toStdString(), [&json](const std::string& temp) {
        return juce::File(temp).replaceWithText(json);
    });
    if (!ok) outError = "Could not write session state: " + file.getFullPathName().toStdString();
    return ok;
}

bool loadSessionStateFile(const juce::File& file, SessionState& state, std::string& outError) {
    outError.clear();
    if (!file.existsAsFile()) { outError = "Session state file does not exist"; return false; }
    const auto parsed = juce::JSON::parse(file.loadFileAsString());
    auto* obj = parsed.getDynamicObject();
    if (!obj) { outError = "Session state is not valid JSON"; return false; }
    const int version = static_cast<int>(obj->getProperty("schema_version"));
    if (version != 1) { outError = "Cannot restore session: unsupported schema version " + std::to_string(version); return false; }
    state.projectPath = obj->getProperty("project_path").toString().toStdString();
    state.playheadBeat = std::max(0.0, static_cast<double>(obj->getProperty("playhead_beat")));
    state.pixelsPerBeat = std::clamp(static_cast<float>(obj->getProperty("pixels_per_beat")), 2.0f, 200.0f);
    state.scrollX = std::max(0.0f, static_cast<float>(obj->getProperty("scroll_x")));
    state.activeTrackId = obj->getProperty("active_track_id").toString().toStdString();
    state.loopBrowserVisible = static_cast<bool>(obj->getProperty("loop_browser_visible"));
    state.mixerVisible = static_cast<bool>(obj->getProperty("mixer_visible"));
    state.listenVisible = static_cast<bool>(obj->getProperty("listen_visible"));
    state.tempoLaneVisible = static_cast<bool>(obj->getProperty("tempo_lane_visible"));
    return true;
}

bool isTemplateProjectPath(const std::string& path) {
    auto normalized = juce::File(path).getFullPathName().replaceCharacter('\\', '/').toLowerCase();
    return normalized.contains("/assets/templates/");
}

std::string recentProjectDisplayName(const std::string& path) {
    return juce::File(path).existsAsFile() ? path : std::string(kMissingPrefix) + path;
}

std::string recentProjectPathFromDisplay(const std::string& displayName) {
    return displayName.rfind(kMissingPrefix, 0) == 0 ? displayName.substr(std::char_traits<char>::length(kMissingPrefix)) : displayName;
}

} // namespace MusiqueBox
