/** All hashing runs in invited preview/verification jobs. Streaming SHA-256 is
 * bounded to 4096 files / 2 GiB and never decodes the user's source recordings. */
#include <agent/CollaborationFingerprint.h>
#include <agent/FocusedMusicalContext.h>
#include <state/PathUtils.h>
#include <common/SfzDependencies.h>
#include <juce_cryptography/juce_cryptography.h>
#include <set>
#include <chrono>

namespace MusiqueBox {
namespace {
/** SHA256 pulls through this stream; the total byte/time limits do not reset. */
class FingerprintStream final : public juce::InputStream {
public:
    FingerprintStream(const juce::File& file, std::chrono::steady_clock::time_point end)
        : source(file), length(file.getSize()), deadline(end) {}
    juce::FileInputStream source;
    juce::int64 length;
    bool expired = false;
    std::chrono::steady_clock::time_point deadline;
    juce::int64 getTotalLength() override { return length; }
    juce::int64 getPosition() override { return source.getPosition(); }
    bool setPosition(juce::int64 position) override { return source.setPosition(position); }
    bool isExhausted() override { return expired || source.isExhausted(); }
    int read(void* data, int bytes) override {
        if (std::chrono::steady_clock::now() >= deadline) { expired = true; return 0; }
        return source.read(data, static_cast<int>(std::min<juce::int64>(bytes, length - source.getPosition())));
    }
};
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
/** Traverse a bundle deterministically through its sorted set of named files. */
bool addBundle(const juce::File& path, std::set<juce::String>& paths, std::string& error) {
    if (path.isSymbolicLink()) { error = "Plugin bundle symlink is not supported."; return false; }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    std::vector<std::pair<juce::File, int>> directories{{path, 0}};
    size_t visited = 0, files = 0;
    while (!directories.empty()) {
        auto [directory, depth] = directories.back(); directories.pop_back();
        for (const auto& item : juce::RangedDirectoryIterator(directory, false, "*", juce::File::findFilesAndDirectories)) {
            const auto child = item.getFile();
            if (++visited > 8192 || depth >= 32 || std::chrono::steady_clock::now() > deadline) {
                error = "Plugin bundle traversal exceeds 8192 entries, 32 levels or 5 seconds."; return false;
            }
            if (child.isSymbolicLink()) { error = "Plugin bundle symlink is not supported."; return false; }
            if (child.isDirectory()) directories.emplace_back(child, depth + 1);
            else { ++files; if (!addFile(child, paths, error)) return false; }
        }
    }
    if (files == 0) { error = "Plugin bundle contains no readable files."; return false; }
    return true;
}
/** Explicit resources are identities, never a declaration that unknown assets do not exist. */
juce::File pluginIdentityRoot(const std::string& ref) {
    juce::File path{juce::String(ref)};
    if (!path.isDirectory() && path.hasFileExtension("vst3")) {
        auto parent = path.getParentDirectory();
        for (int depth = 0; depth < 8 && parent != parent.getParentDirectory(); ++depth) {
            if (parent.hasFileExtension("vst3")) return parent;
            parent = parent.getParentDirectory();
        }
    }
    return path;
}
/** Include the enclosing bundle for legacy JUCE descriptors naming its inner DLL. */
bool addPlugin(const InsertEffect& fx, std::set<juce::String>& paths, std::string& error) {
    if (fx.pluginPath.empty() || fx.isBypassed) return true;
    if (fx.pluginAssetPaths.size() > 128) { error = "Plugin dependency manifest exceeds 128 files."; return false; }
    for (const auto& asset : fx.pluginAssetPaths) {
        if (!juce::File::isAbsolutePath(juce::String(asset))) { error = "Plugin dependency must be an absolute file path."; return false; }
        if (!addFile(juce::File(juce::String(asset)), paths, error)) return false;
    }
    auto path = pluginIdentityRoot(fx.pluginPath);
    return path.isDirectory() ? addBundle(path, paths, error) : addFile(path, paths, error);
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
/** Bound verification of the already-rendered audio as well as its source assets. */
bool verifyPinnedFiles(const juce::var& evidence, std::string& error) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    for (const auto* side : {"original", "candidate"}) {
        const juce::String name(side);
        const auto path = evidence.getProperty(name + "_preview_ref", "").toString();
        if (!juce::File::isAbsolutePath(path)) { error = "Comparison preview is unavailable."; return false; }
        juce::File file(path); FingerprintStream stream(file, deadline);
        const auto expected = evidence.getProperty(name + "_file", {}).getProperty("sha256", "").toString();
        if (file.getSize() > 2ll * 1024 * 1024 * 1024 || !stream.source.openedOk()
            || juce::SHA256(stream).toHexString() != expected || stream.expired
            || stream.getPosition() != file.getSize() || stream.source.getStatus().failed()) {
            error = "Comparison preview is missing or corrupt; prepare sound again."; return false;
        }
    }
    return true;
}
}
std::string collaborationSourceFingerprint(const ProjectState& p, std::string& error, FingerprintMemo* memo) {
    try {
        error.clear();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        std::set<juce::String> paths;
        if (!sources(p, paths, error)) return {};
        std::string value = "F71/windows/" + std::to_string(sizeof(void*) * 8) + "/" + focusedSongRevision(p);
        juce::int64 bytes = 0;
        for (const auto& path : paths) {
            juce::File file(path); bytes += file.getSize();
            if (bytes > 2ll * 1024 * 1024 * 1024) { error = "Comparison source fingerprint exceeds 2 GiB."; return {}; }
            const auto name = path.toStdString();
            const juce::int64 written = file.getLastModificationTime().toMilliseconds();
            if (memo != nullptr) {   // N19: the same bytes, seen moments ago in this same job
                const auto seen = memo->files.find(path);
                if (seen != memo->files.end() && seen->second.size == file.getSize() && seen->second.written == written) {
                    value += std::to_string(name.size()) + ":" + name + ":" + std::to_string(file.getSize()) + ":" + seen->second.sha;
                    continue;
                }
            }
            FingerprintStream stream(file, deadline);
            if (!stream.source.openedOk()) { error = "Cannot read comparison source: " + file.getFileName().toStdString(); return {}; }
            // Names are part of identity too: renaming equal bytes may change plugin behavior.
            const auto sha = juce::SHA256(stream).toHexString().toStdString();
            value += std::to_string(name.size()) + ":" + name + ":" + std::to_string(file.getSize()) + ":" + sha;
            if (stream.expired || stream.source.getStatus().failed() || stream.getPosition() != file.getSize()) {
                error = "Comparison source changed, exceeded 10 seconds or could not be read completely."; return {};
            }
            if (memo != nullptr) memo->files[path] = {file.getSize(), written, sha};
        }
        return juce::SHA256(value.data(), value.size()).toHexString().toStdString();
    } catch (...) { error = "Comparison source fingerprint failed."; return {}; }
}
bool freshCollaborationObservation(const ProjectState& p, const juce::var& evidence, std::string& error) {
        if (collaborationUsesPlugins(p) || static_cast<bool>(evidence.getProperty("uses_plugins", false))) {
            const auto created = static_cast<juce::int64>(evidence.getProperty("rendered_at_ms", juce::int64(0)));
            const auto age = juce::Time::getCurrentTime().toMilliseconds() - created;
            if (created <= 0 || age < 0 || age > 120000) {
                error = "Plugin comparison is non-reproducible: prepare a fresh rendered comparison before Keep (120-second window)."; return false;
            }
        }
    return true;
}
bool validateCollaborationEvidence(const ProjectState& p, const juce::var& evidence, std::string& error,
    const ProjectState* candidate) {
    try {
        if (!freshCollaborationObservation(p, evidence, error)) return false;
        const auto actual = collaborationSourceFingerprint(p, error);
        if (actual.empty()) return false;
        if (actual != evidence.getProperty("source_fingerprint", "").toString().toStdString()) {
            error = "Comparison is stale: source recording, instrument, tuning or processing changed."; return false;
        }
        if (candidate) {
            const auto identity = collaborationSourceFingerprint(*candidate, error);
            if (identity.empty()) return false;
            if (identity != evidence.getProperty("candidate_fingerprint", "").toString().toStdString()) {
                error = "Comparison is stale: candidate state or dependencies changed."; return false;
            }
        }
        return verifyPinnedFiles(evidence, error) && freshCollaborationObservation(p, evidence, error);
    } catch (...) { error = "Comparison preview verification failed while reading its files."; return false; }
}
bool collaborationUsesPlugins(const ProjectState& p) {
    auto uses = [](const auto& inserts) {
        return std::any_of(inserts.begin(), inserts.end(), [](const InsertEffect& fx) {
            return fx.type == EffectType::VstPlugin && !fx.isBypassed;
        });
    };
    if (uses(p.masterInserts)) return true;
    for (const auto& track : p.tracks) if (uses(track.inserts)) return true;
    return false;
}
}
