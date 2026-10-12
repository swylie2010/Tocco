/** All hashing runs in invited preview/verification jobs. Streaming SHA-256 is
 * bounded to 4096 files / 2 GiB and never decodes the user's source recordings. */
#include <agent/CollaborationFingerprint.h>
#include <agent/FocusedMusicalContext.h>
#include <state/PathUtils.h>
#include <common/SfzDependencies.h>
#include <juce_cryptography/juce_cryptography.h>
#include <set>

namespace MusiqueBox {
namespace {
bool addFile(const juce::File& file, std::set<juce::String>& paths, std::string& error) {
    if (!file.existsAsFile() || file.isSymbolicLink()) {
        error = "Comparison source unavailable: " + file.getFileName().toStdString(); return false;
    }
    if (!paths.insert(file.getFullPathName()).second) return true;
    if (paths.size() > 4096) { error = "Comparison source exceeds 4096 files."; return false; }
    if (file.hasFileExtension("sfz")) {
        std::vector<SfzSampleDependency> dependencies;
        if (!collectSfzSampleDependencies(file, dependencies, error)) return false;
        for (const auto& d : dependencies) if (!addFile(d.source, paths, error)) return false;
    }
    return true;
}
bool addRef(const std::string& ref, const ProjectState& p, std::set<juce::String>& paths, std::string& error) {
    if (ref.empty()) return true;
    const auto file = resolveAssetPath(ref, p);
    if (file == juce::File{}) {
        error = "Comparison source unavailable: " + ref; return false;
    }
    return addFile(file, paths, error);
}
bool addPlugin(const InsertEffect& fx, std::set<juce::String>& paths, std::string& error) {
    if (fx.pluginPath.empty() || fx.isBypassed) return true;
    auto path = juce::File(juce::String(fx.pluginPath));
    if (!path.isDirectory()) return addFile(path, paths, error);
    // Plugin bundles can contain symlinks and uncontrolled trees. Refuse reuse rather than guessing.
    error = "Comparison source fingerprint unavailable for plugin bundle '" + fx.pluginName + "'.";
    return false;
}
bool sources(const ProjectState& p, std::set<juce::String>& paths, std::string& error) {
    for (const auto& track : p.tracks) {
        if (!addRef(track.sfzPath, p, paths, error) || !addRef(track.frozenFileReference, p, paths, error)) return false;
        for (const auto& region : track.regions) {
            if (!addRef(region.fileReference, p, paths, error)) return false;
            for (const auto& take : region.takes) if (!addRef(take.fileReference, p, paths, error)) return false;
        }
        for (const auto& fx : track.inserts) if (!addPlugin(fx, paths, error)) return false;
    }
    for (const auto& fx : p.masterInserts) if (!addPlugin(fx, paths, error)) return false;
    return true;
}
}
std::string collaborationSourceFingerprint(const ProjectState& p, std::string& error) {
    try {
        std::set<juce::String> paths;
        if (!sources(p, paths, error)) return {};
        std::string value = focusedSongRevision(p); juce::int64 bytes = 0;
        for (const auto& path : paths) {
            juce::File file(path); bytes += file.getSize();
            if (bytes > 2ll * 1024 * 1024 * 1024) { error = "Comparison source fingerprint exceeds 2 GiB."; return {}; }
            juce::FileInputStream stream(file);
            if (!stream.openedOk()) { error = "Cannot read comparison source: " + file.getFileName().toStdString(); return {}; }
            value += juce::SHA256(stream).toHexString().toStdString();
            if (stream.getStatus().failed() || stream.getPosition() != file.getSize()) {
                error = "Comparison source changed or could not be read completely."; return {};
            }
        }
        return juce::SHA256(value.data(), value.size()).toHexString().toStdString();
    } catch (...) { error = "Comparison source fingerprint failed."; return {}; }
}
bool validateCollaborationEvidence(const ProjectState& p, const juce::var& evidence, std::string& error) {
    try {
        const auto actual = collaborationSourceFingerprint(p, error);
        if (actual.empty()) return false;
        if (actual != evidence.getProperty("source_fingerprint", "").toString().toStdString()) {
            error = "Comparison is stale: source recording, instrument, tuning or processing changed."; return false;
        }
        for (const auto* side : {"original", "candidate"}) {
            const juce::String name(side);
            const auto path = evidence.getProperty(name + "_preview_ref", "").toString();
            if (!juce::File::isAbsolutePath(path)) { error = "Comparison preview is unavailable."; return false; }
            juce::File file(path); juce::FileInputStream stream(file);
            const auto expected = evidence.getProperty(name + "_file", {}).getProperty("sha256", "").toString();
            if (!stream.openedOk() || juce::SHA256(stream).toHexString() != expected) {
                error = "Comparison preview is missing or corrupt; prepare sound again."; return false;
            }
        }
        return true;
    } catch (...) { error = "Comparison preview verification failed while reading its files."; return false; }
}
}
