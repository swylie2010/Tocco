/** F71 editor wrapper: dependency selection is a visible, cancellable user action.
 * The callback goes through the same undoable command as MCP. */
#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <functional>
namespace MusiqueBox {
class PluginDependenciesPanel : public juce::Component, private juce::AudioProcessorListener, private juce::Timer {
public:
    PluginDependenciesPanel(juce::Component* editor, std::function<void(std::vector<std::string>)> chosen,
        std::function<void(bool)> edited)
        : content(editor), onChosen(std::move(chosen)), onEdited(std::move(edited)) {
        addAndMakeVisible(*content); addAndMakeVisible(files); addAndMakeVisible(clear);
        files.setButtonText("Set external sample/resource files...");
        files.setTooltip("Hash declared files with this plugin. Undeclared external dependencies remain unknown.");
        clear.setButtonText("Clear files"); clear.onClick = [this] { onChosen({}); };
        files.onClick = [this] { choose(); }; setSize(content->getWidth(), content->getHeight() + 32);
        if (auto* view = dynamic_cast<juce::AudioProcessorEditor*>(content.get())) {
            processor = &view->processor; processor->addListener(this); startTimerHz(4);
        }
    }
    void resized() override {
        auto area = getLocalBounds(); auto footer = area.removeFromBottom(32);
        clear.setBounds(footer.removeFromRight(85)); files.setBounds(footer); content->setBounds(area);
    }
    ~PluginDependenciesPanel() override {
        stopTimer(); if (processor) processor->removeListener(this);
        flushPending();
        if (auto* editor = dynamic_cast<juce::AudioProcessorEditor*>(content.get())) editor->processor.editorBeingDeleted(editor);
    }
    /** Message thread commits pending native changes before an invited agent edit. */
    void flushPending() { if (dirty.exchange(false) && onEdited) onEdited(programChanged.exchange(false)); }
    juce::AudioProcessor* editedProcessor() const { return processor; }
private:
    /** Vendor notifications may arrive on audio; do no allocation or project work there. */
    void audioProcessorParameterChanged(juce::AudioProcessor*, int, float) override { dirty.store(true); }
    void audioProcessorChanged(juce::AudioProcessor*, const juce::AudioProcessorListener::ChangeDetails&) override {
        programChanged.store(true); dirty.store(true);
    }
    void timerCallback() override { flushPending(); }
    std::atomic<bool> dirty{false};
    std::atomic<bool> programChanged{false};
    juce::AudioProcessor* processor = nullptr;
    std::unique_ptr<juce::Component> content;
    juce::TextButton files, clear;
    std::unique_ptr<juce::FileChooser> chooser;
    std::function<void(std::vector<std::string>)> onChosen;
    std::function<void(bool)> onEdited;
    void choose() {
        chooser = std::make_unique<juce::FileChooser>("Select this plugin's external samples/resources", juce::File{}, "*");
        juce::Component::SafePointer<PluginDependenciesPanel> safe(this);
        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
            | juce::FileBrowserComponent::canSelectMultipleItems, [safe](const juce::FileChooser& selected) {
                if (!safe) return;
                std::vector<std::string> paths;
                for (const auto& path : selected.getResults()) paths.push_back(path.getFullPathName().toStdString());
                if (!paths.empty()) safe->onChosen(std::move(paths));
            });
    }
};
}
