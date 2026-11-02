#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include <state/StateModels.h>
#include <state/LoopShelfChoices.h>
#include <engine/AudioEngine.h>
#include <engine/LoopAudition.h>
#include <atomic>
#include <memory>
#include <map>
#include <set>
#include <utility>
#include <vector>
#include <string>

namespace MusiqueBox {

class LoopLibrary;
struct LoopAsset;

class LoopBrowserPanel : public juce::Component,
                         public juce::ListBoxModel,
                         public juce::Button::Listener,
                         public juce::TextEditor::Listener,
                         private juce::ChangeListener {
public:
    LoopBrowserPanel(ProjectState& project, AudioEngine& engine, juce::AudioDeviceManager* deviceManager = nullptr);
    ~LoopBrowserPanel() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    // --- ListBoxModel Implementation ---
    int getNumRows() override;
    void paintListBoxItem(int rowNumber, juce::Graphics& g, int width, int height, bool rowIsSelected) override;
    void listBoxItemClicked(int rowNumber, const juce::MouseEvent& event) override;
    void listBoxItemDoubleClicked(int rowNumber, const juce::MouseEvent& event) override;
    void selectedRowsChanged(int row) override;
    void returnKeyPressed(int row) override;
    juce::String getTooltipForRow(int row) override;
    juce::String getNameForRow(int row) override;
    juce::var getDragSourceDescription(const juce::SparseSet<int>& rowsToDrag) override;

    // --- Listeners ---
    void buttonClicked(juce::Button* button) override;
    void textEditorTextChanged(juce::TextEditor& editor) override;

    void setLoopsFolder(const juce::File& folder);
    juce::File getLoopsFolder() const { return mLoopsFolder; }
    void visibilityChanged() override;
    void stopPreview();
    bool isPreviewActive() const;
    juce::File getPreviewingFile() const;
    /** Hands this loop to the one preview output (replacing whatever was auditioning). `kind` labels it for the status line and agents. */
    void previewLoop(const juce::File& file, PreviewKind kind = PreviewKind::Loop);

    // --- Public Getters for Testing ---
    juce::ComboBox& getKeyFilterCombo() { return mKeyFilterCombo; }
    juce::ComboBox& getGenreFilterCombo() { return mGenreFilterCombo; }
    juce::ComboBox& getInstrumentFilterCombo() { return mInstrumentFilterCombo; }
    juce::ComboBox& getTagFilterCombo() { return mTagFilterCombo; }
    juce::ComboBox& getShelfViewCombo() { return mShelfViewCombo; }
    juce::ToggleButton& getFavoriteButton() { return mFavoriteButton; }
    juce::ListBox& getLoopListBox() { return mListBox; }
    juce::ToggleButton& getAuditionTrimButton() { return mAuditionTrimButton; }
    juce::Label& getMicrotonalWarningLabel() { return mMicrotonalWarningLabel; }
    juce::TextEditor& getLoopBpmEditor() { return mLoopBpmEditor; }
    const juce::Array<juce::File>& getFilteredFiles() const { return mFilteredFiles; }
    juce::ToggleButton& getHidePlaceholdersButton() { return mHidePlaceholdersButton; }
    juce::Label& getPackSummaryLabel() { return mPackSummaryLabel; }
    juce::Label& getScanStatusLabel() { return mScanStatusLabel; }
    juce::TextButton& getRemoveFolderButton() { return mRemoveFolderButton; }
    juce::TextButton& getRescanButton() { return mRescanButton; }
    juce::TextButton& getCancelScanButton() { return mCancelScanButton; }
    juce::TextEditor& getLoopKeyEditor() { return mLoopKeyEditor; }
    juce::TextButton& getSaveMetadataButton() { return mSaveMetadataButton; }

    /** Writes a user correction into the folder manifest read by BOTH preview and insertion. */
    bool setUserMetadata(const juce::File& file, double bpm, const juce::String& key,
                         juce::String& error);

    /** The label a placeholder row wears, defined once so the test asserts the
        text a person actually reads rather than a copy of it. */
    static const char* placeholderRowLabel() { return "PLACEHOLDER"; }

    /** The chip the label sits in. Named here so a test can assert the label was
        DRAWN -- the defect this milestone repairs is a flag that was read into a
        struct and then read by no paint or layout code at all. */
    static juce::Colour placeholderLabelColour() { return juce::Colour(0xfff59e0b); }
    static juce::Rectangle<int> placeholderLabelSize() { return {92, 18}; }

    /** How many of the loops currently listed admit they are not recordings. */
    int countPlaceholdersInFolder() const;

    struct LoopMetadata {
        std::string filename;
        std::string sourceFolder;
        juce::String choiceKey;
        std::string name;
        double bpm{0.0};
        std::string key;
        std::string role;
        std::string sourceCategory;
        std::string author, licence;
        std::string bpmConfidence;
        std::string keyConfidence;
        double pickupBeats{0.0};
        double tailBeats{0.0};
        double auditionTrimDb{0.0};
        std::vector<std::string> tags;
        std::string genre;
        bool isPlaceholder{false};
        bool isUserFolder{false};   ///< F52 s2: from a registered My folder, not the starter shelf.
    };

    LoopMetadata getMetadataForFile(const juce::File& file) const;

    /** Public for testing (F52 s2 multi-folder cases). Lists the starter shelf's
        selection entry plus one entry per registered My folder. */
    juce::ComboBox& getFolderSelectCombo() { return mFolderSelectCombo; }

private:
    /** Personal shelf controls share state with MCP without changing the song. */
    void initShelfControls();
    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void updateFavoriteButton();
    void toggleFavorite();
    void rememberAudition(const juce::File& file);
    juce::String shelfView() const;
    LoopShelfSnapshot mShelfChoices;
    juce::ComboBox mShelfViewCombo;
    juce::ToggleButton mFavoriteButton{"Favorite"};
    void initLayout();
    void initPreviewControls();
    void refreshFileList(bool discoverInBackground = false);
    void applyDiscoveredLibrary(const LoopLibrary& library);
    void rebuildMetadataFromLibrary(const LoopLibrary& library);
    void appendMetadataEntry(const LoopAsset& asset,
                             std::set<std::string>& keys, std::set<std::string>& genres,
                             std::set<std::string>& instruments, std::set<std::string>& tags);
    void populateFilterCombos(const std::set<std::string>& keys, const std::set<std::string>& genres,
                              const std::set<std::string>& instruments, const std::set<std::string>& tags);
    void updateFolderSelectCombo();
    void onFolderSelectionChanged();
    bool folderIsKnown(const juce::File& folder) const;
    juce::String scanStatusText(const LoopLibrary& library) const;
    void chooseFolder();
    void showPackMenu();
    void choosePack(std::string action = "install");
    void inspectPackBeforeAcquire(const std::string& target, const std::string& action);
    void createSelectedLoop();
    void runPackOperation(const std::string& action, const std::string& target);
    void removeUserFolder();
    void cancelValidationScan(const juce::String& status);

    ProjectState& mProject;
    AudioEngine& mEngine;
    juce::AudioDeviceManager* mDeviceManager;

    // F52 s2: mLoopsFolder is the folder Remove/Rescan/"Save info" currently act
    // on -- the starter shelf or one registered My folder. It is NOT the whole
    // library any more: mAllFiles always aggregates the starter shelf and every
    // entry of mUserFolders together (LoopFolderRegistry, LoopLibrary::scanAggregate),
    // regardless of which one is selected here.
    juce::File mLoopsFolder;
    std::vector<juce::File> mUserFolders;
    juce::Array<juce::File> mAllFiles;
    juce::StringArray mMissingFiles;
    juce::Array<juce::File> mFilteredFiles;
    // Folder identity matters: two registered folders may contain the same name.
    // Index once per refresh instead of linearly searching every row for each filter.
    std::map<std::pair<std::string, std::string>, LoopMetadata> mMetadataByFile;

    juce::Label mTitleLabel;
    juce::TextButton mSetFolderButton{"Add..."};
    juce::TextButton mPacksButton{"Packs..."};
    juce::TextButton mRemoveFolderButton{"Remove"};
    juce::TextButton mRescanButton{"Rescan"};
    juce::TextButton mCancelScanButton{"Cancel"};
    /** Starter shelf + one entry per registered My folder; picks which one
        mLoopsFolder names. Replaces the old single-folder mFolderLabel. */
    juce::ComboBox mFolderSelectCombo;
    juce::Label mScanStatusLabel;
    juce::String mDiscoveryProblem;
    juce::TextEditor mSearchBox;
    juce::ComboBox mKeyFilterCombo;
    juce::ComboBox mGenreFilterCombo;
    juce::ComboBox mInstrumentFilterCombo;
    juce::ComboBox mTagFilterCombo;
    juce::Label mMicrotonalWarningLabel;

    // F47 s2 (spec 2.2). What the preview is about to do to this loop, in the one
    // sentence `loopPreparationStatusLine` writes for every surface. It is ALWAYS
    // on screen and always occupies its row -- not shown only when there is news --
    // for two reasons. A row that appears and disappears makes the list jump under
    // the pointer, and §2.2's failure is SILENCE: "this loop was moved three
    // semitones" and "nothing is known about this loop" must both be readable, and
    // an absent label says neither.
    juce::Label mPreparationLabel;
    /** How loudly the line above should read. Set with the text, used in paint(),
        because the finish is only resolved there. */
    enum class PreparationTone { Neutral, WillChangeTheSound, CannotBeMatched };
    PreparationTone mPreparationTone{PreparationTone::Neutral};
    void setPreparationLine(const juce::String& text, PreparationTone tone);

    juce::ListBox mListBox;
    juce::TextButton mStopPreviewButton{"Stop"};
    juce::Slider mVolumeSlider;
    juce::ToggleButton mAuditionTrimButton{"Level trim"};
    juce::TextButton mResetAuditionButton{"Reset"};
    juce::Label mVolumeLabel;
    juce::Label mLoopBpmLabel{"Loop BPM:"};
    juce::TextEditor mLoopBpmEditor;
    juce::Label mLoopKeyLabel{"Key:"};
    juce::TextEditor mLoopKeyEditor;
    juce::TextButton mSaveMetadataButton{"Save info"};

    // F31c s2. A placeholder is a loop the pack admits is not a recording. The
    // switch is off by default: every loop in the shipped pack is a placeholder
    // today, so defaulting it on would empty the browser instead of labelling it.
    juce::ToggleButton mHidePlaceholdersButton;
    juce::Label mPackSummaryLabel;
    void updatePackSummaryLabel();

    // --- Preview Player ---
    juce::AudioFormatManager mFormatManager;
    // R30 s2: the source is shared with the one preview output (PreviewOwner), which may free it at a
    // moment this panel does not choose; the slider keeps its own handle to change the gain.
    std::shared_ptr<VolumeAudioSource> mVolumeSource;
    juce::TimeSliceThread mPreviewThread{"Loop Preview Thread"};
    PreviewToken mPreviewToken;
    juce::File mPreviewingFile;
    void clearPreviewLight();
    void finishLoopPreview(const Job&, const LoopAuditionResult&, const juce::File&, PreviewKind);
    void updatePreviewGain();
    std::string mPreviewJob;
    std::shared_ptr<std::atomic<bool>> mPreviewCancelled;
    double mMeasuredTrimDb{0.0};

    std::unique_ptr<juce::FileChooser> mFolderChooser;

    struct CachedAssetVerdict {
        juce::int64 mtime{0};
        bool isValid{true};
    };

    /** Only files this panel has actually heard back about. A file that is ABSENT
        is "not yet checked", and the row draws no verdict chip for it — which is
        what the drawing code already did, and is the honest state while the scan
        is still running. Nothing here ever means "valid because we have not
        looked". */
    std::map<std::string, CachedAssetVerdict> mAssetValidationCache;

public:
    /** Everything one background scan and the panel that started it share.

        It is a separate, panel-free object on purpose: the job holds a
        `shared_ptr` to THIS and never to anything owned by a `juce::Component`,
        so the worker thread can finish, be cancelled, or outlive the panel
        without touching a single GUI object. */
    struct ValidationScan {
        std::atomic<bool> cancelled{false};
        /** Canonical folder/content generation. Repeated refreshes reuse the
            in-flight scan instead of queueing the same corpus again. */
        std::string generation;
        /** Written only by the worker, and read only after the job reports Done,
            which the JobQueue publishes under its own mutex. */
        std::vector<std::pair<std::string, CachedAssetVerdict>> verdicts;
    };

private:
    /** Alive exactly as long as this panel is; a running job holds a `weak_ptr`
        to it and nothing else that can identify the panel.

        R27 sitting 2 tried a `juce::Component::SafePointer` here and the test
        process died with an access violation that three attempts failed to
        name. The cause: `JobQueue` copies the whole `Job`, and therefore the
        completion lambda, and therefore anything captured in it, ON ITS WORKER
        THREAD (`src/engine/JobQueue.cpp`, `copyForCallback = *currentJob`). A
        `SafePointer` is a `juce::WeakReference`, whose reference count JUCE only
        permits to be touched on the message thread, so copying one there races
        the panel's destructor. `std::weak_ptr` is thread-safe by specification
        and carries no such rule.

        THE RULE THIS ENCODES: no handle to a `juce::Component` -- pointer,
        `SafePointer`, or lambda capture of `this` -- may be stored in a JobQueue
        job. Identify the owner with a `weak_ptr` token and re-acquire on the
        message thread. */
    std::shared_ptr<int> mAliveToken = std::make_shared<int>(0);

    /** The scan currently running, kept so it can be cancelled when the folder
        changes or the panel goes away. Null when none is running. */
    std::shared_ptr<ValidationScan> mValidationScan;
    void beginLibraryDiscovery(const juce::File& starter);
    void queueLibraryDiscovery(std::shared_ptr<ValidationScan> scan,
        std::shared_ptr<LoopLibrary> library, juce::File starter, std::vector<juce::File> folders);
    void finishLibraryDiscovery(const std::shared_ptr<ValidationScan>& scan,
        const LoopLibrary& library, JobStatus status, const std::string& error);


    /** Verifies every file in the folder at BROWSER VERDICT depth (R27 sitting 2),
        on the JobQueue (R27 sitting 2b). It used to run a full YIN pitch analysis
        of all 129 loops synchronously here -- about a hundred seconds, then 362 ms
        once the verdict stopped needing a pitch track, and now it returns before
        it has checked anything, because Rule 28 allows a test-constructible path
        100 ms of synchronous message-thread work and 362 ms is not 100. */
    void preloadAssetValidationCache();

    /** Copies a finished scan's verdicts into the cache and repaints.
        MESSAGE THREAD ONLY -- it touches the panel. */
    void applyScanVerdicts(const ValidationScan& scan);


    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(LoopBrowserPanel)
};

} // namespace MusiqueBox
