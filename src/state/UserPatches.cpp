/**
 * UserPatches -- see the header for what a saved patch is and why it lives where it does.
 * Flow of saveTrackAsPatch: check the name -> check the track can be saved ->
 * describe its instrument -> list its effects -> list the files it needs (refuse if
 * any is missing) -> write the document beside its final name, then swap it in.
 */
#include <state/UserPatches.h>

#include <common/AppPaths.h>
#include <common/SfzDependencies.h>
#include <state/PathUtils.h>

#include <cctype>

namespace MusiqueBox {

namespace {

constexpr int kMaxNameLength = 60;

/** The installed presets folder the instrument command reads (song folder first, then the program's). */
juce::File shippedPresetFolder(const ProjectState& project) {
    const auto root = project.projectFilePath.empty() ? juce::File::getCurrentWorkingDirectory()
                                                      : juce::File(project.projectFilePath).getParentDirectory();
    const auto here = root.getChildFile("assets/presets");
    if (here.isDirectory()) return here;
    return juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getChildFile("assets/presets");
}

/** True when a shipped instrument is already called `name` (any case): the menu and
 *  the agent find instruments by name, so a second one would be unreachable. */
bool shippedNameTaken(const ProjectState& project, const juce::String& name) {
    for (const auto& file : shippedPresetFolder(project).findChildFiles(juce::File::findFiles, false, "*.json"))
        if (juce::JSON::parse(file)["name"].toString().equalsIgnoreCase(name)) return true;
    return false;
}

const InsertEffect* instrumentPlugin(const Track& track) {
    for (const auto& fx : track.inserts)
        if (fx.type == EffectType::VstPlugin && fx.isInstrument) return &fx;
    return nullptr;
}

/** The instrument half of the document: which sound, and its envelope. */
void describeInstrument(const Track& track, juce::DynamicObject& doc) {
    if (const auto* plugin = instrumentPlugin(track)) {
        doc.setProperty("type", "vst");
        doc.setProperty("plugin_name", juce::String(plugin->pluginName));
        doc.setProperty("plugin_path", juce::String(plugin->pluginPath));
        doc.setProperty("state_base64", juce::String(plugin->stateBase64));
        return;
    }
    doc.setProperty("type", track.sfzPath.empty() ? "synth" : "sfz");
    if (!track.sfzPath.empty()) doc.setProperty("sfz_path", juce::String(track.sfzPath));
    doc.setProperty("wave_shape", track.synthWaveShape);
    doc.setProperty("attack", track.synthAttack); doc.setProperty("decay", track.synthDecay);
    doc.setProperty("sustain", track.synthSustain); doc.setProperty("release", track.synthRelease);
}

juce::var effectJson(const InsertEffect& fx) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();   // owned from the start (R21 s3)
    o->setProperty("type", juce::String(effectTypeToString(fx.type)));
    if (fx.isBypassed) o->setProperty("isBypassed", true);
    juce::DynamicObject::Ptr params = new juce::DynamicObject();
    for (const auto& [id, value] : fx.parameters) params->setProperty(juce::Identifier(id), value);
    o->setProperty("parameters", juce::var(params.get()));
    return juce::var(o.get());
}

/** Every built-in effect, in chain order; "" or the refusal naming an external effect. */
std::string collectEffects(const Track& track, juce::Array<juce::var>& out) {
    for (const auto& fx : track.inserts) {
        if (fx.type == EffectType::VstPlugin && fx.isInstrument) continue;
        if (fx.type == EffectType::VstPlugin)
            return "'" + (fx.pluginName.empty() ? fx.pluginPath : fx.pluginName) + "' is an external plugin effect. "
                   "A saved patch carries only Tocco's built-in effects -- remove or replace it, then save again.";
        out.add(effectJson(fx));
    }
    return {};
}

/** The .sfz and every recording it names, project-relative where they were. "" or why not. */
std::string collectDependencies(const Track& track, const ProjectState& project, juce::Array<juce::var>& out) {
    if (track.sfzPath.empty() || instrumentPlugin(track) != nullptr) return {};
    const auto sfz = resolveAssetPath(track.sfzPath, project);
    if (!sfz.existsAsFile()) return "The instrument file '" + track.sfzPath + "' is missing, so this sound cannot be saved. "
                                    "Relink it from the song's missing-files list first.";
    std::vector<SfzSampleDependency> samples; std::string reason;
    if (!collectSfzSampleDependencies(sfz, samples, reason)) return reason + " Nothing was saved.";
    // Recordings are named relative to the .sfz, so each is listed beside it.
    const auto sfzPath = juce::String(track.sfzPath).replaceCharacter('\\', '/');
    out.add(sfzPath);
    const auto base = sfzPath.upToLastOccurrenceOf("/", true, false);
    for (const auto& s : samples) out.add(base + juce::String(s.relativePath).replaceCharacter('\\', '/'));
    return {};
}

std::string checkName(const std::string& name, const ProjectState& project) {
    const auto trimmed = juce::String(name).trim();
    if (trimmed.isEmpty()) return "Give the patch a name.";
    if (trimmed.length() > kMaxNameLength) return "Keep the name under " + std::to_string(kMaxNameLength) + " letters.";
    if (userPatchStem(name).empty()) return "Use at least one letter or digit in the name.";
    if (shippedNameTaken(project, trimmed)) return "'" + trimmed.toStdString() + "' is already a shipped instrument's name; choose another.";
    return {};
}

bool writeBesideThenSwap(const juce::File& target, const juce::String& text, std::string& error) {
    if (!target.getParentDirectory().createDirectory()) { error = "Could not create " + target.getParentDirectory().getFullPathName().toStdString() + "."; return false; }
    const auto temp = target.getSiblingFile(target.getFileName() + ".tmp");
    if (!temp.replaceWithText(text) || !temp.moveFileTo(target)) {
        temp.deleteFile();
        error = "Could not write " + target.getFullPathName().toStdString() + " (is the disk full or the file open?). Nothing was saved.";
        return false;
    }
    return true;
}

} // namespace

juce::File userPatchFolder() { return toccoApplicationDataDirectory().getChildFile("patches"); }

std::string userPatchStem(const std::string& name) {
    std::string out;
    for (char c : juce::String(name).trim().toLowerCase().toStdString()) {
        if (std::isalnum(static_cast<unsigned char>(c))) out += c;
        else if (!out.empty() && out.back() != '_') out += '_';
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    return out;
}

juce::File userPatchFileForKey(const std::string& presetKey) {
    const std::string prefix = kUserPatchPrefix;
    if (presetKey.rfind(prefix, 0) != 0) return {};
    const auto stem = presetKey.substr(prefix.size());
    if (stem.empty() || stem != userPatchStem(stem)) return {};   // only names this module could have made
    return userPatchFolder().getChildFile(stem + ".json");
}

juce::Array<juce::File> userPatchFiles() {
    auto files = userPatchFolder().findChildFiles(juce::File::findFiles, false, "*.json");
    files.sort();
    return files;
}

SavedPatch saveTrackAsPatch(const Track& track, const ProjectState& project, const std::string& name, bool overwrite) {
    SavedPatch out;
    if (track.type != TrackType::Midi && track.type != TrackType::Drummer) { out.error = "Only an instrument track has a sound to save as a patch."; return out; }
    if (out.error = checkName(name, project); !out.error.empty()) return out;
    out.file = userPatchFolder().getChildFile(userPatchStem(name) + ".json");
    out.presetKey = kUserPatchPrefix + userPatchStem(name);
    if (out.file.existsAsFile() && !overwrite) { out.error = "You already have a patch called '" + juce::JSON::parse(out.file)["name"].toString().toStdString() + "'. Choose Replace, or another name."; return out; }
    juce::Array<juce::var> effects, files;
    if (out.error = collectEffects(track, effects); !out.error.empty()) return out;
    if (out.error = collectDependencies(track, project, files); !out.error.empty()) return out;
    juce::DynamicObject::Ptr doc = new juce::DynamicObject();
    doc->setProperty("name", juce::String(name).trim()); doc->setProperty("schema", "tocco.patch/1");
    doc->setProperty("user_patch", true); doc->setProperty("category", "My Patches");
    doc->setProperty("saved_at", juce::Time::getCurrentTime().toISO8601(true));
    describeInstrument(track, *doc);
    doc->setProperty("insertion_trim_db", track.patchTrimDb);
    doc->setProperty("inserts", effects); doc->setProperty("dependencies", files);
    if (!writeBesideThenSwap(out.file, juce::JSON::toString(juce::var(doc.get())), out.error)) return out;
    out.ok = true;
    out.message = "Saved '" + juce::String(name).trim().toStdString() + "' to My Patches: " + std::to_string(effects.size())
                + (effects.size() == 1 ? " effect" : " effects") + ", " + std::to_string(files.size()) + " file(s) it needs.";
    return out;
}

} // namespace MusiqueBox
