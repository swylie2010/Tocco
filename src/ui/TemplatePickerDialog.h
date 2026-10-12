#pragma once

/*
==============================================================================
    TemplatePickerDialog.h

    "Choose Project Template" -- the dialog behind File > New from Template.

    IT LIVES IN A HEADER SO A TEST CAN BUILD IT. F47 stage 3 turned this from a
    fixed array of six labels into a viewport of real row components reading a
    folder, and a UI class that nothing but the running app ever constructs is
    how this project gets "build green, lint green, tests green, and the app drew
    nothing". The same reasoning moved PluginManagerDialog out of MainComponent
    the day before.
==============================================================================
*/

#include <engine/OfflineRenderService.h>
#include <state/CommandVocabulary.h>
#include <state/ProjectTemplates.h>
#include <state/StateModels.h>
#include <ui/LoopBrowserPanel.h>

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace MusiqueBox {

/*
    F47 stage 3 -- "Choose Project Template".

    The rows come from `listProjectTemplates()`, which reads the templates folder
    and describes each file from its own contents. Before this the array was typed
    out here: six rows for five files, so "Cinematic" was a row that could only
    ever produce an error, and three of the tempos printed were not the tempos in
    the files.

    THE PLAY BUTTON PLAYS THE SONG. It used to point at a loop file in
    `assets/loops/`, and not one of the five names it asked for exists -- every
    preview button in this dialog has been enabled and inert. It now renders the
    template itself, offline, on a background thread, and previews the result.
    Auditioning touches nothing: the template is loaded into a ProjectState of its
    own, so the song currently open is not read, changed or marked dirty.

    Rows are 15pt on 13pt over #21242f, which is 9:1 or better, and the list
    scrolls instead of squeezing more rows into the same height.
*/
class TemplateRowComponent : public juce::Component {
public:
    TemplateRowComponent(const ProjectTemplateEntry& entry,
                         std::function<void(const ProjectTemplateEntry&)> onAudition,
                         std::function<void(const std::string&)> onOpen)
        : mEntry(entry) {
        // Painted row text is not exposed to screen readers. Keep the song's
        // identity on both actions so they make sense outside the visual row.
        setTitle(entry.displayName);
        setDescription(entry.summary);
        mAuditionButton.setTitle("Play " + entry.displayName);
        mOpenButton.setTitle("Open " + entry.displayName);
        mAuditionButton.setButtonText(entry.playsOnItsOwn ? "Play" : "--");
        mAuditionButton.setEnabled(entry.playsOnItsOwn);
        // An empty skeleton has nothing to audition, and a button that is present
        // but does nothing is the defect this dialog just had. So it says so.
        mAuditionButton.setTooltip(entry.playsOnItsOwn
            ? "Hear this song before opening it"
            : "This template has no recorded parts yet -- nothing to play");
        mAuditionButton.onClick = [this, onAudition]() { if (onAudition) onAudition(mEntry); };
        addAndMakeVisible(mAuditionButton);

        mOpenButton.setButtonText("Open");
        mOpenButton.onClick = [this, onOpen]() {
            if (onOpen) onOpen(mEntry.id);
            if (auto* dw = findParentComponentOfClass<juce::DialogWindow>()) {
                dw->exitModalState(1);
            }
        };
        addAndMakeVisible(mOpenButton);
    }

    void paint(juce::Graphics& g) override {
        g.setColour(juce::Colour(0xff21242f));
        g.fillRoundedRectangle(getLocalBounds().toFloat().reduced(1.0f), 4.0f);
        const int textLeft = 74;
        const int textWidth = juce::jmax(80, getWidth() - textLeft - 160);
        g.setColour(juce::Colours::white);
        g.setFont(juce::Font(15.0f, juce::Font::bold));
        g.drawText(mEntry.displayName, textLeft, 5, textWidth, 20, juce::Justification::left);
        g.setColour(juce::Colour(0xffc3cad6));
        g.setFont(juce::Font(13.0f, juce::Font::plain));
        g.drawText(mEntry.summary, textLeft, 25, textWidth, 18, juce::Justification::left);
    }

    void resized() override {
        mAuditionButton.setBounds(12, 9, 52, 28);
        mOpenButton.setBounds(getWidth() - 84, 9, 72, 28);
    }

private:
    ProjectTemplateEntry mEntry;
    juce::TextButton mAuditionButton;
    juce::TextButton mOpenButton;
};

class TemplatePickerComponent : public juce::Component {
public:
    static constexpr int kRowHeight = 50;

    /**
     * @param promisedIds  the templates Tocco says it ships. Stated by the
     *                     caller, not by this class: a list derived from a
     *                     folder cannot notice that something promised is
     *                     missing from it. See MainComponent's
     *                     promisedTemplateIds() and Rule 27-A.
     */
    TemplatePickerComponent(LoopBrowserPanel* browser,
                            std::vector<std::string> promisedIds,
                            std::function<void(const std::string&)> onSelect)
        : mBrowser(browser), mPromisedIds(std::move(promisedIds)), mOnSelect(onSelect) {
        mEntries = listProjectTemplates();

        mStatusLabel.setFont(juce::Font(13.0f, juce::Font::plain));
        mStatusLabel.setColour(juce::Label::textColourId, juce::Colour(0xffc3cad6));
        mStatusLabel.setText(statusForIdle(), juce::dontSendNotification);
        addAndMakeVisible(mStatusLabel);

        for (const auto& entry : mEntries) {
            auto* row = new TemplateRowComponent(
                entry,
                [this](const ProjectTemplateEntry& e) { auditionTemplate(e); },
                [this](const std::string& id) { if (mOnSelect) mOnSelect(id); });
            mRows.add(row);
            mRowHolder.addAndMakeVisible(row);
        }
        mRowHolder.setSize(520, juce::jmax(1, (int)mRows.size() * kRowHeight));
        mViewport.setViewedComponent(&mRowHolder, false);
        mViewport.setScrollBarsShown(true, false);
        addAndMakeVisible(mViewport);

        const int visibleRows = juce::jlimit(1, 7, (int)mRows.size());
        setSize(560, 96 + visibleRows * kRowHeight);
    }

    ~TemplatePickerComponent() override {
        // The render job holds a flag, not this component: the dialog can be closed
        // while a render is still running and the job must not write to a dead
        // object. See mAuditionAlive.
        *mAuditionAlive = false;
        if (mBrowser != nullptr) mBrowser->stopPreview();
    }

    void paint(juce::Graphics& g) override {
        g.fillAll(juce::Colour(0xff12131c));
        g.setColour(juce::Colours::white);
        g.setFont(juce::Font(16.0f, juce::Font::bold));
        g.drawText("Choose Project Template", 16, 12, getWidth() - 32, 24, juce::Justification::left);
    }

    void resized() override {
        const int listTop = 44;
        const int statusHeight = 26;
        mViewport.setBounds(12, listTop, getWidth() - 24,
                            getHeight() - listTop - statusHeight - 8);
        mRowHolder.setSize(mViewport.getMaximumVisibleWidth(),
                           juce::jmax(1, (int)mRows.size() * kRowHeight));
        int y = 0;
        for (auto* row : mRows) {
            row->setBounds(0, y, mRowHolder.getWidth(), kRowHeight - 4);
            y += kRowHeight;
        }
        mStatusLabel.setBounds(16, getHeight() - statusHeight - 4, getWidth() - 32, statusHeight);
    }

    /** How many rows were really constructed. For the render proof. */
    int rowCount() const { return mRows.size(); }

    /** The sentence at the foot of the dialog, exactly as a person reads it. */
    std::string statusText() const { return mStatusLabel.getText().toStdString(); }

    /** One row, for a test that needs to know it was given real bounds. */
    const juce::Component* rowAt(int index) const { return mRows[index]; }

    /** What the rows say, top to bottom, as the dialog ordered them. */
    std::vector<std::string> rowNames() const {
        std::vector<std::string> names;
        for (const auto& entry : mEntries) names.push_back(entry.displayName);
        return names;
    }

private:
    std::string statusForIdle() const {
        int playable = 0;
        for (const auto& e : mEntries) if (e.playsOnItsOwn) ++playable;
        std::string text = std::to_string(mEntries.size()) + " templates installed, "
             + std::to_string(playable) + " of them play as soon as you open them.";
        const auto missing = missingPromisedTemplates(mPromisedIds, mEntries);
        if (!missing.empty()) {
            text += "  NOT INSTALLED: ";
            for (size_t i = 0; i < missing.size(); ++i) {
                if (i > 0) text += ", ";
                text += missing[i];
            }
        }
        return text;
    }

    /**
     * Renders one template and plays it.
     *
     * The render runs on a background thread because a 60-second song takes a
     * second or two to render and the message thread is drawing this dialog. The
     * label says what is happening the whole time -- a button that goes quiet for
     * two seconds reads as broken.
     */
    void auditionTemplate(const ProjectTemplateEntry& entry) {
        if (mBrowser == nullptr) {
            say("Cannot play: the loop browser is not available.");
            return;
        }
        mBrowser->stopPreview();
        if (mAuditionRunning) {          // second press on a playing row: stop
            mAuditionRunning = false;
            say("Stopped.");
            return;
        }
        mAuditionRunning = true;
        say("Rendering " + entry.displayName + " -- one moment...");
        startAuditionRender(entry.filePath, entry.displayName);
    }

    /** Sets the status line. One place, so every one of these reads the same. */
    void say(const std::string& sentence) {
        mStatusLabel.setText(sentence, juce::dontSendNotification);
    }

    /**
     * Renders on a background thread and reports back on the message thread.
     *
     * The dialog can be closed while a render is still running, so the job holds
     * a shared flag rather than a pointer to this object, and checks it before
     * touching anything.
     */
    void startAuditionRender(const std::string& path, const std::string& name) {
        auto alive = mAuditionAlive;
        LoopBrowserPanel* browser = mBrowser;
        juce::Component::SafePointer<TemplatePickerComponent> safeThis(this);

        juce::Thread::launch([alive, browser, safeThis, path, name]() mutable {
            std::string error;
            const juce::File rendered = renderTemplateToTempFile(path, error);
            juce::MessageManager::callAsync([alive, browser, safeThis, rendered, error, name]() {
                if (!*alive || safeThis == nullptr) return;
                if (rendered.existsAsFile()) {
                    browser->previewLoop(rendered);
                    safeThis->say("Playing " + name + " -- press Play again to stop.");
                } else {
                    safeThis->mAuditionRunning = false;
                    safeThis->say("Could not play " + name + ": " + error);
                }
            });
        });
    }

    /**
     * Loads a template into a ProjectState of its own and renders it to a WAV in
     * the temp folder. Returns an empty File and a reason on any failure -- a
     * silent empty file would be indistinguishable from a song that renders to
     * silence, which is exactly the confusion F47 keeps paying for.
     */
    static juce::File renderTemplateToTempFile(const std::string& templatePath,
                                               std::string& outError) {
        try {
            ProjectState candidate;
            LoadProjectCommand load(templatePath, nullptr, true);
            if (!load.execute(candidate)) {
                outError = load.getErrorMessage();
                if (outError.empty()) outError = "the template did not load";
                return {};
            }
            double endBeat = 0.0;
            for (const auto& track : candidate.tracks) {
                for (const auto& region : track.regions) {
                    endBeat = std::max(endBeat, region.startBeat + region.lengthBeats);
                }
            }
            if (endBeat <= 0.0) {
                outError = "this template has no recorded parts";
                return {};
            }
            OfflineRenderParams params;
            params.startBeat = 0.0;
            params.endBeat = endBeat;
            params.sampleRate = 44100;
            const juce::File out = juce::File::getSpecialLocation(juce::File::tempDirectory)
                .getChildFile("tocco_template_audition.wav");
            const OfflineRenderResult result =
                OfflineRenderService::renderToFile(candidate, params,
                                                   out.getFullPathName().toStdString());
            if (!result.success) {
                outError = result.errorMessage.empty() ? "the render failed" : result.errorMessage;
                return {};
            }
            return out;
        } catch (const std::exception& e) {
            outError = e.what();
            return {};
        }
    }

    LoopBrowserPanel* mBrowser;
    std::vector<std::string> mPromisedIds;
    std::function<void(const std::string&)> mOnSelect;
    std::vector<ProjectTemplateEntry> mEntries;
    juce::OwnedArray<TemplateRowComponent> mRows;
    juce::Component mRowHolder;
    juce::Viewport mViewport;
    juce::Label mStatusLabel;
    bool mAuditionRunning{false};
    std::shared_ptr<bool> mAuditionAlive{std::make_shared<bool>(true)};
};

} // namespace MusiqueBox
