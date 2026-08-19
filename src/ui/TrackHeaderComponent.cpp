#include "TrackHeaderComponent.h"
#include <ui/MetalLookAndFeel.h>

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
static constexpr int kFaderH = 24;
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
        mIsTimebaseMusical != t.isTimebaseMusical || nameChanged) {
        
        mTrackId = t.id;
        mName = t.name;
        mType = t.type;
        mColorHex = t.colorHex;
        mMuted = t.isMuted;
        mSoloed = t.isSoloed;
        mArmed = t.isArmed;
        mVolumeDb = t.volumeDb;
        mIsTimebaseMusical = t.isTimebaseMusical;

        // dontSendNotification: this is a snapshot copy, not a user gesture --
        // it must not re-fire the very callbacks that report user gestures.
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
    return base;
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

        if (mType == TrackType::Audio) {
            g.setColour(finish.ink.withAlpha(0.7f));
            g.setFont(juce::Font(9.5f)); // README: sub 9.5px
            g.drawText(juce::String(subTypeLabel()), subRow, juce::Justification::topLeft);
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
        g.setColour(juce::Colour(0xff181920));
        g.fillRect(mBounds);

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
        ch = 20;
        gap = 4;
    }

    int chipsTotalW = cw * 3 + gap * 2;
    int chipX = bounds.getRight() - kPad - chipsTotalW;
    int chipY = bounds.getY() + (bounds.getHeight() - ch) / 2;
    mMuteChip.setBounds(chipX, chipY, cw, ch);
    mSoloChip.setBounds(chipX + (cw + gap), chipY, cw, ch);
    mArmChip.setBounds(chipX + (cw + gap) * 2, chipY, cw, ch);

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
        auto subRow = mTextArea;
        subRow.removeFromTop(mTextArea.getHeight() / 2);
        int maxChipHeight = bounds.getHeight() >= 60 ? 18 : 15;
        int chipHeight = std::min(maxChipHeight, subRow.getHeight() - 2);
        int chipYOffset = (subRow.getHeight() - chipHeight) / 2;
        mTimebaseChip.setBounds(subRow.getX(), subRow.getY() + chipYOffset, std::min(110, subRow.getWidth()), chipHeight);
    } else {
        mTimebaseChip.setBounds(0, 0, 0, 0);
        auto subRow = mTextArea;
        subRow.removeFromTop(mTextArea.getHeight() / 2);
        int maxChipHeight = bounds.getHeight() >= 60 ? 18 : 15;
        int chipHeight = std::min(maxChipHeight, subRow.getHeight() - 2);
        int chipYOffset = (subRow.getHeight() - chipHeight) / 2;
        mInstrumentChip.setBounds(subRow.getX(), subRow.getY() + chipYOffset, std::min(110, subRow.getWidth()), chipHeight);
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
        
        auto renameCb = onRename;
        auto moveUpCb = onMoveUp;
        auto moveDownCb = onMoveDown;
        auto deleteCb = onDelete;
        
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this), [renameCb, moveUpCb, moveDownCb, deleteCb](int result) {
            if (result == 1) { if (renameCb) renameCb(); }
            else if (result == 2) { if (moveUpCb) moveUpCb(); }
            else if (result == 3) { if (moveDownCb) moveDownCb(); }
            else if (result == 4) { if (deleteCb) deleteCb(); }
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

} // namespace MusiqueBox
