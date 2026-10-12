/** F62: bounded pitch generation and atomic take acceptance.
 * Work owns only immutable input. The message-thread completion checks its owner,
 * song session and exact source take before executing one ordinary Undo command.
 * Original files are never overwritten. Each attempt owns a UUID output file.
 */
#include <state/CommandVocabulary.h>
#include <state/PitchTakeJobs.h>
#include <agent/SongSwitch.h>
#include <theory/TuningMath.h>
#include <engine/PitchRevision.h>
#include <engine/PitchInputLimits.h>
#include <juce_cryptography/juce_cryptography.h>
#include <stdexcept>

namespace MusiqueBox {
namespace {
struct PitchRequest {
    std::string region, sourceTake, sourceRef, sourcePath, sourceProfile, editedProfile;
    std::string activeTake, projectId, projectPath, tuning, outputPath, label;
    std::vector<TuningSystem> systems;
    PitchTakeOptions options;
    std::string keyRoot, keyScale;
    bool implicitSource{false};
    uint64_t session{0}, revision{0};
    std::shared_ptr<std::atomic<uint64_t>> revisionToken;
    double strength{0}, transpose{0};
    int64_t size{0}, modified{0};
};
struct PitchResult { std::string profile, sha256; };

/** Validates the exact take rather than invalidating another track's pending job. */
bool matches(ProjectState& project, const PitchRequest& q) {
    if (q.revisionToken->load() != q.revision) return false;
    auto [track, region] = findRegion(project, q.region);
    if (!track || !region || track->editLocked || track->isFrozen) return false;
    if (project.projectId != q.projectId || project.projectFilePath != q.projectPath
        || currentSongSession() != q.session || region->activeTakeId != q.activeTake) return false;
    if (q.implicitSource) return region->takes.empty() && region->fileReference == q.sourceRef;
    for (const auto& take : region->takes) if (take.takeId == q.sourceTake)
        return take.fileReference == q.sourceRef && take.pitchProfileJson == q.sourceProfile;
    return false;
}

/** Reuses the declared tuning mathematics, including periods other than an octave. */
void targetDeclaredTuning(PitchProfile& profile, const PitchRequest& q) {
    for (const auto& system : q.systems) {
        if (system.id != q.tuning) continue;
        for (auto& note : profile.noteEvents) {
            double best = 1e20, hz = note.targetF0Hz;
            for (int degree = -512; degree <= 512; ++degree) {
                const double candidate = tuningDegreeFrequency(system, degree);
                const double distance = std::abs(std::log2(candidate / note.medianF0Hz));
                if (distance < best) { best = distance; hz = candidate; }
            }
            note.targetF0Hz = hz;
            note.offsetCents = 1200 * std::log2(note.medianF0Hz / hz);
        }
    }
}

/** File identity is checked around decoding, and again before acceptance. */
bool sourceUnchanged(const PitchRequest& q) {
    const juce::File file(q.sourcePath);
    return file.existsAsFile() && file.getSize() == q.size
        && file.getLastModificationTime().toMilliseconds() == q.modified;
}

/** The sole live-state mutation; UndoStack snapshots this completed result. */
class AcceptPitchTake final : public DescriptiveCommand {
public:
    AcceptPitchTake(PitchRequest request, PitchResult result) : q(std::move(request)), r(std::move(result)) {}
    bool execute(ProjectState& project) override {
        if (!matches(project, q) || !sourceUnchanged(q)) {
            mErrorMsg = "Pitch result unavailable: source take, song or selection changed."; return false;
        }
        auto [track, region] = findRegion(project, q.region);
        if (!juce::File(q.outputPath).existsAsFile()) { mErrorMsg = "Pitch result file is missing."; return false; }
        retainOriginalTake(*region);
        Take take;
        for (const auto& source : region->takes) if (source.takeId == q.sourceTake) take = source;
        take.takeId = "take_" + std::to_string(project.nextTakeId++);
        take.label = q.label + " (Tuned " + std::to_string(static_cast<int>(q.strength)) + "%)";
        take.source = TakeSource::Edited; take.tunedFromTakeId = q.sourceTake;
        take.createdAtMs = juce::Time::currentTimeMillis();
        std::string note; take.fileReference = storedRefForProducedFile(project, q.outputPath, note);
        take.pitchProfileJson = r.profile;
        region->takes.push_back(take); region->activeTakeId = take.takeId;
        region->fileReference = take.fileReference;
        return true;
    }
    bool undo(ProjectState&) override { return false; } // UndoStack owns before/after snapshots.
    std::string getName() const override { return "Tune Take"; }
private:
    PitchRequest q; PitchResult r;
};

/** Bounds decoded audio to 120 seconds, stereo, 96 kHz and 96 MiB before allocation. */
bool readSource(const PitchRequest& q, juce::AudioBuffer<float>& buffer, double& rate, std::string& error) {
    juce::AudioFormatManager formats; formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(juce::File(q.sourcePath)));
    error = pitchInputRefusal(reader.get());
    if (!error.empty()) return false;
    rate = reader->sampleRate;
    buffer.setSize(static_cast<int>(reader->numChannels), static_cast<int>(reader->lengthInSamples));
    if (!reader->read(&buffer, 0, buffer.getNumSamples(), 0, true, true) || !sourceUnchanged(q)) {
        error = "Pitch source changed or could not be decoded."; return false;
    }
    return true;
}

/** Writes only the attempt's unique file; a failed writer cannot publish a partial take. */
bool writeResult(const PitchRequest& q, const juce::AudioBuffer<float>& audio, double rate, std::string& error) {
    const juce::File file(q.outputPath);
    if (!file.getParentDirectory().createDirectory()) { error = "Cannot create pitch output folder."; return false; }
    auto stream = file.createOutputStream();
    if (!stream || stream->failedToOpen()) { error = "Cannot open pitch output writer."; return false; }
    juce::WavAudioFormat format;
    std::unique_ptr<juce::AudioFormatWriter> writer(format.createWriterFor(stream.release(), rate, audio.getNumChannels(), 24, {}, 0));
    if (!writer) { error = "Cannot create pitch WAV writer."; file.deleteFile(); return false; }
    const bool ok = writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
    writer.reset();
    if (!ok) { error = "Pitch writer failed; original take is unchanged."; file.deleteFile(); }
    return ok;
}

/** An explicit unknown target never silently becomes equal temperament. */
bool knownPitchTuning(const ProjectState& project, const std::string& tuning) {
    for (const auto& declared : project.tuningSystems) if (declared.id == tuning) return true;
    for (const auto& builtin : getAvailableTunings()) if (builtin.key == tuning) return true;
    return false;
}

/** Validate requests before queueing; a refusal creates no Undo entry or result file. */
bool validPitchOptions(const PitchTakeOptions& o, std::string& error) {
    if (!std::isfinite(o.strength) || o.strength < 0 || o.strength > 100 || !std::isfinite(o.transpose)
        || std::abs(o.transpose) > 2 || o.material != "monophonic" || !std::isfinite(o.startSeconds)
        || !std::isfinite(o.endSeconds) || o.startSeconds < 0 || (o.endSeconds >= 0 && o.endSeconds <= o.startSeconds)
        || o.selectedNote < -1 || !std::isfinite(o.targetHz) || o.targetHz < 0 || o.targetHz > 24000 || o.profileJson.size() > 8*1024*1024) {
        error = "Pitch supports monophonic voice/instrument, strength 0–100, transpose ±2 and a valid source range. Polyphonic correction is unsupported.";
        return false;
    }
    return true;
}

/** Selection is in source seconds; notes outside it remain on the dry path. */
bool selectPitchNotes(PitchProfile& profile, const PitchRequest& q, double duration, std::string& error) {
    const auto& o = q.options;
    if (o.selectedNote >= static_cast<int>(profile.noteEvents.size())) {
        error = "Selected pitch note is unavailable; analyze this source first."; return false;
    }
    if (o.selectedNote >= 0) profile.noteEvents = {profile.noteEvents[static_cast<size_t>(o.selectedNote)]};
    std::vector<PitchNoteEvent> selected;
    for (auto note : profile.noteEvents) {
        if (!std::isfinite(note.startSec) || !std::isfinite(note.durationSec)
            || !std::isfinite(note.medianF0Hz) || !std::isfinite(note.targetF0Hz)
            || note.medianF0Hz <= 0 || note.targetF0Hz <= 0 || note.durationSec <= 0) {
            error = "Pitch profile contains invalid note timing or frequencies."; return false;
        }
        const double end = std::min({note.startSec + note.durationSec, duration, o.endSeconds < 0 ? duration : o.endSeconds});
        note.startSec = std::max(note.startSec, o.startSeconds); note.durationSec = end - note.startSec;
        if (note.durationSec <= 0) continue;
        if (o.targetHz > 0) note.targetF0Hz = o.targetHz;
        note.offsetCents = 1200 * std::log2(note.medianF0Hz / note.targetF0Hz);
        selected.push_back(note);
    }
    profile.noteEvents = std::move(selected);
    return true;
}

/** Key correction uses the existing theory rather than a second hardcoded scale. */
bool targetKey(PitchProfile& profile, const PitchRequest& q, std::string& error) {
    if (!q.options.quantizeToKey) return true;
    for (const auto& system : q.systems) if (system.id == q.tuning && system.periodNumerator != 2 * system.periodDenominator) {
        error = "Traditional key snapping is unavailable for a non-octave tuning; use its tuning targets."; return false;
    }
    const auto pitches = getScalePitches(q.keyRoot, q.keyScale);
    for (auto& note : profile.noteEvents) {
        double distance = 1e20, target = note.targetF0Hz;
        for (int pitch : pitches) for (int octave = -10; octave <= 10; ++octave) {
            const int candidate = pitch + 12 * octave;
            if (candidate < 0 || candidate > 127) continue;
            const double hz = midiToFreq(candidate);
            const double d = std::abs(std::log2(hz / note.medianF0Hz));
            if (d < distance) { distance = d; target = hz; }
        }
        note.targetF0Hz = target;
        note.targetPitch = static_cast<int>(std::round(freqToMidi(target)));
        note.offsetCents = 1200 * std::log2(note.medianF0Hz / target);
    }
    return true;
}

/** Keep the analysis window near 46 ms and hop near 12 ms at every admitted rate. */
PitchProfile analyzeSource(const PitchRequest& q, const juce::AudioBuffer<float>& source, double rate) {
    PitchAnalyzer::Options options;
    options.frameSize = std::max(256, static_cast<int>(std::round(2048 * rate / 44100)));
    options.hopSize = std::max(1, static_cast<int>(std::round(512 * rate / 44100)));
    return PitchAnalyzer::analyzeBuffer(source, rate, q.region, q.sourceTake, q.tuning, options);
}

/** Analyze fresh input, or use the explicitly edited current profile. */
PitchProfile requestProfile(const PitchRequest& q, const juce::AudioBuffer<float>& source, double rate) {
    auto profile = q.editedProfile.empty()
        ? analyzeSource(q, source, rate)
        : PitchProfile::fromJsonString(q.editedProfile);
    if (q.editedProfile.empty()) targetDeclaredTuning(profile, q);
    return profile;
}

/** Refuse unsupported selections and prepare the exact requested target frequencies. */
bool prepareProfile(PitchProfile& profile, const PitchRequest& q, double duration, std::string& error) {
    if (profile.regionId != q.region || profile.takeId != q.sourceTake) {
        error = "Pitch analysis belongs to another region or take."; return false;
    }
    if (!targetKey(profile, q, error) || !selectPitchNotes(profile, q, duration, error)) return false;
    if (profile.noteEvents.empty() && q.strength > 0) {
        error = "Pitch correction unavailable: no confident monophonic notes in 50–1200 Hz. Use strength 0 for bypass.";
        return false;
    }
    if (q.transpose != 0) for (auto& note : profile.noteEvents) {
        note.targetF0Hz = note.medianF0Hz * std::pow(2.0, q.transpose / 12.0);
        note.offsetCents = -100 * q.transpose;
    }
    return true;
}

/** Persist provenance and exact accepted settings independently of later project edits. */
std::string resultMetadata(const PitchRequest& q, const PitchProfile& profile, const std::string& sourceHash) {
    auto metadata = profile.toVar(); auto* object = metadata.getDynamicObject();
    object->setProperty("accepted_render_profile", profile.toVar());
    object->setProperty("source_sha256", juce::String(sourceHash)); object->setProperty("strength_pct", q.strength);
    object->setProperty("transpose_semitones", q.transpose); object->setProperty("tuning", juce::String(q.tuning));
    object->setProperty("operation", q.strength == 0 ? "bypass" : q.transpose == 0 ? "correction" : "transposition");
    object->setProperty("key_root", juce::String(q.keyRoot)); object->setProperty("key_scale", juce::String(q.keyScale));
    object->setProperty("quantize_to_key", q.options.quantizeToKey);
    object->setProperty("formants", "Formant preservation is not supported; compare the original voice.");
    object->setProperty("output_sha256", juce::SHA256(juce::File(q.outputPath)).toHexString());
    return juce::JSON::toString(metadata, true).toStdString();
}

/** Worker-only generation; cancellation/source checks precede every published result. */
bool renderPitch(const PitchRequest& q, PitchResult& result, const std::function<bool()>& cancelled, std::string& error) {
    if (cancelled()) { error = "Pitch cancelled."; return false; }
    juce::AudioBuffer<float> source; double rate = 0;
    if (!readSource(q, source, rate, error)) return false;
    result.sha256 = juce::SHA256(juce::File(q.sourcePath)).toHexString().toStdString();
    if (!q.options.expectedSourceHash.empty() && q.options.expectedSourceHash != result.sha256) {
        error = "Pitch source changed since the supplied analysis; analyze again."; return false;
    }
    auto profile = requestProfile(q, source, rate);
    if (!prepareProfile(profile, q, source.getNumSamples() / rate, error)) return false;
    if (cancelled()) { error = "Pitch cancelled."; return false; }
    const double effectiveStrength = q.strength == 0 ? 0 : q.transpose == 0 ? q.strength : 100;
    auto output = PitchAnalyzer::tuneAudioBuffer(source, rate, profile, effectiveStrength, q.tuning);
    if (cancelled() || !sourceUnchanged(q)) { error = "Pitch cancelled or source changed."; return false; }
    if (!writeResult(q, *output, rate, error)) return false;
    result.profile = resultMetadata(q, profile, result.sha256);
    return true;
}
}

namespace {
/** Capture only this take's inputs; unrelated edits remain independent. */
PitchRequest makeRequest(const ProjectState& project, const Region& region, const Take& take,
                         const std::string& editedProfile) {
    PitchRequest q;
    q.region = region.id; q.sourceTake = take.takeId; q.sourceRef = take.fileReference;
    q.sourceProfile = take.pitchProfileJson;
    q.editedProfile = editedProfile; // A new Tune request analyzes its current source; only explicit editor edits override it.
    q.activeTake = region.activeTakeId; q.projectId = project.projectId; q.projectPath = project.projectFilePath;
    q.tuning = project.projectTuning; q.systems = project.tuningSystems; q.session = currentSongSession();
    q.keyRoot = project.keyRoot; q.keyScale = project.keyScale;
    q.revisionToken = pitchRevision(project, q.region, q.sourceTake); q.revision = q.revisionToken->load();
    q.label = take.label;
    const auto file = resolveAssetPath(q.sourceRef, project);
    if (!file.existsAsFile()) throw std::runtime_error("Pitch source audio is unavailable.");
    q.sourcePath = file.getFullPathName().toStdString(); q.size = file.getSize();
    q.modified = file.getLastModificationTime().toMilliseconds();
    return q;
}

/** Runs only on the owner's message thread. The job registry reports stale results. */
void acceptCompletedPitch(const PitchRequest& q, const PitchResult& result,
        std::weak_ptr<int> alive, UndoStack* owner, ProjectState* song,
        const Job& job, const ProjectJobContext& context) {
    Job current;
    if (alive.expired() || !JobQueue::getSharedJobQueue().getJob(job.jobId, current)
        || current.status != JobStatus::Done) return;
    const bool valid = matches(*song, q) && sourceUnchanged(q) && juce::File(q.outputPath).existsAsFile();
    std::string reason;
    if (!JobQueue::getSharedJobQueue().claimProjectCompletion(job.jobId, context.projectId,
            currentSongSession(), valid ? 0 : 1, context.affectedIds, reason)) {
        owner->setLastErrorMsg(reason); return;
    }
    owner->executeCommand(std::make_unique<AcceptPitchTake>(q, result), *song);
}

/** Queues immutable work; the lifetime token is checked before either owner is accessed. */
std::string queuePitch(const PitchRequest& q, ProjectState& project, UndoStack& stack) {
    const auto alive = stack.lifetimeToken(); auto* owner = &stack; auto* song = &project;
    auto result = std::make_shared<PitchResult>();
    ProjectJobContext context{q.projectId.empty() ? (q.projectPath.empty() ? "unsaved-pitch" : q.projectPath) : q.projectId,
        q.session, 0, {q.region, q.sourceTake}, juce::Uuid().toString().toStdString()};
    return JobQueue::getSharedJobQueue().enqueue("pitch_tune", "Pitch: " + q.label, 2,
        [q, result](auto cancelled, auto progress, std::string& error, std::string& ref) {
            progress(0.1f); const bool ok = renderPitch(q, *result, cancelled, error);
            if (ok) { ref = q.outputPath; progress(1.0f); } return ok;
        }, [q, result, alive, owner, song, context](const Job& job) {
            if (job.status != JobStatus::Done) return;
            juce::MessageManager::callAsync([q, result, alive, owner, song, job, context] {
                acceptCompletedPitch(q, *result, alive, owner, song, job, context);
            });
        }, "", nullptr, context);
}
}

bool TuneTakeCommand::defersMutation(const ProjectState& project) const {
    for (const auto& track : project.tracks) for (const auto& region : track.regions)
        if (region.id == mRegionId) return region.type == RegionType::Audio;
    return false;
}

std::string enqueuePitchTake(ProjectState& project, UndoStack& stack, const PitchTakeOptions& o, std::string& error) {
    error.clear();
    try {
        auto [track, region] = findRegion(project, o.regionId);
        if (!region || !track || track->editLocked || track->isFrozen) {
            error = "Tune Take refused: region is missing, locked or frozen."; return {};
        }
        if (!validPitchOptions(o,error)) return {};
        Region captured = *region; retainOriginalTake(captured);
        std::string id = o.takeId.empty() ? captured.activeTakeId : o.takeId;
        if (o.fromOriginal) id = originalTakeOf(captured, id);
        const auto take = std::find_if(captured.takes.begin(), captured.takes.end(), [&](const Take& t) { return t.takeId == id; });
        if (take == captured.takes.end()) { error = "Pitch source take is missing."; return {}; }
        const auto tuning = o.tuning.empty() ? project.projectTuning : o.tuning;
        if (!knownPitchTuning(project, tuning)) { error = "Pitch target tuning is unavailable: " + tuning; return {}; }
        auto request = makeRequest(project, *region, *take, o.profileJson);
        request.implicitSource = region->takes.empty();
        request.options = o; request.strength = o.strength; request.transpose = o.transpose;
        request.tuning = tuning;
        request.outputPath = resolveAudioDir(project).getChildFile("pitch_" + juce::Uuid().toString() + ".wav").getFullPathName().toStdString();
        return queuePitch(request, project, stack);
    } catch (const std::exception& e) { error = std::string("Cannot queue pitch: ") + e.what(); return {}; }
}

bool TuneTakeCommand::enqueueMutation(ProjectState& project, UndoStack& stack) {
    PitchTakeOptions options;
    options.regionId = mRegionId; options.takeId = mTakeId; options.strength = mStrengthPct;
    options.transpose = mTranspose; options.material = mMaterial; options.profileJson = mEditedProfile;
    options.fromOriginal = mFrom == TuneFrom::Original;
    mCreatedJobId = enqueuePitchTake(project, stack, options, mErrorMsg);
    return !mCreatedJobId.empty();
}

std::string quantizePitchProfileToKey(PitchProfile& profile, const ProjectState& project) {
    PitchRequest q; q.keyRoot = project.keyRoot; q.keyScale = project.keyScale;
    q.tuning = project.projectTuning; q.systems = project.tuningSystems; q.options.quantizeToKey = true;
    std::string error; targetKey(profile, q, error); return error;
}

std::string enqueuePitchAnalysis(const ProjectState& project, const std::string& regionId, const std::string& takeId,
        std::function<void(const Job&)> completion, std::string& error) {
    error.clear();
    try {
        const Region* selected = nullptr;
        for (const auto& track : project.tracks) for (const auto& region : track.regions)
            if (region.id == regionId) selected = &region;
        if (!selected || selected->type != RegionType::Audio) { error = "Select an audio region for pitch analysis."; return {}; }
        Region captured = *selected; retainOriginalTake(captured);
        const auto id = takeId.empty() ? captured.activeTakeId : takeId;
        const auto take = std::find_if(captured.takes.begin(), captured.takes.end(), [&](const Take& t) { return t.takeId == id; });
        if (take == captured.takes.end()) { error = "Pitch analysis source take is missing."; return {}; }
        if (!knownPitchTuning(project,project.projectTuning)) { error="Pitch target tuning is unavailable."; return {}; }
        auto q = makeRequest(project, *selected, *take, ""); ++(*q.revisionToken);
        return JobQueue::getSharedJobQueue().enqueue("pitch_analyze", "Analyze pitch: " + q.label, 2,
            [q](auto cancelled, auto progress, std::string& failure, std::string& output) {
                juce::AudioBuffer<float> buffer; double rate = 0;
                if (!readSource(q, buffer, rate, failure) || cancelled()) return false;
                progress(.3f); auto profile = analyzeSource(q, buffer, rate);
                targetDeclaredTuning(profile, q);
                if (cancelled() || !sourceUnchanged(q)) { failure = "Pitch analysis cancelled or source changed."; return false; }
                auto value = profile.toVar(); value.getDynamicObject()->setProperty("source_sha256", juce::SHA256(juce::File(q.sourcePath)).toHexString());
                output = juce::JSON::toString(value, true).toStdString(); progress(1); return true;
            }, std::move(completion));
    } catch (const std::exception& e) { error = std::string("Cannot analyze pitch: ") + e.what(); return {}; }
}
} // namespace MusiqueBox
