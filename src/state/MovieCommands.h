#pragma once
/* F77: the same undoable movie edits serve the window and agent. Preparation is worker-only. */
#include "Command.h"
#include "MoviePersistence.h"
namespace MusiqueBox {
/** Commit a worker-prepared owned movie. No decoding or hashing occurs on the message thread. */
class SetMovieCommand : public DescriptiveCommand {
public:
    explicit SetMovieCommand(MovieReference movie) : movie_(std::move(movie)) {}
    bool execute(ProjectState& p) override {
        mErrorMsg = movieMetadataError(movie_);
        if (!mErrorMsg.empty()) return false;
        before_ = p.movie; p.movie = movie_; return true;
    }
    bool undo(ProjectState& p) override { p.movie = before_; return true; }
    std::string getName() const override { return "Import Movie"; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }
    void collectReferencedFiles(std::vector<std::string>& out, const ProjectState&) const override {
        if (!movie_.path.empty()) out.push_back(movie_.path);
        if (!before_.path.empty()) out.push_back(before_.path);
    }
private:
    MovieReference movie_, before_;
};
/** Offset is seconds, independent of project tempo. */
class SetMovieOffsetCommand : public DescriptiveCommand {
public:
    explicit SetMovieOffsetCommand(double seconds) : seconds_(seconds) {}
    bool execute(ProjectState& p) override {
        if (p.movie.path.empty()) { mErrorMsg = "Import a movie first."; return false; }
        if (!std::isfinite(seconds_) || std::abs(seconds_) > 86400) { mErrorMsg = "Movie offset exceeds 24 hours."; return false; }
        before_ = p.movie.offsetSeconds; p.movie.offsetSeconds = seconds_; return true;
    }
    bool undo(ProjectState& p) override { p.movie.offsetSeconds = before_; return true; }
    std::string getName() const override { return "Set Movie Offset"; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }
private:
    double seconds_, before_{0};
};
class ClearMovieCommand : public SetMovieCommand {
public:
    ClearMovieCommand() : SetMovieCommand({}) {}
    std::string getName() const override { return "Remove Movie"; }
};
}
