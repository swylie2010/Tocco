/**
 * ConsoleView.h — the "All Tracks" console (Mixer second pass): a horizontally
 * scrolling row of ChannelStrips, one per track. Rebuilds the row only when the
 * track id-list changes (cheap dirty-check, like MainComponent::syncTrackHeaders);
 * otherwise refreshes strip values in place. UI-only (S3): re-emits each strip's
 * intent tagged with its trackId; MainComponent maps that to a command.
 */
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <ui/ChannelStrip.h>
#include <state/StateModels.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace MusiqueBox {

class ConsoleView : public juce::Component {
public:
    ConsoleView();

    void setTracks(const std::vector<Track>& tracks, 
                   const std::function<bool(const std::string&)>& isFailedFn = [](const std::string&) { return false; },
                   const std::function<std::string(const std::string&)>& getInstrumentNameFn = [](const std::string&) { return std::string(); });

    std::function<void(const std::string&, float)> onVolumeChanged;
    std::function<void(const std::string&, float)> onVolumeDragStarted;
    std::function<void(const std::string&, float)> onVolumeDragEnded;
    std::function<void(const std::string&, float)> onPanChanged;
    std::function<void(const std::string&, float)> onPanDragStarted;
    std::function<void(const std::string&, float)> onPanDragEnded;
    std::function<void(const std::string&)> onMuteToggled;
    std::function<void(const std::string&)> onSoloToggled;
    std::function<void(const std::string&)> onSelect;
    std::function<void(const std::string&, TrackAutomationMode)> onAutomationModeChanged;
    std::function<void(const std::string&, juce::Component*)> onInstrumentClick;
    std::function<void(const std::string&, const std::string&)> onNameRenamed;
    std::function<void(const std::string&, const std::string&)> onOutputChanged;           // (trackId, targetOutputTrackId)
    std::function<void(const std::string&, const std::string&, float)> onSendLevelChanged; // (trackId, targetBusId, levelDb)
    std::function<void(const std::string&, const std::string&, float)> onSendLevelDragStarted;
    std::function<void(const std::string&, const std::string&, float)> onSendLevelDragEnded;
    std::function<void(const std::string&, const std::string&)> onApplyChannelStripPreset; // (trackId, presetNameOrPath)

    void setStripWidthMode(StripWidthMode mode);
    StripWidthMode stripWidthMode() const { return mWidthMode; }
    void setVolumeQuietly(const std::string& trackId, float db);
    void setPanQuietly(const std::string& trackId, float pan);

    int numStrips() const { return static_cast<int>(mStrips.size()); }
    ChannelStrip* stripAt(int i) {
        return (i >= 0 && i < static_cast<int>(mStrips.size())) ? mStrips[static_cast<size_t>(i)].get() : nullptr;
    }

    int stripCountForTest() const { return static_cast<int>(mStrips.size()); }
    ChannelStrip* stripForTest(int i) {
        return (i >= 0 && i < static_cast<int>(mStrips.size())) ? mStrips[static_cast<size_t>(i)].get() : nullptr;
    }

    void paint(juce::Graphics& g) override;
    void resized() override;

private:
    bool listChanged(const std::vector<Track>& tracks) const;
    void rebuild(const std::vector<Track>& tracks, 
                 const std::function<bool(const std::string&)>& isFailedFn,
                 const std::function<std::string(const std::string&)>& getInstrumentNameFn);
    void layoutStrips();

    static constexpr int kStripW = 60;
    juce::Viewport mViewport;
    juce::Component mRow;                            // the scrolled content
    std::vector<std::unique_ptr<ChannelStrip>> mStrips;
    StripWidthMode mWidthMode{StripWidthMode::Standard};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ConsoleView)
};

} // namespace MusiqueBox
