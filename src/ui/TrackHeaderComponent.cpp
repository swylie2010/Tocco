#include "TrackHeaderComponent.h"
#include <agent/GuestServiceClient.h>
#include <ui/MetalLookAndFeel.h>
#include <state/CommandVocabulary.h>

// Reachability: "Ducking" -> SetDuckingCommand.
namespace MusiqueBox {

// How far the anodized tint (README 1c) pulls the metal stops toward the
// track hue. Matches MainComponent::drawTrack's existing headerFinish tint
// (0.18f) so the standalone tile reads identically once Task 3 wires it in.
static constexpr float kHueTintAmount = 0.18f;

// Design handoff README "Layout - Main Window" S4: track headers 64px,
// 4px color strip, name 600/12px, sub 9.5px, mini fader with 13px chrome
// thumb, M/S chips 20x17px (card 1c anodized header element, HTML lines
// ~211-212 / ~347). The design's own markup only ever draws TWO stacked
// chips (M, then S -- which becomes the glowing dot when armed, HTML line
// 239/365); this component keeps THREE separate real chips per rule G1
// (arm must stay its own clickable child, not folded into Solo), laid out
// as a horizontal row (M . S . dot) instead of the design's vertical pair
// so three 17px-tall chips actually fit inside a 45px-default tile -- a
// vertical 3-stack needs 17*3 + 3*2 = 57px, which overflows the tile and
// is the "off center or mis-sized" bug T3.5 exists to fix.
static constexpr int kStripW = 4;
static constexpr int kPad = 6;
static constexpr int kChipW = 20;
static constexpr int kChipH = 17;
static constexpr int kChipGap = 3;
// Fader footprint (height incl. thumb bleed): a placeholder box for a real
// chrome-thumbed LookAndFeel (README: 13px chrome thumb) that doesn't exist
// yet -- T3.5 only had to fix PLACEMENT/SIZING, so this reserves clean room
// under the name/sub-type text (design HTML lines ~208-209: a thin bar with
// a circular thumb sits directly beneath the text) without building that
// LookAndFeel. std::min-clamped in resized() so short tiles just drop it.
// 29 = a 4 px meter, 1 px gap and a 24 px fader: 24x24 is the smallest target
// a finger can reliably hit (WCAG 2.2; F51 s1, 2026-09-16 — it was 19).
static constexpr int kFaderH = 29;
static constexpr int kFaderBottomPad = 4;
static constexpr int kFaderMinTileH = 20; // below this, there's no room for a fader at all

TrackHeaderComponent::TrackHeaderComponent() {
    // Real juce::Button/Slider children (rule G1): each fires its own
    // callback from its own onClick/onValueChange, so the tile never
    // hit-tests a painted rectangle the way MainComponent used to.
    initMuteSoloChips();
    initArmChip();
    initFader();

    mInstrumentChip.setClickingTogglesState(false);
    mInstrumentChip.getProperties().set("metalStyle", "chip");
    mInstrumentChip.onClick = [this] {
        if (onInstrumentClick) onInstrumentClick();
    };
    addAndMakeVisible(mInstrumentChip);

    mTimebaseChip.setClickingTogglesState(true);
    mTimebaseChip.getProperties().set("metalStyle", "chip");
    mTimebaseChip.onClick = [this] {
        if (onTimebaseToggled) onTimebaseToggled(mTimebaseChip.getToggleState());
    };
    addAndMakeVisible(mTimebaseChip);

    mVoiceCombo.setTextWhenNothingSelected("Select Voice...");
    mVoiceCombo.onChange = [this] {
        if (mType == TrackType::Drummer) {
            const int index = mVoiceCombo.getSelectedId() - 1;
            if (index < 0 || index >= static_cast<int>(mDrummerStyleIds.size())) return;
            mDrummerCharacterId = mDrummerStyleIds[static_cast<size_t>(index)];
            if (onDrummerStyleChosen) onDrummerStyleChosen(mDrummerCharacterId);
            return;
        }
        if (onVoiceChanged) {
            int selectedId = mVoiceCombo.getSelectedId();
            if (selectedId > 0) {
                std::string voiceId = mVoiceCombo.getItemText(mVoiceCombo.indexOfItemId(selectedId)).toStdString();
                onVoiceChanged(voiceId);
            }
        }
    };
    addAndMakeVisible(mVoiceCombo);

    mAuditionButton.setTooltip(juce::String::fromUTF8("Audition Voice (▶)"));
    mAuditionButton.onClick = [this] {
        if (mType == TrackType::Drummer) {
            // Audition Drummer: generate two bars through the production
            // command into a throwaway project, never into the open song.
            ProjectState preview;
            Track drums; drums.id = mTrackId; drums.type = TrackType::Drummer; drums.drummerStyle = mDrummerCharacterId;
            preview.tracks.push_back(drums);
            GenerateDrummerPatternCommand command(mTrackId, mDrummerCharacterId, 8.0);
            if (command.execute(preview) && onAuditionDrummer) {
                mDrummerAuditionNotes = preview.tracks.front().regions.front().midiNotes;
                std::sort(mDrummerAuditionNotes.begin(), mDrummerAuditionNotes.end(),
                          [](const MidiNote& a, const MidiNote& b) { return a.startBeat < b.startBeat; });
                mDrummerAuditionIndex = 0;
                mDrummerAuditionStartedMs = juce::Time::currentTimeMillis();
                startTimerHz(100);
            }
            return;
        }
        if (onAuditionVoice) {
            std::string voiceId = mVoiceCombo.getText().toStdString();
            if (!voiceId.empty() && voiceId != "Select Voice...") {
                onAuditionVoice(voiceId);
            }
        }
    };
    addAndMakeVisible(mAuditionButton);

    // Says what the control does, in words that describe the behaviour rather than
    // naming another company's product. Sowily, 2026-09-02: "We can't say [that
    // product name] anyway, not in the code and certainly not in the user buttons."
    // The name is elided from this comment too, because "not in the code" includes
    // the comment explaining why it is not in the code.
    mDuckingChip.setTooltip("Ducking, in one control: make this track the source that "
                            "ducks the others, or duck this track under the source.");
    mDuckingChip.onClick = [this] {
        juce::PopupMenu menu;
        menu.addItem(1, "Set as Duck Source", true, mIsDuckSource);
        menu.addItem(2, "Duck this Track", true, mIsDucked);
        menu.addItem(3, "Remove Ducking", true, !mIsDuckSource && !mIsDucked);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&mDuckingChip), [this](int result) {
            if (result == 1) {
                if (onDuckingToggled) onDuckingToggled(true, false);
            } else if (result == 2) {
                if (onDuckingToggled) onDuckingToggled(false, true);
            } else if (result == 3) {
                if (onDuckingToggled) onDuckingToggled(false, false);
            }
        });
    };
    addAndMakeVisible(mDuckingChip);

    mFreezeChip.setTooltip(juce::String::fromUTF8("Freeze Track (❄)"));
    mFreezeChip.onClick = [this] {
        if (onFreezeToggled) onFreezeToggled();
    };
    addAndMakeVisible(mFreezeChip);
}

void TrackHeaderComponent::timerCallback() {
    if (mDrummerAuditionIndex >= mDrummerAuditionNotes.size()) {
        stopTimer();
        return;
    }

    // Self-contained 120 BPM preview: two bars take four seconds, and no
    // transport or project state is touched. Fire every hit whose beat is due.
    const double elapsedBeats = static_cast<double>(juce::Time::currentTimeMillis()
                                                     - mDrummerAuditionStartedMs) / 500.0;
    while (mDrummerAuditionIndex < mDrummerAuditionNotes.size()
           && mDrummerAuditionNotes[mDrummerAuditionIndex].startBeat <= elapsedBeats) {
        if (onAuditionDrummer)
            onAuditionDrummer(mDrummerAuditionNotes[mDrummerAuditionIndex]);
        ++mDrummerAuditionIndex;
    }
    if (mDrummerAuditionIndex >= mDrummerAuditionNotes.size()) stopTimer();
}

void TrackHeaderComponent::initMuteSoloChips() {
    mMuteChip.setClickingTogglesState(true);
    mMuteChip.onClick = [this] {
        mMuted = mMuteChip.getToggleState();
        if (onMuteToggled) onMuteToggled();
    };
    addAndMakeVisible(mMuteChip);

    mSoloChip.setClickingTogglesState(true);
    mSoloChip.onClick = [this] {
        mSoloed = mSoloChip.getToggleState();
        if (onSoloToggled) onSoloToggled();
    };
    addAndMakeVisible(mSoloChip);
}

void TrackHeaderComponent::initArmChip() {
    // Arm reads red when engaged, matching the fixed (finish-independent)
    // record-red token every "armed" cue in the app uses. The metal
    // LookAndFeel paints chips itself and ignores buttonOn/textColourOnId, so
    // we tag this chip with a "metalStyle" the skin recognizes: it draws the
    // filled dot glyph in kRecordRed when the chip is toggled on (armed) --
    // the dot itself turns red, not just the halo around it. See
    // MetalLookAndFeel::drawButtonText.
    mArmChip.setClickingTogglesState(true);
    mArmChip.getProperties().set("metalStyle", "armChip");
    mArmChip.onClick = [this] {
        mArmed = mArmChip.getToggleState();
        if (onArmToggled) onArmToggled();
    };
    addAndMakeVisible(mArmChip);
}

void TrackHeaderComponent::initFader() {
    // Mini HORIZONTAL fader, -60..+6 dB -- matches every other volume
    // control's range (MainComponent's mixer volumeSlider) but horizontal
    // orientation to match the design (a thin bar under the name/sub-type
    // text, HTML lines ~208-209), not the vertical fader this tile used to
    // have -- that orientation was part of the placement bug T3.5 fixes.
    mFader.setSliderStyle(juce::Slider::LinearHorizontal);
    mFader.setRange(-60.0, 6.0, 0.1);
    mFader.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    mFader.setScrollWheelEnabled(true);
    mFader.setDoubleClickReturnValue(true, 0.0);
    mFader.setPopupDisplayEnabled(true, false, this);
    mFader.setTooltip("Track volume (dB)");
    mFader.onValueChange = [this] {
        mVolumeDb = static_cast<float>(mFader.getValue());
        if (onVolumeChanged) onVolumeChanged(mVolumeDb);
    };
    mFader.onDragStart = [this] {
        if (onVolumeDragStarted) onVolumeDragStarted(mVolumeDb);
    };
    mFader.onDragEnd = [this] {
        if (onVolumeDragEnded) onVolumeDragEnded(mVolumeDb);
    };
    addAndMakeVisible(mFader);
}

void TrackHeaderComponent::setTrack(const Track& t, const std::string& instrumentName) {
    std::string resolvedName = instrumentName;
    if (resolvedName.empty() && t.type != TrackType::Audio) {
        bool hasVst = false;
        for (const auto& fx : t.inserts) {
            if (fx.type == EffectType::VstPlugin && fx.isInstrument) {
                resolvedName = fx.pluginName;
                hasVst = true;
                break;
            }
        }
        if (!hasVst) {
            if (t.type == TrackType::Drummer) {
                resolvedName = "Drummer";
            } else {
                switch (t.synthWaveShape) {
                    case 0: resolvedName = "Sine"; break;
                    case 1: resolvedName = "Square"; break;
                    case 2: resolvedName = "Triangle"; break;
                    case 3: resolvedName = "Sawtooth"; break;
                    case 4: resolvedName = "Default Piano"; break;
                    default: resolvedName = "Built-in Synth"; break;
                }
            }
        }
    }

    bool nameChanged = (mInstrumentChip.getButtonText().toStdString() != resolvedName);

    if (mTrackId != t.id || mName != t.name || mType != t.type || mColorHex != t.colorHex ||
        mMuted != t.isMuted || mSoloed != t.isSoloed || mArmed != t.isArmed || mVolumeDb != t.volumeDb || 
        mIsTimebaseMusical != t.isTimebaseMusical || mVcaGroup != t.vcaGroup || nameChanged) {
        
        mTrackId = t.id;
        mName = t.name;
        setTooltip(juce::String::fromUTF8(mName.c_str()));   // N39: the header cuts long names off
        mType = t.type;
        mColorHex = t.colorHex;
        mMuted = t.isMuted;
        mSoloed = t.isSoloed;
        mArmed = t.isArmed;
        mVolumeDb = t.volumeDb;
        mIsTimebaseMusical = t.isTimebaseMusical;
        mVcaGroup = t.vcaGroup;
        mActiveChannelStripPreset = t.activeChannelStripPreset;
        mIsDuckSource = t.isDuckSource;
        mIsDucked = t.isDucked;
        mDuckSourceTrackId = t.duckSourceTrackId;
        mIsFrozen = t.isFrozen;
        mEditLocked = t.editLocked;

        if (mIsDuckSource) {
            mDuckingChip.setButtonText("DUCK SRC");
            mDuckingChip.setColour(juce::TextButton::buttonColourId, juce::Colours::gold.withAlpha(0.7f));
        } else if (mIsDucked) {
            mDuckingChip.setButtonText("DUCKED");
            mDuckingChip.setColour(juce::TextButton::buttonColourId, juce::Colours::cyan.withAlpha(0.6f));
        } else {
            mDuckingChip.setButtonText("DUCK");
            mDuckingChip.removeColour(juce::TextButton::buttonColourId);
        }

        if (mIsFrozen && mFreezeJob != FreezeJob::Running) mFreezeJob = FreezeJob::None;   // it worked
        paintFreezeChip();

        // dontSendNotification: this is a snapshot copy, not a user gesture --
        // it must not re-fire the very callbacks that report user gestures.
        // F51/R30 stage 5: a screen reader must identify the track and the
        // operation, not announce the painted one-character glyph ("M", "S",
        // or the record dot).  Refresh these when a rename changes the tile.
        const auto accessibleTrackName = juce::String::fromUTF8(mName.c_str());
        mMuteChip.setTitle(accessibleTrackName + " mute");
        mSoloChip.setTitle(accessibleTrackName + " solo");
        mArmChip.setTitle(accessibleTrackName + " record arm");
        mFader.setTitle(accessibleTrackName + " volume in decibels");
        mInstrumentChip.setTitle(accessibleTrackName + " instrument");
        mTimebaseChip.setTitle(accessibleTrackName + " timebase");
        mVoiceCombo.setTitle(accessibleTrackName + " voice selection");
        mAuditionButton.setTitle(accessibleTrackName + " audition");

        mMuteChip.setToggleState(mMuted, juce::dontSendNotification);
        mSoloChip.setToggleState(mSoloed, juce::dontSendNotification);
        mArmChip.setToggleState(mArmed, juce::dontSendNotification);
        mFader.setValue(mVolumeDb, juce::dontSendNotification);

        if (mType == TrackType::Audio) {
            mInstrumentChip.setVisible(false);
            mTimebaseChip.setVisible(true);
            mTimebaseChip.setToggleState(mIsTimebaseMusical, juce::dontSendNotification);
            mTimebaseChip.setButtonText(mIsTimebaseMusical ? "Musical" : "Linear");
        } else {
            mInstrumentChip.setVisible(true);
            mTimebaseChip.setVisible(false);
            std::string text = resolvedName;
            if (mPluginFailed) text += " (failed)";
            mInstrumentChip.setButtonText(text);
        }

        // Voice picker, or the data-driven character picker on a drummer.
        mVoiceCombo.clear(juce::dontSendNotification);
        if (t.type == TrackType::Drummer) {
            // F65: the list shows what a musician reads; the ids stay behind it.
            mDrummerCharacterId = DrummerCharacterRegistry::getInstance().resolveId(t.drummerStyle);
            mDrummerStyleIds.clear();
            int item = 1;
            for (const auto& drummer : DrummerCharacterRegistry::getInstance().getAllCharacters()) {
                mVoiceCombo.addItem(drummer.displayName, item);
                mDrummerStyleIds.push_back(drummer.id);
                if (drummer.id == mDrummerCharacterId) mVoiceCombo.setSelectedId(item, juce::dontSendNotification);
                ++item;
            }
            mAuditionButton.setButtonText(juce::String::fromUTF8("▶"));
            mAuditionButton.setTooltip(juce::String::fromUTF8("Audition Drummer — two bars"));
        } else if (auto* client = MusiqueBox::GuestServiceClient::getActiveInstance()) {
            auto voices = client->getAvailableVoices();
            int idx = 1;
            int selectedIdx = 0;
            for (const auto& v : voices) {
                mVoiceCombo.addItem(juce::String(v), idx);
                if (v == t.voiceId) selectedIdx = idx;
                idx++;
            }
            if (selectedIdx > 0) {
                mVoiceCombo.setSelectedId(selectedIdx, juce::dontSendNotification);
            } else if (!voices.empty()) {
                mVoiceCombo.setTextWhenNothingSelected(t.voiceId.empty() ? "Select Voice..." : juce::String(t.voiceId));
            } else {
                mVoiceCombo.setTextWhenNothingSelected("Start voice service");
            }
            mAuditionButton.setTooltip(juce::String::fromUTF8("Audition Voice (▶)"));
        } else {
            mVoiceCombo.setTextWhenNothingSelected("Start voice service");
            mAuditionButton.setTooltip(juce::String::fromUTF8("Audition Voice (▶)"));
        }
        mVoiceCombo.setVisible(true);
        mAuditionButton.setVisible(true);

        resized();
        repaint();
    }
}

// Parses colorHex ("rrggbb", no leading "#") the same way MainComponent's
// trackBaseColor does -- juce::Colour::fromString needs an alpha byte or a
// bare 6-digit RGB string parses transparent and paints invisibly.
juce::Colour TrackHeaderComponent::trackHue() const {
    if (mColorHex.empty()) return juce::Colours::transparentBlack;
    return juce::Colour::fromString("FF" + juce::String(mColorHex));
}

void TrackHeaderComponent::setPluginFailed(bool failed) {
    if (mPluginFailed != failed) {
        mPluginFailed = failed;
        if (mType != TrackType::Audio) {
            std::string text = mInstrumentChip.getButtonText().toStdString();
            size_t pos = text.find(" (failed)");
            if (pos != std::string::npos) text = text.substr(0, pos);
            if (mPluginFailed) text += " (failed)";
            mInstrumentChip.setButtonText(text);
        }
        repaint();
    }
}

std::string TrackHeaderComponent::subTypeLabel() const {
    std::string base;
    switch (mType) {
        case TrackType::Audio:   base = "Audio";   break;
        case TrackType::Midi:    base = "MIDI";    break;
        case TrackType::Drummer: base = "Drummer"; break;
    }
    // README Interactions: "armed track's sub-label reads 'armed'"; design
    // HTML shows the type kept and "armed" appended (e.g. "Audio . armed",
    // HTML line 235/363) rather than replacing it outright -- losing the
    // track type would be a regression for anyone glancing at the tile.
    // Plain ASCII separator (not the design's unicode middle-dot) to avoid
    // any source/build charset ambiguity -- no other file in this codebase
    // embeds a raw multi-byte literal in a std::string.
    if (mArmed) base += " - armed";
    if (mPluginFailed) base += " - plugin failed";
    if (mTotalLatencySamples > 0 || mPdcDelaySamples > 0) {
        base += " - latency: " + std::to_string(mTotalLatencySamples) + " smp";
    }
    return base;
}

void TrackHeaderComponent::setLatencySamples(int totalLatency, int pdcDelay) {
    if (mTotalLatencySamples != totalLatency || mPdcDelaySamples != pdcDelay) {
        mTotalLatencySamples = totalLatency;
        mPdcDelaySamples = pdcDelay;
        repaint();
    }
}

void TrackHeaderComponent::setIsRecording(bool rec) {
    if (mIsRecording != rec) {
        mIsRecording = rec;
        repaint();
    }
}

void TrackHeaderComponent::updateMeter(float rawPeak, int64_t nowMs) {
    float levelDb = rawPeak > 0.00001f ? juce::Decibels::gainToDecibels(rawPeak) : -100.0f;
    if (levelDb > mCurrentLevelDb) {
        mCurrentLevelDb = levelDb;
    } else {
        mCurrentLevelDb = std::max(-100.0f, mCurrentLevelDb * kMeterDecayRate + levelDb * (1.0f - kMeterDecayRate));
    }

    if (levelDb >= mPeakHoldDb || (nowMs - mPeakHoldTimeMs > kPeakHoldTimeMs)) {
        mPeakHoldDb = levelDb;
        mPeakHoldTimeMs = nowMs;
    } else if (mPeakHoldDb > -100.0f) {
        mPeakHoldDb = std::max(-100.0f, mPeakHoldDb - 0.5f);
    }

    if (rawPeak >= 0.99f || levelDb >= -0.1f) {
        mClipLatched = true;
    }
    repaint();
}

void TrackHeaderComponent::clearClip() {
    mClipLatched = false;
    repaint();
}

void TrackHeaderComponent::paint(juce::Graphics& g) {
    // Panel painted through the one metal formula (skin rule S4) -- never a
    // second copy. Falls back to Steel when not under a MetalLookAndFeel,
    // which is exactly the isolated-test situation this component is built
    // and verified in (MetalLookAndFeel::activeFinish's documented fallback).
    const Finish& base = MetalLookAndFeel::activeFinish(*this);
    bool hasHue = !mColorHex.empty();
    juce::Colour hue = trackHue();
    Finish finish = hasHue ? base.tintedToward(hue, kHueTintAmount) : base;

    MetalLookAndFeel::paintCachedPanel(g, *this, getLocalBounds(), finish, false, 4.0f);

    auto bounds = getLocalBounds().toFloat();

    // 4px hue strip down the left edge (README S4) -- the anodized cue that
    // reads a track as "colored" even before the tint on the whole panel.
    if (hasHue) {
        g.setColour(hue);
        g.fillRoundedRectangle(bounds.getX() + 1.0f, bounds.getY() + 1.0f,
                               (float)kStripW, bounds.getHeight() - 2.0f, 2.0f);
    }

    // Track-arm glow (README Interactions: "S/(dot) chip glows red, 0 0
    // 6-8px red glow"; design HTML box-shadows read ~6-8px at ~50% alpha,
    // e.g. "box-shadow:0 0 8px rgba(255,91,99,.5)" on the armed chip).
    // Painted here in the PARENT's paint(), which JUCE always runs before
    // child components paint themselves, so this halo sits behind the
    // opaque arm chip rather than covering it -- same layering trick as
    // MetalStatusBar::drawLed's flat-alpha LED glow (no blur primitive
    // needed, two expanding low-alpha fills read as a soft glow).
    if (mArmed) {
        auto glowBounds = mArmChip.getBounds().toFloat();
        g.setColour(kRecordRed.withAlpha(0.18f));
        g.fillRoundedRectangle(glowBounds.expanded(7.0f), 6.0f);
        g.setColour(kRecordRed.withAlpha(0.35f));
        g.fillRoundedRectangle(glowBounds.expanded(3.0f), 5.0f);
    }

    if (mTextArea.getHeight() > 0) {
        auto textArea = mTextArea;
        int nameRowHeight = textArea.getHeight() / 2;
        if (nameRowHeight < 14 && textArea.getHeight() >= 14) nameRowHeight = 14;
        auto nameRow = textArea.removeFromTop(nameRowHeight);
        auto subRow = textArea;

        g.setColour(finish.ink);
        g.setFont(juce::Font(12.0f, juce::Font::bold)); // README: name 600/12px
        g.drawText(juce::String(mName), nameRow, juce::Justification::bottomLeft);

        // F59 s1: a locked track says so in words on its own tile, so a refused
        // drag is never a mystery. Amber, the app's "protected/caution" colour.
        const juce::String sub = mType == TrackType::Audio ? juce::String(subTypeLabel()) : juce::String();
        if (mEditLocked) {
            g.setColour(juce::Colour(0xffffb74d));
            g.setFont(juce::Font(9.5f, juce::Font::bold)); // README: sub 9.5px, never smaller
            g.drawText(sub.isEmpty() ? juce::String("LOCKED") : "LOCKED - " + sub, subRow, juce::Justification::topLeft);
        } else if (sub.isNotEmpty()) {
            g.setColour(finish.ink.withAlpha(0.7f));
            g.setFont(juce::Font(9.5f)); // README: sub 9.5px
            g.drawText(sub, subRow, juce::Justification::topLeft);
        }
    }

    // Paint Horizontal Level Meter
    if (mMeterArea.getWidth() > 0 && mMeterArea.getHeight() > 0) {
        auto mBounds = mMeterArea;
        // Rightmost 8px is clip LED
        auto clipBox = mBounds.removeFromRight(8);
        mBounds.removeFromRight(2);

        g.setColour(mClipLatched ? juce::Colours::red : juce::Colours::red.withAlpha(0.2f));
        g.fillRect(clipBox);
        g.setColour(juce::Colours::black.withAlpha(0.4f));
        g.drawRect(clipBox);

        // Meter background groove
        if (mArmed && mIsRecording) {
            g.setColour(juce::Colour(0xff4a1215));
            g.fillRect(mBounds);
            g.setColour(juce::Colours::red.withAlpha(0.8f));
            g.drawRect(mBounds, 1);
        } else if (mArmed) {
            g.setColour(juce::Colour(0xff181920));
            g.fillRect(mBounds);
            g.setColour(juce::Colours::orange.withAlpha(0.5f));
            g.drawRect(mBounds, 1);
        } else {
            g.setColour(juce::Colour(0xff181920));
            g.fillRect(mBounds);
        }

        // Level bar fill
        float normLevel = std::clamp((mCurrentLevelDb + 60.0f) / 66.0f, 0.0f, 1.0f);
        if (normLevel > 0.0f) {
            int fillW = static_cast<int>(std::round(normLevel * mBounds.getWidth()));
            auto fillRect = mBounds.removeFromLeft(fillW);

            juce::ColourGradient grad(juce::Colours::green, (float)fillRect.getX(), (float)fillRect.getY(),
                                     juce::Colours::red, (float)fillRect.getRight(), (float)fillRect.getY(), false);
            grad.addColour(0.7, juce::Colours::yellow);
            g.setGradientFill(grad);
            g.fillRect(fillRect);
        }

        // Peak hold tick line
        float normPeak = std::clamp((mPeakHoldDb + 60.0f) / 66.0f, 0.0f, 1.0f);
        if (normPeak > 0.0f) {
            int peakX = mBounds.getX() + static_cast<int>(std::round(normPeak * mBounds.getWidth()));
            g.setColour(juce::Colours::yellow);
            g.drawVerticalLine(peakX, (float)mMeterArea.getY(), (float)mMeterArea.getBottom());
        }
    }
}

void TrackHeaderComponent::resized() {
    auto bounds = getLocalBounds();

    int cw = kChipW;
    int ch = kChipH;
    int gap = kChipGap;
    if (bounds.getHeight() >= 60) {
        cw = 24;
        ch = 24;  // was 20; 24x24 is the minimum comfortable target (F51 s1)
        gap = 4;
    }

    int duckW = std::max(cw, 34);
    int freezeW = std::max(cw, 28);
    int chipsTotalW = cw * 3 + duckW + freezeW + gap * 4;
    int chipX = bounds.getRight() - kPad - chipsTotalW;
    int chipY = bounds.getY() + (bounds.getHeight() - ch) / 2;
    mMuteChip.setBounds(chipX, chipY, cw, ch);
    mSoloChip.setBounds(chipX + (cw + gap), chipY, cw, ch);
    mArmChip.setBounds(chipX + (cw + gap) * 2, chipY, cw, ch);
    mDuckingChip.setBounds(chipX + (cw + gap) * 3, chipY, duckW, ch);
    mFreezeChip.setBounds(chipX + (cw + gap) * 3 + duckW + gap, chipY, freezeW, ch);

    // Text/fader column: everything left of the chip row.
    int textX = kStripW + kPad;
    int textRight = chipX - kPad;
    int textW = std::max(0, textRight - textX);

    // Horizontal mini-fader anchored to the bottom of that column (design
    // HTML lines ~208-209: a thin bar sits directly under name/sub-type,
    // not to the side of the chips like this tile used to place it).
    // jlimit degrades it to 0 height on a tile too short to hold it (below
    // kFaderMinTileH) instead of overlapping the name/sub-type text.
    int faderH = juce::jlimit(0, kFaderH, bounds.getHeight() - kFaderMinTileH);
    if (faderH > 0) {
        int faderY = bounds.getBottom() - kFaderBottomPad - faderH;
        int meterH = 4;
        if (faderH > meterH + 4) {
            mMeterArea = juce::Rectangle<int>(textX, faderY, textW, meterH);
            mFader.setBounds(textX, faderY + meterH + 1, textW, faderH - meterH - 1);
        } else {
            mMeterArea = juce::Rectangle<int>();
            mFader.setBounds(textX, faderY, textW, faderH);
        }
        mTextArea = juce::Rectangle<int>(textX, bounds.getY(), textW,
                                         std::max(0, faderY - bounds.getY()));
    } else {
        mMeterArea = juce::Rectangle<int>();
        mFader.setBounds(0, 0, 0, 0);
        mTextArea = juce::Rectangle<int>(textX, bounds.getY(), textW, bounds.getHeight());
    }

    if (mType == TrackType::Audio) {
        mInstrumentChip.setBounds(0, 0, 0, 0);
        mInstrumentChip.setVisible(false);
        auto subRow = mTextArea;
        subRow.removeFromTop(mTextArea.getHeight() / 2);
        int maxChipHeight = bounds.getHeight() >= 60 ? 18 : 15;
        int chipHeight = std::min(maxChipHeight, subRow.getHeight() - 2);
        int tbWidth = std::min(65, subRow.getWidth() / 3);
        int comboWidth = std::max(0, subRow.getWidth() - tbWidth - 26);
        if (subRow.getWidth() < 30 || chipHeight < 14 || subRow.getHeight() < 16) {
            mTimebaseChip.setBounds(0, 0, 0, 0);
            mTimebaseChip.setVisible(false);
            mVoiceCombo.setBounds(0, 0, 0, 0);
            mVoiceCombo.setVisible(false);
            mAuditionButton.setBounds(0, 0, 0, 0);
            mAuditionButton.setVisible(false);
        } else {
            chipHeight = std::max(14, chipHeight);
            mTimebaseChip.setVisible(true);
            int chipYOffset = (subRow.getHeight() - chipHeight) / 2;
            if (comboWidth >= 20) {
                mVoiceCombo.setVisible(true);
                mAuditionButton.setVisible(true);
                mTimebaseChip.setBounds(subRow.getX(), subRow.getY() + chipYOffset, tbWidth, chipHeight);
                int comboX = subRow.getX() + tbWidth + 2;
                mVoiceCombo.setBounds(comboX, subRow.getY() + chipYOffset, comboWidth, chipHeight);
                mAuditionButton.setBounds(comboX + comboWidth + 2, subRow.getY() + chipYOffset, 22, chipHeight);
            } else {
                mVoiceCombo.setBounds(0, 0, 0, 0);
                mVoiceCombo.setVisible(false);
                mAuditionButton.setBounds(0, 0, 0, 0);
                mAuditionButton.setVisible(false);
                mTimebaseChip.setBounds(subRow.getX(), subRow.getY() + chipYOffset, subRow.getWidth(), chipHeight);
            }
        }
    } else {
        mTimebaseChip.setBounds(0, 0, 0, 0);
        mTimebaseChip.setVisible(false);
        auto subRow = mTextArea;
        subRow.removeFromTop(mTextArea.getHeight() / 2);
        int maxChipHeight = bounds.getHeight() >= 60 ? 18 : 15;
        int chipHeight = std::min(maxChipHeight, subRow.getHeight() - 2);
        int instWidth = std::min(65, subRow.getWidth() / 3);
        int comboWidth = std::max(0, subRow.getWidth() - instWidth - 26);
        if (subRow.getWidth() < 30 || chipHeight < 14 || subRow.getHeight() < 16) {
            mInstrumentChip.setBounds(0, 0, 0, 0);
            mInstrumentChip.setVisible(false);
            mVoiceCombo.setBounds(0, 0, 0, 0);
            mVoiceCombo.setVisible(false);
            mAuditionButton.setBounds(0, 0, 0, 0);
            mAuditionButton.setVisible(false);
        } else {
            chipHeight = std::max(14, chipHeight);
            mInstrumentChip.setVisible(true);
            int chipYOffset = (subRow.getHeight() - chipHeight) / 2;
            if (comboWidth >= 20) {
                mVoiceCombo.setVisible(true);
                mAuditionButton.setVisible(true);
                mInstrumentChip.setBounds(subRow.getX(), subRow.getY() + chipYOffset, instWidth, chipHeight);
                int comboX = subRow.getX() + instWidth + 2;
                mVoiceCombo.setBounds(comboX, subRow.getY() + chipYOffset, comboWidth, chipHeight);
                mAuditionButton.setBounds(comboX + comboWidth + 2, subRow.getY() + chipYOffset, 22, chipHeight);
            } else {
                mVoiceCombo.setBounds(0, 0, 0, 0);
                mVoiceCombo.setVisible(false);
                mAuditionButton.setBounds(0, 0, 0, 0);
                mAuditionButton.setVisible(false);
                mInstrumentChip.setBounds(subRow.getX(), subRow.getY() + chipYOffset, subRow.getWidth(), chipHeight);
            }
        }
    }
}

void TrackHeaderComponent::startInlineRenaming() {
    if (mNameEditor) return;
    mNameEditor = std::make_unique<juce::TextEditor>();
    mNameEditor->setText(mName, false);
    mNameEditor->selectAll();
    mNameEditor->setFont(juce::Font(12.0f, juce::Font::bold));
    mNameEditor->setSelectAllWhenFocused(true);
    mNameEditor->onReturnKey = [this] { commitInlineRenaming(); };
    mNameEditor->onFocusLost = [this] { commitInlineRenaming(); };
    mNameEditor->onEscapeKey = [this] {
        mNameEditor.reset();
        repaint();
    };
    addAndMakeVisible(mNameEditor.get());
    if (mTextArea.getWidth() > 0 && mTextArea.getHeight() > 0) {
        mNameEditor->setBounds(mTextArea.getX(), mTextArea.getY(), mTextArea.getWidth(), std::min(20, mTextArea.getHeight()));
    } else {
        mNameEditor->setBounds(kStripW + kPad, 2, getWidth() - kStripW - kPad - 4, 20);
    }
    mNameEditor->grabKeyboardFocus();
}

void TrackHeaderComponent::commitInlineRenaming() {
    if (!mNameEditor) return;
    std::string newName = mNameEditor->getText().trim().toStdString();
    mNameEditor.reset();
    if (!newName.empty() && newName != mName && onNameRenamed) {
        onNameRenamed(newName);
    }
    repaint();
}

void TrackHeaderComponent::mouseDown(const juce::MouseEvent& e) {
    if (e.getNumberOfClicks() >= 2 && mTextArea.contains(e.getPosition())) {
        startInlineRenaming();
        return;
    }
    if (mMeterArea.contains(e.getPosition())) {
        clearClip();
    }
    if (e.mods.isPopupMenu()) {
        juce::PopupMenu menu;
        menu.addItem(1, "Rename Track");
        menu.addItem(2, "Move Track Up");
        menu.addItem(3, "Move Track Down");
        menu.addItem(4, "Delete Track");
        const bool canSuggest = !suggestRefusal || suggestRefusal().empty();
        menu.addItem(5, canSuggest ? "Suggest a Part (AI)" : "Suggest a Part (AI) - no AI service offers this yet", canSuggest);
        menu.addItem(6, "Double Take");
        menu.addItem(7, "Add Harmony");
        menu.addItem(8, "Stack This");
        menu.addSeparator();
        menu.addItem(9, "Lock Edits", true, mEditLocked); // F59 s1: ticked while locked
        // F68 s3: does a frozen track still sound the same? Hear 8 bars both ways.
        menu.addSeparator();
        if (mIsFrozen) {
            menu.addItem(20, "Hear 8 bars played live (instrument and effects)");
            menu.addItem(21, "Hear the same 8 bars frozen");
            menu.addItem(22, "Stop listening");
        } else {
            menu.addItem(20, "Compare live and frozen (freeze the track first)", false);
        }

        juce::PopupMenu vcaSubMenu;
        vcaSubMenu.addItem(10, "None", true, mVcaGroup == 0);
        for (int g = 1; g <= 8; ++g) {
            vcaSubMenu.addItem(10 + g, "Group " + juce::String(g), true, mVcaGroup == g);
        }
        menu.addSubMenu("VCA Group", vcaSubMenu);

        juce::PopupMenu presetSubMenu;
        auto presets = getAvailableChannelStripPresets();
        for (size_t i = 0; i < presets.size(); ++i) {
            bool isCurrent = (!mActiveChannelStripPreset.empty() &&
                              (presets[i].name == mActiveChannelStripPreset || 
                               presets[i].filename == mActiveChannelStripPreset ||
                               presets[i].file.getFileNameWithoutExtension().toStdString() == mActiveChannelStripPreset));
            presetSubMenu.addItem(100 + static_cast<int>(i), juce::String(presets[i].name), true, isCurrent);
        }
        menu.addSubMenu("Channel Strip", presetSubMenu);

        auto renameCb = onRename;
        auto moveUpCb = onMoveUp;
        auto moveDownCb = onMoveDown;
        auto deleteCb = onDelete;
        auto suggestCb = onSuggestPart;
        auto doubleCb = onDoubleTake;
        auto shadowCb = onAddShadowVoice;
        auto stackCb = onStackPart;
        auto lockCb = onEditLockToggled;
        auto vcaCb = onVcaGroupChanged;
        auto applyPresetCb = onApplyChannelStripPreset;
        auto frozenCb = onHearFrozenComparison;
        std::string trkId = mTrackId;
        
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this), [renameCb, moveUpCb, moveDownCb, deleteCb, suggestCb, doubleCb, shadowCb, stackCb, lockCb, vcaCb, applyPresetCb, frozenCb, presets, trkId](int result) {
            if (result == 1) { if (renameCb) renameCb(); }
            else if (result == 2) { if (moveUpCb) moveUpCb(); }
            else if (result == 3) { if (moveDownCb) moveDownCb(); }
            else if (result == 4) { if (deleteCb) deleteCb(); }
            else if (result == 5) { if (suggestCb) suggestCb(); }
            else if (result == 6) { if (doubleCb) doubleCb(); }
            else if (result == 7) { if (shadowCb) shadowCb(); }
            else if (result == 8) { if (stackCb) stackCb(); }
            else if (result == 9) { if (lockCb) lockCb(); }
            else if (result >= 20 && result <= 22) { if (frozenCb) frozenCb(result - 20); }
            else if (result >= 10 && result <= 18) {
                int group = result - 10;
                if (vcaCb) vcaCb(group);
            }
            else if (result >= 100 && result < 100 + static_cast<int>(presets.size())) {
                if (applyPresetCb) applyPresetCb(presets[static_cast<size_t>(result - 100)].filename);
            }
        });
        return;
    }
    // The hue strip + its padding is the color swatch's hit band; clicking
    // it opens the color picker rather than just selecting the track.
    if (e.x < kStripW + kPad) {
        if (onColorSwatch) onColorSwatch();
        return;
    }
    if (onSelect) onSelect();
}

void TrackHeaderComponent::mouseDrag(const juce::MouseEvent& e) {
    if (onHeaderDragged) {
        onHeaderDragged(e);
    }
}

void TrackHeaderComponent::mouseUp(const juce::MouseEvent& e) {
    if (onHeaderDragEnded) {
        onHeaderDragEnded(e);
    }
}

void TrackHeaderComponent::setFreezeJob(FreezeJob state, const juce::String& why) {
    mFreezeJob = state;
    mFreezeFailure = why;
    paintFreezeChip();
}

/** The freeze button's words and colour: frozen, freezing, failed, or ready. */
void TrackHeaderComponent::paintFreezeChip() {
    mFreezeChip.setToggleState(mIsFrozen, juce::dontSendNotification);
    if (mFreezeJob == FreezeJob::Running) {
        mFreezeChip.setButtonText(juce::String::fromUTF8("FREEZING…"));
        mFreezeChip.setColour(juce::TextButton::buttonColourId, juce::Colours::orange.withAlpha(0.7f));
        mFreezeChip.setTooltip("Freezing this track. Cancel it in Jobs.");
    } else if (mFreezeJob == FreezeJob::Failed && !mIsFrozen) {
        mFreezeChip.setButtonText("FREEZE FAILED");
        mFreezeChip.setColour(juce::TextButton::buttonColourId, juce::Colours::red.withAlpha(0.7f));
        mFreezeChip.setTooltip("Freeze failed: " + mFreezeFailure + " Click to try again.");
    } else if (mIsFrozen) {
        mFreezeChip.setButtonText(juce::String::fromUTF8("FROZEN ❄"));
        mFreezeChip.setColour(juce::TextButton::buttonColourId, juce::Colours::deepskyblue.withAlpha(0.7f));
        mFreezeChip.setTooltip("Frozen: plays its rendered audio. Volume, pan, mute and sends still work. Click to unfreeze; right-click the track name to hear it live and frozen.");
    } else {
        mFreezeChip.setButtonText(juce::String::fromUTF8("❄"));
        mFreezeChip.removeColour(juce::TextButton::buttonColourId);
        mFreezeChip.setTooltip(juce::String::fromUTF8("Freeze Track (❄): render it to audio to save processing power."));
    }
}

} // namespace MusiqueBox
