/* F77: expensive media work belongs to jobs; only prepared metadata reaches commands. */
#include "MovieJobs.h"
#include "PathUtils.h"
#include "PublishService.h"
#include <engine/AudioEngine.h>
namespace MusiqueBox {
bool ImportMovieCommand::execute(ProjectState& song) {
    mErrorMsg = movieMetadataError(prepared_.movie);
    if (!mErrorMsg.empty()) return false;
    if (!prepared_.referenceAudio.empty() && song.tracks.size() >= AudioEngine::kMaxTracks) {
        mErrorMsg = "No room for the movie reference audio track."; return false;
    }
    before_ = song.movie;
    if (!prepared_.referenceAudio.empty()) {
        if (trackId_.empty()) trackId_ = "trk_" + std::to_string(song.nextTrackId++);
        if (regionId_.empty()) regionId_ = "rgn_" + std::to_string(song.nextRegionId++);
        Track track; track.id = trackId_; track.name = "Movie reference audio"; track.type = TrackType::Audio;
        Region region; region.id = regionId_; region.name = track.name; region.type = RegionType::Audio;
        region.fileReference = prepared_.referenceAudio; region.loopBpmPolicy = "ignore"; region.fixedPitch = true;
        region.startBeat = song.tempoMap.secondsToBeats(std::max(0.0, prepared_.movie.offsetSeconds), song.bpm);
        region.lengthBeats = song.tempoMap.secondsToBeats(prepared_.movie.durationSeconds + std::max(0.0, prepared_.movie.offsetSeconds), song.bpm) - region.startBeat;
        track.regions.push_back(std::move(region)); song.tracks.push_back(std::move(track));
    }
    song.movie = prepared_.movie; return true;
}
bool ImportMovieCommand::undo(ProjectState& song) {
    if (!trackId_.empty()) song.tracks.erase(std::remove_if(song.tracks.begin(), song.tracks.end(),
        [this](const Track& track) { return track.id == trackId_; }), song.tracks.end());
    song.movie = before_; return true;
}
MovieResult prepareMovieImport(const ProjectState& song, const std::string& path, bool audio,
                              MovieImportResult& output, const std::function<bool()>& cancelled) {
    juce::File source;
    if (!isPathSafe(path, song, source, true)) return {false, "Movie import path is not permitted."};
    MovieReference movie;
    auto result = MovieService::probe(path, movie);
    if (!result.success) return result;
    if (cancelled && cancelled()) return {false, "Movie import cancelled."};
    std::string error;
    auto owned = ingestAsset(song, juce::File(juce::String(path)), error);
    if (owned.empty()) return {false, error};
    movie.path = resolveAssetPath(owned, song).getFullPathName().toStdString();
    if (!MovieService::sourceMatches(movie)) return {false, "Movie changed while importing."};
    if (audio && movie.hasAudio) {
        auto wav = juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("tocco-movie-reference", ".wav");
        result = MovieService::extractAudio(movie, wav.getFullPathName().toStdString(), cancelled);
        if (result.success) output.referenceAudio = ingestAsset(song, wav, error);
        wav.deleteFile();
        if (!result.success || output.referenceAudio.empty()) return {false, result.success ? error : result.error};
    }
    movie.path = owned; output.movie = movie;
    return {true, {}};
}
namespace {
MovieResult renderMovieSource(const ProjectState& song, const MovieReference& movie,
                              const juce::File& folder, const std::function<bool()>& cancelled,
                              std::string& sourcePath) {
    if (cancelled && cancelled()) return {false, "Movie export cancelled."};
    const double songEnd = getLastRegionEnd(song);
    const double movieEnd = movie.durationSeconds + movie.offsetSeconds;
    if (songEnd <= 0 || movieEnd <= 0) {
        // An empty song deliberately supplies silence. The aligner pads this
        // one-sample WAV to the movie's duration without inventing a song region.
        auto file = folder.getChildFile("silence.wav");
        juce::WavAudioFormat wav; auto stream = file.createOutputStream();
        if (!stream) return {false, "Cannot create silent soundtrack source."};
        std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(stream.release(),48000,2,24,{},0));
        juce::AudioBuffer<float> silence(2,1); silence.clear();
        if (!writer || !writer->writeFromAudioSampleBuffer(silence,0,1)) return {false, "Cannot write silent soundtrack source."};
        sourcePath = file.getFullPathName().toStdString(); return {true,{}};
    }
    PublishParams params;
    params.destinationFolder = folder.getFullPathName().toStdString(); params.format = "wav";
    params.bitDepth = 24; params.sampleRate = 48000; params.isCancelled = cancelled;
    params.endBeat = std::min(songEnd, song.tempoMap.secondsToBeats(movieEnd, song.bpm));
    auto rendered = PublishService::publishSong(song, params);
    sourcePath = rendered.exportedAudioPath;
    return {rendered.success, rendered.errorMessage};
}
}
MovieResult renderMovieDelivery(const ProjectState& song, const std::string& destination,
                               bool mixOriginal, bool movieOutput, const std::function<bool()>& cancelled) {
    juce::File allowed; std::string error;
    if (!resolveExportDestination("destination", juce::File(juce::String(destination)).getParentDirectory().getFullPathName().toStdString(), song, allowed, error)) return {false, error};
    auto movie = song.movie;
    movie.path = resolveAssetPath(movie.path, song).getFullPathName().toStdString();
    MovieReference verified;
    auto checked = MovieService::probe(movie.path, verified);
    if (!checked.success) return checked;
    if (verified.identity != movie.identity) return {false, "Movie changed; relink it before export."};
    auto folder = projectRootDir(song).getNonexistentChildFile(".movie-render", "", false);
    if (!folder.createDirectory()) return {false, "Cannot create movie render workspace."};
    struct Cleanup { juce::File folder; ~Cleanup() { folder.deleteRecursively(); } } cleanup{folder};
    std::string sourcePath;
    auto rendered = renderMovieSource(song, movie, folder, cancelled, sourcePath);
    if (!rendered.success) return rendered;
    return MovieService::exportSoundtrack(movie, sourcePath, destination, mixOriginal, movieOutput, cancelled);
}
}
