#include "LoopBrowserPanel.h"
#include <state/CommandVocabulary.h>
#include <ui/MetalLookAndFeel.h>
#include <common/AppLogger.h>

namespace MusiqueBox {

static juce::File getSavedFolderFile() {
    return AudioEngine::getAppDataDirectory().getChildFile("loop_folder.txt");
}

LoopBrowserPanel::LoopBrowserPanel(ProjectState& project, AudioEngine& engine, juce::AudioDeviceManager* deviceManager)
    : mProject(project), mEngine(engine), mDeviceManager(deviceManager)
{
    writeGlobalAppLog("LoopBrowser", "Constructor entry");
    try {
        mFormatManager.registerBasicFormats();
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

    try {
        mFolderLabel.setText("No folder selected", juce::dontSendNotification);
    } catch (...) {}
    writeGlobalAppLog("LoopBrowser", "Constructor finished");
}

LoopBrowserPanel::~LoopBrowserPanel() {
    stopPreview();
    mPreviewThread.stopThread(2000);
}

void LoopBrowserPanel::initLayout() {
    writeGlobalAppLog("LoopBrowser", "initLayout entry");
    mTitleLabel.setFont(juce::Font(14.0f, juce::Font::bold));
    mTitleLabel.setColour(juce::Label::textColourId, juce::Colour(0xff00e5ff));
    mTitleLabel.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(mTitleLabel);
    
    mSetFolderButton.addListener(this);
    addAndMakeVisible(mSetFolderButton);
    writeGlobalAppLog("LoopBrowser", "mSetFolderButton setup done");
    
    mFolderLabel.setFont(juce::Font(10.0f));
    mFolderLabel.setColour(juce::Label::textColourId, juce::Colours::darkgrey);
    addAndMakeVisible(mFolderLabel);
    writeGlobalAppLog("LoopBrowser", "mFolderLabel setup done");
    
    writeGlobalAppLog("LoopBrowser", "mSearchBox setup entry");
    try {
        mSearchBox.setTextToShowWhenEmpty("Search loops...", juce::Colours::grey);
        mSearchBox.addListener(this);
        addAndMakeVisible(mSearchBox);
        writeGlobalAppLog("LoopBrowser", "mSearchBox setup completed");
    } catch (const std::exception& e) {
        writeGlobalAppLog("LoopBrowser", "EXCEPTIONAL ERROR in mSearchBox setup: " + std::string(e.what()));
    } catch (...) {
        writeGlobalAppLog("LoopBrowser", "UNKNOWN EXCEPTIONAL ERROR in mSearchBox setup");
    }

    mKeyFilterCombo.onChange = [this] { textEditorTextChanged(mSearchBox); };
    addAndMakeVisible(mKeyFilterCombo);

    mTagFilterCombo.onChange = [this] { textEditorTextChanged(mSearchBox); };
    addAndMakeVisible(mTagFilterCombo);
    
    writeGlobalAppLog("LoopBrowser", "mListBox setup");
    mListBox.setModel(this);
    mListBox.setRowHeight(24);
    addAndMakeVisible(mListBox);
    
    writeGlobalAppLog("LoopBrowser", "initPreviewControls start");
    initPreviewControls();
    writeGlobalAppLog("LoopBrowser", "initPreviewControls finished");
}

void LoopBrowserPanel::initPreviewControls() {
    writeGlobalAppLog("LoopBrowser", "initPreviewControls mStopPreviewButton setup");
    mStopPreviewButton.addListener(this);
    mStopPreviewButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xffef4444).withAlpha(0.2f));
    mStopPreviewButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xffef4444));
    addAndMakeVisible(mStopPreviewButton);

    writeGlobalAppLog("LoopBrowser", "initPreviewControls mVolumeSlider setup");
    mVolumeSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    mVolumeSlider.setRange(0.0, 1.0, 0.01);
    mVolumeSlider.setValue(0.8, juce::dontSendNotification);
    mVolumeSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    mVolumeSlider.setScrollWheelEnabled(true);
    mVolumeSlider.setDoubleClickReturnValue(true, 0.8);
    mVolumeSlider.setTooltip("Loop preview volume");
    mVolumeSlider.onValueChange = [this]() {
        if (mVolumeSource != nullptr) {
            mVolumeSource->setGain(static_cast<float>(mVolumeSlider.getValue()));
        }
    };
    addAndMakeVisible(mVolumeSlider);
    
    writeGlobalAppLog("LoopBrowser", "initPreviewControls mVolumeLabel setup");
    mVolumeLabel.setText("Vol", juce::dontSendNotification);
    mVolumeLabel.setFont(juce::Font(12.0f));
    mFolderLabel.setColour(juce::Label::textColourId, juce::Colours::grey);
    addAndMakeVisible(mVolumeLabel);
    writeGlobalAppLog("LoopBrowser", "initPreviewControls end");
}

void LoopBrowserPanel::paint(juce::Graphics& g) {
    // README Loops panel: a brushed-metal column. Grain runs horizontally —
    // the metal's long axis is vertical. One drawMetalPanel (skin rule S4);
    // the colours come from whatever finish the app currently holds (S2).
    const Finish& f = MetalLookAndFeel::activeFinish(*this);
    MetalLookAndFeel::paintCachedPanel(g, *this, getLocalBounds(), f, true, 0.0f);

    // Route text and the inset search-well colours through the active finish.
    // setColour only repaints when the value actually changes, so this can't
    // form a paint feedback loop.
    mTitleLabel.setColour(juce::Label::textColourId, f.glow);
    mFolderLabel.setColour(juce::Label::textColourId, f.ink.withAlpha(0.7f));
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
    
    auto folderRow = r.removeFromTop(24);
    mSetFolderButton.setBounds(folderRow.removeFromRight(100));
    mFolderLabel.setBounds(folderRow);
    r.removeFromTop(6);
    
    auto searchRow = r.removeFromTop(24);
    mStopPreviewButton.setBounds(searchRow.removeFromRight(45));
    searchRow.removeFromRight(5); // gap
    mSearchBox.setBounds(searchRow);
    r.removeFromTop(6);

    auto filterRow = r.removeFromTop(24);
    int halfW = (filterRow.getWidth() - 4) / 2;
    mKeyFilterCombo.setBounds(filterRow.removeFromLeft(halfW));
    filterRow.removeFromLeft(4);
    mTagFilterCombo.setBounds(filterRow);
    r.removeFromTop(6);
    
    auto volumeRow = r.removeFromBottom(24);
    mVolumeLabel.setBounds(volumeRow.removeFromLeft(30));
    mVolumeSlider.setBounds(volumeRow);
    r.removeFromBottom(6);
    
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

    g.setColour(juce::Colours::white.withAlpha(isCurrentPreview ? 1.0f : 0.9f));
    g.setFont(12.0f);
    g.drawText(file.getFileNameWithoutExtension(), 10, 0, width - 100, height, juce::Justification::left);

    double bpm = detectBpmFromFilename(file.getFileNameWithoutExtension().toStdString());
    if (bpm > 0.0) {
        // Mono BPM chip (README "mono BPM chips"). The playing row inverts it:
        // filled Glow with dark text, matching the README's playing-row cue.
        juce::Rectangle<int> chip(width - 92, height / 2 - 8, 78, 16);
        g.setColour(isCurrentPreview ? f.glow : f.glow.withAlpha(0.18f));
        g.fillRoundedRectangle(chip.toFloat(), 4.0f);
        g.setColour(isCurrentPreview ? kLcdWellTop : f.glow.brighter(0.2f));
        g.setFont(juce::Font(juce::Font::getDefaultMonospacedFontName(), 9.0f, juce::Font::bold));
        g.drawText(juce::String(static_cast<int>(bpm)) + " BPM", chip, juce::Justification::centred);
    }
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

juce::var LoopBrowserPanel::getDragSourceDescription(const juce::SparseSet<int>& rowsToDrag) {
    if (rowsToDrag.size() == 0) return {};
    int row = rowsToDrag[0];
    if (row >= 0 && row < mFilteredFiles.size()) {
        return "loop_file:" + mFilteredFiles[row].getFullPathName();
    }
    return {};
}

void LoopBrowserPanel::buttonClicked(juce::Button* button) {
    if (button == &mSetFolderButton) {
        chooseFolder();
    } else if (button == &mStopPreviewButton) {
        stopPreview();
    }
}

LoopBrowserPanel::LoopMetadata LoopBrowserPanel::getMetadataForFile(const juce::File& file) const {
    std::string fname = file.getFileName().toStdString();
    for (const auto& meta : mMetadataList) {
        if (meta.filename == fname) return meta;
    }
    LoopMetadata fallback;
    fallback.filename = fname;
    fallback.name = file.getFileNameWithoutExtension().toStdString();
    fallback.bpm = detectBpmFromFilename(fallback.name);
    return fallback;
}

void LoopBrowserPanel::loadIndexJson() {
    mMetadataList.clear();
    mKeyFilterCombo.clear();
    mTagFilterCombo.clear();
    mKeyFilterCombo.addItem("Key: All", 1);
    mTagFilterCombo.addItem("Tag: All", 1);

    if (!mLoopsFolder.isDirectory()) return;
    juce::File indexFile = mLoopsFolder.getChildFile("loops_index.json");
    if (!indexFile.existsAsFile()) return;

    auto parsed = juce::JSON::parse(indexFile);
    if (parsed.isObject() && parsed.getDynamicObject()->hasProperty("loops")) {
        if (auto* arr = parsed.getDynamicObject()->getProperty("loops").getArray()) {
            std::set<std::string> keys;
            std::set<std::string> tags;
            for (int i = 0; i < arr->size(); ++i) {
                auto* obj = arr->getReference(i).getDynamicObject();
                if (obj && obj->hasProperty("filename")) {
                    LoopMetadata meta;
                    meta.filename = obj->getProperty("filename").toString().toStdString();
                    meta.name = obj->hasProperty("name") ? obj->getProperty("name").toString().toStdString() : meta.filename;
                    meta.bpm = obj->hasProperty("bpm") ? static_cast<double>(obj->getProperty("bpm")) : 0.0;
                    meta.key = obj->hasProperty("key") ? obj->getProperty("key").toString().toStdString() : "";
                    meta.genre = obj->hasProperty("genre") ? obj->getProperty("genre").toString().toStdString() : "";
                    if (obj->hasProperty("tags")) {
                        if (auto* tagArr = obj->getProperty("tags").getArray()) {
                            for (int j = 0; j < tagArr->size(); ++j) {
                                std::string t = tagArr->getReference(j).toString().toStdString();
                                meta.tags.push_back(t);
                                tags.insert(t);
                            }
                        }
                    }
                    if (!meta.key.empty()) keys.insert(meta.key);
                    mMetadataList.push_back(meta);
                }
            }
            int keyId = 2;
            for (const auto& k : keys) {
                mKeyFilterCombo.addItem("Key: " + k, keyId++);
            }
            int tagId = 2;
            for (const auto& t : tags) {
                mTagFilterCombo.addItem("Tag: " + t, tagId++);
            }
        }
    }
    mKeyFilterCombo.setSelectedId(1, juce::dontSendNotification);
    mTagFilterCombo.setSelectedId(1, juce::dontSendNotification);
}

void LoopBrowserPanel::textEditorTextChanged(juce::TextEditor& editor) {
    juce::ignoreUnused(editor);
    mFilteredFiles.clear();
    juce::String searchStr = mSearchBox.getText().toLowerCase();
    
    juce::String selectedKeyStr = mKeyFilterCombo.getText();
    std::string selectedKey = "";
    if (selectedKeyStr.startsWith("Key: ") && selectedKeyStr != "Key: All") {
        selectedKey = selectedKeyStr.substring(5).toStdString();
    }
    
    juce::String selectedTagStr = mTagFilterCombo.getText();
    std::string selectedTag = "";
    if (selectedTagStr.startsWith("Tag: ") && selectedTagStr != "Tag: All") {
        selectedTag = selectedTagStr.substring(5).toStdString();
    }

    for (const auto& f : mAllFiles) {
        LoopMetadata meta = getMetadataForFile(f);
        bool keyMatch = selectedKey.empty() || (meta.key == selectedKey);
        bool tagMatch = selectedTag.empty() || (std::find(meta.tags.begin(), meta.tags.end(), selectedTag) != meta.tags.end());
        bool textMatch = searchStr.isEmpty() || f.getFileName().toLowerCase().contains(searchStr) ||
                         juce::String(meta.key).toLowerCase().contains(searchStr) ||
                         juce::String(meta.name).toLowerCase().contains(searchStr);
        if (textMatch && keyMatch && tagMatch) {
            mFilteredFiles.add(f);
        }
    }
    mListBox.updateContent();
}

void LoopBrowserPanel::setLoopsFolder(const juce::File& folder) {
    mLoopsFolder = folder;
    mFolderLabel.setText(folder.getFileName(), juce::dontSendNotification);
    mFolderLabel.setTooltip(folder.getFullPathName());
    
    juce::File savedFile = getSavedFolderFile();
    savedFile.getParentDirectory().createDirectory();
    savedFile.replaceWithText(folder.getFullPathName());
    
    refreshFileList();
}

void LoopBrowserPanel::visibilityChanged() {
    if (isVisible()) {
        if (!mLoopsFolder.isDirectory()) {
            juce::File savedFile = getSavedFolderFile();
            juce::File folder;
            if (savedFile.existsAsFile()) {
                folder = juce::File(savedFile.loadFileAsString().trim());
            }
            if (!folder.isDirectory()) {
                folder = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                             .getParentDirectory().getChildFile("assets").getChildFile("loops");
            }
            if (!folder.isDirectory()) {
                folder = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("loops");
            }
            if (folder.isDirectory()) {
                setLoopsFolder(folder);
                return;
            }
        }
        refreshFileList();
    }
}

void LoopBrowserPanel::refreshFileList() {
    mAllFiles.clear();
    if (!mLoopsFolder.isDirectory()) return;
    
    loadIndexJson();
    mLoopsFolder.findChildFiles(mAllFiles, juce::File::findFiles, false, "*.wav;*.aif;*.aiff;*.mp3;*.flac;*.mid;*.midi");
    
    textEditorTextChanged(mSearchBox);
}

void LoopBrowserPanel::previewLoop(const juce::File& file) {
    stopPreview();
    if (!mPreviewThread.isThreadRunning()) {
        mPreviewThread.startThread();
    }
    std::unique_ptr<juce::AudioFormatReader> reader(mFormatManager.createReaderFor(file));
    if (reader == nullptr) return;
    
    auto formatSource = std::make_unique<juce::AudioFormatReaderSource>(reader.release(), true);
    auto bufferingSource = std::make_unique<juce::BufferingAudioSource>(formatSource.release(), mPreviewThread, true, 32768);
    bufferingSource->setLooping(true);
    
    mVolumeSource = std::make_unique<VolumeAudioSource>(std::move(bufferingSource));
    mVolumeSource->setGain(static_cast<float>(mVolumeSlider.getValue()));
    
    mPreviewPlayer = std::make_unique<juce::AudioSourcePlayer>();
    mPreviewPlayer->setSource(mVolumeSource.get());
    
    if (mDeviceManager != nullptr) {
        mDeviceManager->addAudioCallback(mPreviewPlayer.get());
    }
    mPreviewingFile = file;
    mListBox.updateContent();
}

void LoopBrowserPanel::stopPreview() {
    if (mPreviewPlayer != nullptr) {
        if (mDeviceManager != nullptr) {
            mDeviceManager->removeAudioCallback(mPreviewPlayer.get());
        }
        mPreviewPlayer->setSource(nullptr);
        mPreviewPlayer.reset();
    }
    mVolumeSource.reset();
    mPreviewingFile = juce::File();
    mListBox.updateContent();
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
    return mPreviewingFile.exists();
}

juce::File LoopBrowserPanel::getPreviewingFile() const {
    return mPreviewingFile;
}

} // namespace MusiqueBox
