/* F77: reachable movie import, picture and soundtrack delivery. Every heavy
   operation runs in Jobs; only prepared metadata is committed on the UI thread. */
#include "MainComponent.h"
#include <state/MovieJobs.h>
#include <state/PathUtils.h>
namespace MusiqueBox {
void MainComponent::triggerImportMovieDialog() {
    mFileChooser = std::make_unique<juce::FileChooser>("Import reference movie", juce::File{}, "*.mp4;*.m4v;*.mov");
    juce::Component::SafePointer<MainComponent> safe(this);
    mFileChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safe](const juce::FileChooser& chooser) { if (safe && chooser.getResult().existsAsFile()) safe->queueMovieImport(chooser.getResult()); });
}
void MainComponent::queueMovieImport(const juce::File& file) {
    auto* dialog = new juce::AlertWindow("Import Movie", "One movie per song. Importing replaces the reference movie; Undo restores it. Optional audio becomes an independent track; moving the movie offset does not move that track.", juce::AlertWindow::QuestionIcon);
    dialog->addComboBox("audio", {"Picture only", "Also import reference audio"}, "Reference audio:");
    dialog->getComboBoxComponent("audio")->setSelectedItemIndex(0);
    dialog->addButton("Import", 1); dialog->addButton("Cancel", 0);
    juce::Component::SafePointer<MainComponent> safe(this);
    dialog->enterModalState(true, juce::ModalCallbackFunction::create([safe, dialog, file](int choice) {
        if (!safe || choice != 1) return;
        const bool audio = dialog->getComboBoxComponent("audio")->getSelectedItemIndex() == 1;
        auto prepared = std::make_shared<MovieImportResult>();
        auto context = safe->makeProjectJobContext({"movie"});
        auto alive = std::weak_ptr<int>(safe->mAliveToken); auto* component = safe.getComponent();
        safe->getJobQueue().enqueue("import_movie", "Import Movie", 30,
            [song = safe->mProject, file, audio, prepared](auto cancelled, auto, std::string& error, std::string&) {
                auto result = prepareMovieImport(song, file.getFullPathName().toStdString(), audio, *prepared, cancelled);
                error = result.error; return result.success;
            }, [alive, component, prepared, context](const Job& job) {
                if (alive.expired() || job.status != JobStatus::Done) return;
                if (!component->claimProjectJobCompletion(job, context, "Movie import")) return;
                component->executeCommandWithGUIFeedback(std::make_unique<ImportMovieCommand>(*prepared));
                component->showMovieWindow();
            }, "", nullptr, context);
    }), true);
}
void MainComponent::showMovieWindow() {
    if (mProject.movie.path.empty()) { flashWarning("Import a movie from the File menu first."); return; }
    if (!mMovieWindow) {
        juce::Component::SafePointer<MainComponent> safe(this);
        mMovieWindow = std::make_unique<HelpWindow>("Movie", [safe] {
            juce::MessageManager::callAsync([safe] { if (safe) safe->mMovieWindow.reset(); });
        });
        auto* panel = new MoviePanel([this] { return mEngine.getTransportSeconds(); }, [this](double seconds) {
            executeCommandWithGUIFeedback(std::make_unique<SetMovieOffsetCommand>(seconds));
        });
        mMovieWindow->setContentOwned(panel, true); mMovieWindow->centreWithSize(720, 480);
    }
    auto movie = mProject.movie;
    movie.path = resolveAssetPath(movie.path, mProject).getFullPathName().toStdString();
    dynamic_cast<MoviePanel*>(mMovieWindow->getContentComponent())->setMovie(movie);
    mMovieWindow->setVisible(true); mMovieWindow->toFront(true);
}
void MainComponent::triggerMovieExportDialog() {
    if (mProject.movie.path.empty()) { flashWarning("Import a movie before exporting its soundtrack."); return; }
    auto* dialog = new juce::AlertWindow("Finish Song: Soundtrack / Movie",
        "Uses the movie's time window. Song time before the movie start is cropped; uncovered time is silence. Musical tails past the end are cut. MP4/AAC may add encoder padding. The original movie is preserved.", juce::AlertWindow::QuestionIcon);
    dialog->addComboBox("format", {"Movie copy (MP4)", "Aligned soundtrack (WAV)"}, "Deliver:");
    dialog->addComboBox("audio", {"Replace original audio", "Mix original audio with soundtrack"}, "Original audio:");
    for (auto name : {"format", "audio"}) dialog->getComboBoxComponent(name)->setSelectedItemIndex(0);
    dialog->addButton("Choose destination", 1); dialog->addButton("Cancel", 0);
    juce::Component::SafePointer<MainComponent> safe(this);
    dialog->enterModalState(true, juce::ModalCallbackFunction::create([safe, dialog](int choice) {
        if (!safe || choice != 1) return;
        bool movieOutput = dialog->getComboBoxComponent("format")->getSelectedItemIndex() == 0;
        bool mix = dialog->getComboBoxComponent("audio")->getSelectedItemIndex() == 1;
        safe->mFileChooser = std::make_unique<juce::FileChooser>("Export soundtrack", juce::File{}, movieOutput ? "*.mp4" : "*.wav");
        safe->mFileChooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::warnAboutOverwriting,
            [safe, movieOutput, mix](const juce::FileChooser& chooser) {
                if (safe && chooser.getResult() != juce::File{}) safe->queueMovieExport(chooser.getResult().withFileExtension(movieOutput ? ".mp4" : ".wav"), mix, movieOutput);
            });
    }), true);
}
void MainComponent::queueMovieExport(const juce::File& destination, bool mixOriginal, bool movieOutput) {
    const auto context = makeProjectJobContext({"movie"});
    getJobQueue().enqueue("export_movie", "Export soundtrack / movie", 60,
        [song = mProject, destination, mixOriginal, movieOutput](auto cancelled, auto, std::string& error, std::string& reference) {
            auto result = renderMovieDelivery(song, destination.getFullPathName().toStdString(), mixOriginal, movieOutput, cancelled);
            error = result.error; if (result.success) reference = destination.getFullPathName().toStdString(); return result.success;
        }, nullptr, "", nullptr, context);
    showFlash("Soundtrack export queued. See Jobs for progress or Cancel.", MetalStatusBar::Severity::Ok);
}
}
