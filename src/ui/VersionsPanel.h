#pragma once

/*
==============================================================================
    VersionsPanel.h -- F49 stages 1 and 2: the window behind File > Versions...

    WHAT A PERSON DOES HERE. Sees every named version of the open song, newest
    at the top, each with its name, when it was kept and what it holds; and
    for any one of them presses Listen, Compare, Restore, Rename or Delete.
    "Listen to the song now" and "Stop" sit at the top beside "Save Named
    Version...", so hearing the old version and then the song as it is now is
    two presses, over the same bars, and the status line says which is playing.
    What Compare finds is shown in the box under the list, one line per thing.

    IT OWNS NO LOGIC. Every button calls a function MainComponent supplies,
    which runs the same Command the agent runs (VersionCommands.h). The panel
    reads the list (listVersions), draws it, and plays a buffer it is handed.

    WHY THE PLAYER LIVES HERE. Listening belongs to this window: closing the
    window stops the sound, because a version still playing after the window
    that named it has gone is a sound nobody can identify. The player feeds a
    rendered buffer to the audio device beside the engine; the engine and the
    song are never given the version.

    IT LIVES IN A HEADER SO A TEST CAN BUILD IT. A window only the running app
    constructs is how this project has shipped "tests green, and the app drew
    nothing" before (F47 stage 3, TemplatePickerDialog.h).

    LEGIBILITY. The panel is the arrange area's fixed dark (#17191C) in every
    finish, like the Timing editor. Measured (WCAG, 2026-09-14): #E6E9ED on the
    window 14.46:1 and on a row (#22252A) 12.62:1; secondary #B9C0C9 on a row
    8.38:1. The comparison box (#22252A, text #E6E9ED) is the row pair, 12.62:1.
    State is said in words, never by a colour alone. Rows are 15pt / 13pt, the
    comparison 14pt, and both scroll rather than shrinking.
==============================================================================
*/

#include <state/ProjectVersions.h>
#include <ui/Finish.h>

#include <engine/PreviewOwner.h>
#include <engine/PreviewSources.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace MusiqueBox {

inline const juce::Colour kVersionsText{0xffE6E9ED};
inline const juce::Colour kVersionsTextSecondary{0xffB9C0C9};
inline const juce::Colour kVersionsRow{0xff22252A};

/** The second line of a row: id, time, what it holds and where it came from. */
inline std::string versionRowDetail(const ProjectVersion& v)
{
    int kept = 0;
    for (const auto& e : v.media) if (e.status == VersionMediaStatus::Kept) ++kept;
    const std::string when = v.createdAtIso.size() >= 16
        ? v.createdAtIso.substr(0, 10) + " " + v.createdAtIso.substr(11, 5) : v.createdAtIso;
    std::string text = v.id + "  --  saved " + when + "  --  " + std::to_string(kept)
                     + (kept == 1 ? " sound kept" : " sounds kept");
    if (v.unavailableCount() > 0)
        text += ", " + std::to_string(v.unavailableCount()) + " already missing when saved";
    if (v.origin == "safety_before_restore") text += "  --  kept automatically before a restore";
    return text;
}

/**
 * Plays one rendered buffer through the app's ONE preview output (PreviewOwner). Message thread only.
 * R30 s2 (A30-04): this used to open its own audio callback beside the loop browser's and the
 * collaboration panel's, so nothing could know two sounds were playing. It now holds only a receipt:
 * a new audition anywhere replaces this one, and Play/Stop/Record end it without asking this panel.
 */
class BufferAuditionPlayer {
public:
    explicit BufferAuditionPlayer(PreviewOwner* owner) : mOwner(owner) {}
    ~BufferAuditionPlayer() { stop(); }

    /** The output's sample rate, or 0 when no output is open (the render then has nothing to match). */
    int deviceSampleRate() const { return mOwner ? mOwner->outputRate() : 0; }

    /** Starts `buffer` from its beginning. False, with a sentence, when it cannot be played. */
    bool play(std::shared_ptr<juce::AudioBuffer<float>> buffer, const std::string& label, std::string& error) {
        stop();
        if (!mOwner) { error = "No audio output is open, so it cannot be played."; return false; }
        if (!buffer || buffer->getNumSamples() == 0) { error = "There is nothing to play."; return false; }
        mToken = mOwner->claim(PreviewKind::Version, label, std::make_shared<SharedBufferSource>(std::move(buffer)),
                               [this] { mToken = {}; }, &error);
        return mToken.valid();
    }

    void stop() {
        if (mOwner) mOwner->release(mToken);
        mToken = {};
    }

    /** True only while THIS audition is the one on the output and has not played to its end. */
    bool isPlaying() const {
        if (!mOwner || !mToken.valid()) return false;
        mOwner->sweepFinished();
        // The sweep may have just ended us, and our Stopped callback then cleared mToken to 0. Without this
        // re-check, "no audition" (state token 0) would equal our cleared receipt (0) and read as playing.
        return mToken.valid() && mOwner->state().token == mToken.id;
    }

private:
    PreviewOwner* mOwner;
    PreviewToken mToken;
};

class VersionRowComponent : public juce::Component {
public:
    using Action = std::function<void(const ProjectVersion&)>;

    VersionRowComponent(const ProjectVersion& version, Action onListen, Action onCompare, Action onRestore,
                        Action onRename, Action onDelete)
        : mVersion(version) {
        setupButton(mListen, "Listen", "Hear this version, over the same bars as \"Listen to the song now\". The song is not changed.", onListen);
        setupButton(mCompare, "Compare", "List what is different between this version and the song as it is now.", onCompare);
        setupButton(mRestore, "Restore", "See what would change, then put the song back the way this version was. Undo puts it straight back.", onRestore);
        setupButton(mRename, "Rename", "Change this version's name or note.", onRename);
        setupButton(mDelete, "Delete", "Remove this version for good. The song itself is not changed.", onDelete);
    }

    void paint(juce::Graphics& g) override {
        g.setColour(kVersionsRow);
        g.fillRoundedRectangle(getLocalBounds().toFloat().reduced(1.0f), 4.0f);
        const int textWidth = juce::jmax(80, getWidth() - 24 - kButtonsWidth);
        g.setColour(kVersionsText);
        g.setFont(juce::Font(15.0f, juce::Font::bold));
        g.drawText(juce::String::fromUTF8(mVersion.label.c_str()), 12, 6, textWidth, 20, juce::Justification::left, true);
        g.setColour(kVersionsTextSecondary);
        g.setFont(juce::Font(13.0f, juce::Font::plain));
        g.drawText(juce::String::fromUTF8(versionRowDetail(mVersion).c_str()), 12, 26, textWidth, 18, juce::Justification::left, true);
        if (!mVersion.note.empty())
            g.drawText(juce::String::fromUTF8(mVersion.note.c_str()), 12, 44, textWidth, 18, juce::Justification::left, true);
    }

    void resized() override {
        int x = getWidth() - kButtonsWidth;
        for (auto* b : {&mListen, &mCompare, &mRestore, &mRename, &mDelete}) {
            b->setBounds(x, (getHeight() - 30) / 2, kButtonWidth, 30);
            x += kButtonWidth + 6;
        }
    }

    const ProjectVersion& version() const { return mVersion; }
    juce::TextButton& listenButton() { return mListen; }
    juce::TextButton& compareButton() { return mCompare; }
    juce::TextButton& restoreButton() { return mRestore; }
    juce::TextButton& renameButton() { return mRename; }
    juce::TextButton& deleteButton() { return mDelete; }

    static constexpr int kButtonWidth = 80;
    static constexpr int kButtonsWidth = 5 * (kButtonWidth + 6) + 4;

private:
    void setupButton(juce::TextButton& b, const char* text, const char* tip, Action click) {
        b.setButtonText(text);
        b.setTooltip(tip);
        b.onClick = [this, click] { if (click) click(mVersion); };
        addAndMakeVisible(b);
    }

    ProjectVersion mVersion;
    juce::TextButton mListen, mCompare, mRestore, mRename, mDelete;
};

class VersionsPanel : public juce::Component {
public:
    static constexpr int kRowHeight = 70;
    static constexpr int kDetailsHeight = 150;

    struct Actions {
        std::function<void()> saveNew;
        std::function<void()> listenNow;
        std::function<void()> stopListening;
        std::function<void(const ProjectVersion&)> listen;
        std::function<void(const ProjectVersion&)> compare;
        std::function<void(const ProjectVersion&)> restore;
        std::function<void(const ProjectVersion&)> rename;
        std::function<void(const ProjectVersion&)> remove;
    };

    /**
     * @param storeFolder    the open song's version folder; an empty File means the song was never saved
     * @param previews       the app's one preview output; nullptr (a test) means Listen says it cannot play
     */
    VersionsPanel(juce::File storeFolder, Actions actions, PreviewOwner* previews = nullptr)
        : mStore(std::move(storeFolder)), mActions(std::move(actions)), mPlayer(previews) {
        setupTopButton(mSaveNew, "Save Named Version...", "Keep the song as it is right now, under a name you choose.", mActions.saveNew);
        setupTopButton(mListenNow, "Listen to the song now", "Hear the song as it is now, over the same bars a version's Listen plays.", mActions.listenNow);
        setupTopButton(mStop, "Stop", "Stop listening.", [this] { stopPlaying(); if (mActions.stopListening) mActions.stopListening(); });
        setupDetails();
        mStatus.setFont(juce::Font(13.0f, juce::Font::plain));
        mStatus.setColour(juce::Label::textColourId, kVersionsText);
        addAndMakeVisible(mStatus);
        mViewport.setViewedComponent(&mRowHolder, false);
        mViewport.setScrollBarsShown(true, false);
        addAndMakeVisible(mViewport);
        setSize(900, 600);
        refresh();
    }

    ~VersionsPanel() override { mPlayer.stop(); }

    /** Re-reads the version folder. Cheap: one small file per version, no audio opened. */
    void refresh() {
        mRows.clear();
        const auto listing = listVersions(mStore);
        const bool saved = mStore != juce::File();
        mSaveNew.setEnabled(saved);
        mListenNow.setEnabled(saved);
        for (auto it = listing.versions.rbegin(); it != listing.versions.rend(); ++it) {  // newest first
            auto* row = new VersionRowComponent(*it, mActions.listen, mActions.compare, mActions.restore, mActions.rename, mActions.remove);
            mRows.add(row);
            mRowHolder.addAndMakeVisible(row);
        }
        setIdleStatus(listing);
        resized();
        repaint();
    }

    /** A sentence at the foot of the window: progress, a result, or a refusal. */
    void say(const std::string& sentence) { mStatus.setText(juce::String::fromUTF8(sentence.c_str()), juce::dontSendNotification); }

    /** Puts a comparison (or any longer answer) in the box under the list, replacing what was there. */
    void showDetails(const std::string& text) {
        mDetails.setText(juce::String::fromUTF8(text.c_str()), false);
        mDetails.moveCaretToTop(false);
    }

    /** Plays a rendered audition and says what is playing; says why not when it cannot. */
    bool playAudition(std::shared_ptr<juce::AudioBuffer<float>> buffer, const std::string& whatIsPlaying) {
        std::string error;
        if (!mPlayer.play(std::move(buffer), whatIsPlaying, error)) { say(error + " " + whatIsPlaying); return false; }
        say(whatIsPlaying + " Press Stop to stop.");
        return true;
    }

    void stopPlaying() { mPlayer.stop(); say("Stopped listening."); }

    /** The device rate a render should use so the buffer plays at the right speed; 0 = no output open. */
    int playbackSampleRate() const { return mPlayer.deviceSampleRate(); }
    bool isListening() const { return mPlayer.isPlaying(); }

    void paint(juce::Graphics& g) override {
        g.fillAll(kArrangeBg);
        g.setColour(kVersionsText);
        g.setFont(juce::Font(16.0f, juce::Font::bold));
        g.drawText("Versions of this song", 16, 12, juce::jmax(80, getWidth() - 620), 26, juce::Justification::left, true);
    }

    void resized() override {
        mSaveNew.setBounds(getWidth() - 196, 10, 180, 30);
        mStop.setBounds(getWidth() - 196 - 76, 10, 70, 30);
        mListenNow.setBounds(getWidth() - 196 - 76 - 196, 10, 190, 30);
        const int top = 50, statusHeight = 40;
        const int listBottom = getHeight() - statusHeight - kDetailsHeight - 16;
        mViewport.setBounds(12, top, getWidth() - 24, juce::jmax(10, listBottom - top));
        mRowHolder.setSize(mViewport.getMaximumVisibleWidth(), juce::jmax(1, mRows.size() * kRowHeight));
        int y = 0;
        for (auto* row : mRows) { row->setBounds(0, y, mRowHolder.getWidth(), kRowHeight - 4); y += kRowHeight; }
        mDetails.setBounds(12, listBottom + 8, getWidth() - 24, kDetailsHeight);
        mStatus.setBounds(16, getHeight() - statusHeight - 4, getWidth() - 32, statusHeight);
    }

    int rowCount() const { return mRows.size(); }
    VersionRowComponent* rowAt(int index) { return mRows[index]; }
    std::string statusText() const { return mStatus.getText().toStdString(); }
    std::string detailsText() const { return mDetails.getText().toStdString(); }
    juce::TextButton& saveNewButton() { return mSaveNew; }
    juce::TextButton& listenNowButton() { return mListenNow; }
    juce::TextButton& stopButton() { return mStop; }
    const juce::TextEditor& detailsBox() const { return mDetails; }

private:
    void setupTopButton(juce::TextButton& b, const char* text, const char* tip, std::function<void()> click) {
        b.setButtonText(text);
        b.setTooltip(tip);
        b.onClick = [click] { if (click) click(); };
        addAndMakeVisible(b);
    }

    void setupDetails() {
        mDetails.setMultiLine(true, true);
        mDetails.setReadOnly(true);
        mDetails.setScrollbarsShown(true);
        mDetails.setFont(juce::Font(14.0f, juce::Font::plain));
        mDetails.setColour(juce::TextEditor::backgroundColourId, kVersionsRow);
        mDetails.setColour(juce::TextEditor::textColourId, kVersionsText);
        mDetails.setColour(juce::TextEditor::outlineColourId, kVersionsRow);
        mDetails.setTextToShowWhenEmpty("Press Compare on a version to see what is different from the song as it is now.",
                                        kVersionsTextSecondary);
        addAndMakeVisible(mDetails);
    }

    void setIdleStatus(const VersionListResult& listing) {
        if (mStore == juce::File()) { say(versionsNeedSavedSongSentence()); return; }
        if (!listing.error.empty()) { say(listing.error); return; }
        std::string text = listing.versions.empty()
            ? std::string("No versions yet. \"Save Named Version...\" keeps the song as it is now, under a name.")
            : std::to_string(listing.versions.size()) + (listing.versions.size() == 1 ? " version" : " versions")
              + ". The sounds they keep use " + juce::File::descriptionOfSizeInBytes(listing.storeBytes).toStdString() + " of disk.";
        if (!listing.skipped.empty()) text += "  " + std::to_string(listing.skipped.size()) + " could not be read: " + listing.skipped.front();
        say(text);
    }

    juce::File mStore;
    Actions mActions;
    BufferAuditionPlayer mPlayer;
    juce::TextButton mSaveNew, mListenNow, mStop;
    juce::TextEditor mDetails;
    juce::Label mStatus;
    juce::Viewport mViewport;
    juce::Component mRowHolder;
    juce::OwnedArray<VersionRowComponent> mRows;
};

} // namespace MusiqueBox
