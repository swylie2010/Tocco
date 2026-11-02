#pragma once
/* F77 worker preparation shared by GUI and agent routes. */
#include "MovieService.h"
#include "StateModels.h"
#include "MovieCommands.h"
namespace MusiqueBox {
struct MovieImportResult { MovieReference movie; std::string referenceAudio; };
class ImportMovieCommand : public DescriptiveCommand {
public:
    explicit ImportMovieCommand(MovieImportResult prepared) : prepared_(std::move(prepared)) {}
    bool execute(ProjectState& song) override;
    bool undo(ProjectState& song) override;
    std::string getName() const override { return "Import Movie"; }
    bool affectsMidiNotes() const override { return false; }
    void collectReferencedFiles(std::vector<std::string>& paths, const ProjectState&) const override {
        paths.push_back(prepared_.movie.path); paths.push_back(before_.path);
        if (!prepared_.referenceAudio.empty()) paths.push_back(prepared_.referenceAudio);
    }
private:
    MovieImportResult prepared_;
    MovieReference before_;
    std::string trackId_, regionId_;
};
MovieResult prepareMovieImport(const ProjectState&, const std::string& path, bool audio,
                              MovieImportResult&, const std::function<bool()>& cancelled = {});
MovieResult renderMovieDelivery(const ProjectState&, const std::string& destination,
                               bool mixOriginal, bool movieOutput, const std::function<bool()>& cancelled = {});
}
