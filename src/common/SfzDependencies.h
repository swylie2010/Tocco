#pragma once
/*
    Which sample files an .sfz instrument needs, so a project can own, copy,
    archive and relink them.

    F64: the sample names come from parseSfzText, the same reader the player
    uses. Before F64 this file scanned line by line on its own, so the two
    could disagree -- e.g. a <control> default_path, or a block comment
    around an unused region, would make the player and the archive name
    different files. One reader means one answer.
*/
#include <common/SfzDocument.h>
#include <juce_core/juce_core.h>
#include <set>
#include <vector>

namespace MusiqueBox {

struct SfzSampleDependency {
    std::string relativePath;
    juce::File source;
};

/** Refuses a path that could reach outside the instrument's own folder. */
inline bool sfzDependencyPathIsContained(const juce::String& relative)
{
    return relative.isNotEmpty() && !relative.contains("..") && !relative.containsChar(':')
        && !relative.startsWithChar('/') && !juce::File::isAbsolutePath(relative);
}

/** The file must exist inside the folder, reached through no linked folder.
 *  Returns an empty string when it is fine, otherwise the reason. */
inline std::string sfzDependencyFileProblem(const juce::File& parent, const juce::File& file,
                                            const std::string& relative)
{
    if (!file.isAChildOf(parent) || !file.existsAsFile())
        return "SFZ sample file is missing: '" + relative + "'.";
    for (auto walk = file; walk != parent; walk = walk.getParentDirectory())
        if (walk.isSymbolicLink())
            return "SFZ sample path contains a linked file or folder: '" + relative + "'.";
    return {};
}

/** Adds one region's sample; false with `error` when it must be refused. */
inline bool addSfzDependency(const juce::File& parent, const std::string& path,
                             std::set<std::string>& seen,
                             std::vector<SfzSampleDependency>& dependencies, std::string& error)
{
    const auto relative = juce::String(path).replaceCharacter('\\', '/');
    if (!sfzDependencyPathIsContained(relative)) {
        error = "SFZ sample path leaves its instrument folder: '" + path + "'.";
        return false;
    }
    if (!seen.insert(relative.toStdString()).second) return true;
    const auto file = parent.getChildFile(relative);
    error = sfzDependencyFileProblem(parent, file, relative.toStdString());
    if (!error.empty()) return false;
    dependencies.push_back({relative.toStdString(), file});
    if (dependencies.size() > 4096) {
        error = "SFZ index references more than 4096 sample files.";
        return false;
    }
    return true;
}

/** Every distinct sample the instrument at `index` plays.
 *  Side effects: reads the .sfz (at most 16 MiB) and checks each sample
 *  exists. Message thread / worker only, never the audio thread. */
inline bool collectSfzSampleDependencies(const juce::File& index,
                                         std::vector<SfzSampleDependency>& dependencies,
                                         std::string& error)
{
    dependencies.clear();
    error.clear();
    if (!index.existsAsFile() || index.isSymbolicLink() || index.getSize() > 16 * 1024 * 1024) {
        error = "SFZ index is missing, linked, or exceeds 16 MiB: '"
            + index.getFullPathName().toStdString() + "'.";
        return false;
    }
    const auto doc = parseSfzText(index.loadFileAsString().toStdString());
    const auto parent = index.getParentDirectory();
    std::set<std::string> seen;
    for (const auto& region : doc.regions) {
        const auto sample = region.opcodes.find("sample");
        if (sample == region.opcodes.end() || sample->second.empty()) continue;
        if (!addSfzDependency(parent, doc.defaultPath + sample->second, seen, dependencies, error))
            return false;
    }
    if (dependencies.empty()) {
        error = "SFZ index has no supported sample= paths: '"
            + index.getFullPathName().toStdString() + "'.";
        return false;
    }
    return true;
}

} // namespace MusiqueBox
