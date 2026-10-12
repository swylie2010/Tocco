/*
==============================================================================
    VersionReview.cpp -- comparing and auditioning versions (VersionReview.h).

    Reading order: sides (what "current" and "v0001" each become) -> compare
    -> the audition range -> render, write, measure -> JSON.
==============================================================================
*/
#include "VersionReview.h"

#include <engine/OfflineRenderService.h>
#include <shadow/ShadowState.h>
#include <state/PathUtils.h>

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_cryptography/juce_cryptography.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>

namespace MusiqueBox {
namespace {

/** One side of a comparison or an audition, ready to use. */
struct Side {
    bool ok{false};
    std::string error;
    std::string label;
    ProjectState song;
    SoundIdentity sounds;
    std::vector<std::string> warnings;
};

/** The song as it is now: its sounds are whatever bytes sit at their paths today. */
Side currentSide(const ProjectState& current)
{
    Side side;
    side.label = sideLabel(kCurrentSongSide, {});
    // Through the same write-then-read a version's song went through. Loading fills in
    // what a file leaves implicit (a take-less region comes back holding "Take 1"), so an
    // in-memory song compared with a loaded one would differ by the loader, not by music:
    // measured on the first run of this stage's proof, which reported a take removed.
    std::string parseError;
    if (!deserializeProject(versionSnapshotJson(current), side.song, &parseError)) {
        side.error = "The song as it is now could not be read back for comparing: " + parseError;
        return side;
    }
    side.song.projectFilePath = current.projectFilePath;       // where its sounds are found
    side.song.sandboxProjectRoot = current.sandboxProjectRoot;
    side.ok = true;
    auto song = std::make_shared<const ProjectState>(side.song);
    auto cache = std::make_shared<std::map<std::string, std::string>>();
    side.sounds = [song, cache](const std::string& ref, AssetRefKind kind) -> std::string {
        if (kind == AssetRefKind::SfzInstrument) return ref;  // an index of samples: compared by where it points
        if (const auto it = cache->find(ref); it != cache->end()) return it->second;
        const auto file = resolveAssetPath(ref, *song);
        const auto identity = (file != juce::File() && file.existsAsFile())
            ? "sound:" + juce::SHA256(file).toHexString().toStdString() : "missing:" + ref;
        return (*cache)[ref] = identity;
    };
    return side;
}

/** A reference a damaged sound was pointed away from, back to the name it had. */
std::string withoutUnavailableSuffix(const std::string& ref)
{
    const auto at = ref.find(".unavailable-from-");
    return at == std::string::npos ? ref : ref.substr(0, at);
}

/** A version: its sounds are what it KEPT, whatever now sits at the same paths. */
Side versionSide(const ProjectState& current, const std::string& id, SoundPlacement placement,
                 const std::function<bool()>& isCancelled)
{
    Side side;
    auto prep = prepareVersionSong(current, id, placement, isCancelled);
    if (!prep.ok) { side.error = prep.error; return side; }
    side.ok = true;
    side.label = sideLabel(id, prep.version);
    side.warnings = prep.unavailable;
    side.warnings.insert(side.warnings.end(), prep.missingProcessing.begin(), prep.missingProcessing.end());
    auto manifest = std::make_shared<std::map<std::string, VersionMediaEntry>>();
    for (const auto& e : prep.version.media) (*manifest)[e.reference] = e;
    side.sounds = [manifest](const std::string& ref, AssetRefKind) -> std::string {
        const auto it = manifest->find(withoutUnavailableSuffix(ref));
        if (it == manifest->end()) return ref;
        if (it->second.status == VersionMediaStatus::Kept) return "sound:" + it->second.sha256;
        if (it->second.status == VersionMediaStatus::UnavailableWhenSaved) return "missing:" + it->first;
        return ref;
    };
    side.song = std::move(prep.restored);
    return side;
}

Side loadSide(const ProjectState& current, const std::string& side, SoundPlacement placement,
              const std::function<bool()>& isCancelled)
{
    if (side == kCurrentSongSide) return currentSide(current);
    return versionSide(current, side, placement, isCancelled);
}

} // namespace

std::string validateVersionSide(const std::string& side)
{
    if (side == kCurrentSongSide || isValidVersionId(side)) return {};
    return "'" + side + "' is neither a version id (like v0001) nor \"current\" (the song as it is now).";
}

std::string sideLabel(const std::string& side, const ProjectVersion& version)
{
    if (side == kCurrentSongSide) return "the song as it is now";
    return "'" + version.label + "' (" + version.id + ")";
}

VersionComparisonResult compareVersionSides(const ProjectState& current, const std::string& fromSide,
                                            const std::string& toSide, const std::function<bool()>& isCancelled)
{
    VersionComparisonResult result;
    for (const auto& s : {fromSide, toSide})
        if (auto why = validateVersionSide(s); !why.empty()) { result.error = why; return result; }
    try {
        auto from = loadSide(current, fromSide, SoundPlacement::CheckOnly, isCancelled);
        if (!from.ok) { result.error = from.error; return result; }
        auto to = loadSide(current, toSide, SoundPlacement::CheckOnly, isCancelled);
        if (!to.ok) { result.error = to.error; return result; }
        if (isCancelled && isCancelled()) { result.error = "Cancelled. Nothing was compared."; return result; }
        result.comparison = compareSongs(from.song, to.song, from.sounds, to.sounds);
        result.comparison.fromLabel = from.label;
        result.comparison.toLabel = to.label;
        result.comparison.warnings = from.warnings;
        for (const auto& w : to.warnings)
            if (std::find(from.warnings.begin(), from.warnings.end(), w) == from.warnings.end()) result.comparison.warnings.push_back(w);
        result.ok = true;
    } catch (const std::exception& e) {
        result.error = std::string("Comparing the versions failed: ") + e.what();
    }
    return result;
}

// ---------------------------------------------------------------------------
// Audition
// ---------------------------------------------------------------------------

void resolveAuditionRange(const ProjectState& current, const ProjectState& side, AuditionRequest& request)
{
    if (request.endBeat <= request.startBeat) {
        const bool cycle = current.loopActive && current.loopEnd > current.loopStart;
        request.startBeat = cycle ? current.loopStart : 0.0;
        request.endBeat = cycle ? current.loopEnd : std::max(getLastRegionEnd(current), getLastRegionEnd(side));
    }
    request.startBeat = std::max(0.0, request.startBeat);
    // The cap is a length of TIME, laid down along the side's own tempo map from the start.
    const double capBeat = side.tempoMap.advanceSeconds(request.startBeat, kAuditionMaxSeconds, side.bpm);
    request.endBeat = std::min(request.endBeat, capBeat);
}

namespace {

void measure(const juce::AudioBuffer<float>& buffer, AuditionResult& result)
{
    double sumSquares = 0.0;
    std::int64_t count = 0;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch) {
        const auto* data = buffer.getReadPointer(ch);
        for (int i = 0; i < buffer.getNumSamples(); ++i) {
            result.peak = std::max(result.peak, std::abs(data[i]));
            sumSquares += static_cast<double>(data[i]) * data[i];
        }
        count += buffer.getNumSamples();
    }
    result.rms = count > 0 ? static_cast<float>(std::sqrt(sumSquares / static_cast<double>(count))) : 0.0f;
}

std::string auditionSentence(const AuditionResult& r, const ProjectState& song)
{
    // "bar 1, beat 1 to bar 2, beat 1": the end is where the sound STOPS, which a bare
    // "bar 1 to bar 2" misreads as two whole bars.
    const auto at = [&song](double beat) {
        const auto pos = song.timeSignatureMap.barAtBeat(beat, song.timeSignatureNumerator, song.timeSignatureDenominator);
        return "bar " + std::to_string(pos.bar) + ", beat " + juce::String(pos.beatInBar + 1.0, 2).trimCharactersAtEnd("0").trimCharactersAtEnd(".").toStdString();
    };
    std::string text = "Playing " + r.label + ", from " + at(r.startBeat) + " to " + at(r.endBeat)
                     + " (" + juce::String(r.seconds, 1).toStdString() + " s).";
    if (r.peak <= 0.0f) text += " It is silent over this range.";
    if (r.gain < 1.0) {
        // Said in words, with the numbers, so a level change is never made silently.
        text += " It was above full scale (peak " + juce::String(20.0 * std::log10(static_cast<double>(r.peak)), 1).toStdString()
              + " dBFS), so it was made " + juce::String(-20.0 * std::log10(r.gain), 1).toStdString()
              + " dB quieter to avoid clipping. The peak and level figures are from before that change.";
    }
    if (!r.unavailable.empty()) text += " " + std::to_string(r.unavailable.size()) + " thing(s) cannot be heard: " + r.unavailable.front();
    return text;
}

bool renderSide(const Side& side, AuditionRequest& request, const std::function<bool()>& isCancelled,
                const std::function<void(float)>& onProgress, AuditionResult& result, juce::AudioBuffer<float>& out)
{
    OfflineRenderParams params;
    params.startBeat = request.startBeat;
    params.endBeat = request.endBeat;
    params.sampleRate = request.sampleRate;
    params.isCancelled = isCancelled;
    params.onProgress = onProgress;
    auto rendered = OfflineRenderService::renderToBuffer(side.song, params);
    if (!rendered.success) {
        result.cancelled = isCancelled && isCancelled();
        result.error = result.cancelled ? "Cancelled. Nothing was rendered." : "The audition could not be rendered: " + rendered.errorMessage;
        return false;
    }
    out = std::move(rendered.buffer);
    return true;
}

/** Everything a person and an agent are told about a finished audition. */
void describeAudition(const Side& side, const AuditionRequest& request, const juce::File& file,
                      const std::shared_ptr<juce::AudioBuffer<float>>& buffer, AuditionResult& result)
{
    result.label = side.label;
    result.unavailable = side.warnings;
    result.filePath = file.getFullPathName().toStdString();
    result.startBeat = request.startBeat;
    result.endBeat = request.endBeat;
    result.sampleRate = request.sampleRate;
    result.seconds = static_cast<double>(buffer->getNumSamples()) / request.sampleRate;
    result.sentence = auditionSentence(result, side.song);
    if (request.keepBuffer) result.buffer = buffer;
    result.ok = true;
}

} // namespace

AuditionResult renderVersionAudition(const ProjectState& current, AuditionRequest request,
                                     const std::function<bool()>& isCancelled,
                                     const std::function<void(float)>& onProgress)
{
    AuditionResult result;
    result.side = request.side;
    const auto store = versionStoreFolder(current);
    if (store == juce::File()) { result.error = versionsNeedSavedSongSentence(); return result; }
    if (auto why = validateVersionSide(request.side); !why.empty()) { result.error = why; return result; }
    try {
        const auto side = loadSide(current, request.side, SoundPlacement::AuditionCopy, isCancelled);
        if (!side.ok) { result.error = side.error; return result; }
        resolveAuditionRange(current, side.song, request);
        if (request.endBeat <= request.startBeat) { result.error = "There is nothing to hear: " + side.label + " has no regions."; return result; }
        auto buffer = std::make_shared<juce::AudioBuffer<float>>();
        if (!renderSide(side, request, isCancelled, onProgress, result, *buffer)) return result;
        const auto file = versionAuditionFolder(store).getChildFile(juce::String(request.side) + ".wav");
        // R30 s2 (A30-05): the RAW peak and level first, then the protective gain, applied to the buffer that is
        // both written and played, then the file read back and measured. A render over full scale is told, not clipped.
        measure(*buffer, result);
        result.gain = commonAuditionGain(static_cast<double>(result.peak));
        if (!writeAuditionFile(file, *buffer, request.sampleRate, 24, result.gain, result.fileInfo, result.error))
            return result;
        describeAudition(side, request, file, buffer, result);
    } catch (const std::exception& e) {
        result.error = std::string("The audition failed: ") + e.what();
    }
    return result;
}

juce::var auditionResultToVar(const AuditionResult& r)
{
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("side", juce::String(r.side));
    o->setProperty("label", juce::String(r.label));
    o->setProperty("sentence", juce::String(r.sentence));
    o->setProperty("file", juce::String(r.filePath));
    o->setProperty("start_beat", r.startBeat);
    o->setProperty("end_beat", r.endBeat);
    o->setProperty("seconds", r.seconds);
    o->setProperty("sample_rate", r.sampleRate);
    o->setProperty("peak", r.peak);
    o->setProperty("rms", r.rms);
    o->setProperty("file_measurements", r.fileInfo.toVar());
    o->setProperty("source_overload", r.gain < 1.0);
    o->setProperty("audition_gain", r.gain);
    o->setProperty("audition_gain_db", r.gain > 0.0 ? 20.0 * std::log10(r.gain) : -180.0);
    juce::Array<juce::var> missing;
    for (const auto& u : r.unavailable) missing.add(juce::String(u));
    o->setProperty("cannot_be_heard", missing);
    return juce::var(o.get());
}

} // namespace MusiqueBox
