#include <ui/ChannelStrip.h>
#include <ui/MetalLookAndFeel.h>
#include <ui/Finish.h>

namespace MusiqueBox {

ChannelStrip::ChannelStrip() {
    mFader.setSliderStyle(juce::Slider::LinearVertical);
    mFader.setRange(-60.0, 6.0, 0.1);
    mFader.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    mFader.setScrollWheelEnabled(true);
    mFader.setDoubleClickReturnValue(true, 0.0);
    mFader.setPopupDisplayEnabled(true, false, this);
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
    mPan.setPopupDisplayEnabled(true, false, this);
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

    mInstrumentChip.setClickingTogglesState(false);
    mInstrumentChip.getProperties().set("metalStyle", "chip");
    mInstrumentChip.onClick = [this] { if (onInstrumentClick) onInstrumentClick(); };
    addAndMakeVisible(mInstrumentChip);
}

void ChannelStrip::setTrack(const Track& t, const std::string& instrumentName) {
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

    if (mTrackId != t.id || mName != juce::String(t.name) || mColorHex != t.colorHex ||
        mMuted != t.isMuted || mSoloed != t.isSoloed || mType != t.type ||
        mFader.getValue() != t.volumeDb || mPan.getValue() != t.pan || nameChanged) {
        
        mTrackId = t.id;
        mName = t.name;
        mType = t.type;
        mColorHex = t.colorHex;
        // NOTE: Track's actual field names are isMuted/isSoloed (StateModels.h),
        // not muted/soloed -- matches TrackHeaderComponent::setTrack's usage.
        mMuted = t.isMuted;
        mSoloed = t.isSoloed;
        mFader.setValue(t.volumeDb, juce::dontSendNotification);
        mPan.setValue(t.pan, juce::dontSendNotification);
        mMute.setToggleState(t.isMuted, juce::dontSendNotification);
        mSolo.setToggleState(t.isSoloed, juce::dontSendNotification);

        if (mType == TrackType::Audio) {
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

juce::Colour ChannelStrip::stripeColour() const {
    return mColorHex.empty() ? juce::Colours::grey
                             : juce::Colour::fromString(juce::String("ff") + mColorHex.substr(1).c_str());
}

void ChannelStrip::paint(juce::Graphics& g) {
    const Finish& f = MetalLookAndFeel::activeFinish(*this);
    MetalLookAndFeel::paintCachedPanel(g, *this, getLocalBounds(), f, false, 4.0f);

    // Color stripe + short name at the top so the user can tell strips apart.
    auto top = getLocalBounds().removeFromTop(20);
    g.setColour(stripeColour());
    g.fillRect(top.removeFromTop(4));
    
    juce::String displayName = mName;
    if (mPluginFailed) {
        displayName += " (failed)";
        g.setColour(juce::Colours::red.withAlpha(0.9f));
    } else {
        g.setColour(f.ink.withAlpha(0.9f));
    }
    
    g.setFont(juce::FontOptions(11.0f, juce::Font::bold));
    g.drawText(displayName, top, juce::Justification::centred, true);
}

void ChannelStrip::resized() {
    auto area = getLocalBounds().reduced(4);
    area.removeFromTop(20);                         // stripe + name band (painted)

    if (mType != TrackType::Audio) {
        mInstrumentChip.setBounds(area.removeFromTop(18).reduced(1));
        area.removeFromTop(2);
    } else {
        mInstrumentChip.setBounds(0, 0, 0, 0);
    }

    auto buttons = area.removeFromBottom(22);
    mMute.setBounds(buttons.removeFromLeft(buttons.getWidth() / 2).reduced(1));
    mSolo.setBounds(buttons.reduced(1));
    mPan.setBounds(area.removeFromBottom(18));
    area.removeFromBottom(4);
    mFader.setBounds(area);                          // fader fills the middle
}

void ChannelStrip::mouseDown(const juce::MouseEvent&) {
    if (onSelect) onSelect();                        // click empty strip area = select track
}

} // namespace MusiqueBox
