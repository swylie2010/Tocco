/**
 * GuitarRigs.cpp -- F70: reading, offering, choosing, switching and saving rigs.
 * See GuitarRigs.h for what a rig is and why it is built from ordinary inserts.
 */
#include <state/GuitarRigs.h>

#include <common/AppPaths.h>
#include <engine/AudioEngine.h>
#include <engine/GuitarAmp.h>
#include <state/EffectMetadata.h>
#include <state/EffectPresetCommands.h>

#include <algorithm>
#include <cmath>
#include <set>

namespace MusiqueBox {

namespace {

constexpr int kMaxRigNameLength = 60;
constexpr const char* kRigSchema = "tocco.rig/1";

const std::vector<std::string>& pathFamilies() {
    static const std::vector<std::string> families = {
        "guitar_clean", "guitar_edge", "guitar_high_gain", "bass_clean", "bass_warm", "bass_driven", "custom"};
    return families;
}

/** Which effects may sit in which stage -- so a file cannot call a reverb its "amp". */
bool stageAllows(const std::string& stage, EffectType type) {
    if (stage == "gate") return type == EffectType::Gate || type == EffectType::Pedalboard;
    if (stage == "drive") return type == EffectType::Pedalboard || type == EffectType::Saturation;
    if (stage == "comp") return type == EffectType::Compressor;
    if (stage == "amp") return type == EffectType::AmpSim;
    if (stage == "mod") return type == EffectType::Chorus || type == EffectType::ModulationDelay || type == EffectType::Pedalboard;
    if (stage == "delay") return type == EffectType::Delay;
    if (stage == "reverb") return type == EffectType::Reverb;
    return false;
}

bool contains(const std::vector<std::string>& list, const std::string& value) {
    return std::find(list.begin(), list.end(), value) != list.end();
}

/** Each parameter id must be one EffectMetadata knows, in range -- refused by name. */
bool readStageParameters(const juce::var& params, const std::string& where, RigStageDoc& out, std::string& error) {
    const auto* obj = params.getDynamicObject();
    if (obj == nullptr) return true;
    for (const auto& property : obj->getProperties()) {
        const std::string id = property.name.toString().toStdString();
        const float value = static_cast<float>(property.value);
        if (id == "bypassed") continue;              // on/off is the stage's "enabled"
        std::string why;
        if (!std::isfinite(value)) why = "'" + id + "' is not a number.";
        else if (!validateEffectParamValue(out.effect.type, id, value, &why)) { if (why.empty()) why = "'" + id + "' is out of range."; }
        else { out.effect.parameters[id] = value; continue; }
        error = where + "stage '" + out.stage + "': " + why;
        return false;
    }
    return true;
}

/** Reads one stage object: its name, which effect, on or off, and its settings. */
bool readStage(const juce::var& v, const std::string& rigName, RigStageDoc& out, std::string& error) {
    const std::string where = "Rig '" + rigName + "': ";
    out.stage = v.getProperty("stage", "").toString().toStdString();
    if (!contains(rigStageNames(), out.stage)) { error = where + "a stage is named '" + out.stage + "'; stages are gate, drive, comp, amp, mod, delay, reverb."; return false; }
    juce::DynamicObject::Ptr typeOnly = new juce::DynamicObject();
    typeOnly->setProperty("type", v.getProperty("type", ""));
    if (!parseInsertEffectFromJson(juce::var(typeOnly.get()), out.effect)) { error = where + "stage '" + out.stage + "' is a '" + v.getProperty("type", "").toString().toStdString() + "', which Tocco does not have."; return false; }
    if (!stageAllows(out.stage, out.effect.type)) { error = where + "stage '" + out.stage + "' cannot be a " + effectTypeName(out.effect.type) + "."; return false; }
    if (!readStageParameters(v.getProperty("parameters", juce::var()), where, out, error)) return false;
    out.enabled = static_cast<bool>(v.getProperty("enabled", true));
    out.effect.isBypassed = !out.enabled;
    return true;
}

bool readHeader(const juce::DynamicObject& obj, const juce::File& file, RigDoc& out, std::string& error) {
    const std::string where = file.getFileName().toStdString() + ": ";
    if (obj.getProperty("schema").toString() != kRigSchema) { error = where + "not a Tocco rig (schema should be " + kRigSchema + ")."; return false; }
    out.name = obj.getProperty("name").toString().trim().toStdString();
    out.family = obj.getProperty("family").toString().toStdString();
    out.pathFamily = obj.getProperty("path").toString().toStdString();
    out.description = obj.getProperty("description").toString().toStdString();
    if (out.name.empty()) { error = where + "the rig has no name."; return false; }
    if (out.family != "guitar" && out.family != "bass") { error = where + "family must be guitar or bass."; return false; }
    if (!contains(pathFamilies(), out.pathFamily)) { error = where + "path '" + out.pathFamily + "' is not one Tocco knows."; return false; }
    return true;
}

bool readStages(const juce::var& stages, RigDoc& out, std::string& error) {
    const auto* list = stages.getArray();
    if (list == nullptr || list->isEmpty() || list->size() > TrackDsp::kMaxPluginsPerTrack) {
        error = "Rig '" + out.name + "' needs 1 to 8 stages."; return false;
    }
    std::set<std::string> seen;
    for (const auto& v : *list) {
        RigStageDoc stage;
        if (!readStage(v, out.name, stage, error)) return false;
        if (!seen.insert(stage.stage).second) { error = "Rig '" + out.name + "' has two '" + stage.stage + "' stages."; return false; }
        out.stages.push_back(std::move(stage));
    }
    return true;
}

bool sameNumber(float a, float b) { return std::abs(a - b) <= 1e-4f * std::max(1.0f, std::abs(a)); }

/** Does the track's insert still say what the file's stage says? */
bool stageMatches(const RigStageDoc& doc, const InsertEffect& fx) {
    if (doc.stage != fx.rigStage || doc.effect.type != fx.type || doc.enabled == fx.isBypassed) return false;
    for (const auto& meta : getEffectParamMetadata(fx.type)) {
        float want = 0.0f, have = 0.0f;
        readInsertParameter(doc.effect, meta.id, want);
        readInsertParameter(fx, meta.id, have);
        if (!sameNumber(want, have)) return false;
    }
    return true;
}

std::string checkRigName(const std::string& name, const ProjectState& project) {
    const auto trimmed = juce::String(name).trim();
    if (trimmed.isEmpty()) return "Give the rig a name.";
    if (trimmed.length() > kMaxRigNameLength) return "Keep the name under " + std::to_string(kMaxRigNameLength) + " letters.";
    if (userRigStem(name).empty()) return "Use at least one letter or digit in the name.";
    for (const auto& rig : rigCatalogue(project))
        if (!rig.isUser && juce::String(rig.name).equalsIgnoreCase(trimmed))
            return "'" + trimmed.toStdString() + "' is a rig that comes with Tocco; choose another name.";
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

/** Every stable parameter of `fx`, read the way the engine reads it -- a saved rig is complete. */
juce::var parametersVar(const InsertEffect& fx) {
    juce::DynamicObject::Ptr params = new juce::DynamicObject();
    for (const auto& meta : getEffectParamMetadata(fx.type)) {
        float value = meta.defaultValue;
        readInsertParameter(fx, meta.id, value);
        params->setProperty(juce::Identifier(meta.id), value);
    }
    return juce::var(params.get());
}

juce::var stageVar(const InsertEffect& fx, bool withIds) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("stage", juce::String(fx.rigStage));
    o->setProperty("type", juce::String(effectTypeName(fx.type)));
    o->setProperty("enabled", !fx.isBypassed);
    if (withIds) o->setProperty("effect_id", juce::String(fx.id));
    if (fx.type == EffectType::AmpSim) {
        float model = 0.0f, cab = -1.0f;
        readInsertParameter(fx, "amp_model", model);
        readInsertParameter(fx, "cab_model", cab);
        o->setProperty("amp", juce::String(rig::ampModelName(static_cast<int>(std::lround(model)))));
        o->setProperty("cabinet", cab < 0.0f ? juce::String("Matches the amp") : juce::String(rig::cabModelName(static_cast<int>(std::lround(cab)))));
    }
    o->setProperty("parameters", parametersVar(fx));
    return juce::var(o.get());
}

/** guitar or bass, from the amp the rig uses (a rig with no amp is called guitar). */
std::string familyOf(const Track& track) {
    for (const auto* fx : rigStagesOf(track)) {
        if (fx->type != EffectType::AmpSim) continue;
        float model = 0.0f;
        readInsertParameter(*fx, "amp_model", model);
        return rig::isBassModel(static_cast<int>(std::lround(model))) ? "bass" : "guitar";
    }
    return "guitar";
}

juce::String rigDocumentText(const Track& track, const std::string& name) {
    juce::DynamicObject::Ptr doc = new juce::DynamicObject();
    doc->setProperty("schema", kRigSchema);
    doc->setProperty("name", juce::String(name).trim());
    doc->setProperty("family", juce::String(familyOf(track)));
    doc->setProperty("path", "custom");
    doc->setProperty("description", "Saved from the track '" + juce::String(track.name) + "'.");
    doc->setProperty("saved_at", juce::Time::getCurrentTime().toISO8601(true));
    juce::Array<juce::var> stages;
    for (const auto* fx : rigStagesOf(track)) stages.add(stageVar(*fx, false));
    doc->setProperty("stages", stages);
    return juce::JSON::toString(juce::var(doc.get()), false);
}

Track* rigTrack(ProjectState& project, const std::string& trackId, std::string& error) {
    Track* track = findTrack(project, trackId);
    if (track == nullptr) { error = "Track '" + trackId + "' does not exist."; return nullptr; }
    if (track->type != TrackType::Audio) {
        error = "A rig goes on an audio track (the kind a guitar or bass is plugged into); '" + track->name + "' is not one.";
        return nullptr;
    }
    if (isTrackFrozenRefusal(*track, error)) return nullptr;
    return track;
}

} // namespace

const std::vector<std::string>& rigStageNames() {
    static const std::vector<std::string> names = {"gate", "drive", "comp", "amp", "mod", "delay", "reverb"};
    return names;
}

juce::File shippedRigFolder(const ProjectState& project) { return findAssetsSubDir(project.projectFilePath, "rigs"); }
juce::File userRigFolder() { return toccoApplicationDataDirectory().getChildFile("rigs"); }

std::string userRigStem(const std::string& name) {
    std::string out;
    for (char c : juce::String(name).trim().toLowerCase().toStdString()) {
        if (std::isalnum(static_cast<unsigned char>(c))) out += c;
        else if (!out.empty() && out.back() != '_') out += '_';
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    return out;
}

bool readRigFile(const juce::File& file, RigDoc& out, std::string& error) {
    try {
        const juce::var parsed = juce::JSON::parse(file.loadFileAsString());
        const auto* obj = parsed.getDynamicObject();
        if (obj == nullptr) { error = file.getFileName().toStdString() + ": not readable JSON."; return false; }
        out = RigDoc{};
        out.file = file;
        if (!readHeader(*obj, file, out, error)) return false;
        return readStages(obj->getProperty("stages"), out, error);
    } catch (const std::exception& e) {
        error = file.getFileName().toStdString() + ": " + e.what();
        return false;
    }
}

std::vector<RigDoc> rigCatalogue(const ProjectState& project, std::vector<std::string>* problems) {
    std::vector<RigDoc> shipped, mine;
    auto readAll = [&](const juce::File& folder, bool isUser, std::vector<RigDoc>& into) {
        auto files = folder.findChildFiles(juce::File::findFiles, false, "*.json");
        files.sort();
        for (const auto& f : files) {
            RigDoc doc; std::string error;
            if (!readRigFile(f, doc, error)) { if (problems) problems->push_back(error); continue; }
            doc.isUser = isUser;
            const auto stem = f.getFileNameWithoutExtension().toStdString();
            doc.key = isUser ? kUserRigPrefix + stem : stem;
            into.push_back(std::move(doc));
        }
    };
    readAll(shippedRigFolder(project), false, shipped);
    readAll(userRigFolder(), true, mine);
    std::stable_sort(shipped.begin(), shipped.end(), [](const RigDoc& a, const RigDoc& b) { return a.family > b.family; });
    shipped.insert(shipped.end(), mine.begin(), mine.end());
    return shipped;
}

const RigDoc* findRig(const std::vector<RigDoc>& catalogue, const std::string& nameOrKey) {
    for (const auto& rig : catalogue) if (rig.key == nameOrKey) return &rig;
    for (const auto& rig : catalogue) if (juce::String(rig.name).equalsIgnoreCase(juce::String(nameOrKey).trim())) return &rig;
    return nullptr;
}

std::vector<const InsertEffect*> rigStagesOf(const Track& track) {
    std::vector<const InsertEffect*> stages;
    for (const auto& fx : track.inserts) if (!fx.ownerRig.empty()) stages.push_back(&fx);
    return stages;
}

std::string rigStageEffectId(const Track& track, const std::string& stage) {
    for (const auto* fx : rigStagesOf(track)) if (fx->rigStage == stage) return fx->id;
    return {};
}

bool rigIsEdited(const Track& track, const std::vector<RigDoc>& catalogue) {
    const auto* doc = track.rigName.empty() ? nullptr : findRig(catalogue, track.rigName);
    if (doc == nullptr) return false;
    const auto stages = rigStagesOf(track);
    if (stages.size() != doc->stages.size()) return true;
    for (size_t i = 0; i < stages.size(); ++i)
        if (!stageMatches(doc->stages[i], *stages[i])) return true;
    return false;
}

RigMonitoringDelay rigMonitoringDelay(const AudioEngine& engine, const std::string& trackId) {
    RigMonitoringDelay d;
    d.sampleRate = engine.getSampleRate();
    d.deviceSamples = engine.getInputLatency() + engine.getOutputLatency();
    d.rigSamples = engine.getTrackInsertLatencySamples(trackId);
    d.deviceKnown = d.deviceSamples > 0 && d.sampleRate > 0.0;
    const auto ms = [&](int samples) { return d.sampleRate > 0.0 ? 1000.0 * samples / d.sampleRate : 0.0; };
    d.totalMs = ms(d.deviceSamples + d.rigSamples);
    const juce::String extra = d.rigSamples > 0
        ? " Plug-in effects on this track add " + juce::String(ms(d.rigSamples), 1) + " ms of it."
        : juce::String(" The rig's own stages add no buffering delay.");
    d.sentence = (d.deviceKnown
        ? "About " + juce::String(d.totalMs, 1) + " ms from string to speaker at this sound card setting." + extra
        : "The sound card has not reported its delay, so the monitoring delay is unknown." + extra).toStdString();
    return d;
}

std::string rigToJson(const Track& track, const std::vector<RigDoc>& catalogue, const AudioEngine& engine) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("track_id", juce::String(track.id));
    o->setProperty("rig_name", juce::String(track.rigName.empty() ? "No rig (clean DI)" : track.rigName));
    const auto* doc = track.rigName.empty() ? nullptr : findRig(catalogue, track.rigName);
    o->setProperty("rig_key", juce::String(doc ? doc->key : std::string(track.rigName.empty() ? kNoRigKey : "")));
    o->setProperty("edited", rigIsEdited(track, catalogue));
    o->setProperty("rig_on", !track.rigBypassed);
    juce::Array<juce::var> stages;
    for (const auto* fx : rigStagesOf(track)) stages.add(stageVar(*fx, true));
    o->setProperty("stages", stages);
    const auto delay = rigMonitoringDelay(engine, track.id);
    o->setProperty("monitoring_delay_ms", delay.deviceKnown ? juce::var(delay.totalMs) : juce::var());
    o->setProperty("monitoring", juce::String(delay.sentence));
    return juce::JSON::toString(juce::var(o.get()), true).toStdString();
}

std::string rigCatalogueToJson(const std::vector<RigDoc>& catalogue) {
    juce::Array<juce::var> list;
    juce::DynamicObject::Ptr none = new juce::DynamicObject();
    none->setProperty("key", kNoRigKey);
    none->setProperty("name", "No rig (clean DI)");
    list.add(juce::var(none.get()));
    for (const auto& rig : catalogue) {
        juce::DynamicObject::Ptr o = new juce::DynamicObject();
        o->setProperty("key", juce::String(rig.key));
        o->setProperty("name", juce::String(rig.name));
        o->setProperty("family", juce::String(rig.family));
        o->setProperty("path", juce::String(rig.pathFamily));
        o->setProperty("description", juce::String(rig.description));
        o->setProperty("yours", rig.isUser);
        juce::StringArray names;
        for (const auto& s : rig.stages) names.add(juce::String(s.stage) + (s.enabled ? "" : " (off)"));
        o->setProperty("stages", names.joinIntoString(" > "));
        list.add(juce::var(o.get()));
    }
    return juce::JSON::toString(juce::var(list), true).toStdString();
}

SavedRig saveTrackRig(const Track& track, const ProjectState& project, const std::string& name, bool overwrite) {
    SavedRig out;
    if (track.type != TrackType::Audio || rigStagesOf(track).empty()) { out.error = "This track has no rig to save. Choose a rig first, then change it."; return out; }
    if (out.error = checkRigName(name, project); !out.error.empty()) return out;
    out.file = userRigFolder().getChildFile(userRigStem(name) + ".json");
    out.key = kUserRigPrefix + userRigStem(name);
    if (out.file.existsAsFile() && !overwrite) { out.error = "You already have a rig called '" + juce::String(name).trim().toStdString() + "'. Choose Replace, or another name."; return out; }
    if (!writeBesideThenSwap(out.file, rigDocumentText(track, name), out.error)) return out;
    out.ok = true;
    out.message = "Saved your rig '" + juce::String(name).trim().toStdString() + "' (" + std::to_string(rigStagesOf(track).size()) + " stages). It is in the rig list on every song.";
    return out;
}

// --- ApplyRigCommand ---------------------------------------------------------

bool ApplyRigCommand::buildStages(ProjectState& project, const RigDoc& rig, std::vector<InsertEffect>& out) {
    for (const auto& stage : rig.stages) {
        InsertEffect fx = stage.effect;
        fx.id = "fx_" + std::to_string(project.nextInsertId++);
        fx.ownerRig = rig.name;
        fx.rigStage = stage.stage;
        fx.isBypassed = !stage.enabled;
        // Every setting written out, read the one way the editor and a saved rig read it, so the
        // engine, the window and "edited?" can never disagree about a setting the file left out.
        for (const auto& meta : getEffectParamMetadata(fx.type)) {
            float value = meta.defaultValue;
            if (!fx.parameters.count(meta.id) && readInsertParameter(fx, meta.id, value)) fx.parameters[meta.id] = value;
        }
        out.push_back(std::move(fx));
    }
    return true;
}

bool ApplyRigCommand::execute(ProjectState& project) {
    Track* track = rigTrack(project, mTrackId, mErrorMsg);
    if (track == nullptr) return false;
    const bool none = mRigKey.empty() || mRigKey == kNoRigKey || juce::String(mRigKey).startsWithIgnoreCase("no rig");
    const auto catalogue = rigCatalogue(project);
    const RigDoc* rig = none ? nullptr : findRig(catalogue, mRigKey);
    if (!none && rig == nullptr) { mErrorMsg = "There is no rig called '" + mRigKey + "'. list_rigs shows them all."; return false; }
    std::vector<InsertEffect> chain;
    if (rig != nullptr) buildStages(project, *rig, chain);
    const size_t rigCount = chain.size();
    for (const auto& fx : track->inserts) if (fx.ownerRig.empty()) chain.push_back(fx);
    if (chain.size() > static_cast<size_t>(TrackDsp::kMaxPluginsPerTrack)) {
        mErrorMsg = "'" + rig->name + "' has " + std::to_string(rigCount) + " stages and this track already has "
                  + std::to_string(chain.size() - rigCount) + " effects of your own; a track holds 8. Remove some of yours first.";
        return false;
    }
    mOldInserts = track->inserts; mOldRigName = track->rigName; mOldBypassed = track->rigBypassed;
    track->inserts = std::move(chain);
    track->rigName = rig ? rig->name : "";
    track->rigBypassed = false;
    if (!syncEngineTracks(project, mEngine, &mErrorMsg)) { undo(project); return false; }
    mSummary = rig ? "Rig '" + rig->name + "' on " + track->name + " (" + std::to_string(rigCount) + " stages)." : "No rig on " + track->name + ": the clean DI sound.";
    return true;
}

bool ApplyRigCommand::undo(ProjectState& project) {
    Track* track = findTrack(project, mTrackId);
    if (track == nullptr) return false;
    track->inserts = mOldInserts;
    track->rigName = mOldRigName;
    track->rigBypassed = mOldBypassed;
    return syncEngineTracks(project, mEngine, &mErrorMsg);
}

// --- SetRigBypassCommand -----------------------------------------------------

bool SetRigBypassCommand::execute(ProjectState& project) {
    Track* track = rigTrack(project, mTrackId, mErrorMsg);
    if (track == nullptr) return false;
    if (rigStagesOf(*track).empty()) { mErrorMsg = "'" + track->name + "' has no rig to switch " + (mBypassed ? "off." : "on."); return false; }
    mOld = track->rigBypassed;
    track->rigBypassed = mBypassed;
    if (!syncEngineTracks(project, mEngine, &mErrorMsg)) { track->rigBypassed = mOld; return false; }
    return true;
}

bool SetRigBypassCommand::undo(ProjectState& project) {
    Track* track = findTrack(project, mTrackId);
    if (track == nullptr) return false;
    track->rigBypassed = mOld;
    return syncEngineTracks(project, mEngine, &mErrorMsg);
}

// --- AddGuitarBassTrackCommand ------------------------------------------------

bool AddGuitarBassTrackCommand::execute(ProjectState& project) {
    mAdd = std::make_unique<AddTrackCommand>("", mName.empty() ? "Guitar" : mName, TrackType::Audio);
    if (!mAdd->execute(project)) { mErrorMsg = mAdd->getErrorMessage(); return false; }
    mTrackId = project.tracks.back().id;
    project.tracks.back().monitorInput = true;   // plugged in = heard through the rig while armed
    mRig = std::make_unique<ApplyRigCommand>(mEngine, mTrackId, mRigKey);
    if (!mRig->execute(project)) {
        mErrorMsg = mRig->getErrorMessage();
        mAdd->undo(project);
        syncEngineTracks(project, mEngine);
        return false;
    }
    mSummary = "Added '" + project.tracks.back().name + "'. " + mRig->summary() + " Arm it and play.";
    return true;
}

bool AddGuitarBassTrackCommand::undo(ProjectState& project) {
    if (!mRig || !mAdd) return false;
    mRig->undo(project);
    const bool ok = mAdd->undo(project);
    syncEngineTracks(project, mEngine);
    return ok;
}

// --- RenameRigCommand ----------------------------------------------------------

bool RenameRigCommand::relabel(ProjectState& project, const std::string& from, const std::string& to) {
    Track* track = findTrack(project, mTrackId);
    if (track == nullptr) return false;
    for (auto& fx : track->inserts) if (!fx.ownerRig.empty() && fx.ownerRig == from) fx.ownerRig = to;
    track->rigName = to;
    return syncEngineTracks(project, mEngine, &mErrorMsg);
}

bool RenameRigCommand::execute(ProjectState& project) {
    Track* track = rigTrack(project, mTrackId, mErrorMsg);
    if (track == nullptr) return false;
    const auto name = juce::String(mNewName).trim().toStdString();
    if (rigStagesOf(*track).empty()) { mErrorMsg = "'" + track->name + "' has no rig to name."; return false; }
    if (name.empty() || name.size() > static_cast<size_t>(kMaxRigNameLength)) { mErrorMsg = "A rig name is 1 to 60 letters."; return false; }
    mOldName = track->rigName;
    mNewName = name;
    return relabel(project, mOldName, mNewName);
}

bool RenameRigCommand::undo(ProjectState& project) { return relabel(project, mNewName, mOldName); }

} // namespace MusiqueBox
