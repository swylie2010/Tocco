#pragma once
/* F77: bounded, versioned movie metadata shared by project files and agent queries. */
#include "MovieModel.h"
#include <juce_core/juce_core.h>
#include <cmath>
namespace MusiqueBox {
/** Validate metadata without touching disk; decoding and identity checks belong to workers. */
inline std::string movieMetadataError(const MovieReference& m) {
    if (m.path.empty()) return {};
    if (juce::File::isAbsolutePath(juce::String(m.path)) || m.path.find("..") != std::string::npos)
        return "Movie reference must stay inside the project folder.";
    if (m.path.size() > 4096 || m.identity.size() != 64) return "Movie path or identity is invalid.";
    for (char c : m.identity) if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return "Movie identity is invalid.";
    if (!std::isfinite(m.durationSeconds) || m.durationSeconds <= 0 || m.durationSeconds > 86400)
        return "Movie duration must be between zero and 24 hours.";
    if (!std::isfinite(m.offsetSeconds) || std::abs(m.offsetSeconds) > 86400) return "Movie offset exceeds 24 hours.";
    if (m.width <= 0 || m.height <= 0 || m.width > 4096 || m.height > 4096) return "Movie dimensions exceed 4096 pixels.";
    if (!std::isfinite(m.frameRate) || m.frameRate <= 0 || m.frameRate > 240) return "Movie frame rate is invalid.";
    if (!m.usesPresentationTimestamps) return "Movie requires presentation timestamps.";
    return {};
}
/** Stable JSON representation; no media bytes are embedded in the song. */
inline juce::var serializeMovie(const MovieReference& m) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("schema", 1); o->setProperty("path", juce::String(m.path));
    o->setProperty("identity", juce::String(m.identity)); o->setProperty("duration_seconds", m.durationSeconds);
    o->setProperty("offset_seconds", m.offsetSeconds); o->setProperty("frame_rate", m.frameRate);
    o->setProperty("width", m.width); o->setProperty("height", m.height);
    o->setProperty("has_audio", m.hasAudio); o->setProperty("presentation_timestamps", m.usesPresentationTimestamps);
    return juce::var(o.get());
}
/** Old projects have no movie. Unknown schemas fail instead of losing a reference. */
inline bool deserializeMovie(const juce::var& v, MovieReference& m, std::string& error) {
    m = {};
    if (v.isVoid()) return true;
    if (!v.isObject() || static_cast<int>(v["schema"]) != 1) { error = "Unsupported movie metadata schema."; return false; }
    if (!v["path"].isString() || !v["identity"].isString() || !v["has_audio"].isBool()
        || !v["presentation_timestamps"].isBool()) { error = "Invalid movie metadata types."; return false; }
    for (const char* key : {"duration_seconds", "offset_seconds", "frame_rate", "width", "height"})
        if (!v[key].isInt() && !v[key].isInt64() && !v[key].isDouble()) { error = "Invalid numeric movie metadata."; return false; }
    m.path = v["path"].toString().toStdString(); m.identity = v["identity"].toString().toStdString();
    m.durationSeconds = static_cast<double>(v["duration_seconds"]); m.offsetSeconds = static_cast<double>(v["offset_seconds"]);
    m.frameRate = static_cast<double>(v["frame_rate"]); m.width = static_cast<int>(v["width"]); m.height = static_cast<int>(v["height"]);
    m.hasAudio = static_cast<bool>(v["has_audio"]); m.usesPresentationTimestamps = static_cast<bool>(v["presentation_timestamps"]);
    error = movieMetadataError(m); return error.empty();
}
}
