#include "LoopBrowserPanel.h"
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in
#include <state/CommandVocabulary.h>
#include <state/LoopFolderRegistry.h>
#include <state/LibraryPack.h>
#include <state/CreateLoop.h>
#include <state/LoopLibrary.h>
#include <state/LoopSearch.h>
#include <engine/AssetInspector.h>
#include <engine/JobQueue.h>
#include <ui/MetalLookAndFeel.h>
#include <common/AppLogger.h>
#include <cmath>

namespace MusiqueBox {

namespace {
template <typename Index>
const LoopBrowserPanel::LoopMetadata* findBrowserMetadata(const Index& index, const juce::File& file) {
    const auto found = index.find(std::make_pair(
        file.getParentDirectory().getFullPathName().toStdString(), file.getFileName().toStdString()));
    return found == index.end() ? nullptr : &found->second;
}
}

LoopBrowserPanel::LoopBrowserPanel(ProjectState& project, AudioEngine& engine, juce::AudioDeviceManager* deviceManager)
    : mProject(project), mEngine(engine), mDeviceManager(deviceManager)
{
    writeGlobalAppLog("LoopBrowser", "Constructor entry");
    try {
        MusiqueBox::registerToccoFormats(mFormatManager);
        writeGlobalAppLog("LoopBrowser", "mFormatManager registered");
    } catch (...) {
        writeGlobalAppLog("LoopBrowser", "ERROR registering mFormatManager");
    }

    try {
        initLayout();
        writeGlobalAppLog("LoopBrowser", "initLayout done");
    } catch (const std::exception& e) {
        writeGlobalAppLog("LoopBrowser", "EXCEPTIONAL ERROR in initLayout: " + std::string(e.what()));
    } catch (...) {
        writeGlobalAppLog("LoopBrowser", "UNKNOWN EXCEPTIONAL ERROR in initLayout");
    }

    writeGlobalAppLog("LoopBrowser", "Constructor finished");
    mShelfChoices = LoopShelfChoices::read();
    LoopShelfChoices::changes().addChangeListener(this);
    libraryPackChanges().addChangeListener(this);
}

LoopBrowserPanel::~LoopBrowserPanel() {
    LoopShelfChoices::changes().removeChangeListener(this);
    libraryPackChanges().removeChangeListener(this);
    // Order matters. Cancelling first stops the scan doing more work; releasing
    // the token second is what makes every pending delivery a no-op, and it must
    // happen before any member the delivery would touch is gone.
    if (mValidationScan) mValidationScan->cancelled.store(true);
    mAliveToken.reset();
    stopPreview();
    mPreviewThread.stopThread(2000);
}

void LoopBrowserPanel::initLayout() {
    writeGlobalAppLog("LoopBrowser", "initLayout entry");
    mTitleLabel.setFont(juce::Font(14.0f, juce::Font::bold));
    mTitleLabel.setTitle("Loop library");
    mTitleLabel.setText("LOOPS", juce::dontSendNotification);
    mTitleLabel.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(mTitleLabel);
    
    mSetFolderButton.addListener(this);
    mSetFolderButton.setTooltip("Add a local loops folder as a My folder. It joins the starter shelf; nothing already registered is replaced.");
    addAndMakeVisible(mSetFolderButton);
    mRemoveFolderButton.addListener(this);
    mRemoveFolderButton.setTooltip("Remove the selected folder from Tocco. Files on disk and audio already copied into songs are not deleted.");
    addAndMakeVisible(mRemoveFolderButton);
    mRescanButton.addListener(this);
    mRescanButton.setTooltip("Rescan every registered folder and refresh availability.");
    addAndMakeVisible(mRescanButton);
    writeGlobalAppLog("LoopBrowser", "mSetFolderButton setup done");

    // F52 s2: which registered folder Remove/Rescan/"Save info" act on. The list
    // below always shows the starter shelf and every My folder together; this
    // only picks which one this row is talking about.
    mFolderSelectCombo.setTitle("Selected loop folder");
    mFolderSelectCombo.onChange = [this] { onFolderSelectionChanged(); };
    addAndMakeVisible(mFolderSelectCombo);
    mScanStatusLabel.setFont(juce::Font(10.0f));
    mScanStatusLabel.setText("Not scanned", juce::dontSendNotification);
    addAndMakeVisible(mScanStatusLabel);
    mCancelScanButton.addListener(this);
    mCancelScanButton.setTooltip("Cancel the current library scan.");
    mCancelScanButton.setVisible(false);
    addAndMakeVisible(mCancelScanButton);
    writeGlobalAppLog("LoopBrowser", "mFolderSelectCombo setup done");
    
    writeGlobalAppLog("LoopBrowser", "mSearchBox setup entry");
    try {
        mSearchBox.setTextToShowWhenEmpty("Search loops...", juce::Colours::grey);
        mSearchBox.setTitle("Search loops");
        mSearchBox.addListener(this);
        addAndMakeVisible(mSearchBox);
        writeGlobalAppLog("LoopBrowser", "mSearchBox setup completed");
    } catch (const std::exception& e) {
        writeGlobalAppLog("LoopBrowser", "EXCEPTIONAL ERROR in mSearchBox setup: " + std::string(e.what()));
    } catch (...) {
        writeGlobalAppLog("LoopBrowser", "UNKNOWN EXCEPTIONAL ERROR in mSearchBox setup");
    }

    mKeyFilterCombo.onChange = [this] { textEditorTextChanged(mSearchBox); };
    mKeyFilterCombo.setTitle("Loop key filter");
    addAndMakeVisible(mKeyFilterCombo);

    mGenreFilterCombo.onChange = [this] { textEditorTextChanged(mSearchBox); };
    mGenreFilterCombo.setTitle("Loop genre filter");
    addAndMakeVisible(mGenreFilterCombo);

    mInstrumentFilterCombo.onChange = [this] { textEditorTextChanged(mSearchBox); };
    mInstrumentFilterCombo.setTitle("Loop instrument filter");
    addAndMakeVisible(mInstrumentFilterCombo);

    mTagFilterCombo.onChange = [this] { textEditorTextChanged(mSearchBox); };
    mTagFilterCombo.setTitle("Loop tag filter");
    addAndMakeVisible(mTagFilterCombo);

    // 12pt, not the 10pt its neighbours use. This is a sentence Sowily is meant to
    // READ before committing a loop to the song, and shrinking it to match the
    // decoration around it would be the wrong trade.
    mPreparationLabel.setFont(juce::Font(12.0f, juce::Font::bold));
    mPreparationLabel.setJustificationType(juce::Justification::centredLeft);
    setPreparationLine("Select a loop to hear what it will do.", PreparationTone::Neutral);
    addAndMakeVisible(mPreparationLabel);

    mMicrotonalWarningLabel.setFont(juce::Font(10.0f, juce::Font::bold));
    mMicrotonalWarningLabel.setColour(juce::Label::textColourId, juce::Colour(0xfff59e0b));
    mMicrotonalWarningLabel.setJustificationType(juce::Justification::centred);
    mMicrotonalWarningLabel.setVisible(false);
    addAndMakeVisible(mMicrotonalWarningLabel);
    
    // The words a person reads live here, in the file the milestone's Reachability
    // manifest names. In the header they were a door check_doors.py could not find.
    mHidePlaceholdersButton.setButtonText("Hide placeholders");
    mHidePlaceholdersButton.addListener(this);
    mHidePlaceholdersButton.setTooltip("A placeholder is a loop that is not a recording of an instrument.");
    addAndMakeVisible(mHidePlaceholdersButton);

    mPackSummaryLabel.setFont(juce::Font(11.0f, juce::Font::bold));
    mPackSummaryLabel.setColour(juce::Label::textColourId, juce::Colour(0xfff59e0b));
    mPackSummaryLabel.setJustificationType(juce::Justification::centredLeft);
    mPackSummaryLabel.setVisible(false);
    addAndMakeVisible(mPackSummaryLabel);

    writeGlobalAppLog("LoopBrowser", "mListBox setup");
    mListBox.setModel(this);
    mListBox.setTitle("Available loops");
    mListBox.setRowHeight(24);
    addAndMakeVisible(mListBox);
    initShelfControls();
    mPacksButton.onClick = [this] { showPackMenu(); };
    mPacksButton.setTooltip("Install, inspect or remove an optional loop pack.");
    addAndMakeVisible(mPacksButton);
    
    writeGlobalAppLog("LoopBrowser", "initPreviewControls start");
    initPreviewControls();
    writeGlobalAppLog("LoopBrowser", "initPreviewControls finished");
}

/** Keyboard-operable shelf selector; favorites refer to files, never list rows. */
void LoopBrowserPanel::initShelfControls() {
    mShelfViewCombo.addItem("All loops", 1);
    mShelfViewCombo.addItem("Favorites", 2);
    mShelfViewCombo.addItem("Recently auditioned", 3);
    mShelfViewCombo.setSelectedId(1, juce::dontSendNotification);
    mShelfViewCombo.setTitle("Loop shelf view");
    mShelfViewCombo.onChange = [this] { textEditorTextChanged(mSearchBox); };
    addAndMakeVisible(mShelfViewCombo);
    mFavoriteButton.setTitle("Favorite selected loop");
    mFavoriteButton.setTooltip("Keep this loop in Favorites. Stored for you across songs; source files are unchanged.");
    mFavoriteButton.onClick = [this] { toggleFavorite(); };
    mFavoriteButton.setEnabled(false);
    addAndMakeVisible(mFavoriteButton);
}

juce::String LoopBrowserPanel::shelfView() const {
    return mShelfViewCombo.getSelectedId() == 2 ? "favorites"
         : mShelfViewCombo.getSelectedId() == 3 ? "recent" : "all";
}

/** Refresh on the message thread after either GUI or MCP changes the store. */
void LoopBrowserPanel::changeListenerCallback(juce::ChangeBroadcaster* source) {
    if (source == &libraryPackChanges()) { refreshFileList(); return; }
    mShelfChoices = LoopShelfChoices::read();
    textEditorTextChanged(mSearchBox);
    if (mShelfChoices.error.isNotEmpty())
        mScanStatusLabel.setText(mShelfChoices.error, juce::dontSendNotification);
}

void LoopBrowserPanel::updateFavoriteButton() {
    const int row = mListBox.getSelectedRow();
    const bool selected = row >= 0 && row < mFilteredFiles.size();
    mFavoriteButton.setEnabled(selected && mShelfChoices.error.isEmpty());
    const auto key = selected ? getMetadataForFile(mFilteredFiles[row]).choiceKey : juce::String();
    mFavoriteButton.setToggleState(mShelfChoices.favorites.contains(key), juce::dontSendNotification);
}

/** Execute the same preference command as set_loop_favorite; no song Undo entry. */
void LoopBrowserPanel::toggleFavorite() {
    const int row = mListBox.getSelectedRow();
    if (row < 0 || row >= mFilteredFiles.size()) return;
    const auto key = getMetadataForFile(mFilteredFiles[row]).choiceKey;
    SetLoopFavoriteCommand command(key, mFavoriteButton.getToggleState());
    if (!command.execute(mProject))
        mScanStatusLabel.setText(juce::String(command.getErrorMessage()), juce::dontSendNotification);
    changeListenerCallback(nullptr);
}

/** Keep library history separate from template/voice previews. */
void LoopBrowserPanel::rememberAudition(const juce::File& file) {
    const auto key = getMetadataForFile(file).choiceKey;
    if (key.isEmpty()) return;
    juce::String error;
    if (!LoopShelfChoices::remember(key, error))
        mScanStatusLabel.setText(error, juce::dontSendNotification);
    changeListenerCallback(nullptr);
}

/** Enter auditions the focused row; arrow-key selection alone stays silent. */
void LoopBrowserPanel::returnKeyPressed(int row) {
    if (row >= 0 && row < mFilteredFiles.size()) previewLoop(mFilteredFiles[row]);
}

/** Expose the complete label to keyboard/screen-reader navigation. */
juce::String LoopBrowserPanel::getNameForRow(int row) {
    if (row < 0 || row >= mFilteredFiles.size()) return {};
    const auto meta = getMetadataForFile(mFilteredFiles[row]);
    return juce::String(meta.name) + (mShelfChoices.favorites.contains(meta.choiceKey) ? ", favorite" : "");
}

/** Full name/source remain readable even when the painted row is narrow. */
juce::String LoopBrowserPanel::getTooltipForRow(int row) {
    if (row < 0 || row >= mFilteredFiles.size()) return {};
    const auto meta = getMetadataForFile(mFilteredFiles[row]);
    return juce::String(meta.name) + "\n" + juce::String(meta.role) + " / "
        + juce::String(meta.sourceCategory) + "\nAuthor: " + juce::String(meta.author)
        + "\nLicense: " + juce::String(meta.licence) + "\n" + mFilteredFiles[row].getFullPathName();
}

void LoopBrowserPanel::initPreviewControls() {
    writeGlobalAppLog("LoopBrowser", "initPreviewControls mStopPreviewButton setup");
    mStopPreviewButton.addListener(this);
    mStopPreviewButton.setTitle("Stop loop preview");
    mStopPreviewButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xffef4444).withAlpha(0.2f));
    mStopPreviewButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xffef4444));
    addAndMakeVisible(mStopPreviewButton);

    writeGlobalAppLog("LoopBrowser", "initPreviewControls mVolumeSlider setup");
    mVolumeSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    mVolumeSlider.setTitle("Loop preview volume");
    mVolumeSlider.setRange(0.0, 1.0, 0.01);
    mVolumeSlider.setValue(0.8, juce::dontSendNotification);
    mVolumeSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    mVolumeSlider.setScrollWheelEnabled(true);
    mVolumeSlider.setDoubleClickReturnValue(true, 0.8);
    mVolumeSlider.setTooltip("Loop preview volume");
    mVolumeSlider.onValueChange = [this]() {
        if (mVolumeSource != nullptr) {
            const float trim = mAuditionTrimButton.getToggleState()
                ? juce::Decibels::decibelsToGain(static_cast<float>(mMeasuredTrimDb)) : 1.0f;
            mVolumeSource->setGain(static_cast<float>(mVolumeSlider.getValue()) * trim);
        }
    };
    addAndMakeVisible(mVolumeSlider);

    mAuditionTrimButton.setToggleState(true, juce::dontSendNotification);
    mAuditionTrimButton.setTooltip("Apply the measured preview-only loudness trim. Turn off to bypass it; source and inserted audio are unchanged.");
    mAuditionTrimButton.addListener(this);
    addAndMakeVisible(mAuditionTrimButton);
    mResetAuditionButton.setTooltip("Reset preview volume and restore the measured level trim. Inserted audio is unchanged.");
    mResetAuditionButton.onClick = [this] {
        mAuditionTrimButton.setToggleState(true, juce::dontSendNotification);
        mVolumeSlider.setValue(0.8, juce::dontSendNotification);
        if (mVolumeSlider.onValueChange) mVolumeSlider.onValueChange();
    };
    addAndMakeVisible(mResetAuditionButton);
    
    writeGlobalAppLog("LoopBrowser", "initPreviewControls mVolumeLabel setup");
    mVolumeLabel.setText("Vol", juce::dontSendNotification);
    mVolumeLabel.setFont(juce::Font(12.0f));
    addAndMakeVisible(mVolumeLabel);

    mLoopBpmLabel.setFont(juce::Font(11.0f));
    mLoopBpmLabel.setColour(juce::Label::textColourId, juce::Colours::grey);
    addAndMakeVisible(mLoopBpmLabel);

    mLoopBpmEditor.setTextToShowWhenEmpty("120", juce::Colours::grey);
    mLoopBpmEditor.setTooltip("Loop source BPM inspector/door");
    mLoopBpmEditor.addListener(this);
    addAndMakeVisible(mLoopBpmEditor);

    mLoopKeyLabel.setFont(juce::Font(11.0f));
    addAndMakeVisible(mLoopKeyLabel);
    mLoopKeyEditor.setTextToShowWhenEmpty("Unknown", juce::Colours::grey);
    mLoopKeyEditor.setTooltip("Loop source key. Leave blank when unknown or unpitched.");
    addAndMakeVisible(mLoopKeyEditor);
    mSaveMetadataButton.addListener(this);
    mSaveMetadataButton.setTooltip("Save tempo and key into this folder's loop manifest for preview and insertion.");
    addAndMakeVisible(mSaveMetadataButton);
    writeGlobalAppLog("LoopBrowser", "initPreviewControls end");
}

void LoopBrowserPanel::paint(juce::Graphics& g) {
    const Finish& f = MetalLookAndFeel::activeFinish(*this);
    MetalLookAndFeel::paintCachedPanel(g, *this, getLocalBounds(), f, true, 0.0f);

    // Glow on Steel's light panel made the heading nearly disappear. Ink is
    // the palette's text role on both light and dark finishes.
    mTitleLabel.setColour(juce::Label::textColourId, f.ink);
    mScanStatusLabel.setColour(juce::Label::textColourId, f.ink.withAlpha(0.8f));
    mFavoriteButton.setColour(juce::ToggleButton::textColourId, f.ink);
    mFavoriteButton.setColour(juce::ToggleButton::tickColourId, f.ink);
    mPackSummaryLabel.setColour(juce::Label::textColourId, f.ink);
    mMicrotonalWarningLabel.setColour(juce::Label::textColourId, f.ink);
    mHidePlaceholdersButton.setColour(juce::ToggleButton::textColourId, f.ink);
    // Resolved here because the finish is only known here, so the line follows the
    // skin instead of hard-coding one theme's idea of readable. Full alpha in every
    // case: this sentence is never decoration.
    switch (mPreparationTone) {
        case PreparationTone::CannotBeMatched:
            mPreparationLabel.setColour(juce::Label::textColourId, f.ink);
            break;
        case PreparationTone::WillChangeTheSound:
            mPreparationLabel.setColour(juce::Label::textColourId,
                f.glow.interpolatedWith(f.ink, 0.65f));
            break;
        case PreparationTone::Neutral:
            mPreparationLabel.setColour(juce::Label::textColourId, f.ink);
            break;
    }
    mVolumeLabel.setColour(juce::Label::textColourId, f.ink.withAlpha(0.8f));
    mSearchBox.setColour(juce::TextEditor::backgroundColourId, kLcdWellTop);
    mSearchBox.setColour(juce::TextEditor::textColourId, juce::Colours::white.withAlpha(0.9f));
    mSearchBox.setColour(juce::TextEditor::outlineColourId, f.line);
    mSearchBox.setColour(juce::TextEditor::focusedOutlineColourId, f.glow);
}

void LoopBrowserPanel::resized() {
    auto r = getLocalBounds().reduced(8);
    mTitleLabel.setBounds(r.removeFromTop(24));
    r.removeFromTop(4);
    
    mFolderSelectCombo.setBounds(r.removeFromTop(24));
    r.removeFromTop(3);
    auto folderRow = r.removeFromTop(24);
    mPacksButton.setBounds(folderRow.removeFromRight(64));
    folderRow.removeFromRight(3);
    mRescanButton.setBounds(folderRow.removeFromRight(54));
    folderRow.removeFromRight(3);
    mRemoveFolderButton.setBounds(folderRow.removeFromRight(58));
    folderRow.removeFromRight(3);
    mSetFolderButton.setBounds(folderRow.removeFromRight(48));
    // Folder identity gets its own full-width row above the actions.
    r.removeFromTop(2);

    auto scanRow = r.removeFromTop(18);
    if (mCancelScanButton.isVisible())
        mCancelScanButton.setBounds(scanRow.removeFromRight(54));
    mScanStatusLabel.setBounds(scanRow);
    r.removeFromTop(4);
    
    auto searchRow = r.removeFromTop(24);
    mStopPreviewButton.setBounds(searchRow.removeFromRight(45));
    searchRow.removeFromRight(5); // gap
    mSearchBox.setBounds(searchRow);
    r.removeFromTop(6);

    auto shelfRow = r.removeFromTop(24);
    mFavoriteButton.setBounds(shelfRow.removeFromRight(92));
    shelfRow.removeFromRight(4);
    mShelfViewCombo.setBounds(shelfRow);
    r.removeFromTop(4);

    auto filterRow1 = r.removeFromTop(22);
    int halfW1 = (filterRow1.getWidth() - 4) / 2;
    mKeyFilterCombo.setBounds(filterRow1.removeFromLeft(halfW1));
    filterRow1.removeFromLeft(4);
    mGenreFilterCombo.setBounds(filterRow1);
    r.removeFromTop(4);

    auto filterRow2 = r.removeFromTop(22);
    int halfW2 = (filterRow2.getWidth() - 4) / 2;
    mInstrumentFilterCombo.setBounds(filterRow2.removeFromLeft(halfW2));
    filterRow2.removeFromLeft(4);
    mTagFilterCombo.setBounds(filterRow2);
    r.removeFromTop(4);
    
    mHidePlaceholdersButton.setBounds(r.removeFromTop(22));
    r.removeFromTop(4);

    // Reserved by being asked for only when it has something to say, and removed
    // from the same rectangle the list gets, so the list never draws underneath it.
    if (mPackSummaryLabel.isVisible()) {
        mPackSummaryLabel.setBounds(r.removeFromTop(18));
        r.removeFromTop(4);
    }

    if (mMicrotonalWarningLabel.isVisible()) {
        mMicrotonalWarningLabel.setBounds(r.removeFromTop(18));
        r.removeFromTop(4);
    }

    // Unconditional, unlike its neighbours above: the row is reserved whether or not
    // there is anything to report, so the list below it never moves.
    mPreparationLabel.setBounds(r.removeFromTop(20));
    r.removeFromTop(4);
    
    auto volumeRow = r.removeFromBottom(24);
    mResetAuditionButton.setBounds(volumeRow.removeFromRight(46));
    mAuditionTrimButton.setBounds(volumeRow.removeFromRight(82));
    volumeRow.removeFromRight(4);
    mVolumeLabel.setBounds(volumeRow.removeFromLeft(24));
    mVolumeSlider.setBounds(volumeRow);
    r.removeFromBottom(6);

    auto metadataRow = r.removeFromBottom(24);
    mSaveMetadataButton.setBounds(metadataRow.removeFromRight(68));
    metadataRow.removeFromRight(4);
    mLoopKeyLabel.setBounds(metadataRow.removeFromLeft(28));
    mLoopKeyEditor.setBounds(metadataRow.removeFromLeft(52));
    metadataRow.removeFromLeft(4);
    mLoopBpmLabel.setBounds(metadataRow.removeFromLeft(58));
    mLoopBpmEditor.setBounds(metadataRow);
    r.removeFromBottom(4);
    
    mListBox.setBounds(r);
}

int LoopBrowserPanel::getNumRows() {
    return mFilteredFiles.size();
}

void LoopBrowserPanel::paintListBoxItem(int rowNumber, juce::Graphics& g, int width, int height, bool rowIsSelected) {
    if (rowNumber >= mFilteredFiles.size()) return;

    const Finish& f = MetalLookAndFeel::activeFinish(*this);
    auto file = mFilteredFiles[rowNumber];
    bool isCurrentPreview = (file == mPreviewingFile);

    // README loops list: rows sit on a dark inset; the playing row is Glow-
    // tinted, the selected row a fainter tint.
    if (isCurrentPreview)   g.fillAll(f.glow.withAlpha(0.30f));
    else if (rowIsSelected) g.fillAll(f.glow.withAlpha(0.14f));
    else                    g.fillAll(kLcdWellTop.withAlpha(0.5f));

    // Chips are laid out right to left and the name takes what is left. They used
    // to sit at fixed offsets from the right edge while the name was always drawn
    // `width - 100` wide, so a long name ran underneath them. Adding a third chip
    // to that arrangement would have hidden the thing the chip is about.
    int right = width - 14;

    const auto meta = getMetadataForFile(file);
    double bpm = meta.bpm;
    if (bpm > 0.0) {
        // Mono BPM chip (README "mono BPM chips"). The playing row inverts it:
        // filled Glow with dark text, matching the README's playing-row cue.
        juce::Rectangle<int> chip(right - 78, height / 2 - 8, 78, 16);
        g.setColour(isCurrentPreview ? f.glow : f.glow.withAlpha(0.18f));
        g.fillRoundedRectangle(chip.toFloat(), 4.0f);
        g.setColour(isCurrentPreview ? kLcdWellTop : f.glow.brighter(0.2f));
        g.setFont(juce::Font(juce::Font::getDefaultMonospacedFontName(), 9.0f, juce::Font::bold));
        g.drawText(juce::String(static_cast<int>(bpm)) + " BPM", chip, juce::Justification::centred);
        right = chip.getX() - 6;
    }

    // F31c s2. The placeholder label, drawn where Sowily can see it. The flag has
    // been read into LoopMetadata since F31 and read by nothing since: a flag that
    // is written and never drawn is not a label. Filled amber with dark text,
    // which is the strongest contrast pair this panel already uses (the playing
    // row's inverted BPM chip), because this row is making an admission and a
    // faint one would be worse than none.
    if (meta.isPlaceholder) {
        const juce::Rectangle<int> size = placeholderLabelSize();
        juce::Rectangle<int> tag(right - size.getWidth(), height / 2 - size.getHeight() / 2,
                                 size.getWidth(), size.getHeight());
        g.setColour(placeholderLabelColour());
        g.fillRoundedRectangle(tag.toFloat(), 4.0f);
        g.setColour(kLcdWellTop);
        g.setFont(juce::Font(juce::Font::getDefaultMonospacedFontName(), 10.0f, juce::Font::bold));
        g.drawText(placeholderRowLabel(), tag, juce::Justification::centred);
        right = tag.getX() - 6;
    }

    if (!meta.sourceCategory.empty() && !meta.isPlaceholder) {
        juce::Rectangle<int> tag(right - 66, height / 2 - 8, 66, 16);
        g.setColour(f.ink.withAlpha(0.16f));
        g.fillRoundedRectangle(tag.toFloat(), 4.0f);
        g.setColour(f.ink.withAlpha(0.9f));
        g.setFont(juce::Font(juce::Font::getDefaultMonospacedFontName(), 8.5f, juce::Font::bold));
        g.drawText(juce::String(meta.sourceCategory), tag, juce::Justification::centred);
        right = tag.getX() - 6;
    }

    std::string pathStr = file.getFullPathName().toStdString();
    auto it = mAssetValidationCache.find(pathStr);
    const bool missing = mMissingFiles.contains(file.getFullPathName());
    if (missing || (it != mAssetValidationCache.end() && !it->second.isValid)) {
        juce::Rectangle<int> warnChip(right - 85, height / 2 - 8, 85, 16);
        g.setColour(juce::Colours::tomato.withAlpha(0.25f));
        g.fillRoundedRectangle(warnChip.toFloat(), 4.0f);
        g.setColour(juce::Colours::tomato);
        g.setFont(juce::Font(juce::Font::getDefaultMonospacedFontName(), 9.0f, juce::Font::bold));
        g.drawText(missing ? "missing file" : "does not match", warnChip, juce::Justification::centred);
        right = warnChip.getX() - 6;
    }

    g.setColour(juce::Colours::white.withAlpha(isCurrentPreview ? 1.0f : 0.9f));
    g.setFont(12.0f);
    g.drawText(juce::String(meta.name), 10, 0, juce::jmax(40, right - 10), height,
               juce::Justification::left);
}

void LoopBrowserPanel::listBoxItemDoubleClicked(int rowNumber, const juce::MouseEvent& event) {
    juce::ignoreUnused(event);
    if (rowNumber >= mFilteredFiles.size()) return;
    auto file = mFilteredFiles[rowNumber];
    if (file == mPreviewingFile) {
        stopPreview();
    } else {
        previewLoop(file);
    }
}

void LoopBrowserPanel::preloadAssetValidationCache() {
    // R27 sittings 2 and 2b. Two separate savings, in order:
    //
    // 1. The panel asks AssetInspector for a BROWSER VERDICT rather than a full
    //    measurement, because the only thing it does with the answer is draw a
    //    "does not match" chip -- it never shows a pitch, a key or a loudness.
    //    tests/unit/test_r27_sitting2_the_browser_returns.cpp inspects the same
    //    files both ways and requires the same verdict and the same reason.
    // 2. Whatever is left runs on the JobQueue, so this function returns before
    //    it has checked anything.
    //
    // MEASURED over the shipped 128-file loops folder, Release:
    //   full depth, on this thread : ~100,000 ms   (before sitting 2)
    //   browser verdict, this thread:      362 ms   (sitting 2)
    //   browser verdict, JobQueue   :       21 ms   (this)
    //
    // 362 ms broke Rule 28's own 100 ms budget for synchronous message-thread
    // work, and was carried as a written-down debt rather than hidden. This
    // closes it.
    // The file list is snapshotted HERE, on the message thread, because
    // mAllFiles belongs to the panel and the worker must not read it.
    struct Candidate { std::string path; juce::int64 mtime; };
    auto candidates = std::make_shared<std::vector<Candidate>>();
    // Directory entries already contain modification times. Querying existence
    // and modification time separately for every row repeats hundreds of Windows
    // filesystem calls on the message thread before the background job can start.
    const auto pathKey = [](const juce::File& file) {
       #if JUCE_WINDOWS
        return file.getFullPathName().toLowerCase().toStdString();
       #else
        return file.getFullPathName().toStdString();
       #endif
    };
    std::unordered_map<std::string, juce::int64> modificationTimes;
    const auto discoveryDeadline = juce::Time::getMillisecondCounterHiRes() + 100;
    const bool hasSelectedFiles = std::any_of(mAllFiles.begin(), mAllFiles.end(),
        [this](const juce::File& file) { return file.getParentDirectory() == mLoopsFolder; });
    if (hasSelectedFiles)
    for (const auto& entry : juce::RangedDirectoryIterator(mLoopsFolder, false, "*", juce::File::findFiles)) {
        if (modificationTimes.size() >= 4096 || juce::Time::getMillisecondCounterHiRes() > discoveryDeadline) break;
        modificationTimes.emplace(pathKey(entry.getFile()), entry.getModificationTime().toMilliseconds());
    }
    for (const auto& file : mAllFiles) {
        const auto known = modificationTimes.find(pathKey(file));
        if (known != modificationTimes.end()) {
            candidates->push_back({ file.getFullPathName().toStdString(), known->second });
        } else if (file.existsAsFile()) {
            // Nested manifest paths and filesystem aliases need their own probe.
            candidates->push_back({ file.getFullPathName().toStdString(),
                                    file.getLastModificationTime().toMilliseconds() });
        }
    }
    if (candidates->empty()) {
        mScanStatusLabel.setText(mDiscoveryProblem.isNotEmpty() ? mDiscoveryProblem : mMissingFiles.isEmpty()
                                     ? "Folder is available, but contains no supported loops."
                                     : juce::String(mMissingFiles.size()) + " missing file(s). Rescan after reconnecting the source.",
                                 juce::dontSendNotification);
        mCancelScanButton.setVisible(false);
        resized();
        return;
    }

    std::string generation = mLoopsFolder.getFullPathName().toStdString();
    for (const auto& candidate : *candidates)
        generation += "\n" + candidate.path + ":" + std::to_string(candidate.mtime);
    if (mValidationScan && !mValidationScan->cancelled.load()
        && mValidationScan->generation == generation) return;
    if (mValidationScan) mValidationScan->cancelled.store(true);
    mValidationScan = std::make_shared<ValidationScan>();
    mValidationScan->generation = generation;
    mCancelScanButton.setVisible(true);
    resized();

    // Cleared, not repopulated: until verdicts arrive a row is "not yet checked"
    // and draws no chip. Nothing here is ever allowed to mean "valid because we
    // have not looked yet".
    mAssetValidationCache.clear();

    auto scan = mValidationScan;
    std::weak_ptr<int> alive = mAliveToken;
    LoopBrowserPanel* panel = this;   // dereferenced only after `alive` is locked

    JobQueue::getSharedJobQueue().enqueue(
        "loop_verify",
        "Check " + std::to_string(candidates->size()) + " loop file(s)",
        2,
        [candidates, scan](std::function<bool()> isCancelled,
                           std::function<void(float)> updateProgress,
                           std::string& outError,
                           std::string& /*outResultRef*/) -> bool {
            ProjectState unusedByVerifyAsset;  // execute() takes one it never reads
            size_t done = 0;
            for (const auto& candidate : *candidates) {
                if (scan->cancelled.load() || isCancelled()) {
                    outError = "Cancelled";
                    return false;
                }
                VerifyAssetCommand verifier(candidate.path, AssetInspector::Depth::BrowserVerdict);
                const bool isValid = (verifier.execute(unusedByVerifyAsset) && verifier.isValid());
                scan->verdicts.push_back({ candidate.path, { candidate.mtime, isValid } });
                updateProgress(static_cast<float>(++done) / static_cast<float>(candidates->size()));
            }
            return true;
        },
        [candidates, scan, alive, panel](const Job& job) {
            // THIS RUNS ON THE WORKER THREAD whenever no application message loop
            // exists -- which is every unit test (JobQueue.cpp calls the callback
            // directly when JUCEApplicationBase::getInstance() is null). So it
            // touches no GUI object at all; it only posts one.
            if (job.status != JobStatus::Done || scan->cancelled.load()) {
                if (job.status == JobStatus::Failed)
                    writeGlobalAppLog("LoopLibrary", "Verification failed: " + job.error);
                return;
            }
            if (juce::MessageManager::getInstanceWithoutCreating() == nullptr) return;
            juce::MessageManager::callAsync([scan, alive, panel]() {
                // Message thread. If the token has expired the panel is gone and
                // `panel` must not be dereferenced; that check is the whole
                // lifetime protocol.
                if (alive.expired()) return;
                panel->applyScanVerdicts(*scan);
            });
        }, "", nullptr, {}, JobLane::Background, "loop-verify:" + generation);
}

void LoopBrowserPanel::listBoxItemClicked(int rowNumber, const juce::MouseEvent& event) {
    juce::ignoreUnused(event);
    selectedRowsChanged(rowNumber);
}

void LoopBrowserPanel::selectedRowsChanged(int rowNumber) {
    updateFavoriteButton();
    if (rowNumber < 0 || rowNumber >= mFilteredFiles.size()) return;
    const auto meta = getMetadataForFile(mFilteredFiles[rowNumber]);
    mLoopBpmEditor.setText(meta.bpm > 0.0 ? juce::String(meta.bpm, 1) : juce::String(),
                           juce::dontSendNotification);
    mLoopKeyEditor.setText(juce::String(meta.key), juce::dontSendNotification);
}

void LoopBrowserPanel::applyScanVerdicts(const ValidationScan& scan) {
    // Cancellation can happen after the worker posts its result but before delivery.
    if (scan.cancelled.load() || mValidationScan.get() != &scan) return;
    int unavailable = 0;
    for (const auto& verdict : scan.verdicts)
    {
        mAssetValidationCache[verdict.first] = verdict.second;
        if (!verdict.second.isValid) ++unavailable;
    }
    juce::String status;
    status << scan.verdicts.size() << " checked";
    if (!mMissingFiles.isEmpty()) status << "; " << mMissingFiles.size() << " missing file(s)";
    if (unavailable > 0) status << "; " << unavailable << " unavailable or incompatible";
    else if (mMissingFiles.isEmpty()) status << "; all available";
    if (mDiscoveryProblem.isNotEmpty()) status = mDiscoveryProblem + "; " + status;
    mScanStatusLabel.setText(mShelfChoices.error.isEmpty() ? status : mShelfChoices.error, juce::dontSendNotification);
    mCancelScanButton.setVisible(false);
    if (mValidationScan.get() == &scan) mValidationScan.reset();
    resized();
    repaint();
}

// itemDropped: drag source description for loop drag & drop -> ImportAudioFileCommand
juce::var LoopBrowserPanel::getDragSourceDescription(const juce::SparseSet<int>& rowsToDrag) {
    if (rowsToDrag.size() == 0) return {};
    int row = rowsToDrag[0];
    if (row >= 0 && row < mFilteredFiles.size()) {
        if (mMissingFiles.contains(mFilteredFiles[row].getFullPathName())) {
            mScanStatusLabel.setText("Missing file: " + mFilteredFiles[row].getFullPathName(),
                                     juce::dontSendNotification);
            return {};
        }
        return "loop_file:" + mFilteredFiles[row].getFullPathName();
    }
    return {};
}

void LoopBrowserPanel::buttonClicked(juce::Button* button) {
    if (button == &mSetFolderButton) {
        chooseFolder();
    } else if (button == &mRemoveFolderButton) {
        removeUserFolder();
    } else if (button == &mRescanButton) {
        refreshFileList();
    } else if (button == &mCancelScanButton) {
        cancelValidationScan("Scan cancelled. Existing library results are unchanged.");
    } else if (button == &mSaveMetadataButton) {
        const int row = mListBox.getSelectedRow();
        if (row < 0 || row >= mFilteredFiles.size()) {
            mScanStatusLabel.setText("Select a loop before saving tempo or key.",
                                     juce::dontSendNotification);
            return;
        }
        juce::String error;
        if (setUserMetadata(mFilteredFiles[row], mLoopBpmEditor.getText().getDoubleValue(),
                            mLoopKeyEditor.getText().trim(), error))
            mScanStatusLabel.setText("Tempo/key saved for preview and insertion.",
                                     juce::dontSendNotification);
        else
            mScanStatusLabel.setText(error, juce::dontSendNotification);
    } else if (button == &mStopPreviewButton) {
        stopPreview();
    } else if (button == &mHidePlaceholdersButton) {
        // Through the command, not by writing the field here: the switch is a
        // project setting that a save has to remember and an undo has to reach.
        SetLoopBrowserHidePlaceholdersCommand cmd(mHidePlaceholdersButton.getToggleState());
        cmd.execute(mProject);
        textEditorTextChanged(mSearchBox);
        updatePackSummaryLabel();
    } else if (button == &mAuditionTrimButton) {
        if (mVolumeSource != nullptr) {
            const float trim = mAuditionTrimButton.getToggleState()
                ? juce::Decibels::decibelsToGain(static_cast<float>(mMeasuredTrimDb)) : 1.0f;
            mVolumeSource->setGain(static_cast<float>(mVolumeSlider.getValue()) * trim);
        }
    }
}

int LoopBrowserPanel::countPlaceholdersInFolder() const {
    int count = 0;
    for (const auto& file : mAllFiles)
        if (const auto* meta = findBrowserMetadata(mMetadataByFile, file); meta && meta->isPlaceholder)
            ++count;
    return count;
}

/**
 * The one line that says what the whole pack is, above the list.
 *
 * A per-row chip on 128 identical rows is easy to stop seeing. This says the
 * number out loud, and says nothing at all when there is nothing to admit --
 * a guard that is silent when healthy.
 */
void LoopBrowserPanel::updatePackSummaryLabel() {
    const int placeholders = countPlaceholdersInFolder();
    const int total = mAllFiles.size();
    if (placeholders == 0) {
        mPackSummaryLabel.setText({}, juce::dontSendNotification);
        mPackSummaryLabel.setVisible(false);
        resized();
        return;
    }
    juce::String text;
    if (placeholders == total)
        text << "All " << total << " loops here are placeholders - synthesised, not recordings.";
    else
        text << placeholders << " of " << total << " loops here are placeholders - synthesised, not recordings.";
    mPackSummaryLabel.setText(text, juce::dontSendNotification);
    mPackSummaryLabel.setVisible(true);
    resized();
}

LoopBrowserPanel::LoopMetadata LoopBrowserPanel::getMetadataForFile(const juce::File& file) const {
    if (const auto* meta = findBrowserMetadata(mMetadataByFile, file)) return *meta;
    LoopMetadata fallback;
    fallback.filename = file.getFileName().toStdString();
    fallback.name = file.getFileNameWithoutExtension().toStdString();
    fallback.bpm = detectBpmFromFilename(fallback.name);
    return fallback;
}

/**
 * Rebuilds the metadata index and filter menus from an aggregate scan, so every
 * registered folder's loops carry the role/genre/tags/placeholder information
 * the browser and the insert already agree on (LoopLibrary, Rule 21).
 *
 * This replaces what used to be a second, single-folder parse of
 * loops_index.json (loadIndexJson) that could only ever see mLoopsFolder. The
 * pre-F31c-s2 top-level blanket `placeholder` flag this file's old parser
 * tolerated is not read here: LoopLibrary::scan() never implemented it either
 * (every per-item consumer, including list_loops, already reads the per-item
 * flag only), and nothing in this repository has written the top-level flag
 * since F31c s2.
 */
void LoopBrowserPanel::rebuildMetadataFromLibrary(const LoopLibrary& library) {
    mMetadataByFile.clear();
    std::set<std::string> keys, genres, instruments, tags;
    for (const auto& asset : library.entries())
        appendMetadataEntry(asset, keys, genres, instruments, tags);
    populateFilterCombos(keys, genres, instruments, tags);
}

void LoopBrowserPanel::appendMetadataEntry(const LoopAsset& asset,
                                           std::set<std::string>& keys, std::set<std::string>& genres,
                                           std::set<std::string>& instruments, std::set<std::string>& tags) {
    LoopMetadata meta;
    meta.filename = asset.filename;
    meta.sourceFolder = asset.sourceFolder;
    meta.choiceKey = LoopShelfChoices::keyForFile(juce::File(asset.sourceFolder).getChildFile(asset.filename), !asset.isUserFolder);
    meta.name = asset.name;
    meta.author = asset.author; meta.licence = asset.licence;
    meta.bpm = asset.bpm;
    meta.bpmConfidence = asset.bpmConfidence;
    meta.key = asset.key;
    meta.keyConfidence = asset.keyConfidence;
    meta.role = asset.role;
    meta.pickupBeats = asset.pickupBeats;
    meta.tailBeats = asset.tailBeats;
    meta.auditionTrimDb = asset.auditionTrimDb;
    meta.genre = asset.genre;
    meta.tags = asset.tags;
    meta.isPlaceholder = asset.provenance == ProvenanceCategory::GeneratedFixture
        || asset.declaredSourceCategory == ProvenanceCategory::GeneratedFixture;
    const auto displayCategory = meta.isPlaceholder ? ProvenanceCategory::GeneratedFixture
        : asset.provenance != ProvenanceCategory::Unknown ? asset.provenance : asset.declaredSourceCategory;
    meta.isUserFolder = asset.isUserFolder;
    // F52 s2: "label them My folders separately from the installed starter
    // pack." A user folder almost never has its own PROVENANCE.json sibling,
    // so this also replaces an uninformative UNKNOWN chip with a useful one.
    meta.sourceCategory = asset.isUserFolder ? "MY FOLDER" : provenanceCategoryLabel(displayCategory);

    if (!meta.key.empty() && meta.key != "null") keys.insert(meta.key);
    if (!meta.genre.empty()) genres.insert(meta.genre);
    for (const auto& t : meta.tags) {
        tags.insert(t);
        if (t == "drums" || t == "bass" || t == "piano" || t == "synth" || t == "guitar" || t == "pad" || t == "organ" || t == "brass")
            instruments.insert(t);
    }
    // emplace retains the first entry, matching the old linear lookup on duplicates.
    mMetadataByFile.emplace(std::make_pair(meta.sourceFolder, meta.filename), std::move(meta));
}

void LoopBrowserPanel::populateFilterCombos(const std::set<std::string>& keys, const std::set<std::string>& genres,
                                            const std::set<std::string>& instruments, const std::set<std::string>& tags) {
    mKeyFilterCombo.clear();
    mGenreFilterCombo.clear();
    mInstrumentFilterCombo.clear();
    mTagFilterCombo.clear();
    mKeyFilterCombo.addItem("Key: All", 1);
    mGenreFilterCombo.addItem("Genre: All", 1);
    mInstrumentFilterCombo.addItem("Inst: All", 1);
    mTagFilterCombo.addItem("Tag: All", 1);

    int keyId = 2;
    for (const auto& k : keys) mKeyFilterCombo.addItem("Key: " + juce::String(k), keyId++);
    int genreId = 2;
    for (const auto& g : genres) mGenreFilterCombo.addItem("Genre: " + juce::String(g), genreId++);
    int instId = 2;
    for (const auto& inst : instruments) mInstrumentFilterCombo.addItem("Inst: " + juce::String(inst), instId++);
    int tagId = 2;
    for (const auto& t : tags) mTagFilterCombo.addItem("Tag: " + juce::String(t), tagId++);

    mKeyFilterCombo.setSelectedId(1, juce::dontSendNotification);
    mGenreFilterCombo.setSelectedId(1, juce::dontSendNotification);
    mInstrumentFilterCombo.setSelectedId(1, juce::dontSendNotification);
    mTagFilterCombo.setSelectedId(1, juce::dontSendNotification);
}

/** Lists the starter shelf plus every registered My folder so a person can
    pick which one Remove/Rescan/"Save info" act on. The aggregate list itself
    always shows all of them together regardless of this selection. */
void LoopBrowserPanel::updateFolderSelectCombo() {
    const auto starter = LoopFolderRegistry::starterFolder();
    mFolderSelectCombo.clear(juce::dontSendNotification);
    mFolderSelectCombo.addItem("Starter shelf", 1);
    int id = 2;
    int selectedId = 1;   // falls back to Starter shelf if mLoopsFolder matches no My folder below
    for (const auto& folder : mUserFolders) {
        const auto title = isInstalledLoopPackFolder(folder)
            ? "Pack: " + libraryPackId(folder) : "My folder: " + folder.getFileName();
        mFolderSelectCombo.addItem(title, id);
        if (folder == mLoopsFolder) selectedId = id;
        ++id;
    }
    mFolderSelectCombo.setSelectedId(selectedId, juce::dontSendNotification);
    mFolderSelectCombo.setTooltip(mLoopsFolder.getFullPathName());
    mRemoveFolderButton.setEnabled(mLoopsFolder != starter);
}

/** ComboBox onChange: re-selecting never re-registers or rescans anything by
    itself, but a fresh refresh is what keeps the status label and Remove/
    Rescan targets honest about the newly selected folder. */
void LoopBrowserPanel::onFolderSelectionChanged() {
    const int id = mFolderSelectCombo.getSelectedId();
    const int userIndex = id - 2;
    mLoopsFolder = (id <= 1 || userIndex < 0 || userIndex >= (int) mUserFolders.size())
        ? LoopFolderRegistry::starterFolder() : mUserFolders[static_cast<size_t>(userIndex)];
    refreshFileList();
}

bool LoopBrowserPanel::folderIsKnown(const juce::File& folder) const {
    if (folder == LoopFolderRegistry::starterFolder()) return true;
    for (const auto& f : mUserFolders)
        if (f == folder) return true;
    return false;
}

void LoopBrowserPanel::textEditorTextChanged(juce::TextEditor& editor) {
    if (&editor == &mLoopBpmEditor) {
        return;
    }
    const int selectedRow = mListBox.getSelectedRow();
    const auto selectedFile = selectedRow >= 0 && selectedRow < mFilteredFiles.size()
        ? mFilteredFiles[selectedRow] : juce::File();
    mFilteredFiles.clear();
    juce::String searchStr = mSearchBox.getText().toLowerCase();
    
    auto getComboText = [](const juce::ComboBox& combo) -> juce::String {
        juce::String txt = combo.getText();
        if (txt.isEmpty()) {
            int idx = combo.getSelectedItemIndex();
            if (idx >= 0) txt = combo.getItemText(idx);
        }
        return txt;
    };

    juce::String selectedKeyStr = getComboText(mKeyFilterCombo);
    std::string selectedKey = "";
    if (selectedKeyStr.startsWith("Key: ") && selectedKeyStr != "Key: All") {
        selectedKey = selectedKeyStr.substring(5).toStdString();
    }
    
    juce::String selectedGenreStr = getComboText(mGenreFilterCombo);
    std::string selectedGenre = "";
    if (selectedGenreStr.startsWith("Genre: ") && selectedGenreStr != "Genre: All") {
        selectedGenre = selectedGenreStr.substring(7).toStdString();
    }

    juce::String selectedInstStr = getComboText(mInstrumentFilterCombo);
    std::string selectedInst = "";
    if (selectedInstStr.startsWith("Inst: ") && selectedInstStr != "Inst: All") {
        selectedInst = selectedInstStr.substring(6).toStdString();
    }

    juce::String selectedTagStr = getComboText(mTagFilterCombo);
    std::string selectedTag = "";
    if (selectedTagStr.startsWith("Tag: ") && selectedTagStr != "Tag: All") {
        selectedTag = selectedTagStr.substring(5).toStdString();
    }

    for (const auto& f : mAllFiles) {
        // Filtering only reads metadata. Avoid copying its strings and tags for
        // every row on the message thread.
        const auto* stored = findBrowserMetadata(mMetadataByFile, f);
        const auto fallback = stored ? LoopMetadata{} : getMetadataForFile(f);
        const auto& meta = stored ? *stored : fallback;
        bool keyMatch = selectedKey.empty() || meta.key.empty() || (meta.key == "null") || (meta.key == selectedKey);
        bool genreMatch = selectedGenre.empty() || (meta.genre == selectedGenre);
        bool instMatch = selectedInst.empty() || juce::String(meta.role).equalsIgnoreCase(juce::String(selectedInst)) || (std::find(meta.tags.begin(), meta.tags.end(), selectedInst) != meta.tags.end()) ||
                         (f.getFileName().toLowerCase().contains(selectedInst));
        bool tagMatch = selectedTag.empty() || (std::find(meta.tags.begin(), meta.tags.end(), selectedTag) != meta.tags.end());
        // The only thing that hides a placeholder is a person asking for it to be
        // hidden. Reads the project, not the button, so a reopened song shows what
        // it showed when it was saved.
        bool placeholderMatch = !mProject.loopBrowserHidePlaceholders || !meta.isPlaceholder;
        bool textMatch = loopMatchesSearch(meta, searchStr);
        if (textMatch && keyMatch && genreMatch && instMatch && tagMatch && placeholderMatch
            && mShelfChoices.matches(meta.choiceKey, shelfView())) {
            mFilteredFiles.add(f);
        }
    }
    if (shelfView() == "recent")
        std::stable_sort(mFilteredFiles.begin(), mFilteredFiles.end(), [this](const auto& a, const auto& b) {
            return mShelfChoices.recent.indexOf(getMetadataForFile(a).choiceKey)
                 < mShelfChoices.recent.indexOf(getMetadataForFile(b).choiceKey);
        });
    mListBox.deselectAllRows();
    mListBox.updateContent();
    mListBox.setVisible(!mFilteredFiles.isEmpty());
    const int nextRow = mFilteredFiles.indexOf(selectedFile);
    if (nextRow >= 0) mListBox.selectRow(nextRow);
    updateFavoriteButton();
}

void LoopBrowserPanel::setLoopsFolder(const juce::File& folder) {
    cancelValidationScan({});
    // Registers `folder` as a My folder (idempotent; a no-op for the starter
    // shelf itself) and selects it, WITHOUT unregistering any other folder
    // already registered -- true multi-folder aggregation means "Add..." adds.
    if (folder != LoopFolderRegistry::starterFolder()) {
        juce::String error;
        if (!LoopFolderRegistry::addUserFolder(folder, error))
            mScanStatusLabel.setText(error, juce::dontSendNotification);
    }
    mLoopsFolder = folder;
    refreshFileList();
}

bool LoopBrowserPanel::setUserMetadata(const juce::File& file, double bpm,
                                       const juce::String& key, juce::String& error) {
    const auto owningFolder = file.getParentDirectory();
    if (!file.existsAsFile() || !folderIsKnown(owningFolder)) {
        error = "The selected loop is not in the active library.";
        return false;
    }
    if (!std::isfinite(bpm) || (bpm != 0.0 && (bpm < 20.0 || bpm > 400.0))) {
        error = "Tempo must be blank or between 20 and 400 BPM.";
        return false;
    }
    if (key.length() > 12 || key.containsAnyOf("\\/\r\n\t")) {
        error = "Key must be a short name such as C, F# or Dm.";
        return false;
    }

    const auto index = owningFolder.getChildFile("loops_index.json");
    juce::var root = index.existsAsFile() ? juce::JSON::parse(index) : juce::var();
    if (!root.isObject()) root = juce::var(new juce::DynamicObject());
    auto* top = root.getDynamicObject();
    if (!top->hasProperty("loops") || !top->getProperty("loops").isArray())
        top->setProperty("loops", juce::Array<juce::var>());
    auto* loops = top->getProperty("loops").getArray();

    juce::DynamicObject* entry = nullptr;
    for (auto& item : *loops) {
        auto* candidate = item.getDynamicObject();
        if (candidate && candidate->getProperty("filename").toString() == file.getFileName()) {
            entry = candidate;
            break;
        }
    }
    if (entry == nullptr) {
        juce::DynamicObject::Ptr created = new juce::DynamicObject();
        created->setProperty("filename", file.getFileName());
        created->setProperty("name", file.getFileNameWithoutExtension());
        loops->add(juce::var(created.get()));
        entry = created.get();
    }
    entry->setProperty("bpm", bpm);
    entry->setProperty("bpm_confidence", bpm > 0.0 ? "user" : "unknown");
    entry->setProperty("key", key);
    entry->setProperty("key_confidence", key.isNotEmpty() ? "user" : "unknown");

    juce::TemporaryFile staged(index);
    const bool written = staged.getFile().replaceWithText(juce::JSON::toString(root, true));
    if (!written || !staged.overwriteTargetFileWithTemporary()) {
        error = "Could not save loop metadata in " + index.getFullPathName();
        return false;
    }
    refreshFileList();
    error.clear();
    return true;
}

void LoopBrowserPanel::cancelValidationScan(const juce::String& status) {
    if (mValidationScan) mValidationScan->cancelled.store(true);
    mValidationScan.reset();
    mCancelScanButton.setVisible(false);
    if (status.isNotEmpty()) mScanStatusLabel.setText(status, juce::dontSendNotification);
    resized();
}

void LoopBrowserPanel::removeUserFolder() {
    if (isInstalledLoopPackFolder(mLoopsFolder)) {
        runPackOperation("remove", libraryPackId(mLoopsFolder).toStdString()); return;
    }
    cancelValidationScan("Library removed from Tocco. Source files and project audio were not deleted.");
    LoopFolderRegistry::removeUserFolder(mLoopsFolder);
    mLoopsFolder = LoopFolderRegistry::starterFolder();
    refreshFileList();
}

void LoopBrowserPanel::visibilityChanged() {
    if (isVisible()) {
        // F52 s2: the aggregate below always includes every registered My
        // folder regardless of this selection, so a fresh panel needs no saved
        // "which folder was I showing" lookup -- it defaults the SELECTED
        // folder (Remove/Rescan/status target) to the starter shelf.
        if (mLoopsFolder == juce::File())
            mLoopsFolder = LoopFolderRegistry::starterFolder();
        refreshFileList(true);
    }
}

/**
 * Rebuilds the aggregate (starter shelf + every registered My folder) and
 * everything derived from it. Deliberately does NOT return early when the
 * SELECTED folder (mLoopsFolder) is missing or disconnected: the starter
 * shelf and any other registered folder must remain usable, which is the
 * whole point of true multi-folder aggregation (F52 s2). The status line
 * still names the selected folder's own problem, in the same words this
 * panel has always used for it.
 */
void LoopBrowserPanel::refreshFileList(bool discoverInBackground) {
    cancelValidationScan({});
    mUserFolders = LoopFolderRegistry::libraryFolders();
    const auto starter = LoopFolderRegistry::starterFolder();
    if (discoverInBackground) { beginLibraryDiscovery(starter); return; }
    // Discovery only (includeProvenance=false): the agent and browser include
    // the same loose files and unavailable manifest entries either way, and a
    // disconnected optional sound must remain visible as unavailable.
    const auto library = LoopLibrary::scanAggregate(starter, mUserFolders, false);
    applyDiscoveredLibrary(library);
}

/** Shows progress immediately; only value snapshots cross to the background lane. */
void LoopBrowserPanel::beginLibraryDiscovery(const juce::File& starter) {
    auto scan = std::make_shared<ValidationScan>();
    mValidationScan = scan;
    // The status line is the empty/loading view; expose the list once it has rows.
    mListBox.setVisible(!mFilteredFiles.isEmpty());
    mScanStatusLabel.setText(mDiscoveryProblem.isEmpty() ? "Finding available loops..."
        : mDiscoveryProblem + "; Finding available loops...", juce::dontSendNotification);
    mCancelScanButton.setVisible(true);
    resized();
    queueLibraryDiscovery(scan, std::make_shared<LoopLibrary>(), starter, mUserFolders);
}

/** Performs file discovery off the UI thread and posts an owner-checked result. */
void LoopBrowserPanel::queueLibraryDiscovery(std::shared_ptr<ValidationScan> scan,
    std::shared_ptr<LoopLibrary> library, juce::File starter, std::vector<juce::File> folders) {
    std::weak_ptr<int> alive = mAliveToken;
    auto* panel = this; // dereferenced only on the message thread after the token check
    JobQueue::getSharedJobQueue().enqueue("loop_discover", "Find available loops", 1,
        [scan, library, starter, folders](std::function<bool()> cancelled,
            std::function<void(float)> progress, std::string& error, std::string&) {
            if (scan->cancelled.load() || cancelled()) { error = "Cancelled"; return false; }
            *library = LoopLibrary::scanAggregate(starter, folders, false);
            if (scan->cancelled.load() || cancelled()) { error = "Cancelled"; return false; }
            progress(1.0f);
            return true;
        },
        [scan, library, alive, panel](const Job& job) {
            if (scan->cancelled.load() || juce::MessageManager::getInstanceWithoutCreating() == nullptr) return;
            const auto status = job.status;
            const auto error = job.error;
            juce::MessageManager::callAsync([scan, library, alive, panel, status, error]() {
                if (alive.expired()) return;
                panel->finishLibraryDiscovery(scan, *library, status, error);
            });
        }, "", nullptr, {}, JobLane::Background);
}

/** Publishes on the message thread only if no newer refresh or cancellation owns it. */
void LoopBrowserPanel::finishLibraryDiscovery(const std::shared_ptr<ValidationScan>& scan,
    const LoopLibrary& library, JobStatus status, const std::string& error) {
    if (scan->cancelled.load() || mValidationScan != scan) return;
    mValidationScan.reset();
    if (status == JobStatus::Done) { applyDiscoveredLibrary(library); return; }
    mScanStatusLabel.setText(error.empty() ? "Library scan did not finish. Choose Rescan to retry."
        : juce::String(error), juce::dontSendNotification);
    mCancelScanButton.setVisible(false);
    resized();
}

/** Rebuilds visible rows and metadata from a completed value snapshot on the UI thread. */
void LoopBrowserPanel::applyDiscoveredLibrary(const LoopLibrary& library) {
    mAllFiles.clear();
    mMissingFiles.clear();
    mDiscoveryProblem.clear();
    for (const auto& issue : library.folderProblems()) {
        if (mDiscoveryProblem.isNotEmpty()) mDiscoveryProblem += "; ";
        mDiscoveryProblem += juce::String(issue.problem);
    }
    rebuildMetadataFromLibrary(library);

    for (const auto& asset : library.entries()) {
        const auto file = juce::File(juce::String(asset.sourceFolder)).getChildFile(juce::String(asset.filename));
        mAllFiles.add(file);
        if (!asset.available) mMissingFiles.add(file.getFullPathName());
    }

    mHidePlaceholdersButton.setToggleState(mProject.loopBrowserHidePlaceholders,
                                           juce::dontSendNotification);
    textEditorTextChanged(mSearchBox);
    updatePackSummaryLabel();
    updateFolderSelectCombo();
    mScanStatusLabel.setText(scanStatusText(library), juce::dontSendNotification);
    preloadAssetValidationCache();
}

/** The exact "Missing folder: <path>" wording this panel has always used for
    the selected folder specifically; any OTHER registered folder's problem is
    still reported, just not mistaken for the selected one's. */
juce::String LoopBrowserPanel::scanStatusText(const LoopLibrary& library) const {
    if (mShelfChoices.error.isNotEmpty()) return mShelfChoices.error;
    for (const auto& fp : library.folderProblems())
        if (fp.folder == mLoopsFolder) return juce::String(fp.problem);
    if (!library.folderProblems().empty()) {
        juce::StringArray problems;
        for (const auto& fp : library.folderProblems()) problems.add(juce::String(fp.problem));
        return problems.joinIntoString("; ");
    }
    return juce::String(mAllFiles.size()) + " item(s) found across "
         + juce::String(1 + mUserFolders.size()) + " folder(s); checking availability...";
}

/** Only queues work; a large user loop cannot block the message thread. */
void LoopBrowserPanel::previewLoop(const juce::File& file, PreviewKind kind) {
    stopPreview(); std::weak_ptr<int> alive = mAliveToken;
    mPreviewCancelled = std::make_shared<std::atomic<bool>>(false);
    AuditionLoopCommand command(file, mEngine.getPlayheadBeats(), mEngine.previews().outputRate(), !mAuditionTrimButton.getToggleState(),
        &mEngine.previews(), [alive, self = this, file, kind](const Job& job, auto result) {
            if (alive.lock()) self->finishLoopPreview(job, *result, file, kind);
        }, kind, [alive, self = this] { if (alive.lock()) self->clearPreviewLight(); }, mPreviewCancelled);
    if (!command.execute(mProject)) {
        setPreparationLine(command.getErrorMessage(), PreparationTone::CannotBeMatched); return;
    }
    mPreviewJob = command.getCreatedId();
    setPreparationLine(command.getResultMessage(), PreparationTone::Neutral);
}

/** Publication happens only after successful decoding and the global owner gate. */
void LoopBrowserPanel::finishLoopPreview(const Job& job, const LoopAuditionResult& result,
    const juce::File& file, PreviewKind kind) {
    if (job.jobId != mPreviewJob) return;
    mPreviewJob.clear();
    if (job.status != JobStatus::Done || !result.ok) {
        setPreparationLine(result.error.empty() ? job.error : result.error, PreparationTone::CannotBeMatched); return;
    }
    mVolumeSource = result.source; mPreviewingFile = file;
    mPreviewToken = {mEngine.previews().state().token};
    mMeasuredTrimDb = double(result.metadata["audition_trim_db"]); updatePreviewGain();
    const auto& prep = result.preparation;
    setPreparationLine(result.metadata["status_line"].toString(), prep.tempoOutOfRange ? PreparationTone::CannotBeMatched
        : prep.stretching || prep.transposing ? PreparationTone::WillChangeTheSound : PreparationTone::Neutral);
    const auto& tuning = mProject.projectTuning;
    mMicrotonalWarningLabel.setVisible(!tuning.empty() && tuning != "equal_temperament"
        && tuning.find("12-EDO") == std::string::npos && tuning.find("12_EDO") == std::string::npos);
    mMicrotonalWarningLabel.setText("Microtonal project: 12-EDO loop transposed by 12-EDO semitones", juce::dontSendNotification);
    if (kind == PreviewKind::Loop) rememberAudition(file);
    resized(); mListBox.updateContent();
}

/** Slider, reset and bypass use the actual prepared phrase's measured trim. */
void LoopBrowserPanel::updatePreviewGain() {
    if (mVolumeSource) mVolumeSource->setGain(float(mVolumeSlider.getValue())
        * (mAuditionTrimButton.getToggleState() ? juce::Decibels::decibelsToGain(float(mMeasuredTrimDb)) : 1.0f));
}

void LoopBrowserPanel::setPreparationLine(const juce::String& text, PreparationTone tone) {
    mPreparationTone = tone;
    mPreparationLabel.setText(text, juce::dontSendNotification);
    // The tooltip carries the whole sentence, because this row is one line and a
    // long one elides. An elided sentence that cannot be recovered is the same
    // silence §2.2 forbids.
    mPreparationLabel.setTooltip(text);
    repaint();
}

void LoopBrowserPanel::stopPreview() {
    if (mPreviewCancelled) mPreviewCancelled->store(true);
    if (!mPreviewJob.empty()) { JobQueue::getSharedJobQueue().cancelJob(mPreviewJob); mPreviewJob.clear(); }
    mEngine.previews().release(mPreviewToken);   // ours only: a receipt that was replaced does nothing
    clearPreviewLight();
}

/** Forgets the preview: the light, the file, the gain handle. Also what the owner calls when it ends ours. */
void LoopBrowserPanel::clearPreviewLight() {
    mPreviewToken = {};
    mVolumeSource.reset();
    mPreviewingFile = juce::File();
    mListBox.updateContent();
}

/** Explicit pack actions in the existing Loops pane. */
void LoopBrowserPanel::showPackMenu() {
    juce::PopupMenu menu;
    menu.addItem(1, "Install loop pack...");
    menu.addItem(4, "Update loop pack...");
    menu.addItem(5, "Create Loop from Selection...", mProject.selection.selectedRegionIds.size() == 1);
    const bool owned = isInstalledLoopPackFolder(mLoopsFolder);
    menu.addItem(2, "Validate selected pack and show details", owned);
    menu.addItem(3, "Remove selected pack (keep song media)", owned);
    juce::Component::SafePointer<LoopBrowserPanel> safe(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&mPacksButton), [safe](int action) {
        if (!safe) return;
        if (action == 1) safe->choosePack();
        if (action == 4) safe->choosePack("update");
        if (action == 5) safe->createSelectedLoop();
        if (action == 2) safe->runPackOperation("inspect", safe->mLoopsFolder.getParentDirectory().getFullPathName().toStdString());
        if (action == 3) safe->removeUserFolder();
    });
}

void LoopBrowserPanel::choosePack(std::string action) {
    mFolderChooser = std::make_unique<juce::FileChooser>("Select a loop pack folder containing tocco-pack.json", juce::File{}, "*");
    juce::Component::SafePointer<LoopBrowserPanel> safe(this);
    mFolderChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
        [safe, action](const juce::FileChooser& chooser) {
            if (!safe || !chooser.getResult().isDirectory()) return;
            const auto target = chooser.getResult().getFullPathName().toStdString();
            safe->inspectPackBeforeAcquire(target, action);
        });
}

/** Worker copies carry a thread-safe lifetime token, never a JUCE weak pointer. */
void LoopBrowserPanel::inspectPackBeforeAcquire(const std::string& target, const std::string& action) {
    std::weak_ptr<int> alive = mAliveToken;
    LibraryPackCommand inspect("inspect", target, [alive, self = this, action, target](const Job& job) {
                if (!alive.lock()) return;
                juce::Component::SafePointer<LoopBrowserPanel> safe(self);
                if (job.status != JobStatus::Done) {
                    safe->mScanStatusLabel.setText(job.error, juce::dontSendNotification); return;
                }
                const auto report = juce::JSON::parse(juce::String(job.resultRef));
                juce::AlertWindow::showOkCancelBox(juce::AlertWindow::InfoIcon, "Acquire loop pack",
                    report["summary"].toString(), action == "update" ? "Update" : "Install", "Cancel", nullptr,
                    juce::ModalCallbackFunction::create([safe, action, target](int answer) {
                        if (safe && answer) safe->runPackOperation(action, target);
                    }));
            });
    if (!inspect.execute(mProject)) mScanStatusLabel.setText(inspect.getErrorMessage(), juce::dontSendNotification);
}

/** Collect author intent before the shared worker snapshots the selected region. */
void LoopBrowserPanel::createSelectedLoop() {
    if (mProject.selection.selectedRegionIds.size() != 1) return;
    const auto region = mProject.selection.selectedRegionIds.front();
    const auto projectId = mProject.projectId;
    auto* dialog = new juce::AlertWindow("Create Loop from Selection", "Creates a new owned loop folder. Audio keeps this sound; MIDI uses the selected voice when played.", juce::AlertWindow::NoIcon);
    dialog->addTextEditor("destination", "", "New absolute loop folder");
    dialog->addTextEditor("author", "", "Author");
    dialog->addComboBox("format", {"Audio (current sound)", "MIDI (notes)"}, "Format");
    dialog->addButton("Create", 1); dialog->addButton("Cancel", 0);
    juce::Component::SafePointer<LoopBrowserPanel> safe(this);
    dialog->enterModalState(true, juce::ModalCallbackFunction::create([safe, dialog, region, projectId](int answer) {
        if (!safe || answer != 1 || safe->mProject.projectId != projectId) return;
        if (!juce::File::isAbsolutePath(dialog->getTextEditorContents("destination"))) {
            safe->mScanStatusLabel.setText("Choose an absolute destination folder for the loop.", juce::dontSendNotification); return;
        }
        CreateLoopCommand command(region, juce::File(dialog->getTextEditorContents("destination")), dialog->getTextEditorContents("author"),
            dialog->getComboBoxComponent("format")->getSelectedItemIndex() == 1,
            [alive = std::weak_ptr<int>(safe->mAliveToken), self = safe.getComponent()](const Job& job) {
                if (alive.lock()) self->mScanStatusLabel.setText(job.status == JobStatus::Done ? "Loop created in your library." : juce::String(job.error), juce::dontSendNotification);
            });
        const bool queued = command.execute(safe->mProject);
        safe->mScanStatusLabel.setText(queued ? command.getResultMessage() : command.getErrorMessage(), juce::dontSendNotification);
    }), true);
}

/** Job payload owns strings; weak lifetime protects a closed browser. */
void LoopBrowserPanel::runPackOperation(const std::string& action, const std::string& target) {
    if (action == "remove") stopPreview();
    std::weak_ptr<int> alive = mAliveToken;
    LibraryPackCommand command(action, target, [alive, self = this, action](const Job& job) {
        if (!alive.lock()) return;
        const bool ok = job.status == JobStatus::Done;
        if (ok && action != "inspect") {
            self->mLoopsFolder = LoopFolderRegistry::starterFolder(); self->refreshFileList();
        }
        const auto report = juce::JSON::parse(juce::String(job.resultRef));
        const auto text = ok ? report["summary"].toString().toStdString() : job.error;
        self->mScanStatusLabel.setText(ok ? "Pack " + juce::String(action) + " complete." : juce::String(text), juce::dontSendNotification);
        self->mScanStatusLabel.setTooltip(text);
        juce::AlertWindow::showMessageBoxAsync(ok ? juce::AlertWindow::InfoIcon : juce::AlertWindow::WarningIcon,
                                              "Library pack", text);
    });
    const bool ok = command.execute(mProject);
    mScanStatusLabel.setText(ok ? command.getResultMessage() : command.getErrorMessage(), juce::dontSendNotification);
}

void LoopBrowserPanel::chooseFolder() {
    mFolderChooser = std::make_unique<juce::FileChooser>(
        "Select Loops Folder",
        juce::File::getCurrentWorkingDirectory(),
        "*"
    );
    
    mFolderChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
        [this](const juce::FileChooser& chooser) {
            juce::File folder = chooser.getResult();
            if (folder.isDirectory()) {
                setLoopsFolder(folder);
            }
        });
}

bool LoopBrowserPanel::isPreviewActive() const {
    // Asks the output, not a local flag: a loop that was replaced or stopped elsewhere is not playing.
    return mPreviewToken.valid() && mEngine.previews().state().token == mPreviewToken.id;
}

juce::File LoopBrowserPanel::getPreviewingFile() const {
    return mPreviewingFile;
}

} // namespace MusiqueBox
