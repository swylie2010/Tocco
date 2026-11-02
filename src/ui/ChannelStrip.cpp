#include <ui/ChannelStrip.h>
#include <ui/MetalLookAndFeel.h>
#include <ui/Finish.h>
#include <state/CommandVocabulary.h>
#include <state/MixReport.h>   // F68: what the meter measures

namespace MusiqueBox {

ChannelStrip::ChannelStrip() {
    mFader.setSliderStyle(juce::Slider::LinearVertical);
    mFader.setRange(-60.0, 6.0, 0.1);
    mFader.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    mFader.setScrollWheelEnabled(true);
    mFader.setDoubleClickReturnValue(true, 0.0);
    mFader.setTooltip("Track volume (dB)");
    mFader.onValueChange = [this] {
        if (onVolumeChanged) onVolumeChanged(static_cast<float>(mFader.getValue()));
    };
    mFader.onDragStart = [this] {
        if (onVolumeDragStarted) onVolumeDragStarted(static_cast<float>(mFader.getValue()));
    };
    mFader.onDragEnd = [this] {
        if (onVolumeDragEnded) onVolumeDragEnded(static_cast<float>(mFader.getValue()));
    };
    addAndMakeVisible(mFader);

    mPan.setSliderStyle(juce::Slider::LinearHorizontal);
    mPan.setRange(-1.0, 1.0, 0.01);
    mPan.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    mPan.setScrollWheelEnabled(true);
    mPan.setDoubleClickReturnValue(true, 0.0);
    mPan.setTooltip("Track stereo pan");
    mPan.onValueChange = [this] {
        if (onPanChanged) onPanChanged(static_cast<float>(mPan.getValue()));
    };
    mPan.onDragStart = [this] {
        if (onPanDragStarted) onPanDragStarted(static_cast<float>(mPan.getValue()));
    };
    mPan.onDragEnd = [this] {
        if (onPanDragEnded) onPanDragEnded(static_cast<float>(mPan.getValue()));
    };
    addAndMakeVisible(mPan);

    mMute.setClickingTogglesState(false);          // command owns the state (S3)
    mMute.onClick = [this] { if (onMuteToggled) onMuteToggled(); };
    mMute.getProperties().set("metalStyle", "chip");
    addAndMakeVisible(mMute);

    mSolo.setClickingTogglesState(false);
    mSolo.onClick = [this] { if (onSoloToggled) onSoloToggled(); };
    mSolo.getProperties().set("metalStyle", "chip");
    addAndMakeVisible(mSolo);

    mAutomationModeBtn.setClickingTogglesState(false);
    // F68: three modes, each saying what it does. All three PLAY the lane; Touch and
    // Latch also record while the song plays. (Write was removed: it acted as Latch.)
    mAutomationModeBtn.setTooltip("Automation: Read plays the lane. Touch records while you hold a fader or pan "
                                  "during playback. Latch records from your first move until you press Stop.");
    mAutomationModeBtn.getProperties().set("metalStyle", "chip");
    mAutomationModeBtn.onClick = [this] {
        juce::PopupMenu menu;
        menu.addItem(1, "Read - play the lane", true, mAutomationMode == TrackAutomationMode::Read);
        menu.addItem(2, "Touch - record while I hold a control", true, mAutomationMode == TrackAutomationMode::Touch);
        menu.addItem(3, "Latch - record from my first move until Stop", true, mAutomationMode == TrackAutomationMode::Latch);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&mAutomationModeBtn), [this](int result) {
            if (result < 1 || result > 3) return;
            const auto newMode = result == 2 ? TrackAutomationMode::Touch
                               : result == 3 ? TrackAutomationMode::Latch : TrackAutomationMode::Read;
            if (onAutomationModeChanged) onAutomationModeChanged(newMode);
        });
    };
    addAndMakeVisible(mAutomationModeBtn);

    mInstrumentChip.setClickingTogglesState(false);
    mInstrumentChip.getProperties().set("metalStyle", "chip");
    mInstrumentChip.onClick = [this] { if (onInstrumentClick && mType != TrackType::Bus) onInstrumentClick(); };
    addAndMakeVisible(mInstrumentChip);

    mOutputSelector.setTooltip("Output routing (Master or Bus)");
    mOutputSelector.onChange = [this] {
        int selectedId = mOutputSelector.getSelectedId();
        std::string targetId = "";
        if (selectedId > 1 && selectedId - 2 < static_cast<int>(mAvailableBuses.size())) {
            targetId = mAvailableBuses[static_cast<size_t>(selectedId - 2)].first;
        }
        if (targetId != mOutputTrackId && onOutputChanged) {
            onOutputChanged(targetId);
        }
    };
    addAndMakeVisible(mOutputSelector);

    mSendRotary.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    mSendRotary.setRange(-60.0, 6.0, 0.1);
    mSendRotary.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    mSendRotary.setScrollWheelEnabled(true);
    mSendRotary.setDoubleClickReturnValue(true, 0.0);
    mSendRotary.setTooltip("Aux send level (dB)");
    mSendRotary.onValueChange = [this] {
        if (!mActiveSendBusId.empty() && onSendLevelChanged) {
            onSendLevelChanged(mActiveSendBusId, static_cast<float>(mSendRotary.getValue()));
        }
    };
    mSendRotary.onDragStart = [this] {
        if (!mActiveSendBusId.empty() && onSendLevelDragStarted) {
            onSendLevelDragStarted(mActiveSendBusId, static_cast<float>(mSendRotary.getValue()));
        }
    };
    mSendRotary.onDragEnd = [this] {
        if (!mActiveSendBusId.empty() && onSendLevelDragEnded) {
            onSendLevelDragEnded(mActiveSendBusId, static_cast<float>(mSendRotary.getValue()));
        }
    };
    addAndMakeVisible(mSendRotary);

    mSendTargetSelector.setTooltip("Target send bus");
    mSendTargetSelector.onChange = [this] {
        int selectedId = mSendTargetSelector.getSelectedId();
        if (selectedId >= 1 && selectedId - 1 < static_cast<int>(mAvailableBuses.size())) {
            mActiveSendBusId = mAvailableBuses[static_cast<size_t>(selectedId - 1)].first;
        } else {
            mActiveSendBusId = "";
        }
    };
    addAndMakeVisible(mSendTargetSelector);
}

void ChannelStrip::setAvailableBuses(const std::vector<std::pair<std::string, std::string>>& buses) {
    mAvailableBuses = buses;
    updateOutputSelectorItems();
    updateSendTargetItems();
    resized();
    repaint();
}

void ChannelStrip::updateOutputSelectorItems() {
    mOutputSelector.clear(juce::dontSendNotification);
    mOutputSelector.addItem("Master", 1);
    int id = 2;
    for (const auto& bus : mAvailableBuses) {
        if (bus.first != mTrackId) {
            mOutputSelector.addItem(bus.second, id);
        }
        id++;
    }
    int selectId = 1;
    id = 2;
    for (const auto& bus : mAvailableBuses) {
        if (bus.first == mOutputTrackId) {
            selectId = id;
            break;
        }
        id++;
    }
    mOutputSelector.setSelectedId(selectId, juce::dontSendNotification);
}

static juce::Colour getAutomationModeColour(TrackAutomationMode mode) {
    switch (mode) {
        case TrackAutomationMode::Touch: return juce::Colour(0xff22c55e); // green
        case TrackAutomationMode::Latch: return juce::Colour(0xfff97316); // orange
        case TrackAutomationMode::Read:
        default:                         return juce::Colour(0xff888888); // grey
    }
}

void ChannelStrip::setAutomationModeQuietly(TrackAutomationMode mode, bool isRecording) {
    mAutomationMode = mode;
    mIsRecordingGesture = isRecording;
    juce::String text = trackAutomationModeToString(mode);
    if (isRecording) {
        text = juce::String::charToString(0x25cf) + " " + text;
    }
    mAutomationModeBtn.setButtonText(text);
    mAutomationModeBtn.setColour(juce::TextButton::buttonColourId, getAutomationModeColour(mode));
    mAutomationModeBtn.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    repaint();
}

void ChannelStrip::setVolumeQuietly(float db) {
    mFader.setValue(db, juce::dontSendNotification);
}

void ChannelStrip::setPanQuietly(float pan) {
    mPan.setValue(pan, juce::dontSendNotification);
}

void ChannelStrip::updateSendTargetItems() {
    mSendTargetSelector.clear(juce::dontSendNotification);
    int id = 1;
    for (const auto& bus : mAvailableBuses) {
        if (bus.first != mTrackId) {
            mSendTargetSelector.addItem(bus.second, id);
        }
        id++;
    }
    if (mSendTargetSelector.getNumItems() > 0) {
        if (mSendTargetSelector.getSelectedId() == 0) {
            mSendTargetSelector.setSelectedId(1, juce::dontSendNotification);
        }
        int sel = mSendTargetSelector.getSelectedId();
        if (sel >= 1 && sel - 1 < static_cast<int>(mAvailableBuses.size())) {
            mActiveSendBusId = mAvailableBuses[static_cast<size_t>(sel - 1)].first;
        }
    }
}

void ChannelStrip::setTrack(const Track& t, const std::string& instrumentName) {
    std::string resolvedName = instrumentName;
    if (resolvedName.empty() && t.type != TrackType::Audio && t.type != TrackType::Bus) {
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

    if (mTrackId != t.id || mName != juce::String(t.name) || mColorHex != t.colorHex ||
        mMuted != t.isMuted || mSoloed != t.isSoloed || mType != t.type || mAutomationMode != t.automationMode ||
        mFader.getValue() != t.volumeDb || mPan.getValue() != t.pan || mOutputTrackId != t.outputTrackId || nameChanged) {
        
        mTrackId = t.id;
        mName = t.name;
        mType = t.type;
        mColorHex = t.colorHex;
        mMuted = t.isMuted;
        mSoloed = t.isSoloed;
        mOutputTrackId = t.outputTrackId;
        mActiveChannelStripPreset = t.activeChannelStripPreset;
        setAutomationModeQuietly(t.automationMode);
        mFader.setValue(t.volumeDb, juce::dontSendNotification);
        mPan.setValue(t.pan, juce::dontSendNotification);
        mMute.setToggleState(t.isMuted, juce::dontSendNotification);
        mSolo.setToggleState(t.isSoloed, juce::dontSendNotification);

        updateOutputSelectorItems();
        updateSendTargetItems();

        if (!mActiveSendBusId.empty()) {
            float sendVal = -60.0f;
            for (const auto& send : t.sends) {
                if (send.targetTrackId == mActiveSendBusId) {
                    sendVal = send.sendLevelDb;
                    break;
                }
            }
            mSendRotary.setValue(sendVal, juce::dontSendNotification);
        }

        if (mType == TrackType::Audio || mType == TrackType::Bus) {
            mInstrumentChip.setVisible(false);
        } else {
            mInstrumentChip.setVisible(true);
            std::string text = resolvedName;
            if (mPluginFailed) text += " (failed)";
            mInstrumentChip.setButtonText(text);
        }

        resized();
        repaint();
    }
}

void ChannelStrip::setPluginFailed(bool failed) {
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

void ChannelStrip::updateMeter(float rawPeak, int64_t nowMs) {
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

void ChannelStrip::clearClip() {
    mClipLatched = false;
    repaint();
}

juce::Colour ChannelStrip::stripeColour() const {
    return mColorHex.empty() ? juce::Colours::grey
                             : juce::Colour::fromString(juce::String("ff") + mColorHex.substr(1).c_str());
}

void ChannelStrip::setStripWidthMode(StripWidthMode mode) {
    if (mWidthMode != mode) {
        mWidthMode = mode;
        resized();
        repaint();
    }
}

void ChannelStrip::startInlineRenaming() {
    if (mNameEditor) return;
    mNameEditor = std::make_unique<juce::TextEditor>();
    mNameEditor->setText(mName, false);
    mNameEditor->selectAll();
    mNameEditor->setFont(juce::Font(11.0f, juce::Font::bold));
    mNameEditor->setSelectAllWhenFocused(true);
    mNameEditor->onReturnKey = [this] { commitInlineRenaming(); };
    mNameEditor->onFocusLost = [this] { commitInlineRenaming(); };
    mNameEditor->onEscapeKey = [this] {
        mNameEditor.reset();
        repaint();
    };
    addAndMakeVisible(mNameEditor.get());
    mNameEditor->setBounds(4, 4, getWidth() - 8, 16);
    mNameEditor->grabKeyboardFocus();
}

void ChannelStrip::commitInlineRenaming() {
    if (!mNameEditor) return;
    std::string newName = mNameEditor->getText().trim().toStdString();
    mNameEditor.reset();
    if (!newName.empty() && newName != mName.toStdString() && onNameRenamed) {
        onNameRenamed(newName);
    }
    repaint();
}

void ChannelStrip::paint(juce::Graphics& g) {
    const Finish& f = MetalLookAndFeel::activeFinish(*this);
    MetalLookAndFeel::paintCachedPanel(g, *this, getLocalBounds(), f, false, 4.0f);

    // Color stripe + short name at the top so the user can tell strips apart.
    auto top = getLocalBounds().removeFromTop(20);
    g.setColour(stripeColour());
    g.fillRect(top.removeFromTop(4));
    
    if (!mNameEditor) {
        juce::String displayName = mName;
        if (mPluginFailed) {
            displayName += " (failed)";
            g.setColour(juce::Colours::red.withAlpha(0.9f));
        } else {
            g.setColour(f.ink.withAlpha(0.9f));
        }
        
        g.setFont(juce::Font(11.0f, juce::Font::bold));
        g.drawText(displayName, top, juce::Justification::centred, true);
    }

    // Paint Level Meter
    if (mMeterArea.getWidth() > 0 && mMeterArea.getHeight() > 0) {
        auto mBounds = mMeterArea;
        // Clip LED at top (6px high)
        auto clipBox = mBounds.removeFromTop(6);
        mBounds.removeFromTop(2);
        
        g.setColour(mClipLatched ? juce::Colours::red : juce::Colours::red.withAlpha(0.2f));
        g.fillRect(clipBox);
        g.setColour(juce::Colours::black.withAlpha(0.4f));
        g.drawRect(clipBox);
        
        // Meter background groove
        g.setColour(juce::Colour(0xff181920));
        g.fillRect(mBounds);
        
        // Draw level bar
        float normLevel = std::clamp((mCurrentLevelDb + 60.0f) / 66.0f, 0.0f, 1.0f);
        if (normLevel > 0.0f) {
            int fillH = static_cast<int>(std::round(normLevel * mBounds.getHeight()));
            auto fillRect = mBounds.removeFromBottom(fillH);
            
            juce::ColourGradient grad(juce::Colours::green, (float)fillRect.getX(), (float)fillRect.getBottom(),
                                     juce::Colours::red, (float)fillRect.getX(), (float)fillRect.getY(), false);
            grad.addColour(0.7, juce::Colours::yellow);
            g.setGradientFill(grad);
            g.fillRect(fillRect);
        }
        
        // Draw peak hold tick line
        float normPeak = std::clamp((mPeakHoldDb + 60.0f) / 66.0f, 0.0f, 1.0f);
        if (normPeak > 0.0f) {
            int peakY = mBounds.getBottom() - static_cast<int>(std::round(normPeak * mBounds.getHeight()));
            g.setColour(juce::Colours::yellow);
            g.drawHorizontalLine(peakY, (float)mMeterArea.getX(), (float)mMeterArea.getRight());
        }
    }
}

void ChannelStrip::resized() {
    auto area = getLocalBounds().reduced(4);
    area.removeFromTop(20);                         // stripe + name band (painted)

    if (mNameEditor) {
        mNameEditor->setBounds(4, 4, getWidth() - 8, 16);
    }

    if (mType != TrackType::Audio && mType != TrackType::Bus) {
        mInstrumentChip.setBounds(area.removeFromTop(18).reduced(1));
        area.removeFromTop(2);
    } else {
        mInstrumentChip.setBounds(0, 0, 0, 0);
    }

    mOutputSelector.setBounds(area.removeFromTop(18).reduced(1));
    area.removeFromTop(2);

    if (mSendTargetSelector.getNumItems() > 0 && mType != TrackType::Bus) {
        auto sendArea = area.removeFromTop(36);
        mSendTargetSelector.setBounds(sendArea.removeFromTop(16).reduced(1));
        mSendRotary.setBounds(sendArea.reduced(1));
        mSendTargetSelector.setVisible(true);
        mSendRotary.setVisible(true);
    } else {
        mSendTargetSelector.setBounds(0, 0, 0, 0);
        mSendRotary.setBounds(0, 0, 0, 0);
        mSendTargetSelector.setVisible(false);
        mSendRotary.setVisible(false);
    }

    auto autoBtnArea = area.removeFromBottom(16);
    mAutomationModeBtn.setBounds(autoBtnArea.reduced(1));

    auto buttons = area.removeFromBottom(22);
    mMute.setBounds(buttons.removeFromLeft(buttons.getWidth() / 2).reduced(1));
    mSolo.setBounds(buttons.reduced(1));
    mPan.setBounds(area.removeFromBottom(18));
    area.removeFromBottom(4);

    auto faderArea = area;
    int meterW = (mWidthMode == StripWidthMode::Narrow) ? 4 : (mWidthMode == StripWidthMode::Wide ? 8 : 6);
    mMeterArea = faderArea.removeFromRight(meterW);
    faderArea.removeFromRight(2);
    mFader.setBounds(faderArea);                    // fader fills the middle
}

void ChannelStrip::mouseDown(const juce::MouseEvent& e) {
    if (e.mods.isPopupMenu()) {
        juce::PopupMenu menu;
        menu.addItem(1, "Rename Track...");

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

        auto renameCb = [this] { startInlineRenaming(); };
        auto presetCb = onApplyChannelStripPreset;

        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this), [renameCb, presetCb, presets](int result) {
            if (result == 1) { renameCb(); }
            else if (result >= 100 && result < 100 + static_cast<int>(presets.size())) {
                if (presetCb) presetCb(presets[static_cast<size_t>(result - 100)].filename);
            }
        });
        return;
    }
    if (e.getNumberOfClicks() >= 2 && e.position.y <= 24) {
        startInlineRenaming();
        return;
    }
    if (mMeterArea.contains(e.getPosition()) || e.position.y < 30) {
        clearClip();
    }
    if (onSelect) onSelect();                        // click empty strip area = select track
}

juce::String ChannelStrip::getTooltip() {
    return mMeterArea.contains(getMouseXYRelative()) ? juce::String(kTrackMeterTap) : juce::String();
}

} // namespace MusiqueBox
