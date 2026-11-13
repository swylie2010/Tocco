/** F62: bounded pitch generation and atomic take acceptance.
 * Work owns only immutable input. The message-thread completion checks its owner,
 * song session and exact source take before executing one ordinary Undo command.
 * Original files are never overwritten. Each attempt owns a UUID output file.
 */
#include <state/CommandVocabulary.h>
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in
#include <state/PitchTakeJobs.h>
#include <state/SongFeel.h>
#include <agent/SongSwitch.h>
#include <theory/TuningMath.h>
#include <engine/PitchRevision.h>
#include <engine/PitchInputLimits.h>
#include <engine/NoteKeyReading.h>    // Hearing H1: the take's own key
#include <engine/DeliveryReading.h>   // Hearing H4: how the take was sung
#include <state/IdeaSpotting.h>        // Hearing H5b: the musical ideas in the take
#include <state/MusicalIdeas.h>
#include <state/FitChecks.h>           // Hearing H5d: the part against the vocal and the sheet
#include <state/CapturedTakeClock.h>
#include <engine/RecordingTempo.h>    // R38 N41: a recording's tempo, measured
#include <engine/SongCard.h>         // R38: the song card
#include <sstream>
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
    juce::AudioFormatManager formats; MusiqueBox::registerToccoFormats(formats);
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
PitchAnalyzer::Options pitchOptionsFor(double rate) {
    PitchAnalyzer::Options options;
    options.frameSize = std::max(256, static_cast<int>(std::round(2048 * rate / 44100)));
    options.hopSize = std::max(1, static_cast<int>(std::round(512 * rate / 44100)));
    return options;
}

/** Loudness (dB, RMS of all channels) of `length` samples from `from`; -120 for silence. */
float windowLevelDb(const juce::AudioBuffer<float>& audio, int from, int length) {
    const int to = std::min(audio.getNumSamples(), from + length);
    double sum = 0; int n = 0;
    for (int ch = 0; ch < audio.getNumChannels(); ++ch)
        for (int i = from; i < to; ++i) { const double v = audio.getSample(ch, i); sum += v * v; ++n; }
    return n > 0 && sum > 0 ? static_cast<float>(10.0 * std::log10(sum / n)) : -120.0f;
}

PitchProfile analyzeSource(const PitchRequest& q, const juce::AudioBuffer<float>& source, double rate) {
    return PitchAnalyzer::analyzeBuffer(source, rate, q.region, q.sourceTake, q.tuning, pitchOptionsFor(rate));
}

/**
 * Hearing H1: the notes of a take of any length up to 20 minutes. A 261 s vocal was refused at
 * 120 s, so the AI scoring it could not read its second half. The take is read 60 s at a time and
 * each piece reads one analysis window past its end, so every frame sees exactly the samples a
 * whole-file read would: same answer, but only one piece is ever in memory.
 * Input: the request, its job's cancel and progress hooks, and optionally `levels`, which then gets
 * each frame's loudness (dB, over the frame's own hop; Hearing H4).
 * Output: true and `profile`, or false and `error`. Side effects: reads the source file.
 */
template <class Cancelled, class Progress>
bool analyzeSourceInPieces(const PitchRequest& q, Cancelled cancelled, Progress progress,
                           PitchProfile& profile, std::string& error, std::vector<float>* levels = nullptr) {
    juce::AudioFormatManager formats; MusiqueBox::registerToccoFormats(formats);
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(juce::File(q.sourcePath)));
    error = pitchAnalysisRefusal(reader.get());
    if (!error.empty()) return false;
    const double rate = reader->sampleRate;
    const auto options = pitchOptionsFor(rate);
    const juce::int64 total = reader->lengthInSamples, hop = options.hopSize;
    const juce::int64 piece = hop * ((static_cast<juce::int64>(60 * rate) + hop - 1) / hop);   // whole hops, so the frame grid never shifts
    profile = {}; profile.regionId = q.region; profile.takeId = q.sourceTake; profile.sampleRate = rate;
    juce::AudioBuffer<float> buffer;
    for (juce::int64 start = 0; start < total; start += piece) {
        if (cancelled()) { error = "Pitch analysis cancelled."; return false; }
        const int count = static_cast<int>(std::min<juce::int64>(total - start, piece + options.frameSize));
        buffer.setSize(static_cast<int>(reader->numChannels), count, false, false, true);
        if (!reader->read(&buffer, 0, count, start, true, true)) { error = "Pitch source could not be decoded."; return false; }
        const auto part = PitchAnalyzer::analyzeBuffer(buffer, rate, q.region, q.sourceTake, q.tuning, options);
        for (auto frame : part.frames) {
            const auto at = std::llround(frame.timeSec * rate);
            if (at >= piece) break;                      // the next piece reads this one
            frame.timeSec = static_cast<double>(start + at) / rate;
            profile.frames.push_back(frame);
            // One hop, not the 46 ms pitch window: that window reaches ahead, and every phrase entry read
            // from it came out up to 46 ms early. One hop starts where the frame starts.
            if (levels != nullptr) levels->push_back(windowLevelDb(buffer, static_cast<int>(at), options.hopSize));
        }
        progress(0.3f + 0.6f * static_cast<float>(std::min(total, start + piece)) / static_cast<float>(total));
    }
    profile.noteEvents = PitchAnalyzer::segmentNotes(profile.frames, rate, options.hopSize, q.tuning, options.confidenceFloor);
    return true;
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

/** The read-only request for one take of an audio region; refusals fill `error` and return false. */
static bool analysisRequest(const ProjectState& project, const std::string& regionId, const std::string& takeId,
                     const Region*& selected, PitchRequest& q, std::string& error) {
    selected = nullptr;
    for (const auto& track : project.tracks) for (const auto& region : track.regions)
        if (region.id == regionId) selected = &region;
    if (!selected || selected->type != RegionType::Audio) { error = "Select an audio region for pitch analysis."; return false; }
    Region captured = *selected; retainOriginalTake(captured);
    const auto id = takeId.empty() ? captured.activeTakeId : takeId;
    const auto take = std::find_if(captured.takes.begin(), captured.takes.end(), [&](const Take& t) { return t.takeId == id; });
    if (take == captured.takes.end()) { error = "Pitch analysis source take is missing."; return false; }
    if (!knownPitchTuning(project,project.projectTuning)) { error="Pitch target tuning is unavailable."; return false; }
    q = makeRequest(project, *selected, *take, "");
    return true;
}

/**
 * R38 N42: every listening job said it would take 2 seconds, a 4:39 vocal included. Measured on Sowily's main PC
 * (2026-11-10): the song card of a 4:21 vocal (pitch, levels, tempo) took about 20 s, so about 0.08 s of work per
 * second of audio. A guess from that rate, stated as an estimate, beats a constant that is always wrong.
 * Side effects: reads the file's header.
 */
static int listeningCostSeconds(const PitchRequest& q, double perAudioSecond) {
    try {
        juce::AudioFormatManager formats; registerToccoFormats(formats);
        std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(juce::File(q.sourcePath)));
        if (!reader || reader->sampleRate <= 0) return 2;
        const double seconds = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
        return std::max(1, static_cast<int>(std::lround(seconds * perAudioSecond)));
    } catch (const std::exception&) { return 2; }
}

std::string enqueuePitchAnalysis(const ProjectState& project, const std::string& regionId, const std::string& takeId,
        std::function<void(const Job&)> completion, std::string& error) {
    error.clear();
    try {
        const Region* selected = nullptr; PitchRequest q;
        if (!analysisRequest(project, regionId, takeId, selected, q, error)) return {};
        ++(*q.revisionToken);
        return JobQueue::getSharedJobQueue().enqueue("pitch_analyze", "Analyze pitch: " + q.label, listeningCostSeconds(q, 0.07),
            [q](auto cancelled, auto progress, std::string& failure, std::string& output) {
                PitchProfile profile;
                progress(.05f);
                if (!analyzeSourceInPieces(q, cancelled, progress, profile, failure) || cancelled()) return false;
                targetDeclaredTuning(profile, q);
                if (cancelled() || !sourceUnchanged(q)) { failure = "Pitch analysis cancelled or source changed."; return false; }
                auto value = profile.toVar(); value.getDynamicObject()->setProperty("source_sha256", juce::SHA256(juce::File(q.sourcePath)).toHexString());
                value.getDynamicObject()->setProperty("key_reading", keyReadingToVar(readKeyFromNotes(profile.noteEvents)));
                output = juce::JSON::toString(value, true).toStdString(); progress(1); return true;
            }, std::move(completion));
    } catch (const std::exception& e) { error = std::string("Cannot analyze pitch: ") + e.what(); return {}; }
}

/**
 * Hearing H4: where this take sits in the song, so phrase entries can be read against the beat.
 * Only for a take that plays at its own speed, once: a looped, time-stretched or tempo-captured take
 * maps to the song in ways this does not follow yet, so it says so instead of guessing.
 * Called on the message thread; the result copies what it needs and is safe on the job thread.
 */
static DeliveryClock deliveryClock(const ProjectState& project, const Region& region) {
    DeliveryClock clock;
    clock.beatsPerBar = std::max(1, project.timeSignatureNumerator);
    const bool stretched = region.loopOriginalBpm > 0 && std::abs(region.loopOriginalBpm - project.bpm) > 0.01;
    if (region.loopEnabled || stretched || hasNativeCapturedTake(region)) {
        clock.whyUnknown = "This take is looped, time-stretched or recorded against its own tempo map, and Tocco does "
                           "not yet follow those to the song's beat.";
        return clock;
    }
    const TempoMap map = project.tempoMap; const double bpm = project.bpm;
    const double startSec = map.beatsToSeconds(region.startBeat, bpm);
    const double clipSec = TempoMap{}.beatsToSeconds(region.clipStartBeat, bpm);   // as CapturedTakeClock reads it
    clock.beatAt = [=](double takeSec) { return map.secondsToBeats(startSec + takeSec - clipSec, bpm); };
    clock.secondAt = [=](double beat) { return map.beatsToSeconds(beat, bpm) - startSec + clipSec; };
    if (!project.timeSignatureMap.events.empty())
        clock.barsNote = "Bars are counted in the song's first meter; later meter changes are not followed.";
    return clock;
}

std::string enqueueDeliveryReading(const ProjectState& project, const std::string& regionId, const std::string& takeId,
        std::function<void(const Job&)> completion, std::string& error, bool allBreaks) {
    error.clear();
    try {
        const Region* selected = nullptr; PitchRequest q;
        if (!analysisRequest(project, regionId, takeId, selected, q, error)) return {};
        const auto clock = deliveryClock(project, *selected);
        return JobQueue::getSharedJobQueue().enqueue("delivery_read", "Read delivery: " + q.label, listeningCostSeconds(q, 0.07),
            [q, clock, allBreaks](auto cancelled, auto progress, std::string& failure, std::string& output) {
                PitchProfile profile; std::vector<float> levels;
                progress(.05f);
                if (!analyzeSourceInPieces(q, cancelled, progress, profile, failure, &levels) || cancelled()) return false;
                if (!sourceUnchanged(q)) { failure = "The take changed while it was being read; read it again."; return false; }
                const double hopSec = static_cast<double>(pitchOptionsFor(profile.sampleRate).hopSize) / profile.sampleRate;
                const auto reading = readDelivery(profile.frames, levels, hopSec, profile.noteEvents, clock);
                output = deliveryText(reading, allBreaks) + "\nSource: take " + q.sourceTake + ", sha256 "
                       + juce::SHA256(juce::File(q.sourcePath)).toHexString().toStdString() + ".\n";
                progress(1); return true;
            }, std::move(completion));
    } catch (const std::exception& e) { error = std::string("Cannot read delivery: ") + e.what(); return {}; }
}
/** Hearing H5b: the musical ideas Tocco can see in a take's notes, by moment. Read-only job, plain text.
 *  The catalogue is read on the job thread when the notes are ready, so the person's latest word on an idea
 *  (checked, or wrong and left out) is the one used. */
std::string enqueueIdeaSpotting(const ProjectState& project, const std::string& regionId, const std::string& takeId,
        std::function<void(const Job&)> completion, std::string& error) {
    error.clear();
    try {
        const Region* selected = nullptr; PitchRequest q;
        if (!analysisRequest(project, regionId, takeId, selected, q, error)) return {};
        const auto clock = deliveryClock(project, *selected);
        return JobQueue::getSharedJobQueue().enqueue("ideas_spot", "Listen for musical ideas: " + q.label, listeningCostSeconds(q, 0.07),
            [q, clock](auto cancelled, auto progress, std::string& failure, std::string& output) {
                PitchProfile profile; std::vector<float> levels;
                progress(.05f);
                if (!analyzeSourceInPieces(q, cancelled, progress, profile, failure, &levels) || cancelled()) return false;
                if (!sourceUnchanged(q)) { failure = "The take changed while it was being read; read it again."; return false; }
                size_t setAside = 0;
                const auto sung = audibleNotes(profile.noteEvents, profile.frames, levels, setAside);
                std::string catalogueError;
                const auto catalogue = loadMusicalIdeas(catalogueError);
                output = spottedIdeasText(spotIdeas(sung), catalogue, clock, profile.noteEvents.size(), setAside);
                if (!catalogueError.empty()) output += "The catalogue file could not be read (" + catalogueError
                    + "); ideas are named as Tocco ships them.\n";
                output += "Source: take " + q.sourceTake + ", sha256 "
                        + juce::SHA256(juce::File(q.sourcePath)).toHexString().toStdString() + ".\n";
                progress(1); return true;
            }, std::move(completion));
    } catch (const std::exception& e) { error = std::string("Cannot listen for musical ideas: ") + e.what(); return {}; }
}
/** R38 N41: the reading as the short JSON answer a get_job reply carries (well under 1 KB). */
static std::string tempoReadingJson(const TempoReading& r, const std::string& regionId) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("region_id", juce::String(regionId));
    o->setProperty("known", r.known);
    if (r.known) {
        o->setProperty("bpm", r.bpm);
        o->setProperty("first_beat_sec", std::round(r.firstBeatSec * 1000) / 1000);
        o->setProperty("steady", r.steady);
        if (r.otherBpm > 0) o->setProperty("other_bpm", r.otherBpm);
        juce::Array<juce::var> minutes;
        for (const double m : r.perMinuteBpm) minutes.add(m);
        o->setProperty("per_minute", minutes);
    }
    o->setProperty("confidence", std::round(r.confidence * 100) / 100);
    o->setProperty("sentence", juce::String(tempoReadingSentence(r)));
    return juce::JSON::toString(juce::var(o.get()), true).toStdString();
}

std::string enqueueTempoMeasurement(const ProjectState& project, const std::string& regionId,
        std::function<void(const Job&)> completion, std::string& error) {
    error.clear();
    try {
        const Region* selected = nullptr; PitchRequest q;
        if (!analysisRequest(project, regionId, "", selected, q, error)) {
            if (!selected || selected->type != RegionType::Audio) error = "Select an audio region to measure its tempo.";
            return {};
        }
        const auto path = q.sourcePath;
        return JobQueue::getSharedJobQueue().enqueue("tempo_measure", "Measure tempo: " + q.label, listeningCostSeconds(q, 0.005),
            [path, regionId](auto cancelled, auto progress, std::string& failure, std::string& output) {
                progress(.05f);
                const auto reading = measureFileTempo(path);
                if (cancelled()) { failure = "Tempo measurement cancelled."; return false; }
                output = tempoReadingJson(reading, regionId);
                progress(1); return true;
            }, std::move(completion));
    } catch (const std::exception& e) { error = std::string("Cannot measure the tempo: ") + e.what(); return {}; }
}

/** R38 song card: the words line, from what the song already holds (no speech reading is run here). */
static std::string cardWordsLine(const Region& region) {
    std::istringstream words(region.lyrics);
    int count = 0;
    for (std::string w; words >> w;) ++count;
    if (count == 0) return "Words: none in the song yet. hear_words reads them (a machine reading; confirm with the person).";
    return "Words: " + std::to_string(count) + " on this recording" + (region.lyricsSource.empty() ? "" : " (" + region.lyricsSource + ")") + ".";
}

/** The card's label: the track's name and the region and take. Message thread. */
static std::string cardLabel(const ProjectState& project, const std::string& regionId, const std::string& take) {
    for (const auto& track : project.tracks)
        for (const auto& region : track.regions)
            if (region.id == regionId) return "\"" + track.name + "\" (region " + regionId + ", take " + take + ")";
    return "region " + regionId;
}

/**
 * The range most of the singing covers: the pitches at 2% and 98% of the sung time. On the first real vocal the
 * plain lowest note was G1, a breath or noise read as a note; leaving out the rarest 2% at each end keeps what was sung.
 */
static void cardRange(const std::vector<PitchNoteEvent>& sung, int& low, int& high) {
    std::vector<std::pair<int, double>> byPitch;
    double total = 0;
    for (const auto& n : sung) { byPitch.push_back({n.targetPitch, n.durationSec}); total += n.durationSec; }
    if (total <= 0) return;
    std::sort(byPitch.begin(), byPitch.end());
    double run = 0;
    for (const auto& [pitch, sec] : byPitch) {
        run += sec;
        if (low < 0 && run >= 0.02 * total) low = pitch;
        if (run >= 0.98 * total) { high = pitch; break; }
    }
}

/** Job thread: the card's facts from one reading of the take (pitch, levels, tempo). */
static bool songCardFacts(const PitchRequest& q, const DeliveryClock& clock, SongCardFacts& facts,
                          std::function<bool()> cancelled, std::function<void(float)> progress, std::string& failure) {
    PitchProfile profile; std::vector<float> levels;
    if (!analyzeSourceInPieces(q, cancelled, progress, profile, failure, &levels) || cancelled()) return false;
    if (!sourceUnchanged(q)) { failure = "The take changed while it was being read; read it again."; return false; }
    const double hopSec = static_cast<double>(pitchOptionsFor(profile.sampleRate).hopSize) / profile.sampleRate;
    facts.seconds = profile.frames.empty() ? 0 : profile.frames.back().timeSec + hopSec;
    facts.delivery = readDelivery(profile.frames, levels, hopSec, profile.noteEvents, clock);
    size_t setAside = 0;
    const auto sung = audibleNotes(profile.noteEvents, profile.frames, levels, setAside);
    facts.key = readKeyFromNotes(profile.noteEvents);
    cardRange(sung, facts.lowestMidi, facts.highestMidi);
    for (const auto& idea : spotIdeas(sung)) facts.moments.push_back({idea.sec, idea.what});
    facts.tempo = measureFileTempo(q.sourcePath);
    return !cancelled();
}

std::string enqueueSongCard(const ProjectState& project, const std::string& regionId,
        std::function<void(const Job&)> completion, std::string& error) {
    error.clear();
    try {
        const Region* selected = nullptr; PitchRequest q;
        if (!analysisRequest(project, regionId, "", selected, q, error)) return {};
        SongCardFacts base;
        base.label = cardLabel(project, regionId, q.sourceTake);
        base.songBpm = project.tempoMap.getBpmAtBeat(selected->startBeat, project.bpm);
        base.words = cardWordsLine(*selected);
        base.feel = song_feel::feelLine(project);   // R39: read on the message thread, where the song is
        const auto clock = deliveryClock(project, *selected);
        return JobQueue::getSharedJobQueue().enqueue("song_card", "Song card: " + q.label, listeningCostSeconds(q, 0.08),
            [q, clock, base](auto cancelled, auto progress, std::string& failure, std::string& output) {
                progress(.05f);
                SongCardFacts facts = base;
                if (!songCardFacts(q, clock, facts, cancelled, progress, failure)) return false;
                output = songCardText(facts);
                progress(1); return true;
            }, std::move(completion));
    } catch (const std::exception& e) { error = std::string("Cannot make the song card: ") + e.what(); return {}; }
}

/** Hearing H5d: the part's notes on the song's beats (only what the region plays: notes past its end are not heard),
 *  or "" with `error` set. Called on the message thread. */
static bool partNotes(const ProjectState& project, const std::string& partId, std::vector<FitNote>& out,
                      std::string& name, std::string& error) {
    for (const auto& track : project.tracks)
        for (const auto& region : track.regions) {
            if (region.id != partId) continue;
            if (region.type != RegionType::Midi) { error = "Region " + partId + " is not a part with notes (a MIDI region)."; return false; }
            for (const auto& n : region.midiNotes) {
                if (n.startBeat >= region.lengthBeats || n.lengthBeats <= 0) continue;
                out.push_back({region.startBeat + n.startBeat, region.startBeat + std::min(n.startBeat + n.lengthBeats, region.lengthBeats),
                               n.pitch, n.velocity});
            }
            name = "\"" + track.name + "\" (region " + partId + ")" + (region.loopEnabled ? ", its loop repeats not counted" : "");
            if (out.empty()) { error = "The part " + name + " has no notes to check."; return false; }
            return true;
        }
    error = "There is no region " + partId + ".";
    return false;
}

/** The sheet's turn points on this recording, on the song's beats. */
static std::vector<FitTurn> sheetTurns(const ProjectState& project, const std::string& vocalId, const DeliveryClock& clock) {
    std::vector<FitTurn> out;
    for (const auto& p : project.heardSheet)
        if (p.regionId == vocalId && p.kind == "turn") out.push_back({p.id, p.text, clock.beatAt(p.atSeconds), p.atSeconds});
    return out;
}

/** The sung notes and phrases, moved from take seconds onto the song's beats. Job thread. */
static void sungOnBeats(const PitchProfile& profile, const DeliveryReading& reading, const DeliveryClock& clock, FitInput& in) {
    for (const auto& n : profile.noteEvents)
        in.sung.push_back({clock.beatAt(n.startSec), clock.beatAt(n.startSec + n.durationSec), n.targetPitch, 0.8f});
    for (const auto& p : reading.phrases) in.phrases.push_back({clock.beatAt(p.start), clock.beatAt(p.end), p.againstTypicalDb});
}

std::string enqueueFitCheck(const ProjectState& project, const std::string& vocalId, const std::string& partId,
        std::function<void(const Job&)> completion, std::string& error) {
    error.clear();
    try {
        const Region* selected = nullptr; PitchRequest q;
        if (!analysisRequest(project, vocalId, "", selected, q, error)) return {};
        const auto clock = deliveryClock(project, *selected);
        if (!clock.beatAt) { error = "The fit was not checked. " + clock.whyUnknown; return {}; }
        FitInput in;
        if (!partNotes(project, partId, in.part, in.partName, error)) return {};
        in.turns = sheetTurns(project, vocalId, clock);
        in.beatsPerBar = clock.beatsPerBar;
        // R39, the fifth check: the part's own walk against the song's, the song's read WITHOUT this part.
        const auto part = song_feel::partFeel(project, partId);
        const auto song = song_feel::effectiveFeel(project, partId);
        in.partIsDrums = part.isDrums;
        in.partFeel = part.reading.feel; in.partFeelWhy = part.reading.why;
        in.songFeel = song.feel; in.songFeelFrom = song.from; in.songFeelWhy = song.why;
        for (const auto& track : project.tracks)
            for (const auto& region : track.regions) if (region.id == vocalId) in.vocalName = "\"" + track.name + "\" (region " + vocalId + ")";
        return JobQueue::getSharedJobQueue().enqueue("fit_check", "Check the fit: " + q.label, listeningCostSeconds(q, 0.07),
            [q, clock, in](auto cancelled, auto progress, std::string& failure, std::string& output) mutable {
                PitchProfile profile; std::vector<float> levels;
                progress(.05f);
                if (!analyzeSourceInPieces(q, cancelled, progress, profile, failure, &levels) || cancelled()) return false;
                if (!sourceUnchanged(q)) { failure = "The take changed while it was being read; check again."; return false; }
                const double hopSec = static_cast<double>(pitchOptionsFor(profile.sampleRate).hopSize) / profile.sampleRate;
                sungOnBeats(profile, readDelivery(profile.frames, levels, hopSec, profile.noteEvents, clock), clock, in);
                output = fitCheckText(in) + (clock.barsNote.empty() ? std::string() : clock.barsNote + "\n")
                       + "Source: take " + q.sourceTake + ", sha256 " + juce::SHA256(juce::File(q.sourcePath)).toHexString().toStdString() + ".\n";
                progress(1); return true;
            }, std::move(completion));
    } catch (const std::exception& e) { error = std::string("Cannot check the fit: ") + e.what(); return {}; }
}
} // namespace MusiqueBox
