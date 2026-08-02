/**
 * LcdDisplay.h — the toolbar's glowing LCD readout (handoff README §Layout 3).
 *
 * A dark inset well showing three fields: BAR.BEAT.TICK position, BPM, and
 * time signature, drawn in glowing monospace digits in the active finish's
 * Glow colour. Pure display: MainComponent's timer pushes values in every
 * frame; this component never reads engine or project state itself, so it
 * stays a dumb, thread-safe (message-thread-only) view.
 */
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <ui/Finish.h>

namespace MusiqueBox {

class LcdDisplay : public juce::Component {
public:
    LcdDisplay() { setInterceptsMouseClicks(true, false); }

    std::function<void()> onSigClicked;
    std::function<void()> onKeyClicked;
    std::function<void()> onBpmClicked;

    void mouseDown(const juce::MouseEvent& event) override;

    /** Store the transport values to show. Cheap: the parent already
        repaints every frame, so no repaint() is triggered here. */
    void setTransport(int bar, int beat, int tick, double bpm, juce::String sig, juce::String key) {
        if (mBar != bar || mBeat != beat || mTick != tick || mBpm != bpm || mSig != sig || mKey != key) {
            mBar = bar; mBeat = beat; mTick = tick; mBpm = bpm; mSig = std::move(sig); mKey = std::move(key);
            repaint();
        }
    }
    
    void setTransport(int bar, int beat, int tick, double bpm, juce::String sig) {
        setTransport(bar, beat, tick, bpm, std::move(sig), mKey);
    }
    
    void setShowSig(bool show) {
        if (mShowSig != show) {
            mShowSig = show;
            repaint();
        }
    }
    
    void setShowBpmOnly(bool bpmOnly) {
        if (mShowBpmOnly != bpmOnly) {
            mShowBpmOnly = bpmOnly;
            repaint();
        }
    }

    void paint(juce::Graphics& g) override;

private:
    struct CachedField {
        juce::String lastValue;
        juce::Colour lastGlow;
        int lastW{ 0 }, lastH{ 0 };
        juce::Image cachedImage;
    };

    void drawWell(juce::Graphics& g, juce::Rectangle<float> r);
    void drawField(juce::Graphics& g, juce::Rectangle<float> area,
                   const juce::String& label, const juce::String& value,
                   juce::Colour glow, CachedField& cache);

    int mBar{ 1 }, mBeat{ 1 }, mTick{ 0 };
    double mBpm{ 120.0 };
    juce::String mSig{ "4/4" };
    juce::String mKey{ "C" };
    bool mShowSig{ true };
    bool mShowBpmOnly{ false };

    CachedField mPosCache;
    CachedField mBpmCache;
    CachedField mSigCache;
    CachedField mKeyCache;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(LcdDisplay)
};

} // namespace MusiqueBox
