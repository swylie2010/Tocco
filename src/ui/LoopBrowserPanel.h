#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include <state/StateModels.h>
#include <engine/AudioEngine.h>
#include <vector>
#include <string>

namespace MusiqueBox {

class VolumeAudioSource : public juce::AudioSource {
public:
    explicit VolumeAudioSource(std::unique_ptr<juce::AudioSource> inputSource)
        : source(std::move(inputSource)) {}
        
    void prepareToPlay(int samplesPerBlockExpected, double sampleRate) override {
        if (source) source->prepareToPlay(samplesPerBlockExpected, sampleRate);
    }
    
    void releaseResources() override {
        if (source) source->releaseResources();
    }
    
    void getNextAudioBlock(const juce::AudioSourceChannelInfo& bufferToFill) override {
        if (source) {
            source->getNextAudioBlock(bufferToFill);
            bufferToFill.buffer->applyGain(bufferToFill.startSample, bufferToFill.numSamples, gain.load());
        }
    }
    
    void setGain(float newGain) {
        gain.store(newGain);
    }
    
private:
    std::unique_ptr<juce::AudioSource> source;
    std::atomic<float> gain{1.0f};
};

class LoopBrowserPanel : public juce::Component,
                         public juce::ListBoxModel,
                         public juce::Button::Listener,
                         public juce::TextEditor::Listener {
public:
    LoopBrowserPanel(ProjectState& project, AudioEngine& engine, juce::AudioDeviceManager* deviceManager = nullptr);
    ~LoopBrowserPanel() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    // --- ListBoxModel Implementation ---
    int getNumRows() override;
    void paintListBoxItem(int rowNumber, juce::Graphics& g, int width, int height, bool rowIsSelected) override;
    void listBoxItemDoubleClicked(int rowNumber, const juce::MouseEvent& event) override;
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

    // --- Public Getters for Testing ---
    juce::ComboBox& getKeyFilterCombo() { return mKeyFilterCombo; }
    juce::ComboBox& getTagFilterCombo() { return mTagFilterCombo; }
    const juce::Array<juce::File>& getFilteredFiles() const { return mFilteredFiles; }

    struct LoopMetadata {
        std::string filename;
        std::string name;
        double bpm{0.0};
        std::string key;
        std::vector<std::string> tags;
        std::string genre;
    };
    
    LoopMetadata getMetadataForFile(const juce::File& file) const;

private:
    void initLayout();
    void initPreviewControls();
    void refreshFileList();
    void loadIndexJson();
    void previewLoop(const juce::File& file);
    void chooseFolder();

    ProjectState& mProject;
    AudioEngine& mEngine;
    juce::AudioDeviceManager* mDeviceManager;

    juce::File mLoopsFolder;
    juce::Array<juce::File> mAllFiles;
    juce::Array<juce::File> mFilteredFiles;
    std::vector<LoopMetadata> mMetadataList;

    juce::Label mTitleLabel;
    juce::TextButton mSetFolderButton{"Select Folder..."};
    juce::Label mFolderLabel;
    juce::TextEditor mSearchBox;
    juce::ComboBox mKeyFilterCombo;
    juce::ComboBox mTagFilterCombo;
    juce::ListBox mListBox;
    juce::TextButton mStopPreviewButton{"Stop"};
    juce::Slider mVolumeSlider;
    juce::Label mVolumeLabel;

    // --- Preview Player ---
    juce::AudioFormatManager mFormatManager;
    std::unique_ptr<VolumeAudioSource> mVolumeSource;
    juce::TimeSliceThread mPreviewThread{"Loop Preview Thread"};
    std::unique_ptr<juce::AudioSourcePlayer> mPreviewPlayer;
    juce::File mPreviewingFile;

    std::unique_ptr<juce::FileChooser> mFolderChooser;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(LoopBrowserPanel)
};

} // namespace MusiqueBox
