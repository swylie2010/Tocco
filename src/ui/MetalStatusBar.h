/**
 * MetalStatusBar.h — the bottom status strip (handoff README §Layout 6).
 *
 * A 26px metal panel: status LED (green radial + glow when healthy, amber /
 * red when device warnings apply), device text in the finish's ink colour,
 * and a small inset CPU meter on the right. Pure display, message-thread
 * only: MainComponent's timer pushes text/severity/CPU values each frame.
 */
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <ui/Finish.h>
#include <ui/MetalLookAndFeel.h>
#include <cmath>

namespace MusiqueBox {

class MetalStatusBar : public juce::Component {
public:
    enum class Severity { Ok, Warn, Error };

    class CpuMeterComponent : public juce::Component {
    public:
        CpuMeterComponent() { setInterceptsMouseClicks(false, false); }
        void setCpuLoad(double load) {
            if (mCpuLoad != load) {
                mCpuLoad = load;
                repaint();
            }
        }
        void paint(juce::Graphics& g) override {
            const Finish& f = MetalLookAndFeel::activeFinish(*this);
            auto r = getLocalBounds().toFloat();
            g.setColour(juce::Colours::black.withAlpha(0.55f));
            g.fillRoundedRectangle(r, 2.5f);
            auto fill = r.reduced(1.0f);
            fill.setWidth(juce::jmax(0.0f, fill.getWidth() * (float)mCpuLoad));
            if (!fill.isEmpty()) {
                juce::ColourGradient grad(kStatusOk, fill.getX(), fill.getY(),
                                          f.glow, fill.getRight(), fill.getY(), false);
                g.setGradientFill(grad);
                g.fillRoundedRectangle(fill, 2.0f);
            }
        }
    private:
        double mCpuLoad{ 0.0 };
    };

    MetalStatusBar() {
        setInterceptsMouseClicks(false, true);
    }
    void init() {
        if (mCpuMeter.getParentComponent() == nullptr) {
            addAndMakeVisible(mCpuMeter);
        }
    }

    void setJobTrayPanel(juce::Component* tray) {
        mJobTrayPanel = tray;
        if (mJobTrayPanel != nullptr && mJobTrayPanel->getParentComponent() != this) {
            addAndMakeVisible(mJobTrayPanel);
        }
        resized();
    }

    /** Store the status line; call repaint on change. */
    void setStatus(juce::String text, Severity severity) {
        if (mText != text || mSeverity != severity) {
            mText = std::move(text);
            mSeverity = severity;
            repaint();
        }
    }

    juce::String getStatusText() const { return mText; }

    /** CPU load in 0..1; call repaint on change. */
    void setCpuLoad(double load) {
        double newLoad = juce::jlimit(0.0, 1.0, std::isfinite(load) ? load : 0.0);
        if (std::abs(mCpuLoad - newLoad) > 0.005) {
            mCpuLoad = newLoad;
            mCpuMeter.setCpuLoad(newLoad);
        }
    }

    void paint(juce::Graphics& g) override;
    void resized() override;

private:
    juce::Colour ledColour() const;
    void drawLed(juce::Graphics& g, juce::Rectangle<float> r);

    juce::String mText;
    Severity mSeverity{ Severity::Warn };
    double mCpuLoad{ 0.0 };
    CpuMeterComponent mCpuMeter;
    juce::Component* mJobTrayPanel{ nullptr };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MetalStatusBar)
};

} // namespace MusiqueBox
