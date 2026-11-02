/** F71 isolated scanner. Bounds: 512 candidates, 8192 visited entries, 32 levels,
 * ten seconds per child and 120 seconds overall. Bundles are candidates, not
 * directories to crawl. Worker never touches engine/song state or user caches. */
#include <engine/PluginScan.h>
#include <common/AppPaths.h>
#include <chrono>

namespace MusiqueBox {
namespace {
using Clock = std::chrono::steady_clock;
/** Iterative traversal bounds directory work and refuses links/junctions. */
bool candidates(const juce::StringArray& roots, bool folders, juce::StringArray& found,
    const std::function<bool()>& stopped, std::string& error) {
    std::vector<std::pair<juce::File, int>> pending;
    for (const auto& root : roots) pending.emplace_back(juce::File(root), 0);
    size_t visited = 0;
    while (!pending.empty()) {
        auto [file, depth] = pending.back(); pending.pop_back();
        if (++visited > 8192 || depth > 32 || stopped()) { error = "Plugin discovery cancelled or exceeded 8192 entries, 32 levels or 120 seconds."; return false; }
        if (file.isSymbolicLink()) continue;
        if (file.hasFileExtension("vst3;clap") && file.exists()) {
            found.addIfNotAlreadyThere(file.getFullPathName());
            if (found.size() > 512) { error = "Plugin scan exceeds 512 candidates."; return false; }
        } else if (folders && file.isDirectory()) {
            for (const auto& child : juce::RangedDirectoryIterator(file, false, "*", juce::File::findFilesAndDirectories)) {
                if (pending.size() + visited >= 8192 || stopped()) { error = "Plugin discovery limit or cancellation reached."; return false; }
                pending.emplace_back(child.getFile(), depth + 1);
            }
        }
    }
    return true;
}
/** Child output is not piped, so it cannot block on a full pipe. Deadline never resets. */
bool scanOne(const juce::File& exe, const juce::String& path, const juce::File& output,
    const std::function<bool()>& stopped, juce::KnownPluginList& list, std::string& error) {
    juce::ChildProcess child;
    if (!child.start(juce::StringArray{exe.getFullPathName(), "--scan-single-plugin", path, output.getFullPathName()}, 0)) {
        error = "Could not start isolated plugin scanner."; return false;
    }
    const auto deadline = Clock::now() + std::chrono::seconds(10);
    while (child.isRunning()) {
        if (stopped() || Clock::now() >= deadline) {
            child.kill(); error = "Plugin scanner cancelled or exceeded 10 seconds: " + path.toStdString(); return false;
        }
        juce::Thread::sleep(20);
    }
    if (child.getExitCode() != 0 || !output.existsAsFile() || output.getSize() > 4 * 1024 * 1024) {
        error = "Plugin scanner failed (exit " + std::to_string(child.getExitCode())
            + ", descriptor bytes " + std::to_string(output.getSize()) + "): " + path.toStdString(); return false;
    }
    auto xml = juce::XmlDocument::parse(output);
    if (!xml) { error = "Plugin scanner returned malformed XML: " + path.toStdString(); return false; }
    juce::KnownPluginList one; one.recreateFromXml(*xml);
    if (one.getNumTypes() == 0) { error = "Plugin scanner returned no types: " + path.toStdString(); return false; }
    for (const auto& d : one.getTypes()) list.addType(d);
    return true;
}
}
bool scanPluginCandidates(const juce::StringArray& roots, bool folders, const juce::StringArray& excluded,
    const juce::File& executable, std::function<bool()> cancelled, std::string& error, std::string& result) {
    const auto deadline = Clock::now() + std::chrono::seconds(120);
    auto stopped = [&] { return cancelled() || Clock::now() >= deadline; };
    auto folder = toccoApplicationDataDirectory().getChildFile("scan-staging").getChildFile(juce::Uuid().toString());
    struct Cleanup { juce::File folder; ~Cleanup() { folder.deleteRecursively(); } } cleanup{folder};
    try {
        if (!folder.createDirectory()) { error = "Cannot stage isolated plugin scan."; return false; }
        juce::StringArray found; if (!candidates(roots, folders, found, stopped, error)) return false;
        juce::KnownPluginList list; juce::Array<juce::var> failed;
        for (const auto& path : found) if (!excluded.contains(path)) {
            if (stopped()) { error = "Plugin scan cancelled or exceeded 120 seconds."; return false; }
            std::string why;
            if (!scanOne(executable, path, folder.getChildFile(juce::Uuid().toString() + ".xml"), stopped, list, why)) {
                juce::var row(new juce::DynamicObject()); row.getDynamicObject()->setProperty("path", path);
                row.getDynamicObject()->setProperty("reason", juce::String(why)); failed.add(row);
            }
        }
        if (stopped()) { error = "Plugin scan cancelled or exceeded 120 seconds."; return false; }
        juce::var data(new juce::DynamicObject());
        data.getDynamicObject()->setProperty("xml", list.createXml()->toString()); data.getDynamicObject()->setProperty("failures", failed);
        result = juce::JSON::toString(data).toStdString(); return true;
    } catch (const std::exception& e) { error = std::string("Plugin scan failed: ") + e.what(); return false; }
}
}
