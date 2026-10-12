#include <ui/ConsoleView.h>
#include <ui/MetalLookAndFeel.h>
#include <ui/Finish.h>

namespace MusiqueBox {

ConsoleView::ConsoleView() {
    mViewport.setViewedComponent(&mRow, false);
    mViewport.setScrollBarsShown(false, true);      // horizontal only
    addAndMakeVisible(mViewport);
}

// Opaque metal fill behind the strip row/viewport (rule S4: one metal formula,
// same idiom as MixerPanel::paint). Without this, when tracks don't fill the
// panel width the area past the last strip is transparent, and stale
// This-Track widgets (e.g. the always-visible master volume slider) bleed
// through from behind. Painted first, so it sits behind the viewport child.
void ConsoleView::paint(juce::Graphics& g) {
    const Finish& f = MetalLookAndFeel::activeFinish(*this);
    MetalLookAndFeel::paintCachedPanel(g, *this, getLocalBounds(), f, true, 0.0f);
}

bool ConsoleView::listChanged(const std::vector<Track>& tracks) const {
    if (tracks.size() != mStrips.size()) return true;
    for (size_t i = 0; i < tracks.size(); ++i)
        if (tracks[i].id != mStrips[i]->trackId()) return true;
    return false;
}

void ConsoleView::setTracks(const std::vector<Track>& tracks, 
                            const std::function<bool(const std::string&)>& isFailedFn,
                            const std::function<std::string(const std::string&)>& getInstrumentNameFn) {
    std::vector<std::pair<std::string, std::string>> buses;
    for (const auto& t : tracks) {
        if (t.type == TrackType::Bus) {
            buses.push_back({t.id, t.name});
        }
    }

    if (listChanged(tracks)) {
        rebuild(tracks, isFailedFn, getInstrumentNameFn);
    } else {
        for (size_t i = 0; i < tracks.size(); ++i) {
            mStrips[i]->setAvailableBuses(buses);
            mStrips[i]->setPluginFailed(isFailedFn(tracks[i].id));
            mStrips[i]->setTrack(tracks[i], getInstrumentNameFn(tracks[i].id));
        }
    }
}

void ConsoleView::setStripWidthMode(StripWidthMode mode) {
    if (mWidthMode != mode) {
        mWidthMode = mode;
        for (auto& strip : mStrips) {
            strip->setStripWidthMode(mWidthMode);
        }
        layoutStrips();
    }
}

void ConsoleView::rebuild(const std::vector<Track>& tracks, 
                          const std::function<bool(const std::string&)>& isFailedFn,
                          const std::function<std::string(const std::string&)>& getInstrumentNameFn) {
    mStrips.clear();
    std::vector<std::pair<std::string, std::string>> buses;
    for (const auto& t : tracks) {
        if (t.type == TrackType::Bus) {
            buses.push_back({t.id, t.name});
        }
    }

    for (const auto& t : tracks) {
        auto strip = std::make_unique<ChannelStrip>();
        strip->setStripWidthMode(mWidthMode);
        strip->setAvailableBuses(buses);
        strip->setPluginFailed(isFailedFn(t.id));
        strip->setTrack(t, getInstrumentNameFn(t.id));
        const std::string id = t.id;
        strip->onVolumeChanged = [this, id](float db) { if (onVolumeChanged) onVolumeChanged(id, db); };
        strip->onVolumeDragStarted = [this, id](float db) { if (onVolumeDragStarted) onVolumeDragStarted(id, db); };
        strip->onVolumeDragEnded = [this, id](float db) { if (onVolumeDragEnded) onVolumeDragEnded(id, db); };
        strip->onPanChanged    = [this, id](float p)  { if (onPanChanged) onPanChanged(id, p); };
        strip->onPanDragStarted = [this, id](float p)  { if (onPanDragStarted) onPanDragStarted(id, p); };
        strip->onPanDragEnded = [this, id](float p)  { if (onPanDragEnded) onPanDragEnded(id, p); };
        strip->onMuteToggled   = [this, id] { if (onMuteToggled) onMuteToggled(id); };
        strip->onSoloToggled   = [this, id] { if (onSoloToggled) onSoloToggled(id); };
        strip->onSelect        = [this, id] { if (onSelect) onSelect(id); };
        strip->onAutomationModeChanged = [this, id](TrackAutomationMode mode) {
            if (onAutomationModeChanged) onAutomationModeChanged(id, mode);
        };
        strip->onInstrumentClick = [this, id, stripPtr = strip.get()] {
            if (onInstrumentClick) onInstrumentClick(id, &stripPtr->instrumentChipForTest());
        };
        strip->onNameRenamed   = [this, id](const std::string& newName) {
            if (onNameRenamed) onNameRenamed(id, newName);
        };
        strip->onOutputChanged = [this, id](const std::string& targetId) {
            if (onOutputChanged) onOutputChanged(id, targetId);
        };
        strip->onSendLevelChanged = [this, id](const std::string& targetBusId, float db) {
            if (onSendLevelChanged) onSendLevelChanged(id, targetBusId, db);
        };
        strip->onSendLevelDragStarted = [this, id](const std::string& targetBusId, float db) {
            if (onSendLevelDragStarted) onSendLevelDragStarted(id, targetBusId, db);
        };
        strip->onSendLevelDragEnded = [this, id](const std::string& targetBusId, float db) {
            if (onSendLevelDragEnded) onSendLevelDragEnded(id, targetBusId, db);
        };
        strip->onApplyChannelStripPreset = [this, id](const std::string& presetPath) {
            if (onApplyChannelStripPreset) onApplyChannelStripPreset(id, presetPath);
        };
        mRow.addAndMakeVisible(*strip);
        mStrips.push_back(std::move(strip));
    }
    layoutStrips();
}

void ConsoleView::layoutStrips() {
    const int h = mViewport.getMaximumVisibleHeight();
    const int stripWidth = static_cast<int>(mWidthMode);
    mRow.setSize(static_cast<int>(mStrips.size()) * stripWidth, juce::jmax(h, 1));
    int x = 0;
    for (auto& s : mStrips) {
        s->setBounds(x, 0, stripWidth, mRow.getHeight());
        x += stripWidth;
    }
}

void ConsoleView::resized() {
    mViewport.setBounds(getLocalBounds());
    layoutStrips();
}

void ConsoleView::setVolumeQuietly(const std::string& trackId, float db) {
    for (auto& strip : mStrips) {
        if (strip->trackId() == trackId) {
            strip->setVolumeQuietly(db);
            break;
        }
    }
}

void ConsoleView::setPanQuietly(const std::string& trackId, float pan) {
    for (auto& strip : mStrips) {
        if (strip->trackId() == trackId) {
            strip->setPanQuietly(pan);
            break;
        }
    }
}

} // namespace MusiqueBox
