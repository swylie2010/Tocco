/** F66 user-loop authoring. At most 60 seconds/256 beats; worker owns its song.
 * Original audio/MIDI stays in the song, metadata never guesses free-time tempo.
 * Filesystem errors are returned by name; partial staging is never indexed.
 */
#include <state/CreateLoop.h>
#include <state/CommandVocabulary.h>
#include <state/LoopFolderRegistry.h>
#include <state/LibraryPack.h>
#include <engine/OfflineRenderService.h>
#include <engine/RegionStretchPlan.h>
#include <juce_cryptography/juce_cryptography.h>
#include <stdexcept>

namespace MusiqueBox {
namespace {
void demand(bool yes, const juce::String& message) {
    if (!yes) throw std::runtime_error(message.toStdString());
}
/** Owned by this operation only; the destination is never cleaned up. */
struct PendingLoop {
    juce::File folder;
    ~PendingLoop() { if (folder.getFileName().startsWith(".loop-staging-")) folder.deleteRecursively(); }
};
void jsonFile(const juce::File& file, const juce::var& value) {
    demand(file.replaceWithText(juce::JSON::toString(value)), "Cannot write loop metadata: " + file.getFileName());
}
/** Resolve and bound a selection before allocating/rendering any output. */
std::pair<const Track*, const Region*> selectionForLoop(const ProjectState& song, const std::string& id,
                                                       const juce::String& author) {
    const Track* owner = nullptr; const Region* region = nullptr;
    for (const auto& track : song.tracks) for (const auto& candidate : track.regions)
        if (candidate.id == id) { owner = &track; region = &candidate; }
    demand(region != nullptr, "Select one existing region to create a loop.");
    demand(author.trim().isNotEmpty() && author.length() <= 120, "Enter the loop author's name (1–120 characters).");
    const double seconds = song.tempoMap.beatsToSecondsSpan(region->startBeat, region->startBeat + region->lengthBeats, song.bpm);
    demand(std::isfinite(seconds) && seconds > 0 && seconds <= 60 && region->lengthBeats <= 256, "Create Loop is limited to 60 seconds and 256 beats.");
    return {owner, region};
}
/** Do not follow directory aliases or replace an existing musician's folder. */
void validateDestination(const juce::File& destination) {
    demand(!destination.exists() && destination.getParentDirectory().isDirectory(), "Choose a new loop folder inside an existing folder.");
    for (auto part = destination; part != part.getParentDirectory(); part = part.getParentDirectory())
        demand(!part.isSymbolicLink(), "Linked loop destinations are not supported.");
}
/** Audio render bakes the current sound; MIDI preserves notes as a portable score. */
void writeSelection(ProjectState song, const Track& track, const Region& region,
                    const juce::File& file, bool midi, const std::function<bool()>& cancelled) {
    if (midi) {
        demand(region.type == RegionType::Midi, "MIDI output requires a MIDI region.");
        auto selected = track; selected.regions = {region}; selected.regions.front().startBeat = 0;
        song.tracks = {selected}; song.bpm = song.tempoMap.getBpmAtBeat(region.startBeat, song.bpm);
        const auto meter = song.timeSignatureMap.valueAtBeat(region.startBeat, song.timeSignatureNumerator, song.timeSignatureDenominator);
        song.timeSignatureNumerator = meter.numerator; song.timeSignatureDenominator = meter.denominator;
        song.timeSignatureMap.events.clear();
        song.tempoMap.events.clear(); song.transpositionMap.events.clear(); song.projectTranspose = 0;
        ExportMidiFileCommand command(file.getFullPathName().toStdString());
        demand(command.execute(song), command.getErrorMessage()); return;
    }
    for (auto& candidate : song.tracks) if (candidate.id == track.id) candidate.regions = {region};
    OfflineRenderParams params; params.startBeat = region.startBeat; params.endBeat = region.startBeat + region.lengthBeats;
    params.targetTrackOrBusId = track.id; params.renderTargetPreFader = true; params.includeMasterChain = false;
    params.isCancelled = cancelled;
    const auto rendered = OfflineRenderService::renderToFile(song, params, file.getFullPathName().toStdString());
    demand(rendered.success, rendered.errorMessage);
    demand(rendered.instrumentWarnings.empty(), "The selected instrument is unavailable; no silent loop was published.");
}
/** An authored label is a claim about this exact rendered region, never its name. */
void writeMetadata(const ProjectState& song, const Region& region, const juce::File& stage,
                   const juce::String& author, bool midi, const juce::String& title) {
    const auto filename = midi ? "loop.mid" : "loop.wav";
    const double bpm = song.tempoMap.getBpmAtBeat(region.startBeat, song.bpm);
    const bool free = !midi && (rampInSpan(song.tempoMap, region.startBeat, region.lengthBeats) || std::any_of(song.tempoMap.events.begin(), song.tempoMap.events.end(), [&](const auto& e) {
        return e.startBeat > region.startBeat && e.startBeat < region.startBeat + region.lengthBeats;
    }));
    juce::DynamicObject::Ptr row = new juce::DynamicObject(), index = new juce::DynamicObject();
    row->setProperty("filename", filename); row->setProperty("name", title); row->setProperty("author", author);
    row->setProperty("bpm", free ? 0 : bpm); row->setProperty("free_time", free);
    row->setProperty("fixed_pitch", !midi); row->setProperty("key", "");
    row->setProperty("duration_beats", region.lengthBeats); row->setProperty("downbeat_seconds", 0);
    row->setProperty("duration_seconds", midi ? TempoMap{}.beatsToSeconds(region.lengthBeats, bpm) : song.tempoMap.beatsToSecondsSpan(region.startBeat, region.startBeat + region.lengthBeats, song.bpm));
    const auto meter = song.timeSignatureMap.valueAtBeat(region.startBeat, song.timeSignatureNumerator, song.timeSignatureDenominator);
    row->setProperty("meter", juce::String(meter.numerator) + "/" + juce::String(meter.denominator));
    row->setProperty("license", "User owned; no redistribution permission inferred");
    row->setProperty("source_region", juce::String(region.id)); row->setProperty("sha256", juce::SHA256(stage.getChildFile(filename)).toHexString());
    row->setProperty("voice_policy", midi ? "Uses the selected compatible MIDI voice" : "Current sound baked into owned audio");
    index->setProperty("loops", juce::Array<juce::var>{juce::var(row.get())});
    jsonFile(stage.getChildFile("loops_index.json"), juce::var(index.get()));
}
}
juce::var createLoopFromRegion(const ProjectState& song, const std::string& id, const juce::File& destination,
                              const juce::String& author, bool midi, const std::function<bool()>& cancel) {
    PendingLoop stage;
    try {
        const auto [owner, region] = selectionForLoop(song, id, author);
        validateDestination(destination);
        const auto deadline = juce::Time::getMillisecondCounterHiRes() + 120000;
        auto cancelled = [cancel, deadline] { return (cancel && cancel()) || juce::Time::getMillisecondCounterHiRes() > deadline; };
        demand(!cancelled(), "Create Loop cancelled or exceeded 120 seconds.");
        stage.folder = destination.getParentDirectory().getChildFile(".loop-staging-" + juce::Uuid().toString());
        demand(stage.folder.createDirectory().wasOk(), "Cannot stage the loop.");
        writeSelection(song, *owner, *region, stage.folder.getChildFile(midi ? "loop.mid" : "loop.wav"), midi, cancelled);
        writeMetadata(song, *region, stage.folder, author, midi, destination.getFileName());
        demand(!cancelled(), "Create Loop cancelled or exceeded 120 seconds.");
        demand(!destination.exists() && stage.folder.moveFileTo(destination), "Cannot publish loop; the existing destination was preserved.");
        juce::DynamicObject::Ptr result = new juce::DynamicObject(); result->setProperty("status", "created");
        result->setProperty("folder", destination.getFullPathName()); return juce::var(result.get());
    } catch (const std::exception& error) {
        juce::DynamicObject::Ptr result = new juce::DynamicObject(); result->setProperty("status", "error");
        result->setProperty("reason", error.what()); return juce::var(result.get());
    }
}
bool CreateLoopCommand::execute(ProjectState& song) {
    const auto snapshot = song;
    mJob = JobQueue::getSharedJobQueue().enqueue("create_loop", "Create Loop from Selection", 10,
        [snapshot, id = mRegion, destination = mDestination, author = mAuthor, midi = mMidi]
        (auto cancel, auto, std::string& error, std::string& ref) {
            const auto result = createLoopFromRegion(snapshot, id, destination, author, midi, cancel);
            if (result["status"].toString() == "error") { error = result["reason"].toString().toStdString(); return false; }
            juce::String registrationError;
            if (!LoopFolderRegistry::addUserFolder(destination, registrationError)) {
                error = "Loop was created at " + destination.getFullPathName().toStdString()
                    + ", but adding it to My folders failed: " + registrationError.toStdString(); return false;
            }
            ref = juce::JSON::toString(result).toStdString(); return true;
        }, [delivery = mDelivery](const Job& job) {
            if (job.status == JobStatus::Done) libraryPackChanges().sendChangeMessage();
            if (delivery) delivery(job);
        });
    if (mJob.empty()) mErrorMsg = "Create Loop could not start: the job queue is full or shutting down.";
    return !mJob.empty();
}
}
